"""Installed investigation methods; availability uses actual tools and descriptions."""

from __future__ import annotations

import copy
import json
import re
from pathlib import Path

from pydantic import BaseModel, ConfigDict, Field

from .config import Issue
from .store import fingerprint


class Applicability(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    required_fields: list[str] = Field(default_factory=list)
    minimum_sources: int = Field(default=1, ge=1)
    minimum_scopes: int = Field(default=1, ge=1)


class SkillDefinition(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    skill_id: str = Field(pattern=r"^[a-z][a-z0-9-]{1,79}$")
    name: str = Field(min_length=1, max_length=128)
    description: str = Field(min_length=1, max_length=1024)
    applicability: Applicability
    required_capabilities: list[str] = Field(min_length=1)


class SkillRegistry:
    def __init__(self, root: Path):
        definitions = json.loads(
            (root / "config/diagnosis-skills/catalog.json").read_text()
        )
        self.definitions, self.contents = {}, {}
        for value in definitions:
            definition = SkillDefinition.model_validate(value)
            identity = definition.skill_id
            if identity in self.definitions:
                raise ValueError("duplicate installed Skill identity")
            directory = root / "skills" / identity
            documents = {
                str(path.relative_to(directory)): path.read_text()
                for path in sorted(directory.rglob("*.md"))
            }
            if "SKILL.md" not in documents:
                raise ValueError("installed Skill is missing its entry document")
            for name, content in documents.items():
                for link in re.findall(r"\]\(([^)]+)\)", content):
                    target = (directory / name).parent / link
                    if (
                        not target.resolve().is_relative_to(directory.resolve())
                        or not target.is_file()
                    ):
                        raise ValueError(
                            "Skill reference is missing or outside its package"
                        )
            self.definitions[identity] = definition
            self.contents[identity] = {
                "documents": documents,
                "content": "\n\n".join(
                    f"## {name}\n\n{content}" for name, content in documents.items()
                ),
                "content_hash": fingerprint(
                    {"descriptor": definition.model_dump(), "documents": documents}
                ),
            }

    def detail(self, skill_id, capabilities, session=None):
        if skill_id not in self.definitions:
            raise Issue("SKILL_NOT_FOUND", 404)
        definition = self.definitions[skill_id]
        missing = sorted(set(definition.required_capabilities) - set(capabilities))
        fields = session.get("source_fields", {}) if session else {}
        bindings = (
            [
                b
                for b in session["context"]["source_bindings"]
                if fingerprint(b["source_ref"]) in fields
            ]
            if session
            else []
        )
        described = [fields[fingerprint(binding["source_ref"])] for binding in bindings]
        sources = {binding["source_ref"]["source_id"] for binding in bindings}
        scopes = {
            fingerprint(
                {"source_ref": b["source_ref"], "constraints": b["constraints"]}
            )
            for b in bindings
        }
        rules = definition.applicability
        if (
            not described
            or len(sources) < rules.minimum_sources
            or len(scopes) < rules.minimum_scopes
        ):
            applicability = "needs_description"
        elif not any(set(rules.required_fields) <= set(fields) for fields in described):
            applicability = "not_applicable"
        else:
            applicability = "ready"
        return {
            **definition.model_dump(),
            **copy.deepcopy(self.contents[skill_id]),
            "available": not missing,
            "missing_capabilities": missing,
            "applicability_state": applicability,
        }

    def list(self, capabilities, session=None):
        return [
            {
                key: value
                for key, value in self.detail(identity, capabilities, session).items()
                if key not in {"documents", "content"}
            }
            for identity in self.definitions
        ]
