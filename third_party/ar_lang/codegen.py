# -*- coding: utf-8 -*-
"""مولّد كود Python من شجرة AST الخاصة بلغة ar (ltc).

هذا هو الـ Backend المؤقت للمرحلة 1: يأخذ AST الخاص بينا ويولّد كود Python
مكافئًا (مع خريطة طرق/وحدات/وسائط عربية) حتى تعمل المشاريع الحالية كما هي.
"""

from __future__ import annotations

from . import ast_nodes as A
from .keywords import map_attr, map_kwarg
from .normalize import normalize_word

RUNTIME_IMPORT_LINE = "from ar_lang.runtime import *  # noqa: F401,F403\n"

_BIN_PREC = {
    "or": 1,
    "and": 2,
    "not": 3,
    "==": 4, "!=": 4, "<": 4, "<=": 4, ">": 4, ">=": 4,
    "in": 4, "not in": 4, "is": 4, "is not": 4,
    "|": 5,
    "^": 6,
    "&": 7,
    "<<": 8, ">>": 8,
    "+": 9, "-": 9,
    "*": 10, "/": 10, "//": 10, "%": 10,
    "+u": 11, "-u": 11, "~": 11,
    "**": 12,
    "atom": 13,
}

_COMPARE_OPS = {"==", "!=", "<", "<=", ">", ">=", "in", "not in", "is", "is not"}


def _expr_precedence(node: A.Expr) -> int:
    if isinstance(node, A.BoolOp):
        return _BIN_PREC.get(node.op, 1)
    if isinstance(node, A.Compare):
        return 4
    if isinstance(node, A.UnaryOp):
        return _BIN_PREC.get("not" if node.op == "not" else node.op, 3)
    if isinstance(node, A.BinOp):
        return _BIN_PREC.get(node.op, 9)
    if isinstance(node, A.IfExp):
        return 0
    if isinstance(node, (A.Yield, A.Lambda, A.NamedExpr)):
        return 0
    if isinstance(node, (A.Name, A.Literal, A.List, A.Tuple, A.Set, A.Dict)):
        return 13
    if isinstance(node, (A.ListComp, A.SetComp, A.DictComp, A.GeneratorExp)):
        return 13
    if isinstance(node, (A.Attribute, A.Subscript, A.Call)):
        return 13
    if isinstance(node, A.Starred):
        return 11
    return 13


