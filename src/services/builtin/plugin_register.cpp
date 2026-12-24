/*
 * Copyright (C) 2026 LIHUO
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 *
 */

#include <common/iplugin.h>
#include <framework/interfaces/ibuiltin_registry.h>

#include "builtin_registry_plugin.h"

BEGIN_PLUGIN_REGIST(flowsql::builtin::BuiltinRegistryPlugin)
____INTERFACE(flowsql::IID_PLUGIN, flowsql::IPlugin)
____INTERFACE(flowsql::IID_BUILTIN_REGISTRY, flowsql::IBuiltinRegistry)
____INTERFACE(flowsql::IID_BLOCK_TRANSFORM_OPERATOR, flowsql::IBlockTransformOperator)
____INTERFACE(flowsql::IID_WINDOW_BATCH_OPERATOR, flowsql::IWindowBatchOperator)
END_PLUGIN_REGIST()
