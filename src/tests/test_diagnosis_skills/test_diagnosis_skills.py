"""Package identity and independent fixture assertions; no model claims."""

import copy
import importlib.util
import io
import json
import sys
import tarfile
import unittest
from pathlib import Path

import jsonschema

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location(
    "diagnosis_skills", ROOT / "tools/diagnosis_skills.py"
)
skills = importlib.util.module_from_spec(spec)
spec.loader.exec_module(skills)


class DiagnosisSkillsTest(unittest.TestCase):
    def setUp(self):
        self.config = skills.load_contract(ROOT)

    def test_manifest_is_reproducible_and_covers_resources(self):
        first = skills.package_bytes(ROOT, self.config)
        self.assertEqual(first, skills.package_bytes(ROOT, self.config))
        with tarfile.open(fileobj=io.BytesIO(first), mode="r:gz") as archive:
            names = archive.getnames()
            manifest = json.load(
                archive.extractfile("flowsql-dns-diagnosis/package.json")
            )
            self.assertIn("flowsql-dns-diagnosis/SKILL.md", names)
            self.assertIn("flowsql-dns-diagnosis/references/investigation.md", names)
            self.assertEqual(manifest, skills.package_manifest(ROOT, self.config))
            self.assertEqual(len(manifest["files"]), 2)

    def test_tool_schema_change_requires_new_contract(self):
        config = copy.deepcopy(self.config)
        config["tool_contracts"][0]["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "tool contract changed"):
            skills.validate_contract(ROOT, config)

    def test_release_identity_includes_dependency_requirements(self):
        config = copy.deepcopy(self.config)
        config["minimum_metrics"].append("ratio")
        self.assertNotEqual(
            skills.package_manifest(ROOT, self.config)["content_sha256"],
            skills.package_manifest(ROOT, config)["content_sha256"],
        )

    def test_undefined_tool_rejected(self):
        config = copy.deepcopy(self.config)
        config["tool_contracts"][0]["tools"].append("read_any_database")
        with self.assertRaisesRegex(ValueError, "tool names"):
            skills.validate_contract(ROOT, config)

    def test_missing_and_duplicate_cases_rejected(self):
        config = copy.deepcopy(self.config)
        config["cases"][-1] = config["cases"][0]
        with self.assertRaisesRegex(ValueError, "case identity"):
            skills.validate_contract(ROOT, config)

    def test_unknown_fixture_rejected(self):
        config = copy.deepcopy(self.config)
        config["cases"][0]["scopes"]["control"]["run"] = "production"
        with self.assertRaises(jsonschema.ValidationError):
            skills.validate_contract(ROOT, config)

    def test_missing_scope_expectation_rejected(self):
        config = copy.deepcopy(self.config)
        config["cases"][0]["expected"]["unrelated"] = {"event_count": 1}
        with self.assertRaisesRegex(ValueError, "scope"):
            skills.validate_contract(ROOT, config)

    def test_omitted_metric_is_failure(self):
        case = self.config["cases"][0]
        observed = copy.deepcopy(case["expected"])
        del observed["control"]["latency_mean_ns"]
        with self.assertRaisesRegex(ValueError, "latency_mean_ns"):
            skills.check_observations(case, observed)

    def test_wrong_null_zero_or_nonfinite_cannot_pass(self):
        case = self.config["cases"][0]
        for wrong in (None, 0, 9999999, float("nan"), float("inf"), True):
            observed = copy.deepcopy(case["expected"])
            observed["control"]["latency_mean_ns"] = wrong
            with self.subTest(value=wrong), self.assertRaises(ValueError):
                skills.check_observations(case, observed)

    def test_counts_and_nanoseconds_preserve_independent_expectations(self):
        for case in self.config["cases"]:
            skills.check_observations(case, case["expected"])
        case = self.config["cases"][0]
        observed = copy.deepcopy(case["expected"])
        observed["control"]["latency_mean_ns"] += 1e-7
        skills.check_observations(case, observed)

    def test_absent_latency_cannot_be_zero_or_omitted(self):
        case = next(
            c for c in self.config["cases"] if c["case_id"] == "observation-gaps"
        )
        for action in ("zero", "omit"):
            observed = copy.deepcopy(case["expected"])
            if action == "zero":
                observed["gaps"]["latency_mean_ns"] = 0
            else:
                del observed["gaps"]["latency_mean_ns"]
            with self.subTest(action=action), self.assertRaises(ValueError):
                skills.check_observations(case, observed)

    def test_fixed_matrix_keeps_debug_separate(self):
        self.assertEqual(self.config["matrix"]["acceptance_repetitions"], 2)
        self.assertEqual(
            len([c for c in self.config["cases"] if c["split"] == "acceptance"]), 6
        )


if __name__ == "__main__":
    unittest.main()
