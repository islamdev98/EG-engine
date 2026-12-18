# -*- coding: utf-8 -*-
"""EG Engine script host (the Python half).

The C++ side (src/scripting/PythonScriptRuntime.cpp) embeds CPython, exposes the
built-in module ``_eg`` (scene access) and drives this module:

    begin(base_dir, attachments)  # Play pressed: load + start every script
    tick(dt)                      # every fixed 60 Hz step, before physics
    end()                         # Stop pressed

Scripts are ar-language (.ar) files compiled with ar_lang's pipeline
(source -> AST -> bytecode -> VM). Every object with a script gets its own VM,
so the same script on two objects keeps independent state.

Script API (Arabic names first, English aliases second):

    global  الكائن / this              the object the script is attached to
    hooks   عند_البدء() / on_start()          once, when Play starts
            عند_التحديث(د) / on_update(dt)    every fixed step (د = seconds)
    helpers ابحث(اسم) / find(name)            object by name, or None
            الكائنات() / objects()             every object
            الوقت() / elapsed()                seconds since Play started
            الفرق_الزمني() / delta()           length of the current step
            سجل(...) / log(...)                write to the editor console

    object  .الموضع / .position   .الدوران / .rotation   .الحجم / .scale
            .اللون / .color       .الاسم / .name         .موجود / .exists
    vector  .س .ص .ع / .x .y .z   .تعيين(س,ص,ع) / .set()   .ازاحة(..) / .translate()

Scene writes go to the *runtime copy* of the scene, so Stop restores the scene
exactly as it was edited.

Attribute names deliberately avoid the keys of ar_lang's ATTR_MAP (for example
عدد, ضع, تحديث, نسخ), which the compiler rewrites to Python method names.
"""

from __future__ import annotations

import gc
import os
import sys

import _eg  # built into the host executable (tests use tests/scripting/fake_eg.py)

from ar_lang import semantic as _semantic
from ar_lang.bytecode import compile_module
from ar_lang.frontend import analyze_source
from ar_lang.vm import ArFunction, VM

LOG_INFO = 0
LOG_WARN = 1
LOG_ERROR = 2

_KIND_POSITION = 0
_KIND_ROTATION = 1
_KIND_SCALE = 2
_KIND_COLOR = 3

# Names the host injects into every script. ar_lang's semantic pass reports
# unknown names as errors, so they are declared as known builtins.
_INJECTED_NAMES = frozenset({
    "الكائن", "this",
    "ابحث", "find",
    "الكائنات", "objects",
    "الوقت", "elapsed",
    "الفرق_الزمني", "delta",
    "سجل", "log",
})
_semantic.PYTHON_BUILTIN_NAMES.update(_INJECTED_NAMES)

_START_HOOKS = ("عند_البدء", "on_start")
_UPDATE_HOOKS = ("عند_التحديث", "on_update")


# ---------------------------------------------------------------------------
# Scene wrappers
# ---------------------------------------------------------------------------

def _triple(value):
    try:
        x, y, z = value
    except (TypeError, ValueError):
        raise TypeError("expected three numbers (x, y, z)") from None
    return float(x), float(y), float(z)


def _axis(index):
    def getter(self):
        return _eg.get_vec(self._oid, self._kind)[index]

    def setter(self, value):
        values = list(_eg.get_vec(self._oid, self._kind))
        values[index] = float(value)
        _eg.set_vec(self._oid, self._kind, *values)

    return property(getter, setter)


class Vec3:
    """A live view of one vector of an object: reads and writes hit the scene."""

    __slots__ = ("_oid", "_kind")

    def __init__(self, object_id, kind):
        self._oid = object_id
        self._kind = kind

    x = _axis(0)
    y = _axis(1)
    z = _axis(2)
    س = x
    ص = y
    ع = z

    def set(self, x, y, z):
        _eg.set_vec(self._oid, self._kind, float(x), float(y), float(z))

    تعيين = set

    def translate(self, dx=0.0, dy=0.0, dz=0.0):
        x, y, z = _eg.get_vec(self._oid, self._kind)
        _eg.set_vec(self._oid, self._kind, x + float(dx), y + float(dy), z + float(dz))

    ازاحة = translate

    def __iter__(self):
        return iter(_eg.get_vec(self._oid, self._kind))

    def __len__(self):
        return 3

    def __getitem__(self, index):
        return _eg.get_vec(self._oid, self._kind)[index]

    def __repr__(self):
        return "Vec3(%g, %g, %g)" % tuple(_eg.get_vec(self._oid, self._kind))


