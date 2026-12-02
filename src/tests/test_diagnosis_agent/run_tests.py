"""CTest entry: select an isolated Agent environment at runtime, never at configure time."""

import os
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[3]
python = os.environ.get("FLOWSQL_TEST_AGENT_PYTHON", sys.executable)
environment = dict(os.environ)
if sys.argv[1] != "evaluation":
    environment["PYTHONPATH"] = os.pathsep.join(
        [
            str(root / "src/diagnosis_agent"),
            str(root / "tools"),
            str(Path(__file__).parent),
        ]
    )
mode = sys.argv[1]
if mode == "evaluation":
    command = [
        python,
        str(Path(__file__).with_name("test_real_model.py")),
        *sys.argv[2:],
    ]
elif mode == "contract":
    command = [
        python,
        "-m",
        "unittest",
        "test_contract",
        "test_tools",
        "test_service",
        "test_manual",
    ]
elif mode == "lifecycle":
    command = [python, "-m", "unittest", "test_lifecycle"]
else:
    command = [python, "-m", "unittest", "test_delivery"]
sys.exit(subprocess.call(command, env=environment, cwd=Path(__file__).parent))
