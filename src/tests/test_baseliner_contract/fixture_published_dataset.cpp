// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <common/iplugin.h>
#include <framework/interfaces/idatabase_published_source.h>
#include <charconv>

namespace flowsql::test {
class BatchAdapter final : public IPublishedDatasetAdapter {
 public:
    BatchAdapter(std::string identity, std::string relation)
        : id_(std::move(identity)), relation_(std::move(relation)) {}
    const char* Identity() const override { return id_.c_str(); }
    int ReadProgress(IDatabaseSnapshotSession& session, const PublishedDatasetRequest& request,
                     const std::string& position, PublishedDatasetProgress* output, std::string* error) override {
        auto fail = [&](std::string message) {
            *error = std::move(message);
            return -1;
        };
        const auto& part = request.producer_scope;
        DatabaseParameter key;
        key.kind = DatabaseParameterKind::kString;
        key.data = part.data();
        key.size = part.size();
        std::vector<DatabaseParameter> parameters{key};
        auto sql = "SELECT stamp,epoch,lo,hi FROM " + relation_ + "_published WHERE part=?";
        if (!position.empty()) {
            if (request.contract == "revoke" && ++checks_ == 2) return fail("record revoked");
            DatabaseParameter stamp;
            stamp.kind = DatabaseParameterKind::kInt64;
            if (position.rfind("cut/", 0) != 0) return fail("invalid record");
            const char* end = position.data() + position.size();
            auto parsed = std::from_chars(position.data() + 4, end, stamp.int64_value);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return fail("invalid record");
            parameters.push_back(stamp);
            sql += " AND stamp=?";
        }
        sql += " ORDER BY stamp DESC LIMIT 1";
        auto schema = arrow::schema({arrow::field("stamp", arrow::int64()), arrow::field("epoch", arrow::utf8()),
                                     arrow::field("lo", arrow::int64()), arrow::field("hi", arrow::int64())});
        std::shared_ptr<arrow::RecordBatch> rows;
        if (session.ReadPage(sql.c_str(), parameters.data(), parameters.size(), schema, 1, 4096, &rows))
            return fail(session.LastError());
        if (!rows->num_rows()) return fail("no committed record");
        auto number = [&](int i) { return std::static_pointer_cast<arrow::Int64Array>(rows->column(i))->Value(0); };
        output->progress = {request.dataset_id,
                            std::static_pointer_cast<arrow::StringArray>(rows->column(1))->GetString(0),
                            "cut/" + std::to_string(number(0)), number(3)};
        output->first_bucket = number(2);
        output->immutable = true;
        output->required = arrow::schema({arrow::field("part", arrow::utf8()), arrow::field("origin", arrow::utf8())});
        output->constraints = {{"part", "eq", part}};
        if (request.contract == "unsupported") output->constraints[0].value = int64_t{1};
        output->verify = [part](int64_t, int64_t, std::shared_ptr<arrow::RecordBatch>* batch, std::string* detail) {
            for (const auto* name : {"part", "origin"}) {
                auto values = std::dynamic_pointer_cast<arrow::StringArray>((*batch)->GetColumnByName(name));
                if (!values) {
                    *detail = std::string("missing ") + name;
                    return -1;
                }
                for (int64_t r = 0; r < values->length(); ++r) {
                    if (values->IsNull(r) || values->GetView(r) != part) {
                        *detail = std::string("outside committed ") + name;
                        return -1;
                    }
                }
            }
            return 0;
        };
        return 0;
    }

 private:
    std::string id_, relation_;
    int checks_ = 0;
};
class BatchPlugin final : public IPlugin, public IPublishedDatasetProvider {
 public:
    int Option(const char* opt) override {
        identity_ = opt ? opt : "sales";
        return 0;
    }
    int Load(IQuerier*) override { return 0; }
    int Unload() override { return 0; }
    std::shared_ptr<IPublishedDatasetAdapter> Bind(const PublishedSource& source,
                                                   const std::string& contract) const override {
        if (contract != "fixture" && contract != "alias" && contract != "ambiguous" && contract != "unsupported" &&
            contract != "revoke")
            return {};
        if (source.instance.empty() ||
            source.relation.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
            return {};
        return std::make_shared<BatchAdapter>(identity_, source.relation);
    }

 private:
    std::string identity_;
};
class Duplicate final : public IPublishedDatasetProvider {
 public:
    std::shared_ptr<IPublishedDatasetAdapter> Bind(const PublishedSource& source,
                                                   const std::string& contract) const override {
        if (contract != "ambiguous") return {};
        return std::make_shared<BatchAdapter>("conflict", source.relation);
    }
};
}  // namespace flowsql::test

BEGIN_PLUGIN_REGIST(flowsql::test::BatchPlugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_PUBLISHED_DATASET_PROVIDER, flowsql::IPublishedDatasetProvider)
static flowsql::test::Duplicate other;
registry->Regist(flowsql::IID_PUBLISHED_DATASET_PROVIDER, &other);
END_PLUGIN_REGIST()
