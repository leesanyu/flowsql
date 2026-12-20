// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#ifdef FLOWSQL_AGGREGATE_PROBE
#include <tests/test_task/aggregate_probe.h>
#endif
#include "task_result_store.h"

#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <fcntl.h>
#include <framework/interfaces/iaccess_tools.h>
#include <openssl/evp.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <array>
#include <cmath>
#include <common/task_result_contract.hpp>
#include <filesystem>
#include <fstream>
#include <set>

namespace flowsql::scheduler {
using namespace dataset;
namespace {
void Check(bool ok, const std::string& message) {
    if (!ok) throw AccessError("RESULT_STORAGE_FAILED", message, 500);
}
class Statement {
 public:
    Statement(sqlite3* db, const char* sql) {
        Check(sqlite3_prepare_v2(db, sql, -1, &value_, nullptr) == SQLITE_OK, "prepare result index");
    }
    ~Statement() { sqlite3_finalize(value_); }
    void Bind(int n, const std::string& value) {
        Check(sqlite3_bind_text(value_, n, value.data(), value.size(), SQLITE_TRANSIENT) == SQLITE_OK,
              "bind result index");
    }
    void Bind(int n, int64_t value) { Check(sqlite3_bind_int64(value_, n, value) == SQLITE_OK, "bind result integer"); }
    bool Next() {
        const auto rc = sqlite3_step(value_);
        Check(rc == SQLITE_ROW || rc == SQLITE_DONE, "read/write result index");
        return rc == SQLITE_ROW;
    }
    std::string Text(int n) const {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(value_, n));
        return text ? std::string(text, sqlite3_column_bytes(value_, n)) : "";
    }
    int64_t Number(int n) const { return sqlite3_column_int64(value_, n); }

 private:
    sqlite3_stmt* value_ = nullptr;
};
void Sql(sqlite3* db, const char* sql) {
    Check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK, "result index transaction");
}
template <typename T>
T Arrow(arrow::Result<T> value) {
    if (!value.ok()) throw AccessError("RESULT_UNAVAILABLE", value.status().ToString(), 503);
    return std::move(value).ValueUnsafe();
}
std::string File(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw AccessError("RESULT_UNAVAILABLE", "saved dataset is unavailable", 503);
    return {std::istreambuf_iterator<char>(file), {}};
}
std::string BlobPath(const TaskResultStorageOptions& options, const std::string& result, const std::string& dataset) {
    return options.directory + "/" + result + "_" + dataset + ".arrow";
}
std::string Serialize(const arrow::Table& table) {
    auto stream = Arrow(arrow::io::BufferOutputStream::Create());
    auto writer = Arrow(arrow::ipc::MakeStreamWriter(stream, table.schema()));
    Check(writer->WriteTable(table).ok() && writer->Close().ok(), "serialize dataset");
    return Arrow(stream->Finish())->ToString();
}
void Save(const std::string& path, const std::string& content) {
    const auto temporary = path + ".pending";
    const int fd = open(temporary.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    Check(fd >= 0, "create private dataset");
    size_t offset = 0;
    while (offset < content.size()) {
        const auto n = write(fd, content.data() + offset, content.size() - offset);
        if (n <= 0) {
            close(fd);
            throw AccessError("RESULT_STORAGE_FAILED", "write private dataset", 500);
        }
        offset += n;
    }
    const bool synced = fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    Check(synced && closed, "sync private dataset");
    Check(rename(temporary.c_str(), path.c_str()) == 0, "publish private dataset");
}
std::string Logical(const arrow::DataType& type) {
    if (arrow::is_integer(type.id()) || arrow::is_floating(type.id()) || arrow::is_decimal(type.id())) return "number";
    return "string";
}
Value Cell(const std::shared_ptr<arrow::Scalar>& scalar, Alloc& a) {
    if (!scalar->is_valid) return Value();
    const auto type = scalar->type->id();
    std::string tag = "string", value = scalar->ToString();
    if (arrow::is_signed_integer(type) || (arrow::is_unsigned_integer(type) && type != arrow::Type::UINT64))
        tag = "int64";
    if (type == arrow::Type::UINT64) tag = "decimal";
    if (arrow::is_floating(type)) {
        tag = "float64";
        if (value == "nan" || value == "inf" || value == "-inf")
            throw AccessError("RESULT_VALUE_INVALID", "nonfinite result cell", 422);
    }
    if (arrow::is_decimal(type)) tag = "decimal";
    if (arrow::is_binary_like(type) && type != arrow::Type::STRING && type != arrow::Type::LARGE_STRING) {
        const auto& binary = static_cast<const arrow::BaseBinaryScalar&>(*scalar);
        tag = "binary_hex";
        value = Hex(binary.value->data(), binary.value->size());
    }
    Value cell(rapidjson::kObjectType);
    Set(cell, "type", tag, a);
    Set(cell, "value", value, a);
    return cell;
}
uint64_t Number(const Value& request, const char* name, uint64_t fallback, uint64_t maximum) {
    if (!request.HasMember(name)) return fallback;
    if (!request[name].IsUint64() || request[name].GetUint64() > maximum)
        throw AccessError("INVALID_REQUEST", std::string("invalid ") + name);
    return request[name].GetUint64();
}
const Value& Dataset(const Value& manifest, const std::string& id) {
    for (const auto& item : manifest["datasets"].GetArray())
        if (Get(item, "dataset_id") == id) return item;
    throw AccessError("RESULT_NOT_FOUND", "dataset does not belong to result", 404);
}
Value Summary(const Value& manifest, Alloc& a) {
    Value result(rapidjson::kObjectType);
    for (const auto* key : {"result_id", "statement_index", "stage_index", "producer", "created_at_ms", "expires_at_ms",
                            "state", "content_sha256"})
        result.AddMember(Value(key, a), Copy(manifest[key], a), a);
    return result;
}
}  // namespace

