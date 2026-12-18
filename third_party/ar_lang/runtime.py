# -*- coding: utf-8 -*-
"""مكتبة التشغيل الزمنية (Runtime) للغة ar (ltc).

هذا الموديول هو النسخة المُعاد بناؤها من طبقة الدوال والمكتبات التي كانت
مدمجة داخل المحرر القديم. يتم حقن كل الأسماء الموجودة في ``__all__`` داخل
مساحة أسماء البرنامج قبل تشغيله.
"""

from __future__ import annotations

import math as _math
import os as _os
import random as _random
import sys as _sys
import time as _time

from .keywords import COLORS, COLOR_KEYS, TK_KWARGS

# ===========================================================================
# أدوات مساعدة
# ===========================================================================

def _color(value):
    """يحوّل اسم لون عربي إلى كود HEX، ويترك أي قيمة أخرى كما هي."""
    if isinstance(value, str):
        return COLORS.get(value, COLORS.get(value.strip(), value))
    return value


def _tk_kw(kw: dict) -> dict:
    """يحوّل وسائط الواجهة الرسومية العربية إلى وسائط tkinter."""
    out = {}
    for key, value in kw.items():
        if key in ("غير_نشط", "ممكن_تعديل"):
            disabled = bool(value) if key == "غير_نشط" else not bool(value)
            out["state"] = "disabled" if disabled else "normal"
            continue
        eng = TK_KWARGS.get(key, key)
        if eng in COLOR_KEYS:
            value = _color(value)
        if eng in ("padx", "pady") and isinstance(value, str):
            value = int(value)
        out[eng] = value
    return out


# ===========================================================================
# الدوال المدمجة
# ===========================================================================

اطبع = print
ادخل = input
مدخل = input
نوع = type
طول = len
تحويل_إلي_نص = str
تحويل_إلي_عدد = int
تحويل_إلي_عدد_عشري = float
تحويل_إلي_بايت = bytes
قائمة = list
قاموس = dict
مجموعة = set
صفيف = list
كرر = range


def مرتب(متغير, **kw):
    return sorted(متغير, **kw)


مرقم = enumerate
مطابق = zip
طبق = map
صفي = filter
عكس = reversed
كل = all
أي = any
اجمع = sum
أقصى = max
أدنى = min
قيمة_مطلقة = abs
تحقق_من_النوع = isinstance
اخرج = _sys.exit


def وقت():
    """يرجع الوقت الحالي بالثواني."""
    return _time.time()


نوم = _time.sleep


def اقرأ_الوقت(صيغة="%H:%M:%S"):
    return _time.strftime(صيغة)


def تحقق_من_الفراغ(شيء):
    if شيء is None:
        return True
    try:
        return len(شيء) == 0
    except TypeError:
        return not bool(شيء)


def تجزئة_النص(نص, فاصل=None):
    if فاصل is None:
        return نص.split()
    return نص.split(فاصل)


def دمج_النصوص(أ, ب=None):
    if ب is None:
        return "".join(map(str, أ))
    if isinstance(أ, (list, tuple)):
        return str(ب).join(map(str, أ))
    return str(أ).join(map(str, ب))


def تحقق_من_المفتاح(أ, ب):
    if isinstance(أ, dict):
        return ب in أ
    return أ in ب


def تحقق_من_القيمة(أ, ب):
    if isinstance(أ, dict):
        return ب in أ.values()
    return أ in ب.values()


# --- ملفات -----------------------------------------------------------------

فتح_ملف = open


def إغلاق_ملف(ملف):
    return ملف.close()


def قراءة_ملف(مسار, **kw):
    if hasattr(مسار, "read"):
        return مسار.read()
    kw.setdefault("encoding", "utf-8")
    with open(مسار, "r", **kw) as fh:
        return fh.read()


# --- قوائم (صيغة الدوال) ----------------------------------------------------

def أضف(ق, عنصر):
    ق.append(عنصر)
    return ق


def أزل(ق, عنصر):
    ق.remove(عنصر)
    return ق


def أدرج(ق, فهرس, عنصر):
    ق.insert(فهرس, عنصر)
    return ق


def عدد(ق, عنصر):
    return ق.count(عنصر)


def نسخ(شيء):
    return شيء.copy()


def فرغ(شيء):
    شيء.clear()
    return شيء


def امتد(ق, عناصر):
    ق.extend(عناصر)
    return ق


def عكس_العناصر(ق):
    ق.reverse()
    return ق


def فرز(ق, **kw):
    if "مفتاح_العنصر" in kw:
        kw["key"] = kw.pop("مفتاح_العنصر")
    ق.sort(**kw)
    return ق


