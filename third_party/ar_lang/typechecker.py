# -*- coding: utf-8 -*-
"""فاحص الأنواع (Type Checker) للغة ar (ltc) — المرحلة 2.

نظام أنواع تدريجي (Gradual):
- التعليقات النوعية اختيارية: ``س: عدد = 5`` و ``دالة جمع(أ: عدد, ب: عدد) -> عدد``.
- المتغيرات غير المعلَّمة تُستنتج أنواعها وتُحدَّث عند الإسناد (Flow-sensitive).
- الدوال غير المعلَّمة يُستنتج نوع إرجاعها من جمل ``ارجع``.
- ``أي`` (ANY) متوافق مع كل شيء، والمكتبات غير الموصوفة تعيد ``أي``.
- كل الأخطاء بالعربية وبرموز AR3xx.
"""

from __future__ import annotations

from dataclasses import dataclass, field, replace

from . import ast_nodes as A
from .diagnostics import (
    AR_ARGUMENT_COUNT,
    AR_INVALID_ANNOTATION,
    AR_INVALID_ARGUMENT,
    AR_INVALID_OPERAND,
    AR_INVALID_RETURN,
    AR_NOT_CALLABLE,
    AR_TYPE_MISMATCH,
    AR_UNKNOWN_TYPE,
    AR_UNSUPPORTED_OPERATION,
    Diagnostic,
)
from .keywords import map_attr
from .normalize import normalize_word
from .typesys import (
    ANY,
    BOOL,
    BYTES,
    FLOAT,
    INT,
    NONE,
    STR,
    ParamSig,
    TClass,
    TDict,
    TFunc,
    TList,
    TPrim,
    TSet,
    TTuple,
    TUnion,
    Type,
    flatten_union,
    is_assignable,
    is_numeric,
    join_types,
    make_union,
    type_name,
)

_ORDINALS = ["الأول", "الثاني", "الثالث", "الرابع", "الخامس", "السادس", "السابع", "الثامن"]


def _additional(mapping: dict[str, Type]) -> dict[str, Type]:
    return mapping


@dataclass
class VarType:
    type: Type
    declared: bool = False


class TEnv:
    def __init__(self, kind: str, parent: "TEnv | None" = None):
        self.kind = kind
        self.parent = parent
        self.vars: dict[str, VarType] = {}

    def lookup(self, name: str) -> VarType | None:
        cur: TEnv | None = self
        while cur is not None:
            if name in cur.vars:
                return cur.vars[name]
            nxt = cur.parent
            if nxt is not None and nxt.kind == "class" and cur.kind in ("function", "comprehension"):
                nxt = nxt.parent
            cur = nxt
        return None

    def get(self, name: str) -> Type:
        var = self.lookup(name)
        return var.type if var is not None else ANY

    def set(self, name: str, typ: Type, declared: bool = False) -> None:
        self.vars[name] = VarType(typ, declared)


@dataclass
class ClassInfo:
    name: str
    attrs: dict[str, Type] = field(default_factory=dict)
    declared_attrs: set[str] = field(default_factory=set)
    methods: dict[str, TFunc] = field(default_factory=dict)


@dataclass
class FuncInfo:
    sig: TFunc
    annotated_return: bool = False


@dataclass
class FuncCtx:
    info: FuncInfo
    name: str = ""
    owner_class: ClassInfo | None = None
    return_types: list[Type] = field(default_factory=list)
    has_bare_return: bool = False
    has_yield: bool = False


@dataclass
class TypeCheckResult:
    diagnostics: list[Diagnostic] = field(default_factory=list)

    @property
    def errors(self) -> list[Diagnostic]:
        return [d for d in self.diagnostics if d.severity == "error"]

    @property
    def warnings(self) -> list[Diagnostic]:
        return [d for d in self.diagnostics if d.severity == "warning"]


def _sig(params: list[ParamSig], returns: Type) -> TFunc:
    return TFunc(tuple(params), returns)


def _p(name: str, typ: Type, kind: str = "arg", default: bool = False) -> ParamSig:
    return ParamSig(name, typ, kind, default)


def _builtin_types() -> dict[str, Type]:
    vararg_any = _p("وسائط", ANY, "vararg")
    kwargs_any = _p("وسائط_مسماة", ANY, "kwarg")
    return {
        "اطبع": _sig([vararg_any, kwargs_any], NONE),
        "print": _sig([vararg_any, kwargs_any], NONE),
        "مدخل": _sig([], STR),
        "ادخل": _sig([], STR),
        "input": _sig([], STR),
        "طول": _sig([_p("شيء", ANY)], INT),
        "len": _sig([_p("شيء", ANY)], INT),
        "تحويل_إلي_نص": _sig([_p("قيمة", ANY)], STR),
        "str": _sig([_p("قيمة", ANY)], STR),
        "تحويل_إلي_عدد": _sig([_p("قيمة", ANY)], INT),
        "int": _sig([_p("قيمة", ANY)], INT),
        "تحويل_إلي_عدد_عشري": _sig([_p("قيمة", ANY)], FLOAT),
        "float": _sig([_p("قيمة", ANY)], FLOAT),
        "نوع": _sig([_p("قيمة", ANY)], ANY),
        "type": _sig([_p("قيمة", ANY)], ANY),
        "كرر": _sig([vararg_any, kwargs_any], TList(INT)),
        "range": _sig([vararg_any, kwargs_any], TList(INT)),
        "قائمة": _sig([vararg_any, kwargs_any], TList(ANY)),
        "list": _sig([vararg_any], TList(ANY)),
        "قاموس": _sig([vararg_any, kwargs_any], TDict(ANY, ANY)),
        "dict": _sig([vararg_any, kwargs_any], TDict(ANY, ANY)),
        "مجموعة": _sig([vararg_any], TSet(ANY)),
        "set": _sig([vararg_any], TSet(ANY)),
        "مرتب": _sig([vararg_any, kwargs_any], TList(ANY)),
        "sorted": _sig([vararg_any, kwargs_any], TList(ANY)),
        "عكس": _sig([vararg_any], TList(ANY)),
        "reversed": _sig([vararg_any], TList(ANY)),
        "أي": _sig([vararg_any], BOOL),
        "any": _sig([vararg_any], BOOL),
        "كل": _sig([vararg_any], BOOL),
        "all": _sig([vararg_any], BOOL),
        "قيمة_مطلقة": _sig([_p("قيمة", ANY)], ANY),
        "abs": _sig([_p("قيمة", ANY)], ANY),
        "أقصى": _sig([vararg_any], ANY),
        "أدنى": _sig([vararg_any], ANY),
        "max": _sig([vararg_any], ANY),
        "min": _sig([vararg_any], ANY),
        "bool": _sig([_p("قيمة", ANY)], BOOL),
        "اخرج": _sig([vararg_any], NONE),
        "exit": _sig([vararg_any], NONE),
        "quit": _sig([vararg_any], NONE),
        "فتح_ملف": _sig([vararg_any, kwargs_any], ANY),
        "open": _sig([vararg_any, kwargs_any], ANY),
        "قراءة_ملف": _sig([vararg_any], STR),
        "تجزئة_النص": _sig([_p("نص", STR), _p("فاصل", STR, default=True)], TList(STR)),
        "دمج_النصوص": _sig([_p("فاصل", STR), _p("أجزاء", ANY)], STR),
        "استبدل": _sig([_p("نص", STR), _p("قديم", STR), _p("جديد", STR)], STR),
        "وقت": _sig([], ANY),
        "اقرأ_الوقت": _sig([], ANY),
        "نوم": _sig([_p("ثواني", ANY)], NONE),
        "تحقق_من_النوع": _sig([vararg_any], BOOL),
        "تحقق_من_الفراغ": _sig([_p("قيمة", ANY)], BOOL),
    }


