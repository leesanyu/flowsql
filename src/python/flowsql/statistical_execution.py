# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""HTTP invocation ownership for the standard statistical child process."""
import json
from pathlib import Path
import sys

from .statistical_process import run_process


async def execute_statistical(op, input_path, request):
    output = input_path.removesuffix('_in') + '_out'
    try:
        raw = await run_process([sys.executable, '-m', 'flowsql.statistical_child', op.identity(), input_path,
                                 json.dumps(dict(op._config), ensure_ascii=False)],
                                input_path, request.is_disconnected)
        return json.loads(raw)
    except BaseException:
        # The child has been reaped by run_process before any file is removed.
        for path in [Path(output), *(Path(output + '_' + str(i)) for i in range(32))]:
            path.unlink(missing_ok=True)
        raise
