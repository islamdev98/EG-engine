# -*- coding: utf-8 -*-
"""المحلل المعجمي (Lexer) للغة ar (ltc).

يحوّل الكود المصدري إلى قائمة رموز (Tokens) مستقلة تمامًا عن Python:
- يتعرف على الكلمات المحجوزة العربية بعد تطبيع الهمزات/التاء المربوطة/التشكيل.
- يدعم النصوص العادية و f-strings والنصوص الثلاثية.
- يولّد رموز NEWLINE / INDENT / DEDENT حسب الإزاحة.
- يبلّغ عن الأخطاء المعجمية برموز AR1xx ورسائل عربية.
"""

from __future__ import annotations

from .diagnostics import (
    AR_INCONSISTENT_DEDENT,
    AR_INDENTATION_ERROR,
    AR_INVALID_NUMBER,
    AR_UNKNOWN_CHAR,
    AR_UNTERMINATED_STRING,
    TranslationError,
)
from .keywords import is_operator_canonical, normalized_keywords
from .normalize import normalize_word
from .tokens import (
    DEDENT,
    EOF,
    INDENT,
    KEYWORD,
    NAME,
    NEWLINE,
    NUMBER,
    OP,
    STRING,
    Token,
    make_token,
)

# خريطة الكلمات المحجوزة المطبَّعة -> المعنى القياسي
_KEYWORDS: dict[str, str] = normalized_keywords()

_STRING_PREFIXES = {"r", "f", "b", "u", "rf", "fr", "rb", "br"}

# الرموز متعددة الأحرف (الأطول أولًا)
_OPERATORS = [
    "**=", "//=", ">>=", "<<=", "...",
    "**", "//", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "%=",
    "&=", "|=", "^=", ":=", "->", "<<", ">>",
    "+", "-", "*", "/", "%", "=", "<", ">", "(", ")", "[", "]", "{", "}",
    ",", ":", ".", ";", "@", "&", "|", "^", "~",
]

# ترقيم عربي شائع نقبله كمرادف
_PUNCT_ALIASES = {
    "،": ",",
    "؛": ";",
}


def _is_ident_start(ch: str) -> bool:
    if ch == "_":
        return True
    if not ch:
        return False
    return ch.isidentifier() and not ch.isdigit()


def _is_ident_continue(ch: str) -> bool:
    if ch == "_":
        return True
    if not ch:
        return False
    return ("a" + ch).isidentifier()


