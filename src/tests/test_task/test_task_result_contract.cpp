// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <framework/interfaces/ioperator_cancellation.h>
#include <cassert>
#include <common/task_result_contract.hpp>
#include <fstream>
#include <iostream>
#include <type_traits>

using namespace flowsql;
using namespace flowsql::task_results;
static_assert(std::is_abstract_v<IOperatorCancellation>);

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

    auto extended = request;
    arrow::StringBuilder fields;
    assert(fields.AppendValues({"f0", "f1", "f0"}).ok());
    auto field_ids = fields.Finish().ValueOrDie();
    auto bindings = arrow::Table::Make(
        arrow::schema({arrow::field("x", arrow::utf8()), arrow::field("y", arrow::utf8()),
                       arrow::field("coefficient", arrow::float64()), arrow::field("x_field", arrow::utf8()),
                       arrow::field("y_field", arrow::utf8())}),
        {field_ids, field_ids, values, field_ids, field_ids});
    arrow::TimestampBuilder times(arrow::timestamp(arrow::TimeUnit::MICRO, "Asia/Shanghai"),
                                  arrow::default_memory_pool());
    assert(times.AppendValues({0, 1, 2}).ok());
    auto time_table =
        arrow::Table::Make(arrow::schema({arrow::field("time", times.type()), arrow::field("score", arrow::float64())}),
                           {times.Finish().ValueOrDie(), values});
    extended.analysis.auxiliary.push_back({"bindings", bindings});
    extended.analysis.auxiliary.push_back({"time", time_table});
    extended.analysis.views_json = R"views([
      {"view_id":"ordered","kind":"line","dataset_id":"scores","mapping":{"x":"f0","y":"f1","order":"f0"},
       "filters":[{"field_id":"f0","op":"eq","value":{"type":"float64","value":"1"}}],
       "controls":[{"control_id":"scope","kind":"filter","label":"范围","field_id":"f0","default":0,
          "options":[{"label":"one","value":{"type":"float64","value":"1"},"x_label":"延迟 (ms)"}]}],
       "options":{"x_type":"value","x_min":0,"x_max":1,"y_min":0,"y_max":1,"line_step":"start"}},
      {"view_id":"pairs","kind":"scatter","dataset_id":"scores","mapping":{"x":"f0","y":"f1"},
       "controls":[{"control_id":"x","kind":"mapping","label":"横轴","role":"x","default":0,
          "options":[{"label":"first","value":"f0"},{"label":"second","value":"f1"}]}],
       "selection":{"dataset_id":"primary","source_field":"f0","target_field":"f0",
          "additional_matches":[{"source_field":"f1","target_field":"f1"}],
          "lookup":{"dataset_id":"scores","source_field":"f1","target_field":"f0"}}},
      {"view_id":"correlation","kind":"heatmap","dataset_id":"bindings","mapping":{"x":"f0","y":"f1","value":"f2"},
       "drilldown":{"view_id":"pairs","x_field":"f3","y_field":"f4"}},
      {"view_id":"time","kind":"scatter","dataset_id":"time","mapping":{"x":"f0","y":"f1"},
       "options":{"x_type":"time","time_unit":"us","timezone":"Asia/Shanghai"}}
    ])views";
    assert(Validate(extended, 65536) > 0);
    const auto invalid_extension = [&](auto mutate) {
        auto views = Parse(extended.analysis.views_json, true);
        mutate(views, views.GetAllocator());
        auto invalid = extended;
        invalid.analysis.views_json = Encode(views);
        assert(rejected(invalid, 65536));
    };
    invalid_extension([](auto& v, auto&) { v[0]["controls"][0]["default"].SetInt(1); });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["filters"][0], "op", "sql", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["filters"][0]["value"], "type", "string", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["filters"][0]["value"], "value", "1 trailing", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["filters"][0]["value"], "value", "1e9999", a); });
    invalid_extension([](auto& v, auto& a) {
        auto filter = Copy(v[0]["filters"][0], a);
        v[0]["filters"].PushBack(filter, a);
    });
    invalid_extension([](auto& v, auto& a) {
        auto control = Copy(v[0]["controls"][0], a);
        v[0]["controls"].PushBack(control, a);
    });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["mapping"], "order", "f9", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[0]["options"], "line_step", "smooth", a); });
    invalid_extension([](auto& v, auto&) { v[0]["options"]["x_min"].SetInt(2); });
    invalid_extension([](auto& v, auto& a) { Set(v[1]["controls"][0]["options"][0], "value", "f99", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[1]["controls"][0], "role", "order", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[1]["selection"]["lookup"], "target_field", "f9", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[1]["selection"], "dataset_id", "bindings", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[2]["drilldown"], "view_id", "missing", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[2]["drilldown"], "x_field", "f2", a); });
    invalid_extension([](auto& v, auto& a) { Set(v[3]["options"], "time_unit", "ns", a); });
    invalid_extension([](auto& v, auto&) { v[3]["options"].RemoveMember("timezone"); });
    invalid_extension([](auto& v, auto& a) { Set(v[3], "view_id", "pairs", a); });
    arrow::StringBuilder invalid_fields;
    assert(invalid_fields.AppendValues({"f99", "f0", "f1"}).ok());
    auto invalid_binding = extended;
    for (auto& data : invalid_binding.analysis.auxiliary)
        if (data.dataset_id == "bindings")
            data.table = bindings
                             ->SetColumn(3, bindings->field(3),
                                         std::make_shared<arrow::ChunkedArray>(invalid_fields.Finish().ValueOrDie()))
                             .ValueOrDie();
    assert(rejected(invalid_binding, 65536));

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
