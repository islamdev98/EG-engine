# -*- coding: utf-8 -*-
"""خط أنابيب الواجهة الأمامية (Frontend Pipeline) للغة ar (ltc).

المسار الكامل لتحليل أي ملف .ar::

    source
      → normalize (داخل lexer)
      → lexer.tokenize
      → parser.parse
      → semantic.analyze
      → typechecker.check_types
      → codegen.generate

هذه الوحدة تجمع الخطوات وترجع قائمة تشخيصات موحّدة (Diagnostic) بدل
إيقاف التنفيذ عند أول خطأ، بحيث يمكن لـ ``ar check`` والمحرر عرض كل
الأخطاء مرة واحدة.
"""

from __future__ import annotations

from dataclasses import dataclass, field

from . import ast_nodes as A
from .codegen import generate
from .diagnostics import Diagnostic, TranslationError
from .lexer import tokenize
from .parser import parse
from .semantic import analyze as analyze_semantics
from .translator import translate
from .typechecker import check_types as run_typecheck


@dataclass
class AnalysisResult:
    module: A.Module | None
    diagnostics: list[Diagnostic] = field(default_factory=list)

    @property
    def errors(self) -> list[Diagnostic]:
        return [d for d in self.diagnostics if d.severity == "error"]

    @property
    def warnings(self) -> list[Diagnostic]:
        return [d for d in self.diagnostics if d.severity == "warning"]

    @property
    def ok(self) -> bool:
        return not self.errors


def _sorted(diagnostics: list[Diagnostic]) -> list[Diagnostic]:
    return sorted(diagnostics, key=lambda d: (d.line, d.col, d.code))


def analyze_source(
    source: str,
    filename: str = "",
    *,
    check_semantics: bool = True,
    check_types: bool = True,
) -> AnalysisResult:
    """يحلّل كود ar كاملًا ويرجع التشخيصات (بدون رفع استثناء)."""
    try:
        tokens = tokenize(source, filename)
        module = parse(tokens, filename)
    except TranslationError as exc:
        return AnalysisResult(module=None, diagnostics=[exc.to_diagnostic()])

    diagnostics: list[Diagnostic] = []
    if check_semantics:
        diagnostics.extend(analyze_semantics(module, filename).diagnostics)
    if check_types:
        diagnostics.extend(run_typecheck(module, filename).diagnostics)
    return AnalysisResult(module=module, diagnostics=_sorted(diagnostics))


def analyze_file(path: str, **kwargs) -> AnalysisResult:
    """يقرأ ملف .ar بترميز UTF-8 (مع BOM) ويحلّله."""
    with open(path, "r", encoding="utf-8-sig") as fh:
        return analyze_source(fh.read(), filename=path, **kwargs)


def compile_source(source: str, *, filename: str = "", add_runtime_import: bool = True) -> str:
    """يحوّل كود ar إلى Python (يرفع TranslationError عند وجود خطأ معجمي/صياغي)."""
    return translate(source, add_runtime_import=add_runtime_import, filename=filename)


def compile_module(module: A.Module, *, add_runtime_import: bool = True) -> str:
    return generate(module, add_runtime_import=add_runtime_import)


def format_diagnostics(diagnostics: list[Diagnostic]) -> str:
    lines: list[str] = []
    for diag in diagnostics:
        prefix = f"{diag.filename}: " if diag.filename else ""
        lines.append(prefix + diag.format())
    return "\n".join(lines)