def فهرس(ق, عنصر):
    return ق.index(عنصر)


# --- قواميس (صيغة الدوال) ---------------------------------------------------

def تحديث_القاموس(ق, **kw):
    ق.update(kw)
    return ق


def احصل(ق, مفتاح, افتراضي=None):
    if hasattr(ق, "get"):
        return ق.get(مفتاح, افتراضي)
    return مفتاح


احصل_بشكل_آمن = احصل


def عناصر(ق):
    return ق.items()


عناصر_القاموس = عناصر


def قيم(ق):
    return ق.values()


def مفاتيح(ق):
    return ق.keys()


def نسخ_القاموس(ق):
    return ق.copy()


def أزل_بالمفتاح(ق, مفتاح, *افتراضي):
    return ق.pop(مفتاح, *افتراضي)


def أزل_الأخير(ق):
    return ق.popitem()


def اضبط(ق, مفتاح, افتراضي=None):
    return ق.setdefault(مفتاح, افتراضي)


def من_مفاتيح(ق, مفاتيح_):
    return ق.fromkeys(مفاتيح_)


# --- مجموعات (صيغة الدوال) --------------------------------------------------

def اجمع_بين(أ, ب):
    return set(أ) | set(ب)


def فرق(أ, ب):
    return set(أ) - set(ب)


def تشابه(أ, ب):
    return set(أ) & set(ب)


def فرق_متماثل(أ, ب):
    return set(أ) ^ set(ب)


def أضف_للمجموعة(مج, عنصر):
    مج.add(عنصر)
    return مج


def أزل_من_المجموعة(مج, عنصر):
    مج.remove(عنصر)
    return مج


# --- معالجة النصوص -----------------------------------------------------------

def استبدل(نص, قديم, جديد, عدد_المرات=-1):
    if عدد_المرات == -1:
        return نص.replace(قديم, جديد)
    return نص.replace(قديم, جديد, عدد_المرات)


# ===========================================================================
# توسيعات المكتبات القياسية (random / math / time / os / sys)
# ===========================================================================

_random.رقم_عشوائي = _random.randint
_random.اختيار_عشوائي = _random.choice
_random.تبديل = _random.shuffle
_random.عشوائي = _random.random
_random.عشوائي_عشري = _random.uniform

_math.جذر_تربيعي = _math.sqrt
_math.جيب = _math.sin
_math.جيب_تمام = _math.cos
_math.ظل = _math.tan
_math.أس_طبيعي = _math.exp
_math.لوغاريتم = _math.log
_math.ثابت_باي = _math.pi
_math.قيمة_مطلقة = _math.fabs
_math.تقريب_لأعلى = _math.ceil
_math.تقريب_لأسفل = _math.floor

_time.وقت = _time.time
_time.نوم = _time.sleep
_time.توقف = _time.sleep

_os.مكان = _os.getcwd
_os.اذهب_إلي = _os.chdir
_sys.اخرج = _sys.exit


# ===========================================================================
# واجهة tkinter
# ===========================================================================

_tk_patched = False


def _patch_tk():
    """يضيف الأسماء العربية والوسائط العربية إلى tkinter (مرة واحدة)."""
    global _tk_patched
    import tkinter as tk
    from tkinter import ttk

    if _tk_patched:
        return tk
    _tk_patched = True

    # --- وسائط الواجهة في كل الودجات -------------------------------------
    orig_widget_init = tk.Widget.__init__

    def _ar_widget_init(self, master, widgetName, cnf={}, kw={}, extra=()):
        if isinstance(cnf, dict):
            cnf = _tk_kw(cnf)
        else:
            cnf = _tk_kw(cnf) if cnf else cnf
        if isinstance(kw, dict):
            kw = _tk_kw(kw)
        return orig_widget_init(self, master, widgetName, cnf, kw, extra)

    tk.Widget.__init__ = _ar_widget_init

    orig_base_init = tk.BaseWidget.__init__

    def _ar_base_init(self, master, widgetName, cnf={}, kw={}, extra=()):
        if isinstance(cnf, dict):
            cnf = _tk_kw(cnf)
        if isinstance(kw, dict):
            kw = _tk_kw(kw)
        return orig_base_init(self, master, widgetName, cnf, kw, extra)

    tk.BaseWidget.__init__ = _ar_base_init

    # --- config / configure بالوسائط العربية -----------------------------
    orig_config = tk.Misc.config

    def _ar_config(self, cnf=None, **kw):
        if isinstance(cnf, dict):
            cnf = _tk_kw(cnf)
        if kw:
            kw = _tk_kw(kw)
        return orig_config(self, cnf, **kw)

    tk.Misc.config = _ar_config
    tk.Misc.configure = _ar_config

    # --- تخطيط العناصر ----------------------------------------------------
    def _ar_layout(self, **kw):
        kw = _tk_kw(kw)
        if "row" in kw or "column" in kw:
            return self.grid(**kw)
        return self.pack(**kw)

    tk.Misc.ضبط_التخطيط = _ar_layout

    # --- أسماء ودجات على الموديول -----------------------------------------
    module_aliases = {
        "نافذة": tk.Tk,
        "نافذة_فرعية": tk.Toplevel,
        "مربع": tk.Label,
        "تسمية_مدخل": tk.Label,
        "زر": tk.Button,
        "مربع_ادخال": tk.Entry,
        "لوحة_الكانفس": tk.Canvas,
        "إطار": tk.Frame,
        "إطار_تخطيط": tk.Frame,
        "لوحة_تمرير": tk.Scrollbar,
        "شريط_تمرير": tk.Scrollbar,
        "صندوق_اختيار": tk.Checkbutton,
        "زر_اختيار": tk.Radiobutton,
        "قائمة_عرض": tk.Listbox,
        "قائمة_منسدلة": ttk.Combobox,
        "إدخال_نص": tk.Text,
        "تسجيل": tk.Text,
        "شريط_تقدم": ttk.Progressbar,
        "صورة": tk.PhotoImage,
        "صوره": tk.PhotoImage,
    }
    for ar_name, obj in module_aliases.items():
        setattr(tk, ar_name, obj)

    # --- وسائط عربية إضافية للـ ttk.Combobox ------------------------------
    # قائمة_منسدلة(خيارات=[...]) -> values
    return tk