TaskResultStore::TaskResultStore(TaskResultStorageOptions options) : options_(std::move(options)) {
    task_results::Require(
        !options_.directory.empty() && options_.task_bytes && options_.total_bytes && options_.retention_ms,
        "invalid result storage options");
    std::filesystem::create_directories(options_.directory);
    Check(chmod(options_.directory.c_str(), 0700) == 0, "private result directory permissions");
    lock_ = open((options_.directory + "/.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_ < 0 || flock(lock_, LOCK_EX | LOCK_NB) != 0) {
        if (lock_ >= 0) close(lock_);
        throw AccessError("RESULT_STORAGE_BUSY", "result directory is already owned", 409);
    }
    try {
        Check(sqlite3_open((options_.directory + "/index.sqlite").c_str(), &db_) == SQLITE_OK, "open result index");
        Sql(db_,
            "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; CREATE TABLE IF NOT EXISTS results(id TEXT PRIMARY KEY, "
            "execution TEXT NOT NULL, statement_idx INTEGER NOT NULL, stage_idx INTEGER NOT NULL, expires INTEGER NOT "
            "NULL, bytes INTEGER NOT NULL, manifest TEXT NOT NULL, digest TEXT NOT NULL, retired INTEGER NOT NULL "
            "DEFAULT 0, UNIQUE(execution,statement_idx,stage_idx)); CREATE TABLE IF NOT EXISTS leases(id TEXT PRIMARY "
            "KEY,result TEXT NOT NULL,expires INTEGER NOT NULL);");
        const auto pages = std::max<uint64_t>(32, options_.total_bytes / 4096 + 32);
        Sql(db_, ("PRAGMA max_page_count=" + std::to_string(pages) + "; PRAGMA journal_size_limit=1048576;").c_str());
        // A previous crash can leave uncommitted Arrow files, never a partially ready manifest.
        std::set<std::string> retained;
        Statement rows(db_, "SELECT id,manifest FROM results WHERE bytes>0");
        while (rows.Next()) {
            const auto manifest = task_results::Parse(rows.Text(1));
            for (const auto& item : manifest["datasets"].GetArray())
                retained.insert(rows.Text(0) + "_" + Get(item, "dataset_id") + ".arrow");
        }
        for (const auto& entry : std::filesystem::directory_iterator(options_.directory)) {
            const auto name = entry.path().filename().string();
            if (entry.is_regular_file() && (entry.path().extension() == ".pending" ||
                                            (entry.path().extension() == ".arrow" && !retained.count(name))))
                std::filesystem::remove(entry.path());
        }
        Cleanup();
    } catch (...) {
        sqlite3_close(db_);
        close(lock_);
        throw;
    }
}
TaskResultStore::~TaskResultStore() {
    sqlite3_close(db_);
    if (lock_ >= 0) close(lock_);
}
void TaskResultStore::Cleanup() {
    Statement expired(db_, "DELETE FROM leases WHERE expires<=?");
    expired.Bind(1, options_.clock());
    expired.Next();
    Statement results(db_,
                      "SELECT id,manifest FROM results WHERE bytes>0 AND (expires<=? OR retired=1) AND NOT "
                      "EXISTS(SELECT 1 FROM leases WHERE result=results.id)");
    results.Bind(1, options_.clock());
    while (results.Next()) {
        const auto manifest = task_results::Parse(results.Text(1));
        for (const auto& item : manifest["datasets"].GetArray())
            std::filesystem::remove(BlobPath(options_, results.Text(0), Get(item, "dataset_id")));
        Statement released(db_, "UPDATE results SET bytes=0 WHERE id=?");
        released.Bind(1, results.Text(0));
        released.Next();
    }
}
Json TaskResultStore::Manifest(const std::string& execution, const std::string& result) {
    Statement row(db_, "SELECT manifest,digest,expires,retired FROM results WHERE id=? AND execution=?");
    row.Bind(1, result);
    row.Bind(2, execution);
    if (!row.Next()) throw AccessError("RESULT_NOT_FOUND", "result does not belong to task", 404);
    const auto text = row.Text(0);
    if (Hash(text) != row.Text(1)) throw AccessError("RESULT_UNAVAILABLE", "result manifest checksum failed", 503);
    auto manifest = task_results::Parse(text);
    Set(manifest, "state", row.Number(2) <= options_.clock() || row.Number(3) ? "expired" : "ready",
        manifest.GetAllocator());
    return manifest;
}
std::shared_ptr<arrow::Table> TaskResultStore::Load(const Value& manifest, const std::string& id) {
    const auto& data = Dataset(manifest, id);
    const auto bytes = File(BlobPath(options_, Get(manifest, "result_id"), id));
    if (Hash(bytes) != Get(data, "content_sha256"))
        throw AccessError("RESULT_UNAVAILABLE", "dataset checksum failed", 503);
    const auto buffer = arrow::Buffer::FromString(bytes);
    auto reader = Arrow(arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(buffer)));
    auto table = Arrow(reader->ToTable());
    if (!table->ValidateFull().ok() || table->num_rows() != data["row_count"].GetInt64())
        throw AccessError("RESULT_UNAVAILABLE", "saved dataset shape failed validation", 503);
    return table;
}
StagedResultSnapshot::~StagedResultSnapshot() {
    if (!path.empty() && stream) unlink(path.c_str());
}
std::unique_ptr<StagedResultSnapshot> TaskResultStore::Snapshot() {
    auto snapshot = std::make_unique<StagedResultSnapshot>();
    snapshot->path = options_.directory + "/" + Token() + ".pending";
    snapshot->limit = std::min(options_.task_bytes, options_.total_bytes);
    return snapshot;
}

