// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <common/iplugin.h>
#include <framework/interfaces/idatabase_published_source.h>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace flowsql::retail {
namespace {
constexpr int64_t kMinute = 60000000000LL;
std::shared_ptr<arrow::Schema> Required() {
    return arrow::schema({arrow::field("scope_id", arrow::utf8()), arrow::field("bucket", arrow::int64()),
                          arrow::field("store_id", arrow::int64()), arrow::field("sale_id", arrow::int64()),
                          arrow::field("amount", arrow::float64())});
}
class Adapter final : public IPublishedDatasetAdapter {
 public:
    explicit Adapter(std::string identity) : identity_(std::move(identity)) {}
    const char* Identity() const override { return identity_.c_str(); }
    int ReadProgress(IDatabaseSnapshotSession& session, const PublishedDatasetRequest& request,
                     const std::string& position, PublishedDatasetProgress* output, std::string* error) override {
        *output = {};
        auto fail = [&](const std::string& message) {
            *error = message;
            return -1;
        };
        if (request.relation != "retail_sales_facts" || (!request.schema.empty() && request.schema != "public") ||
            request.bucket_ns != kMinute || request.projection.time_column != "bucket" ||
            request.projection.time_unit_ns != 0)
            return fail("retail requires public.retail_sales_facts and minute bucket_id");
        for (const auto& field : request.projection.identity)
            if (field != "store_id" && field != "sale_id" && field != "bucket" && field != "scope_id")
                return fail("unsupported retail identity column: " + field);
        for (const auto& field : request.projection.measures)
            if (field != "amount") return fail("unsupported retail measure: " + field);
        DatabaseParameter scope;
        scope.kind = DatabaseParameterKind::kString;
        scope.data = request.producer_scope.data();
        scope.size = request.producer_scope.size();
        std::vector<DatabaseParameter> values{scope};
        std::string selection = "p.position=s.head_position";
        if (!position.empty()) {
            constexpr std::string_view prefix = "settlement/";
            int64_t number = 0;
            if (position.rfind(prefix, 0) != 0) return fail("invalid retail position");
            auto parsed = std::from_chars(position.data() + prefix.size(), position.data() + position.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != position.data() + position.size() || number <= 0 ||
                position != std::string(prefix) + std::to_string(number))
                return fail("invalid retail position");
            DatabaseParameter p;
            p.kind = DatabaseParameterKind::kInt64;
            p.int64_value = number;
            values.push_back(p);
            selection = "p.position=?";
        }
        auto schema =
            arrow::schema({arrow::field("epoch", arrow::utf8()), arrow::field("bucket_ns", arrow::int64()),
                           arrow::field("retained", arrow::int64()), arrow::field("head_end", arrow::int64()),
                           arrow::field("position", arrow::int64()), arrow::field("record_epoch", arrow::utf8()),
                           arrow::field("first_bucket", arrow::int64()), arrow::field("closed", arrow::int64()),
                           arrow::field("status", arrow::utf8())});
        const auto sql =
            "SELECT s.epoch,s.bucket_ns,s.first_bucket AS retained,s.closed_before_bucket AS head_end,"
            "p.position,p.epoch AS record_epoch,p.first_bucket,p.closed_before_bucket AS closed,p.status "
            "FROM public.retail_metric_scopes s JOIN public.retail_metric_publications p ON p.scope_id=s.scope_id "
            "WHERE s.scope_id=? AND " +
            selection + " LIMIT 2";
        std::shared_ptr<arrow::RecordBatch> rows;
        if (session.ReadPage(sql.c_str(), values.data(), values.size(), schema, 2, 65536, &rows))
            return fail(session.LastError());
        if (rows->num_rows() != 1) return fail("retail publication missing or ambiguous");
        for (const auto& col : rows->columns())
            if (col->IsNull(0)) return fail("NULL retail publication field");
        auto number = [&](int i) { return std::static_pointer_cast<arrow::Int64Array>(rows->column(i))->Value(0); };
        auto text = [&](int i) { return std::static_pointer_cast<arrow::StringArray>(rows->column(i))->GetString(0); };
        if (text(8) != "committed") return fail("retail publication incomplete or revoked");
        if (text(0).empty() || text(0) != text(5)) return fail("retail publication epoch changed");
        if (number(1) != kMinute || number(2) < 0 || number(3) < number(2) || number(4) <= 0 || number(6) < 0 ||
            number(7) < number(6) || number(7) > number(3))
            return fail("retail publication bounds or bucket width invalid");
        PublishedDatasetProgress proof;
        proof.progress = {request.dataset_id, text(0), "settlement/" + std::to_string(number(4)), number(7)};
        proof.first_bucket = std::max(number(2), number(6));
        if (proof.first_bucket > number(7)) return fail("retail position outside retained history");
        proof.source_period_ns = kMinute;
        proof.required = Required();
        proof.immutable = true;
        proof.constraints = {{"scope_id", "eq", request.producer_scope}};
        proof.verify = [scope = request.producer_scope, required = proof.required](
                           int64_t begin, int64_t end, std::shared_ptr<arrow::RecordBatch>* batch,
                           std::string* detail) {
            auto reject = [&](const std::string& text) {
                *detail = text;
                return -1;
            };
            for (const auto& field : required->fields()) {
                auto col = (*batch)->GetColumnByName(field->name());
                if (!col || !col->type()->Equals(field->type()) || col->null_count())
                    return reject("missing or invalid retail field: " + field->name());
            }
            auto scopes = std::static_pointer_cast<arrow::StringArray>((*batch)->GetColumnByName("scope_id"));
            auto buckets = std::static_pointer_cast<arrow::Int64Array>((*batch)->GetColumnByName("bucket"));
            auto stores = std::static_pointer_cast<arrow::Int64Array>((*batch)->GetColumnByName("store_id"));
            auto sales = std::static_pointer_cast<arrow::Int64Array>((*batch)->GetColumnByName("sale_id"));
            auto amounts = std::static_pointer_cast<arrow::DoubleArray>((*batch)->GetColumnByName("amount"));
            for (int64_t i = 0; i < (*batch)->num_rows(); ++i)
                if (scopes->GetView(i) != scope || buckets->Value(i) < begin || buckets->Value(i) >= end ||
                    stores->Value(i) <= 0 || sales->Value(i) <= 0 || !std::isfinite(amounts->Value(i)) ||
                    amounts->Value(i) < 0)
                    return reject("retail row outside frozen settlement");
            return 0;
        };
        *output = std::move(proof);
        return 0;
    }

 private:
    std::string identity_;
};
class Plugin final : public IPlugin, public IPublishedDatasetProvider {
 public:
    int Option(const char* option) override {
        identity_ = option && option[0] ? option : "retail.settled";
        return identity_.size() > 128 ? -1 : 0;
    }
    int Load(IQuerier*) override { return 0; }
    int Unload() override { return 0; }
    std::shared_ptr<IPublishedDatasetAdapter> Bind(const PublishedSource& source,
                                                   const std::string& contract) const override {
        if (contract != "retail.settled" || source.dialect != "postgres" || source.instance.empty() ||
            source.relation != "retail_sales_facts" || (!source.schema.empty() && source.schema != "public"))
            return {};
        return std::make_shared<Adapter>(identity_);
    }

 private:
    std::string identity_;
};
}  // namespace
}  // namespace flowsql::retail
BEGIN_PLUGIN_REGIST(flowsql::retail::Plugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_PUBLISHED_DATASET_PROVIDER, flowsql::IPublishedDatasetProvider)
END_PLUGIN_REGIST()