def _tk():
    return _patch_tk()


def _parent(parent):
    import tkinter as tk

    if parent is not None:
        return parent
    root = tk._default_root
    if root is None:
        root = tk.Tk()
    return root


def نافذة(*args, **kw):
    tk = _tk()
    return tk.Tk(*args, **_tk_kw(kw))


def نافذة_فرعية(parent=None, **kw):
    tk = _tk()
    return tk.Toplevel(_parent(parent), **_tk_kw(kw))


def _make_widget(cls_name, parent=None, **kw):
    tk = _tk()
    cls = getattr(tk, cls_name)
    return cls(_parent(parent), **_tk_kw(kw))


def مربع(parent=None, **kw):
    return _make_widget("Label", parent, **kw)


تسمية_مدخل = مربع


def زر(parent=None, **kw):
    return _make_widget("Button", parent, **kw)


def مربع_ادخال(parent=None, **kw):
    return _make_widget("Entry", parent, **kw)


def لوحة_الكانفس(parent=None, **kw):
    return _make_widget("Canvas", parent, **kw)


def إطار(parent=None, **kw):
    return _make_widget("Frame", parent, **kw)


إطار_تخطيط = إطار


def شريط_تمرير(parent=None, **kw):
    return _make_widget("Scrollbar", parent, **kw)


لوحة_تمرير = شريط_تمرير


def صندوق_اختيار(parent=None, **kw):
    return _make_widget("Checkbutton", parent, **kw)


def زر_اختيار(parent=None, **kw):
    return _make_widget("Radiobutton", parent, **kw)


def قائمة_عرض(parent=None, **kw):
    return _make_widget("Listbox", parent, **kw)


def قائمة_منسدلة(parent=None, **kw):
    _tk()
    from tkinter import ttk

    options = kw.pop("خيارات", None)
    kw = _tk_kw(kw)
    if options is not None:
        kw["values"] = tuple(options)
    return ttk.Combobox(_parent(parent), **kw)


def إدخال_نص(parent=None, **kw):
    return _make_widget("Text", parent, **kw)


تسجيل = إدخال_نص


def شريط_تقدم(parent=None, **kw):
    tk = _tk()
    from tkinter import ttk

    return ttk.Progressbar(_parent(parent), **_tk_kw(kw))


def صورة(**kw):
    tk = _tk()
    kw = _tk_kw(kw)
    return tk.PhotoImage(**kw)


صوره = صورة


# ===========================================================================
# السلحفاة (turtle)
# ===========================================================================

_turtle_patched = False