arrow::Status StagedResultSnapshot::Append(const std::shared_ptr<arrow::RecordBatch>& batch) {
    if (!writer) {
        const auto fd = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0) return arrow::Status::IOError("RESULT_STORAGE_FAILED: create snapshot");
        ARROW_ASSIGN_OR_RAISE(stream, arrow::io::FileOutputStream::Open(fd));
        ARROW_ASSIGN_OR_RAISE(writer, arrow::ipc::MakeStreamWriter(stream, batch->schema()));
    }
    ARROW_RETURN_NOT_OK(writer->WriteRecordBatch(*batch));
    ARROW_ASSIGN_OR_RAISE(auto position, stream->Tell());
    bytes = position;
    rows += batch->num_rows();
    if (bytes > limit) return arrow::Status::CapacityError("RESULT_LIMIT: result storage quota exceeded");
    return arrow::Status::OK();
}

int TaskResultStore::PublishSnapshot(const TaskResultPublish& request, StagedResultSnapshot& staged,
                                     std::string* output, std::string* error) {
    try {
        Check(staged.writer->Close().ok(), "finish snapshot");
        staged.bytes = Arrow(staged.stream->Tell());
        Check(fsync(staged.stream->file_descriptor()) == 0 && staged.stream->Close().ok(), "sync snapshot");
        std::ifstream file(staged.path, std::ios::binary);
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        Check(hash && EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) == 1, "start snapshot digest");
        std::array<char, 32768> chunk;
        uint64_t total = 0;
        while (file.read(chunk.data(), chunk.size()) || file.gcount()) {
            total += file.gcount();
            Check(EVP_DigestUpdate(hash.get(), chunk.data(), file.gcount()) == 1, "update snapshot digest");
        }
        unsigned char bytes[EVP_MAX_MD_SIZE];
        unsigned size;
        Check(file.eof() && total == staged.bytes && EVP_DigestFinal_ex(hash.get(), bytes, &size) == 1,
              "snapshot digest");
        staged.digest = Hex(bytes, size);
    } catch (const std::exception& e) {
        *error = e.what();
        return -1;
    }
    return PublishResult(request, &staged, output, error);
}

