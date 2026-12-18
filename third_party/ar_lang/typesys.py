# -*- coding: utf-8 -*-
"""تمثيل الأنواع وعمليات التوافق لنظام أنواع لغة ar (ltc) — المرحلة 2.

النظام تدريجي (Gradual Typing): النوع ``أي`` (ANY) متوافق مع كل شيء،
والمتغيرات/الدوال غير المعلَّمة تُستنتج أنواعها تلقائيًا حيث أمكن.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Union as _Union


class Type:
    pass


@dataclass(frozen=True)
class TPrim(Type):
    name: str  # عدد | عدد_عشري | نص | منطقي | لاشيء | أي | بايت


INT = TPrim("عدد")
FLOAT = TPrim("عدد_عشري")
STR = TPrim("نص")
BOOL = TPrim("منطقي")
NONE = TPrim("لاشيء")
ANY = TPrim("أي")
BYTES = TPrim("بايت")


@dataclass(frozen=True)
class TList(Type):
    item: Type = field(default=ANY)


@dataclass(frozen=True)
class TSet(Type):
    item: Type = field(default=ANY)


@dataclass(frozen=True)
class TTuple(Type):
    items: tuple[Type, ...] = ()


@dataclass(frozen=True)
class TDict(Type):
    key: Type = field(default=ANY)
    value: Type = field(default=ANY)


@dataclass(frozen=True)
class ParamSig:
    name: str
    type: Type
    kind: str = "arg"  # arg | posonly | vararg | kwonly | kwarg
    has_default: bool = False


@dataclass(frozen=True)
class TFunc(Type):
    params: tuple[ParamSig, ...] = ()
    returns: Type = field(default=ANY)


@dataclass(frozen=True)
class TClass(Type):
    name: str


@dataclass(frozen=True)
class TUnion(Type):
    options: tuple[Type, ...] = ()


NumericT = _Union[TPrim, None]
_NUMERIC = {INT, FLOAT}


def is_any(t: Type) -> bool:
    return t == ANY


def is_none(t: Type) -> bool:
    return t == NONE


def is_numeric(t: Type) -> bool:
    return t in _NUMERIC


def type_name(t: Type) -> str:
    if isinstance(t, TPrim):
        return t.name
    if isinstance(t, TList):
        return f"قائمة[{type_name(t.item)}]"
    if isinstance(t, TSet):
        return f"مجموعة[{type_name(t.item)}]"
    if isinstance(t, TTuple):
        return "(" + "، ".join(type_name(i) for i in t.items) + ")"
    if isinstance(t, TDict):
        return f"قاموس[{type_name(t.key)}، {type_name(t.value)}]"
    if isinstance(t, TClass):
        return t.name
    if isinstance(t, TUnion):
        return " أو ".join(_dedupe([type_name(o) for o in t.options]))
    if isinstance(t, TFunc):
        parts = []
        for p in t.params:
            prefix = "*" if p.kind == "vararg" else "**" if p.kind == "kwarg" else ""
            parts.append(f"{prefix}{type_name(p.type)}")
        return f"دالة({', '.join(parts)}) -> {type_name(t.returns)}"
    return "أي"


def _dedupe(items: list) -> list:
    out = []
    for item in items:
        if item not in out:
            out.append(item)
    return out


def flatten_union(t: Type) -> list[Type]:
    if isinstance(t, TUnion):
        out: list[Type] = []
        for opt in t.options:
            out.extend(flatten_union(opt))
        return out
    return [t]


def make_union(types: list[Type]) -> Type:
    flat: list[Type] = []
    for t in types:
        for opt in flatten_union(t):
            if opt not in flat:
                flat.append(opt)
    if not flat:
        return ANY
    if ANY in flat or len(flat) > 8:
        return ANY
    if len(flat) == 1:
        return flat[0]
    return TUnion(tuple(flat))


def join_types(types: list[Type]) -> Type:
    """يجمع نوعين أو أكثر (نتيجة if/else، عناصر قائمة، استنتاج الإرجاع)."""
    if not types:
        return ANY
    flat: list[Type] = []
    for t in types:
        flat.extend(flatten_union(t))
    if not flat:
        return ANY
    if ANY in flat:
        return ANY
    # كلها أعداد: عدد + عدد_عشري = عدد_عشري
    if all(is_numeric(t) for t in flat):
        return FLOAT if FLOAT in flat else INT
    unique: list[Type] = []
    for t in flat:
        if t not in unique:
            unique.append(t)
    if len(unique) == 1:
        return unique[0]
    return make_union(unique)


def is_assignable(value: Type, target: Type) -> bool:
    """هل يمكن استخدام قيمة من نوع value حيث يُتوقع target؟"""
    if value == ANY or target == ANY:
        return True
    if isinstance(target, TUnion):
        if isinstance(value, TUnion):
            return all(is_assignable(v, target) for v in value.options)
        return any(is_assignable(value, opt) for opt in target.options)
    if isinstance(value, TUnion):
        return all(is_assignable(v, target) for v in value.options)
    if value == target:
        return True
    if value == INT and target == FLOAT:
        return True
    if isinstance(value, TList) and isinstance(target, TList):
        return is_assignable(value.item, target.item)
    if isinstance(value, TSet) and isinstance(target, TSet):
        return is_assignable(value.item, target.item)
    if isinstance(value, TDict) and isinstance(target, TDict):
        return is_assignable(value.key, target.key) and is_assignable(value.value, target.value)
    if isinstance(value, TTuple) and isinstance(target, TTuple):
        return len(value.items) == len(target.items) and all(
            is_assignable(v, t) for v, t in zip(value.items, target.items)
        )
    if isinstance(value, TFunc) and isinstance(target, TFunc):
        if not is_assignable(value.returns, target.returns):
            return False
        v_params = [p for p in value.params if p.kind not in ("vararg", "kwarg")]
        t_params = [p for p in target.params if p.kind not in ("vararg", "kwarg")]
        if len(v_params) != len(t_params):
            return False
        return all(
            is_assignable(tp.type, vp.type) and is_assignable(vp.type, tp.type)
            for vp, tp in zip(v_params, t_params)
        )
    if isinstance(value, TClass) and isinstance(target, TClass):
        return value.name == target.name
    return False
