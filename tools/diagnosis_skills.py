"""Build the DNS skill package and verify its fixed fixture expectations.

This tool neither runs a model nor awards host/model acceptance.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import math
import re
import tarfile
from pathlib import Path

import jsonschema
import yaml
from diagnosis_models import ModelConfiguration


def load_contract(root: Path) -> dict:
    config = json.loads((root / "config/diagnosis-skills/evaluation.json").read_text())
    validate_contract(root, config)
    return config


def validate_contract(root: Path, config: dict) -> None:
    schema = json.loads(
        (root / "config/diagnosis-skills/contract.schema.json").read_text()
    )
    jsonschema.Draft4Validator.check_schema(schema)
    jsonschema.Draft4Validator(schema).validate(config)
    for contract in config["tool_contracts"]:
        content = (root / contract["path"]).read_bytes()
        if hashlib.sha256(content).hexdigest() != contract["sha256"]:
            raise ValueError("tool contract changed: " + contract["path"])
        if [tool["name"] for tool in json.loads(content)["tools"]] != contract["tools"]:
            raise ValueError("tool names differ: " + contract["path"])
    identities = [case["case_id"] for case in config["cases"]]
    if len(identities) != len(set(identities)):
        raise ValueError("duplicate case identity")
    for case in config["cases"]:
        if set(case["scopes"]) != set(case["expected"]):
            raise ValueError("scope and expectation differ: " + case["case_id"])
    package = (root / config["package"]).resolve()
    if not package.is_relative_to((root / "skills").resolve()):
        raise ValueError("package must be within skills/")
    text = (package / "SKILL.md").read_text()
    metadata = yaml.safe_load(text.split("---", 2)[1])
    if metadata["name"] != package.name or not metadata["description"]:
        raise ValueError("skill metadata does not identify package")
    tools = {name for item in config["tool_contracts"] for name in item["tools"]}
    # Backticked operation names in the skill must resolve in the frozen tools.
    for name in re.findall(r"`([a-z]+(?:_[a-z]+)+)`", text):
        if name not in tools and name != "request_id":
            raise ValueError("undefined skill tool: " + name)
    for document in package.rglob("*.md"):
        for reference in re.findall(r"\]\(([^)]+)\)", document.read_text()):
            target = (document.parent / reference).resolve()
            if not target.is_relative_to(package) or not target.is_file():
                raise ValueError("missing package resource: " + reference)


def package_manifest(root: Path, config: dict) -> dict:
    validate_contract(root, config)
    package = root / config["package"]
    files = {}
    for path in sorted(package.rglob("*")):
        if path.is_symlink():
            raise ValueError("package resource cannot be a symlink")
        if path.is_file():
            files[path.relative_to(package).as_posix()] = hashlib.sha256(
                path.read_bytes()
            ).hexdigest()
    manifest = {
        "name": package.name,
        "files": files,
        "tool_contracts": config["tool_contracts"],
        "minimum_metrics": config["minimum_metrics"],
    }
    identity = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return dict(manifest, content_sha256=hashlib.sha256(identity).hexdigest())


def package_bytes(root: Path, config: dict) -> bytes:
    manifest = package_manifest(root, config)
    package = root / config["package"]
    members = {name: (package / name).read_bytes() for name in manifest["files"]}
    members["package.json"] = (
        json.dumps(manifest, ensure_ascii=False, sort_keys=True, indent=2) + "\n"
    ).encode()
    return archive_bytes(package.name, members)


def archive_bytes(name_prefix: str, members: dict) -> bytes:
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as archive:
        for name, content in sorted(members.items()):
            member = tarfile.TarInfo(name_prefix + "/" + name)
            member.size, member.mode = len(content), 0o644
            archive.addfile(member, io.BytesIO(content))
    return gzip.compress(buffer.getvalue(), mtime=0)


def host_package_files(root: Path, config: dict) -> dict:
    ModelConfiguration(root / "config/diagnosis-skills/models.json")
    manifest = package_manifest(root, config)
    names = ["tools/diagnosis_models.py", "config/diagnosis-skills/models.json",
             "config/diagnosis-skills/models.schema.json", "LICENSE"]
    members = {name: (root / name).read_bytes() for name in names}
    members["README.md"] = (root / "config/diagnosis-skills/host-README.md").read_bytes()
    members.update({config["package"] + "/" + name: (root / config["package"] / name).read_bytes()
                    for name in manifest["files"]})
    members[config["package"] + "/package.json"] = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode()
    return members


def host_package_manifest(root: Path, config: dict) -> dict:
    manifest = {
        "name": "flowsql-diagnosis-host",
        "product_version": (root / "VERSION").read_text().strip(),
        "skill_content_sha256": package_manifest(root, config)["content_sha256"],
        "files": {name: hashlib.sha256(content).hexdigest()
                  for name, content in sorted(host_package_files(root, config).items())},
    }
    identity = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return dict(manifest, content_sha256=hashlib.sha256(identity).hexdigest())


def host_package_bytes(root: Path, config: dict) -> bytes:
    members = host_package_files(root, config)
    manifest = host_package_manifest(root, config)
    members["manifest.json"] = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode()
    return archive_bytes(manifest["name"], members)


def check_observations(case: dict, observations: dict) -> None:
    """Compare real FlowSQL query scalars with independently frozen expectations."""
    for scope, metrics in case["expected"].items():
        for name, expected in metrics.items():
            actual = observations.get(scope, {}).get(name)
            tolerance = 1e-6 if name.startswith("latency_") else 0
            if name not in observations.get(scope, {}):
                raise ValueError(
                    f"{case['case_id']}/{scope}/{name}: missing observation"
                )
            if expected is None:
                valid = actual is None
            else:
                valid = not (
                    type(actual) not in (int, float)
                    or not math.isfinite(actual)
                    or abs(actual - expected) > tolerance
                )
            if not valid:
                raise ValueError(
                    f"{case['case_id']}/{scope}/{name}: expected {expected}, got {actual}"
                )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("validate", "package", "host-package"))
    parser.add_argument(
        "--root", type=Path, default=Path(__file__).resolve().parents[1]
    )
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    config = load_contract(args.root)
    manifest = host_package_manifest(args.root, config) if args.command == "host-package" else package_manifest(args.root, config)
    if args.command in ("package", "host-package"):
        if args.output is None:
            parser.error("package commands require --output")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        content = host_package_bytes(args.root, config) if args.command == "host-package" else package_bytes(args.root, config)
        args.output.write_bytes(content)
    print(json.dumps(manifest, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