int TaskResultStore::Publish(const TaskResultPublish& request, std::string* output, std::string* error) {
    return PublishResult(request, nullptr, output, error);
}
int TaskResultStore::PublishResult(const TaskResultPublish& request, StagedResultSnapshot* staged, std::string* output,
                                   std::string* error) {
#ifdef FLOWSQL_AGGREGATE_PROBE
    testing::Timer timer{testing::Probe().snapshot_ms};
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    output->clear();
    error->clear();
    std::vector<std::string> created;
    try {
        task_results::Validate(request, options_.task_bytes);
        Cleanup();
        const auto tables = task_results::Tables(request);
        const auto result = Hash(request.execution_id + ":" + std::to_string(request.statement_index) + ":" +
                                 std::to_string(request.stage_index));
        std::map<std::string, std::string> blobs;
        uint64_t bytes = staged ? staged->bytes : 0;
        for (const auto& [id, table] : tables) {
            if (staged && id == "primary") continue;
            blobs[id] = Serialize(*table);
            bytes += blobs[id].size();
        }
        Json manifest(rapidjson::kObjectType);
        auto& a = manifest.GetAllocator();
        Set(manifest, "result_id", result, a);
        Set(manifest, "execution_id", request.execution_id, a);
        manifest.AddMember("statement_index", request.statement_index, a)
            .AddMember("stage_index", request.stage_index, a);
        Set(manifest, "producer", request.producer, a);
        Set(manifest, "state", "ready", a);
        // Copy parsed values into the manifest's allocator; temporary Documents cannot own published members.
        Set(manifest, "basis", Copy(task_results::Parse(request.analysis.basis_json), a), a);
        Set(manifest, "views", Copy(task_results::Parse(request.analysis.views_json, true), a), a);
        Set(manifest, "context", Copy(task_results::Parse(request.context_json), a), a);
        Value datasets(rapidjson::kArrayType);
        for (const auto& [id, table] : tables) {
            Value data(rapidjson::kObjectType), fields(rapidjson::kArrayType);
            Set(data, "dataset_id", id, a);
            Set(data, "role", id == "primary" ? "primary" : "auxiliary", a);
            const bool streamed = staged && id == "primary";
            Set(data, "content_sha256", streamed ? staged->digest : Hash(blobs.at(id)), a);
            data.AddMember("row_count", streamed ? staged->rows : table->num_rows(), a);
            for (int i = 0; i < table->num_columns(); ++i) {
                const auto field = table->field(i);
                Value f(rapidjson::kObjectType);
                Set(f, "field_id", "f" + std::to_string(i), a);
                Set(f, "name", field->name(), a);
                Set(f, "arrow_type", field->type()->ToString(), a);
                Set(f, "logical_type", Logical(*field->type()), a);
                f.AddMember("nullable", field->nullable(), a);
                for (const auto* key : {"unit", "null_meaning"}) {
                    const auto metadata = field->metadata();
                    const auto value =
                        metadata ? metadata->Get(key) : arrow::Result<std::string>(arrow::Status::KeyError(key));
                    Set(f, key, value.ok() ? *value : "", a);
                }
                fields.PushBack(f, a);
            }
            data.AddMember("fields", fields, a);
            datasets.PushBack(data, a);
        }
        manifest.AddMember("datasets", datasets, a);
        const auto digest = Hash(Canonical(manifest));
        Statement existing(db_, "SELECT id FROM results WHERE id=?");
        existing.Bind(1, result);
        if (existing.Next()) {
            const auto saved = Manifest(request.execution_id, result);
            if (Get(saved, "content_sha256") != digest)
                throw AccessError("RESULT_CONFLICT", "execution stage already published different content", 409);
            *output = Encode(saved);
            return 0;
        }
        Set(manifest, "content_sha256", digest, a);
        manifest.AddMember("created_at_ms", options_.clock(), a)
            .AddMember("expires_at_ms", options_.clock() + static_cast<int64_t>(options_.retention_ms), a);
        const auto encoded = Encode(manifest);
        bytes += encoded.size();
        Statement usage(db_,
                        "SELECT COALESCE(SUM(CASE WHEN bytes>0 THEN bytes ELSE length(manifest) END),0),"
                        "COALESCE(SUM(CASE WHEN execution=? THEN CASE WHEN bytes>0 THEN bytes ELSE length(manifest) "
                        "END ELSE 0 END),0) FROM results");
        usage.Bind(1, request.execution_id);
        usage.Next();
        if (bytes + usage.Number(0) > options_.total_bytes || bytes + usage.Number(1) > options_.task_bytes)
            throw AccessError("RESULT_LIMIT", "result storage quota exceeded", 413);
        if (staged) {
            auto path = BlobPath(options_, result, "primary");
            created.push_back(path);
            Check(rename(staged->path.c_str(), path.c_str()) == 0, "publish snapshot");
            staged->path.clear();
        }
        for (const auto& [id, blob] : blobs) {
            const auto path = BlobPath(options_, result, id);
            created.push_back(path);
            Save(path, blob);
        }
        const int directory = open(options_.directory.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        const bool synced = directory >= 0 && fsync(directory) == 0;
        if (directory >= 0) close(directory);
        Check(synced, "sync result directory");
        Statement insert(db_,
                         "INSERT INTO results(id,execution,statement_idx,stage_idx,expires,bytes,manifest,digest) "
                         "VALUES(?,?,?,?,?,?,?,?)");
        insert.Bind(1, result);
        insert.Bind(2, request.execution_id);
        insert.Bind(3, request.statement_index);
        insert.Bind(4, request.stage_index);
        insert.Bind(5, options_.clock() + static_cast<int64_t>(options_.retention_ms));
        insert.Bind(6, bytes);
        insert.Bind(7, encoded);
        insert.Bind(8, Hash(encoded));
        insert.Next();
#ifdef FLOWSQL_AGGREGATE_PROBE
        ++testing::Probe().snapshots;
        testing::Probe().bytes += bytes;
#endif
        *output = encoded;
        return 0;
    } catch (const std::exception& exception) {
        for (const auto& path : created) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            if (ec) *error += "dataset cleanup failed: " + ec.message() + "; ";
            std::filesystem::remove(path + ".pending", ec);
            if (ec) *error += "pending cleanup failed: " + ec.message() + "; ";
        }
        *error += exception.what();
        return -1;
    }
}

