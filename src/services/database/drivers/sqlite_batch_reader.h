// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <arrow/io/memory.h>
#include <arrow/ipc/writer.h>
#include <framework/interfaces/idatabase_result_binding.h>
#include <sqlite3.h>

#include <atomic>
#include <cctype>
#include <charconv>
#include <limits>

#include "../db_session.h"

namespace flowsql::database {

inline std::shared_ptr<arrow::Field> SqliteDeclaredField(const std::string& name, const char* declaration) {
    if (!declaration) return arrow::field(name, arrow::null());
    std::string type = declaration;
    for (auto& c : type) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (type.find("INT") != type.npos) return arrow::field(name, arrow::int64());
    if (type.find("REAL") != type.npos || type.find("FLOAT") != type.npos || type.find("DOUBLE") != type.npos)
        return arrow::field(name, arrow::float64());
    if (type.find("NUMERIC") != type.npos || type.find("DECIMAL") != type.npos)
        return arrow::field(name, arrow::float64(), true, arrow::key_value_metadata({"native_type"}, {"decimal"}));
    if (type.find("BOOL") != type.npos) return arrow::field(name, arrow::boolean());
    if (type.find("BLOB") != type.npos) return arrow::field(name, arrow::binary());
    return arrow::field(name, arrow::utf8());
}

// The cursor owns stmt. The session must outlive both the cursor and a concurrent Cancel.
class SqliteBatchReader final : public IBatchReader, public IDatabaseResultBinding {
 public:
    SqliteBatchReader(std::shared_ptr<IDbSession> session, IResultSet* cursor, sqlite3_stmt* stmt,
                      const std::shared_ptr<arrow::Schema>& schema)
        : session_(std::move(session)),
          cursor_(cursor),
          stmt_(stmt),
          db_(sqlite3_db_handle(stmt)),
          fields_(schema->fields()),
          metadata_(schema->metadata()) {}

    int64_t PeakRowBytes() const { return peak_row_; }

    void SetTransferLimit(int64_t bytes, arrow::MemoryPool* pool) {
        pool_ = pool;
        limit_ = bytes;
        old_limit_ = sqlite3_limit(db_, SQLITE_LIMIT_LENGTH, static_cast<int>(bytes));
    }

    int BindResultColumns(const std::vector<DatabaseResultColumn>& columns) override {
        if (schema_) return Fail("SQLite result schema already frozen");
        for (const auto& column : columns) {
            const auto count = static_cast<int>(fields_.size());
            const int index = column.index < 0 ? count + column.index : column.index;
            if (index < 0 || index >= count) return Fail("invalid SQLite result binding");
            auto& field = fields_[index];
            if (field->type()->id() != arrow::Type::NA) return Fail(ColumnError(index, "result column already typed"));
            if (const auto* input = std::get_if<DatabaseAggregateInput>(&column.type)) {
                aggregate_inputs_.emplace_back(index, *input);
                continue;
            }
            const auto& type = std::get<std::shared_ptr<arrow::DataType>>(column.type);
            if (!type || type->id() == arrow::Type::NA) return Fail("invalid SQLite result binding");
            field = arrow::field(field->name(), type, column.nullable);
        }
        return 0;
    }

    int GetSchema(const uint8_t** data, size_t* size) override {
        if (Prepare() != 0) return -1;
        if (!schema_buffer_) {
            auto encoded = Encode(nullptr);
            if (!encoded.ok()) return Fail(encoded.status().ToString());
            schema_buffer_ = *encoded;
        }
        *data = schema_buffer_->data();
        *size = schema_buffer_->size();
        return 0;
    }

