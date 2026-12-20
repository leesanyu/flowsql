# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Installed operator adapter; the Worker executes this capability in a private child."""
import json

from .operator_base import OperatorBase, publish_analysis
from .statistical_contract import resolve_parameters, _parameters


IMPLEMENTED = ('statistic.basic', 'statistic.hist', 'statistic.correlation', 'explore.anova', 'explore.chisquare',
               'explore.pca', 'explore.kmeans', 'explore.isolation_forest',
               'explore.regression', 'explore.logit', 'explore.decisiontree')


class StatisticalOperator(OperatorBase):
    def identity(self):
        attribute = self.attribute()
        return attribute.category + '.' + attribute.name

    def resolve_invocation(self, inputs, execution_context):
        parsed = resolve_parameters(self.identity(), self._config)
        if execution_context.get('finite_aggregation'):
            # The aggregate and fixed outputs expose their Arrow types before any rows are loaded.
            import pyarrow as pa
            from .statistical_contract import result_schemas
            fields = inputs[0]['snapshot']['fields']
            # Simple Arrow aliases include large_string returned by Polars. Parameterized
            # types need the real Arrow schema, not a reconstruction from a display name.
            if all(field['type'] and field['type']['system'] == 'arrow'
                   and field['type']['name'].isidentifier() for field in fields):
                schema = pa.schema([(field['name'], pa.type_for_alias(field['type']['name'])) for field in fields])
                result_schemas(self.identity(), parsed, schema)
        definitions = _parameters(self.identity())
        wire = {key: value if definitions[key].kind == 'string' or value == 'auto' else
                json.dumps(value, ensure_ascii=False, separators=(',', ':')) for key, value in parsed.items()}
        return dict(effective_parameters=wire, normalized_config=parsed, inputs=inputs, config_refs=[],
                    execution_context=execution_context)

    def work(self, frame):
        from .statistical_analysis import analyze
        import pyarrow as pa
        table = frame if isinstance(frame, pa.Table) else frame.to_arrow()
        primary, analysis = analyze(self.identity(), resolve_parameters(self.identity(), self._config), table)
        publish_analysis(**analysis)
        return primary