class TypeChecker:
    def __init__(self, filename: str = ""):
        self.filename = filename
        self.diagnostics: list[Diagnostic] = []
        self.classes: dict[str, ClassInfo] = {}
        self.func_sigs: dict[int, FuncInfo] = {}
        self.builtins: dict[str, Type] = _builtin_types()
        self._ctx: FuncCtx | None = None
        self._owner_class: ClassInfo | None = None
        self._function_nodes: list[A.FunctionDef] = []

    # ------------------------------------------------------------------
    # الإبلاغ
    # ------------------------------------------------------------------
    def _report(self, code: str, message: str, node, *, severity: str = "error", hint: str | None = None):
        span = getattr(node, "span", None)
        self.diagnostics.append(
            Diagnostic(
                code=code,
                message=message,
                line=span.line if span else 1,
                col=span.col if span else 1,
                end_line=span.end_line if span else None,
                end_col=span.end_col if span else None,
                severity=severity,
                hint=hint,
                filename=self.filename,
            )
        )

    # ------------------------------------------------------------------
    # الأنواع من التعليقات
    # ------------------------------------------------------------------
    def _type_aliases(self) -> dict[str, Type]:
        return {
            normalize_word("عدد"): INT,
            normalize_word("عدد_عشري"): FLOAT,
            normalize_word("نص"): STR,
            normalize_word("منطقي"): BOOL,
            normalize_word("لاشيء"): NONE,
            normalize_word("لا_شيء"): NONE,
            normalize_word("أي"): ANY,
            normalize_word("اي"): ANY,
            normalize_word("بايت"): BYTES,
            "int": INT,
            "float": FLOAT,
            "str": STR,
            "bool": BOOL,
            "none": NONE,
            "any": ANY,
            "bytes": BYTES,
        }

    def _known_type_names(self) -> list[str]:
        names = ["عدد", "عدد_عشري", "نص", "منطقي", "لاشيء", "أي", "قائمة", "قاموس", "مجموعة", "دالة"]
        names.extend(self.classes.keys())
        return names

    def _resolve_type(self, texpr: A.TypeExpr | None, env: TEnv) -> Type:
        if texpr is None:
            return ANY
        if texpr.is_union:
            options = [self._resolve_type(opt, env) for opt in texpr.options]
            return make_union(options)
        if texpr.name is None:
            return ANY
        name = texpr.name
        norm = normalize_word(name)
        aliases = self._type_aliases()
        base = aliases.get(norm)
        generic_list = norm == normalize_word("قائمة") or norm == "list"
        generic_dict = norm == normalize_word("قاموس") or norm == "dict"
        generic_set = norm == normalize_word("مجموعة") or norm == "set"
        generic_func = norm == normalize_word("دالة") or norm in ("callable", "function")

        if base is not None:
            if texpr.args:
                self._report(
                    AR_INVALID_ANNOTATION,
                    f"النوع '{name}' لا يقبل وسائط نوع",
                    texpr,
                    hint="أنواع القوائم/القواميس فقط تقبل [...]",
                )
            return base
        if generic_list:
            if len(texpr.args) > 1:
                self._report(AR_INVALID_ANNOTATION, "قائمة[...] تقبل نوع عنصر واحد فقط", texpr)
            item = self._resolve_type(texpr.args[0], env) if texpr.args else ANY
            return TList(item)
        if generic_dict:
            if texpr.args and len(texpr.args) != 2:
                self._report(AR_INVALID_ANNOTATION, "قاموس[مفتاح، قيمة] يحتاج إلى نوعين", texpr)
            if len(texpr.args) == 2:
                return TDict(self._resolve_type(texpr.args[0], env), self._resolve_type(texpr.args[1], env))
            return TDict(ANY, ANY)
        if generic_set:
            if len(texpr.args) > 1:
                self._report(AR_INVALID_ANNOTATION, "مجموعة[...] تقبل نوع عنصر واحد فقط", texpr)
            item = self._resolve_type(texpr.args[0], env) if texpr.args else ANY
            return TSet(item)
        if generic_func:
            param_types = [self._resolve_type(a, env) for a in texpr.args]
            params = tuple(ParamSig(f"p{i}", t, "arg", False) for i, t in enumerate(param_types))
            ret = self._resolve_type(texpr.returns, env) if texpr.returns is not None else ANY
            return TFunc(params, ret)
        if name in self.classes:
            if texpr.args:
                self._report(AR_INVALID_ANNOTATION, f"الصنف '{name}' لا يقبل وسائط نوع", texpr)
            return TClass(name)
        for cname in self.classes:
            if normalize_word(cname) == norm:
                return TClass(cname)
        # نوع غير معروف
        import difflib

        candidates = [normalize_word(n) for n in self._known_type_names()]
        match_map = {normalize_word(n): n for n in self._known_type_names()}
        hint = None
        matches = difflib.get_close_matches(norm, candidates, n=1, cutoff=0.5)
        if matches:
            hint = f"هل تقصد '{match_map[matches[0]]}'؟"
        self._report(AR_UNKNOWN_TYPE, f"نوع غير معروف: '{name}'", texpr, hint=hint)
        return ANY

    # ------------------------------------------------------------------
    # نقطة الدخول
    # ------------------------------------------------------------------
    def check(self, module: A.Module) -> TypeCheckResult:
        module_env = TEnv("module")
        self._predeclare(module, module_env)
        for stmt in module.body:
            self._check_stmt(stmt, module_env)
        return TypeCheckResult(diagnostics=self.diagnostics)

    def _predeclare(self, module: A.Module, env: TEnv) -> None:
        for stmt in module.body:
            if isinstance(stmt, A.ClassDef):
                self.classes[stmt.name] = ClassInfo(stmt.name)
        for stmt in module.body:
            if isinstance(stmt, A.ClassDef):
                env.set(stmt.name, TClass(stmt.name), declared=True)
        for stmt in module.body:
            if isinstance(stmt, A.FunctionDef):
                info = self._build_func_info(stmt, env)
                self.func_sigs[id(stmt)] = info
                env.set(stmt.name, info.sig, declared=False)
            elif isinstance(stmt, A.ClassDef):
                ci = self.classes[stmt.name]
                for item in stmt.body:
                    if isinstance(item, A.AnnAssign) and isinstance(item.target, A.Name):
                        t = self._resolve_type(item.annotation, env)
                        ci.attrs[item.target.id] = t
                        ci.declared_attrs.add(item.target.id)
                    elif isinstance(item, A.FunctionDef):
                        minfo = self._build_func_info(item, env, owner_class=ci)
                        self.func_sigs[id(item)] = minfo
                        ci.methods[item.name] = minfo.sig

    def _build_func_info(self, node: A.FunctionDef, env: TEnv, owner_class: ClassInfo | None = None) -> FuncInfo:
        param_sigs: list[ParamSig] = []
        for idx, p in enumerate(node.params):
            if p.annotation is not None:
                ptype = self._resolve_type(p.annotation, env)
            elif owner_class is not None and idx == 0 and p.name == "self" and p.kind == "arg":
                ptype = TClass(owner_class.name)
            else:
                ptype = ANY
            param_sigs.append(ParamSig(p.name, ptype, p.kind, p.default is not None))
        annotated_return = node.returns is not None
        ret = self._resolve_type(node.returns, env) if node.returns is not None else ANY
        return FuncInfo(sig=TFunc(tuple(param_sigs), ret), annotated_return=annotated_return)

    # ------------------------------------------------------------------
    # الجمل
    # ------------------------------------------------------------------
    def _check_function(self, node: A.FunctionDef, env: TEnv, owner_class: ClassInfo | None = None) -> None:
        self._function_nodes.append(node)
        info = self.func_sigs.get(id(node))
        if info is None:
            info = self._build_func_info(node, env, owner_class=owner_class)
            self.func_sigs[id(node)] = info
            env.set(node.name, info.sig, declared=False)
        for dec in node.decorators:
            self._check_expr(dec, env)
        for p in node.params:
            if p.default is not None:
                self._check_expr(p.default, env)
        fenv = TEnv("function", parent=env)
        for p in info.sig.params:
            if p.kind == "vararg":
                fenv.set(p.name, TList(p.type) if p.type != ANY else ANY, declared=True)
            elif p.kind == "kwarg":
                fenv.set(p.name, TDict(STR, p.type) if p.type != ANY else ANY, declared=True)
            else:
                fenv.set(p.name, p.type, declared=True)
        ctx = FuncCtx(info=info, name=node.name, owner_class=owner_class)
        old_ctx, old_owner = self._ctx, self._owner_class
        self._ctx, self._owner_class = ctx, owner_class
        try:
            for stmt in node.body:
                self._check_stmt(stmt, fenv)
        finally:
            self._ctx, self._owner_class = old_ctx, old_owner
        if info.annotated_return and not ctx.has_yield and not ctx.return_types:
            declared = info.sig.returns
            if declared not in (NONE, ANY):
                self._report(
                    AR_INVALID_RETURN,
                    f"الدالة '{node.name}' مُعلنة لإرجاع '{type_name(declared)}' "
                    "لكنها لا تحتوي على جملة 'ارجع'",
                    node,
                    hint="أضف 'ارجع قيمة' أو غيّر نوع الإرجاع",
                )
        if not info.annotated_return:
            if ctx.has_yield:
                inferred: Type = ANY
            elif not ctx.return_types:
                inferred = NONE
            else:
                inferred = join_types(ctx.return_types)
            old_sig = info.sig
            new_sig = replace(old_sig, returns=inferred)
            info.sig = new_sig
            if owner_class is not None and node.name in owner_class.methods:
                owner_class.methods[node.name] = new_sig
            elif node.name in env.vars and isinstance(env.vars[node.name].type, TFunc):
                env.vars[node.name].type = new_sig

    def _check_stmt(self, stmt: A.Stmt, env: TEnv) -> None:
        if isinstance(stmt, A.ExprStmt):
            self._check_expr(stmt.value, env)
        elif isinstance(stmt, A.Assign):
            vt = self._check_expr(stmt.value, env)
            for target in stmt.targets:
                self._assign_target(target, vt, env, declared=False)
        elif isinstance(stmt, A.AnnAssign):
            ann = self._resolve_type(stmt.annotation, env)
            if stmt.value is not None:
                vt = self._check_expr(stmt.value, env)
                if not is_assignable(vt, ann):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"متوقع نوع '{type_name(ann)}' لكن وجدت '{type_name(vt)}'",
                        stmt.value,
                        hint="عدّل القيمة أو غيّر تعليق النوع",
                    )
            self._assign_target(stmt.target, ann, env, declared=True)
        elif isinstance(stmt, A.AugAssign):
            if isinstance(stmt.target, A.Name):
                var = env.lookup(stmt.target.id)
                lt = var.type if var else ANY
            else:
                lt = self._check_expr(stmt.target, env)
            rt = self._check_expr(stmt.value, env)
            result = self._binop_type(stmt.op, lt, rt, stmt)
            self._assign_target(stmt.target, result, env, declared=False)
        elif isinstance(stmt, A.Return):
            vt = self._check_expr(stmt.value, env) if stmt.value is not None else NONE
            ctx = self._ctx
            if ctx is not None:
                ctx.return_types.append(vt)
                if stmt.value is None:
                    ctx.has_bare_return = True
                if ctx.info.annotated_return:
                    declared = ctx.info.sig.returns
                    if not is_assignable(vt, declared):
                        if stmt.value is None:
                            msg = (
                                f"الدالة '{ctx.name}' مُعلنة لإرجاع '{type_name(declared)}' "
                                "لكنها ترجع بدون قيمة"
                            )
                        else:
                            msg = (
                                f"نوع القيمة المُرجعة '{type_name(vt)}' لا يطابق النوع المُعلن "
                                f"'{type_name(declared)}' للدالة '{ctx.name}'"
                            )
                        self._report(AR_INVALID_RETURN, msg, stmt, hint="طابق القيمة المُرجعة مع تعليق النوع")
        elif isinstance(stmt, A.If):
            self._check_expr(stmt.test, env)
            before = dict(env.vars)
            for item in stmt.body:
                self._check_stmt(item, env)
            body_vars = dict(env.vars)
            env.vars = dict(before)
            for item in stmt.orelse:
                self._check_stmt(item, env)
            else_vars = dict(env.vars)
            env.vars = self._merge_branch(before, body_vars, else_vars)
        elif isinstance(stmt, A.While):
            self._check_expr(stmt.test, env)
            before = dict(env.vars)
            for item in stmt.body:
                self._check_stmt(item, env)
            body_vars = dict(env.vars)
            env.vars = self._merge_branch(before, body_vars, dict(before))
            for item in stmt.orelse:
                self._check_stmt(item, env)
        elif isinstance(stmt, A.For):
            it = self._check_expr(stmt.iter, env)
            elem = self._iterate_type(it, stmt.iter)
            self._assign_target(stmt.target, elem, env, declared=False)
            before = dict(env.vars)
            for item in stmt.body:
                self._check_stmt(item, env)
            body_vars = dict(env.vars)
            env.vars = self._merge_branch(before, body_vars, dict(before))
            for item in stmt.orelse:
                self._check_stmt(item, env)
        elif isinstance(stmt, A.Try):
            for item in stmt.body:
                self._check_stmt(item, env)
            for handler in stmt.handlers:
                if handler.type is not None:
                    self._check_expr(handler.type, env)
                if handler.name:
                    env.set(handler.name, ANY, declared=False)
                for item in handler.body:
                    self._check_stmt(item, env)
            for item in stmt.orelse:
                self._check_stmt(item, env)
            for item in stmt.finalbody:
                self._check_stmt(item, env)
        elif isinstance(stmt, A.Match):
            self._check_expr(stmt.subject, env)
            before = dict(env.vars)
            for case in stmt.cases:
                self._check_pattern(case.pattern, env)
                if case.guard is not None:
                    self._check_expr(case.guard, env)
                for item in case.body:
                    self._check_stmt(item, env)
            env.vars = self._merge_branch(before, dict(env.vars), dict(before))
        elif isinstance(stmt, A.With):
            for item in stmt.items:
                ctx_type = self._check_expr(item.context_expr, env)
                if item.optional_vars is not None:
                    self._assign_target(item.optional_vars, ANY, env, declared=False)
            for item in stmt.body:
                self._check_stmt(item, env)
        elif isinstance(stmt, A.FunctionDef):
            self._check_function(stmt, env)
        elif isinstance(stmt, A.ClassDef):
            self._check_class(stmt, env)
        elif isinstance(stmt, (A.Import, A.ImportFrom)):
            if isinstance(stmt, A.Import):
                for alias in stmt.names:
                    name = alias.asname or alias.name.split(".")[0]
                    env.set(name, ANY, declared=False)
            else:
                for alias in stmt.names:
                    if alias.name != "*":
                        env.set(alias.asname or alias.py_name or alias.name, ANY, declared=False)
        elif isinstance(stmt, A.Assert):
            self._check_expr(stmt.test, env)
            if stmt.msg is not None:
                self._check_expr(stmt.msg, env)
        elif isinstance(stmt, A.Raise):
            if stmt.exc is not None:
                self._check_expr(stmt.exc, env)
            if stmt.cause is not None:
                self._check_expr(stmt.cause, env)
        elif isinstance(stmt, A.Delete):
            for t in stmt.targets:
                if not isinstance(t, A.Name):
                    self._check_expr(t, env)
        elif isinstance(stmt, (A.Pass, A.Break, A.Continue, A.Global, A.Nonlocal)):
            pass

    def _check_pattern(self, pattern: A.Pattern, env: TEnv) -> None:
        if isinstance(pattern, A.MatchValue):
            self._check_expr(pattern.value, env)
        elif isinstance(pattern, A.MatchCapture):
            if pattern.name:
                env.set(pattern.name, ANY, declared=False)
        elif isinstance(pattern, A.MatchStar):
            if pattern.name:
                env.set(pattern.name, ANY, declared=False)
        elif isinstance(pattern, A.MatchSequence):
            for p in pattern.patterns:
                self._check_pattern(p, env)
        elif isinstance(pattern, A.MatchMapping):
            for key in pattern.keys:
                self._check_expr(key, env)
            for p in pattern.patterns:
                self._check_pattern(p, env)
            if pattern.rest:
                env.set(pattern.rest, ANY, declared=False)
        elif isinstance(pattern, A.MatchClass):
            self._check_expr(pattern.cls, env)
            for p in pattern.patterns:
                self._check_pattern(p, env)
            for p in pattern.kwd_patterns:
                self._check_pattern(p, env)
        elif isinstance(pattern, A.MatchOr):
            for p in pattern.patterns:
                self._check_pattern(p, env)
        elif isinstance(pattern, A.MatchAs):
            if pattern.pattern is not None:
                self._check_pattern(pattern.pattern, env)
            if pattern.name:
                env.set(pattern.name, ANY, declared=False)
        elif isinstance(pattern, A.MatchSingleton):
            return

    def _check_class(self, node: A.ClassDef, env: TEnv) -> None:
        ci = self.classes.setdefault(node.name, ClassInfo(node.name))
        env.set(node.name, TClass(node.name), declared=True)
        for dec in node.decorators:
            self._check_expr(dec, env)
        for base in node.bases:
            self._check_expr(base, env)
        for kw in node.keywords:
            self._check_expr(kw.value, env)
        class_env = TEnv("class", parent=env)
        for item in node.body:
            if isinstance(item, A.FunctionDef):
                self._check_function(item, env, owner_class=ci)
            elif isinstance(item, A.AnnAssign) and isinstance(item.target, A.Name):
                t = self._resolve_type(item.annotation, env)
                ci.attrs[item.target.id] = t
                ci.declared_attrs.add(item.target.id)
                if item.value is not None:
                    vt = self._check_expr(item.value, class_env)
                    if not is_assignable(vt, t):
                        self._report(
                            AR_TYPE_MISMATCH,
                            f"متوقع نوع '{type_name(t)}' لكن وجدت '{type_name(vt)}'",
                            item.value,
                        )
                class_env.set(item.target.id, t, declared=True)
            elif isinstance(item, A.Assign):
                vt = self._check_expr(item.value, class_env)
                for target in item.targets:
                    if isinstance(target, A.Name):
                        class_env.set(target.id, vt, declared=False)
                        if target.id not in ci.declared_attrs:
                            ci.attrs[target.id] = vt
                    else:
                        self._assign_target(target, vt, class_env, declared=False)
            else:
                self._check_stmt(item, class_env)

    def _merge_branch(self, before: dict[str, VarType], body_vars: dict[str, VarType], else_vars: dict[str, VarType]) -> dict[str, VarType]:
        merged: dict[str, VarType] = {}
        names = set(before) | set(body_vars) | set(else_vars)
        for name in names:
            old = before.get(name)
            b = body_vars.get(name)
            e = else_vars.get(name)
            if b is not None and e is not None:
                t = join_types([b.type, e.type])
                merged[name] = VarType(t, b.declared and e.declared)
            elif b is not None:
                if old is not None:
                    merged[name] = VarType(join_types([old.type, b.type]), old.declared and b.declared)
                else:
                    merged[name] = VarType(ANY, False)
            elif e is not None:
                if old is not None:
                    merged[name] = VarType(join_types([old.type, e.type]), old.declared and e.declared)
                else:
                    merged[name] = VarType(ANY, False)
            elif old is not None:
                merged[name] = old
        return merged

    # إسناد الأهداف
    def _assign_target(self, target: A.Expr, vt: Type, env: TEnv, *, declared: bool = False) -> None:
        if isinstance(target, A.Name):
            name = target.id
            existing = env.vars.get(name)
            if existing is None:
                env.set(name, vt, declared=declared)
                return
            if existing.declared:
                if not is_assignable(vt, existing.type):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"لا يمكن إسناد قيمة من النوع '{type_name(vt)}' إلى المتغير '{name}' "
                        f"المُعلن من النوع '{type_name(existing.type)}'",
                        target,
                        hint="غيّر القيمة أو عدّل تعليق النوع",
                    )
                return
            if declared:
                env.set(name, vt, declared=True)
            else:
                env.set(name, vt, declared=False)
            return
        if isinstance(target, A.Attribute):
            base = target.value
            if (
                isinstance(base, A.Name)
                and base.id == "self"
                and self._owner_class is not None
            ):
                ci = self._owner_class
                attr = target.attr
                if attr in ci.declared_attrs:
                    if not is_assignable(vt, ci.attrs[attr]):
                        self._report(
                            AR_TYPE_MISMATCH,
                            f"لا يمكن إسناد نوع '{type_name(vt)}' إلى الخاصية '{attr}' "
                            f"من النوع '{type_name(ci.attrs[attr])}'",
                            target,
                        )
                if declared:
                    ci.attrs[attr] = vt
                    ci.declared_attrs.add(attr)
                elif attr not in ci.declared_attrs:
                    ci.attrs[attr] = vt
                return
            bt = self._check_expr(base, env)
            if declared and isinstance(bt, TClass):
                info = self.classes.get(bt.name)
                if info:
                    info.attrs[target.attr] = vt
                    info.declared_attrs.add(target.attr)
            return
        if isinstance(target, A.Subscript):
            container = self._check_expr(target.value, env)
            slice_type = self._check_expr(target.slice, env)
            if isinstance(container, TList) and not isinstance(target.slice, A.Slice):
                if not is_assignable(slice_type, INT):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"فهرس القائمة يجب أن يكون من النوع 'عدد' لكن وجد '{type_name(slice_type)}'",
                        target.slice,
                    )
                elif not is_assignable(vt, container.item):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"لا يمكن إسناد نوع '{type_name(vt)}' إلى عنصر القائمة من النوع "
                        f"'{type_name(container.item)}'",
                        target,
                    )
            elif isinstance(container, TDict) and not isinstance(target.slice, A.Slice):
                if not is_assignable(slice_type, container.key):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"مفتاح القاموس يجب أن يكون من النوع '{type_name(container.key)}' "
                        f"لكن وجد '{type_name(slice_type)}'",
                        target.slice,
                    )
                elif not is_assignable(vt, container.value):
                    self._report(
                        AR_TYPE_MISMATCH,
                        f"لا يمكن إسناد نوع '{type_name(vt)}' إلى قيمة القاموس من النوع "
                        f"'{type_name(container.value)}'",
                        target,
                    )
            return
        if isinstance(target, (A.Tuple, A.List)):
            if isinstance(vt, TTuple):
                if len(vt.items) == len(target.elts):
                    items = list(vt.items)
                else:
                    items = [ANY] * len(target.elts)
            elif isinstance(vt, TList):
                items = [vt.item] * len(target.elts)
            elif vt == STR:
                items = [STR] * len(target.elts)
            else:
                items = [ANY] * len(target.elts)
            for elt, item_type in zip(target.elts, items):
                self._assign_target(elt, item_type, env, declared=False)
            return
        if isinstance(target, A.Starred):
            self._assign_target(target.value, ANY, env, declared=False)
            return

    # ------------------------------------------------------------------
    # التعبيرات
    # ------------------------------------------------------------------
    def _check_expr(self, node: A.Expr | None, env: TEnv) -> Type:
        if node is None:
            return ANY
        if isinstance(node, A.Literal):
            if node.kind == "int":
                return INT
            if node.kind == "float":
                return FLOAT
            if node.kind == "str":
                return STR
            if node.kind == "bool":
                return BOOL
            if node.kind == "none":
                return NONE
            return ANY
        if isinstance(node, A.Name):
            var = env.lookup(node.id)
            if var is not None:
                return var.type
            if node.id in self.builtins:
                return self.builtins[node.id]
            return ANY
        if isinstance(node, A.Attribute):
            base = self._check_expr(node.value, env)
            return self._attribute_type(base, node.attr)
        if isinstance(node, A.Subscript):
            base = self._check_expr(node.value, env)
            slice_type = self._check_expr(node.slice, env)
            return self._subscript_type(base, node.slice, slice_type, node)
        if isinstance(node, A.Slice):
            for part in (node.lower, node.upper, node.step):
                if part is not None:
                    self._check_expr(part, env)
            return ANY
        if isinstance(node, A.Call):
            ft = self._check_expr(node.func, env)
            arg_types = [self._check_expr(a, env) for a in node.args]
            kw_types = [(kw.name, self._check_expr(kw.value, env)) for kw in node.keywords]
            callee = ""
            if isinstance(node.func, A.Name):
                callee = node.func.id
            elif isinstance(node.func, A.Attribute):
                callee = node.func.attr
            return self._check_call(ft, node.args, arg_types, node.keywords, kw_types, node, callee)
        if isinstance(node, A.BinOp):
            lt = self._check_expr(node.left, env)
            rt = self._check_expr(node.right, env)
            return self._binop_type(node.op, lt, rt, node)
        if isinstance(node, A.UnaryOp):
            ot = self._check_expr(node.operand, env)
            if node.op == "not":
                return BOOL
            if node.op in ("+", "-"):
                if ot == ANY:
                    return ANY
                if is_numeric(ot):
                    return ot
                self._report(
                    AR_INVALID_OPERAND,
                    f"العملية الأحادية '{node.op}' غير مدعومة للنوع '{type_name(ot)}'",
                    node,
                )
                return ANY
            if node.op == "~":
                if ot == ANY:
                    return ANY
                if ot == INT:
                    return INT
                self._report(AR_INVALID_OPERAND, f"العملية '~' تتطلب 'عدد' لكن وجد '{type_name(ot)}'", node)
                return ANY
            return ANY
        if isinstance(node, A.BoolOp):
            types = [self._check_expr(v, env) for v in node.values]
            return join_types(types)
        if isinstance(node, A.Compare):
            left = self._check_expr(node.left, env)
            prev = left
            for op, comp in zip(node.ops, node.comparators):
                ct = self._check_expr(comp, env)
                self._check_compare_pair(op, prev, ct, node)
                prev = ct
            return BOOL
        if isinstance(node, A.IfExp):
            self._check_expr(node.test, env)
            bt = self._check_expr(node.body, env)
            ot = self._check_expr(node.orelse, env)
            return join_types([bt, ot])
        if isinstance(node, A.List):
            types = [self._check_expr(e, env) for e in node.elts]
            return TList(join_types(types) if types else ANY)
        if isinstance(node, A.Tuple):
            return TTuple(tuple(self._check_expr(e, env) for e in node.elts))
        if isinstance(node, A.Set):
            types = [self._check_expr(e, env) for e in node.elts]
            return TSet(join_types(types) if types else ANY)
        if isinstance(node, A.Dict):
            key_types: list[Type] = []
            value_types: list[Type] = []
            has_unpack = False
            for k, v in zip(node.keys, node.values):
                if k is None:
                    has_unpack = True
                else:
                    key_types.append(self._check_expr(k, env))
                value_types.append(self._check_expr(v, env))
            key_t = ANY if has_unpack or not key_types else join_types(key_types)
            value_t = join_types(value_types) if value_types else ANY
            return TDict(key_t, value_t)
        if isinstance(node, A.Starred):
            inner = self._check_expr(node.value, env)
            return self._starred_elem(inner)
        if isinstance(node, (A.ListComp, A.SetComp, A.GeneratorExp, A.DictComp)):
            return self._check_comprehension(node, env)
        if isinstance(node, A.Yield):
            if self._ctx is not None:
                self._ctx.has_yield = True
            if node.value is not None:
                self._check_expr(node.value, env)
            return ANY
        if isinstance(node, A.NamedExpr):
            vt = self._check_expr(node.value, env)
            self._assign_target(node.target, vt, env, declared=False)
            return vt
        if isinstance(node, A.Await):
            self._check_expr(node.value, env)
            return ANY
        if isinstance(node, A.Lambda):
            lambda_env = TEnv("function", parent=env)
            param_sigs: list[ParamSig] = []
            for p in node.params:
                if p.default is not None:
                    self._check_expr(p.default, env)
                ptype = self._resolve_type(p.annotation, env) if p.annotation is not None else ANY
                param_sigs.append(ParamSig(p.name, ptype, p.kind, p.default is not None))
                if p.kind == "vararg":
                    lambda_env.set(p.name, TList(ptype) if ptype != ANY else ANY, declared=True)
                elif p.kind == "kwarg":
                    lambda_env.set(p.name, TDict(STR, ptype) if ptype != ANY else ANY, declared=True)
                else:
                    lambda_env.set(p.name, ptype, declared=True)
            body_type = self._check_expr(node.body, lambda_env) if node.body is not None else ANY
            return TFunc(tuple(param_sigs), body_type)
        return ANY

    def _starred_elem(self, t: Type) -> Type:
        if isinstance(t, TList):
            return t.item
        if isinstance(t, TTuple):
            return join_types(list(t.items)) if t.items else ANY
        if isinstance(t, TSet):
            return t.item
        if t == STR:
            return STR
        return ANY

    def _check_comprehension(self, node: A.Expr, env: TEnv) -> Type:
        cenv = TEnv("comprehension", parent=env)
        for idx, gen in enumerate(node.generators):
            it = self._check_expr(gen.iter, env if idx == 0 else cenv)
            elem = self._iterate_type(it, gen.iter)
            self._assign_target(gen.target, elem, cenv, declared=True)
            for cond in gen.ifs:
                self._check_expr(cond, cenv)
        if isinstance(node, A.DictComp):
            kt = self._check_expr(node.key, cenv)
            vt = self._check_expr(node.value, cenv)
            return TDict(kt, vt)
        et = self._check_expr(node.elt, cenv)
        if isinstance(node, A.ListComp):
            return TList(et)
        if isinstance(node, A.SetComp):
            return TSet(et)
        return TList(et)  # GeneratorExp: نعاملها كقائمة للتبسيط

    # ------------------------------------------------------------------
    # العمليات
    # ------------------------------------------------------------------
    def _binop_type(self, op: str, lt: Type, rt: Type, node) -> Type:
        if lt == ANY or rt == ANY:
            return ANY
        if isinstance(lt, TUnion) or isinstance(rt, TUnion):
            return ANY
        if op == "+":
            if lt == STR and rt == STR:
                return STR
            if isinstance(lt, TList) and isinstance(rt, TList):
                return TList(join_types([lt.item, rt.item]))
            if isinstance(lt, TTuple) and isinstance(rt, TTuple):
                return TTuple(lt.items + rt.items)
            if is_numeric(lt) and is_numeric(rt):
                return FLOAT if FLOAT in (lt, rt) else INT
            self._report_operand(op, lt, rt, node)
            return ANY
        if op == "*":
            if lt == STR and rt in (INT, BOOL):
                return STR
            if rt == STR and lt in (INT, BOOL):
                return STR
            if isinstance(lt, TList) and rt in (INT, BOOL):
                return lt
            if isinstance(rt, TList) and lt in (INT, BOOL):
                return rt
            if isinstance(lt, TTuple) and rt in (INT, BOOL):
                return lt
            if isinstance(rt, TTuple) and lt in (INT, BOOL):
                return rt
            if is_numeric(lt) and is_numeric(rt):
                return FLOAT if FLOAT in (lt, rt) else INT
            self._report_operand(op, lt, rt, node)
            return ANY
        if op == "%":
            if lt == STR:
                return STR
            if is_numeric(lt) and is_numeric(rt):
                return FLOAT if FLOAT in (lt, rt) else INT
            self._report_operand(op, lt, rt, node)
            return ANY
        if op == "/":
            if is_numeric(lt) and is_numeric(rt):
                return FLOAT
            self._report_operand(op, lt, rt, node)
            return ANY
        if op in ("-", "//", "**"):
            if is_numeric(lt) and is_numeric(rt):
                return FLOAT if FLOAT in (lt, rt) else INT
            self._report_operand(op, lt, rt, node)
            return ANY
        if op in ("|", "^", "&"):
            if isinstance(lt, TSet) and isinstance(rt, TSet):
                return TSet(join_types([lt.item, rt.item]))
            if isinstance(lt, TDict) and isinstance(rt, TDict) and op == "|":
                return TDict(join_types([lt.key, rt.key]), join_types([lt.value, rt.value]))
            if lt == INT and rt == INT:
                return INT
            if lt == BOOL and rt == BOOL and op in ("|", "&", "^"):
                return BOOL
            self._report_operand(op, lt, rt, node)
            return ANY
        if op in ("<<", ">>"):
            if lt == INT and rt == INT:
                return INT
            self._report_operand(op, lt, rt, node)
            return ANY
        return ANY

    def _report_operand(self, op: str, lt: Type, rt: Type, node) -> None:
        self._report(
            AR_INVALID_OPERAND,
            f"عملية '{op}' غير مدعومة بين النوعين '{type_name(lt)}' و'{type_name(rt)}'",
            node,
            hint="تأكد من أنواع القيم قبل العملية",
        )

    def _check_compare_pair(self, op: str, left: Type, right: Type, node) -> None:
        if left == ANY or right == ANY:
            return
        if op in ("is", "is not"):
            return
        if isinstance(left, TUnion) or isinstance(right, TUnion):
            return
        if op in ("in", "not in"):
            if isinstance(right, TList):
                ok = is_assignable(left, right.item)
            elif isinstance(right, TSet):
                ok = is_assignable(left, right.item)
            elif isinstance(right, TTuple):
                ok = any(is_assignable(left, item) for item in right.items)
            elif isinstance(right, TDict):
                ok = is_assignable(left, right.key)
            elif right == STR:
                ok = is_assignable(left, STR)
            else:
                self._report(
                    AR_UNSUPPORTED_OPERATION,
                    f"لا يمكن استخدام '{op}' مع النوع '{type_name(right)}'",
                    node,
                    hint="'في' تتطلب قائمة أو قاموس أو مجموعة أو نصًا",
                )
                return
            if not ok:
                self._report(
                    AR_TYPE_MISMATCH,
                    f"لا يمكن البحث عن قيمة من النوع '{type_name(left)}' داخل '{type_name(right)}'",
                    node,
                )
            return
        if op in ("==", "!="):
            if self._types_overlap(left, right):
                return
            self._report(
                AR_TYPE_MISMATCH,
                f"لا يمكن مقارنة النوعين '{type_name(left)}' و'{type_name(right)}' باستخدام '{op}'",
                node,
                hint="تأكد من توافق نوعي الطرفين",
            )
            return
        if op in ("<", "<=", ">", ">="):
            numeric = is_numeric(left) and is_numeric(right)
            text = left == STR and right == STR
            if numeric or text:
                return
            self._report(
                AR_TYPE_MISMATCH,
                f"لا يمكن مقارنة النوعين '{type_name(left)}' و'{type_name(right)}' باستخدام '{op}'",
                node,
            )

    def _types_overlap(self, left: Type, right: Type) -> bool:
        for l in flatten_union(left):
            for r in flatten_union(right):
                if l == ANY or r == ANY or l == NONE or r == NONE:
                    return True
                if is_assignable(l, r) or is_assignable(r, l):
                    return True
        return False

    def _iterate_type(self, t: Type, node) -> Type:
        if t == ANY:
            return ANY
        if isinstance(t, TUnion):
            options = [self._iterate_type(opt, node) for opt in t.options]
            return join_types(options)
        if isinstance(t, TList):
            return t.item
        if isinstance(t, TSet):
            return t.item
        if isinstance(t, TDict):
            return t.key
        if isinstance(t, TTuple):
            return join_types(list(t.items)) if t.items else ANY
        if t == STR:
            return STR
        self._report(
            AR_UNSUPPORTED_OPERATION,
            f"لا يمكن التكرار على قيمة من النوع '{type_name(t)}'",
            node,
            hint="استخدم قائمة أو قاموس أو مجموعة أو نصًا مع 'لكل'",
        )
        return ANY

    def _subscript_type(self, base: Type, slice_node: A.Expr, slice_type: Type, node) -> Type:
        if base == ANY:
            return ANY
        if isinstance(base, TUnion):
            return ANY
        if isinstance(slice_node, A.Slice):
            if base in (STR, BYTES):
                return base
            if isinstance(base, (TList, TTuple)):
                return base
            self._report(
                AR_UNSUPPORTED_OPERATION,
                f"الشرائح (Slicing) غير مدعومة للنوع '{type_name(base)}'",
                node,
            )
            return ANY
        if base == STR:
            if not is_assignable(slice_type, INT):
                self._report(
                    AR_TYPE_MISMATCH,
                    f"فهرس النص يجب أن يكون من النوع 'عدد' لكن وجد '{type_name(slice_type)}'",
                    slice_node,
                )
            return STR
        if base == BYTES:
            if not is_assignable(slice_type, INT):
                self._report(
                    AR_TYPE_MISMATCH,
                    f"فهرس البايتات يجب أن يكون من النوع 'عدد' لكن وجد '{type_name(slice_type)}'",
                    slice_node,
                )
            return INT
        if isinstance(base, TList):
            if not is_assignable(slice_type, INT):
                self._report(
                    AR_TYPE_MISMATCH,
                    f"فهرس القائمة يجب أن يكون من النوع 'عدد' لكن وجد '{type_name(slice_type)}'",
                    slice_node,
                )
            return base.item
        if isinstance(base, TTuple):
            if not is_assignable(slice_type, INT):
                self._report(
                    AR_TYPE_MISMATCH,
                    f"فهرس الصف يجب أن يكون من النوع 'عدد' لكن وجد '{type_name(slice_type)}'",
                    slice_node,
                )
            if (
                isinstance(slice_node, A.Literal)
                and slice_node.kind == "int"
                and isinstance(slice_node.value, int)
                and base.items
            ):
                idx = slice_node.value
                if -len(base.items) <= idx < len(base.items):
                    return base.items[idx]
            return join_types(list(base.items)) if base.items else ANY
        if isinstance(base, TDict):
            if not is_assignable(slice_type, base.key):
                self._report(
                    AR_TYPE_MISMATCH,
                    f"مفتاح القاموس يجب أن يكون من النوع '{type_name(base.key)}' لكن وجد "
                    f"'{type_name(slice_type)}'",
                    slice_node,
                )
            return base.value
        self._report(
            AR_UNSUPPORTED_OPERATION,
            f"لا يمكن فهرسة قيمة من النوع '{type_name(base)}'",
            node,
        )
        return ANY

    def _attribute_type(self, base: Type, attr: str) -> Type:
        if base == ANY:
            return ANY
        if isinstance(base, TUnion):
            results = [self._attribute_type(opt, attr) for opt in base.options]
            return ANY if any(r == ANY for r in results) else join_types(results)
        if isinstance(base, TClass):
            ci = self.classes.get(base.name)
            if ci is None:
                return ANY
            if attr in ci.methods:
                return self._bind_method(ci.methods[attr])
            if attr in ci.attrs:
                return ci.attrs[attr]
            return ANY
        eng = map_attr(attr)
        method = self._method_type(base, eng)
        if method is not None:
            return method
        return ANY

    @staticmethod
    def _bind_method(sig: TFunc) -> TFunc:
        params = list(sig.params)
        if params and params[0].kind in ("arg", "posonly") and params[0].name == "self":
            params = params[1:]
        return TFunc(tuple(params), sig.returns)

    def _method_type(self, base: Type, name: str) -> Type | None:
        vararg_any = _p("وسائط", ANY, "vararg")
        if base == STR:
            str_returns: dict[str, Type] = {
                "strip": STR, "lstrip": STR, "rstrip": STR,
                "lower": STR, "upper": STR, "title": STR, "capitalize": STR,
                "swapcase": STR, "casefold": STR, "replace": STR, "join": STR,
                "format": STR, "center": STR, "ljust": STR, "rjust": STR,
                "zfill": STR, "encode": BYTES, "decode": STR,
                "split": TList(STR), "rsplit": TList(STR), "splitlines": TList(STR),
                "isdigit": BOOL, "isalpha": BOOL, "isalnum": BOOL, "isnumeric": BOOL,
                "isspace": BOOL, "isupper": BOOL, "islower": BOOL,
                "startswith": BOOL, "endswith": BOOL,
                "count": INT, "find": INT, "rfind": INT, "index": INT,
            }
            if name in str_returns:
                return _sig([vararg_any], str_returns[name])
            return None
        if isinstance(base, TList):
            item = base.item
            table: dict[str, TFunc] = {
                "append": _sig([_p("عنصر", item)], NONE),
                "extend": _sig([_p("عناصر", TList(item))], NONE),
                "insert": _sig([_p("فهرس", INT), _p("عنصر", item)], NONE),
                "remove": _sig([_p("عنصر", item)], NONE),
                "pop": _sig([_p("فهرس", INT, default=True)], item),
                "sort": _sig([vararg_any, _p("مفاتيح", ANY, "kwarg")], NONE),
                "reverse": _sig([], NONE),
                "clear": _sig([], NONE),
                "copy": _sig([], TList(item)),
                "count": _sig([_p("عنصر", item)], INT),
                "index": _sig([_p("عنصر", item)], INT),
            }
            return table.get(name)
        if isinstance(base, TDict):
            key, value = base.key, base.value
            table = {
                "get": _sig([_p("مفتاح", key), _p("افتراضي", ANY, default=True)], value),
                "pop": _sig([_p("مفتاح", key)], value),
                "setdefault": _sig([_p("مفتاح", key), _p("افتراضي", ANY, default=True)], value),
                "keys": _sig([], TList(key)),
                "values": _sig([], TList(value)),
                "items": _sig([], TList(TTuple((key, value)))),
                "update": _sig([vararg_any, _p("مفاتيح", ANY, "kwarg")], NONE),
                "copy": _sig([], TDict(key, value)),
                "clear": _sig([], NONE),
            }
            return table.get(name)
        if isinstance(base, TSet):
            item = base.item
            table = {
                "add": _sig([_p("عنصر", item)], NONE),
                "remove": _sig([_p("عنصر", item)], NONE),
                "discard": _sig([_p("عنصر", item)], NONE),
                "pop": _sig([], item),
                "clear": _sig([], NONE),
                "copy": _sig([], TSet(item)),
            }
            return table.get(name)
        return None

    # ------------------------------------------------------------------
    # الاستدعاء
    # ------------------------------------------------------------------
    def _check_call(
        self,
        func_type: Type,
        arg_nodes: list[A.Expr],
        arg_types: list[Type],
        kw_nodes: list[A.KeywordArg],
        kw_types: list[tuple[str | None, Type]],
        node: A.Call,
        callee: str,
    ) -> Type:
        if func_type == ANY:
            return ANY
        if isinstance(func_type, TUnion):
            if any(opt == ANY for opt in func_type.options):
                return ANY
            funcs = [opt for opt in func_type.options if isinstance(opt, TFunc)]
            if funcs and len(funcs) == len(func_type.options):
                return join_types([f.returns for f in funcs])
            return ANY
        if isinstance(func_type, TClass):
            ci = self.classes.get(func_type.name)
            label = callee or func_type.name
            if ci is not None and "__init__" in ci.methods:
                sig = self._bind_method(ci.methods["__init__"])
                self._check_args(sig, arg_nodes, arg_types, kw_nodes, kw_types, node, label, "الصنف")
            elif arg_nodes or kw_nodes:
                self._report(
                    AR_ARGUMENT_COUNT,
                    f"الصنف '{func_type.name}' لا يقبل وسائط في المنشئ",
                    node,
                )
            return func_type
        if not isinstance(func_type, TFunc):
            self._report(
                AR_NOT_CALLABLE,
                f"النوع '{type_name(func_type)}' غير قابل للاستدعاء",
                node,
                hint="تأكد أنك تستدعي دالة أو صنفًا وليس قيمة عادية",
            )
            return ANY
        label = callee or "الدالة"
        self._check_args(func_type, arg_nodes, arg_types, kw_nodes, kw_types, node, label, "الدالة")
        return func_type.returns

    def _check_args(
        self,
        sig: TFunc,
        arg_nodes: list[A.Expr],
        arg_types: list[Type],
        kw_nodes: list[A.KeywordArg],
        kw_types: list[tuple[str | None, Type]],
        node,
        name: str,
        kind_label: str,
    ) -> None:
        params = list(sig.params)
        positional = [p for p in params if p.kind in ("arg", "posonly")]
        kwonly = [p for p in params if p.kind == "kwonly"]
        vararg = next((p for p in params if p.kind == "vararg"), None)
        kwarg = next((p for p in params if p.kind == "kwarg"), None)

        all_named: dict[str, ParamSig] = {}
        norm_to_param: dict[str, ParamSig] = {}
        for p in positional + kwonly:
            all_named[p.name] = p
            norm_to_param[normalize_word(p.name)] = p

        supplied: set[str] = set()
        maybe_star = False

        for idx, (arg_node, at) in enumerate(zip(arg_nodes, arg_types)):
            if isinstance(arg_node, A.Starred):
                maybe_star = True
                continue
            if idx < len(positional):
                p = positional[idx]
                supplied.add(normalize_word(p.name))
                if not is_assignable(at, p.type):
                    ordinal = _ORDINALS[idx] if idx < len(_ORDINALS) else f"رقم {idx + 1}"
                    self._report(
                        AR_INVALID_ARGUMENT,
                        f"الوسيط {ordinal} لـ{kind_label} '{name}' متوقع '{type_name(p.type)}' "
                        f"لكن وجد '{type_name(at)}'",
                        arg_node,
                        hint="راجع نوع القيمة المُمرَّرة",
                    )
            elif vararg is not None:
                if not is_assignable(at, vararg.type):
                    self._report(
                        AR_INVALID_ARGUMENT,
                        f"وسيط في {kind_label} '{name}' متوقع '{type_name(vararg.type)}' "
                        f"لكن وجد '{type_name(at)}'",
                        arg_node,
                    )
            else:
                if not maybe_star:
                    self._report(
                        AR_ARGUMENT_COUNT,
                        f"عدد الوسائط أكبر من المتوقع لـ{kind_label} '{name}'",
                        node,
                    )
                break

        for kw_node, (kw_name, kw_type) in zip(kw_nodes, kw_types):
            if kw_name is None:
                continue
            p = all_named.get(kw_name) or norm_to_param.get(normalize_word(kw_name))
            if p is not None:
                supplied.add(normalize_word(p.name))
                if not is_assignable(kw_type, p.type):
                    self._report(
                        AR_INVALID_ARGUMENT,
                        f"الوسيط '{kw_name}' لـ{kind_label} '{name}' متوقع '{type_name(p.type)}' "
                        f"لكن وجد '{type_name(kw_type)}'",
                        kw_node,
                    )
            elif kwarg is not None:
                if not is_assignable(kw_type, kwarg.type):
                    self._report(
                        AR_INVALID_ARGUMENT,
                        f"الوسيط '{kw_name}' لـ{kind_label} '{name}' متوقع '{type_name(kwarg.type)}' "
                        f"لكن وجد '{type_name(kw_type)}'",
                        kw_node,
                    )
            else:
                self._report(
                    AR_ARGUMENT_COUNT,
                    f"وسيط بالاسم '{kw_name}' غير معروف لـ{kind_label} '{name}'",
                    kw_node,
                )

        if not maybe_star:
            for p in positional + kwonly:
                if not p.has_default and normalize_word(p.name) not in supplied:
                    self._report(
                        AR_ARGUMENT_COUNT,
                        f"{kind_label} '{name}' تحتاج إلى وسيط للمعامل '{p.name}'",
                        node,
                        hint="مرّر جميع المعاملات المطلوبة",
                    )


def check_types(module: A.Module, filename: str = "") -> TypeCheckResult:
    return TypeChecker(filename).check(module)