class Color(Vec3):
    """Base colour of an object, channels in 0..1 (clamped by the host)."""

    __slots__ = ()

    r = Vec3.x
    g = Vec3.y
    b = Vec3.z


def _vector_property(slot):
    def getter(self):
        return getattr(self, slot)

    def setter(self, value):
        x, y, z = _triple(value)
        getattr(self, slot).set(x, y, z)

    return property(getter, setter)


class SceneObject:
    """Handle to a scene object, identified by its permanent id."""

    __slots__ = ("id", "_position", "_rotation", "_scale", "_color")

    def __init__(self, object_id):
        self.id = object_id
        self._position = Vec3(object_id, _KIND_POSITION)
        self._rotation = Vec3(object_id, _KIND_ROTATION)
        self._scale = Vec3(object_id, _KIND_SCALE)
        self._color = Color(object_id, _KIND_COLOR)

    position = _vector_property("_position")
    rotation = _vector_property("_rotation")
    scale = _vector_property("_scale")
    color = _vector_property("_color")
    الموضع = position
    الدوران = rotation
    الحجم = scale
    اللون = color

    @property
    def name(self):
        return _eg.get_name(self.id)

    الاسم = name

    @property
    def exists(self):
        return _eg.exists(self.id)

    موجود = exists

    def __repr__(self):
        return "SceneObject(%d)" % self.id


# ---------------------------------------------------------------------------
# Session state
# ---------------------------------------------------------------------------

class _Script:
    __slots__ = ("object_id", "path", "label", "vm", "on_start", "on_update", "failed")

    def __init__(self, object_id, path, label):
        self.object_id = object_id
        self.path = path
        self.label = label
        self.vm = None
        self.on_start = None
        self.on_update = None
        self.failed = False


class _Session:
    def __init__(self, base_dir):
        self.base_dir = base_dir
        self.scripts = []
        self.handles = {}
        self.code_cache = {}
        self.elapsed = 0.0
        self.delta = 0.0
        self.saved_streams = None


_session = None


class _LogStream:
    """File-like object that turns print() output into console lines."""

    def __init__(self, level):
        self._level = level
        self._buffer = ""

    def write(self, text):
        self._buffer += text
        while "\n" in self._buffer:
            line, self._buffer = self._buffer.split("\n", 1)
            _eg.log(self._level, line)
        return len(text)

    def flush(self):
        if self._buffer:
            _eg.log(self._level, self._buffer)
            self._buffer = ""

    def isatty(self):
        return False


def _handle(object_id):
    session = _session
    if session is None:
        raise RuntimeError("no active play session")
    handle = session.handles.get(object_id)
    if handle is None:
        handle = session.handles[object_id] = SceneObject(object_id)
    return handle


# ---------------------------------------------------------------------------
# Public script helpers (also importable: ``استورد محرك`` / ``import eg``)
# ---------------------------------------------------------------------------

def find(name):
    object_id = _eg.find(str(name))
    return _handle(object_id) if object_id else None


def objects():
    return [_handle(object_id) for object_id in _eg.object_ids()]


def elapsed():
    return _session.elapsed if _session is not None else 0.0


def delta():
    return _session.delta if _session is not None else 0.0


def log(*parts):
    _eg.log(LOG_INFO, " ".join(str(part) for part in parts))


ابحث = find
الكائنات = objects
الوقت = elapsed
الفرق_الزمني = delta
سجل = log


# ---------------------------------------------------------------------------
# Loading and running scripts
# ---------------------------------------------------------------------------

def _describe(exc):
    if isinstance(exc, _eg.ScriptTimeout):
        return "ScriptTimeout: the script ran longer than the per-call time limit"
    text = str(exc)
    name = type(exc).__name__
    return text if text.startswith(name) else "%s: %s" % (name, text)