class Lexer:
    def __init__(self, source: str, filename: str = ""):
        if source.startswith("\ufeff"):
            source = source[1:]
        self.src = source.replace("\r\n", "\n").replace("\r", "\n")
        self.n = len(self.src)
        self.filename = filename
        self.pos = 0
        self.line = 1
        self.col = 1
        self.tokens: list[Token] = []
        self._indents = [0]
        self._paren_depth = 0
        self._logical_has_token = False

    # ------------------------------------------------------------------
    # أدوات الموضع
    # ------------------------------------------------------------------
    def _advance(self, count: int = 1) -> None:
        for _ in range(count):
            if self.pos >= self.n:
                return
            ch = self.src[self.pos]
            self.pos += 1
            if ch == "\n":
                self.line += 1
                self.col = 1
            else:
                self.col += 1

    def _peek(self, offset: int = 0) -> str:
        idx = self.pos + offset
        return self.src[idx] if idx < self.n else ""

    def _error(self, msg: str, code: str, line: int | None = None, col: int | None = None, hint: str | None = None):
        raise TranslationError(
            msg,
            lineno=line if line is not None else self.line,
            offset=col if col is not None else self.col,
            code=code,
            filename=self.filename,
            hint=hint,
        )

    def _emit(self, kind: str, text: str, line: int, col: int, *, canonical: str | None = None) -> None:
        self.tokens.append(
            make_token(
                kind,
                text,
                line,
                col,
                self.line,
                self.col,
                canonical=canonical if canonical is not None else text,
            )
        )

    # ------------------------------------------------------------------
    # الإزاحة (Indentation)
    # ------------------------------------------------------------------
    def _skip_rest_of_line(self) -> None:
        while self.pos < self.n and self.src[self.pos] != "\n":
            self._advance()
        if self.pos < self.n and self.src[self.pos] == "\n":
            self._advance()

    def _handle_line_start(self) -> None:
        """يعالج إزاحة بداية السطر؛ يتجاهل الأسطر الفارغة والتعليقات."""
        while self.pos < self.n:
            line_start = self.line
            col_start = self.col
            spaces: list[str] = []
            while self.pos < self.n and self.src[self.pos] in " \t\f":
                spaces.append(self.src[self.pos])
                self._advance()
            if self.pos >= self.n:
                return
            ch = self.src[self.pos]
            if ch == "#" or ch == "\n":
                self._skip_rest_of_line()
                continue

            prefix = "".join(spaces)
            if " " in prefix and "\t" in prefix:
                self._error(
                    "خلط بين المسافات والجداول (Tab) في الإزاحة",
                    AR_INDENTATION_ERROR,
                    line=line_start,
                    col=col_start,
                )
            # حساب عرض الإزاحة (الجدول = 8 أعمدة مثل Python)
            width = 0
            for sp in prefix:
                if sp == "\t":
                    width = (width // 8 + 1) * 8
                else:
                    width += 1

            top = self._indents[-1]
            if width > top:
                self._indents.append(width)
                self.tokens.append(
                    make_token(INDENT, prefix, line_start, col_start, line_start, col_start + len(prefix), canonical="INDENT")
                )
            elif width < top:
                while len(self._indents) > 1 and width < self._indents[-1]:
                    self._indents.pop()
                    self.tokens.append(
                        make_token(DEDENT, "", line_start, col_start, line_start, col_start, canonical="DEDENT")
                    )
                if width != self._indents[-1]:
                    self._error(
                        "الإزاحة لا تطابق أي مستوى سابق",
                        AR_INCONSISTENT_DEDENT,
                        line=line_start,
                        col=col_start,
                    )
            return

    # ------------------------------------------------------------------
    # المكوّنات المعجمية
    # ------------------------------------------------------------------
    def _scan_string(self, prefix: str, line: int | None = None, col: int | None = None) -> None:
        if line is None:
            line, col = self.line, self.col
        # تم استهلاك البادئة بالفعل (إن وجدت) والموضع الآن على علامة التنصيص
        quote = self._peek()
        triple = self._peek(1) == quote and self._peek(2) == quote
        is_f = "f" in prefix.lower()
        raw = "r" in prefix.lower()
        delim = quote * 3 if triple else quote
        text_parts = [prefix]
        self._advance(len(delim))
        text_parts.append(delim)
        brace_depth = 0

        while True:
            if self.pos >= self.n:
                self._error(
                    "نص غير مغلق: لم يتم العثور على علامة إغلاق النص",
                    AR_UNTERMINATED_STRING,
                    line=line,
                    col=col,
                )
            ch = self._peek()
            if ch == "\n" and not triple and brace_depth == 0:
                self._error(
                    "نص غير مغلق: النص يجب أن يُغلق في نفس السطر",
                    AR_UNTERMINATED_STRING,
                    line=line,
                    col=col,
                )
            if ch == "\\":
                text_parts.append(ch)
                self._advance()
                if self.pos < self.n:
                    text_parts.append(self._peek())
                    self._advance()
                continue
            if is_f and ch == "{":
                if self._peek(1) == "{" and brace_depth == 0:
                    text_parts.append("{{")
                    self._advance(2)
                    continue
                brace_depth += 1
                text_parts.append(ch)
                self._advance()
                continue
            if is_f and ch == "}" and brace_depth > 0:
                brace_depth -= 1
                text_parts.append(ch)
                self._advance()
                continue
            if brace_depth == 0 and self.src.startswith(delim, self.pos):
                text_parts.append(delim)
                self._advance(len(delim))
                break
            text_parts.append(ch)
            self._advance()

        self._emit(STRING, "".join(text_parts), line, col, canonical="")

    def _scan_number(self) -> None:
        line, col = self.line, self.col
        start = self.pos
        src = self.src

        if src[self.pos] == "0" and self._peek(1) in "xXbBoO":
            base_char = self._peek(1).lower()
            valid = {
                "x": "0123456789abcdefABCDEF_",
                "b": "01_",
                "o": "01234567_",
            }[base_char]
            digits_start = self.pos + 2
            end = digits_start
            while end < self.n and src[end] in valid:
                end += 1
            if end == digits_start or all(c == "_" for c in src[digits_start:end]):
                self._error("رقم غير صالح", AR_INVALID_NUMBER, line=line, col=col)
            self._advance(end - self.pos)
        else:
            end = self.pos
            while end < self.n and (src[end].isdigit() or src[end] == "_"):
                end += 1
            if end < self.n and src[end] == "." and end + 1 < self.n and src[end + 1].isdigit():
                end += 1
                while end < self.n and (src[end].isdigit() or src[end] == "_"):
                    end += 1
            if end < self.n and src[end] in "eE":
                e_end = end + 1
                if e_end < self.n and src[e_end] in "+-":
                    e_end += 1
                if e_end < self.n and src[e_end].isdigit():
                    end = e_end
                    while end < self.n and (src[end].isdigit() or src[end] == "_"):
                        end += 1
            self._advance(end - self.pos)

        text = src[start:self.pos]
        self._emit(NUMBER, text, line, col, canonical=text)

    def _scan_identifier(self) -> None:
        line, col = self.line, self.col
        start = self.pos
        while self.pos < self.n and _is_ident_continue(self.src[self.pos]):
            self._advance()
        text = self.src[start:self.pos]

        # بادئة نص ملتصقة بعلامة تنصيص؟
        lower = text.lower()
        if lower in _STRING_PREFIXES and self._peek() in ("'", '"'):
            self._scan_string(text, line, col)
            return

        norm = normalize_word(text)
        if norm in _KEYWORDS:
            canonical = _KEYWORDS[norm]
            kind = OP if is_operator_canonical(canonical) else KEYWORD
            self._emit(kind, text, line, col, canonical=canonical)
        else:
            self._emit(NAME, text, line, col, canonical=text)

    # ------------------------------------------------------------------
    # الحلقة الرئيسية
    # ------------------------------------------------------------------
    def tokenize(self) -> list[Token]:
        src = self.src
        at_line_start = True

        while self.pos < self.n:
            if at_line_start and self._paren_depth == 0:
                self._handle_line_start()
                if self.pos >= self.n:
                    break
                at_line_start = False

            ch = src[self.pos]

            # مسافات داخل السطر أو داخل الأقواس
            if ch in " \t\f":
                self._advance()
                continue

            if ch == "#":
                while self.pos < self.n and src[self.pos] != "\n":
                    self._advance()
                continue

            if ch == "\n":
                line, col = self.line, self.col
                self._advance()
                if self._paren_depth == 0:
                    if self._logical_has_token:
                        self.tokens.append(
                            make_token(NEWLINE, "\n", line, col, line, col + 1, canonical="NEWLINE")
                        )
                        self._logical_has_token = False
                    at_line_start = True
                continue

            # استمرار السطر بالشرطة المائلة العكسية
            if ch == "\\" and self._peek(1) == "\n":
                self._advance(2)
                continue

            if ch in ("'", '"'):
                self._scan_string("")
                self._logical_has_token = True
                continue

            if ch.isdigit():
                self._scan_number()
                self._logical_has_token = True
                continue

            if _is_ident_start(ch):
                self._scan_identifier()
                self._logical_has_token = True
                continue

            if ch in _PUNCT_ALIASES:
                line, col = self.line, self.col
                canonical = _PUNCT_ALIASES[ch]
                self._advance()
                self._emit(OP, ch, line, col, canonical=canonical)
                self._logical_has_token = True
                continue

            matched = None
            for op in _OPERATORS:
                if src.startswith(op, self.pos):
                    matched = op
                    break
            if matched is not None:
                line, col = self.line, self.col
                self._advance(len(matched))
                if matched in "([{":
                    self._paren_depth += 1
                elif matched in ")]}":
                    self._paren_depth = max(0, self._paren_depth - 1)
                self._emit(OP, matched, line, col, canonical=matched)
                self._logical_has_token = True
                continue

            self._error(f"رمز غير معروف: {ch!r}", AR_UNKNOWN_CHAR)

        # نهاية الملف: NEWLINE أخيرة إن لزم + إغلاق كل مستويات الإزاحة
        if self._logical_has_token:
            self.tokens.append(
                make_token(NEWLINE, "\n", self.line, self.col, self.line, self.col, canonical="NEWLINE")
            )
            self._logical_has_token = False
        while len(self._indents) > 1:
            self._indents.pop()
            self.tokens.append(
                make_token(DEDENT, "", self.line, self.col, self.line, self.col, canonical="DEDENT")
            )
        self.tokens.append(make_token(EOF, "", self.line, self.col, self.line, self.col, canonical="EOF"))
        return self.tokens


def tokenize(source: str, filename: str = "") -> list[Token]:
    """يحوّل كود ar إلى قائمة رموز."""
    return Lexer(source, filename).tokenize()
