# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Task-private calculation entry point; Arrow files form the entire data channel."""
import json
import os
import sys

import pyarrow as pa

from .arrow_codec import encode_arrow_ipc_file
from .statistical_analysis import analyze
from .statistical_contract import resolve_parameters
from .statistical_operator import IMPLEMENTED


def main():
    operator, input_path, configuration = sys.argv[1:]
    if operator not in IMPLEMENTED:
        raise ValueError('statistical operator is not installed')
    parameters = resolve_parameters(operator, json.loads(configuration))
    with pa.memory_map(input_path, 'r') as source, pa.ipc.open_stream(source) as reader:
        table = reader.read_all()
    primary, analysis = analyze(operator, parameters, table)
    tables = [('primary', primary), *analysis.pop('auxiliary').items()]
    if len(tables) > 33 or sum(table.nbytes for _, table in tables) > 67108864:
        raise ValueError('statistical analysis exceeds 64 MiB or 32 auxiliary tables')
    datasets, total = [], 0
    output = input_path.removesuffix('_in') + '_out'
    for i, (identity, table) in enumerate(tables):
        if not os.path.isfile(input_path):
            raise RuntimeError('statistical invocation input released')
        path = output + ('_' + str(i - 1) if i else '')
        encode_arrow_ipc_file(table, path)
        total += os.path.getsize(path)
        if total > 67108864:
            raise ValueError('statistical IPC output exceeds 64 MiB')
        datasets.append(dict(dataset_id=identity, path=path))
    print(json.dumps(dict(datasets=datasets, **analysis), ensure_ascii=False, allow_nan=False))


if __name__ == '__main__':
    main()
