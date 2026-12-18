# -*- coding: utf-8 -*-
"""واجهة الترجمة للغة ar (ltc): كود ar → AST → كود Python.

المسار الجديد (المرحلة 1):
    source → lexer.tokenize → parser.parse → codegen.generate

يعمل هذا المترجم كواجهة متوافقة مع الكود القديم (نفس الدالة ``translate``)
بينما يعتمد داخليًا على الـ Lexer والـ Parser والـ AST الخاصة باللغة.
"""

from __future__ import annotations

from .codegen import RUNTIME_IMPORT_LINE, generate
from .diagnostics import TranslationError
from .lexer import tokenize
from .parser import parse

__all__ = ["TranslationError", "RUNTIME_IMPORT_LINE", "translate", "translate_file"]


def translate(source: str, *, add_runtime_import: bool = True, filename: str = "") -> str:
    """يحوّل كود ar إلى كود Python مكافئ عبر الـ AST."""
    tokens = tokenize(source, filename)
    module = parse(tokens, filename)
    return generate(module, add_runtime_import=add_runtime_import)


def translate_file(path: str, *, add_runtime_import: bool = True) -> str:
    """يقرأ ملف .ar بترميز UTF-8 ويحوّله إلى Python."""
    with open(path, "r", encoding="utf-8-sig") as fh:
        return translate(fh.read(), add_runtime_import=add_runtime_import, filename=path)
