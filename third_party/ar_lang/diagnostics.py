# -*- coding: utf-8 -*-
"""نظام التشخيصات (Diagnostics) للغة ar (ltc).

كل تشخيص له رمز ثابت (ARxxx) ورسالة عربية وموقع في الملف المصدر.
رموز الأخطاء موثقة في ``docs/spec/diagnostics.md``.
"""

from __future__ import annotations

from dataclasses import dataclass

# ---------------------------------------------------------------------------
# رموز التشخيصات
# ---------------------------------------------------------------------------
# أخطاء لغوية/معجمية (Lexical): AR1xx
AR_UNKNOWN_CHAR = "AR100"
AR_UNTERMINATED_STRING = "AR101"
AR_INDENTATION_ERROR = "AR102"
AR_INVALID_NUMBER = "AR103"
AR_INCONSISTENT_DEDENT = "AR104"
AR_UNEXPECTED_CHAR = "AR105"

# أخطاء صياغة (Syntax): AR11x
AR_SYNTAX = "AR110"
AR_EXPECTED_TOKEN = "AR111"
AR_EXPECTED_EXPRESSION = "AR112"
AR_EXPECTED_BLOCK = "AR113"
AR_INVALID_TARGET = "AR114"
AR_UNEXPECTED_INDENT = "AR115"
AR_EXPECTED_COLON = "AR116"
AR_UNEXPECTED_TOKEN = "AR117"
AR_DUPLICATE_KEYWORD_ARG = "AR118"
AR_INVALID_IMPORT = "AR119"

# أخطاء دلالية (Semantic): AR2xx
AR_UNDEFINED_NAME = "AR201"
AR_DUPLICATE_DEFINITION = "AR202"
AR_RETURN_OUTSIDE_FUNCTION = "AR203"
AR_BREAK_OUTSIDE_LOOP = "AR204"
AR_CONTINUE_OUTSIDE_LOOP = "AR205"
AR_YIELD_OUTSIDE_FUNCTION = "AR206"
AR_UNBOUND_LOCAL = "AR207"
AR_INVALID_ASSIGNMENT = "AR208"
AR_NONLOCAL_AT_MODULE = "AR209"
AR_AWAIT_OUTSIDE_ASYNC = "AR210"
AR_INVALID_GLOBAL = "AR211"

# أخطاء الأنواع (Types): AR3xx
AR_TYPE_MISMATCH = "AR300"
AR_UNKNOWN_TYPE = "AR301"
AR_INVALID_OPERAND = "AR302"
AR_INVALID_RETURN = "AR303"
AR_INVALID_ARGUMENT = "AR304"
AR_ARGUMENT_COUNT = "AR305"
AR_UNSUPPORTED_OPERATION = "AR306"
AR_NOT_CALLABLE = "AR307"
AR_INVALID_ANNOTATION = "AR308"


@dataclass
class Diagnostic:
    code: str
    message: str
    line: int = 1
    col: int = 1
    end_line: int | None = None
    end_col: int | None = None
    severity: str = "error"  # error | warning | info
    hint: str | None = None
    filename: str = ""

    def format(self) -> str:
        """صياغة عربية قابلة للعرض في الطرفية أو المحرر."""
        sev = {
            "error": "خطأ",
            "warning": "تحذير",
            "info": "ملاحظة",
        }.get(self.severity, self.severity)
        loc = f"السطر {self.line}، العمود {self.col}"
        text = f"[{self.code}] {sev} ({loc}): {self.message}"
        if self.hint:
            text += f"\n  اقتراح: {self.hint}"
        return text

    def __str__(self) -> str:  # pragma: no cover - عرض فقط
        return self.format()


class TranslationError(SyntaxError):
    """خطأ أثناء قراءة أو تحليل كود ar (معجمي/صياغي)."""

    def __init__(
        self,
        msg: str,
        lineno: int | None = None,
        offset: int | None = None,
        *,
        code: str = AR_SYNTAX,
        filename: str = "",
        hint: str | None = None,
    ):
        super().__init__(msg)
        self.msg = msg
        self.lineno = lineno
        self.offset = offset
        self.code = code
        self.filename = filename
        self.hint = hint

    def __str__(self) -> str:  # pragma: no cover - رسالة فقط
        return self.msg

    def to_diagnostic(self) -> Diagnostic:
        return Diagnostic(
            code=getattr(self, "code", AR_SYNTAX),
            message=self.msg,
            line=self.lineno or 1,
            col=self.offset or 1,
            severity="error",
            hint=getattr(self, "hint", None),
            filename=getattr(self, "filename", ""),
        )
