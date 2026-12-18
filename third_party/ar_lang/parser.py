# -*- coding: utf-8 -*-
"""المحلل النحوي (Parser) للغة ar (ltc).

يحوّل قائمة الرموز القادمة من ``lexer`` إلى شجرة برنامج مجرّدة (AST) من
``ast_nodes``. المستويات المدعومة:
- التعريفات: دالة، صنف/فئة، المنشئ، الديكوريشن.
- الجمل: اذا/أو/وإلا، بينما، لكل، حاول/امسك/وإلا/أخيراً، مع/كال،
  الاستيراد (من ... استورد/استخرج، استورد ... كال).
- التعبيرات: حسابية، منطقية، مقارنات متسلسلة، استدعاءات، فهرسة، شرائح،
  قوائم/قواميس/مجموعات/صفوف، comprehensions، f-strings، شروط شرطية.
- التعليقات النوعية (Type Annotations) لعصر الأنواع.
"""

from __future__ import annotations

from . import ast_nodes as A
from .ast_nodes import Span
from .diagnostics import (
    AR_DUPLICATE_KEYWORD_ARG,
    AR_EXPECTED_BLOCK,
    AR_EXPECTED_COLON,
    AR_EXPECTED_EXPRESSION,
    AR_EXPECTED_TOKEN,
    AR_INVALID_TARGET,
    AR_SYNTAX,
    AR_UNEXPECTED_INDENT,
    AR_UNEXPECTED_TOKEN,
    TranslationError,
)
from .keywords import map_module
from .lexer import tokenize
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
)

_COMPOUND_KEYWORDS = {"if", "while", "for", "def", "class", "try", "with", "match"}
_COMPARE_OPS = {"==", "!=", "<", "<=", ">", ">="}
_AUG_OPS = {"+=", "-=", "*=", "/=", "//=", "%=", "**=", "&=", "|=", "^=", "<<=", ">>="}
_SIMPLE_TERMINATORS = {NEWLINE, DEDENT, EOF}


