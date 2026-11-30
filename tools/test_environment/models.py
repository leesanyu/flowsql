# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Budgeted diagnosis tests consume the product model configuration."""

from diagnosis_models import ModelError, estimated_cost

from .config import Config, EnvironmentError

__all__ = ["apps_runtime", "codex_runtime", "estimated_cost"]


def codex_runtime(config=None):
    config = config or Config()
    try:
        return config.models.codex_runtime(require_pricing=True)
    except ModelError as error:
        raise EnvironmentError(error.category, "model", detail=error.detail) from None


def apps_runtime(config=None):
    config = config or Config()
    try:
        return config.models.apps_runtime()
    except ModelError as error:
        raise EnvironmentError(error.category, "model", detail=error.detail) from None
