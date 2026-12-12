# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import unittest

import numpy as np
import pyarrow as pa

from flowsql.statistical_analysis import analyze
from flowsql.statistical_contract import resolve_parameters, result_schemas, validate_results


class UnsupervisedTest(unittest.TestCase):
    def run_analysis(self, operator, frame, **parameters):
        params = resolve_parameters(operator, parameters)
        primary, analysis = analyze(operator, params, frame)
        tables = dict(primary=primary, **analysis['auxiliary'])
        validate_results(result_schemas(operator, params, frame.schema,
            display_sources=[key[8:] for key in tables if key.startswith('display_')]), tables)
        return tables, analysis

    def test_pca_subspace_reconstruction_and_saved_preprocessing(self):
        frame=pa.table({'x':[-2.,-1.,1.,2.],'y':[-4.,-2.,2.,4.]})
        tables, analysis=self.run_analysis('explore.pca', frame, features='["x","y"]',n_components='1')
        self.assertAlmostEqual(tables['explained']['ratio'][0].as_py(),1.)
        weights=np.array(tables['loadings']['weight'])
        scores=np.array(tables['primary']['pc_1'])
        restored=(np.outer(scores,weights)+np.array(tables['pca_centers']['center']))*np.array(tables['preprocessing']['scale'])+np.array(tables['preprocessing']['center'])
        np.testing.assert_allclose(restored,np.array([[-2.,-4.],[-1.,-2.],[1.,2.],[2.,4.]]),atol=2e-14)
        np.testing.assert_allclose(tables['pca_centers']['center'],[0.,0.],atol=np.finfo(float).eps,rtol=0)
        self.assertTrue(any(v['view_id']=='scores' for v in analysis['views']))

    def test_kmeans_known_centers_members_and_full_space_distances(self):
        tables,_=self.run_analysis('explore.kmeans',pa.table({'x':[-2.,-1.,1.,2.]}),
                                   features='["x"]',k='2',standardize='none')
        np.testing.assert_allclose(sorted(tables['centers']['center_original'].to_pylist()),[-1.5,1.5])
        self.assertAlmostEqual(tables['metrics']['value'][0].as_py(),1.)
        np.testing.assert_allclose(tables['primary']['distance'],[.5]*4)
        self.assertEqual(sorted(tables['clusters']['count'].to_pylist()),[2,2])
        frame=pa.table({'x':[-2.,-1.,1.,2.],'y':[-4.,-1.,1.,4.],'z':[-1.,-3.,3.,1.]})
        tables,analysis=self.run_analysis('explore.kmeans',frame,features='["x","y","z"]',k='2')
        self.assertEqual(len(tables['projection']),4)
        self.assertEqual(len(tables['projection_loadings']),6)
        centers=np.array(tables['centers']['center_analysis']).reshape(2,3)
        matrix=(np.column_stack([frame[name] for name in frame.column_names])-np.array(tables['preprocessing']['center']))/np.array(tables['preprocessing']['scale'])
        labels=np.array(tables['primary']['cluster'])
        np.testing.assert_allclose(tables['primary']['distance'],np.linalg.norm(matrix-centers[labels],axis=1))
        scatter=next(v for v in analysis['views'] if v['view_id']=='clusters')
        self.assertEqual(scatter['dataset_id'],'projection')
        self.assertEqual(scatter['selection']['dataset_id'],'primary')

    def test_isolation_fixed_scores_threshold_direction_and_repeatability(self):
        frame=pa.table({'x':[0.,.1,.2,.3,8.]})
        tables,_=self.run_analysis('explore.isolation_forest',frame,features='["x"]')
        expected=[.4317145667870241,.35784758758336327,.3589150937785485,.43300242785019105,.7314236268742241]
        np.testing.assert_allclose(tables['primary']['score'],expected,rtol=1e-12)
        self.assertEqual(tables['primary']['is_anomaly'].to_pylist(),[False,False,False,False,True])
        self.assertEqual(tables['thresholds']['threshold'][0].as_py(),.5)
        repeated,_=self.run_analysis('explore.isolation_forest',frame,features='["x"]')
        self.assertTrue(tables['primary'].equals(repeated['primary']))
        equal,_=self.run_analysis('explore.isolation_forest',pa.table({'x':[1.,1.,1.]}),features='["x"]')
        np.testing.assert_allclose(equal['primary']['score'],[.5,.5,.5],atol=1e-15,rtol=0)
        self.assertEqual(equal['primary']['is_anomaly'].to_pylist(),[False,False,False])
        from unittest.mock import patch
        with patch('flowsql.statistical_unsupervised.IsolationForest.score_samples',return_value=np.full(3,-.5)):
            exact,_=self.run_analysis('explore.isolation_forest',pa.table({'x':[1.,2.,3.]}),features='["x"]')
        self.assertEqual(exact['primary']['is_anomaly'].to_pylist(),[False,False,False])

    def test_display_retains_complete_members_and_prioritizes_anomalies(self):
        rng=np.random.default_rng(12)
        values=rng.normal(size=5002);values[-2:]=[50.,-60.]
        frame=pa.table({'x':values,'y':values*2})
        tables,analysis=self.run_analysis('explore.isolation_forest',frame,features='["x","y"]')
        self.assertEqual(len(tables['primary']),5002);self.assertEqual(len(tables['display_primary']),5000)
        scores=np.array(tables['primary']['score']);flags=np.array(tables['primary']['is_anomaly'])
        top=np.flatnonzero(flags)[np.argsort(-scores[flags],kind='stable')][:2500]
        self.assertTrue(set(top).issubset(set(tables['display_primary']['row_id'].to_pylist())))
        self.assertEqual(next(v for v in analysis['views'] if v['view_id']=='anomalies')['options']['sample']['total'],5002)

    def test_invalid_constants_components_distinct_points_and_iteration_budget(self):
        for operator,params,frame in [
            ('explore.pca',dict(features='["x"]',n_components='1'),pa.table({'x':[1.]})),
            ('explore.pca',dict(features='["x"]',n_components='1'),pa.table({'x':[2.,2.]})),
            ('explore.pca',dict(features='["x","y"]',n_components='2'),pa.table({'x':[1.,2.],'y':[3.,4.]})),
            ('explore.kmeans',dict(features='["x"]',k='3'),pa.table({'x':[1.,1.,2.]})),
            ('explore.kmeans',dict(features='["x"]',k='2',max_iter='1'),pa.table({'x':[1.,2.,3.,10.,12.]})),
        ]:
            with self.subTest(operator=operator,params=params),self.assertRaises(ValueError):
                self.run_analysis(operator,frame,**params)

    def test_time_is_explicit_preserves_identity_and_duplicate_instants(self):
        frame=pa.table({'x':[1.,2.,None,4.], 'time':pa.array([0,0,None,3],type=pa.timestamp('us','Asia/Shanghai'))})
        tables,analysis=self.run_analysis('explore.isolation_forest',frame,features='["x"]',null_policy='drop',time_column='time')
        self.assertEqual(tables['primary']['row_id'].to_pylist(),[0,1,3])
        self.assertEqual(tables['primary']['time_value'].type,frame['time'].type)
        time=next(v for v in analysis['views'] if v['view_id']=='time')
        self.assertEqual(time['options']['time_unit'],'us');self.assertEqual(time['options']['timezone'],'Asia/Shanghai')
        _,without=self.run_analysis('explore.isolation_forest',frame,features='["x"]',null_policy='drop')
        self.assertNotIn('time',[v['view_id'] for v in without['views']])


if __name__=='__main__':unittest.main()
