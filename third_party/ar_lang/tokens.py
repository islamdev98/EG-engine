# -*- coding: utf-8 -*-
"""تعريف الرموز (Tokens) للغة ar (ltc)."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional

# أنواع الرموز
NAME = "NAME"
KEYWORD = "KEYWORD"
NUMBER = "NUMBER"
STRING = "STRING"
OP = "OP"
NEWLINE = "NEWLINE"
INDENT = "INDENT"
DEDENT = "DEDENT"
EOF = "EOF"


@dataclass
class Token:
    kind: str
    text: str              # النص الأصلي كما كتبه المستخدم
    line: int              # سطر البداية (1-based)
    col: int               # عمود البداية (1-based)
    end_line: int
    end_col: int
    canonical: str = ""    # المعنى القياسي (كلمة إنجليزية/عامل) إن وُجد
    py: str | None = None  # النص البديل في مخرجات Python (إن اختلف عن text)

    def span_tuple(self) -> tuple[int, int, int, int]:
        return (self.line, self.col, self.end_line, self.end_col)

    def __repr__(self) -> str:  # pragma: no cover
        return (
            f"Token({self.kind}, {self.text!r}, "
            f"{self.line}:{self.col}, canonical={self.canonical!r})"
        )


def make_token(
    kind: str,
    text: str,
    line: int,
    col: int,
    end_line: int | None = None,
    end_col: int | None = None,
    *,
    canonical: str = "",
    py: str | None = None,
) -> Token:
    return Token(
        kind=kind,
        text=text,
        line=line,
        col=col,
        end_line=line if end_line is None else end_line,
        end_col=col + len(text) if end_col is None else end_col,
        canonical=canonical,
        py=py,
    )


__all__ = [
    "Token",
    "make_token",
    "NAME",
    "KEYWORD",
    "NUMBER",
    "STRING",
    "OP",
    "NEWLINE",
    "INDENT",
    "DEDENT",
    "EOF",
]
