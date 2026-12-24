// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_SERVICES_BUILTIN_BUILTIN_REGISTRY_PLUGIN_H_
#define _FLOWSQL_SERVICES_BUILTIN_BUILTIN_REGISTRY_PLUGIN_H_

#include <common/iplugin.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/ibuiltin_registry.h>
#include <framework/interfaces/ioperator_contract_catalog.h>
#include <framework/interfaces/istream_window.h>

namespace flowsql {
namespace builtin {

class __attribute__((visibility("default"))) BuiltinRegistryPlugin : public IPlugin,
                                                                     public IBuiltinRegistry,
                                                                     public IBlockTransformOperator,
                                                                     public IWindowBatchOperator {
 public:
    BuiltinRegistryPlugin() = default;
    ~BuiltinRegistryPlugin() override = default;

    // IPlugin
    int Load(IQuerier* querier) override;
    int Unload() override;
    int Start() override;

    // IBuiltinRegistry
    int FindStreamChannelType(const std::string& type, StreamChannelTypeDescriptor* out) override;
    void ListStreamChannelTypes(std::function<void(const StreamChannelTypeDescriptor&)> callback) override;

    void ListBuiltinOperators(std::function<void(const BuiltinOperatorDescriptor&)> callback) override;
    IOperator* CreateBuiltinOperator(const std::string& category, const std::string& name) override;

    // IBlockTransformOperator / IWindowBatchOperator for builtin.passthrough.
    std::string Category() const override { return "builtin"; }
    std::string Name() const override { return "passthrough"; }
    std::string Description() const override { return "Passthrough window batch transform"; }
    int CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** task) override;
    void ReleaseTask(IBlockTransformTask* task) override;
    WindowBatchOperatorCapabilities WindowCapabilities() const override;

 private:
    IQuerier* querier_ = nullptr;
    OperatorComponentContract passthrough_contract_;
};

}  // namespace builtin
}  // namespace flowsql

#endif  // _FLOWSQL_SERVICES_BUILTIN_BUILTIN_REGISTRY_PLUGIN_H_
