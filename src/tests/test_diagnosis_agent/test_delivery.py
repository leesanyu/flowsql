"""Reproducible package and repository-independent installation/configuration."""

import hashlib
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


class DeliveryTest(unittest.TestCase):
    def test_self_contained_reproducible_install(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archives = []
            for name in ("first", "second"):
                target = root / (name + ".tar.gz")
                subprocess.run(
                    [
                        sys.executable,
                        str(ROOT / "src/diagnosis_agent/package.py"),
                        "--output",
                        str(target),
                    ],
                    check=True,
                    capture_output=True,
                )
                archives.append(target.read_bytes())
            self.assertEqual(archives[0], archives[1])
            with tarfile.open(root / "first.tar.gz") as archive:
                archive.extractall(root, filter="data")
            source = root / "flowsql-diagnosis-agent"
            manifest = json.loads((source / "manifest.json").read_text())
            self.assertTrue(manifest)
            for name, digest in manifest.items():
                self.assertEqual(
                    hashlib.sha256((source / name).read_bytes()).hexdigest(), digest
                )
            self.assertEqual(
                (source / "diagnosis_models.py").read_bytes(),
                (ROOT / "tools/diagnosis_models.py").read_bytes(),
            )
            self.assertEqual(
                (
                    source
                    / "flowsql_diagnosis_agent/resources/skills/flowsql-dns-diagnosis/SKILL.md"
                ).read_bytes(),
                (ROOT / "skills/flowsql-dns-diagnosis/SKILL.md").read_bytes(),
            )
            resources = source / "flowsql_diagnosis_agent/resources"
            definitions = json.loads(
                (resources / "config/diagnosis-skills/catalog.json").read_text()
            )
            self.assertEqual(len(definitions), 3)
            for definition in definitions:
                path = Path("skills") / definition["skill_id"] / "SKILL.md"
                self.assertEqual(
                    (resources / path).read_bytes(), (ROOT / path).read_bytes()
                )
            # Build an actual wheel and install to an isolated site, retaining only this environment's dependencies.
            subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "build",
                    "--wheel",
                    "--no-isolation",
                    "--outdir",
                    str(root / "dist"),
                    str(source),
                ],
                check=True,
                capture_output=True,
            )
            wheel = next((root / "dist").glob("*.whl"))
            pip = __import__("shutil").which("pip")
            subprocess.run(
                [
                    pip,
                    "--python",
                    sys.executable,
                    "install",
                    "--no-deps",
                    "--target",
                    str(root / "site"),
                    str(wheel),
                ],
                check=True,
                capture_output=True,
            )
            script = (
                "import sys;sys.path.insert(0,"
                + repr(str(root / "site"))
                + ");from flowsql_diagnosis_agent.server import resources;import diagnosis_models;print(resources()[1]);print(diagnosis_models.__file__);"
                "from flowsql_diagnosis_agent import skills;from pathlib import Path;"
                "registry=skills.SkillRegistry(Path(skills.__file__).parent/'resources');"
                "assert len(registry.list(set()))==3;print([s['skill_id'] for s in registry.list(set())])"
            )
            probe = subprocess.run(
                [sys.executable, "-I", "-c", script],
                cwd=root,
                env={k: v for k, v in os.environ.items() if k != "PYTHONPATH"},
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn(str(root / "site"), probe.stdout)
            self.assertNotIn(str(ROOT), probe.stdout)
            self.assertIn("flowsql-source-correlation", probe.stdout)
            self.assertIn("flowsql-baseline-comparison", probe.stdout)


if __name__ == "__main__":
    unittest.main()
