# Scripting with ar language

EG Engine can run `.ar` scripts ([ar language](https://github.com/islamdev98/Ar.Language), Arabic
keywords) on scene objects while the editor is in **Play** mode. The script host embeds CPython;
`ar_lang` compiles each script to bytecode and runs it on its own VM, one VM per object.

## Quick start

1. Save a script next to your scene file, for example `scripts/spin.ar`
   (ready-made ones are in `examples/scripts/`).
2. Select an object. In **Properties → Script**, pick the file from the list or type its path.
   The path must be relative, end in `.ar` and stay inside the scene file's folder.
3. Press **Play**. Script output and errors appear in the **Console / Log** panel.
4. Press **Stop**. The scene returns to exactly what you edited, because scripts only ever touch
   the Play copy.

```
# spin.ar
سرعة_الدوران = 90

دالة عند_التحديث(د):
    الكائن.الدوران.ص = الكائن.الدوران.ص + سرعة_الدوران * د
```

## Hooks

| Arabic | English | When |
| --- | --- | --- |
| `عند_البدء()` | `on_start()` | once, when Play starts |
| `عند_التحديث(د)` | `on_update(dt)` | every fixed 60 Hz step, before physics; `د` is the step in seconds |

Hooks are optional and may omit their parameter. Code at the top level of the file runs once at
start-up, before `عند_البدء`.

## API

| Arabic | English | Meaning |
| --- | --- | --- |
| `الكائن` | `this` | the object the script is attached to |
| `ابحث(اسم)` | `find(name)` | object with that name (lowest id wins), or `لاشيء` / `None` |
| `الكائنات()` | `objects()` | every object |
| `الوقت()` | `elapsed()` | seconds since Play started |
| `الفرق_الزمني()` | `delta()` | length of the current step |
| `سجل(...)` | `log(...)` | write a line to the console (`اطبع` / `print` also works) |

Object members: `.الموضع` `.الدوران` `.الحجم` `.اللون` `.الاسم` `.موجود`
(`.position` `.rotation` `.scale` `.color` `.name` `.exists`).
Vectors have `.س .ص .ع` (`.x .y .z`), `.تعيين(س, ص, ع)` (`.set`), `.ازاحة(...)` (`.translate`),
can be unpacked (`س، ص، ع = الكائن.الموضع`) and assigned from a tuple
(`الكائن.اللون = (1, 0, 0)`).

- Rotation is Euler degrees, as in the editor. Colour channels are clamped to 0..1; for a model,
  the colour is applied to every material slot.
- Values must be finite and within ±1,000,000.
- A script that keeps a handle to an object that is later removed gets an error when it uses it.

Avoid attribute names that ar_lang rewrites to Python method names (`عدد`, `ضع`, `تحديث`, `نسخ`,
...); see `keywords.py` in `third_party/ar_lang`.

## Safety and errors

- A script that raises an error, fails to compile, or is missing is **disabled until the next
  Play**; the error is shown once. Other scripts keep running.
- Each call into a script has a time limit (1 second by default). A script that exceeds it is
  interrupted and disabled. The interrupt derives from `BaseException`, so a script's own
  `حاول / امسك` cannot swallow it.
- Script paths are checked on save, on load and again before running: absolute paths, `..`, and
  symlinks that leave the scene folder are refused.
- Scripts run inside the editor process and can import Python modules, so only open projects you
  trust. This is not a sandbox.

## Physics

Scripts run before the physics step. Objects with a **Dynamic** or **Kinematic** body are driven
by physics, which overwrites their transform every step, so script position changes on them are
lost. For script-driven motion use Body = None, or Static (the object moves visually, but its
collision stays at the Play-start pose).

## Building

| CMake option | Meaning |
| --- | --- |
| `EG_ENGINE_SCRIPTING=AUTO` (default) | on for MSVC builds when Python 3.11+ with development files is found |
| `EG_ENGINE_SCRIPTING=ON` / `OFF` | require / disable it |
| `EG_ENGINE_BUNDLE_PYTHON=ON` | copy the Python runtime next to `EGEngine.exe` (Windows) |

The Zig/Ninja helper build (`scripts/build.ps1`) does not enable scripting by default because
Zig's MinGW-style ABI cannot link `python3xx.lib`.

The build copies `scripting/` (host + `ar_lang`) and `examples/` next to the executable.
Without scripting support the editor still works; attached scripts just do not run and the
Console says why.

Tests: `eg_engine_script_tests` (real CPython and ar_lang, including the time limit and path
checks) and `eg_engine_script_host_python_tests` (`tests/scripting`, plain `unittest`).

## Scene format

Scene files are now **version 9**: each object stores `"script"` (empty string = none). Versions
1–8 still load. Older editors cannot open version 9 files.