    int Next(const uint8_t** data, size_t* size) override {
        *data = nullptr;
        *size = 0;
        if (Prepare() != 0) return -1;
        if (!pending_) {
            while (cursor_ && rows_ < batch_size_) {
                int rc = Advance();
                if (rc < 0) return -1;
                if (rc > 0) break;
            }
            if (!rows_) return 1;
            std::vector<std::shared_ptr<arrow::Array>> arrays;
            for (auto& column : columns_) {
                auto values = column.builder->Finish();
                if (!values.ok()) return Fail(values.status().ToString());
                arrays.push_back(*values);
            }
            pending_ = arrow::RecordBatch::Make(schema_, rows_, std::move(arrays));
            rows_ = 0;
            batch_bytes_ = 0;
        }
        // A long NULL prefix may span multiple output batches. Slice it without decoding it again.
        auto batch = pending_;
        if (pending_->num_rows() > batch_size_) {
            batch = pending_->Slice(0, batch_size_);
            pending_ = pending_->Slice(batch_size_);
        } else {
            pending_.reset();
        }
        auto encoded = Encode(batch.get());
        if (!encoded.ok()) return Fail(encoded.status().ToString());
        buffer_ = *encoded;
        *data = buffer_->data();
        *size = buffer_->size();
        return 0;
    }

    void Cancel() override {
        cancelled_ = true;
        sqlite3_interrupt(db_);
    }

    void Close() override {
        if (limit_) {
            sqlite3_limit(db_, SQLITE_LIMIT_LENGTH, old_limit_);
            limit_ = 0;
        }
        cursor_.reset();
        columns_.clear();
        pending_.reset();
        buffer_.reset();
        schema_buffer_.reset();
        rows_ = 0;
    }
    const char* GetLastError() override { return error_.c_str(); }
    void Release() override { delete this; }

 private:
    friend struct SqliteReaderProbe;
    static constexpr int kProbeRows = 4096;
    static constexpr int64_t kProbeBytes = 4 * 1024 * 1024;

    struct Column {
        arrow::Type::type type;
        bool nullable;
        bool decimal;
        std::unique_ptr<arrow::ArrayBuilder> builder;
    };

    std::string ColumnError(int index, const char* reason) const {
        return "SQLite column " + std::to_string(index + 1) + " (" + fields_[index]->name() + "): " + reason;
    }

    int Fail(std::string error) {
        error_ = std::move(error);
        Close();
        return -1;
    }

    arrow::Result<std::shared_ptr<arrow::Buffer>> Encode(const arrow::RecordBatch* batch) {
        ARROW_ASSIGN_OR_RAISE(auto out, arrow::io::BufferOutputStream::Create());
        ARROW_ASSIGN_OR_RAISE(auto writer, arrow::ipc::MakeStreamWriter(out, schema_));
        if (batch) ARROW_RETURN_NOT_OK(writer->WriteRecordBatch(*batch));
        ARROW_RETURN_NOT_OK(writer->Close());
        return out->Finish();
    }

    int StartColumn(int i) {
        auto& column = columns_[i];
        column.type = fields_[i]->type()->id();
        auto status = arrow::MakeBuilder(pool_, fields_[i]->type(), &column.builder);
        if (status.ok() && rows_) status = column.builder->AppendNulls(rows_);
        if (!status.ok()) return Fail(ColumnError(i, status.message().c_str()));
        return 0;
    }

    int ResolveEmptyAggregates() {
        for (const auto& [index, input] : aggregate_inputs_) {
            if (columns_[index].builder) continue;
            const char* decl = nullptr;
            if (sqlite3_table_column_metadata(db_, nullptr, input.table.c_str(), input.field.c_str(), &decl, nullptr,
                                              nullptr, nullptr, nullptr) != SQLITE_OK ||
                !decl)
                return Fail(ColumnError(index, "unknown type: aggregate input declaration unavailable"));
            auto field = SqliteDeclaredField(fields_[index]->name(), decl);
            if (input.sum && field->type()->id() != arrow::Type::INT64 && field->type()->id() != arrow::Type::DOUBLE)
                return Fail(ColumnError(index, "unknown type: SUM needs a numeric declaration"));
            fields_[index] = std::move(field);
            if (StartColumn(index) != 0) return -1;
            --unknown_;
        }
        for (int i = 0; i < static_cast<int>(columns_.size()); ++i)
            if (!columns_[i].builder)
                return Fail(ColumnError(i, rows_ ? "unknown type: all NULL" : "unknown type: empty result"));
        return 0;
    }

