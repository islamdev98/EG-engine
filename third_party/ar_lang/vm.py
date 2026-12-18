# -*- coding: utf-8 -*-
"""آلة ar الافتراضية ذات المكدس.

الـ VM تنفذ bytecode الخاص باللغة، وتستخدم فقط الدوال العربية الموجودة في
``runtime`` كجسر مؤقت للمكتبة القياسية وواجهات النظام.
"""

from __future__ import annotations

import builtins
import importlib
import operator
from dataclasses import dataclass, field
from typing import Any

from . import runtime
from .bytecode import Code, Instruction


class ArRuntimeError(RuntimeError):
    def __init__(
        self,
        message: str,
        *,
        filename: str = "",
        instruction: Instruction | None = None,
        frames: list[str] | None = None,
        original: BaseException | None = None,
    ):
        self.filename = filename
        self.instruction = instruction
        self.frames = frames or []
        self.original = original
        where = ""
        if filename and instruction is not None and getattr(instruction, "line", 0):
            where = (
                f"{filename}: السطر {instruction.line}، العمود {instruction.col}: "
            )
        elif instruction is not None and getattr(instruction, "line", 0):
            where = f"السطر {instruction.line}، العمود {instruction.col}: "
        trace = "\n".join(f"  في {name}" for name in reversed(self.frames))
        text = where + message
        if trace:
            text += "\nتتبّع التنفيذ:\n" + trace
        super().__init__(text)


class _Return:
    __slots__ = ("value",)

    def __init__(self, value: Any):
        self.value = value


class _Yield:
    __slots__ = ("value",)

    def __init__(self, value: Any):
        self.value = value


@dataclass
class Block:
    kind: str  # "except" | "finally_guard" | "finally_body" | "with"
    handler: int = 0
    depth: int = 0
    resume: int = 0
    exit_fn: Any = None
    pending: Any = None


@dataclass
class Frame:
    code: Code
    globals: dict[str, Any]
    parent: "Frame | None" = None
    locals: dict[str, Any] = field(default_factory=dict)
    stack: list[Any] = field(default_factory=list)
    ip: int = 0
    blocks: list[Block] = field(default_factory=list)
    exc_wrappers: dict[int, ArRuntimeError] = field(default_factory=dict)
    is_class: bool = False

    def get(self, name: str) -> Any:
        frame: Frame | None = self
        first = True
        while frame is not None:
            # نطاق الصنف لا يُرى من الدوال المعرّفة داخله (كما في Python).
            if first or not frame.is_class:
                if name in frame.locals:
                    return frame.locals[name]
            first = False
            frame = frame.parent
        if name in self.globals:
            return self.globals[name]
        raise NameError(f"الاسم '{name}' غير معرّف")

    def delete(self, name: str) -> None:
        frame: Frame | None = self
        first = True
        while frame is not None:
            if (first or not frame.is_class) and name in frame.locals:
                del frame.locals[name]
                return
            first = False
            frame = frame.parent
        raise NameError(f"الاسم '{name}' غير معرّف")


@dataclass
class ArFunction:
    code: Code
    closure: Frame
    defaults: list[Any] = field(default_factory=list)
    vm: "VM | None" = None

    @property
    def __name__(self) -> str:
        return self.code.name

    def __get__(self, instance, owner):
        if instance is None:
            return self
        return BoundArFunction(self, instance)

    def __call__(self, *args, **kwargs):
        if self.vm is None:
            raise RuntimeError("دالة VM بلا آلة تنفيذ")
        return self.vm.invoke(self, list(args), dict(kwargs))


@dataclass
class BoundArFunction:
    function: ArFunction
    instance: Any

    @property
    def __name__(self) -> str:
        return self.function.code.name

    def __call__(self, *args, **kwargs):
        if self.function.vm is None:
            raise RuntimeError("دالة VM بلا آلة تنفيذ")
        return self.function.vm.invoke(
            self.function, [self.instance, *args], dict(kwargs)
        )


