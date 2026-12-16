// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "npm_published_adapter.h"
#include <arrow/compute/api.h>
#include <charconv>
#include <chrono>
#include <stdexcept>
#include "npm_storage_types.h"

namespace flowsql::npm {
namespace {
auto RequiredFields() {
    return arrow::schema({arrow::field("__npm_run_id", arrow::utf8()), arrow::field("session_id", arrow::uint64()),
                          arrow::field("revision", arrow::uint64()), arrow::field("period_start_ns", arrow::int64()),
                          arrow::field("period_end_ns", arrow::int64()),
                          arrow::field("period_complete", arrow::boolean()), arrow::field("is_final", arrow::boolean()),
                          arrow::field("interval_packets_ab", arrow::uint64()),
                          arrow::field("interval_packets_ba", arrow::uint64())});
}
struct PeriodProof {
    std::string run;
    int64_t width, period, closed;
    int operator()(int64_t begin, int64_t end, std::shared_ptr<arrow::RecordBatch>* rows, std::string* error) const {
        auto fail = [&](const std::string& detail) {
            *error = detail;
            return -1;
        };
        const auto& batch = **rows;
        const auto fields = RequiredFields();
        for (const auto& field : fields->fields()) {
            auto column = batch.GetColumnByName(field->name());
            if (!column || !column->type()->Equals(field->type()) || column->null_count())
                return fail("missing or invalid NPM publication field: " + field->name());
        }
        auto runs = std::static_pointer_cast<arrow::StringArray>(batch.GetColumnByName("__npm_run_id"));
        auto starts = std::static_pointer_cast<arrow::Int64Array>(batch.GetColumnByName("period_start_ns"));
        auto ends = std::static_pointer_cast<arrow::Int64Array>(batch.GetColumnByName("period_end_ns"));
        auto complete = std::static_pointer_cast<arrow::BooleanArray>(batch.GetColumnByName("period_complete"));
        auto finals = std::static_pointer_cast<arrow::BooleanArray>(batch.GetColumnByName("is_final"));
        auto sessions = std::static_pointer_cast<arrow::UInt64Array>(batch.GetColumnByName("session_id"));
        auto revisions = std::static_pointer_cast<arrow::UInt64Array>(batch.GetColumnByName("revision"));
        auto ab = std::static_pointer_cast<arrow::UInt64Array>(batch.GetColumnByName("interval_packets_ab"));
        auto ba = std::static_pointer_cast<arrow::UInt64Array>(batch.GetColumnByName("interval_packets_ba"));
        arrow::BooleanBuilder keep;
        auto status = keep.Reserve(batch.num_rows());
        if (!status.ok()) return fail(status.ToString());
        bool metadata = false;
        for (int64_t row = 0; row < batch.num_rows(); ++row) {
            if (runs->GetView(row) != run || !sessions->Value(row) || !revisions->Value(row))
                return fail("NPM row outside published run or invalid revision");
            const auto start = starts->Value(row), stop = ends->Value(row);
            const bool terminal = finals->Value(row) && !ab->Value(row) && !ba->Value(row);
            if (start < 0 || start % period || stop <= start || stop - start != period || stop > closed ||
                start / width < begin || start / width >= end || (!terminal && !complete->Value(row)))
                return fail("NPM row outside complete published periods");
            keep.UnsafeAppend(!terminal);
            metadata |= terminal;
        }
        if (metadata) {
            auto mask = keep.Finish();
            if (!mask.ok()) return fail(mask.status().ToString());
            auto selected = arrow::compute::Filter(*rows, *mask);
            if (!selected.ok()) return fail(selected.status().ToString());
            *rows = selected->record_batch();
        }
        return 0;
    }
};
class NpmAdapter final : public IPublishedDatasetAdapter {
 public:
    explicit NpmAdapter(PublishedSource source) : source_(std::move(source)) {}
    const char* Identity() const override { return "npm.basic.periods"; }
    int ReadProgress(IDatabaseSnapshotSession& session, const PublishedDatasetRequest& request,
                     const std::string& position, PublishedDatasetProgress* output, std::string* error) override {
        const auto& projection = request.projection;
        if (projection.time_column != "period_start_ns" || projection.time_unit_ns != 1) {
            *error = "NPM publication requires period_start_ns in ns";
            return -1;
        }
        for (auto key : {"__npm_run_id", "session_id", "revision"}) {
            if (std::find(projection.identity.begin(), projection.identity.end(), key) == projection.identity.end()) {
                *error = "NPM publication requires run, session and revision identity";
                return -1;
            }
        }
        for (const auto& column : projection.measures) {
            if (column.rfind("interval_", 0) != 0) {
                *error = "NPM publication requires interval measures";
                return -1;
            }
        }
        try {
            const auto& backend = source_.dialect;
            DatabaseBackend dialect;
            if (!ParseBackend(backend, &dialect)) throw std::runtime_error("unsupported NPM publication backend");
            auto quote = [&](const std::string& name) { return QuoteIdentifier(dialect, name); };
            auto relation = [&](const std::string& name) { return quote(source_.schema) + "." + quote(name); };
            auto text = [&](const std::string& name) {
                return (backend == "mysql" ? "BINARY " : "") + quote(name) +
                       (backend == "sqlite"     ? " COLLATE BINARY"
                        : backend == "postgres" ? " COLLATE \"C\""
                                                : "");
            };
            DatabaseParameter run;
            run.kind = DatabaseParameterKind::kString;
            run.data = request.producer_scope.data();
            run.size = request.producer_scope.size();
            auto read = [&](const std::string& sql, const std::vector<DatabaseParameter>& values,
                            std::shared_ptr<arrow::Schema> schema) {
                std::shared_ptr<arrow::RecordBatch> rows;
                if (session.ReadPage(sql.c_str(), values.data(), values.size(), schema, 2, 65536, &rows) != 0)
                    throw std::runtime_error("publication capability unavailable: " + session.LastError());
                return rows;
            };
            auto runs =
                read("SELECT status,metadata_status,expires_at_ns,purge_cursor FROM " + relation("npm_result_runs") +
                         " WHERE " + text("run_id") + "=? LIMIT 2",
                     {run},
                     arrow::schema(
                         {arrow::field("status", arrow::utf8()), arrow::field("metadata_status", arrow::utf8()),
                          arrow::field("expires_at_ns", arrow::int64()), arrow::field("purge_cursor", arrow::utf8())}));
            const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            if (runs->num_rows() != 1 || runs->column(0)->IsNull(0) || runs->column(1)->IsNull(0))
                throw std::runtime_error("NPM run missing or ambiguous");
            auto string = [](const std::shared_ptr<arrow::Array>& array, int64_t row) {
                if (array->IsNull(row)) throw std::runtime_error("NULL publication field");
                return std::static_pointer_cast<arrow::StringArray>(array)->GetString(row);
            };
            const auto status = string(runs->column(0), 0);
            if ((status != "writing" && status != "completed") || string(runs->column(1), 0) != "known" ||
                (!runs->column(3)->IsNull(0) && !string(runs->column(3), 0).empty()) ||
                (!runs->column(2)->IsNull(0) &&
                 std::static_pointer_cast<arrow::Int64Array>(runs->column(2))->Value(0) <= now))
                throw std::runtime_error("NPM run incomplete, expired or purging");
            DatabaseParameter selected_relation;
            selected_relation.kind = DatabaseParameterKind::kString;
            selected_relation.data = request.relation.data();
            selected_relation.size = request.relation.size();
            const auto directory = relation("npm_result_entities") + (backend == "clickhouse" ? " FINAL" : "");
            auto entries = read(
                "SELECT "
                "entity_id,revision_semantics,identity_column,revision_column,schema_canonical,schema_fingerprint,data_"
                "table FROM " +
                    directory + " WHERE " + text("history_relation") + "=? LIMIT 2",
                {selected_relation},
                arrow::schema(
                    {arrow::field("entity_id", arrow::utf8()), arrow::field("revision_semantics", arrow::utf8()),
                     arrow::field("identity_column", arrow::utf8()), arrow::field("revision_column", arrow::utf8()),
                     arrow::field("schema_canonical", arrow::utf8()), arrow::field("schema_fingerprint", arrow::utf8()),
                     arrow::field("data_table", arrow::utf8())}));
            if (entries->num_rows() != 1) throw std::runtime_error("missing or ambiguous NPM publication entity");
            auto entry = [&](int col) { return string(entries->column(col), 0); };
            const auto entity = entry(0);
            if ((entity != "basic_ipv4" && entity != "basic_ipv6") ||
                request.relation != "npm_" + entity + "_history" || entry(1) != "cumulative" ||
                entry(2) != "session_id" || entry(3) != "revision" || entry(4).empty() ||
                Fingerprint(entry(4)) != entry(5) || entry(6) != "npm_" + entity + "_data")
                throw std::runtime_error("invalid NPM publication directory or revision semantics");
            std::vector<DatabaseParameter> values{run, selected_relation};
            std::string sql = "SELECT epoch,position,period_ns,closed_before_ns FROM " +
                              relation("npm_result_progress") + " WHERE " + text("run_id") + "=? AND " +
                              text("relation_name") + "=? AND entity_id='" + entity + "'";
            if (!position.empty()) {
                int64_t n;
                auto parsed = std::from_chars(position.data(), position.data() + position.size(), n);
                if (parsed.ec != std::errc{} || parsed.ptr != position.data() + position.size() || n <= 0 ||
                    std::to_string(n) != position)
                    throw std::runtime_error("invalid publication position");
                DatabaseParameter p;
                p.kind = DatabaseParameterKind::kInt64;
                p.int64_value = n;
                values.push_back(p);
                sql += " AND position=?";
            }
            auto rows =
                read(sql + " ORDER BY position DESC LIMIT 2", values,
                     arrow::schema({arrow::field("epoch", arrow::utf8()), arrow::field("position", arrow::int64()),
                                    arrow::field("period_ns", arrow::int64()),
                                    arrow::field("closed_before_ns", arrow::int64())}));
            if (!rows->num_rows() || (!position.empty() && rows->num_rows() != 1))
                throw std::runtime_error("missing NPM publication capability/position");
            auto integer = [&](int column, int row) {
                if (rows->column(column)->IsNull(row)) throw std::runtime_error("NULL publication field");
                return std::static_pointer_cast<arrow::Int64Array>(rows->column(column))->Value(row);
            };
            const int64_t n = integer(1, 0), period = integer(2, 0), closed = integer(3, 0);
            if (n <= 0 || period <= 0 || closed < 0 || closed % period || request.bucket_ns % period ||
                string(rows->column(0), 0) != request.producer_scope ||
                (rows->num_rows() == 2 && (integer(1, 1) >= n || integer(2, 1) != period || integer(3, 1) >= closed ||
                                           string(rows->column(0), 1) != request.producer_scope)))
                throw std::runtime_error("incompatible or ambiguous NPM publication record");
            output->progress = {request.dataset_id, request.producer_scope, std::to_string(n),
                                closed / request.bucket_ns};
            output->source_period_ns = period;
            output->required = RequiredFields();
            output->constraints = {{"__npm_run_id", "eq", request.producer_scope}};
            output->verify = PeriodProof{request.producer_scope, request.bucket_ns, period, closed};
            output->immutable = true;
            return 0;
        } catch (const std::runtime_error& ex) {
            *error = ex.what();
            return -1;
        }
    }

 private:
    PublishedSource source_;
};
}  // namespace
std::shared_ptr<IPublishedDatasetAdapter> BindNpmPublication(const PublishedSource& source,
                                                             const std::string& contract) {
    if (contract != "npm.basic") return {};
    return std::make_shared<NpmAdapter>(source);
}
}  // namespace flowsql::npm
