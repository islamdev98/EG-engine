<div align="center">

<img src="assets/eg-engine-icon.png" alt="EG Engine icon" width="160">

# EG Engine

**An early-stage 3D game engine and scene editor for Windows, built with C++20.**

[![Windows Build](https://github.com/Boy1developer/EG-engine/actions/workflows/build-windows.yml/badge.svg?branch=main)](https://github.com/Boy1developer/EG-engine/actions/workflows/build-windows.yml)
![Status](https://img.shields.io/badge/status-early%20prototype-orange)
![Language](https://img.shields.io/badge/C%2B%2B-20-blue?logo=cplusplus)
![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6?logo=windows)
[![License: MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

[Features](#-features) ·
[Quick Start](#-quick-start) ·
[Controls](#-controls) ·
[Build](#-build-from-source) ·
[Roadmap](#-roadmap) ·
[Contributing](#-contributing)

</div>

<!-- Add an editor screenshot or GIF here, e.g.:
<p align="center"><img src="assets/screenshots/editor.png" alt="EG Engine editor" width="900"></p>
-->

> [!NOTE]
> EG Engine is an early prototype. The scene editor is usable today, and objects can run **ar language scripts** in Play mode (see [docs/scripting.md](docs/scripting.md)). **Event Sheets and C++ scripting are not implemented yet.**

## 📖 Overview

The goal of EG Engine is to let creators build 3D scenes and game logic visually:

- **Event Sheets** as the primary way to create behavior, without writing C++.
- **C++ scripting** as an optional path for custom behavior and deeper control.
- A **3D scene editor** with a Unity-inspired viewport.

## ✨ Features

**Scene editing**

- Cube, Capsule, Sphere, Plane, and Cylinder primitives
- Position, rotation, scale, base color, and roughness editing in the Properties panel — Unity-style colored X/Y/Z axis fields whose numeric values accept direct keyboard entry (click, type a value, Enter to commit; arrow keys step)
- Click, Ctrl/Shift, and box selection with group transforms
- Move, Rotate, Scale, and Universal gizmos with Local/Global space, Pivot/Center, and snapping
- Undo/redo, duplicate, and delete
- Dear ImGui uses a navy-and-electric-blue theme, rounded controls, and blue panel outlines.

**Models, materials, and library**

- Import static `.fbx` models (right-click the object list → Add Object → 3D Model) with a live PBR preview; adjust name, size, and rotation, replace individual material slots (per-slot `...` actions above each material header), then Apply to place the model at the origin
- Edit an imported model later from Properties via **Edit Object**, or adjust its material slots directly in the Properties panel (base color, metallic/roughness slider + numeric field, and texture slots)
- Metallic-roughness PBR rendering with ACES tone mapping, normal/ORM/emissive maps, and per-texture mipmaps; `.egmat` material files and single-image replacement via **Replace Material**; any texture slot can be cleared back to None with its **X** button
- One master per library object (built-in shapes and models); every placement creates a linked instance — see the **Library** tab, drag masters into the viewport, and duplicate instances with Ctrl+D
- Imported FBX files and their textures are copied into `assets/models/` beside the scene

**Viewport and workspace**

- Fly, orbit, pan, zoom, and focus camera controls
- Perspective and orthographic views, plus a view orientation gizmo
- World grid and an overlay with FPS, frame time, draw calls, and backend
- Resizable Objects, Scene, Properties, and Console/Log panels; inspector controls reflow to the panel width and screen resolution (filename text truncates and buttons stay anchored instead of overflowing)

**Scenes and runtime**

- Versioned `.egscene` JSON files (current format: v9, loads v1–v8)
- Per-object **ar language scripts** (`.ar`, Arabic keywords) with `عند_البدء` / `عند_التحديث` hooks, run in Play mode on the play copy of the scene (embedded CPython)
- Up to ten recent scenes, remembered between sessions
- Play / Pause / Stop on a copy of the scene with a fixed 60 Hz step, so Stop restores your edit scene

**Rendering**

- Powered by [Diligent Engine](https://github.com/DiligentGraphics/DiligentEngine)
- Direct3D 11 (default) and Direct3D 12 (builds in CI, not yet validated interactively)
- Scene shader hot reload; a failed compile keeps the previous pipeline active

## ⚡ Quick Start

**Requirements:** 64-bit Windows and a Direct3D 11-capable GPU. AVX2 is not required for Release builds.

1. Open the [Build Windows Editor runs](https://github.com/Boy1developer/EG-engine/actions/workflows/build-windows.yml) (you need to be signed in to GitHub to download artifacts).
2. Select the latest successful run on `main`.
3. Download `EGEngine-windows-x64-Release` (or `-Debug` for debugging) and unzip it.
4. Run `EGEngine.exe` and pick a renderer backend. Direct3D 11 is recommended.

> These are development builds, not stable releases. GitHub keeps them for 14 days.

## 🎮 Controls

### Camera

| Input | Action |
| --- | --- |
| Right mouse + `W` `A` `S` `D` | Fly |
| Right mouse + `Q` / `E` | Move down / up |
| `Shift` / `Ctrl` or `Alt` while flying | Faster / slower |
| Scroll while flying | Change fly speed |
| `Alt` + left mouse | Orbit |
| Middle mouse | Pan |
| Scroll | Zoom |
| `F` or double-click in the object list | Focus the selected object |
| `P` | Toggle perspective / orthographic |

Horizontal mouse-look is inverted by default. You can change it in Camera Settings.

### Editing

| Input | Action |
| --- | --- |
| `Q` `W` `E` `R` `T` | Hand, Move, Rotate, Scale, Universal |
| `L` | Toggle Local / Global space |
| `U` | Toggle Pivot / Center |
| `Ctrl` + `Z` | Undo |
| `Ctrl` + `Y` or `Ctrl` + `Shift` + `Z` | Redo |
| `Ctrl` + `D` | Duplicate |
| `Delete` | Delete |
| Click a numeric field and type, `Enter` to commit | Edit numeric values by keyboard (transforms, sizes, camera/snap settings) |
| `Ctrl` + `S` / `Ctrl` + `O` | Save / load scene |
| Right-click object list → Add Object → 3D Model… | Import an FBX model with preview |

To add an object, right-click the object list. Drag masters from the Library tab into the viewport or object list to create linked instances.

## 🚀 Build from Source

You need 64-bit Windows, [CMake](https://cmake.org/) 3.24+, Git, and an internet connection for the first configure, which downloads the pinned dependencies.

### Option A: Visual Studio 2022 (same as CI)

```powershell
git clone https://github.com/Boy1developer/EG-engine.git
cd EG-engine
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
.\build\Release\EGEngine.exe
```

### Option B: Zig + Ninja (no Visual Studio)

This also needs Python, available as `python`.

```powershell
python -m pip install --user ziglang ninja
.\scripts\build.ps1
```

Output goes to `%TEMP%\eg_engine_build`. To use another folder, set `EG_ENGINE_BUILD_DIR` before running the script.

### Choosing a renderer

Skip the startup picker with a command-line flag or an environment variable:

```powershell
.\EGEngine.exe --renderer=d3d12
# or
$env:EG_ENGINE_RENDERER_BACKEND = 'D3D12'
```

Use `d3d11` / `D3D11` for Direct3D 11. Vulkan is a disabled stub for now.

## 🩺 Troubleshooting

If the editor fails to start, it shows the initialization stage that failed and writes a log to `%TEMP%\EGEngine-startup.log`. Please attach that file when you [report the problem](https://github.com/Boy1developer/EG-engine/issues).

## 🧰 Technology

| Area | Choice |
| --- | --- |
| Language | C++20 |
| Windowing | Win32 |
| Renderer | Diligent Engine (D3D11, D3D12) |
| Editor UI | Dear ImGui |
| Gizmos | ImGuizmo |
| Math | DirectXMath |
| FBX import | ufbx |
| Image decoding | stb_image |
| Physics | Jolt Physics |
| Scripting | Embedded CPython + [ar language](https://github.com/islamdev98/Ar.Language) |

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for dependency licenses.

## 🗂️ Project Structure

```text
EG-engine/
├── include/eg/     # Public headers: engine, editor, render
├── src/
│   ├── engine/     # Scene and serialization
│   ├── editor/     # Camera, history, panels, viewport, Win32 host
│   └── render/     # Diligent renderer
├── assets/         # Icons and shaders
├── resources/      # Windows icon resource template
├── scripts/        # Local build helper
├── tests/          # Smoke tests and renderer guard
└── CMakeLists.txt
```

## 🛣️ Roadmap

**Done**

- [x] Scene editor with primitives, materials, selection, gizmos, and undo/redo
- [x] Editor camera and resizable workspace
- [x] Scene save/load and an isolated Play mode
- [x] Diligent renderer with D3D11 and D3D12 backends
- [x] Windows CI with tests and Debug/Release artifacts
- [x] Metallic-roughness PBR materials (`.egmat`, texture slots, ORM packing)
- [x] Master/instance object library for shapes and models
- [x] FBX model import with live preview and Edit Object

**Next**

- [ ] Interactive D3D12 validation and renderer hardening (the model import/Apply/Edit flow has had a partial manual pass on D3D11; the full manual checklist is still outstanding)
- [ ] Jolt Physics integration (first version: static, dynamic and kinematic bodies during Play; needs testing)
- [x] Object scripting with ar language (embedded Python; prototype)
- [ ] Event Sheet editing
- [ ] Optional C++ scripting
- [ ] Mesh and texture hot reload
- [ ] Image-based lighting and library thumbnails
- [ ] Custom gizmo axis highlights
- [ ] More object types and editor tools

## 🤝 Contributing

Contributions and feedback are welcome. For larger changes, please open an issue first. See [CONTRIBUTING.md](CONTRIBUTING.md) for guidelines.

## 👤 Author

**Mostafa Fathy (EG dev)**, independent developer.

## 📄 License

Released under the [MIT License](LICENSE).