_BIN = {
    "+": operator.add,
    "-": operator.sub,
    "*": operator.mul,
    "/": operator.truediv,
    "//": operator.floordiv,
    "%": operator.mod,
    "**": operator.pow,
    "&": operator.and_,
    "|": operator.or_,
    "^": operator.xor,
    "<<": operator.lshift,
    ">>": operator.rshift,
}
_AUG = {
    "+": operator.iadd,
    "-": operator.isub,
    "*": operator.imul,
    "/": operator.itruediv,
    "//": operator.ifloordiv,
    "%": operator.imod,
    "**": operator.ipow,
    "&": operator.iand,
    "|": operator.ior,
    "^": operator.ixor,
    "<<": operator.ilshift,
    ">>": operator.irshift,
}
_CMP = {
    "==": operator.eq,
    "!=": operator.ne,
    "<": operator.lt,
    "<=": operator.le,
    ">": operator.gt,
    ">=": operator.ge,
    "in": lambda a, b: a in b,
    "not in": lambda a, b: a not in b,
    "is": operator.is_,
    "is not": operator.is_not,
}
_UNARY = {
    "+": operator.pos,
    "-": operator.neg,
    "~": operator.invert,
    "not": operator.not_,
}


class VM:
    def __init__(self, *, filename: str = ""):
        self.filename = filename
        self.frames: list[Frame] = []
        self.globals: dict[str, Any] = dict(vars(builtins))
        self.globals.update(
            {name: getattr(runtime, name) for name in runtime.__all__}
        )
        self.globals["__builtins__"] = builtins.__dict__
        self.globals["__name__"] = "__main__"
        self.globals["__file__"] = filename

    # ------------------------------------------------------------------
    # الدخول والاستدعاء
    # ------------------------------------------------------------------
    def run(self, code: Code, namespace: dict[str, Any] | None = None) -> dict[str, Any]:
        if namespace:
            self.globals.update(namespace)
        self.execute(Frame(code=code, globals=self.globals, locals=self.globals))
        return self.globals

    def invoke(
        self,
        func: Any,
        args: list[Any],
        kwargs: dict[str, Any],
        caller: Frame | None = None,
        instruction: Instruction | None = None,
    ) -> Any:
        if caller is None and self.frames:
            caller = self.frames[-1]
        if instruction is None:
            instruction = Instruction("CALL", None, 0, 0)
        return self.call(func, args, kwargs, caller, instruction)

    def _bind(self, func: ArFunction, args: list[Any], kwargs: dict[str, Any]) -> dict[str, Any]:
        code = func.code
        params = list(code.params)
        kinds = list(code.param_kinds) or ["arg"] * len(params)
        if len(kinds) != len(params):
            kinds = ["arg"] * len(params)
        if len(code.default_flags) == len(params):
            flags = list(code.default_flags)
        else:
            defaults_count = min(len(params), len(func.defaults))
            flags = [False] * (len(params) - defaults_count) + [True] * defaults_count
        defaults_by_index: dict[int, Any] = {}
        di = 0
        for i, flag in enumerate(flags):
            if flag and di < len(func.defaults):
                defaults_by_index[i] = func.defaults[di]
                di += 1

        local_vars: dict[str, Any] = {}
        args = list(args)
        kwargs = dict(kwargs)
        arg_index = 0
        vararg_index: int | None = None
        kwarg_index: int | None = None

        for i, kind in enumerate(kinds):
            name = params[i]
            if kind in ("arg", "posonly"):
                if arg_index < len(args):
                    local_vars[name] = args[arg_index]
                    arg_index += 1
                    if kind == "arg" and name in kwargs:
                        raise TypeError(
                            f"قيمة مكررة للمعامل '{name}' في الدالة '{code.name}'"
                        )
                elif kind == "arg" and name in kwargs:
                    local_vars[name] = kwargs.pop(name)
                elif i in defaults_by_index:
                    local_vars[name] = defaults_by_index[i]
                else:
                    raise TypeError(f"المعامل '{name}' مطلوب للدالة '{code.name}'")
            elif kind == "vararg":
                vararg_index = i
            elif kind == "kwarg":
                kwarg_index = i

        if vararg_index is not None:
            local_vars[params[vararg_index]] = tuple(args[arg_index:])
            arg_index = len(args)
        elif arg_index < len(args):
            raise TypeError(f"عدد معاملات زائد للدالة '{code.name}'")

        for i, kind in enumerate(kinds):
            if kind == "kwonly":
                name = params[i]
                if name in kwargs:
                    local_vars[name] = kwargs.pop(name)
                elif i in defaults_by_index:
                    local_vars[name] = defaults_by_index[i]
                else:
                    raise TypeError(f"المعامل '{name}' مطلوب للدالة '{code.name}'")

        if kwarg_index is not None:
            local_vars[params[kwarg_index]] = kwargs
        elif kwargs:
            raise TypeError(
                f"معامل غير معروف للدالة '{code.name}': {next(iter(kwargs))}"
            )
        return local_vars

    def call(
        self,
        func: Any,
        args: list[Any],
        kwargs: dict[str, Any],
        caller: Frame | None,
        instruction: Instruction | None,
    ) -> Any:
        if isinstance(func, BoundArFunction):
            return self.call(
                func.function, [func.instance, *args], kwargs, caller, instruction
            )
        if isinstance(func, ArFunction):
            local_vars = self._bind(func, args, kwargs)
            frame = Frame(
                code=func.code,
                globals=self.globals,
                parent=func.closure,
                locals=local_vars,
            )
            return self.execute(frame)
        return func(*args, **kwargs)

    # ------------------------------------------------------------------
    # التنفيذ
    # ------------------------------------------------------------------
    def execute(self, frame: Frame) -> Any:
        self.frames.append(frame)
        try:
            while frame.ip < len(frame.code.instructions):
                ins = frame.code.instructions[frame.ip]
                frame.ip += 1
                try:
                    result = self._step(frame, ins)
                    if isinstance(result, _Return):
                        value = result.value
                        if self._unwind_return(frame, value):
                            continue
                        return value
                    if isinstance(result, _Yield):
                        raise RuntimeError("COMP_YIELD خارج تعبير مولّد")
                except Exception as exc:  # noqa: BLE001
                    current: BaseException = exc
                    if not isinstance(current, ArRuntimeError):
                        current = self._wrap(current, frame, ins)
                    while True:
                        handled, current = self._dispatch(frame, current)
                        if handled:
                            break
                        if isinstance(current, ArRuntimeError):
                            raise current
                        raise self._wrap(current, frame, ins) from current
                    continue
            return None
        finally:
            self.frames.pop()

    def _execute_gen(self, frame: Frame):
        """يشغّل إطار تعبير مولّد كسولًا مع إيقاف الإطار بين كل عنصر."""
        while frame.ip < len(frame.code.instructions):
            self.frames.append(frame)
            yielded = False
            yielded_value: Any = None
            try:
                while frame.ip < len(frame.code.instructions):
                    ins = frame.code.instructions[frame.ip]
                    frame.ip += 1
                    try:
                        result = self._step(frame, ins)
                        if isinstance(result, _Yield):
                            yielded = True
                            yielded_value = result.value
                            break
                        if isinstance(result, _Return):
                            return result.value
                    except Exception as exc:  # noqa: BLE001
                        current: BaseException = exc
                        if not isinstance(current, ArRuntimeError):
                            current = self._wrap(current, frame, ins)
                        while True:
                            handled, current = self._dispatch(frame, current)
                            if handled:
                                break
                            if isinstance(current, ArRuntimeError):
                                raise current
                            raise self._wrap(current, frame, ins) from current
                        continue
                else:
                    return None
            finally:
                self.frames.pop()
            if yielded:
                yield yielded_value

    def _wrap(
        self, exc: BaseException, frame: Frame, ins: Instruction
    ) -> ArRuntimeError:
        if isinstance(exc, ArRuntimeError):
            return exc
        frames = [f.code.name for f in self.frames]
        message = str(exc) or type(exc).__name__
        return ArRuntimeError(
            message,
            filename=self.filename,
            instruction=ins,
            frames=frames,
            original=exc,
        )

    @staticmethod
    def _match_exception(exc: BaseException) -> BaseException:
        if isinstance(exc, ArRuntimeError) and exc.original is not None:
            return exc.original
        return exc

    def _dispatch(
        self, frame: Frame, exc: BaseException
    ) -> tuple[bool, BaseException]:
        while frame.blocks:
            block = frame.blocks[-1]
            if block.kind == "except":
                frame.blocks.pop()
                del frame.stack[block.depth:]
                match = self._match_exception(exc)
                if match is not exc:
                    frame.exc_wrappers[id(match)] = exc
                frame.stack.append(match)
                frame.ip = block.handler
                return True, exc
            if block.kind == "with":
                frame.blocks.pop()
                del frame.stack[block.depth:]
                match = self._match_exception(exc)
                try:
                    suppressed = block.exit_fn(
                        type(match), match, getattr(match, "__traceback__", None)
                    )
                except Exception as new_exc:  # noqa: BLE001
                    exc = new_exc
                    continue
                if suppressed:
                    frame.ip = block.resume
                    return True, exc
                continue
            if block.kind == "finally_guard":
                frame.blocks.pop()
                del frame.stack[block.depth:]
                frame.blocks.append(
                    Block(
                        kind="finally_body",
                        depth=len(frame.stack),
                        pending=exc,
                    )
                )
                frame.ip = block.handler
                return True, exc
            if block.kind == "finally_body":
                # استثناء جديد داخل جسم أخير يلغي الاستثناء/الإرجاع المعلّق.
                frame.blocks.pop()
                del frame.stack[block.depth:]
                continue
        return False, exc

    def _unwind_return(self, frame: Frame, value: Any) -> bool:
        """يعالج return عبر كتل with/finally. يرجع True لو انتقل التنفيذ لـ finally."""
        while frame.blocks:
            block = frame.blocks[-1]
            if block.kind in ("except", "finally_body"):
                # return داخل جسم أخير يتجاهل أي استثناء معلّق.
                frame.blocks.pop()
                del frame.stack[block.depth:]
                continue
            if block.kind == "with":
                frame.blocks.pop()
                del frame.stack[block.depth:]
                block.exit_fn(None, None, None)
                continue
            if block.kind == "finally_guard":
                frame.blocks.pop()
                del frame.stack[block.depth:]
                frame.blocks.append(
                    Block(
                        kind="finally_body",
                        depth=len(frame.stack),
                        pending=("return", value),
                    )
                )
                frame.ip = block.handler
                return True
        return False

    @staticmethod
    def _frame_scope(frame: Frame) -> dict[str, Any]:
        scope = dict(frame.globals)
        chain: list[Frame] = []
        current: Frame | None = frame
        while current is not None:
            chain.append(current)
            current = current.parent
        for item in reversed(chain):
            if item.is_class and item is not frame:
                continue
            scope.update(item.locals)
        return scope

    def _step(self, frame: Frame, ins: Instruction) -> Any:
        op = ins.op
        s = frame.stack
        if op == "CONST":
            s.append(ins.arg)
        elif op == "POP":
            s.pop()
        elif op == "DUP":
            s.append(s[-1])
        elif op == "SWAP":
            s[-1], s[-2] = s[-2], s[-1]
        elif op == "DUP2":
            if len(s) < 2:
                raise RuntimeError("DUP2 يحتاج قيمتين على المكدس")
            s.extend(s[-2:])
        elif op == "ROT3":
            if len(s) < 3:
                raise RuntimeError("ROT3 يحتاج ثلاث قيم على المكدس")
            a, b, c = s[-3], s[-2], s[-1]
            s[-3], s[-2], s[-1] = c, a, b
        elif op == "LOAD":
            s.append(frame.get(ins.arg))
        elif op == "STORE":
            frame.locals[ins.arg] = s.pop()
        elif op == "DELETE":
            frame.delete(ins.arg)
        elif op == "GET_ATTR":
            s.append(getattr(s.pop(), ins.arg))
        elif op == "SET_ATTR":
            obj = s.pop()
            value = s.pop()
            setattr(obj, ins.arg, value)
        elif op == "DELETE_ATTR":
            delattr(s.pop(), ins.arg)
        elif op == "GET_ITEM":
            key = s.pop()
            obj = s.pop()
            s.append(obj[key])
        elif op == "SET_ITEM":
            key = s.pop()
            obj = s.pop()
            value = s.pop()
            obj[key] = value
        elif op == "DELETE_ITEM":
            key = s.pop()
            obj = s.pop()
            del obj[key]
        elif op == "SLICE":
            step, upper, lower = s.pop(), s.pop(), s.pop()
            s.append(slice(lower, upper, step))
        elif op == "BUILD_LIST":
            values = s[-ins.arg :] if ins.arg else []
            if ins.arg:
                del s[len(s) - ins.arg :]
            s.append(values)
        elif op == "BUILD_TUPLE":
            values = s[-ins.arg :] if ins.arg else []
            if ins.arg:
                del s[len(s) - ins.arg :]
            s.append(tuple(values))
        elif op == "BUILD_SET":
            values = s[-ins.arg :] if ins.arg else []
            if ins.arg:
                del s[len(s) - ins.arg :]
            s.append(set(values))
        elif op == "BUILD_DICT":
            values = s[-2 * ins.arg :] if ins.arg else []
            if ins.arg:
                del s[len(s) - 2 * ins.arg :]
            s.append(dict(zip(values[::2], values[1::2])))
        elif op == "LIST_APPEND_TOP":
            value = s.pop()
            s[-1].append(value)
        elif op == "LIST_EXTEND_TOP":
            iterable = s.pop()
            s[-1].extend(iterable)
        elif op == "SET_ADD_TOP":
            value = s.pop()
            s[-1].add(value)
        elif op == "SET_UPDATE_TOP":
            iterable = s.pop()
            s[-1].update(iterable)
        elif op == "LIST_TO_TUPLE":
            s[-1] = tuple(s[-1])
        elif op == "DICT_SET_TOP":
            value = s.pop()
            key = s.pop()
            s[-1][key] = value
        elif op == "DICT_UPDATE_TOP":
            other = s.pop()
            s[-1].update(other)
        elif op == "UNPACK":
            values = list(s.pop())
            if len(values) != ins.arg:
                raise ValueError(
                    f"متوقع {ins.arg} قيمة عند التفكيك، وجدت {len(values)}"
                )
            s.extend(values)
        elif op == "UNPACK_EX":
            before, after = ins.arg
            values = list(s.pop())
            if len(values) < before + after:
                raise ValueError(
                    f"متوقع على الأقل {before + after} قيمة عند التفكيك، وجدت {len(values)}"
                )
            out = values[:before]
            middle = values[before : len(values) - after if after else None]
            out.append(middle)
            if after:
                out.extend(values[-after:])
            s.extend(out)
        elif op == "BINARY":
            b, a = s.pop(), s.pop()
            s.append(_BIN[ins.arg](a, b))
        elif op == "AUG_BINARY":
            b, a = s.pop(), s.pop()
            s.append(_AUG[ins.arg](a, b))
        elif op == "UNARY":
            a = s.pop()
            s.append(_UNARY[ins.arg](a))
        elif op == "COMPARE":
            b, a = s.pop(), s.pop()
            s.append(_CMP[ins.arg](a, b))
        elif op == "COMPARE_KEEP":
            b, a = s.pop(), s.pop()
            s.append(b)
            s.append(_CMP[ins.arg](a, b))
        elif op == "JUMP":
            frame.ip = ins.arg
        elif op == "JUMP_IF_FALSE":
            if not s.pop():
                frame.ip = ins.arg
        elif op == "JUMP_IF_TRUE":
            if s.pop():
                frame.ip = ins.arg
        elif op == "JUMP_IF_FALSE_KEEP":
            if not s[-1]:
                frame.ip = ins.arg
        elif op == "JUMP_IF_TRUE_KEEP":
            if s[-1]:
                frame.ip = ins.arg
        elif op == "ITER":
            s.append(iter(s.pop()))
        elif op == "FOR_ITER":
            iterator = s[-1]
            try:
                s.append(next(iterator))
            except StopIteration:
                s.pop()
                frame.ip = ins.arg
        elif op == "CALL":
            arg = ins.arg
            if (
                isinstance(arg, (tuple, list))
                and len(arg) == 2
                and isinstance(arg[0], (tuple, list))
                and isinstance(arg[1], (tuple, list))
            ):
                pos_flags = list(arg[0])
                kw_names = list(arg[1])
            else:
                count, names = arg
                pos_flags = [False] * count
                kw_names = list(names)
            kw_values = [s.pop() for _ in kw_names][::-1]
            raw_pos = [s.pop() for _ in pos_flags][::-1]
            func = s.pop()
            args_list: list[Any] = []
            for flag, value in zip(pos_flags, raw_pos):
                if flag:
                    args_list.extend(value)
                else:
                    args_list.append(value)
            kwargs: dict[str, Any] = {}
            for name, value in zip(kw_names, kw_values):
                if name is None:
                    for key, item in dict(value).items():
                        if key in kwargs:
                            raise TypeError(
                                f"قيمة مكررة للمعامل بالاسم '{key}'"
                            )
                        kwargs[key] = item
                else:
                    if name in kwargs:
                        raise TypeError(
                            f"قيمة مكررة للمعامل بالاسم '{name}'"
                        )
                    kwargs[name] = value
            s.append(self.call(func, args_list, kwargs, frame, ins))
        elif op == "MAKE_FUNCTION":
            code = ins.arg
            if code.default_flags:
                count = sum(1 for flag in code.default_flags if flag)
            else:
                count = code.defaults
            defaults = [s.pop() for _ in range(count)][::-1]
            s.append(ArFunction(code, frame, defaults, self))
        elif op == "MAKE_CLASS":
            name, body, count = ins.arg
            bases = (
                tuple([s.pop() for _ in range(count)][::-1]) or (object,)
            )
            class_frame = Frame(
                code=body,
                globals=self.globals,
                parent=frame,
                locals={},
                is_class=True,
            )
            self.execute(class_frame)
            s.append(type(name, bases, class_frame.locals))
        elif op == "IMPORT":
            module, target = ins.arg
            frame.locals[target] = importlib.import_module(module)
        elif op == "IMPORT_FROM":
            module, name, target = ins.arg
            mod = importlib.import_module(module)
            if name == "*":
                names = getattr(mod, "__all__", None)
                if names is None:
                    names = [n for n in dir(mod) if not n.startswith("_")]
                for n in names:
                    frame.locals[n] = getattr(mod, n)
            else:
                frame.locals[target] = getattr(mod, name)
        elif op == "FSTRING":
            scope = self._frame_scope(frame)
            s.append(eval(ins.arg, scope))
        elif op == "RUN_COMP":
            kind, code = ins.arg
            iterable = s.pop()
            if kind == "set":
                init: Any = set()
            elif kind == "dict":
                init = {}
            else:
                init = []
            comp_frame = Frame(
                code=code,
                globals=self.globals,
                parent=frame,
                locals={"$result": init},
                stack=[iter(iterable)],
            )
            if kind == "gen":
                s.append(self._execute_gen(comp_frame))
            else:
                s.append(self.execute(comp_frame))
        elif op == "COMP_APPEND":
            value = s.pop()
            result = frame.locals["$result"]
            if isinstance(result, set):
                result.add(value)
            else:
                result.append(value)
        elif op == "COMP_YIELD":
            return _Yield(s.pop())
        elif op == "COMP_SETITEM":
            value = s.pop()
            key = s.pop()
            frame.locals["$result"][key] = value
        elif op == "SETUP_EXCEPT":
            frame.blocks.append(
                Block(kind="except", handler=ins.arg, depth=len(s))
            )
        elif op == "SETUP_FINALLY":
            frame.blocks.append(
                Block(kind="finally_guard", handler=ins.arg, depth=len(s))
            )
        elif op == "ENTER_FINALLY":
            frame.blocks.append(Block(kind="finally_body", depth=len(s)))
        elif op == "POP_BLOCK":
            if not frame.blocks:
                raise RuntimeError("لا توجد كتلة لإنهائها")
            block = frame.blocks.pop()
            del s[block.depth :]
        elif op == "EXCEPT_MATCH":
            exc_type = s.pop()
            exc = s.pop()
            s.append(isinstance(exc, exc_type))
        elif op == "RERAISE":
            exc = s.pop()
            wrapper = frame.exc_wrappers.pop(id(exc), None)
            raise wrapper if wrapper is not None else exc
        elif op == "END_FINALLY":
            if not frame.blocks or frame.blocks[-1].kind != "finally_body":
                raise RuntimeError("END_FINALLY بدون جسم أخير")
            block = frame.blocks.pop()
            del s[block.depth :]
            pending = block.pending
            if pending is None:
                pass
            elif (
                isinstance(pending, tuple) and pending and pending[0] == "return"
            ):
                return _Return(pending[1])
            else:
                raise pending
        elif op == "WITH_ENTER":
            mgr = s.pop()
            enter = getattr(mgr, "__enter__")
            exit_fn = getattr(mgr, "__exit__")
            value = enter()
            frame.blocks.append(
                Block(
                    kind="with",
                    depth=len(s),
                    resume=ins.arg,
                    exit_fn=exit_fn,
                )
            )
            s.append(value)
        elif op == "WITH_EXIT":
            if not frame.blocks or frame.blocks[-1].kind != "with":
                raise RuntimeError("WITH_EXIT بدون كتلة with")
            block = frame.blocks.pop()
            del s[block.depth :]
            block.exit_fn(None, None, None)
        elif op == "RAISE_ASSERT":
            raise AssertionError(s.pop())
        elif op == "RAISE":
            if ins.arg is None:
                raise RuntimeError("لا يوجد استثناء نشط لإعادة رفعه")
            exc = s.pop()
            cause = s.pop() if ins.arg else None
            if isinstance(exc, type) and issubclass(exc, BaseException):
                exc = exc()
            if not isinstance(exc, BaseException):
                raise TypeError("يمكن رفع الاستثناءات فقط")
            if cause is not None:
                raise exc from cause
            raise exc
        elif op == "RETURN":
            return _Return(s.pop())
        else:
            raise RuntimeError(f"تعليمة غير معروفة: {op}")
        return None