def _patch_turtle():
    global _turtle_patched
    import turtle as tr

    if _turtle_patched:
        return tr
    _turtle_patched = True

    T = tr.Turtle
    S = tr.Screen

    turtle_aliases = {
        "امام": "forward",
        "أمام": "forward",
        "خلف": "backward",
        "يمين": "right",
        "يسار": "left",
        "أنزل_القلم": "pendown",
        "انزل_القلم": "pendown",
        "انزل": "pendown",
        "ارفع_القلم": "penup",
        "ارفع": "penup",
        "اخف_السلحفاة": "hideturtle",
        "إخفاء_السلحفاة": "hideturtle",
        "اظهر_السلحفاة": "showturtle",
        "إظهار_السلحفاة": "showturtle",
        "لون_التعبئة": "fillcolor",
        "بداية_التعبئة": "begin_fill",
        "نهاية_التعبئة": "end_fill",
        "تغيير_لون_القلم": "pencolor",
        "حجم_القلم": "pensize",
        "زاوية_التدوير": "setheading",
        "تحديد_المكان": "goto",
        "اذهب_إلي": "goto",
        "مسح_الشاشة": "clear",
        "شكل_السلحفاة": "shape",
        "سرعة": "speed",
        "دائرة": "circle",
        "اكتب": "write",
        "عنوان": "title",
    }
    color_methods = {"لون_التعبئة", "تغيير_لون_القلم"}

    for ar_name, en_name in turtle_aliases.items():
        if hasattr(T, ar_name):
            continue
        fn = getattr(T, en_name)
        if ar_name in color_methods:
            def make(fn=fn):
                def method(self, *args, **kw):
                    args = tuple(_color(a) for a in args)
                    return fn(self, *args, **kw)
                return method
            setattr(T, ar_name, make())
        else:
            setattr(T, ar_name, fn)

    screen_aliases = {
        "لون_خلفية_التحريك": "bgcolor",
        "حجم_شاشة_التحريك": "setup",
        "عنوان": "title",
        "استمع": "listen",
    }
    for ar_name, en_name in screen_aliases.items():
        if hasattr(S, ar_name):
            continue
        fn = getattr(S, en_name)
        if ar_name == "لون_خلفية_التحريك":
            def make_bg(fn=fn):
                def method(self, *args, **kw):
                    args = tuple(_color(a) for a in args)
                    return fn(self, *args, **kw)
                return method
            setattr(S, ar_name, make_bg())
        else:
            setattr(S, ar_name, fn)

    return tr


def كائن_التحريك(*args, **kw):
    tr = _patch_turtle()
    return tr.Turtle(*args, **kw)


def شاشة():
    tr = _patch_turtle()
    return tr.Screen()


# محاولة تفعيل توسيعات tkinter مبكرًا (لا تفشل لو غير متاح)
try:  # pragma: no cover - يعتمد على البيئة
    _patch_tk()
except Exception:  # pragma: no cover
    pass


# ===========================================================================
# الأسماء المُصدَّرة
# ===========================================================================

__all__ = [
    # مدمجات
    "اطبع", "ادخل", "مدخل", "نوع", "طول",
    "تحويل_إلي_نص", "تحويل_إلي_عدد", "تحويل_إلي_عدد_عشري", "تحويل_إلي_بايت",
    "قائمة", "قاموس", "مجموعة", "صفيف", "كرر",
    "مرتب", "مرقم", "مطابق", "طبق", "صفي", "عكس", "كل", "أي",
    "اجمع", "أقصى", "أدنى", "قيمة_مطلقة", "تحقق_من_النوع", "تحقق_من_الفراغ",
    "اخرج", "وقت", "نوم", "اقرأ_الوقت",
    "تجزئة_النص", "دمج_النصوص", "تحقق_من_المفتاح", "تحقق_من_القيمة",
    "استبدل",
    # ملفات
    "فتح_ملف", "إغلاق_ملف", "قراءة_ملف",
    # قوائم وقواميس ومجموعات (صيغة الدوال)
    "أضف", "أزل", "أدرج", "عدد", "نسخ", "فرغ", "امتد",
    "عكس_العناصر", "فرز", "فهرس",
    "تحديث_القاموس", "احصل", "احصل_بشكل_آمن", "عناصر", "عناصر_القاموس",
    "قيم", "مفاتيح", "نسخ_القاموس", "أزل_بالمفتاح", "أزل_الأخير",
    "اضبط", "من_مفاتيح",
    "اجمع_بين", "فرق", "تشابه", "فرق_متماثل",
    "أضف_للمجموعة", "أزل_من_المجموعة",
    # واجهة رسومية
    "نافذة", "نافذة_فرعية", "مربع", "تسمية_مدخل", "زر", "مربع_ادخال",
    "لوحة_الكانفس", "إطار", "إطار_تخطيط", "شريط_تمرير", "لوحة_تمرير",
    "صندوق_اختيار", "زر_اختيار", "قائمة_عرض", "قائمة_منسدلة",
    "إدخال_نص", "تسجيل", "شريط_تقدم", "صورة", "صوره",
    # سلحفاة
    "كائن_التحريك", "شاشة",
]
