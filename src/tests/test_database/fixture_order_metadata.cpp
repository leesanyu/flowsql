// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <common/iplugin.h>
#include <framework/interfaces/imanaged_dataset.h>

namespace flowsql::test {
class OrderMetadata final : public IPlugin, public IManagedDatasetProvider {
 public:
    int Load(IQuerier*) override { return 0; }
    int Unload() override { return 0; }
    const char* Producer() const override { return "retail.orders"; }
    bool Candidate(const ManagedRelation& r) const override {
        return r.dialect == "sqlite" && r.name == "store_totals";
    }
    int Inspect(const ManagedRelation& r, const ManagedCatalogQuery& query, ManagedDatasetMetadata* output,
                DataSemanticsError* error) const override {
        ExplorationResult entries;
        if (query("SELECT report,resource FROM main.report_index WHERE relation=?", {r.name}, &entries)) return -1;
        if (entries.rows.empty()) return 0;
        if (r.fields.size() != 2 || r.fields[0].native_type != "TEXT" || r.fields[1].native_type != "INTEGER") {
            *error = {"SOURCE_CHANGED", "unexpected sales report structure", ""};
            return -1;
        }
        const auto& row = entries.rows.front();
        *output = {Producer(),
                   std::get<std::string>(row[0]),
                   "daily",
                   std::get<std::string>(row[1]),
                   "store:string,units:uint32",
                   arrow::schema(
                       {arrow::field("store", arrow::utf8(), false), arrow::field("units", arrow::uint32(), false)})};
        return 0;
    }
};
}  // namespace flowsql::test
BEGIN_PLUGIN_REGIST(flowsql::test::OrderMetadata)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_MANAGED_DATASET_PROVIDER, flowsql::IManagedDatasetProvider)
END_PLUGIN_REGIST()
