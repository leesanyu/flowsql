# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
import unittest
from unittest.mock import patch
import numpy as np
import pyarrow as pa
from sklearn.model_selection import train_test_split

from flowsql.statistical_analysis import analyze
from flowsql.statistical_contract import resolve_parameters,result_schemas,validate_results


class SupervisedTest(unittest.TestCase):
    def run_analysis(self,operator,frame,**parameters):
        parsed=resolve_parameters(operator,parameters)
        primary,analysis=analyze(operator,parsed,frame)
        tables=dict(primary=primary,**analysis['auxiliary'])
        validate_results(result_schemas(operator,parsed,frame.schema,
            display_sources=[name[8:] for name in tables if name.startswith('display_')]),tables)
        return tables,analysis

    def test_ols_fit_exact_and_independent_holdout_reference(self):
        frame=pa.table({'x':[0.,1.,2.,3.],'y':[1.,3.,5.,7.]})
        tables,analysis=self.run_analysis('explore.regression',frame,features='["x"]',target='y',evaluation='fit')
        np.testing.assert_allclose(tables['coefficients']['coefficient'],[1.,2.],atol=1e-14)
        np.testing.assert_allclose(tables['primary']['residual'],0,atol=1e-14)
        self.assertIn('样本内',analysis['views'][0]['title'])
        x=np.arange(25,dtype=float);y=3*x+2+np.sin(x)
        train,validation=train_test_split(np.arange(25),test_size=.2,random_state=42)
        expected=np.linalg.lstsq(np.column_stack([np.ones(len(train)),x[train]]),y[train],rcond=None)[0]
        tables,analysis=self.run_analysis('explore.regression',pa.table({'x':x,'y':y}),features='["x"]',target='y')
        np.testing.assert_allclose(tables['coefficients']['coefficient'],expected,atol=1e-13)
        predicted=expected[0]+expected[1]*x
        np.testing.assert_allclose(tables['primary']['prediction'],predicted,atol=1e-12)
        metrics={r['metric']:r['value'] for r in tables['metrics'].to_pylist() if r['partition']=='validation'}
        self.assertAlmostEqual(metrics['MAE'],np.abs(y[validation]-predicted[validation]).mean())
        self.assertAlmostEqual(metrics['RMSE'],np.sqrt(np.square(y[validation]-predicted[validation]).mean()))
        self.assertEqual(analysis['views'][0]['controls'][0]['options'][analysis['views'][0]['controls'][0]['default']]['value']['value'],'validation')

    def test_logit_train_only_transform_and_typed_positive_class(self):
        x=np.r_[np.arange(29,dtype=float),10000.]
        labels=np.array([i%2 for i in range(30)])
        train,validation=train_test_split(np.arange(30),test_size=.2,random_state=42,stratify=1-labels)
        frame=pa.table({'x':x,'target':pa.array([2**64-1 if v else 2**64-2 for v in labels],type=pa.uint64())})
        tables,_=self.run_analysis('explore.logit',frame,features='["x"]',target='target',
                                   positive_class=str(2**64-2),standardize='zscore')
        self.assertAlmostEqual(tables['preprocessing']['center'][0].as_py(),x[train].mean())
        self.assertAlmostEqual(tables['preprocessing']['scale'][0].as_py(),x[train].std())
        probability=np.array(tables['primary']['positive_probability'])
        from sklearn.linear_model import LogisticRegression
        transformed=(x-x[train].mean())/x[train].std()
        reference=LogisticRegression(C=1,solver='lbfgs',penalty='l2',max_iter=1000,random_state=42).fit(
            transformed[train,None],1-labels[train])
        np.testing.assert_allclose(probability,reference.predict_proba(transformed[:,None])[:,1],rtol=1e-13)
        predicted=tables['primary']['predicted_class'].to_pylist()
        self.assertEqual(predicted,[2**64-2 if p>=.5 else 2**64-1 for p in probability])
        self.assertEqual(len(tables['confusion']),8)
        self.assertTrue(tables['primary'].schema.field('target_value').type.equals(pa.uint64()))

    def test_fixed_probability_confusion_curves_and_undefined_metrics(self):
        probability=np.array([.1,.4,.35,.8])
        with patch('flowsql.statistical_supervised.LogisticRegression.predict_proba',
                   return_value=np.column_stack([1-probability,probability])):
            tables,_=self.run_analysis('explore.logit',pa.table({'x':[0.,1.,2.,3.],'target':['n','n','y','y']}),
                                      features='["x"]',target='target',positive_class='"y"',evaluation='fit')
        self.assertEqual(tables['confusion']['count'].to_pylist(),[2,0,1,1])
        metrics={(r['metric'],r['class_value']):r for r in tables['metrics'].to_pylist()}
        self.assertAlmostEqual(metrics['ROC_AUC',None]['value'],.75)
        self.assertAlmostEqual(metrics['average_precision',None]['value'],5/6)
        roc=tables['roc'].to_pylist();pr=tables['pr'].to_pylist()
        self.assertEqual([r['x'] for r in roc],[0.,0.,.5,.5,1.])
        self.assertIsNone(roc[0]['threshold']);self.assertEqual(roc[0]['endpoint'],'all_negative')
        self.assertIsNone(pr[-1]['threshold']);self.assertEqual(pr[-1]['endpoint'],'no_threshold')
        with patch('flowsql.statistical_supervised.LogisticRegression.predict_proba',
                   return_value=np.column_stack([np.ones(4),np.zeros(4)])):
            tables,_=self.run_analysis('explore.logit',pa.table({'x':[0.,1.,2.,3.],'target':[False,False,True,True]}),
                                      features='["x"]',target='target',positive_class='true',evaluation='fit')
        undefined=next(r for r in tables['metrics'].to_pylist() if r['metric']=='precision' and r['class_value'] is True)
        self.assertIsNone(undefined['value']);self.assertTrue(undefined['undefined_reason'])

    def test_tree_paths_train_statistics_and_all_partition_members(self):
        frame=pa.table({'x':[0.,1.,2.,3.],'target':['a','a','b','b']})
        tables,_=self.run_analysis('explore.decisiontree',frame,features='["x"]',target='target',task='classification',evaluation='fit')
        nodes=tables['nodes'].to_pylist()
        self.assertEqual(len(nodes),3);self.assertEqual(nodes[0]['threshold'],1.5)
        self.assertIsNone(nodes[0]['parent_id']);self.assertIsNone(nodes[1]['feature'])
        self.assertEqual([r['branch'] for r in nodes],[None,'le','gt'])
        self.assertEqual([(r['node_id'],r['row_id']) for r in tables['members'].to_pylist()],[(0,0),(1,0),(0,1),(1,1),(0,2),(2,2),(0,3),(2,3)])
        tables,analysis=self.run_analysis('explore.decisiontree',pa.table({'x':np.arange(20,dtype=float),'target':np.arange(20,dtype=float)**2}),
                                   features='["x"]',target='target',task='regression')
        self.assertEqual(tables['nodes']['train_count'][0].as_py(),16)
        self.assertEqual(sum(r['node_id']==0 for r in tables['members'].to_pylist()),20)
        self.assertEqual(tables['node_statistics']['count'][0].as_py(),16)
        self.assertEqual(analysis['views'][0]['view_id'],'tree')
        residual=next(v for v in analysis['views'] if v['view_id']=='residuals')
        self.assertEqual(residual['options']['reference_lines'][0]['value'],0)
        self.assertEqual(residual['controls'][0]['default'],1)

    def test_rank_classes_constants_split_and_convergence_fail_explicitly(self):
        for operator,params,frame in [
            ('explore.regression',dict(features='["x","z"]',target='y',evaluation='fit'),pa.table({'x':[1.,2.,3.],'z':[2.,4.,6.],'y':[3.,4.,5.]})),
            ('explore.logit',dict(features='["x"]',target='y',positive_class='1'),pa.table({'x':[1.,1.,1.,1.],'y':[0,0,1,1]})),
            ('explore.logit',dict(features='["x"]',target='y',positive_class='1'),pa.table({'x':[1.,2.,3.,4.],'y':[0,0,0,0]})),
            ('explore.logit',dict(features='["x"]',target='y',positive_class='1'),pa.table({'x':[1.,2.,3.],'y':[0,0,1]})),
            ('explore.logit',dict(features='["x"]',target='y',positive_class='1',max_iter='1',evaluation='fit'),pa.table({'x':[1.,2.,3.,4.],'y':[0,0,1,1]})),
        ]:
            with self.subTest(operator=operator,params=params),self.assertRaises(ValueError):self.run_analysis(operator,frame,**params)

    def test_per_partition_sampling_keeps_full_predictions_and_curves(self):
        n=6252;x=np.arange(n,dtype=float)
        tables,analysis=self.run_analysis('explore.regression',pa.table({'x':x,'y':2*x+1}),features='["x"]',target='y')
        self.assertEqual(len(tables['primary']),n)
        partitions=tables['display_primary']['partition'].to_pylist()
        self.assertEqual(partitions.count('train'),5000);self.assertEqual(partitions.count('validation'),1251)
        for option in analysis['views'][0]['controls'][0]['options']:
            self.assertEqual(option['sample']['displayed'],partitions.count(option['value']['value']))
        probability=np.linspace(.01,.99,5002)
        with patch('flowsql.statistical_supervised.LogisticRegression.predict_proba',
                   return_value=np.column_stack([1-probability,probability])):
            tables,analysis=self.run_analysis('explore.logit',pa.table({'x':np.arange(5002,dtype=float),
                'y':np.arange(5002)%2}),features='["x"]',target='y',positive_class='1',evaluation='fit',threshold='1')
        for source in ['roc','pr']:
            self.assertGreater(len(tables[source]),5000)
            self.assertLessEqual(len(tables['display_'+source]),5000)
            self.assertEqual(tables['display_'+source]['point_index'][0].as_py(),0)
            self.assertEqual(tables['display_'+source]['point_index'][-1].as_py(),len(tables[source])-1)


if __name__=='__main__':unittest.main()
