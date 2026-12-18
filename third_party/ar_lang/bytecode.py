# -*- coding: utf-8 -*-
"""الـ backend المستقل الأول للغة ar: AST إلى bytecode قابل للحفظ.

لا تعتمد هذه الوحدة على ``compile`` أو ``exec``.  الـ VM في :mod:`ar_lang.vm`
تنفذ التعليمات الناتجة مباشرة.  صيغة ``.arbc`` هي JSON مقروءة ومُرقّمة، كي
تكون مستقلة وقابلة للفحص قبل نقل وقت التشغيل إلى Rust.
"""

from __future__ import annotations

import ast as py_ast
import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from . import ast_nodes as A
from .keywords import map_attr, map_kwarg

FORMAT = "arbc"
VERSION = 1


@dataclass
class Instruction:
    op: str
    arg: Any = None
    line: int = 1
    col: int = 1


@dataclass
class Code:
    name: str
    instructions: list[Instruction] = field(default_factory=list)
    params: list[str] = field(default_factory=list)
    defaults: int = 0
    param_kinds: list[str] = field(default_factory=list)
    default_flags: list[bool] = field(default_factory=list)
    kind: str = "module"
    global_names: list[str] = field(default_factory=list)
    nonlocal_names: list[str] = field(default_factory=list)
    local_names: list[str] = field(default_factory=list)
    is_async: bool = False
    is_generator: bool = False


class CompileError(Exception):
    pass


def _scan_declarations(stmts: list[A.Stmt], glob: set[str], nonloc: set[str]) -> None:
    """يجمع إعلانات global/nonlocal في نطاق واحد دون اختراق الدوال/الأصناف."""
    for stmt in stmts:
        if isinstance(stmt, A.Global):
            glob.update(stmt.names)
        elif isinstance(stmt, A.Nonlocal):
            nonloc.update(stmt.names)
        elif isinstance(stmt, (A.FunctionDef, A.ClassDef)):
            continue
        elif isinstance(stmt, (A.For, A.While)):
            _scan_declarations(stmt.body, glob, nonloc)
            _scan_declarations(stmt.orelse, glob, nonloc)
        elif isinstance(stmt, A.If):
            _scan_declarations(stmt.body, glob, nonloc)
            _scan_declarations(stmt.orelse, glob, nonloc)
        elif isinstance(stmt, A.Match):
            for case in stmt.cases:
                _scan_declarations(case.body, glob, nonloc)
        elif isinstance(stmt, A.Try):
            _scan_declarations(stmt.body, glob, nonloc)
            for handler in stmt.handlers:
                _scan_declarations(handler.body, glob, nonloc)
            _scan_declarations(stmt.orelse, glob, nonloc)
            _scan_declarations(stmt.finalbody, glob, nonloc)
        elif isinstance(stmt, A.With):
            _scan_declarations(stmt.body, glob, nonloc)


def _scan_target(target: A.Expr, bound: set[str], *, include_walrus: bool = True) -> None:
    if isinstance(target, A.Name):
        bound.add(target.id)
    elif isinstance(target, (A.Tuple, A.List)):
        for elt in target.elts:
            _scan_target(elt, bound, include_walrus=include_walrus)
    elif isinstance(target, A.Starred):
        _scan_target(target.value, bound, include_walrus=include_walrus)


def _scan_expr_names(expr: A.Expr | None, bound: set[str]) -> None:
    """يجمع أهداف walrus في تعبير (والفهميات) دون الدخول في أجسام lambda."""
    if expr is None:
        return
    if isinstance(expr, A.NamedExpr):
        _scan_target(expr.target, bound)
        _scan_expr_names(expr.value, bound)
        return
    if isinstance(expr, A.Lambda):
        for p in expr.params:
            _scan_expr_names(p.default, bound)
        return
    if isinstance(expr, A.Attribute):
        _scan_expr_names(expr.value, bound)
    elif isinstance(expr, A.Subscript):
        _scan_expr_names(expr.value, bound)
        _scan_expr_names(expr.slice, bound)
    elif isinstance(expr, A.Slice):
        _scan_expr_names(expr.lower, bound)
        _scan_expr_names(expr.upper, bound)
        _scan_expr_names(expr.step, bound)
    elif isinstance(expr, A.Call):
        _scan_expr_names(expr.func, bound)
        for a in expr.args:
            _scan_expr_names(a, bound)
        for kw in expr.keywords:
            _scan_expr_names(kw.value, bound)
    elif isinstance(expr, A.BinOp):
        _scan_expr_names(expr.left, bound)
        _scan_expr_names(expr.right, bound)
    elif isinstance(expr, A.UnaryOp):
        _scan_expr_names(expr.operand, bound)
    elif isinstance(expr, A.BoolOp):
        for v in expr.values:
            _scan_expr_names(v, bound)
    elif isinstance(expr, A.Compare):
        _scan_expr_names(expr.left, bound)
        for c in expr.comparators:
            _scan_expr_names(c, bound)
    elif isinstance(expr, A.IfExp):
        _scan_expr_names(expr.test, bound)
        _scan_expr_names(expr.body, bound)
        _scan_expr_names(expr.orelse, bound)
    elif isinstance(expr, (A.List, A.Tuple, A.Set)):
        for e in expr.elts:
            _scan_expr_names(e, bound)
    elif isinstance(expr, A.Dict):
        for k, v in zip(expr.keys, expr.values):
            if k is not None:
                _scan_expr_names(k, bound)
            _scan_expr_names(v, bound)
    elif isinstance(expr, A.Starred):
        _scan_expr_names(expr.value, bound)
    elif isinstance(expr, A.Await):
        _scan_expr_names(expr.value, bound)
    elif isinstance(expr, A.Yield):
        _scan_expr_names(expr.value, bound)
    elif isinstance(expr, (A.ListComp, A.SetComp, A.GeneratorExp)):
        for gen in expr.generators:
            _scan_expr_names(gen.iter, bound)
            for cond in gen.ifs:
                _scan_expr_names(cond, bound)
        _scan_expr_names(expr.elt, bound)
    elif isinstance(expr, A.DictComp):
        for gen in expr.generators:
            _scan_expr_names(gen.iter, bound)
            for cond in gen.ifs:
                _scan_expr_names(cond, bound)
        _scan_expr_names(expr.key, bound)
        _scan_expr_names(expr.value, bound)


