# -*- coding: utf-8 -*-
"""In-memory stand-in for the C++ ``_eg`` module, used by the Python-only tests.

It mirrors the contract of src/scripting/PythonScriptRuntime.cpp: ids are stable
integers, a missing object raises RuntimeError, colours are clamped to 0..1 and
non-finite numbers are rejected.
"""

import math

MAX_ABS_VALUE = 1.0e6


class ScriptTimeout(BaseException):
    """Raised inside a script that exceeds its time budget (C++ watchdog)."""


objects = {}
logs = []
armed = 0
disarmed = 0
_next_id = 1


def arm():
    global armed
    armed += 1


def disarm():
    global disarmed
    disarmed += 1


def reset():
    global _next_id, armed, disarmed
    objects.clear()
    logs.clear()
    armed = disarmed = 0
    _next_id = 1


def add(name, position=(0.0, 0.0, 0.0), rotation=(0.0, 0.0, 0.0),
        scale=(1.0, 1.0, 1.0), color=(0.28, 0.62, 0.92)):
    global _next_id
    object_id = _next_id
    _next_id += 1
    objects[object_id] = {
        "name": name,
        0: tuple(float(v) for v in position),
        1: tuple(float(v) for v in rotation),
        2: tuple(float(v) for v in scale),
        3: tuple(float(v) for v in color),
    }
    return object_id


def _get(object_id):
    try:
        return objects[object_id]
    except KeyError:
        raise RuntimeError("object %d no longer exists" % object_id) from None


def log(level, text):
    logs.append((level, text))


def object_ids():
    return sorted(objects)


def find(name):
    for object_id in sorted(objects):
        if objects[object_id]["name"] == name:
            return object_id
    return 0


def exists(object_id):
    return object_id in objects


def get_name(object_id):
    return _get(object_id)["name"]


def get_vec(object_id, kind):
    return _get(object_id)[kind]


def set_vec(object_id, kind, x, y, z):
    values = (float(x), float(y), float(z))
    if not all(math.isfinite(v) and abs(v) <= MAX_ABS_VALUE for v in values):
        raise ValueError("value must be finite and within +-1e6")
    if kind == 3:
        values = tuple(min(1.0, max(0.0, v)) for v in values)
    _get(object_id)[kind] = values
