# -*- coding: utf-8 -*-
"""شجرة البرنامج المجرّدة (AST) للغة ar (ltc).

كل عقدة تحمل ``span`` (الموقع في الملف المصدر) لاستخدامها في التشخيصات
والأدوات (المحرر، LSP، الـ debugger مستقبلًا).
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional


@dataclass
class Span:
    line: int = 1
    col: int = 1
    end_line: int = 1
    end_col: int = 1

    @classmethod
    def from_token(cls, token) -> "Span":
        return cls(token.line, token.col, token.end_line, token.end_col)

    def merge(self, other: "Span") -> "Span":
        if other is None:
            return self
        return Span(
            min(self.line, other.line),
            self.col if self.line <= other.line else other.col,
            max(self.end_line, other.end_line),
            other.end_col if other.end_line >= self.end_line else self.end_col,
        )


DEFAULT_SPAN = Span()


@dataclass(kw_only=True)
class Node:
    span: Span = field(default_factory=lambda: Span(), repr=False, compare=False)


# ===========================================================================
# عبارات النوع (Type Annotations)
# ===========================================================================

@dataclass(kw_only=True)
class TypeExpr(Node):
    name: str | None = None
    args: list["TypeExpr"] = field(default_factory=list)
    options: list["TypeExpr"] = field(default_factory=list)
    is_union: bool = False
    returns: "TypeExpr | None" = None


# ===========================================================================
# التعبيرات (Expressions)
# ===========================================================================

@dataclass(kw_only=True)
class Expr(Node):
    pass


@dataclass(kw_only=True)
class Name(Expr):
    id: str


@dataclass(kw_only=True)
class Literal(Expr):
    kind: str  # "int" | "float" | "str" | "bool" | "none" | "ellipsis"
    value: object = None
    raw: str | None = None
    is_fstring: bool = False


@dataclass(kw_only=True)
class Attribute(Expr):
    value: Expr
    attr: str


@dataclass(kw_only=True)
class Subscript(Expr):
    value: Expr
    slice: Expr


@dataclass(kw_only=True)
class Slice(Expr):
    lower: Expr | None = None
    upper: Expr | None = None
    step: Expr | None = None


@dataclass(kw_only=True)
class KeywordArg(Node):
    name: str | None  # None تعني **تعبير
    value: Expr


@dataclass(kw_only=True)
class Call(Expr):
    func: Expr
    args: list[Expr] = field(default_factory=list)
    keywords: list[KeywordArg] = field(default_factory=list)


@dataclass(kw_only=True)
class BinOp(Expr):
    left: Expr
    op: str
    right: Expr


@dataclass(kw_only=True)
class UnaryOp(Expr):
    op: str
    operand: Expr


@dataclass(kw_only=True)
class BoolOp(Expr):
    op: str  # "and" | "or"
    values: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Compare(Expr):
    left: Expr
    ops: list[str] = field(default_factory=list)
    comparators: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class IfExp(Expr):
    test: Expr
    body: Expr
    orelse: Expr


@dataclass(kw_only=True)
class Lambda(Expr):
    params: list["Param"] = field(default_factory=list)
    body: Expr | None = None


@dataclass(kw_only=True)
class List(Expr):
    elts: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Tuple(Expr):
    elts: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Set(Expr):
    elts: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Dict(Expr):
    keys: list[Expr | None] = field(default_factory=list)  # None = **تعبير
    values: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Comprehension(Node):
    target: Expr
    iter: Expr
    ifs: list[Expr] = field(default_factory=list)
    is_async: bool = False


@dataclass(kw_only=True)
class ListComp(Expr):
    elt: Expr
    generators: list[Comprehension] = field(default_factory=list)


@dataclass(kw_only=True)
class SetComp(Expr):
    elt: Expr
    generators: list[Comprehension] = field(default_factory=list)


@dataclass(kw_only=True)
class DictComp(Expr):
    key: Expr
    value: Expr
    generators: list[Comprehension] = field(default_factory=list)


@dataclass(kw_only=True)
class GeneratorExp(Expr):
    elt: Expr
    generators: list[Comprehension] = field(default_factory=list)


@dataclass(kw_only=True)
class Starred(Expr):
    value: Expr


@dataclass(kw_only=True)
class NamedExpr(Expr):
    target: Name
    value: Expr


@dataclass(kw_only=True)
class Await(Expr):
    value: Expr


@dataclass(kw_only=True)
class Yield(Expr):
    value: Expr | None = None
    is_from: bool = False


# ===========================================================================
# الجمل (Statements)
# ===========================================================================

@dataclass(kw_only=True)
class Stmt(Node):
    pass


@dataclass(kw_only=True)
class Module(Node):
    body: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class ExprStmt(Stmt):
    value: Expr


@dataclass(kw_only=True)
class Assign(Stmt):
    targets: list[Expr] = field(default_factory=list)
    value: Expr


@dataclass(kw_only=True)
class AnnAssign(Stmt):
    target: Expr
    annotation: TypeExpr
    value: Expr | None = None
    simple: bool = False


@dataclass(kw_only=True)
class AugAssign(Stmt):
    target: Expr
    op: str
    value: Expr


@dataclass(kw_only=True)
class Param(Node):
    name: str
    annotation: TypeExpr | None = None
    default: Expr | None = None
    kind: str = "arg"  # arg | posonly | vararg | kwonly | kwarg


@dataclass(kw_only=True)
class FunctionDef(Stmt):
    name: str
    params: list[Param] = field(default_factory=list)
    returns: TypeExpr | None = None
    body: list[Stmt] = field(default_factory=list)
    decorators: list[Expr] = field(default_factory=list)
    is_async: bool = False


@dataclass(kw_only=True)
class ClassDef(Stmt):
    name: str
    bases: list[Expr] = field(default_factory=list)
    keywords: list[KeywordArg] = field(default_factory=list)
    body: list[Stmt] = field(default_factory=list)
    decorators: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Return(Stmt):
    value: Expr | None = None


@dataclass(kw_only=True)
class Delete(Stmt):
    targets: list[Expr] = field(default_factory=list)


@dataclass(kw_only=True)
class Raise(Stmt):
    exc: Expr | None = None
    cause: Expr | None = None


@dataclass(kw_only=True)
class Assert(Stmt):
    test: Expr
    msg: Expr | None = None


@dataclass(kw_only=True)
class Pass(Stmt):
    pass


@dataclass(kw_only=True)
class Break(Stmt):
    pass


@dataclass(kw_only=True)
class Continue(Stmt):
    pass


@dataclass(kw_only=True)
class Alias(Node):
    name: str
    py_name: str
    asname: str | None = None


@dataclass(kw_only=True)
class Import(Stmt):
    names: list[Alias] = field(default_factory=list)


@dataclass(kw_only=True)
class ImportFrom(Stmt):
    module: str
    py_module: str
    names: list[Alias] = field(default_factory=list)
    level: int = 0


@dataclass(kw_only=True)
class Global(Stmt):
    names: list[str] = field(default_factory=list)


@dataclass(kw_only=True)
class Nonlocal(Stmt):
    names: list[str] = field(default_factory=list)


@dataclass(kw_only=True)
class If(Stmt):
    test: Expr
    body: list[Stmt] = field(default_factory=list)
    orelse: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class While(Stmt):
    test: Expr
    body: list[Stmt] = field(default_factory=list)
    orelse: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class For(Stmt):
    target: Expr
    iter: Expr
    body: list[Stmt] = field(default_factory=list)
    orelse: list[Stmt] = field(default_factory=list)
    is_async: bool = False


@dataclass(kw_only=True)
class ExceptHandler(Node):
    type: Expr | None = None
    name: str | None = None
    body: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class Try(Stmt):
    body: list[Stmt] = field(default_factory=list)
    handlers: list[ExceptHandler] = field(default_factory=list)
    orelse: list[Stmt] = field(default_factory=list)
    finalbody: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class WithItem(Node):
    context_expr: Expr
    optional_vars: Expr | None = None


@dataclass(kw_only=True)
class With(Stmt):
    items: list[WithItem] = field(default_factory=list)
    body: list[Stmt] = field(default_factory=list)
    is_async: bool = False


# ---------------------------------------------------------------------------
# مطابقة الأنماط (match/case)
# ---------------------------------------------------------------------------

@dataclass(kw_only=True)
class Pattern(Node):
    pass


@dataclass(kw_only=True)
class MatchValue(Pattern):
    value: Expr


@dataclass(kw_only=True)
class MatchSingleton(Pattern):
    value: object = None


@dataclass(kw_only=True)
class MatchCapture(Pattern):
    name: str | None = None  # None تعني النمط العام _


@dataclass(kw_only=True)
class MatchStar(Pattern):
    name: str | None = None


@dataclass(kw_only=True)
class MatchSequence(Pattern):
    patterns: list[Pattern] = field(default_factory=list)


@dataclass(kw_only=True)
class MatchMapping(Pattern):
    keys: list[Expr] = field(default_factory=list)
    patterns: list[Pattern] = field(default_factory=list)
    rest: str | None = None


@dataclass(kw_only=True)
class MatchClass(Pattern):
    cls: Expr
    patterns: list[Pattern] = field(default_factory=list)
    kwd_attrs: list[str] = field(default_factory=list)
    kwd_patterns: list[Pattern] = field(default_factory=list)


@dataclass(kw_only=True)
class MatchOr(Pattern):
    patterns: list[Pattern] = field(default_factory=list)


@dataclass(kw_only=True)
class MatchAs(Pattern):
    pattern: Pattern | None = None
    name: str | None = None


@dataclass(kw_only=True)
class MatchCase(Node):
    pattern: Pattern
    guard: Expr | None = None
    body: list[Stmt] = field(default_factory=list)


@dataclass(kw_only=True)
class Match(Stmt):
    subject: Expr
    cases: list[MatchCase] = field(default_factory=list)


# ===========================================================================
# مساعدات الزيارة
# ===========================================================================

def iter_child_nodes(node: Node):
    """يمر على العقد الأبناء المباشرة لأي عقدة."""
    for value in vars(node).values():
        if isinstance(value, Node):
            yield value
        elif isinstance(value, list):
            for item in value:
                if isinstance(item, Node):
                    yield item


def walk(node: Node):
    """يمر على العقدة وكل أبنائها."""
    yield node
    for child in iter_child_nodes(node):
        yield from walk(child)
