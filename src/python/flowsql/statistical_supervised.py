# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Train-only estimators and complete, explicitly scoped evaluation tables."""
import warnings

import numpy as np
import pyarrow as pa
from sklearn.exceptions import ConvergenceWarning
from sklearn.linear_model import LinearRegression, LogisticRegression
from sklearn.metrics import roc_curve, precision_recall_curve, roc_auc_score, average_precision_score
from sklearn.tree import DecisionTreeClassifier, DecisionTreeRegressor

from .statistical_contract import result_schemas, validate_results
from .statistical_descriptive import histogram_rows
from .statistical_input import fit_transform, split_partitions


def _metric(rows, partition, metric, value, n, class_value=None, reason=None):
    rows['metrics'].append(dict(partition=partition,metric=metric,class_value=class_value,
                               value=None if value is None else float(value),n=n,undefined_reason=reason))


def _regression_metrics(rows, partition, truth, prediction):
    residual=truth-prediction
    _metric(rows,partition,'MAE',np.mean(np.abs(residual)),len(truth))
    _metric(rows,partition,'RMSE',np.sqrt(np.mean(residual**2)),len(truth))
    denominator=np.sum((truth-np.mean(truth))**2)
    reason='insufficient_samples' if len(truth)<2 else 'constant_target' if denominator==0 else None
    _metric(rows,partition,'R2',None if reason else 1-np.sum(residual**2)/denominator,len(truth),reason=reason)


def _classification_metrics(rows, partition, truth, prediction, classes):
    n=len(truth)
    metrics=[]
    for i,value in enumerate(classes):
        tp=int(np.sum((truth==i)&(prediction==i)))
        actual=int(np.sum(truth==i));chosen=int(np.sum(prediction==i))
        numbers={'precision':tp/chosen if chosen else None,'recall':tp/actual if actual else None,
                 'F1':2*tp/(actual+chosen) if actual+chosen else None}
        for metric,number in numbers.items():
            _metric(rows,partition,metric,number,n,value,'zero_denominator' if number is None else None)
        metrics.append(numbers)
        for j,predicted in enumerate(classes):
            rows['confusion'].append(dict(partition=partition,actual_class=value,predicted_class=predicted,
                                           count=int(np.sum((truth==i)&(prediction==j)))))
    _metric(rows,partition,'accuracy',np.mean(truth==prediction),n)
    for metric in ['precision','recall','F1']:
        numbers=[values[metric] for values in metrics]
        undefined=any(value is None for value in numbers)
        _metric(rows,partition,'macro_'+metric,None if undefined else np.mean(numbers),n,
                reason='undefined_class_metric' if undefined else None)


def _curves(rows, partition, truth, probability):
    if len(np.unique(truth))<2:
        for metric in ['ROC_AUC','average_precision']:
            _metric(rows,partition,metric,None,len(truth),reason='single_class')
        return
    _metric(rows,partition,'ROC_AUC',roc_auc_score(truth,probability),len(truth))
    _metric(rows,partition,'average_precision',average_precision_score(truth,probability),len(truth))
    x,y,thresholds=roc_curve(truth,probability,drop_intermediate=False)
    rows['roc'].extend(dict(partition=partition,point_index=i,x=float(left),y=float(right),
        threshold=None if not np.isfinite(threshold) else float(threshold),
        endpoint='all_negative' if not np.isfinite(threshold) else None)
        for i,(left,right,threshold) in enumerate(zip(x,y,thresholds)))
    precision,recall,thresholds=precision_recall_curve(truth,probability,drop_intermediate=False)
    rows['pr'].extend(dict(partition=partition,point_index=i,x=float(left),y=float(right),
        threshold=float(thresholds[i]) if i<len(thresholds) else None,
        endpoint='no_threshold' if i==len(thresholds) else None)
        for i,(left,right) in enumerate(zip(recall,precision)))


def _tree_rows(model, data, samples, train, truth, classes, rows):
    tree=model.tree_
    if tree.node_count>4095:raise ValueError('decision tree exceeds 4095 nodes')
    parents={0:(None,None)}
    for i in range(tree.node_count):
        if tree.children_left[i]>=0:
            parents[int(tree.children_left[i])]=(i,'le')
            parents[int(tree.children_right[i])]=(i,'gt')
    path=model.decision_path(data.matrix)
    train_paths=path[train].tocsc()
    for i in range(tree.node_count):
        parent,branch=parents[i]
        leaf=tree.children_left[i]<0
        feature=None if leaf else data.parameters['features'][tree.feature[i]]
        threshold=None if leaf else float(tree.threshold[i])
        local=train_paths.indices[train_paths.indptr[i]:train_paths.indptr[i+1]]
        values=truth[train[local]]
        if classes is not None:
            counts=[int(np.sum(values==j)) for j in range(len(classes))]
            prediction=classes[int(np.argmax(counts))]
            for value,count in zip(classes,counts):
                rows['node_statistics'].append(dict(node_id=i,class_value=value,count=count,mean=None,std=None))
            summary='；'.join(f'{value}: {count}' for value,count in zip(classes,counts))
        else:
            prediction=float(np.mean(values))
            deviation=float(np.std(values,ddof=1)) if len(values)>1 else None
            rows['node_statistics'].append(dict(node_id=i,class_value=None,count=len(values),mean=prediction,std=deviation))
            summary=f'均值={prediction:.6g}；样本标准差={deviation:.6g}' if deviation is not None else f'均值={prediction:.6g}；样本标准差=NULL'
        label=f'{feature} ≤ {threshold:.6g}' if not leaf else f'叶节点：{prediction}'
        rows['nodes'].append(dict(node_id=i,parent_id=parent,branch=branch,feature=feature,threshold=threshold,
                                 label=label,summary=summary,train_count=int(tree.n_node_samples[i]),
                                 impurity=float(tree.impurity[i]),prediction=prediction))
    leaves=model.apply(data.matrix)
    for offset,row in enumerate(samples):
        row['leaf_id']=int(leaves[offset])
        for node in path.indices[path.indptr[offset]:path.indptr[offset+1]]:
            rows['members'].append(dict(node_id=int(node),row_id=row['row_id'],partition=row['partition']))


