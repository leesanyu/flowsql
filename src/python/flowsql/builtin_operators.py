# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Package-owned Python components, registered without extension-directory files."""
import hashlib
from pathlib import Path

from .statistical_operator import IMPLEMENTED


def implementation_digest():
    directory = Path(__file__).parent
    digest = hashlib.sha256()
    for path in sorted([Path(__file__), *directory.glob('statistical_*.py')]):
        digest.update(path.name.encode())
        digest.update(path.read_bytes())
    return digest.hexdigest()


def builtin_components() -> dict[str, bytes]:
    source = [f'# Implementation SHA256: {implementation_digest()}',
              'from flowsql import register_operator',
              'from flowsql.statistical_operator import StatisticalOperator',
              'from flowsql.statistical_contract import operator_contract']
    for i, identity in enumerate(IMPLEMENTED):
        category, name = identity.split('.')
        source += [f'@register_operator(category={category!r}, name={name!r}, '
                   f'data_contract=operator_contract({identity!r}))',
                   f'class Statistical{i}(StatisticalOperator):', '    pass']
    return {'builtin_statistical.py': ('\n'.join(source) + '\n').encode('utf-8')}