def _load_code(session, path):
    key = (path, os.stat(path).st_mtime_ns)
    code = session.code_cache.get(key)
    if code is not None:
        return code
    with open(path, "r", encoding="utf-8-sig") as handle:
        source = handle.read()
    result = analyze_source(source, filename=path)
    if not result.ok:
        shown = [diagnostic.format() for diagnostic in result.errors[:5]]
        more = len(result.errors) - len(shown)
        if more > 0:
            shown.append("... and %d more" % more)
        raise SyntaxError("\n".join(shown))
    code = compile_module(result.module, name=os.path.basename(path))
    session.code_cache[key] = code
    return code


def _resolve(base_dir, relative):
    path = relative if os.path.isabs(relative) else os.path.join(base_dir, relative)
    return os.path.normpath(path)


def _fail(script, stage, exc):
    script.failed = True
    _eg.log(LOG_ERROR, "[script %s] %s failed: %s" % (script.label, stage, _describe(exc)))
    _eg.log(LOG_ERROR, "[script %s] disabled until the next Play" % script.label)


def _find_hook(namespace, names):
    for name in names:
        hook = namespace.get(name)
        if hook is not None and callable(hook):
            return hook
    return None


def _guarded(function, *args):
    """Call into script code with the host's watchdog armed.

    ScriptTimeout derives from BaseException, so a script's own try/except
    (which ar_lang's VM limits to Exception) cannot swallow it.
    """
    _eg.arm()
    try:
        return function(*args)
    finally:
        _eg.disarm()


def _call_hook(script, hook, *args):
    if isinstance(hook, ArFunction) and not hook.code.params:
        args = ()
    return _guarded(script.vm.invoke, hook, list(args), {})


def _attach(session, object_id, relative):
    path = _resolve(session.base_dir, relative)
    script = _Script(object_id, path, str(relative))
    session.scripts.append(script)
    try:
        if not os.path.isfile(path):
            raise FileNotFoundError("script file not found")
        code = _load_code(session, path)
        handle = _handle(object_id)
        vm = VM(filename=path)
        namespace = {
            "الكائن": handle, "this": handle,
            "ابحث": find, "find": find,
            "الكائنات": objects, "objects": objects,
            "الوقت": elapsed, "elapsed": elapsed,
            "الفرق_الزمني": delta, "delta": delta,
            "سجل": log, "log": log,
        }
        script.vm = vm
        globals_after = _guarded(vm.run, code, namespace)
        script.on_start = _find_hook(globals_after, _START_HOOKS)
        script.on_update = _find_hook(globals_after, _UPDATE_HOOKS)
    except BaseException as exc:
        _fail(script, "load", exc)


def begin(base_dir, attachments):
    """Start a play session. ``attachments`` is a list of (object_id, path)."""
    global _session
    end()
    session = _Session(str(base_dir))
    _session = session
    session.saved_streams = (sys.stdout, sys.stderr)
    sys.stdout = _LogStream(LOG_INFO)
    sys.stderr = _LogStream(LOG_WARN)
    try:
        for object_id, relative in attachments:
            _attach(session, int(object_id), str(relative))
        for script in session.scripts:
            if script.failed or script.on_start is None:
                continue
            try:
                _call_hook(script, script.on_start)
            except BaseException as exc:
                _fail(script, "on_start", exc)
    finally:
        sys.stdout.flush()
        sys.stderr.flush()
    count = sum(1 for script in session.scripts if not script.failed)
    _eg.log(LOG_INFO, "[scripts] %d script(s) running" % count)


def tick(dt):
    """Run one fixed step of every healthy script's update hook."""
    session = _session
    if session is None:
        return
    dt = float(dt)
    session.elapsed += dt
    session.delta = dt
    for script in session.scripts:
        if script.failed or script.on_update is None:
            continue
        try:
            _call_hook(script, script.on_update, dt)
        except BaseException as exc:
            _fail(script, "on_update", exc)
    sys.stdout.flush()
    sys.stderr.flush()


def end():
    """Stop the play session and drop every script (idempotent)."""
    global _session
    session = _session
    if session is None:
        return
    _session = None
    streams = session.saved_streams
    if streams is not None:
        for stream in (sys.stdout, sys.stderr):
            if isinstance(stream, _LogStream):
                stream.flush()
        sys.stdout, sys.stderr = streams
    session.scripts.clear()
    session.handles.clear()
    gc.collect()


for _alias in ("eg", "محرك"):
    sys.modules.setdefault(_alias, sys.modules[__name__])
