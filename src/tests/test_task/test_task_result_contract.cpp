// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <cassert>
#include <common/task_result_contract.hpp>
#include <fstream>
#include <iostream>

using namespace flowsql;
using namespace flowsql::task_results;

int main() {
    arrow::DoubleBuilder builder;
    assert(builder.AppendValues({1, 2, 3}).ok());
    std::shared_ptr<arrow::Array> values;
    assert(builder.Finish(&values).ok());
    const auto schema = arrow::schema({arrow::field("same", arrow::float64()), arrow::field("same", arrow::float64())});
    TaskResultPublish request;
    request.execution_id = "execution_1";
    request.primary = arrow::Table::Make(schema, {values, values});
    request.analysis.auxiliary = {{"scores", request.primary}, {"loadings", request.primary->Slice(0, 0)}};
    request.analysis.views_json =
        R"([{"view_id":"scatter","kind":"scatter","dataset_id":"scores","mapping":{"x":"f0","y":"f1"},"options":{"reference_lines":[{"axis":"y","value":0,"label":"零线"}]}},{"view_id":"empty","kind":"table","dataset_id":"loadings","mapping":{}}])";
    assert(Validate(request, 4096) > 0);
    auto rejected = [&](const TaskResultPublish& invalid, uint64_t budget = 4096) {
        try {
            Validate(invalid, budget);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    assert(rejected(request, 1));
    auto bad = request;
    bad.analysis.auxiliary.push_back({"primary", request.primary});
    assert(rejected(bad));
    for (
        const auto* view :
        {R"([{"view_id":"a","kind":"scatter","dataset_id":"scores","mapping":{"x":"same","y":"f1"}}])",
         R"([{"view_id":"a","kind":"scatter","dataset_id":"scores","mapping":{"x":"f0"}}])",
         R"([{"view_id":"a","kind":"box","dataset_id":"scores","mapping":{"lower":"f0","q1":"f0","median":"f0","q3":"f1","upper":"f1"}}])",
         R"([{"view_id":"a","kind":"script","dataset_id":"scores","mapping":{}}])",
         R"([{"view_id":"a","kind":"table","dataset_id":"scores","mapping":{},"html":"<script>bad</script>"}])",
         R"([{"view_id":"a","kind":"bar","dataset_id":"missing","mapping":{"x":"f0","y":"f1"}}])",
         R"([{"view_id":"a","kind":"table","dataset_id":"scores","mapping":{},"options":{"url":"https://invalid"}}])",
         R"([{"view_id":"a","kind":"table","dataset_id":"scores","mapping":{},"selection":{"dataset_id":"loadings","source_field":"f0","target_field":"f9"}}])"}) {
        bad = request;
        bad.analysis.views_json = view;
        assert(rejected(bad));
    }
    bad = request;
    bad.analysis.basis_json = "[]";
    assert(rejected(bad));

    // A custom table owner models deleters living inside the unloaded plugin.
    auto lifetime = std::make_shared<int>(0);
    std::weak_ptr<int> weak = lifetime;
    int released = 0;
    AnalysisOutput owned;
    owned.lifetime = lifetime;
    owned.auxiliary.push_back(
        {"table", std::shared_ptr<arrow::Table>(request.primary.get(), [&, held = request.primary](auto*) {
             assert(!weak.expired());
             ++released;
         })});
    lifetime.reset();
    owned = AnalysisOutput{};
    assert(released == 1 && weak.expired());
    lifetime = std::make_shared<int>(0);
    weak = lifetime;
    {
        AnalysisOutput destroyed;
        destroyed.lifetime = lifetime;
        destroyed.auxiliary.push_back(
            {"table", std::shared_ptr<arrow::Table>(request.primary.get(), [&, held = request.primary](auto*) {
                 assert(!weak.expired());
                 ++released;
             })});
        lifetime.reset();
    }
    assert(released == 2 && weak.expired());
    std::ifstream in(std::string(FLOWSQL_SOURCE_ROOT) + "/config/task-results/api.schema.json");
    const auto machine = Parse({std::istreambuf_iterator<char>(in), {}});
    assert(machine["$defs"]["view"]["oneOf"].Size() == 9);
    assert(machine["$defs"].HasMember("manifest") && machine["$defs"].HasMember("save_report_request"));
    std::cout << "task result contract: all assertions passed\n";
}