def _scan_pattern_bindings(pattern: A.Pattern, bound: set[str]) -> None:
    if isinstance(pattern, A.MatchCapture):
        if pattern.name:
            bound.add(pattern.name)
    elif isinstance(pattern, A.MatchStar):
        if pattern.name:
            bound.add(pattern.name)
    elif isinstance(pattern, A.MatchAs):
        if pattern.pattern is not None:
            _scan_pattern_bindings(pattern.pattern, bound)
        if pattern.name:
            bound.add(pattern.name)
    elif isinstance(pattern, A.MatchOr):
        for p in pattern.patterns:
            _scan_pattern_bindings(p, bound)
    elif isinstance(pattern, A.MatchSequence):
        for p in pattern.patterns:
            _scan_pattern_bindings(p, bound)
    elif isinstance(pattern, A.MatchMapping):
        if pattern.rest:
            bound.add(pattern.rest)
        for p in pattern.patterns:
            _scan_pattern_bindings(p, bound)
    elif isinstance(pattern, A.MatchClass):
        for p in pattern.patterns:
            _scan_pattern_bindings(p, bound)
        for p in pattern.kwd_patterns:
            _scan_pattern_bindings(p, bound)


def _scan_bindings(stmts: list[A.Stmt], bound: set[str], *, include_walrus: bool = True) -> None:
    """يجمع الأسماء المرتبطة محليًا في نطاق (دوال/أصناف متداخلة لا تُحتسب)."""
    for stmt in stmts:
        if isinstance(stmt, A.Global) or isinstance(stmt, A.Nonlocal):
            continue
        if isinstance(stmt, A.FunctionDef):
            bound.add(stmt.name)
            for dec in stmt.decorators:
                _scan_expr_names(dec, bound)
            for p in stmt.params:
                _scan_expr_names(p.default, bound)
        elif isinstance(stmt, A.ClassDef):
            bound.add(stmt.name)
            for dec in stmt.decorators:
                _scan_expr_names(dec, bound)
            for base in stmt.bases:
                _scan_expr_names(base, bound)
            for kw in stmt.keywords:
                _scan_expr_names(kw.value, bound)
        elif isinstance(stmt, A.Assign):
            _scan_expr_names(stmt.value, bound)
            for t in stmt.targets:
                _scan_target(t, bound)
        elif isinstance(stmt, A.AnnAssign):
            _scan_expr_names(stmt.value, bound)
            _scan_target(stmt.target, bound)
        elif isinstance(stmt, A.AugAssign):
            _scan_expr_names(stmt.value, bound)
            _scan_target(stmt.target, bound)
        elif isinstance(stmt, A.ExprStmt):
            _scan_expr_names(stmt.value, bound)
        elif isinstance(stmt, A.Return):
            _scan_expr_names(stmt.value, bound)
        elif isinstance(stmt, A.Assert):
            _scan_expr_names(stmt.test, bound)
            _scan_expr_names(stmt.msg, bound)
        elif isinstance(stmt, A.Raise):
            _scan_expr_names(stmt.exc, bound)
            _scan_expr_names(stmt.cause, bound)
        elif isinstance(stmt, A.Delete):
            for t in stmt.targets:
                _scan_expr_names(t, bound)
        elif isinstance(stmt, A.If):
            _scan_expr_names(stmt.test, bound)
            _scan_bindings(stmt.body, bound)
            _scan_bindings(stmt.orelse, bound)
        elif isinstance(stmt, A.While):
            _scan_expr_names(stmt.test, bound)
            _scan_bindings(stmt.body, bound)
            _scan_bindings(stmt.orelse, bound)
        elif isinstance(stmt, A.For):
            _scan_expr_names(stmt.iter, bound)
            _scan_target(stmt.target, bound)
            _scan_bindings(stmt.body, bound)
            _scan_bindings(stmt.orelse, bound)
        elif isinstance(stmt, A.Try):
            _scan_bindings(stmt.body, bound)
            for handler in stmt.handlers:
                if handler.type is not None:
                    _scan_expr_names(handler.type, bound)
                if handler.name:
                    bound.add(handler.name)
                _scan_bindings(handler.body, bound)
            _scan_bindings(stmt.orelse, bound)
            _scan_bindings(stmt.finalbody, bound)
        elif isinstance(stmt, A.With):
            for item in stmt.items:
                _scan_expr_names(item.context_expr, bound)
                if item.optional_vars is not None:
                    _scan_target(item.optional_vars, bound)
            _scan_bindings(stmt.body, bound)
        elif isinstance(stmt, A.Match):
            _scan_expr_names(stmt.subject, bound)
            for case in stmt.cases:
                _scan_pattern_bindings(case.pattern, bound)
                _scan_expr_names(case.guard, bound)
                _scan_bindings(case.body, bound)
        elif isinstance(stmt, (A.Import, A.ImportFrom)):
            for alias in stmt.names:
                if alias.name != "*":
                    bound.add(alias.asname or (alias.py_name or alias.name).split(".")[0])


