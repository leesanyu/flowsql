// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <framework/interfaces/ioperator_contract_catalog.h>
#include <cassert>
#include <common/operator_contract_control.hpp>
#include <iostream>

namespace flowsql::test {
class StaticContractCatalog final : public IOperatorContractCatalog {
 public:
    OperatorComponentContract component;
    int Prepare(const std::vector<OperatorContractDeclaration>&, std::vector<PreparedOperatorContract>*,
                DataSemanticsError*) override {
        assert(false);
        return -1;
    }
    int Commit(const std::vector<PreparedOperatorContract>&, DataSemanticsError*) override {
        assert(false);
        return -1;
    }
    int Lookup(const char* category, const char* name, OperatorComponentContract* out,
               DataSemanticsError* error) override {
        if (component.category != category || component.name != name)
            return dataset::Fail(error, "NOT_FOUND", "fixture contract not found");
        *out = component;
        return 0;
    }
};
inline dataset::Json Call(IQuerier* querier, const char* operation, const dataset::Value& request) {
    dataset::Json response;
    DataSemanticsError error;
    const auto rc = contracts::Control(querier, operation, request, &response, &error);
    if (rc) std::cerr << operation << ": " << error.code << " " << error.field_path << " " << error.message << '\n';
    assert(rc == 0);
    return response;
}
inline dataset::Json Describe(IQuerier* querier, const dataset::Value& locator) {
    using namespace dataset;
    Json request(rapidjson::kObjectType);
    auto& a = request.GetAllocator();
    Value target(rapidjson::kObjectType);
    Set(target, "kind", "channel", a);
    target.AddMember("locator", Copy(locator, a), a);
    request.AddMember("target", target, a);
    return Call(querier, "describe", request);
}
}  // namespace flowsql::test
