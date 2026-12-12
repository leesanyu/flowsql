# Copyright (C) 2026 LIHUO. All rights reserved.
# Licensed under the MIT License.
"""Finite-table unsupervised estimates; display projections never alter fitting."""
import warnings

import numpy as np
import pyarrow as pa
from sklearn.cluster import KMeans
from sklearn.decomposition import PCA
from sklearn.ensemble import IsolationForest
from sklearn.exceptions import ConvergenceWarning

from .statistical_contract import result_schemas, validate_results
from .statistical_descriptive import histogram_rows
from .statistical_input import fit_transform


def _pca_rows(model, features, rows, prefix=''):
    cumulative=np.cumsum(model.explained_variance_ratio_)
    rows[prefix+'explained']=[dict(component=i+1,eigenvalue=float(eigenvalue),ratio=float(ratio),
        cumulative_ratio=float(cumulative[i])) for i,(eigenvalue,ratio) in enumerate(
            zip(model.explained_variance_,model.explained_variance_ratio_))]
    rows[prefix+'loadings']=[dict(component=i+1,feature=feature,weight=float(weight))
        for i,weights in enumerate(model.components_) for feature,weight in zip(features,weights)]
    rows['projection_centers' if prefix else 'pca_centers']=[dict(feature=name,center=float(value))
        for name,value in zip(features,model.mean_)]


def calculate_unsupervised(operator, data):
    p=data.parameters
    schemas=result_schemas(operator,p,data.table.schema)
    rows={name:[] for name in schemas}
    rows['excluded']=data.excluded_rows()
    samples=data.sample_rows()
    n=len(samples)
    if not n:raise ValueError('no valid samples')
    matrix=data.matrix
    if operator in {'explore.pca','explore.kmeans'}:
        matrix,centers,scales=fit_transform(matrix,np.arange(n),p['standardize'],reject_constant=True)
        rows['preprocessing']=[dict(feature=name,center=float(center),scale=float(scale),fit_partition='all')
            for name,center,scale in zip(p['features'],centers,scales)]
    with warnings.catch_warnings():
        warnings.simplefilter('error',ConvergenceWarning)
        if operator=='explore.pca':
            if p['n_components']>min(n-1,matrix.shape[1]):
                raise ValueError('n_components exceeds min(n_valid-1, n_features)')
            model=PCA(n_components=p['n_components'],svd_solver='full',whiten=False).fit(matrix)
            scores=model.transform(matrix)
            for row,score in zip(samples,scores):row.update({f'pc_{i+1}':float(value) for i,value in enumerate(score)})
            _pca_rows(model,p['features'],rows)
        elif operator=='explore.kmeans':
            if p['k']>len(np.unique(matrix,axis=0)):raise ValueError('k exceeds distinct valid points')
            model=KMeans(n_clusters=p['k'],init='k-means++',n_init=10,algorithm='lloyd',
                         max_iter=p['max_iter'],random_state=p['seed']).fit(matrix)
            if model.n_iter_>=p['max_iter']:raise ValueError('K-Means iteration budget exhausted')
            distances=np.linalg.norm(matrix-model.cluster_centers_[model.labels_],axis=1)
            for row,label,distance in zip(samples,model.labels_,distances):
                row.update(cluster=int(label),distance=float(distance))
            rows['centers']=[dict(cluster=i,feature=name,center_analysis=float(value),
                center_original=float(value*scales[j]+centers[j])) for i,center in enumerate(model.cluster_centers_)
                for j,(name,value) in enumerate(zip(p['features'],center))]
            rows['clusters']=[dict(cluster=i,count=int(np.sum(model.labels_==i))) for i in range(p['k'])]
            rows['metrics']=[dict(partition='all',metric='inertia',class_value=None,value=float(model.inertia_),
                                 n=n,undefined_reason=None)]
            if matrix.shape[1]>2:
                projection=PCA(n_components=2,svd_solver='full',whiten=False).fit(matrix)
                scores=projection.transform(matrix)
                rows['projection']=[dict(row_id=int(row_id),projection_1=float(point[0]),projection_2=float(point[1]),
                    cluster=int(cluster)) for row_id,point,cluster in zip(data.indices,scores,model.labels_)]
                _pca_rows(projection,p['features'],rows,'projection_')
        elif operator=='explore.isolation_forest':
            model=IsolationForest(n_estimators=100,max_samples=min(256,n),contamination=p['contamination'],
                                  random_state=p['seed'],n_jobs=1).fit(matrix)
            scores=-model.score_samples(matrix)
            threshold=float(-model.offset_)
            flags=scores>threshold
            for row,score,flag in zip(samples,scores,flags):row.update(score=float(score),is_anomaly=bool(flag))
            rows['thresholds']=[dict(threshold=threshold,contamination=str(p['contamination']),
                                    n_anomaly=int(np.sum(flags)),n_valid=n)]
            rows['score_histogram']=histogram_rows('score',scores)[0]
        else:raise ValueError('unsupported unsupervised operator')
    rows['primary']=samples
    tables={name:pa.Table.from_pylist(rows[name],schema=schema) for name,schema in schemas.items()}
    validate_results(schemas,tables)
    return tables
