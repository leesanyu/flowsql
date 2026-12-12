# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Measure the declared maximum using the production IPC child and time budget."""
import asyncio
import json
from pathlib import Path
import resource
import sys
import tempfile
import time
import unittest

import numpy as np
import pyarrow as pa

from flowsql.arrow_codec import encode_arrow_ipc_file
from flowsql.statistical_process import run_process


class ResourceTest(unittest.TestCase):
    def test_maximum_correlation(self):
        async def never_cancelled():
            return False

        n, p = 100000, 64
        rng = np.random.default_rng(42)
        features = [f'x{i}' for i in range(p)]
        table = pa.table({key: rng.normal(size=n) for key in features})
        with tempfile.TemporaryDirectory(prefix='flowsql-statistical-resource-') as directory:
            source = Path(directory) / 'resource_in'
            encode_arrow_ipc_file(table, str(source))
            started = time.monotonic()
            raw = asyncio.run(run_process(
                [sys.executable, '-m', 'flowsql.statistical_child', 'statistic.correlation', str(source),
                 json.dumps({'features': json.dumps(features)})], source, never_cancelled))
            seconds = time.monotonic() - started
            manifest = json.loads(raw)
            datasets = {}
            for entry in manifest['datasets']:
                with pa.memory_map(entry['path'], 'r') as file, pa.ipc.open_stream(file) as reader:
                    datasets[entry['dataset_id']] = reader.read_all()
            self.assertEqual(datasets['samples'].num_rows, n)
            self.assertEqual(datasets['display_samples'].num_rows, 5000)
            self.assertEqual(datasets['primary'].num_rows, p * p)
            self.assertLess(seconds, 20)
            self.assertLessEqual(sum(Path(d['path']).stat().st_size for d in manifest['datasets']), 67108864)
            measurement = dict(shape=[n, p], seed=42, seconds=seconds,
                               child_peak_rss_kib=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss,
                               input_bytes=source.stat().st_size,
                               output_bytes=sum(Path(d['path']).stat().st_size for d in manifest['datasets']),
                               numpy=np.__version__, arrow=pa.__version__, python=sys.version,
                               note='Linux child peak RSS; local measurement, not a production capacity guarantee')
            destination = Path(__file__).resolve().parents[3] / 'evidence/statistical-exploration-operators/t5-delivery'
            destination.mkdir(parents=True, exist_ok=True)
            (destination / 'maximum-resource.json').write_text(json.dumps(measurement, indent=2) + '\n')
            print(json.dumps(measurement))


if __name__ == '__main__':
    unittest.main()