    int Prepare() {
        if (!error_.empty()) return -1;
        if (cancelled_) return Fail("SQLite read cancelled");
        if (schema_) return 0;
        for (const auto& field : fields_) {
            const auto& meta = field->metadata();
            bool decimal = meta && meta->Contains("native_type") && *meta->Get("native_type") == "decimal";
            columns_.push_back({field->type()->id(), field->nullable(), decimal, nullptr});
            if (field->type()->id() == arrow::Type::NA)
                ++unknown_;
            else if (StartColumn(columns_.size() - 1) != 0)
                return -1;
        }
        while (unknown_) {
            int i = 0;
            while (columns_[i].builder) ++i;
            if (rows_ == kProbeRows || probe_bytes_ == kProbeBytes) return Fail(ColumnError(i, "probe limit exceeded"));
            if (Advance() < 0) return -1;
            if (!cursor_ && ResolveEmptyAggregates() != 0) return -1;
        }
        schema_ = arrow::schema(fields_, metadata_);
        return 0;
    }

    int Advance() {
        if (cancelled_) return Fail("SQLite read cancelled");
        if (!deferred_ && !cursor_->Next()) {
            if (cancelled_) return Fail("SQLite read cancelled");
            if (const char* error = cursor_->ReadError()) return Fail(error);
            cursor_.reset();
            return 0;
        }
        if (limit_) {
            int64_t bytes = 0;
            for (int i = 0; i < sqlite3_column_count(stmt_); ++i) {
                const int storage = sqlite3_column_type(stmt_, i);
                bytes += 9;
                if (storage == SQLITE_TEXT || storage == SQLITE_BLOB) bytes += sqlite3_column_bytes(stmt_, i);
            }
            peak_row_ = std::max(peak_row_, bytes);
            if (bytes > limit_) return Fail("transfer row exceeds batch byte limit");
            deferred_ = batch_bytes_ + bytes > limit_;
            if (deferred_) return schema_ ? 1 : Fail("transfer schema probe exceeds batch byte limit");
            batch_bytes_ += bytes;
        }
        for (int i = 0; i < static_cast<int>(columns_.size()); ++i) {
            const int storage = sqlite3_column_type(stmt_, i);
            auto& column = columns_[i];
            if (!schema_) {
                if (storage == SQLITE_NULL && !column.builder) continue;
                const int length = storage == SQLITE_TEXT || storage == SQLITE_BLOB ? sqlite3_column_bytes(stmt_, i)
                                   : storage == SQLITE_NULL                         ? 0
                                                                                    : 8;
                if (probe_bytes_ + length > kProbeBytes) return Fail(ColumnError(i, "probe limit exceeded"));
                probe_bytes_ += length;
                if (!column.builder) {
                    auto type = storage == SQLITE_INTEGER ? arrow::int64()
                                : storage == SQLITE_FLOAT ? arrow::float64()
                                : storage == SQLITE_BLOB  ? arrow::binary()
                                                          : arrow::utf8();
                    fields_[i] = fields_[i]->WithType(type);
                    if (StartColumn(i) != 0) return -1;
                    --unknown_;
                }
            }
            auto status = Append(column, i, storage);
            if (!status.ok()) return Fail(ColumnError(i, status.message().c_str()));
        }
        ++rows_;
        return 0;
    }

    template <typename Builder>
    arrow::Status AppendInteger(arrow::ArrayBuilder* builder, int i, int storage) {
        using Value = typename Builder::value_type;
        Value value;
        if (storage == SQLITE_INTEGER) {
            const int64_t n = sqlite3_column_int64(stmt_, i);
            if (n < static_cast<int64_t>(std::numeric_limits<Value>::min()) ||
                (n >= 0 && static_cast<uint64_t>(n) > std::numeric_limits<Value>::max()))
                return arrow::Status::Invalid("integer out of range");
            value = static_cast<Value>(n);
        } else if (storage == SQLITE_TEXT && std::is_unsigned_v<Value>) {
            // Managed unsigned integers can use decimal TEXT to preserve the entire uint64 range.
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, i));
            const auto* end = text + sqlite3_column_bytes(stmt_, i);
            auto parsed = std::from_chars(text, end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return arrow::Status::Invalid("invalid unsigned value");
        } else {
            return arrow::Status::Invalid("storage type conflict");
        }
        return static_cast<Builder*>(builder)->Append(value);
    }