class Compiler:
    def __init__(self, name: str = "<module>", *, kind: str = "module", is_async: bool = False):
        self.code = Code(name=name, kind=kind, is_async=is_async)
        self.loops: list[dict[str, Any]] = []
        self.blocks: list[dict[str, Any]] = []
        self._match_counter = 0
        self._async = is_async
        self._scope_prepared = False

    def prepare_scope(
        self,
        stmts: list[A.Stmt] | None = None,
        params: list[A.Param] | None = None,
        lambda_scope: bool = False,
    ) -> None:
        glob: set[str] = set()
        nonloc: set[str] = set()
        bound: set[str] = set()
        if lambda_scope:
            if stmts is not None:
                _scan_expr_names(stmts[0] if stmts else None, bound)
        else:
            if stmts is not None:
                _scan_declarations(stmts, glob, nonloc)
                _scan_bindings(stmts, bound)
        if params:
            for p in params:
                bound.add(p.name)
        if self.code.kind == "module":
            glob = set()
        bound -= glob
        bound -= nonloc
        self.code.global_names = sorted(glob, key=str)
        self.code.nonlocal_names = sorted(nonloc, key=str)
        self.code.local_names = sorted(bound, key=str)
        self._scope_prepared = True

    # ------------------------------------------------------------------
    # أدوات الإصدار والتعديل
    # ------------------------------------------------------------------
    def emit(self, op: str, arg: Any = None, node: A.Node | None = None) -> int:
        span = getattr(node, "span", None)
        self.code.instructions.append(
            Instruction(op, arg, span.line if span else 1, span.col if span else 1)
        )
        return len(self.code.instructions) - 1

    def patch(self, at: int, target: int) -> None:
        self.code.instructions[at].arg = target

    def compile(self, module: A.Module) -> Code:
        self.prepare_scope(module.body, [])
        self.body(module.body)
        self.emit("CONST", None, module)
        self.emit("RETURN", None, module)
        return self.code

    def body(self, body: list[A.Stmt]) -> None:
        for stmt in body:
            self.stmt(stmt)

    # ------------------------------------------------------------------
    # الجمل
    # ------------------------------------------------------------------
    def stmt(self, node: A.Stmt) -> None:
        if isinstance(node, A.ExprStmt):
            self.expr(node.value)
            self.emit("POP", node=node)
        elif isinstance(node, (A.Assign, A.AnnAssign)):
            value = node.value
            if value is None:
                return
            self.expr(value)
            targets = node.targets if isinstance(node, A.Assign) else [node.target]
            for i, target in enumerate(targets):
                if i + 1 < len(targets):
                    self.emit("DUP", node=node)
                self.store(target, node)
        elif isinstance(node, A.AugAssign):
            self._aug_assign(node)
        elif isinstance(node, A.Return):
            if node.value is None:
                self.emit("CONST", None, node)
            else:
                self.expr(node.value)
            self.emit("RETURN", node=node)
        elif isinstance(node, A.Pass):
            return
        elif isinstance(node, A.Delete):
            for target in node.targets:
                self.delete_target(target, node)
        elif isinstance(node, A.Assert):
            self.expr(node.test)
            ok = self.emit("JUMP_IF_TRUE", None, node)
            if node.msg is None:
                self.emit("CONST", "فشل التحقق", node)
            else:
                self.expr(node.msg)
            self.emit("RAISE_ASSERT", node=node)
            self.patch(ok, len(self.code.instructions))
        elif isinstance(node, A.Raise):
            if node.exc is None:
                self.emit("RAISE", None, node)
            else:
                self.expr(node.exc)
                if node.cause is not None:
                    self.expr(node.cause)
                    self.emit("RAISE", 1, node)
                else:
                    self.emit("RAISE", 0, node)
        elif isinstance(node, A.If):
            self.expr(node.test)
            otherwise = self.emit("JUMP_IF_FALSE", None, node)
            self.body(node.body)
            end = self.emit("JUMP", None, node)
            self.patch(otherwise, len(self.code.instructions))
            self.body(node.orelse)
            self.patch(end, len(self.code.instructions))
        elif isinstance(node, A.While):
            start = len(self.code.instructions)
            self.expr(node.test)
            finish = self.emit("JUMP_IF_FALSE", None, node)
            loop = {
                "breaks": [],
                "continue": start,
                "block_depth": len(self.blocks),
                "iterator": False,
            }
            self.loops.append(loop)
            self.body(node.body)
            self.emit("JUMP", start, node)
            self.loops.pop()
            end = len(self.code.instructions)
            self.patch(finish, end)
            self.body(node.orelse)
            end = len(self.code.instructions)
            for place in loop["breaks"]:
                self.patch(place, end)
        elif isinstance(node, A.For):
            self._compile_for(node)
        elif isinstance(node, A.Break):
            if not self.loops:
                raise CompileError("كسر خارج حلقة")
            loop = self.loops[-1]
            self._cleanup_compile_blocks(loop["block_depth"], node)
            if loop["iterator"]:
                self.emit("POP", node=node)
            loop["breaks"].append(self.emit("JUMP", None, node))
        elif isinstance(node, A.Continue):
            if not self.loops:
                raise CompileError("استمرار خارج حلقة")
            loop = self.loops[-1]
            self._cleanup_compile_blocks(loop["block_depth"], node)
            self.emit("JUMP", loop["continue"], node)
        elif isinstance(node, A.FunctionDef):
            # تُقيَّم تعبيرات الديكوريشن أولًا من الأعلى للأسفل (كما في Python).
            for dec in node.decorators:
                self.expr(dec)
            nested = Compiler(node.name, kind="function", is_async=node.is_async)
            nested.prepare_scope(node.body, node.params)
            nested.code.params = [p.name for p in node.params]
            nested.code.param_kinds = [p.kind for p in node.params]
            nested.code.default_flags = [p.default is not None for p in node.params]
            nested.code.defaults = sum(nested.code.default_flags)
            nested.body(node.body)
            nested.emit("CONST", None, node)
            nested.emit("RETURN", node=node)
            for p in node.params:
                if p.default is not None:
                    self.expr(p.default)
            self.emit("MAKE_FUNCTION", nested.code, node)
            # قيم الديكوريشن أسفل الدالة على المكدس؛ كل CALL يطبق الديكوريشن التالي.
            for _ in node.decorators:
                self.emit("CALL", ((False,), ()), node)
            self.emit("STORE", node.name, node)
        elif isinstance(node, A.ClassDef):
            for dec in node.decorators:
                self.expr(dec)
            nested = Compiler(node.name, kind="class")
            nested.prepare_scope(node.body, [])
            nested.body(node.body)
            nested.emit("CONST", None, node)
            nested.emit("RETURN", node=node)
            base_flags: list[bool] = []
            for base in node.bases:
                if isinstance(base, A.Starred):
                    self.expr(base.value)
                    base_flags.append(True)
                else:
                    self.expr(base)
                    base_flags.append(False)
            kw_names: list[str | None] = []
            for kw in node.keywords:
                self.expr(kw.value)
                kw_names.append(None if kw.name is None else map_kwarg(kw.name))
            self.emit(
                "MAKE_CLASS",
                (node.name, nested.code, tuple(base_flags), tuple(kw_names)),
                node,
            )
            for _ in node.decorators:
                self.emit("CALL", ((False,), ()), node)
            self.emit("STORE", node.name, node)
        elif isinstance(node, A.Import):
            for alias in node.names:
                self.emit(
                    "IMPORT",
                    (alias.py_name or alias.name, alias.asname or alias.name),
                    node,
                )
        elif isinstance(node, A.ImportFrom):
            for alias in node.names:
                self.emit(
                    "IMPORT_FROM",
                    (
                        node.py_module or node.module,
                        alias.py_name or alias.name,
                        alias.asname or alias.name,
                    ),
                    node,
                )
        elif isinstance(node, A.Try):
            self._compile_try(node)
        elif isinstance(node, A.With):
            if node.is_async:
                if not self._async:
                    raise CompileError("'غير_متزامن مع' مسموحة داخل دالة غير متزامنة فقط")
                self._compile_async_with(node)
            else:
                self._compile_with(node)
        elif isinstance(node, A.Match):
            self._compile_match(node)
        elif isinstance(node, (A.Global, A.Nonlocal)):
            return
        else:
            raise CompileError(f"الجملة {type(node).__name__} غير مدعومة بعد في الـ VM")

    def _compile_for(self, node: A.For) -> None:
        if node.is_async and not self._async:
            raise CompileError("الحلقة غير المتزامنة 'غير_متزامن لكل' مسموحة داخل دالة غير متزامنة فقط")
        self.expr(node.iter)
        if node.is_async:
            self.emit("GET_AITER", node=node)
        else:
            self.emit("ITER", node=node)
        start = len(self.code.instructions)
        finish = self.emit("AITER_NEXT" if node.is_async else "FOR_ITER", None, node)
        self.store(node.target, node)
        loop = {
            "breaks": [],
            "continue": start,
            "block_depth": len(self.blocks),
            "iterator": True,
        }
        self.loops.append(loop)
        self.body(node.body)
        self.emit("JUMP", start, node)
        self.loops.pop()
        end = len(self.code.instructions)
        self.patch(finish, end)
        self.body(node.orelse)
        end = len(self.code.instructions)
        for place in loop["breaks"]:
            self.patch(place, end)

    def _compile_async_with(self, node: A.With) -> None:
        enter_positions: list[int] = []
        for item in node.items:
            self.expr(item.context_expr)
            self.blocks.append({"kind": "async_with"})
            pos = self.emit("ASYNC_WITH_ENTER", None, item)
            enter_positions.append(pos)
            if item.optional_vars is not None:
                self.store(item.optional_vars, item)
            else:
                self.emit("POP", node=item)
        self.body(node.body)
        exit_positions: dict[int, int] = {}
        for i in range(len(enter_positions) - 1, -1, -1):
            self.blocks.pop()
            exit_positions[i] = self.emit("ASYNC_WITH_EXIT", None, node)
        end = len(self.code.instructions)
        for i, pos in enumerate(enter_positions):
            target = exit_positions[i - 1] if i > 0 else end
            self.patch(pos, target)

    def _cleanup_compile_blocks(self, target_depth: int, node: A.Node) -> None:
        """تنظيف كتل try/with/finally عند الخروج منها بـ break/continue.

        لا نحذف الكتل من مكدس المترجم هنا لأن بقية جسم try/with ما زالت
        قيد الترجمة؛ نكتفي بإصدار تعليمات الخروج للكتل التي نغادرها.
        """
        blocks = self.blocks[target_depth:]
        for offset in range(len(blocks) - 1, -1, -1):
            block = blocks[offset]
            kind = block["kind"]
            if kind == "with":
                self.emit("WITH_EXIT", None, node)
            elif kind == "async_with":
                self.emit("ASYNC_WITH_EXIT", None, node)
            elif kind == "handler":
                self.emit("END_HANDLER", node=node)
            elif kind == "finally_guard":
                self.emit("POP_BLOCK", node=node)
                # الجسم أخير يُدرج هنا سطريًا؛ الكتل التي نتجاوزها لم تعد موجودة
                # على مكدس وقت التشغيل أثناء تنفيذه.
                saved = self.blocks
                self.blocks = saved[: target_depth + offset]
                try:
                    self.body(block["finalbody"])
                finally:
                    self.blocks = saved
            elif kind == "finally_body":
                # الخروج من جسم أخير يتجاهل الاستثناء/الإرجاع المعلّق.
                self.emit("POP_BLOCK", node=node)
            else:
                self.emit("POP_BLOCK", node=node)

    def _compile_with(self, node: A.With) -> None:
        enter_positions: list[int] = []
        for item in node.items:
            self.expr(item.context_expr)
            self.blocks.append({"kind": "with"})
            pos = self.emit("WITH_ENTER", None, item)
            enter_positions.append(pos)
            if item.optional_vars is not None:
                self.store(item.optional_vars, item)
            else:
                self.emit("POP", node=item)
        self.body(node.body)
        exit_positions: dict[int, int] = {}
        for i in range(len(enter_positions) - 1, -1, -1):
            self.blocks.pop()
            exit_positions[i] = self.emit("WITH_EXIT", None, node)
        end = len(self.code.instructions)
        for i, pos in enumerate(enter_positions):
            # إذا كتم مدير السياق الداخلي الاستثناء، ننتقل إلى خروج المدير
            # الخارجي التالي بدلًا من تخطي كل مخارج جملة with.
            target = exit_positions[i - 1] if i > 0 else end
            self.patch(pos, target)

    def _compile_try(self, node: A.Try) -> None:
        if node.finalbody:
            fin_at = self.emit("SETUP_FINALLY", None, node)
            self.blocks.append({"kind": "finally_guard", "finalbody": node.finalbody})
            self._compile_try_core(node)
            self.blocks.pop()
            self.emit("POP_BLOCK", node=node)
            # المسار العادي: ندخل جسم أخير بعلامة pending = None.
            self.emit("ENTER_FINALLY", None, node)
            self.blocks.append({"kind": "finally_body"})
            self.body(node.finalbody)
            self.blocks.pop()
            self.emit("END_FINALLY", node=node)
            jump_end = self.emit("JUMP", None, node)
            # مسار الاستثناء/الإرجاع: الـ VM يضيف علامة finally_body قبل القفز هنا.
            self.patch(fin_at, len(self.code.instructions))
            self.blocks.append({"kind": "finally_body"})
            self.body(node.finalbody)
            self.blocks.pop()
            self.emit("END_FINALLY", node=node)
            end = len(self.code.instructions)
            self.patch(jump_end, end)
        else:
            self._compile_try_core(node)

    def _compile_try_core(self, node: A.Try) -> None:
        if not node.handlers:
            self.body(node.body)
            return
        try_at = self.emit("SETUP_EXCEPT", None, node)
        self.blocks.append({"kind": "except"})
        self.body(node.body)
        self.blocks.pop()
        self.emit("POP_BLOCK", node=node)
        if node.orelse:
            self.body(node.orelse)
        jumps = [self.emit("JUMP", None, node)]
        self.patch(try_at, len(self.code.instructions))
        for handler in node.handlers:
            if handler.type is None:
                if handler.name:
                    self.emit("STORE", handler.name, handler)
                else:
                    self.emit("POP", node=handler)
                self.blocks.append({"kind": "handler"})
                self.body(handler.body)
                self.blocks.pop()
                if handler.name:
                    # كما في Python: يُحذف اسم الاستثناء بعد انتهاء المعالج.
                    self.emit("DELETE", handler.name, handler)
                self.emit("END_HANDLER", node=handler)
                jumps.append(self.emit("JUMP", None, handler))
            else:
                self.emit("DUP", node=handler)
                self.expr(handler.type)
                self.emit("EXCEPT_MATCH", node=handler)
                next_handler = self.emit("JUMP_IF_FALSE", None, handler)
                if handler.name:
                    self.emit("STORE", handler.name, handler)
                else:
                    self.emit("POP", node=handler)
                self.blocks.append({"kind": "handler"})
                self.body(handler.body)
                self.blocks.pop()
                if handler.name:
                    self.emit("DELETE", handler.name, handler)
                self.emit("END_HANDLER", node=handler)
                jumps.append(self.emit("JUMP", None, handler))
                self.patch(next_handler, len(self.code.instructions))
        self.emit("RERAISE", node=node)
        end = len(self.code.instructions)
        for jump in jumps:
            self.patch(jump, end)

    def _compile_match(self, node: A.Match) -> None:
        tmp = f"$match_{self._match_counter}"
        self._match_counter += 1
        self.expr(node.subject)
        self.emit("STORE", tmp, node)
        ends: list[int] = []
        for case in node.cases:
            spec = self._pattern_spec(case.pattern)
            self.emit("LOAD", tmp, case)
            self.emit("MATCH", spec, case)
            fail = self.emit("JUMP_IF_FALSE", None, case)
            guard_fail: int | None = None
            if case.guard is not None:
                self.expr(case.guard)
                guard_fail = self.emit("JUMP_IF_FALSE", None, case)
            self.body(case.body)
            ends.append(self.emit("JUMP", None, case))
            if guard_fail is not None:
                self.patch(guard_fail, len(self.code.instructions))
            self.patch(fail, len(self.code.instructions))
        end = len(self.code.instructions)
        for jump in ends:
            self.patch(jump, end)
        self.emit("DELETE", tmp, node)

    def _const_pattern_value(self, node: A.Expr) -> tuple[bool, Any]:
        if isinstance(node, A.Literal):
            if node.kind == "str":
                if node.is_fstring:
                    return False, None
                try:
                    return True, py_ast.literal_eval(node.raw) if node.raw else node.value
                except (SyntaxError, ValueError):
                    return True, node.value
            if node.kind == "ellipsis":
                return False, None
            return True, node.value
        if isinstance(node, A.UnaryOp) and node.op in ("+", "-", "~"):
            ok, inner = self._const_pattern_value(node.operand)
            if ok and isinstance(inner, (int, float, complex)):
                if node.op == "-":
                    return True, -inner
                if node.op == "+":
                    return True, +inner
                if node.op == "~" and isinstance(inner, int):
                    return True, ~inner
        return False, None

    def _pattern_path(self, node: A.Expr) -> tuple[str, ...] | None:
        attrs: list[str] = []
        cur: A.Expr = node
        while isinstance(cur, A.Attribute):
            attrs.append(cur.attr)
            cur = cur.value
        if isinstance(cur, A.Name):
            return (cur.id, *reversed(attrs))
        return None

    def _pattern_key_spec(self, node: A.Expr) -> Any:
        ok, value = self._const_pattern_value(node)
        if ok:
            return ("const", value)
        path = self._pattern_path(node)
        if path is not None:
            return ("path", path)
        raise CompileError("مفتاح نمط القاموس يجب أن يكون قيمة ثابتة أو اسمًا مؤهلًا")

    def _pattern_spec(self, pattern: A.Pattern) -> Any:
        if isinstance(pattern, A.MatchSingleton):
            return ("singleton", pattern.value)
        if isinstance(pattern, A.MatchCapture):
            return ("capture", pattern.name)
        if isinstance(pattern, A.MatchStar):
            raise CompileError("'*' مسموحة داخل نمط تسلسلي فقط")
        if isinstance(pattern, A.MatchValue):
            ok, value = self._const_pattern_value(pattern.value)
            if ok:
                return ("const", value)
            path = self._pattern_path(pattern.value)
            if path is not None:
                return ("path", path)
            raise CompileError("قيمة النمط يجب أن تكون ثابتة أو اسمًا مؤهلًا")
        if isinstance(pattern, A.MatchSequence):
            return ("seq", tuple(self._pattern_spec(p) for p in pattern.patterns))
        if isinstance(pattern, A.MatchMapping):
            items = tuple(
                (self._pattern_key_spec(k), self._pattern_spec(p))
                for k, p in zip(pattern.keys, pattern.patterns)
            )
            return ("map", items, pattern.rest)
        if isinstance(pattern, A.MatchClass):
            path = self._pattern_path(pattern.cls)
            if path is None:
                raise CompileError("نمط الصنف يتطلب اسم صنف مؤهلًا")
            return (
                "class",
                path,
                tuple(self._pattern_spec(p) for p in pattern.patterns),
                tuple(
                    (attr, self._pattern_spec(p))
                    for attr, p in zip(pattern.kwd_attrs, pattern.kwd_patterns)
                ),
            )
        if isinstance(pattern, A.MatchOr):
            return ("or", tuple(self._pattern_spec(p) for p in pattern.patterns))
        if isinstance(pattern, A.MatchAs):
            inner = (
                None
                if pattern.pattern is None
                else self._pattern_spec(pattern.pattern)
            )
            return ("as", inner, pattern.name)
        raise CompileError(f"نمط غير مدعوم: {type(pattern).__name__}")

    def _aug_assign(self, node: A.AugAssign) -> None:
        target = node.target
        if isinstance(target, A.Name):
            self.emit("LOAD", target.id, target)
            self.expr(node.value)
            self.emit("AUG_BINARY", node.op, node)
            self.emit("STORE", target.id, target)
        elif isinstance(target, A.Attribute):
            # تقييم الكائن مرة واحدة فقط (كما في Python).
            self.expr(target.value)
            self.emit("DUP", node=node)
            self.emit("GET_ATTR", map_attr(target.attr), target)
            self.expr(node.value)
            self.emit("AUG_BINARY", node.op, node)
            self.emit("SWAP", node=node)
            self.emit("SET_ATTR", map_attr(target.attr), target)
        elif isinstance(target, A.Subscript):
            # تقييم الكائن والمفتاح مرة واحدة فقط.
            self.expr(target.value)
            self.expr(target.slice)
            self.emit("DUP2", node=node)
            self.emit("GET_ITEM", node=target)
            self.expr(node.value)
            self.emit("AUG_BINARY", node.op, node)
            self.emit("ROT3", node=node)
            self.emit("SET_ITEM", node=node)
        else:
            raise CompileError("هدف الإسناد المركّب غير مدعوم في الـ VM")

    # ------------------------------------------------------------------
    # الأهداف
    # ------------------------------------------------------------------
    def store(self, target: A.Expr, node: A.Node) -> None:
        if isinstance(target, A.Starred):
            self.store(target.value, node)
        elif isinstance(target, A.Name):
            self.emit("STORE", target.id, target)
        elif isinstance(target, A.Attribute):
            self.expr(target.value)
            self.emit("SET_ATTR", map_attr(target.attr), target)
        elif isinstance(target, A.Subscript):
            self.expr(target.value)
            self.expr(target.slice)
            self.emit("SET_ITEM", node=node)
        elif isinstance(target, (A.Tuple, A.List)):
            starred = [i for i, e in enumerate(target.elts) if isinstance(e, A.Starred)]
            if len(starred) > 1:
                raise CompileError("لا يمكن أن يحتوي التفكيك على أكثر من هدف نجمي")
            if starred:
                idx = starred[0]
                self.emit("UNPACK_EX", (idx, len(target.elts) - idx - 1), target)
            else:
                self.emit("UNPACK", len(target.elts), target)
            for item in reversed(target.elts):
                self.store(item, target)
        else:
            raise CompileError("هدف الإسناد غير مدعوم في الـ VM")

    def delete_target(self, target: A.Expr, node: A.Node) -> None:
        if isinstance(target, A.Name):
            self.emit("DELETE", target.id, target)
        elif isinstance(target, A.Attribute):
            self.expr(target.value)
            self.emit("DELETE_ATTR", map_attr(target.attr), target)
        elif isinstance(target, A.Subscript):
            self.expr(target.value)
            self.expr(target.slice)
            self.emit("DELETE_ITEM", node=target)
        elif isinstance(target, (A.Tuple, A.List)):
            for elt in target.elts:
                self.delete_target(elt, node)
        else:
            raise CompileError("هدف الحذف غير مدعوم في الـ VM")

    # ------------------------------------------------------------------
    # التعبيرات
    # ------------------------------------------------------------------
    def expr(self, node: A.Expr) -> None:
        if isinstance(node, A.Name):
            self.emit("LOAD", node.id, node)
        elif isinstance(node, A.Literal):
            if node.kind == "str":
                if node.is_fstring:
                    self._compile_fstring(node)
                else:
                    try:
                        value = py_ast.literal_eval(node.raw) if node.raw else node.value
                    except (SyntaxError, ValueError):
                        value = node.value
                    self.emit("CONST", value, node)
            else:
                self.emit("CONST", node.value, node)
        elif isinstance(node, A.Attribute):
            self.expr(node.value)
            self.emit("GET_ATTR", map_attr(node.attr), node)
        elif isinstance(node, A.Subscript):
            self.expr(node.value)
            self.expr(node.slice)
            self.emit("GET_ITEM", node=node)
        elif isinstance(node, A.Slice):
            for part in (node.lower, node.upper, node.step):
                if part is None:
                    self.emit("CONST", None, node)
                else:
                    self.expr(part)
            self.emit("SLICE", node=node)
        elif isinstance(node, A.Call):
            self._call(node)
        elif isinstance(node, A.BinOp):
            self.expr(node.left)
            self.expr(node.right)
            self.emit("BINARY", node.op, node)
        elif isinstance(node, A.UnaryOp):
            self.expr(node.operand)
            self.emit("UNARY", node.op, node)
        elif isinstance(node, A.BoolOp):
            # تُقيَّم قيمة الحقيقة لكل عنصر مرة واحدة فقط مع اختصار التنفيذ.
            self.expr(node.values[0])
            jumps: list[int] = []
            for value in node.values[1:]:
                jumps.append(
                    self.emit(
                        "JUMP_IF_FALSE_KEEP"
                        if node.op == "and"
                        else "JUMP_IF_TRUE_KEEP",
                        None,
                        node,
                    )
                )
                self.emit("POP", node=node)
                self.expr(value)
            end = len(self.code.instructions)
            for jump in jumps:
                self.patch(jump, end)
        elif isinstance(node, A.Compare):
            self._compare(node)
        elif isinstance(node, A.IfExp):
            self.expr(node.test)
            other = self.emit("JUMP_IF_FALSE", None, node)
            self.expr(node.body)
            end = self.emit("JUMP", None, node)
            self.patch(other, len(self.code.instructions))
            self.expr(node.orelse)
            self.patch(end, len(self.code.instructions))
        elif isinstance(node, A.List):
            self._build_sequence(node, "list")
        elif isinstance(node, A.Tuple):
            self._build_sequence(node, "tuple")
        elif isinstance(node, A.Set):
            self._build_sequence(node, "set")
        elif isinstance(node, A.Dict):
            self._build_dict(node)
        elif isinstance(node, A.ListComp):
            self._comprehension("list", node)
        elif isinstance(node, A.SetComp):
            self._comprehension("set", node)
        elif isinstance(node, A.DictComp):
            self._comprehension("dict", node)
        elif isinstance(node, A.GeneratorExp):
            self._comprehension("gen", node)
        elif isinstance(node, A.Yield):
            if self.code.kind not in ("function", "lambda"):
                raise CompileError("انبعث مستخدمة خارج تعريف دالة")
            self.code.is_generator = True
            if node.value is None:
                self.emit("CONST", None, node)
            else:
                self.expr(node.value)
            if node.is_from:
                self.emit("YIELD_FROM", node=node)
            else:
                self.emit("YIELD", node=node)
        elif isinstance(node, A.NamedExpr):
            if not isinstance(node.target, A.Name):
                raise CompileError("هدف ':=' يجب أن يكون اسمًا")
            self.expr(node.value)
            self.emit("DUP", node=node)
            if self.code.kind == "comprehension":
                self.emit("STORE_OUTER", node.target.id, node)
            else:
                self.emit("STORE", node.target.id, node)
        elif isinstance(node, A.Lambda):
            nested = Compiler("<lambda>", kind="lambda")
            bound: set[str] = set()
            for p in node.params:
                bound.add(p.name)
            _scan_expr_names(node.body, bound)
            nested.code.local_names = sorted(bound, key=str)
            nested.code.params = [p.name for p in node.params]
            nested.code.param_kinds = [p.kind for p in node.params]
            nested.code.default_flags = [p.default is not None for p in node.params]
            nested.code.defaults = sum(nested.code.default_flags)
            nested.expr(node.body)
            nested.emit("RETURN", node=node)
            for p in node.params:
                if p.default is not None:
                    self.expr(p.default)
            self.emit("MAKE_FUNCTION", nested.code, node)
        elif isinstance(node, A.Await):
            if not self._async:
                raise CompileError("'انتظر' مسموحة داخل دالة غير متزامنة فقط")
            self.expr(node.value)
            self.emit("AWAIT", node=node)
        elif isinstance(node, A.Starred):
            self.expr(node.value)
            self.emit("LIST_APPEND_TOP", node=node)
        else:
            raise CompileError(f"التعبير {type(node).__name__} غير مدعوم في الـ VM")

    def _compile_fstring(self, node: A.Literal) -> None:
        raw = node.raw or ""
        try:
            tree = py_ast.parse(raw, mode="eval")
        except SyntaxError as exc:
            raise CompileError(f"تعذر تحليل النص المنسق (f-string): {exc.msg}") from exc
        if not isinstance(tree.body, py_ast.JoinedStr):
            try:
                value = py_ast.literal_eval(tree.body)
            except (SyntaxError, ValueError) as exc:
                raise CompileError("نص منسق غير صالح") from exc
            self.emit("CONST", value, node)
            return
        self._emit_fstring_joined(tree.body, raw, node)

    def _emit_fstring_joined(self, joined: py_ast.JoinedStr, source: str, node: A.Node) -> None:
        parts = 0
        for part in joined.values:
            if isinstance(part, py_ast.Constant):
                self.emit("CONST", str(part.value), node)
                parts += 1
                continue
            if not isinstance(part, py_ast.FormattedValue):
                raise CompileError("عنصر غير مدعوم داخل النص المنسق")
            expr_src = py_ast.get_source_segment(source, part.value)
            if expr_src is None:
                expr_src = py_ast.unparse(part.value)
            expr_src = expr_src.strip()
            try:
                from .parser import parse_source

                module = parse_source(
                    "__fexpr__ = (" + expr_src + ")", "<fstring>"
                )
                stmt = module.body[0]
                sub_expr = stmt.value if isinstance(stmt, A.Assign) else None
            except Exception as exc:  # noqa: BLE001
                raise CompileError(
                    f"تعذر تحليل التعبير داخل النص المنسق: {expr_src}"
                ) from exc
            if sub_expr is None:
                raise CompileError("تعبير غير صالح داخل النص المنسق")
            self.expr(sub_expr)
            has_spec = part.format_spec is not None
            if has_spec:
                if isinstance(part.format_spec, py_ast.JoinedStr):
                    self._emit_fstring_joined(part.format_spec, source, node)
                elif isinstance(part.format_spec, py_ast.Constant):
                    self.emit("CONST", str(part.format_spec.value), node)
                else:
                    raise CompileError("مواصفة تنسيق غير مدعومة")
            conv_arg: str | None = None
            if part.conversion != -1:
                conv_arg = (
                    chr(part.conversion)
                    if isinstance(part.conversion, int)
                    else str(part.conversion)
                )
            self.emit("FORMAT_VALUE", (conv_arg, has_spec), node)
            parts += 1
        if parts == 0:
            self.emit("CONST", "", node)
        else:
            self.emit("BUILD_STRING", parts, node)

    def _compare(self, node: A.Compare) -> None:
        ops = list(node.ops)
        comparators = list(node.comparators)
        if len(ops) == 1:
            self.expr(node.left)
            self.expr(comparators[0])
            self.emit("COMPARE", ops[0], node)
            return
        self.expr(node.left)
        false_jumps: list[int] = []
        last = len(ops) - 1
        for i, (op, comp) in enumerate(zip(ops, comparators)):
            self.expr(comp)
            if i == last:
                self.emit("COMPARE", op, node)
            else:
                self.emit("COMPARE_KEEP", op, node)
                false_jumps.append(self.emit("JUMP_IF_FALSE", None, node))
        jump_end = self.emit("JUMP", None, node)
        false_label = len(self.code.instructions)
        for jump in false_jumps:
            self.patch(jump, false_label)
        self.emit("POP", node=node)
        self.emit("CONST", False, node=node)
        end = len(self.code.instructions)
        self.patch(jump_end, end)

    def _call(self, node: A.Call) -> None:
        self.expr(node.func)
        pos_flags: list[bool] = []
        for arg in node.args:
            if isinstance(arg, A.Starred):
                self.expr(arg.value)
                pos_flags.append(True)
            else:
                self.expr(arg)
                pos_flags.append(False)
        kw_names: list[str | None] = []
        for kw in node.keywords:
            self.expr(kw.value)
            kw_names.append(None if kw.name is None else map_kwarg(kw.name))
        self.emit("CALL", (tuple(pos_flags), tuple(kw_names)), node)

    def _build_sequence(self, node: A.List | A.Tuple | A.Set, kind: str) -> None:
        elts = node.elts
        has_star = any(isinstance(e, A.Starred) for e in elts)
        if not has_star:
            for e in elts:
                self.expr(e)
            op = {"list": "BUILD_LIST", "tuple": "BUILD_TUPLE", "set": "BUILD_SET"}[kind]
            self.emit(op, len(elts), node)
            return
        if kind == "set":
            self.emit("BUILD_SET", 0, node)
        else:
            self.emit("BUILD_LIST", 0, node)
        for e in elts:
            if isinstance(e, A.Starred):
                self.expr(e.value)
                self.emit("SET_UPDATE_TOP" if kind == "set" else "LIST_EXTEND_TOP", node=e)
            else:
                self.expr(e)
                self.emit("SET_ADD_TOP" if kind == "set" else "LIST_APPEND_TOP", node=e)
        if kind == "tuple":
            self.emit("LIST_TO_TUPLE", node=node)

    def _build_dict(self, node: A.Dict) -> None:
        has_merge = any(key is None for key in node.keys)
        if not has_merge:
            for key, value in zip(node.keys, node.values):
                self.expr(key)
                self.expr(value)
            self.emit("BUILD_DICT", len(node.keys), node)
            return
        self.emit("BUILD_DICT", 0, node)
        for key, value in zip(node.keys, node.values):
            if key is None:
                self.expr(value)
                self.emit("DICT_UPDATE_TOP", node=node)
            else:
                self.expr(key)
                self.expr(value)
                self.emit("DICT_SET_TOP", node=node)

    def _comprehension(self, kind: str, node: A.Expr) -> None:
        generators = node.generators
        if not generators:
            raise CompileError("تعبير فهمي بدون حلقة")
        if any(gen.is_async for gen in generators):
            raise CompileError("الفهم غير المتزامن غير مدعوم في الـ VM")
        comp = Compiler("<comprehension>", kind="comprehension")
        comp.emit("ITER", node=generators[0])
        self._comp_generators(comp, kind, node, generators, 0)
        comp.emit("LOAD", "$result", node=node)
        comp.emit("RETURN", node=node)
        self.expr(generators[0].iter)
        self.emit("RUN_COMP", (kind, comp.code), node=node)

    def _comp_generators(
        self,
        comp: "Compiler",
        kind: str,
        node: A.Expr,
        generators: list[A.Comprehension],
        index: int,
    ) -> None:
        gen = generators[index]
        if index > 0:
            comp.expr(gen.iter)
            comp.emit("ITER", node=gen)
        start = len(comp.code.instructions)
        finish = comp.emit("FOR_ITER", None, gen)
        comp.store(gen.target, gen)
        for cond in gen.ifs:
            comp.expr(cond)
            skip = comp.emit("JUMP_IF_FALSE", None, cond)
            comp.patch(skip, start)
        if index + 1 < len(generators):
            self._comp_generators(comp, kind, node, generators, index + 1)
        else:
            if kind == "dict":
                comp.expr(node.key)
                comp.expr(node.value)
                comp.emit("COMP_SETITEM", node=node)
            elif kind == "gen":
                # المولّد يُنتج عنصرًا واحدًا في كل مرة عند الطلب (كسول).
                comp.expr(node.elt)
                comp.emit("COMP_YIELD", node=node)
            else:
                comp.expr(node.elt)
                comp.emit("COMP_APPEND", node=node)
        comp.emit("JUMP", start, node=gen)
        comp.patch(finish, len(comp.code.instructions))


