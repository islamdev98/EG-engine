# -*- coding: utf-8 -*-
"""تطبيع الكلمات العربية للتعرف على الكلمات المحجوزة وأسماء الأنواع.

المبدأ: المستخدم يكتب براحته (بهمزات أو بدون، بتاء مربوطة أو هاء، بتشكيل
أو بدونه)، واللغة تطابق الكلمة المحجوزة بعد التطبيع. **لا** نطبّع أسماء
المتغيرات والدوال التي يكتبها المستخدم — فقط عند مطابقة الجداول.
"""

from __future__ import annotations

import unicodedata

_ALEF_VARIANTS = str.maketrans({
    "أ": "ا",
    "إ": "ا",
    "آ": "ا",
    "ٱ": "ا",
    "ٲ": "ا",
    "ٳ": "ا",
    "ى": "ي",
    "ة": "ه",
})


def normalize_word(word: str) -> str:
    """يعيد الصيغة القياسية للكلمة (بدون همزات/تشكيل/تطويل)."""
    if not word:
        return word
    word = unicodedata.normalize("NFC", word)
    out: list[str] = []
    for ch in word:
        if ch == "ـ":  # تطويل
            continue
        if unicodedata.category(ch) in ("Mn", "Me"):  # تشكيل
            continue
        out.append(ch)
    return "".join(out).translate(_ALEF_VARIANTS)