    arrow::Status Append(Column& column, int i, int storage) {
        auto* b = column.builder.get();
        if (storage == SQLITE_NULL) {
            if (!column.nullable) return arrow::Status::Invalid("unexpected NULL");
            return b->AppendNull();
        }
        switch (column.type) {
            case arrow::Type::INT64:
                if (storage == SQLITE_INTEGER)
                    return static_cast<arrow::Int64Builder*>(b)->Append(sqlite3_column_int64(stmt_, i));
                break;
            case arrow::Type::DOUBLE:
                if (storage == SQLITE_FLOAT || (column.decimal && storage == SQLITE_INTEGER))
                    return static_cast<arrow::DoubleBuilder*>(b)->Append(sqlite3_column_double(stmt_, i));
                break;
            case arrow::Type::STRING:
                if (storage == SQLITE_TEXT) {
                    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, i));
                    return static_cast<arrow::StringBuilder*>(b)->Append(text, sqlite3_column_bytes(stmt_, i));
                }
                break;
            case arrow::Type::BINARY:
            case arrow::Type::FIXED_SIZE_BINARY:
                if (storage == SQLITE_BLOB) {
                    const auto* bytes = static_cast<const uint8_t*>(sqlite3_column_blob(stmt_, i));
                    int size = sqlite3_column_bytes(stmt_, i);
                    if (column.type == arrow::Type::BINARY)
                        return static_cast<arrow::BinaryBuilder*>(b)->Append(bytes, size);
                    auto* fixed = static_cast<arrow::FixedSizeBinaryBuilder*>(b);
                    if (size != fixed->byte_width()) return arrow::Status::Invalid("invalid binary width");
                    return fixed->Append(bytes);
                }
                break;
            case arrow::Type::INT8:
                return AppendInteger<arrow::Int8Builder>(b, i, storage);
            case arrow::Type::INT16:
                return AppendInteger<arrow::Int16Builder>(b, i, storage);
            case arrow::Type::INT32:
                return AppendInteger<arrow::Int32Builder>(b, i, storage);
            case arrow::Type::UINT8:
                return AppendInteger<arrow::UInt8Builder>(b, i, storage);
            case arrow::Type::UINT16:
                return AppendInteger<arrow::UInt16Builder>(b, i, storage);
            case arrow::Type::UINT32:
                return AppendInteger<arrow::UInt32Builder>(b, i, storage);
            case arrow::Type::UINT64:
                return AppendInteger<arrow::UInt64Builder>(b, i, storage);
            case arrow::Type::FLOAT:
                if (storage == SQLITE_FLOAT)
                    return static_cast<arrow::FloatBuilder*>(b)->Append(
                        static_cast<float>(sqlite3_column_double(stmt_, i)));
                break;
            case arrow::Type::BOOL:
                if (storage == SQLITE_INTEGER)
                    return static_cast<arrow::BooleanBuilder*>(b)->Append(sqlite3_column_int64(stmt_, i) != 0);
                break;
            default:
                break;
        }
        return arrow::Status::Invalid("storage type conflict, expected ", b->type()->ToString());
    }

    std::shared_ptr<IDbSession> session_;
    std::unique_ptr<IResultSet> cursor_;
    sqlite3_stmt* stmt_;
    sqlite3* db_;
    arrow::FieldVector fields_;
    std::shared_ptr<const arrow::KeyValueMetadata> metadata_;
    std::vector<Column> columns_;
    std::vector<std::pair<int, DatabaseAggregateInput>> aggregate_inputs_;
    int unknown_ = 0;
    int rows_ = 0;
    int64_t probe_bytes_ = 0;
    int batch_size_ = 1024;
    int64_t limit_ = 0, batch_bytes_ = 0, peak_row_ = 0;
    int old_limit_ = 0;
    bool deferred_ = false;
    arrow::MemoryPool* pool_ = arrow::default_memory_pool();
    std::shared_ptr<arrow::Schema> schema_;
    std::shared_ptr<arrow::RecordBatch> pending_;
    std::shared_ptr<arrow::Buffer> schema_buffer_, buffer_;
    std::atomic<bool> cancelled_{false};
    std::string error_;
};

}  // namespace flowsql::database
