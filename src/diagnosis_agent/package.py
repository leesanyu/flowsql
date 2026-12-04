"""Reproducible self-contained source distribution; copies canonical sources only."""

import argparse
import gzip
import hashlib
import io
import json
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def build(output):
    base = ROOT / "src/diagnosis_agent"
    files = {
        "pyproject.toml": (base / "pyproject.toml").read_bytes(),
        "diagnosis_models.py": (ROOT / "tools/diagnosis_models.py").read_bytes(),
    }
    for path in sorted((base / "flowsql_diagnosis_agent").glob("*.py")):
        files[str(path.relative_to(base))] = path.read_bytes()
    resources = "flowsql_diagnosis_agent/resources/"
    for directory, pattern in [
        ("skills", "*.md"),
        ("config/diagnosis-skills", "catalog.json"),
        ("config/diagnosis-skills", "models*.json"),
        ("config/diagnosis-agent", "*.json"),
        ("config/agent-data-access", "api.schema.json"),
        ("config/diagnosis-artifacts", "api.schema.json"),
    ]:
        for path in sorted((ROOT / directory).rglob(pattern)):
            files[resources + str(path.relative_to(ROOT))] = path.read_bytes()
    manifest = {
        name: hashlib.sha256(content).hexdigest()
        for name, content in sorted(files.items())
    }
    files["manifest.json"] = json.dumps(manifest, sort_keys=True, indent=2).encode()
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as archive:
        for name, content in sorted(files.items()):
            info = tarfile.TarInfo("flowsql-diagnosis-agent/" + name)
            info.size, info.mode, info.mtime = len(content), 0o644, 0
            archive.addfile(info, io.BytesIO(content))
    result = gzip.compress(buffer.getvalue(), mtime=0)
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    Path(output).write_bytes(result)
    return {"sha256": hashlib.sha256(result).hexdigest(), "files": manifest}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True)
    print(json.dumps(build(parser.parse_args().output)))