class CodeGenerator:
    def __init__(self, module: A.Module, *, add_runtime_import: bool = True):
        self.module = module
        self.add_runtime_import = add_runtime_import
        self.lines: list[str] = []

    # ------------------------------------------------------------------
    # التعبيرات
    # ------------------------------------------------------------------
    def expr(self, node: A.Expr, parent_prec: int = 0) -> str:
        text = self._expr_inner(node)
        prec = _expr_precedence(node)
        if prec < parent_prec:
            return f"({text})"
        return text

    def _expr_inner(self, node: A.Expr) -> str:
        if isinstance(node, A.Name):
            return node.id
        if isinstance(node, A.Literal):
            return self._literal(node)
        if isinstance(node, A.Attribute):
            base = self.expr(node.value, 13)
            return f"{base}.{node.attr}"
        if isinstance(node, A.Subscript):
            base = self.expr(node.value, 13)
            return f"{base}[{self._subscript_slice(node.slice)}]"
        if isinstance(node, A.Call):
            return self._call(node)
        if isinstance(node, A.BinOp):
            prec = _BIN_PREC.get(node.op, 9)
            if node.op == "**":
                left = self.expr(node.left, prec + 1)
                right = self.expr(node.right, prec)
            else:
                left = self.expr(node.left, prec)
                right = self.expr(node.right, prec + 1)
            return f"{left} {node.op} {right}"
        if isinstance(node, A.UnaryOp):
            operand = self.expr(node.operand, _BIN_PREC["not"] if node.op == "not" else 11)
            if node.op == "not":
                return f"not {operand}"
            if operand.startswith(node.op) and node.op in ("+", "-"):
                return f"{node.op} {operand}"
            return f"{node.op}{operand}"
        if isinstance(node, A.BoolOp):
            prec = _BIN_PREC[node.op]
            parts = [self.expr(v, prec + 1 if i else prec) for i, v in enumerate(node.values)]
            return f" {node.op} ".join(parts)
        if isinstance(node, A.Compare):
            parts = [self.expr(node.left, 5)]
            for op, comp in zip(node.ops, node.comparators):
                parts.append(op)
                parts.append(self.expr(comp, 5))
            return " ".join(parts)
        if isinstance(node, A.IfExp):
            body = self.expr(node.body, 1)
            test = self.expr(node.test, 1)
            orelse = self.expr(node.orelse, 0)
            return f"{body} if {test} else {orelse}"
        if isinstance(node, A.List):
            return "[" + ", ".join(self.expr(e) for e in node.elts) + "]"
        if isinstance(node, A.Tuple):
            inner = ", ".join(self.expr(e) for e in node.elts)
            if len(node.elts) == 1:
                inner += ","
            return f"({inner})"
        if isinstance(node, A.Set):
            return "{" + ", ".join(self.expr(e) for e in node.elts) + "}"
        if isinstance(node, A.Dict):
            parts = []
            for key, value in zip(node.keys, node.values):
                if key is None:
                    parts.append(f"**{self.expr(value)}")
                else:
                    parts.append(f"{self.expr(key)}: {self.expr(value)}")
            return "{" + ", ".join(parts) + "}"
        if isinstance(node, A.ListComp):
            return f"[{self.expr(node.elt)} {self._comp_clauses(node.generators)}]"
        if isinstance(node, A.SetComp):
            return f"{{{self.expr(node.elt)} {self._comp_clauses(node.generators)}}}"
        if isinstance(node, A.DictComp):
            return f"{{{self.expr(node.key)}: {self.expr(node.value)} {self._comp_clauses(node.generators)}}}"
        if isinstance(node, A.GeneratorExp):
            return f"({self.expr(node.elt)} {self._comp_clauses(node.generators)})"
        if isinstance(node, A.Starred):
            return f"*{self.expr(node.value)}"
        if isinstance(node, A.Yield):
            if node.value is None:
                return "yield"
            return f"yield {self.expr(node.value)}"
        if isinstance(node, A.Await):
            return f"await {self.expr(node.value)}"
        if isinstance(node, A.NamedExpr):
            return f"({self.expr(node.target)} := {self.expr(node.value)})"
        if isinstance(node, A.Lambda):
            params = self._params(node.params, allow_annotations=False)
            return f"lambda {params}: {self.expr(node.body)}" if params else f"lambda: {self.expr(node.body)}"
        if isinstance(node, A.Slice):
            return self._slice_text(node)
        return f"/* غير مدعوم: {type(node).__name__} */"

    def _literal(self, node: A.Literal) -> str:
        if node.kind == "str" and node.raw is not None:
            return node.raw
        if node.kind == "int" and node.raw is not None:
            return node.raw
        if node.kind == "float" and node.raw is not None:
            return node.raw
        if node.kind == "none":
            return "None"
        if node.kind == "bool":
            return "True" if node.value else "False"
        if node.kind == "ellipsis":
            return "..."
        return repr(node.value)

    def _call(self, node: A.Call) -> str:
        if isinstance(node.func, A.Attribute):
            base = self.expr(node.func.value, 13)
            mapped = mapped_attr = node.func.attr
            if normalize_word(mapped) != "":
                mapped_attr = map_attr(mapped)
            func_text = f"{base}.{mapped_attr}"
        else:
            func_text = self.expr(node.func, 13)
        args = [self.expr(a) for a in node.args]
        for kw in node.keywords:
            if kw.name is None:
                args.append(f"**{self.expr(kw.value)}")
            else:
                args.append(f"{map_kwarg(kw.name)}={self.expr(kw.value)}")
        return f"{func_text}({', '.join(args)})"

    def _comp_clauses(self, generators: list[A.Comprehension]) -> str:
        parts = []
        for gen in generators:
            prefix = "async for" if gen.is_async else "for"
            part = f"{prefix} {self.expr(gen.target)} in {self.expr(gen.iter)}"
            for cond in gen.ifs:
                part += f" if {self.expr(cond)}"
            parts.append(part)
        return " ".join(parts)

    def _subscript_slice(self, node: A.Expr) -> str:
        if isinstance(node, A.Slice):
            return self._slice_text(node)
        if isinstance(node, A.Tuple):
            return ", ".join(
                self._slice_text(e) if isinstance(e, A.Slice) else self.expr(e) for e in node.elts
            )
        return self.expr(node)

    def _slice_text(self, node: A.Slice) -> str:
        lower = self.expr(node.lower) if node.lower is not None else ""
        upper = self.expr(node.upper) if node.upper is not None else ""
        if node.step is not None:
            return f"{lower}:{upper}:{self.expr(node.step)}"
        return f"{lower}:{upper}"

    # ------------------------------------------------------------------
    # التعليقات النوعية
    # ------------------------------------------------------------------
    def type_expr(self, node: A.TypeExpr) -> str:
        if node is None:
            return "أي"
        if node.is_union:
            return " | ".join(self.type_expr(opt) for opt in node.options)
        if node.name == "دالة":
            parts = [self.type_expr(a) for a in node.args]
            if node.returns is not None:
                parts.append(self.type_expr(node.returns))
            if len(parts) == 1 and node.returns is None:
                return f"دالة[{parts[0]}]"
            inner = ", ".join(parts) if parts else "أي"
            return f"دالة[{inner}]"
        if node.name is None:
            return "أي"
        if node.args:
            return f"{node.name}[{', '.join(self.type_expr(a) for a in node.args)}]"
        return node.name

    # ------------------------------------------------------------------
    # الجمل
    # ------------------------------------------------------------------
    def _line(self, indent: int, text: str) -> None:
        self.lines.append("    " * indent + text)

    def _body(self, body: list[A.Stmt], indent: int) -> None:
        if not body:
            self._line(indent, "pass")
            return
        for stmt in body:
            self.stmt(stmt, indent)

    def stmt(self, node: A.Stmt, indent: int = 0) -> None:
        if isinstance(node, A.ExprStmt):
            self._line(indent, self.expr(node.value))
        elif isinstance(node, A.Assign):
            targets = " = ".join(self.expr(t) for t in node.targets)
            self._line(indent, f"{targets} = {self.expr(node.value)}")
        elif isinstance(node, A.AnnAssign):
            ann = self.type_expr(node.annotation)
            if node.value is not None:
                self._line(indent, f"{self.expr(node.target)}: {ann} = {self.expr(node.value)}")
            else:
                self._line(indent, f"{self.expr(node.target)}: {ann}")
        elif isinstance(node, A.AugAssign):
            self._line(indent, f"{self.expr(node.target)} {node.op}= {self.expr(node.value)}")
        elif isinstance(node, A.Return):
            if node.value is None:
                self._line(indent, "return")
            else:
                self._line(indent, f"return {self.expr(node.value)}")
        elif isinstance(node, A.Pass):
            self._line(indent, "pass")
        elif isinstance(node, A.Break):
            self._line(indent, "break")
        elif isinstance(node, A.Continue):
            self._line(indent, "continue")
        elif isinstance(node, A.Delete):
            self._line(indent, "del " + ", ".join(self.expr(t) for t in node.targets))
        elif isinstance(node, A.Assert):
            text = f"assert {self.expr(node.test)}"
            if node.msg is not None:
                text += f", {self.expr(node.msg)}"
            self._line(indent, text)
        elif isinstance(node, A.Raise):
            text = "raise"
            if node.exc is not None:
                text += f" {self.expr(node.exc)}"
                if node.cause is not None:
                    text += f" from {self.expr(node.cause)}"
            self._line(indent, text)
        elif isinstance(node, A.FunctionDef):
            for dec in node.decorators:
                self._line(indent, "@" + self.expr(dec))
            prefix = "async def" if node.is_async else "def"
            sig = f"{prefix} {node.name}({self._params(node.params)})"
            if node.returns is not None:
                sig += f" -> {self.type_expr(node.returns)}"
            self._line(indent, sig + ":")
            self._body(node.body, indent + 1)
        elif isinstance(node, A.ClassDef):
            for dec in node.decorators:
                self._line(indent, "@" + self.expr(dec))
            bases = [self.expr(b) for b in node.bases]
            for kw in node.keywords:
                if kw.name is None:
                    bases.append(f"**{self.expr(kw.value)}")
                else:
                    bases.append(f"{map_kwarg(kw.name)}={self.expr(kw.value)}")
            head = f"class {node.name}"
            if bases:
                head += f"({', '.join(bases)})"
            self._line(indent, head + ":")
            self._body(node.body, indent + 1)
        elif isinstance(node, A.If):
            self._emit_if(node, indent, "if")
        elif isinstance(node, A.While):
            self._line(indent, f"while {self.expr(node.test)}:")
            self._body(node.body, indent + 1)
            if node.orelse:
                self._line(indent, "else:")
                self._body(node.orelse, indent + 1)
        elif isinstance(node, A.For):
            prefix = "async for" if node.is_async else "for"
            self._line(indent, f"{prefix} {self.expr(node.target)} in {self.expr(node.iter)}:")
            self._body(node.body, indent + 1)
            if node.orelse:
                self._line(indent, "else:")
                self._body(node.orelse, indent + 1)
        elif isinstance(node, A.Try):
            self._line(indent, "try:")
            self._body(node.body, indent + 1)
            for handler in node.handlers:
                if handler.type is None:
                    head = "except:"
                else:
                    head = f"except {self.expr(handler.type)}"
                    if handler.name:
                        head += f" as {handler.name}"
                    head += ":"
                self._line(indent, head)
                self._body(handler.body, indent + 1)
            if node.orelse:
                self._line(indent, "else:")
                self._body(node.orelse, indent + 1)
            if node.finalbody:
                self._line(indent, "finally:")
                self._body(node.finalbody, indent + 1)
        elif isinstance(node, A.With):
            prefix = "async with" if node.is_async else "with"
            items = []
            for item in node.items:
                text = self.expr(item.context_expr)
                if item.optional_vars is not None:
                    text += f" as {self.expr(item.optional_vars)}"
                items.append(text)
            self._line(indent, f"{prefix} {', '.join(items)}:")
            self._body(node.body, indent + 1)
        elif isinstance(node, A.Import):
            parts = []
            for alias in node.names:
                text = alias.py_name or alias.name
                if alias.asname:
                    text += f" as {alias.asname}"
                parts.append(text)
            self._line(indent, "import " + ", ".join(parts))
        elif isinstance(node, A.ImportFrom):
            names = []
            for alias in node.names:
                if alias.name == "*" or alias.py_name == "*":
                    names.append("*")
                else:
                    text = alias.py_name or alias.name
                    if alias.asname:
                        text += f" as {alias.asname}"
                    names.append(text)
            dots = "." * node.level
            self._line(indent, f"from {dots}{node.py_module or node.module} import {', '.join(names)}")
        elif isinstance(node, A.Global):
            self._line(indent, "global " + ", ".join(node.names))
        elif isinstance(node, A.Nonlocal):
            self._line(indent, "nonlocal " + ", ".join(node.names))
        elif isinstance(node, A.Match):
            self._line(indent, f"match {self.expr(node.subject)}:")
            for case in node.cases:
                pattern = self._pattern(case.pattern)
                head = f"case {pattern}"
                if case.guard is not None:
                    head += f" if {self.expr(case.guard)}"
                self._line(indent + 1, head + ":")
                self._body(case.body, indent + 2)
        else:
            self._line(indent, f"# غير مدعوم: {type(node).__name__}")

    def _pattern(self, node: A.Pattern, nested: bool = False) -> str:
        if isinstance(node, A.MatchValue):
            return self.expr(node.value)
        if isinstance(node, A.MatchSingleton):
            if node.value is None:
                return "None"
            return "True" if node.value else "False"
        if isinstance(node, A.MatchCapture):
            return node.name or "_"
        if isinstance(node, A.MatchStar):
            return "*" + (node.name or "_")
        if isinstance(node, A.MatchSequence):
            return "[" + ", ".join(self._pattern(p, True) for p in node.patterns) + "]"
        if isinstance(node, A.MatchMapping):
            parts = [
                f"{self.expr(k)}: {self._pattern(p, True)}"
                for k, p in zip(node.keys, node.patterns)
            ]
            if node.rest:
                parts.append(f"**{node.rest}")
            return "{" + ", ".join(parts) + "}"
        if isinstance(node, A.MatchClass):
            parts = [self._pattern(p, True) for p in node.patterns]
            for attr, pat in zip(node.kwd_attrs, node.kwd_patterns):
                parts.append(f"{attr}={self._pattern(pat, True)}")
            return f"{self.expr(node.cls)}(" + ", ".join(parts) + ")"
        if isinstance(node, A.MatchOr):
            text = " | ".join(self._pattern(p, True) for p in node.patterns)
            return f"({text})" if nested else text
        if isinstance(node, A.MatchAs):
            if node.pattern is None:
                return node.name or "_"
            return f"{self._pattern(node.pattern, True)} as {node.name}"
        return "_"

    def _emit_if(self, node: A.If, indent: int, keyword: str) -> None:
        self._line(indent, f"{keyword} {self.expr(node.test)}:")
        self._body(node.body, indent + 1)
        if not node.orelse:
            return
        if len(node.orelse) == 1 and isinstance(node.orelse[0], A.If):
            self._emit_if(node.orelse[0], indent, "elif")
        else:
            self._line(indent, "else:")
            self._body(node.orelse, indent + 1)

    def _params(self, params: list[A.Param], *, allow_annotations: bool = True) -> str:
        parts: list[str] = []
        has_vararg = any(p.kind == "vararg" for p in params)
        kwonly_marker_added = False
        for idx, p in enumerate(params):
            if p.kind == "kwonly" and not has_vararg and not kwonly_marker_added:
                parts.append("*")
                kwonly_marker_added = True
            text = ""
            if p.kind == "vararg":
                text = "*" + p.name
            elif p.kind == "kwarg":
                text = "**" + p.name
            else:
                text = p.name
            if allow_annotations and p.annotation is not None:
                text += f": {self.type_expr(p.annotation)}"
            if p.default is not None:
                text += f" = {self.expr(p.default)}"
            parts.append(text)
            if p.kind == "posonly" and (
                idx + 1 == len(params) or params[idx + 1].kind != "posonly"
            ):
                parts.append("/")
        return ", ".join(parts)

    # ------------------------------------------------------------------
    # نقطة الدخول
    # ------------------------------------------------------------------
    def generate(self) -> str:
        self.lines = []
        if self.add_runtime_import:
            if _has_annotations(self.module):
                self.lines.append("from __future__ import annotations")
            self.lines.append(RUNTIME_IMPORT_LINE.rstrip("\n"))
        elif _has_annotations(self.module):
            self.lines.append("from __future__ import annotations")
        for stmt in self.module.body:
            self.stmt(stmt, 0)
        result = "\n".join(self.lines)
        if result and not result.endswith("\n"):
            result += "\n"
        return result


def _has_annotations(module: A.Module) -> bool:
    for node in A.walk(module):
        if isinstance(node, A.AnnAssign):
            return True
        if isinstance(node, (A.FunctionDef, A.Lambda)):
            if getattr(node, "returns", None) is not None:
                return True
            if any(p.annotation is not None for p in node.params):
                return True
    return False


def generate(module: A.Module, *, add_runtime_import: bool = True) -> str:
    return CodeGenerator(module, add_runtime_import=add_runtime_import).generate()