class Parser:
    def __init__(self, tokens: list[Token], filename: str = ""):
        self.tokens = tokens
        self.pos = 0
        self.filename = filename

    # ------------------------------------------------------------------
    # أدوات الرموز والأخطاء
    # ------------------------------------------------------------------
    @property
    def current(self) -> Token:
        if self.pos < len(self.tokens):
            return self.tokens[self.pos]
        return self.tokens[-1]

    def peek(self, k: int = 0) -> Token:
        idx = self.pos + k
        if idx < len(self.tokens):
            return self.tokens[idx]
        return self.tokens[-1]

    def advance(self) -> Token:
        tok = self.current
        if self.pos < len(self.tokens) - 1:
            self.pos += 1
        return tok

    def at(self, kind: str) -> bool:
        return self.current.kind == kind

    def check_op(self, *symbols: str) -> bool:
        tok = self.current
        return tok.kind == OP and tok.canonical in symbols

    def match_op(self, *symbols: str) -> Token | None:
        if self.check_op(*symbols):
            return self.advance()
        return None

    def expect_op(self, symbol: str, message: str | None = None, *, code: str = AR_EXPECTED_TOKEN) -> Token:
        if self.check_op(symbol):
            return self.advance()
        self._error(message or f"متوقع '{symbol}' ولكن وجدت '{self._describe(self.current)}'", code=code)

    def check_kw(self, *canonicals: str) -> bool:
        tok = self.current
        return tok.kind == KEYWORD and tok.canonical in canonicals

    def match_kw(self, *canonicals: str) -> Token | None:
        if self.check_kw(*canonicals):
            return self.advance()
        return None

    def expect_kw(self, canonical: str, message: str | None = None) -> Token:
        if self.check_kw(canonical):
            return self.advance()
        self._error(message or f"متوقع كلمة محجوزة بدلًا من '{self._describe(self.current)}'", code=AR_EXPECTED_TOKEN)

    @staticmethod
    def _describe(tok: Token) -> str:
        if tok.kind in (NEWLINE, INDENT, DEDENT, EOF):
            return {"NEWLINE": "نهاية سطر", "INDENT": "إزاحة", "DEDENT": "إلغاء إزاحة", "EOF": "نهاية الملف"}.get(tok.kind, tok.kind)
        return tok.text or tok.kind

    def _error(self, msg: str, tok: Token | None = None, *, code: str = AR_SYNTAX, hint: str | None = None):
        tok = tok or self.current
        raise TranslationError(
            msg, lineno=tok.line, offset=tok.col, code=code, filename=self.filename, hint=hint
        )

    def _finish(self, node, start: Token):
        prev = self.tokens[self.pos - 1] if self.pos > 0 else start
        node.span = Span(start.line, start.col, prev.end_line, prev.end_col)
        return node

    @staticmethod
    def _is_contextual(tok: Token, *words: str) -> bool:
        if tok.kind != NAME:
            return False
        norm = normalize_word(tok.text)
        return any(norm == normalize_word(w) for w in words)

    @staticmethod
    def _can_start_expr(tok: Token) -> bool:
        if tok.kind in (NUMBER, STRING, NAME):
            return True
        if tok.kind == KEYWORD and tok.canonical in (
            "None", "True", "False", "self", "super", "not",
            "yield", "await", "lambda",
        ):
            return True
        if tok.kind == OP and tok.canonical in ("(", "[", "{", "+", "-", "~", "*", "**"):
            return True
        return False

    def _at_stmt_end(self) -> bool:
        return self.current.kind in _SIMPLE_TERMINATORS or self.check_op(";")

    # ------------------------------------------------------------------
    # نقطة الدخول
    # ------------------------------------------------------------------
    def parse_module(self) -> A.Module:
        start = self.current
        body: list[A.Stmt] = []
        while not self.at(EOF):
            if self.at(NEWLINE):
                self.advance()
                continue
            if self.at(INDENT):
                self._error("إزاحة غير متوقعة في بداية الكتلة", code=AR_UNEXPECTED_INDENT)
            if self.at(DEDENT):
                self.advance()
                continue
            body.extend(self.parse_statement())
        return A.Module(body=body, span=Span(start.line, start.col, self.current.end_line, self.current.end_col))

    # ------------------------------------------------------------------
    # الجمل
    # ------------------------------------------------------------------
    def parse_statement(self) -> list[A.Stmt]:
        tok = self.current
        if tok.kind == OP and tok.canonical == "@":
            return [self.parse_decorated()]
        if tok.kind == KEYWORD and tok.canonical == "async":
            return [self.parse_async()]
        if tok.kind == KEYWORD and tok.canonical in _COMPOUND_KEYWORDS:
            return [self.parse_compound()]
        if tok.kind == KEYWORD and tok.canonical in ("else", "except", "finally", "elif", "case"):
            self._error(f"'{tok.text}' بدون جملة سابقة مناسبة", code=AR_UNEXPECTED_TOKEN)
        if tok.kind == KEYWORD and tok.canonical == "or":
            self._error(f"'{tok.text}' تُستخدم كـ 'أو إذا' فقط بعد جملة 'اذا'", code=AR_UNEXPECTED_TOKEN)
        return self.parse_simple_line()

    def parse_simple_line(self) -> list[A.Stmt]:
        stmts = [self.parse_simple_stmt()]
        while self.match_op(";"):
            if self._at_stmt_end() and not self.check_op(";"):
                break
            if self.at(NEWLINE) or self.at(EOF) or self.at(DEDENT):
                break
            stmts.append(self.parse_simple_stmt())
        if self.at(NEWLINE):
            self.advance()
        elif not (self.at(EOF) or self.at(DEDENT)):
            self._error(f"رمز غير متوقع '{self._describe(self.current)}'، متوقع نهاية سطر", code=AR_UNEXPECTED_TOKEN)
        return stmts

    def parse_compound(self) -> A.Stmt:
        tok = self.current
        if tok.canonical == "if":
            return self.parse_if()
        if tok.canonical == "while":
            return self.parse_while()
        if tok.canonical == "for":
            return self.parse_for()
        if tok.canonical == "def":
            return self.parse_def([])
        if tok.canonical == "class":
            return self.parse_class([])
        if tok.canonical == "try":
            return self.parse_try()
        if tok.canonical == "with":
            return self.parse_with()
        if tok.canonical == "match":
            return self.parse_match()
        self._error(f"جملة غير متوقعة: {tok.text}", code=AR_UNEXPECTED_TOKEN)

    def parse_async(self) -> A.Stmt:
        start = self.current
        self.advance()  # غير_متزامن
        if self.check_kw("def"):
            node = self.parse_def([], is_async=True)
        elif self.check_kw("for"):
            node = self.parse_for(is_async=True)
        elif self.check_kw("with"):
            node = self.parse_with(is_async=True)
        else:
            self._error(
                "'غير_متزامن' يجب أن تتبعها 'دالة' أو 'لكل' أو 'مع'",
                tok=self.current,
                code=AR_EXPECTED_TOKEN,
            )
        node.span = Span(start.line, start.col, node.span.end_line, node.span.end_col)
        return node

    def parse_decorated(self) -> A.Stmt:
        decorators: list[A.Expr] = []
        start = self.current
        while self.match_op("@"):
            decorators.append(self.parse_expr())
            if self.at(NEWLINE):
                self.advance()
            else:
                self._error("متوقع نهاية سطر بعد الديكوريشن", code=AR_EXPECTED_TOKEN)
        if self.check_kw("async"):
            self.advance()
            if not self.check_kw("def"):
                self._error("الديكوريشن قبل 'غير_متزامن' يجب أن يتبعه 'دالة'", tok=self.current)
            node = self.parse_def(decorators, is_async=True)
        elif self.check_kw("def"):
            node = self.parse_def(decorators)
        elif self.check_kw("class"):
            node = self.parse_class(decorators)
        else:
            self._error("الديكوريشن يجب أن يتبعها تعريف 'دالة' أو 'صنف'", tok=self.current)
        node.span = Span(start.line, start.col, node.span.end_line, node.span.end_col)
        return node

    def parse_if(self) -> A.If:
        start = self.current
        self.expect_kw("if")
        test = self.parse_expr()
        self.expect_op(":", "متوقع ':' بعد شرط 'اذا'", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        orelse = self.parse_if_orelse()
        return self._finish(A.If(test=test, body=body, orelse=orelse), start)

    def parse_if_orelse(self) -> list[A.Stmt]:
        if self.check_kw("or"):
            start = self.current
            self.advance()  # أو = elif
            test = self.parse_expr()
            self.expect_op(":", "متوقع ':' بعد شرط 'أو'", code=AR_EXPECTED_COLON)
            body = self.parse_suite()
            orelse = self.parse_if_orelse()
            node = self._finish(A.If(test=test, body=body, orelse=orelse), start)
            return [node]
        if self.check_kw("else"):
            start = self.current
            self.advance()
            if self.check_kw("if"):
                self.advance()
                test = self.parse_expr()
                self.expect_op(":", "متوقع ':' بعد شرط 'وإلا اذا'", code=AR_EXPECTED_COLON)
                body = self.parse_suite()
                orelse = self.parse_if_orelse()
                node = self._finish(A.If(test=test, body=body, orelse=orelse), start)
                return [node]
            self.expect_op(":", "متوقع ':' بعد 'وإلا'", code=AR_EXPECTED_COLON)
            return self.parse_suite()
        return []

    def parse_while(self) -> A.While:
        start = self.current
        self.expect_kw("while")
        test = self.parse_expr()
        self.expect_op(":", "متوقع ':' بعد شرط 'بينما'", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        orelse: list[A.Stmt] = []
        if self.check_kw("else"):
            self.advance()
            self.expect_op(":")
            orelse = self.parse_suite()
        return self._finish(A.While(test=test, body=body, orelse=orelse), start)

    def parse_for(self, is_async: bool = False) -> A.For:
        start = self.current
        self.expect_kw("for")
        target = self.parse_for_target_list()
        if self._is_contextual(self.current, "من"):
            # لكل متغير من بداية إلي نهاية [بخطوة خطوة]:
            range_start = self.current
            self.advance()  # من
            start_expr = self.parse_expr()
            if not self._is_contextual(self.current, "إلي"):
                self._error("متوقع 'إلي' بعد بداية المدى", tok=self.current, code=AR_EXPECTED_TOKEN)
            self.advance()  # إلي
            stop_expr = self.parse_expr()
            args = [start_expr, stop_expr]
            if self._is_contextual(self.current, "بخطوة"):
                self.advance()  # بخطوة
                args.append(self.parse_expr())
            func = A.Name(id="كرر", span=Span(range_start.line, range_start.col, range_start.end_line, range_start.end_col))
            iter_expr = self._finish(A.Call(func=func, args=args, keywords=[]), range_start)
        else:
            self.expect_kw("in", "متوقع الكلمة 'في' أو 'من ... إلي' بعد متغير التكرار")
            iter_expr = self.parse_testlist()
        self.expect_op(":", "متوقع ':' بعد حلقية 'لكل'", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        orelse: list[A.Stmt] = []
        if self.check_kw("else"):
            self.advance()
            self.expect_op(":")
            orelse = self.parse_suite()
        return self._finish(
            A.For(target=target, iter=iter_expr, body=body, orelse=orelse, is_async=is_async), start
        )

    def parse_suite(self) -> list[A.Stmt]:
        """كتلة بعد ':' — إما جملة في نفس السطر أو كتلة مُزاحة."""
        if not self.at(NEWLINE):
            return self.parse_simple_line()
        self.advance()  # NEWLINE
        if not self.at(INDENT):
            self._error("متوقع كتلة مُزاحة بعد ':'", code=AR_EXPECTED_BLOCK)
        self.advance()  # INDENT
        body: list[A.Stmt] = []
        while not self.at(DEDENT) and not self.at(EOF):
            if self.at(NEWLINE):
                self.advance()
                continue
            if self.at(INDENT):
                self._error("إزاحة غير متوقعة داخل الكتلة", code=AR_UNEXPECTED_INDENT)
            body.extend(self.parse_statement())
        if self.at(DEDENT):
            self.advance()
        if not body:
            self._error("الكتلة لا يمكن أن تكون فارغة", code=AR_EXPECTED_BLOCK)
        return body

    def parse_def(self, decorators: list[A.Expr], is_async: bool = False) -> A.FunctionDef:
        start = self.current
        self.expect_kw("def")
        name_tok = self.current
        if name_tok.kind != NAME:
            self._error("متوقع اسم الدالة بعد 'دالة'", tok=name_tok, code=AR_EXPECTED_TOKEN)
        self.advance()
        name = name_tok.text
        if normalize_word(name) == "منشئ":
            name = "__init__"
        if not self.check_op("("):
            self.expect_op("(", "متوقع '(' بعد اسم الدالة", code=AR_EXPECTED_TOKEN)
        params = self.parse_params()
        returns = None
        if self.match_op("->"):
            returns = self.parse_type_expr()
        self.expect_op(":", "متوقع ':' بعد تعريف الدالة", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        return self._finish(
            A.FunctionDef(
                name=name,
                params=params,
                returns=returns,
                body=body,
                decorators=decorators,
                is_async=is_async,
            ),
            start,
        )

    def _expect_param_name(self) -> str:
        tok = self.current
        if tok.kind == NAME:
            self.advance()
            return tok.text
        if tok.kind == KEYWORD and tok.canonical == "self":
            self.advance()
            return "self"
        self._error("متوقع اسم معامل", tok=tok, code=AR_EXPECTED_TOKEN)

    def parse_params(self) -> list[A.Param]:
        self.expect_op("(")
        params: list[A.Param] = []
        kwonly_mode = False
        seen_default = False
        seen_posonly_marker = False
        while not self.check_op(")"):
            start = self.current
            if self.check_op("/"):
                if not params or kwonly_mode or seen_posonly_marker:
                    self._error(
                        "'/' تفصل المعاملات الموضعية فقط ويجب أن تسبقها معاملات عادية",
                        tok=start,
                        code=AR_SYNTAX,
                    )
                self.advance()
                seen_posonly_marker = True
                for p in params:
                    if p.kind == "arg":
                        p.kind = "posonly"
                if self.check_op(")"):
                    break
                if not self.match_op(","):
                    self._error("متوقع ',' أو ')' بعد '/'", tok=self.current, code=AR_EXPECTED_TOKEN)
                continue
            if self.match_op("*"):
                if self.check_op(","):
                    self.advance()
                    kwonly_mode = True
                    continue
                if self.check_op(")"):
                    kwonly_mode = True
                    break
                name = self._expect_param_name()
                ann = self.parse_type_expr() if self.match_op(":") else None
                params.append(self._finish(A.Param(name=name, annotation=ann, kind="vararg"), start))
                kwonly_mode = True
            elif self.match_op("**"):
                name = self._expect_param_name()
                ann = self.parse_type_expr() if self.match_op(":") else None
                params.append(self._finish(A.Param(name=name, annotation=ann, kind="kwarg"), start))
            else:
                name = self._expect_param_name()
                ann = self.parse_type_expr() if self.match_op(":") else None
                default = self.parse_expr() if self.match_op("=") else None
                kind = "kwonly" if kwonly_mode else "arg"
                if kind == "arg":
                    if default is not None:
                        seen_default = True
                    elif seen_default:
                        self._error(
                            "معامل بدون قيمة افتراضية لا يمكن أن يأتي بعد معامل له قيمة افتراضية",
                            tok=start,
                            code=AR_SYNTAX,
                        )
                params.append(
                    self._finish(
                        A.Param(name=name, annotation=ann, default=default, kind=kind), start
                    )
                )
            if self.match_op(","):
                continue
            break
        self.expect_op(")", "متوقع ')' لإغلاق قائمة المعاملات")
        return params

    def parse_class(self, decorators: list[A.Expr]) -> A.ClassDef:
        start = self.current
        self.expect_kw("class")
        name_tok = self.current
        if name_tok.kind != NAME:
            self._error("متوقع اسم الصنف بعد 'صنف'", tok=name_tok, code=AR_EXPECTED_TOKEN)
        self.advance()
        bases: list[A.Expr] = []
        keywords: list[A.KeywordArg] = []
        if self.check_op("("):
            bases, keywords = self.parse_call_arguments()
        self.expect_op(":", "متوقع ':' بعد تعريف الصنف", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        return self._finish(A.ClassDef(name=name_tok.text, bases=bases, keywords=keywords, body=body, decorators=decorators), start)

    def parse_try(self) -> A.Try:
        start = self.current
        self.expect_kw("try")
        self.expect_op(":", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        handlers: list[A.ExceptHandler] = []
        while self.check_kw("except"):
            hstart = self.current
            self.advance()
            typ = None
            name = None
            if not self.check_op(":"):
                typ = self.parse_expr()
                if self.match_kw("as"):
                    name = self._expect_plain_name("متوقع اسم الخطأ بعد 'كال'")
            self.expect_op(":", "متوقع ':' بعد 'امسك'", code=AR_EXPECTED_COLON)
            hbody = self.parse_suite()
            handlers.append(self._finish(A.ExceptHandler(type=typ, name=name, body=hbody), hstart))
        orelse: list[A.Stmt] = []
        finalbody: list[A.Stmt] = []
        if self.check_kw("else"):
            if not handlers:
                self._error("'وإلا' لا تُستخدم بعد 'حاول' بدون 'امسك'", code=AR_SYNTAX)
            self.advance()
            self.expect_op(":")
            orelse = self.parse_suite()
        if self.check_kw("finally"):
            self.advance()
            self.expect_op(":")
            finalbody = self.parse_suite()
        if not handlers and not finalbody:
            self._error("'حاول' تحتاج إلى 'امسك' أو 'أخيراً' على الأقل", tok=start, code=AR_SYNTAX)
        return self._finish(A.Try(body=body, handlers=handlers, orelse=orelse, finalbody=finalbody), start)

    def parse_with(self, is_async: bool = False) -> A.With:
        start = self.current
        self.expect_kw("with")
        items: list[A.WithItem] = []
        while True:
            istart = self.current
            ctx = self.parse_expr()
            optional = None
            if self.match_kw("as"):
                optional = self.parse_target_item()
            items.append(self._finish(A.WithItem(context_expr=ctx, optional_vars=optional), istart))
            if not self.match_op(","):
                break
        self.expect_op(":", "متوقع ':' بعد 'مع'", code=AR_EXPECTED_COLON)
        body = self.parse_suite()
        return self._finish(A.With(items=items, body=body, is_async=is_async), start)

    # ------------------------------------------------------------------
    # مطابقة الأنماط (طابق/حالة)
    # ------------------------------------------------------------------
    def parse_match(self) -> A.Match:
        start = self.current
        self.expect_kw("match")
        subject = self.parse_testlist()
        self.expect_op(":", "متوقع ':' بعد تعبير 'طابق'", code=AR_EXPECTED_COLON)
        if not self.at(NEWLINE):
            self._error("متوقع بداية كتلة حالات بعد 'طابق'", code=AR_EXPECTED_BLOCK)
        self.advance()  # NEWLINE
        if not self.at(INDENT):
            self._error("متوقع كتلة حالات مُزاحة بعد 'طابق'", code=AR_EXPECTED_BLOCK)
        self.advance()  # INDENT
        cases: list[A.MatchCase] = []
        while not self.at(DEDENT) and not self.at(EOF):
            if self.at(NEWLINE):
                self.advance()
                continue
            if not self.check_kw("case"):
                self._error(
                    "متوقع 'حالة' داخل جملة 'طابق'",
                    tok=self.current,
                    code=AR_EXPECTED_TOKEN,
                )
            cstart = self.current
            self.advance()  # حالة
            pattern = self.parse_pattern()
            guard = None
            if self.match_kw("if"):
                guard = self.parse_expr()
            self.expect_op(":", "متوقع ':' بعد نمط 'حالة'", code=AR_EXPECTED_COLON)
            body = self.parse_suite()
            cases.append(
                self._finish(A.MatchCase(pattern=pattern, guard=guard, body=body), cstart)
            )
        if self.at(DEDENT):
            self.advance()
        if not cases:
            self._error("جملة 'طابق' تحتاج إلى حالة واحدة على الأقل", tok=start, code=AR_EXPECTED_BLOCK)
        return self._finish(A.Match(subject=subject, cases=cases), start)

    def parse_pattern(self) -> A.Pattern:
        start = self.current
        pattern = self.parse_or_pattern()
        if self.match_kw("as"):
            name_tok = self.current
            if name_tok.kind != NAME:
                self._error("متوقع اسم بعد 'كال' في النمط", tok=name_tok, code=AR_EXPECTED_TOKEN)
            self.advance()
            pattern = self._finish(A.MatchAs(pattern=pattern, name=name_tok.text), start)
        return pattern

    def parse_or_pattern(self) -> A.Pattern:
        start = self.current
        patterns = [self.parse_closed_pattern()]
        while self.match_op("|"):
            patterns.append(self.parse_closed_pattern())
        if len(patterns) == 1:
            return patterns[0]
        return self._finish(A.MatchOr(patterns=patterns), start)

    def parse_pattern_item(self) -> A.Pattern:
        start = self.current
        if self.match_op("*"):
            tok = self.current
            if tok.kind != NAME:
                self._error("متوقع اسم بعد '*' في النمط", tok=tok, code=AR_EXPECTED_TOKEN)
            self.advance()
            name = None if tok.text == "_" else tok.text
            return self._finish(A.MatchStar(name=name), start)
        return self.parse_pattern()

    def _parse_pattern_dotted(self) -> tuple[A.Expr, bool]:
        """يقرأ اسمًا أو سلسلة خصائص (A.B.C) ويرجع التعبير وهل توجد نقطة."""
        start_tok = self.current
        if start_tok.kind not in (NAME, KEYWORD):
            self._error("متوقع اسم نمط", tok=start_tok, code=AR_EXPECTED_TOKEN)
        if start_tok.kind == KEYWORD and start_tok.canonical not in ("self", "super"):
            self._error(f"كلمة محجوزة غير صالحة في النمط: '{start_tok.text}'", tok=start_tok)
        self.advance()
        expr: A.Expr = self._finish(A.Name(id=start_tok.text), start_tok)
        has_dot = False
        while self.match_op("."):
            attr_tok = self.current
            if attr_tok.kind not in (NAME, KEYWORD):
                self._error("متوقع اسم خاصية بعد '.' في النمط", tok=attr_tok, code=AR_EXPECTED_TOKEN)
            self.advance()
            expr = self._finish(A.Attribute(value=expr, attr=attr_tok.text), start_tok)
            has_dot = True
        return expr, has_dot

    def parse_closed_pattern(self) -> A.Pattern:
        start = self.current
        tok = self.current

        if tok.kind == NUMBER or (
            tok.kind == OP and tok.canonical in ("+", "-") and self.peek(1).kind == NUMBER
        ):
            value = self.parse_unary()
            return self._finish(A.MatchValue(value=value), start)

        if tok.kind == STRING:
            value = self.parse_atom()
            return self._finish(A.MatchValue(value=value), start)

        if tok.kind == OP and tok.canonical in ("(", "["):
            closing = ")" if tok.canonical == "(" else "]"
            self.advance()
            if self.match_op(closing):
                if closing == ")":
                    return self._finish(A.MatchSequence(patterns=[]), start)
                return self._finish(A.MatchSequence(patterns=[]), start)
            first = self.parse_pattern_item()
            if self.match_op(","):
                patterns = [first]
                while not self.check_op(closing) and not self.at(EOF):
                    patterns.append(self.parse_pattern_item())
                    if not self.match_op(","):
                        break
                self.expect_op(closing, "متوقع إغلاق نمط التسلسل")
                return self._finish(A.MatchSequence(patterns=patterns), start)
            self.expect_op(closing, "متوقع إغلاق نمط التسلسل")
            if isinstance(first, A.MatchStar):
                self._error("لا يمكن استخدام '*' خارج نمط تسلسلي", tok=start)
            if closing == ")":
                return first
            return self._finish(A.MatchSequence(patterns=[first]), start)

        if tok.kind == OP and tok.canonical == "{":
            self.advance()
            keys: list[A.Expr] = []
            patterns: list[A.Pattern] = []
            rest: str | None = None
            while not self.check_op("}"):
                if self.match_op("**"):
                    name_tok = self.current
                    if name_tok.kind != NAME:
                        self._error("متوقع اسم بعد '**' في النمط", tok=name_tok, code=AR_EXPECTED_TOKEN)
                    self.advance()
                    rest = name_tok.text
                else:
                    kstart = self.current
                    key = self.parse_expr()
                    self.expect_op(":", "متوقع ':' بين المفتاح والنمط")
                    pat = self.parse_pattern()
                    keys.append(key)
                    patterns.append(pat)
                if not self.match_op(","):
                    break
                if self.check_op("}"):
                    break
            self.expect_op("}", "متوقع '}' لإغلاق نمط القاموس")
            return self._finish(A.MatchMapping(keys=keys, patterns=patterns, rest=rest), start)

        if tok.kind == KEYWORD:
            if tok.canonical == "None":
                self.advance()
                return self._finish(A.MatchSingleton(value=None), start)
            if tok.canonical == "True":
                self.advance()
                return self._finish(A.MatchSingleton(value=True), start)
            if tok.canonical == "False":
                self.advance()
                return self._finish(A.MatchSingleton(value=False), start)
            if tok.canonical in ("self", "super"):
                expr, has_dot = self._parse_pattern_dotted()
                if self.check_op("("):
                    return self._parse_match_class(expr, start)
                return self._finish(A.MatchValue(value=expr), start)
            self._error(f"كلمة محجوزة غير صالحة في النمط: '{tok.text}'", tok=tok)

        if tok.kind == NAME:
            if tok.text == "_":
                self.advance()
                return self._finish(A.MatchCapture(name=None), start)
            # هل يتبع الاسم نقطة أو قوس فتح؟ إذن قيمة أو نمط صنف.
            if (self.peek(1).kind == OP and self.peek(1).canonical in (".", "(")):
                expr, has_dot = self._parse_pattern_dotted()
                if self.check_op("("):
                    return self._parse_match_class(expr, start)
                if has_dot:
                    return self._finish(A.MatchValue(value=expr), start)
                self._error("نمط الاسم المجرد يجب أن يكون التقاطًا", tok=start)
            self.advance()
            return self._finish(A.MatchCapture(name=tok.text), start)

        self._error(
            f"متوقع نمط بعد 'حالة' ولكن وجدت '{self._describe(tok)}'",
            tok=tok,
            code=AR_EXPECTED_EXPRESSION,
        )

    def _parse_match_class(self, cls: A.Expr, start: Token) -> A.MatchClass:
        self.expect_op("(")
        patterns: list[A.Pattern] = []
        kwd_attrs: list[str] = []
        kwd_patterns: list[A.Pattern] = []
        while not self.check_op(")"):
            if (
                self.current.kind in (NAME, KEYWORD)
                and self.peek(1).kind == OP
                and self.peek(1).canonical == "="
            ):
                attr_tok = self.advance()
                self.advance()  # '='
                kwd_attrs.append(attr_tok.text)
                kwd_patterns.append(self.parse_pattern())
            else:
                patterns.append(self.parse_pattern())
            if not self.match_op(","):
                break
            if self.check_op(")"):
                break
        self.expect_op(")", "متوقع ')' لإغلاق نمط الصنف")
        return self._finish(
            A.MatchClass(
                cls=cls,
                patterns=patterns,
                kwd_attrs=kwd_attrs,
                kwd_patterns=kwd_patterns,
            ),
            start,
        )

    def _expect_plain_name(self, message: str) -> str:
        tok = self.current
        if tok.kind == NAME:
            self.advance()
            return tok.text
        self._error(message, tok=tok, code=AR_EXPECTED_TOKEN)

    # ------------------------------------------------------------------
    # الجمل البسيطة
    # ------------------------------------------------------------------
    def _looks_like_from_import(self) -> bool:
        if not self._is_contextual(self.current, "من"):
            return False
        j = 1
        if self.peek(j).kind != NAME:
            return False
        j += 1
        while (
            self.peek(j).kind == OP
            and self.peek(j).canonical == "."
            and self.peek(j + 1).kind == NAME
        ):
            j += 2
        tok = self.peek(j)
        return tok.kind == NAME and normalize_word(tok.text) in ("استورد", "استخرج")

    def _looks_like_import(self) -> bool:
        if not self._is_contextual(self.current, "استورد", "استخرج"):
            return False
        nxt = self.peek(1)
        return nxt.kind == NAME

    def parse_simple_stmt(self) -> A.Stmt:
        tok = self.current
        start = tok

        if tok.kind == KEYWORD:
            c = tok.canonical
            if c == "return":
                self.advance()
                value = None if self._at_stmt_end() else self.parse_testlist()
                return self._finish(A.Return(value=value), start)
            if c == "pass":
                self.advance()
                return self._finish(A.Pass(), start)
            if c == "break":
                self.advance()
                return self._finish(A.Break(), start)
            if c == "continue":
                self.advance()
                return self._finish(A.Continue(), start)
            if c == "del":
                self.advance()
                targets: list[A.Expr] = [self.parse_expr()]
                while self.match_op(","):
                    if self._at_stmt_end():
                        break
                    targets.append(self.parse_expr())
                for t in targets:
                    self._validate_target(t, allow_star=False)
                return self._finish(A.Delete(targets=targets), start)
            if c == "assert":
                self.advance()
                test = self.parse_expr()
                msg = self.parse_expr() if self.match_op(",") else None
                return self._finish(A.Assert(test=test, msg=msg), start)
            if c == "raise":
                self.advance()
                exc = None
                cause = None
                if not self._at_stmt_end():
                    exc = self.parse_expr()
                    if self.check_kw("raise_cause"):
                        self.advance()
                        cause = self.parse_expr()
                return self._finish(A.Raise(exc=exc, cause=cause), start)
            if c in ("global", "nonlocal"):
                self.advance()
                names: list[str] = []
                while True:
                    name_tok = self.current
                    if name_tok.kind != NAME:
                        self._error(
                            "متوقع اسم متغير بعد إعلان النطاق",
                            tok=name_tok,
                            code=AR_EXPECTED_TOKEN,
                        )
                    self.advance()
                    names.append(name_tok.text)
                    if not self.match_op(","):
                        break
                node_cls = A.Global if c == "global" else A.Nonlocal
                return self._finish(node_cls(names=names), start)
            if c in _COMPOUND_KEYWORDS:
                self._error(f"'{tok.text}' لا يمكن أن تأتي هنا", tok=tok, code=AR_UNEXPECTED_TOKEN)

        if self._looks_like_from_import():
            return self.parse_from_import()
        if self._looks_like_import():
            return self.parse_import()

        first = self.parse_testlist()

        if self.match_op("="):
            targets: list[A.Expr] = [first]
            while True:
                expr = self.parse_testlist()
                if self.match_op("="):
                    targets.append(expr)
                else:
                    value = expr
                    break
            for t in targets:
                self._validate_target(t)
            return self._finish(A.Assign(targets=targets, value=value), start)

        if self.check_op(":"):
            # إسناد مع تعليق نوع: س: عدد = 5
            if not isinstance(first, (A.Name, A.Attribute, A.Subscript)):
                self._error("تعليق النوع مسموح فقط على متغير أو خاصية أو عنصر", tok=start, code=AR_INVALID_TARGET)
            self.advance()
            annotation = self.parse_type_expr()
            value = self.parse_testlist() if self.match_op("=") else None
            return self._finish(
                A.AnnAssign(target=first, annotation=annotation, value=value, simple=isinstance(first, A.Name)),
                start,
            )

        if self.current.kind == OP and self.current.canonical in _AUG_OPS:
            op_tok = self.advance()
            if not isinstance(first, (A.Name, A.Attribute, A.Subscript)):
                self._error("لا يمكن تطبيق الإسناد المركّب على هذا التعبير", tok=start, code=AR_INVALID_TARGET)
            value = self.parse_testlist()
            return self._finish(
                A.AugAssign(target=first, op=op_tok.canonical[:-1], value=value), start
            )

        return self._finish(A.ExprStmt(value=first), start)

    def _validate_target(self, node: A.Expr, *, allow_star: bool = True) -> None:
        if isinstance(node, (A.Name, A.Attribute, A.Subscript)):
            return
        if isinstance(node, A.Starred):
            if not allow_star:
                self._error("لا يمكن استخدام '*' هنا", code=AR_INVALID_TARGET)
            self._validate_target(node.value, allow_star=False)
            return
        if isinstance(node, (A.Tuple, A.List)):
            for elt in node.elts:
                self._validate_target(elt, allow_star=allow_star)
            return
        self._error("لا يمكن الإسناد إلى هذا التعبير", code=AR_INVALID_TARGET)

    def parse_from_import(self) -> A.ImportFrom:
        start = self.current
        self.advance()  # من
        parts = [self._expect_plain_name("متوقع اسم المكتبة بعد 'من'")]
        while self.match_op("."):
            parts.append(self._expect_plain_name("متوقع اسم بعد '.'"))
        module = ".".join(parts)
        self.advance()  # استورد / استخرج
        names: list[A.Alias] = []
        if self.match_op("*"):
            names.append(self._finish(A.Alias(name="*", py_name="*"), self.current))
        else:
            while True:
                astart = self.current
                name = self._expect_plain_name("متوقع اسم للاستيراد")
                asname = None
                if self.match_kw("as"):
                    asname = self._expect_plain_name("متوقع اسم مستعار بعد 'كال'")
                names.append(self._finish(A.Alias(name=name, py_name=name, asname=asname), astart))
                if not self.match_op(","):
                    break
        return self._finish(
            A.ImportFrom(module=module, py_module=map_module(module), names=names), start
        )

    def parse_import(self) -> A.Import:
        start = self.current
        self.advance()  # استورد / استخرج
        names: list[A.Alias] = []
        while True:
            astart = self.current
            parts = [self._expect_plain_name("متوقع اسم المكتبة بعد 'استورد'")]
            while self.match_op("."):
                parts.append(self._expect_plain_name("متوقع اسم بعد '.'"))
            name = ".".join(parts)
            asname = None
            if self.match_kw("as"):
                asname = self._expect_plain_name("متوقع اسم مستعار بعد 'كال'")
            names.append(
                self._finish(A.Alias(name=name, py_name=map_module(name), asname=asname), astart)
            )
            if not self.match_op(","):
                break
        return self._finish(A.Import(names=names), start)

    # ------------------------------------------------------------------
    # التعليقات النوعية (Type Annotations)
    # ------------------------------------------------------------------
    def parse_type_expr(self) -> A.TypeExpr:
        start = self.current
        options = [self.parse_type_atom()]
        while self.check_op("|") or self.check_kw("or"):
            self.advance()
            options.append(self.parse_type_atom())
        if len(options) > 1:
            return self._finish(A.TypeExpr(options=options, is_union=True), start)
        return options[0]

    def parse_type_atom(self) -> A.TypeExpr:
        start = self.current
        tok = self.current

        if tok.kind == OP and tok.canonical == "(":
            self.advance()
            inner = self.parse_type_expr()
            self.expect_op(")", "متوقع ')' لإغلاق النوع")
            return inner

        if tok.kind == KEYWORD and tok.canonical == "None":
            self.advance()
            return self._finish(A.TypeExpr(name="لاشيء"), start)

        if tok.kind == KEYWORD and tok.canonical == "def":
            # دالة(نوع, ...) -> نوع الإرجاع
            self.advance()
            self.expect_op("(", "متوقع '(' بعد 'دالة' في النوع")
            args: list[A.TypeExpr] = []
            if not self.check_op(")"):
                args.append(self.parse_type_expr())
                while self.match_op(","):
                    if self.check_op(")"):
                        break
                    args.append(self.parse_type_expr())
            self.expect_op(")", "متوقع ')' لإغلاق نوع الدالة")
            returns = None
            if self.match_op("->"):
                returns = self.parse_type_expr()
            return self._finish(A.TypeExpr(name="دالة", args=args, returns=returns), start)

        if tok.kind == NAME:
            self.advance()
            name = tok.text
            args: list[A.TypeExpr] = []
            if self.match_op("["):
                if not self.check_op("]"):
                    args.append(self.parse_type_expr())
                    while self.match_op(","):
                        if self.check_op("]"):
                            break
                        args.append(self.parse_type_expr())
                self.expect_op("]", "متوقع ']' لإغلاق وسائط النوع")
            return self._finish(A.TypeExpr(name=name, args=args), start)

        self._error(f"متوقع نوعًا ولكن وجدت '{self._describe(tok)}'", tok=tok, code=AR_EXPECTED_EXPRESSION)

    # ------------------------------------------------------------------
    # التعبيرات
    # ------------------------------------------------------------------
    def parse_testlist(self) -> A.Expr:
        start = self.current
        first = self.parse_star_expr()
        if self.check_op(","):
            elts = [first]
            while self.match_op(","):
                if not self._can_start_expr(self.current):
                    break
                elts.append(self.parse_star_expr())
            return self._finish(A.Tuple(elts=elts), start)
        return first

    def parse_star_expr(self) -> A.Expr:
        start = self.current
        if self.match_op("*"):
            value = self.parse_expr()
            return self._finish(A.Starred(value=value), start)
        return self.parse_expr()

    def parse_expr(self) -> A.Expr:
        start = self.current
        body = self.parse_or()
        if self.check_kw("if"):
            self.advance()
            test = self.parse_or()
            self.expect_kw("else", "متوقع 'وإلا' في التعبير الشرطي")
            orelse = self.parse_expr()
            body = self._finish(A.IfExp(test=test, body=body, orelse=orelse), start)
        if self.match_op(":="):
            if not isinstance(body, A.Name):
                self._error(
                    "الطرف الأيسر لـ ':=' يجب أن يكون اسم متغير",
                    tok=start,
                    code=AR_INVALID_TARGET,
                )
            value = self.parse_expr()
            return self._finish(A.NamedExpr(target=body, value=value), start)
        return body

    def parse_or(self) -> A.Expr:
        start = self.current
        values = [self.parse_and()]
        while self.check_kw("or"):
            self.advance()
            values.append(self.parse_and())
        if len(values) == 1:
            return values[0]
        return self._finish(A.BoolOp(op="or", values=values), start)

    def parse_and(self) -> A.Expr:
        start = self.current
        values = [self.parse_not()]
        while self.check_kw("and"):
            self.advance()
            values.append(self.parse_not())
        if len(values) == 1:
            return values[0]
        return self._finish(A.BoolOp(op="and", values=values), start)

    def parse_not(self) -> A.Expr:
        start = self.current
        if self.check_kw("not"):
            self.advance()
            operand = self.parse_not()
            return self._finish(A.UnaryOp(op="not", operand=operand), start)
        return self.parse_comparison()

    def parse_comparison(self) -> A.Expr:
        start = self.current
        left = self.parse_bitor()
        ops: list[str] = []
        comparators: list[A.Expr] = []
        while True:
            tok = self.current
            op = None
            if tok.kind == OP and tok.canonical in _COMPARE_OPS:
                op = tok.canonical
                self.advance()
            elif tok.kind == KEYWORD and tok.canonical == "in":
                op = "in"
                self.advance()
            elif tok.kind == KEYWORD and tok.canonical == "is":
                self.advance()
                if self.check_kw("not"):
                    self.advance()
                    op = "is not"
                else:
                    op = "is"
            elif tok.kind == KEYWORD and tok.canonical == "not":
                nxt = self.peek(1)
                if nxt.kind == KEYWORD and nxt.canonical == "in":
                    self.advance()
                    self.advance()
                    op = "not in"
                else:
                    break
            else:
                break
            right = self.parse_bitor()
            ops.append(op)
            comparators.append(right)
        if ops:
            return self._finish(A.Compare(left=left, ops=ops, comparators=comparators), start)
        return left

    def parse_bitor(self) -> A.Expr:
        start = self.current
        node = self.parse_bitxor()
        while self.check_op("|"):
            self.advance()
            right = self.parse_bitxor()
            node = self._finish(A.BinOp(left=node, op="|", right=right), start)
        return node

    def parse_bitxor(self) -> A.Expr:
        start = self.current
        node = self.parse_bitand()
        while self.check_op("^"):
            self.advance()
            right = self.parse_bitand()
            node = self._finish(A.BinOp(left=node, op="^", right=right), start)
        return node

    def parse_bitand(self) -> A.Expr:
        start = self.current
        node = self.parse_shift()
        while self.check_op("&"):
            self.advance()
            right = self.parse_shift()
            node = self._finish(A.BinOp(left=node, op="&", right=right), start)
        return node

    def parse_shift(self) -> A.Expr:
        start = self.current
        node = self.parse_arith()
        while self.check_op("<<", ">>"):
            op = self.advance().canonical
            right = self.parse_arith()
            node = self._finish(A.BinOp(left=node, op=op, right=right), start)
        return node

    def parse_arith(self) -> A.Expr:
        start = self.current
        node = self.parse_term()
        while self.check_op("+", "-"):
            op = self.advance().canonical
            right = self.parse_term()
            node = self._finish(A.BinOp(left=node, op=op, right=right), start)
        return node

    def parse_term(self) -> A.Expr:
        start = self.current
        node = self.parse_unary()
        while self.check_op("*", "/", "//", "%"):
            op = self.advance().canonical
            right = self.parse_unary()
            node = self._finish(A.BinOp(left=node, op=op, right=right), start)
        return node

    def parse_unary(self) -> A.Expr:
        start = self.current
        if self.check_kw("await"):
            self.advance()
            operand = self.parse_unary()
            return self._finish(A.Await(value=operand), start)
        if self.check_op("+", "-", "~"):
            op = self.advance().canonical
            operand = self.parse_unary()
            return self._finish(A.UnaryOp(op=op, operand=operand), start)
        return self.parse_power()

    def parse_power(self) -> A.Expr:
        start = self.current
        node = self.parse_postfix()
        if self.check_op("**"):
            self.advance()
            right = self.parse_unary()
            node = self._finish(A.BinOp(left=node, op="**", right=right), start)
        return node

    def parse_postfix(self) -> A.Expr:
        start = self.current
        node = self.parse_atom()
        while True:
            if self.check_op("("):
                if (
                    isinstance(node, A.Name)
                    and normalize_word(node.id) == normalize_word("كرر")
                    and self._is_contextual(self.peek(1), "من", "إلي")
                ):
                    node = self._parse_range_call(node, start)
                else:
                    args, keywords = self.parse_call_arguments()
                    node = self._finish(A.Call(func=node, args=args, keywords=keywords), start)
            elif self.check_op("["):
                node = self._parse_subscript(node, start)
            elif self.check_op("."):
                self.advance()
                attr_tok = self.current
                if attr_tok.kind not in (NAME, KEYWORD):
                    self._error("متوقع اسم خاصية بعد '.'", tok=attr_tok, code=AR_EXPECTED_TOKEN)
                self.advance()
                node = self._finish(A.Attribute(value=node, attr=attr_tok.text), start)
            else:
                break
        return node

    def _parse_range_call(self, func: A.Name, start: Token) -> A.Call:
        """كرر(من 1 إلي 10 [بخطوة 2])  →  كرر(1, 10[, 2])."""
        self.expect_op("(")
        if self._is_contextual(self.current, "من"):
            self.advance()
            args: list[A.Expr] = [self.parse_expr()]
        elif self._is_contextual(self.current, "إلي"):
            zero = A.Literal(kind="int", value=0, raw="0", span=Span.from_token(start))
            args = [zero]
        else:
            self._error("متوقع 'من' أو 'إلي' داخل صياغة كرر", tok=self.current)
        if not self._is_contextual(self.current, "إلي"):
            self._error("متوقع 'إلي' في صياغة كرر", tok=self.current, code=AR_EXPECTED_TOKEN)
        self.advance()
        args.append(self.parse_expr())
        if self._is_contextual(self.current, "بخطوة"):
            self.advance()
            args.append(self.parse_expr())
        self.expect_op(")", "متوقع ')' لإغلاق كرر")
        return self._finish(A.Call(func=func, args=args, keywords=[]), start)

    def _at_comp_for(self) -> bool:
        if self.check_kw("for"):
            return True
        return (
            self.check_kw("async")
            and self.peek(1).kind == KEYWORD
            and self.peek(1).canonical == "for"
        )

    def parse_call_arguments(self) -> tuple[list[A.Expr], list[A.KeywordArg]]:
        self.expect_op("(")
        args: list[A.Expr] = []
        keywords: list[A.KeywordArg] = []
        seen_kw = set()
        while not self.check_op(")"):
            kstart = self.current
            if self.match_op("**"):
                value = self.parse_expr()
                keywords.append(self._finish(A.KeywordArg(name=None, value=value), kstart))
            elif self.match_op("*"):
                value = self.parse_expr()
                args.append(self._finish(A.Starred(value=value), kstart))
            elif (
                self.current.kind in (NAME, KEYWORD)
                and self.peek(1).kind == OP
                and self.peek(1).canonical == "="
            ):
                name_tok = self.advance()
                self.advance()  # '='
                name = name_tok.text
                if normalize_word(name) in seen_kw:
                    self._error(f"وسيط مكرر بالاسم '{name}'", tok=name_tok, code=AR_DUPLICATE_KEYWORD_ARG)
                seen_kw.add(normalize_word(name))
                value = self.parse_expr()
                keywords.append(self._finish(A.KeywordArg(name=name, value=value), kstart))
            else:
                expr = self.parse_expr()
                if self._at_comp_for() and not args and not keywords:
                    gens = self.parse_comp_clauses()
                    expr = self._finish(A.GeneratorExp(elt=expr, generators=gens), kstart)
                args.append(expr)
            if not self.match_op(","):
                break
        self.expect_op(")", "متوقع ')' لإغلاق وسائط الاستدعاء")
        return args, keywords

    def _parse_subscript(self, node: A.Expr, start: Token) -> A.Subscript:
        self.expect_op("[")
        items = [self._parse_subscript_item()]
        if self.match_op(","):
            if not self.check_op("]"):
                items.append(self._parse_subscript_item())
                while self.match_op(","):
                    if self.check_op("]"):
                        break
                    items.append(self._parse_subscript_item())
        self.expect_op("]", "متوقع ']' لإغلاق الفهرسة")
        if items and isinstance(items[0], A.Slice) or len(items) > 1:
            if len(items) == 1:
                slice_node = items[0]
            else:
                slice_node = self._finish(A.Tuple(elts=items), start)
        else:
            slice_node = items[0]
        return self._finish(A.Subscript(value=node, slice=slice_node), start)

    def _parse_subscript_item(self) -> A.Expr:
        start = self.current
        lower = None
        if not self.check_op(":"):
            first = self.parse_expr()
            if not self.check_op(":"):
                return first
            lower = first
        self.expect_op(":")
        upper = None
        if not self.check_op(":", "]", ","):
            upper = self.parse_expr()
        step = None
        if self.match_op(":"):
            if not self.check_op("]", ","):
                step = self.parse_expr()
        return self._finish(A.Slice(lower=lower, upper=upper, step=step), start)

    def parse_comp_clauses(self) -> list[A.Comprehension]:
        gens: list[A.Comprehension] = []
        while self.check_kw("for") or (
            self.check_kw("async")
            and self.peek(1).kind == KEYWORD
            and self.peek(1).canonical == "for"
        ):
            start = self.current
            is_async = False
            if self.check_kw("async"):
                self.advance()
                is_async = True
            self.expect_kw("for")
            target = self.parse_for_target_list()
            self.expect_kw("in", "متوقع 'في' في التعبير الفهمي")
            iter_expr = self.parse_or()
            ifs: list[A.Expr] = []
            while self.check_kw("if"):
                self.advance()
                ifs.append(self.parse_or())
            gens.append(
                self._finish(
                    A.Comprehension(target=target, iter=iter_expr, ifs=ifs, is_async=is_async),
                    start,
                )
            )
        return gens

    def parse_atom(self) -> A.Expr:
        tok = self.current
        start = tok

        if tok.kind == NUMBER:
            self.advance()
            text = tok.text
            lower = text.lower()
            is_float = not lower.startswith(("0x", "0b", "0o")) and ("." in text or "e" in lower)
            value = None
            try:
                cleaned = text.replace("_", "")
                value = float(cleaned) if is_float else int(cleaned, 0)
            except ValueError:
                value = None
            return self._finish(A.Literal(kind="float" if is_float else "int", value=value, raw=text), start)

        if tok.kind == STRING:
            raws: list[str] = []
            is_f = False
            while self.current.kind == STRING:
                part = self.advance()
                raws.append(part.text)
                low = part.text.lower()
                if "f" in low.split(part.text[-1] if part.text else "''", 1)[0]:
                    is_f = True
            raw = " ".join(raws)
            return self._finish(A.Literal(kind="str", value=None, raw=raw, is_fstring=is_f), start)

        if tok.kind == NAME:
            self.advance()
            return self._finish(A.Name(id=tok.text), start)

        if tok.kind == KEYWORD:
            c = tok.canonical
            if c == "None":
                self.advance()
                return self._finish(A.Literal(kind="none", value=None, raw=tok.text), start)
            if c == "True":
                self.advance()
                return self._finish(A.Literal(kind="bool", value=True, raw=tok.text), start)
            if c == "False":
                self.advance()
                return self._finish(A.Literal(kind="bool", value=False, raw=tok.text), start)
            if c in ("self", "super"):
                self.advance()
                return self._finish(A.Name(id=c), start)
            if c == "lambda":
                return self.parse_lambda(start)
            if c == "yield":
                self.advance()
                is_from = False
                if self._is_contextual(self.current, "من"):
                    self.advance()
                    is_from = True
                    value = self.parse_testlist()
                elif self._can_start_expr(self.current):
                    value = self.parse_testlist()
                else:
                    value = None
                return self._finish(A.Yield(value=value, is_from=is_from), start)
            self._error(f"متوقع تعبير ولكن وجدت '{tok.text}'", tok=tok, code=AR_EXPECTED_EXPRESSION)

        if tok.kind == OP:
            if tok.canonical == "(":
                return self._parse_paren()
            if tok.canonical == "[":
                return self._parse_list_display()
            if tok.canonical == "{":
                return self._parse_brace_display()
            if tok.canonical == "...":
                self.advance()
                return self._finish(A.Literal(kind="ellipsis", value=..., raw="..."), start)

        self._error(f"متوقع تعبير ولكن وجدت '{self._describe(tok)}'", tok=tok, code=AR_EXPECTED_EXPRESSION)

    def parse_lambda(self, start: Token) -> A.Lambda:
        self.expect_kw("lambda")
        params: list[A.Param] = []
        if self.check_op("("):
            params = self.parse_params()
        elif not self.check_op(":"):
            params = self._parse_lambda_params()
        self.expect_op(":", "متوقع ':' بعد معاملات الدالة المجهولة", code=AR_EXPECTED_COLON)
        body = self.parse_expr()
        return self._finish(A.Lambda(params=params, body=body), start)

    def _parse_lambda_params(self) -> list[A.Param]:
        params: list[A.Param] = []
        kwonly_mode = False
        seen_default = False
        while True:
            pstart = self.current
            if self.match_op("*"):
                if self.check_op(","):
                    self.advance()
                    kwonly_mode = True
                    if self.check_op(":"):
                        break
                    continue
                if self.check_op(":"):
                    kwonly_mode = True
                    break
                name = self._expect_param_name()
                params.append(self._finish(A.Param(name=name, kind="vararg"), pstart))
                kwonly_mode = True
            elif self.match_op("**"):
                name = self._expect_param_name()
                params.append(self._finish(A.Param(name=name, kind="kwarg"), pstart))
            else:
                name = self._expect_param_name()
                default = self.parse_expr() if self.match_op("=") else None
                kind = "kwonly" if kwonly_mode else "arg"
                if kind == "arg":
                    if default is not None:
                        seen_default = True
                    elif seen_default:
                        self._error(
                            "معامل بدون قيمة افتراضية لا يمكن أن يأتي بعد معامل له قيمة افتراضية",
                            tok=pstart,
                            code=AR_SYNTAX,
                        )
                params.append(
                    self._finish(A.Param(name=name, default=default, kind=kind), pstart)
                )
            if self.match_op(","):
                if self.check_op(":"):
                    break
                continue
            break
        return params

    def _parse_paren(self) -> A.Expr:
        start = self.current
        self.expect_op("(")
        if self.match_op(")"):
            return self._finish(A.Tuple(elts=[]), start)
        first = self.parse_star_expr()
        if self._at_comp_for():
            gens = self.parse_comp_clauses()
            self.expect_op(")", "متوقع ')' لإغلاق التعبير الفهمي")
            return self._finish(A.GeneratorExp(elt=first, generators=gens), start)
        if self.match_op(","):
            elts = [first]
            while not self.check_op(")"):
                if not self._can_start_expr(self.current):
                    break
                elts.append(self.parse_star_expr())
                if not self.match_op(","):
                    break
            self.expect_op(")", "متوقع ')' لإغلاق الصف")
            return self._finish(A.Tuple(elts=elts), start)
        self.expect_op(")", "متوقع ')'")
        return first

    def _parse_list_display(self) -> A.Expr:
        start = self.current
        self.expect_op("[")
        if self.match_op("]"):
            return self._finish(A.List(elts=[]), start)
        first = self.parse_star_expr()
        if self._at_comp_for() and not isinstance(first, A.Starred):
            gens = self.parse_comp_clauses()
            self.expect_op("]", "متوقع ']' لإغلاق التعبير الفهمي")
            return self._finish(A.ListComp(elt=first, generators=gens), start)
        elts = [first]
        while self.match_op(","):
            if self.check_op("]"):
                break
            elts.append(self.parse_star_expr())
        self.expect_op("]", "متوقع ']' لإغلاق القائمة")
        return self._finish(A.List(elts=elts), start)

    def _parse_brace_display(self) -> A.Expr:
        start = self.current
        self.expect_op("{")
        if self.match_op("}"):
            return self._finish(A.Dict(keys=[], values=[]), start)

        if self.check_op("**"):
            self.advance()
            keys: list[A.Expr | None] = [None]
            values: list[A.Expr] = [self.parse_expr()]
            is_dict = True
            set_elts: list[A.Expr] = []
        else:
            first = self.parse_star_expr()
            if isinstance(first, A.Starred):
                set_elts = [first]
                is_dict = False
                keys, values = [], []
            elif self.check_op(":"):
                self.advance()
                value = self.parse_expr()
                if self._at_comp_for():
                    gens = self.parse_comp_clauses()
                    self.expect_op("}", "متوقع '}' لإغلاق التعبير الفهمي")
                    return self._finish(A.DictComp(key=first, value=value, generators=gens), start)
                keys, values = [first], [value]
                is_dict = True
                set_elts = []
            else:
                if self._at_comp_for():
                    gens = self.parse_comp_clauses()
                    self.expect_op("}", "متوقع '}' لإغلاق التعبير الفهمي")
                    return self._finish(A.SetComp(elt=first, generators=gens), start)
                set_elts = [first]
                is_dict = False
                keys, values = [], []

        if is_dict:
            while self.match_op(","):
                if self.check_op("}"):
                    break
                if self.match_op("**"):
                    keys.append(None)
                    values.append(self.parse_expr())
                    continue
                key = self.parse_expr()
                self.expect_op(":", "متوقع ':' بين المفتاح والقيمة")
                val = self.parse_expr()
                keys.append(key)
                values.append(val)
            self.expect_op("}", "متوقع '}' لإغلاق القاموس")
            return self._finish(A.Dict(keys=keys, values=values), start)

        while self.match_op(","):
            if self.check_op("}"):
                break
            set_elts.append(self.parse_star_expr())
        self.expect_op("}", "متوقع '}' لإغلاق المجموعة")
        return self._finish(A.Set(elts=set_elts), start)

    # ------------------------------------------------------------------
    # أهداف الإسناد / الحلقات
    # ------------------------------------------------------------------
    def parse_for_target_list(self) -> A.Expr:
        start = self.current
        first = self.parse_target_item()
        if self.match_op(","):
            elts = [first]
            while not self.check_kw("in") and self._can_start_expr(self.current):
                elts.append(self.parse_target_item())
                if not self.match_op(","):
                    break
            return self._finish(A.Tuple(elts=elts), start)
        return first

    def parse_target_item(self) -> A.Expr:
        start = self.current
        if self.match_op("*"):
            value = self.parse_target_item()
            return self._finish(A.Starred(value=value), start)
        if self.check_op("("):
            self.advance()
            if self.match_op(")"):
                return self._finish(A.Tuple(elts=[]), start)
            first = self.parse_target_item()
            if self.match_op(","):
                elts = [first]
                while not self.check_op(")") and self._can_start_expr(self.current):
                    elts.append(self.parse_target_item())
                    if not self.match_op(","):
                        break
                self.expect_op(")")
                return self._finish(A.Tuple(elts=elts), start)
            self.expect_op(")")
            return first
        if self.check_op("["):
            self.advance()
            elts: list[A.Expr] = []
            if not self.check_op("]"):
                elts.append(self.parse_target_item())
                while self.match_op(","):
                    if self.check_op("]"):
                        break
                    elts.append(self.parse_target_item())
            self.expect_op("]")
            return self._finish(A.List(elts=elts), start)
        node = self.parse_postfix()
        if not isinstance(node, (A.Name, A.Attribute, A.Subscript)):
            self._error("هدف إسناد غير صالح", tok=start, code=AR_INVALID_TARGET)
        return node


def parse(tokens: list[Token], filename: str = "") -> A.Module:
    return Parser(tokens, filename).parse_module()


def parse_source(source: str, filename: str = "") -> A.Module:
    return parse(tokenize(source, filename), filename)