def compile_module(module: A.Module, *, name: str = "<module>") -> Code:
    compiler = Compiler(name)
    return compiler.compile(module)


# ----------------------------------------------------------------------
# تسلسل الـ bytecode إلى JSON (.arbc)
# ----------------------------------------------------------------------
def _encode_arg(value: Any) -> Any:
    if isinstance(value, Code):
        return {"$code": _code_to_data(value)}
    if isinstance(value, tuple):
        return {"$tuple": [_encode_arg(v) for v in value]}
    if isinstance(value, bytes):
        return {"$bytes": list(value)}
    return value


def _decode_arg(value: Any) -> Any:
    if isinstance(value, dict) and "$code" in value:
        return _code_from_data(value["$code"])
    if isinstance(value, dict) and "$tuple" in value:
        return tuple(_decode_arg(v) for v in value["$tuple"])
    if isinstance(value, dict) and "$bytes" in value:
        return bytes(value["$bytes"])
    return value


def _code_to_data(code: Code) -> dict[str, Any]:
    return {
        "name": code.name,
        "params": code.params,
        "defaults": code.defaults,
        "param_kinds": code.param_kinds,
        "default_flags": code.default_flags,
        "instructions": [
            {"op": i.op, "arg": _encode_arg(i.arg), "line": i.line, "col": i.col}
            for i in code.instructions
        ],
    }


def _code_from_data(data: dict[str, Any]) -> Code:
    return Code(
        data["name"],
        [
            Instruction(
                i["op"],
                _decode_arg(i.get("arg")),
                i.get("line", 1),
                i.get("col", 1),
            )
            for i in data["instructions"]
        ],
        data.get("params", []),
        data.get("defaults", 0),
        data.get("param_kinds", []),
        data.get("default_flags", []),
    )


def dump(code: Code, path: str | Path) -> None:
    payload = {"format": FORMAT, "version": VERSION, "code": _code_to_data(code)}
    Path(path).write_text(
        json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8"
    )


def load(path: str | Path) -> Code:
    payload = json.loads(Path(path).read_text(encoding="utf-8"))
    if payload.get("format") != FORMAT or payload.get("version") != VERSION:
        raise ValueError("ملف bytecode غير متوافق")
    return _code_from_data(payload["code"])
