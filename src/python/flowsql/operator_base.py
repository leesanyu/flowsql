"""算子基类 — 所有 Python 算子继承此类"""

from abc import ABC, abstractmethod
from dataclasses import dataclass
from typing import Dict
from contextvars import ContextVar
import copy
import json

import polars as pl
import pyarrow as pa


@dataclass
class OperatorAttribute:
    """算子元数据"""
    category: str = ""
    name: str = ""
    description: str = ""
    position: str = "DATA"  # "DATA" or "STORAGE"


class OperatorBase(ABC):
    """Python 算子基类"""

    def __init__(self):
        self._config: Dict[str, str] = {}

    def attribute(self) -> OperatorAttribute:
        """返回算子元数据（装饰器会自动注入实现）"""
        # 默认实现：从装饰器注入的属性获取
        if hasattr(self.__class__, '_decorator_attr'):
            return self.__class__._decorator_attr
        # 如果没有使用装饰器，子类必须覆盖此方法
        raise NotImplementedError("Must use @register_operator decorator or override attribute() method")

    @abstractmethod
    def work(self, df_in: pl.DataFrame | pa.Table) -> pl.DataFrame | pa.Table:
        """核心处理方法：接收有限表，返回 Polars DataFrame 或原生 Arrow Table。

        普通算子接收Polars；标准统计入口保留Arrow源类型与可空性。
        如需使用 pandas，可在算子内部调用 df_in.to_pandas() 转换。
        """
        ...

    def configure(self, key: str, value: str):
        """接收配置参数"""
        self._config[key] = value

    def get_config(self, key: str, default: str = "") -> str:
        return self._config.get(key, default)

    def resolve_invocation(self, inputs, execution_context):
        """Describe this configured instance without executing work or loading rows.

        Authors with parsed defaults override this method using the same production
        parser/state consumed by work. JSON Schema defaults never configure an instance.
        Return only non-secret effective values and exact configuration references.
        """
        return dict(effective_parameters=dict(self._config), config_refs=[], inputs=inputs)


# 装饰器注册表（模块级）
_registered_operators: Dict[str, type] = {}
_registration_target = ContextVar('flowsql_registration_target', default=None)
_analysis_output = ContextVar('flowsql_analysis_output', default=None)


def publish_analysis(*, auxiliary=None, basis=None, views=None):
    """发布本次 work 的附属表、计算依据和展示声明；不改变主表返回值。"""
    context = _analysis_output.get()
    if context is None:
        raise RuntimeError('publish_analysis requires an active work invocation')
    if context:
        raise ValueError('analysis may be published once per invocation')
    auxiliary = dict(auxiliary or {})
    if len(auxiliary) > 32 or 'primary' in auxiliary:
        raise ValueError('invalid auxiliary dataset identities')
    for identity in auxiliary:
        if not isinstance(identity, str) or not identity or len(identity) > 80 or not all(
                c.isascii() and (c.isalnum() or c in '_-') for c in identity):
            raise ValueError('invalid auxiliary dataset identity')
    basis = copy.deepcopy(basis or {})
    views = copy.deepcopy(views or [])
    if not isinstance(basis, dict) or not isinstance(views, list):
        raise TypeError('basis must be an object and views an array')
    if len(json.dumps(dict(basis=basis, views=views), allow_nan=False).encode()) > 1048576:
        raise ValueError('analysis declarations exceed 1 MiB')
    context.update(auxiliary=auxiliary, basis=basis, views=views)


def execute_analysis(op, frame):
    """调用隔离上下文；异常时也必须清除，不能串到下一次调用。"""
    output = {}
    token = _analysis_output.set(output)
    try:
        return op.work(frame), output
    finally:
        _analysis_output.reset(token)


def register_operator(category: str, name: str, description: str = "", position: str = "DATA", data_contract=None):
    """装饰器：注册算子类

    用法:
        @register_operator(category="explore", name="chisquare", description="卡方分析")
        class ChiSquareOperator(OperatorBase):
            ...
    """
    def decorator(cls):
        if not issubclass(cls, OperatorBase):
            raise TypeError(f"{cls.__name__} must inherit from OperatorBase")

        key = f"{category}.{name}"
        declaration = copy.deepcopy(data_contract)
        if isinstance(declaration, str):
            declaration = {'contract_ref': declaration}
        if declaration is not None:
            if not isinstance(declaration, dict):
                raise TypeError('data_contract must be a JSON object or an exact reference')
            json.dumps(declaration, allow_nan=False)
        target = _registration_target.get()
        if target is None:
            target = _registered_operators
        if key in target and target[key].__module__ == cls.__module__:
            raise ValueError(f'duplicate operator {key}')
        target[key] = cls
        cls._data_contract = declaration

        # 注入默认 attribute 实现
        cls._decorator_attr = OperatorAttribute(
            category=category, name=name, description=description, position=position
        )

        # 提供 attribute 方法的默认实现
        def _attribute(self):
            return cls._decorator_attr
        cls.attribute = _attribute

        return cls
    return decorator


def get_registered_operators() -> Dict[str, type]:
    """获取通过装饰器注册的所有算子类"""
    return _registered_operators.copy()


def clear_registered_operators():
    """清空装饰器注册表（reload 前必须调用，否则已删除的算子会残留）"""
    _registered_operators.clear()