def calculate_supervised(operator,data):
    p=data.parameters
    schemas=result_schemas(operator,p,data.table.schema)
    rows={name:[] for name in schemas}
    rows['excluded']=data.excluded_rows()
    samples=data.sample_rows()
    classification=operator=='explore.logit' or (operator=='explore.decisiontree' and p['task']=='classification')
    classes=None
    if classification:
        actual=data.categories[p['target']]
        classes=sorted(set(actual))
        if len(classes)<2:raise ValueError('classification requires at least two classes')
        if operator=='explore.logit':
            if len(classes)!=2 or p['positive_class'] not in classes:
                raise ValueError('logit requires two classes and a present positive_class')
            classes=[next(value for value in classes if value!=p['positive_class']),p['positive_class']]
        codes={value:i for i,value in enumerate(classes)}
        truth=np.array([codes[value] for value in actual],dtype=np.int64)
    else:
        truth=data.numeric[p['target']][data.indices]
        actual=truth
    train,validation,partitions=split_partitions(len(samples),p,truth if classification else None)
    matrix,centers,scales=fit_transform(data.matrix,train,p.get('standardize','none'),reject_constant=operator=='explore.logit')
    if operator!='explore.decisiontree':
        rows['preprocessing']=[dict(feature=feature,center=float(center),scale=float(scale),
             fit_partition='fit' if p['evaluation']=='fit' else 'train') for feature,center,scale in zip(p['features'],centers,scales)]
    try:
        with warnings.catch_warnings():
            warnings.simplefilter('error',ConvergenceWarning)
            if operator=='explore.regression':
                model=LinearRegression(fit_intercept=True).fit(matrix[train],truth[train])
                if model.rank_!=matrix.shape[1]:raise ValueError('OLS training design is rank deficient')
                prediction=model.predict(matrix)
            elif operator=='explore.logit':
                model=LogisticRegression(C=p['C'],solver='lbfgs',penalty='l2',max_iter=p['max_iter'],
                                         fit_intercept=True,random_state=p['seed']).fit(matrix[train],truth[train])
                probability=model.predict_proba(matrix)[:,1]
                prediction=(probability>=p['threshold']).astype(np.int64)
            else:
                estimator=DecisionTreeClassifier if classification else DecisionTreeRegressor
                model=estimator(max_depth=p['max_depth'],min_samples_leaf=p['min_samples_leaf'],
                                random_state=p['seed']).fit(matrix[train],truth[train])
                prediction=model.predict(matrix)
    except ConvergenceWarning as error:
        raise ValueError('logistic regression failed to converge') from error
    if operator!='explore.decisiontree':
        coefficients=np.r_[float(np.ravel(model.intercept_)[0]),np.ravel(model.coef_)]
        rows['coefficients']=[dict(term=term,coefficient=float(coefficient),
            space='standardized' if p.get('standardize')=='zscore' else 'original')
            for term,coefficient in zip(['intercept',*p['features']],coefficients)]
    for i,row in enumerate(samples):
        row.update(target_value=actual[i].item() if isinstance(actual[i],np.generic) else actual[i],partition=str(partitions[i]))
        if operator=='explore.logit':
            row.update(positive_probability=float(probability[i]),predicted_class=classes[int(prediction[i])])
        else:
            row['prediction']=classes[int(prediction[i])] if classification else float(prediction[i])
            if not classification:row['residual']=float(truth[i]-prediction[i])
    if operator=='explore.decisiontree':_tree_rows(model,data,samples,train,truth,classes,rows)
    for partition in dict.fromkeys(partitions):
        mask=partitions==partition
        if classification:_classification_metrics(rows,str(partition),truth[mask],prediction[mask],classes)
        else:_regression_metrics(rows,str(partition),truth[mask],prediction[mask])
        if operator=='explore.logit':
            _curves(rows,str(partition),truth[mask],probability[mask])
            bins=histogram_rows('positive_probability',probability[mask],edges=np.linspace(0,1,11))[0]
            rows['probability_histogram'].extend(dict(row,partition=str(partition)) for row in bins)
    rows['primary']=samples
    tables={name:pa.Table.from_pylist(rows[name],schema=schema) for name,schema in schemas.items()}
    validate_results(schemas,tables)
    return tables
