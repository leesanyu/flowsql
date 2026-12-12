// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once

#include <common/typedef.h>
#include <functional>

namespace flowsql {

// Optional finite-table capability. The probe may run on an invocation-owned
// observer thread; its captured control state must outlive Work(). An empty
// probe clears the binding. Implementations must stop and reap private workers.
interface IOperatorCancellation {
    virtual ~IOperatorCancellation() = default;
    virtual void SetCancellationProbe(std::function<bool()> probe) = 0;
};

}  // namespace flowsql