Json TaskResultStore::Dispatch(const std::string& operation, const Value& request) {
    const auto execution = Get(request, "execution_id");
    task_results::Require(task_results::Identifier(execution), "execution identity required");
    if (operation == "list" || operation == "retire" || operation == "cleanup") {
        task_results::Keys(request, {"execution_id"});
        if (operation == "cleanup") return Json(rapidjson::kObjectType);
        if (operation == "retire") {
            Statement retired(db_, "UPDATE results SET retired=1 WHERE execution=?");
            retired.Bind(1, execution);
            retired.Next();
            Cleanup();
        }
        Json output(rapidjson::kObjectType);
        Value items(rapidjson::kArrayType);
        Statement rows(db_, "SELECT id FROM results WHERE execution=? ORDER BY statement_idx,stage_idx");
        rows.Bind(1, execution);
        while (rows.Next())
            items.PushBack(Summary(Manifest(execution, rows.Text(0)), output.GetAllocator()), output.GetAllocator());
        output.AddMember("results", items, output.GetAllocator());
        return output;
    }
    const auto result = Get(request, "result_id");
    task_results::Require(task_results::Identifier(result), "result identity required");
    auto manifest = Manifest(execution, result);
    if (operation == "describe") {
        task_results::Keys(request, {"execution_id", "result_id"});
        return manifest;
    }
    if (operation == "lease") {
        task_results::Keys(request, {"execution_id", "result_id", "action", "ttl_ms", "lease_id"});
        Json output(rapidjson::kObjectType);
        if (Get(request, "action") == "release") {
            Statement release(db_, "DELETE FROM leases WHERE id=? AND result=?");
            release.Bind(1, Get(request, "lease_id"));
            release.Bind(2, result);
            release.Next();
            Cleanup();
            output.AddMember("released", true, output.GetAllocator());
            return output;
        }
        task_results::Require(Get(request, "action") == "acquire", "unknown lease action");
        if (Get(manifest, "state") != "ready") throw AccessError("RESULT_EXPIRED", "result expired", 410);
        const auto ttl = Number(request, "ttl_ms", 60000, 300000);
        task_results::Require(ttl > 0, "positive lease duration required");
        const auto lease = Token();
        Statement acquire(db_, "INSERT INTO leases VALUES(?,?,?)");
        acquire.Bind(1, lease);
        acquire.Bind(2, result);
        acquire.Bind(3, options_.clock() + ttl);
        acquire.Next();
        Set(output, "lease_id", lease, output.GetAllocator());
        output.AddMember("expires_at_ms", options_.clock() + static_cast<int64_t>(ttl), output.GetAllocator());
        return output;
    }
    task_results::Require(operation == "read" || operation == "select", "unknown result operation");
    task_results::Keys(
        request, operation == "read"
                     ? std::set<std::string>{"execution_id", "result_id", "dataset_id", "offset", "limit", "lease_id"}
                     : std::set<std::string>{"execution_id", "result_id", "dataset_id", "offset", "limit", "lease_id",
                                             "view_id", "row_indices", "conditions"});
    if (request.HasMember("lease_id")) {
        Statement lease(db_, "SELECT 1 FROM leases WHERE id=? AND result=? AND expires>?");
        lease.Bind(1, Get(request, "lease_id"));
        lease.Bind(2, result);
        lease.Bind(3, options_.clock());
        if (!lease.Next()) throw AccessError("RESULT_EXPIRED", "lease invalid or expired", 410);
    } else if (Get(manifest, "state") != "ready")
        throw AccessError("RESULT_EXPIRED", "result expired", 410);
    const auto id = Get(request, "dataset_id");
    task_results::Require(task_results::Identifier(id), "dataset identity required");
    auto table = Load(manifest, id);
    const auto offset = Number(request, "offset", 0, UINT64_MAX), limit = Number(request, "limit", 100, 1000);
    task_results::Require(limit > 0, "positive page limit required");
    Json output(rapidjson::kObjectType);
    auto& a = output.GetAllocator();
    std::set<uint64_t> indices;
    if (request.HasMember("row_indices")) {
        task_results::Require(request["row_indices"].IsArray() && request["row_indices"].Size() <= 5000,
                              "invalid row selection");
        for (const auto& row : request["row_indices"].GetArray()) {
            task_results::Require(row.IsUint64(), "invalid row identity");
            indices.insert(row.GetUint64());
        }
    }
    std::set<std::string> members;
    std::vector<int> target_columns;
    const auto member_key = [](const std::shared_ptr<arrow::Table>& data, const std::vector<int>& columns,
                               int64_t row) {
        Json tuple(rapidjson::kArrayType);
        for (const auto column : columns)
            tuple.PushBack(Cell(Arrow(data->column(column)->GetScalar(row)), tuple.GetAllocator()),
                           tuple.GetAllocator());
        return Canonical(tuple);
    };
    if (request.HasMember("view_id")) {
        const Value* selected = nullptr;
        for (const auto& view : manifest["views"].GetArray())
            if (Get(view, "view_id") == Get(request, "view_id")) selected = &view;
        task_results::Require(selected && selected->HasMember("selection"), "view has no member selection");
        auto source = Load(manifest, Get(*selected, "dataset_id"));
        const auto& mapping = (*selected)["selection"];
        const auto first_target = Get(mapping, "dataset_id");
        const bool lookup = mapping.HasMember("lookup") && Get(mapping["lookup"], "dataset_id") == id;
        task_results::Require(id == first_target || lookup, "view selection does not target dataset");
        auto target = lookup ? Load(manifest, first_target) : table;
        std::vector<int> source_columns{task_results::FieldIndex(*source, Get(mapping, "source_field"))};
        target_columns.push_back(task_results::FieldIndex(*target, Get(mapping, "target_field")));
        if (mapping.HasMember("additional_matches"))
            for (const auto& pair : mapping["additional_matches"].GetArray()) {
                source_columns.push_back(task_results::FieldIndex(*source, Get(pair, "source_field")));
                target_columns.push_back(task_results::FieldIndex(*target, Get(pair, "target_field")));
            }
        for (const auto row : indices) {
            task_results::Require(row < static_cast<uint64_t>(source->num_rows()), "selection row out of range");
            members.insert(member_key(source, source_columns, row));
        }
        if (lookup) {
            const auto& join = mapping["lookup"];
            const std::vector<int> source_key{task_results::FieldIndex(*target, Get(join, "source_field"))};
            std::set<std::string> resolved;
            for (int64_t row = 0; row < target->num_rows(); ++row)
                if (members.count(member_key(target, target_columns, row)))
                    resolved.insert(member_key(target, source_key, row));
            members = std::move(resolved);
            target_columns = {task_results::FieldIndex(*table, Get(join, "target_field"))};
        }
    } else {
        for (const auto row : indices)
            task_results::Require(row < static_cast<uint64_t>(table->num_rows()), "selection row out of range");
    }
    if (request.HasMember("conditions"))
        task_results::Require(request["conditions"].IsArray() && request["conditions"].Size() <= 8,
                              "invalid conditions");
    Value rows(rapidjson::kArrayType), row_ids(rapidjson::kArrayType);
    uint64_t total = 0, page_bytes = 0;
    for (int64_t row = 0; row < table->num_rows(); ++row) {
        if (operation == "select") {
            if (request.HasMember("view_id")) {
                if (!members.count(member_key(table, target_columns, row))) continue;
            } else if (request.HasMember("row_indices") && !indices.count(row))
                continue;
            bool match = true;
            if (request.HasMember("conditions"))
                for (const auto& condition : request["conditions"].GetArray()) {
                    task_results::Keys(condition, {"field_id", "op", "value"});
                    task_results::Require(condition.HasMember("value"), "condition value required");
                    const auto column = task_results::FieldIndex(*table, Get(condition, "field_id"));
                    const auto cell = Cell(Arrow(table->column(column)->GetScalar(row)), a);
                    const auto& value = condition["value"];
                    const auto op = Get(condition, "op");
                    task_results::Require(op == "eq" || op == "gte" || op == "lte", "unknown condition");
                    if (op == "eq")
                        match = match && Canonical(cell) == Canonical(value);
                    else {
                        task_results::Require(
                            value.IsObject() && (Get(value, "type") == "int64" || Get(value, "type") == "float64" ||
                                                 Get(value, "type") == "decimal"),
                            "numeric typed range required");
                        if (cell.IsNull())
                            match = false;
                        else {
                            task_results::Require(Get(cell, "type") != "string" && Get(cell, "type") != "binary_hex",
                                                  "numeric field required");
                            size_t used = 0;
                            const auto bound_text = Get(value, "value");
                            const auto bound = std::stold(bound_text, &used);
                            task_results::Require(used == bound_text.size() && std::isfinite(bound),
                                                  "invalid range bound");
                            const auto number = std::stold(Get(cell, "value"));
                            match = match && (op == "gte" ? number >= bound : number <= bound);
                        }
                    }
                }
            if (!match) continue;
        }
        const auto ordinal = total++;
        if (ordinal < offset || rows.Size() >= limit) continue;
        Value cells(rapidjson::kArrayType);
        for (int column = 0; column < table->num_columns(); ++column)
            cells.PushBack(Cell(Arrow(table->column(column)->GetScalar(row)), a), a);
        page_bytes += Encode(cells).size();
        if (page_bytes > 1000000) throw AccessError("RESULT_PAGE_LIMIT", "page exceeds 1 MiB; request fewer rows", 413);
        rows.PushBack(cells, a);
        row_ids.PushBack(row, a);
    }
    Set(output, "result_id", result, a);
    Set(output, "dataset_id", id, a);
    Set(output, "content_sha256", Get(Dataset(manifest, id), "content_sha256"), a);
    const bool has_more = offset < total && rows.Size() < total - offset;
    output.AddMember("fields", Copy(Dataset(manifest, id)["fields"], a), a)
        .AddMember("rows", rows, a)
        .AddMember("row_indices", row_ids, a)
        .AddMember("total_rows", total, a)
        .AddMember("offset", offset, a)
        .AddMember("has_more", has_more, a);
    if (Encode(output).size() > 1024 * 1024) throw AccessError("RESULT_PAGE_LIMIT", "page exceeds 1 MiB", 413);
    return output;
}
int32_t TaskResultStore::Query(const std::string& operation, const std::string& request, std::string* response) {
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        auto parsed = task_results::Parse(request);
        Cleanup();
        *response = Encode(Dispatch(operation, parsed));
        return 0;
    } catch (const std::exception& exception) {
        const auto* issue = dynamic_cast<const AccessError*>(&exception);
        Json error(rapidjson::kObjectType), detail(rapidjson::kObjectType);
        Set(detail, "code", issue ? issue->code : "INVALID_REQUEST", error.GetAllocator());
        Set(detail, "message", exception.what(), error.GetAllocator());
        error.AddMember("error", detail, error.GetAllocator());
        *response = Encode(error);
        return issue ? issue->status : 400;
    }
}
}  // namespace flowsql::scheduler
