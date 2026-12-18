# -*- coding: utf-8 -*-
"""ar language (ltc) — نسخة مفتوحة المصدر مُعاد بناؤها.

المكونات:
- ``translator``: يحوّل كود ar إلى Python.
- ``runtime``: الدوال والمكتبات العربية (tkinter, turtle, random, ...).
- ``keywords``: جداول الكلمات المحجوزة.
- ``cli``: أوامر التشغيل والترجمة.
- ``bytecode`` و``vm``: مسار التنفيذ المستقل وملفات ``.arbc``.
"""

from .frontend import AnalysisResult, analyze_file, analyze_source
from .translator import TranslationError, translate, translate_file
from .bytecode import compile_module as compile_bytecode, dump as dump_bytecode, load as load_bytecode
from .vm import ArRuntimeError, VM

__version__ = "2.0.0-rebuilt"

__all__ = [
    "translate",
    "translate_file",
    "TranslationError",
    "analyze_source",
    "analyze_file",
    "AnalysisResult",
    "compile_bytecode",
    "dump_bytecode",
    "load_bytecode",
    "VM",
    "ArRuntimeError",
    "__version__",
]
