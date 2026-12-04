# CLAUDE.md

This file orients a contributor working in this repository: what AlphaEditor is, how to build, run and check it, how it is laid out and the conventions the code follows. `editor/CLAUDE.md` holds the editor's own detail, which Claude Code reads when it works there; this file holds what every change needs. The engine's `alpha/CLAUDE.md` describes the engine.

AlphaEditor is the editor for AlphaEngine games, a C++20 project built on the engine. The engine is the git submodule `alpha/` (`https://github.com/TommyRadan/AlphaEngine`), pinned to an engine commit and added with `add_subdirectory()` as a game adds it. The editor, `alpha_editor` (`editor/`, namespace `editor`), is a Dear ImGui + ImGuizmo tool built on the engine's **tools contract**: `AlphaEngine::tools`, the tools API (the public API and every engine header, by its path from the engine's source root, with the engine itself, static or shared, and the build settings its code compiles with; `alpha/app/CMakeLists.txt`), `AlphaEngine::imgui` (ImGui and ImGuizmo, with `ALPHAENGINE_HAS_IMGUI`, in the tools configurations only) and the functions `alpha_add_game()`, `alpha_target_settings()` and `alpha_windows_manifest()` (`alpha/cmake/AlphaEngineGame.cmake`), and plugged into the engine's extension points for tools (`runtime::tool`, `alpha/runtime/tool.hpp`); it reaches the engine through the `runtime::tool_context` its `init` is handed. It comes in two modes: the standalone editor, which opens a project in edit mode, and the lightweight debug overlay drawn over a running game. Nothing in the engine links editor code. There is no `docs/` tree: reference material lives in doxygen comments next to the code they document.

## Build, run and check

- **Clone with the engine and the samples:** `git clone --recurse-submodules <url>`, or `git submodule update --init` in a clone (the samples' own engine submodule, `samples/alpha/`, is not needed: `--recurse-submodules` fetches it, `git submodule update --init` does not). The engine's build dependencies are the editor's: the Vulkan SDK (or, on Linux, the Vulkan loader headers), and on Linux the X11 development libraries SDL3 needs; everything else, ImGui and ImGuizmo among it, is fetched by the engine's CMake (see `alpha/CLAUDE.md`). doctest, for the unit tests, is fetched by this repository's.
- **Linux (Ninja):**
  ```
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
  cmake --build build -j2
  ```
  Clang builds the same way with `-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS=-stdlib=libc++`; CI builds both. `CMakePresets.json` names the same Linux configurations as the engine's (`debug` in `build/`, `debug-clang`, `tidy`, `asan`, `development`, `release`, each in `build-<preset>/`).
- **Windows (MSVC):** from a developer prompt with the Vulkan SDK installed, `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl` and `cmake --build build`, or the Visual Studio generator, which lists Debug, Development and Release among its configurations. Windows is built in CI.
- **Targets and output:** the default build makes `AlphaEditor` (the standalone editor), `AlphaOverlay` (AlphaSamples' native sample game with the editor's debug overlay) and `alpha_editor_tests` (the unit tests) in `Binaries/` (`Binaries/<Configuration>/` with a multi-config generator), and `project.json` beside them: a copy of AlphaSamples' `samples/projects/showcase/project.json` whose content root is `samples/content/`, so both run the showcase with no arguments. Both executables are defined with the engine's `alpha_add_game(... NO_MAIN)` with AlphaSamples' native sample's game modules (`samples/src/`) and the main() of one of the editor's runners (`editor/runner/`), so they open every project under `samples/projects/`. See the root `CMakeLists.txt`.
- **The prebuilt player:** `ALPHAEDITOR_BUILD_PLAYER` (on when AlphaEditor is the top-level project) also builds `AlphaPlayer` (`player/`), a game with no native code that the Build window ships scripted games with: a project of its own, configured as an external project of the same engine sources in Release whatever the editor's configuration, with the editor's compilers, and installed (its package: the executable and the files it loads) into `player/` beside the editor; it is a second, Release build of the engine, so `-DALPHAEDITOR_BUILD_PLAYER=OFF` leaves it out. The build also copies the engine's cook tool, `alpha_cook`, beside the editor.
- **Building a game:** the Build window (`editor/build_panel.cpp`, `editor/build_plan.hpp`) builds the opened project into a folder that runs on its own and zips it: a scripted game is cooked beside a copy of the prebuilt player, a native game built and installed through its CMake project in the configuration chosen. See `editor/CLAUDE.md`. `ALPHAENGINE_EDITOR_BUILD_REHEARSAL=<output folder>` has the standalone editor build the opened project into that folder on a fixed frame, to its end, for the headless runs (`ALPHAENGINE_EDITOR_BUILD_ARCHIVE` packs a scripted game's content into an archive, `ALPHAENGINE_EDITOR_BUILD_CMAKE_ARGUMENTS` adds configure arguments for a native one).
- **Shared engine:** with `-DALPHAENGINE_SHARED=ON` the engine builds as one shared library, which `AlphaEngine::tools` links in place of the static modules, so the editor's executables hold one engine; the library exports what a tool calls. SDL is then a shared library beside it, which the ImGui SDL3 platform backend in the editor's executable shares with the engine, and the overlay renderer draws the editor's ImGui context through the engine's own copy of ImGui. CI's `build-linux` builds that form, runs the unit tests on it and smoke-runs `AlphaEditor` (in edit and play mode) and `AlphaOverlay` on it.
- **Configurations:** the editor is a tool, and the engine's tools exist in its tools builds only, `Debug` (the default) and `Development`. `Release` builds too (ImGui is not linked, and the panels compile to nothing), but `AlphaEditor` then exits at once with an error and `AlphaOverlay` is the plain game; the unit tests run in every configuration.
- **Editing a project:** `./Binaries/AlphaEditor [--project samples/projects/<name>]` opens a project under the standalone editor, in edit mode: the game's clock is paused and the scene renders through the editor's own camera. It takes the engine's options (`--width`, `--height`, `--frames`, `--fail-on-error`, `--backend`, ...; see `alpha/CLAUDE.md`). See `editor/CLAUDE.md`.
- **Unit tests:** `./Binaries/alpha_editor_tests` runs the tests of the editor's device-free logic (doctest; `--test-case=<pattern>` runs a subset, `--help` lists the options). They need no window, GPU, audio device or network.
- **Headless smoke run:** a Debug build runs with no real display or GPU, on Mesa's lavapipe with the Khronos validation layer, for a bounded number of frames:
  ```
  export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    ALPHAENGINE_GRAPHICS_BACKEND=vulkan SDL_AUDIO_DRIVER=dummy
  xvfb-run -a ./Binaries/AlphaEditor --width 640 --height 360 --frames 300 --fail-on-error
  ```
  `--fail-on-error` makes the run exit non-zero on any `[ERR]`/`[FTL]` log line, so a validation message fails it. `VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` adds synchronization validation; `ALPHAENGINE_EDITOR_PLAY_REHEARSAL=1` makes the editor press Play, Pause, Step, Resume and Stop on fixed frames, twice over; `ALPHAENGINE_EDITOR_ASSET_REHEARSAL=1` makes it render the Assets panel's thumbnails and place a model and undo it on fixed frames.
- **One command for the CI checks on Linux:** `scripts/check.sh` runs the SPDX, clang-format and clang-tidy checks on the files that differ from `origin/main` (`--all` for every file), builds the `debug` preset with warnings as errors, runs the unit tests and smoke-runs `AlphaEditor` on the default project with validation (300 frames) and synchronization validation, in play mode on the default project and `crate`, and in its Assets panel with synchronization validation, and `AlphaOverlay` on the default project (120 frames each); `--projects` adds a run of `AlphaEditor` with validation and one in play mode on every other project under `samples/projects/`, `--package` builds the prebuilt player and has the editor build `crate` (loose content) and `lua_sample` (an archive) on it and `native_sample` through its CMake project in Release, moves each folder and runs its game for 60 frames (set `CMAKE_BUILD_PARALLEL_LEVEL` to bound the builds the editor starts), `--fix` reformats instead of failing, and `--help` lists the rest. Logs go to `build-logs/`. Besides the build packages it needs `clang-format-18`, `clang-tidy-18`, `libc++-18-dev`, `libc++abi-18-dev`, `xvfb`, `mesa-vulkan-drivers` and `vulkan-validationlayers`.
- **Compiler warnings and gates:** the editor's targets get the engine's compiler settings and warnings (`alpha_target_settings`), `-DALPHAENGINE_WARNINGS_AS_ERRORS=ON` makes them errors (every CI build job and `scripts/check.sh` set it), and `.clang-format` and `.clang-tidy` are the engine's: clang-format 18 and clang-tidy 18 (the naming check, `bugprone-*`, `performance-*`, `clang-analyzer-*`, every finding an error) run over `editor/` and `tests/`.

## Layout

- **`alpha/`** — the engine, a git submodule. Never patch it here: a change the editor needs from the engine is an engine change, made in the engine's repository and picked up by moving the pin.
- **`samples/`** — AlphaSamples (`https://github.com/TommyRadan/AlphaSamples`), a git submodule: the showcase projects (`samples/projects/`), their content (`samples/content/`) and the native sample's game modules (`samples/src/`), which the editor's executables link and open and its smoke runs exercise. Only those are used; the samples' own build and their engine submodule are not. Moved like the engine's pin, and never patched here.
- **`editor/`** (`alpha_editor`) — the editor: the core (`editor.cpp`, `editor_layer.hpp`), a file per panel, the standalone editor's document and play mode, and the device-free logic beneath the panels (the editor camera, the undo history and the scene commands, the scene and asset files, the asset catalog, the import settings, the play session, the prefab edits, the UI designer's document), which compiles in every configuration. See `editor/CLAUDE.md`.
- **`editor/runner/`** (`alpha_editor_runner`, `alpha_overlay_runner`) — the main() of an executable that adds one of the editor's tools to the application: `editor_main.cpp` the standalone editor (`editor::add_editor`), `overlay_main.cpp` the debug overlay (`editor::add_overlay`). Each includes `<alpha/application.hpp>` and `editor/editor.hpp` alone.
- **`tests/`** (`alpha_editor_tests`) — the unit tests of the editor's device-free logic, one file per area under `tests/editor/`, the runner's entry point and the helpers they share (`tests/support/`).
- **`player/`** — the prebuilt player's project (`AlphaPlayer`, with the placeholder project it is packaged with).
- **`scripts/check.sh`**, **`.github/workflows/ci.yml`** — the checks, locally and in CI.

Editor code includes its own headers by their path from this repository's root (`<editor/command_stack.hpp>`) and the engine's by their path from the engine's (`<runtime/scene.hpp>`, `<core/log.hpp>`), as the engine's own code does; ImGui (`<imgui.h>`) and ImGuizmo come from the engine's build, linked in the tools configurations only, where `ALPHAENGINE_HAS_IMGUI` is defined. Every translation unit that draws is wrapped in `#ifdef ALPHAENGINE_HAS_IMGUI`.

## Conventions

The engine's conventions hold here (see `alpha/CLAUDE.md`):

- `snake_case` for every identifier; only macros (`UPPER_CASE`) and template parameters (`CamelCase`) differ.
- Allman braces, 4-space indent, 120-column limit, pointer-left. See `.clang-format`.
- Explicit file lists in every `target_sources()`/`add_library()` call — no `file(GLOB ...)`.
- Logging through `core/log.hpp`'s `LOG_*` macros; per-frame output at trace level only.
- GLM is named only inside the engine's `core/math/`; the editor uses `core::math`.
- **Comments** are doxygen or an explanation of logic that is not obvious; they describe the code as it is, never its history, and carry no issue or PR references.
- Every source, CMake, script and workflow file starts with the SPDX header, followed by one blank line:
  ```
  // SPDX-License-Identifier: MIT
  // Copyright (c) 2015-2026 Tomislav Radanovic
  ```
  (`#` in place of `//` for CMake, YAML and shell files).
- Commits use Conventional-Commits-style prefixes (`feat:`, `fix:`, `refactor:`, `chore:`, `perf:`, `style:`, `docs:`, `ci:`, `cmake:`, `scripts:`, `repo:`, `test:`) with a lowercase imperative subject and, when the change needs explaining, a body wrapped at 72 columns that explains why. No attribution trailers. The repository is rebase-merged, so every commit must build on its own.
- Branches use `type/short-kebab-description`.

## Workflow

- Work is tracked in the engine repository's GitHub issues (the editor's roadmap is "AlphaEditor as a separate project built on the engine"); the engine's roadmap tracking issue holds the general rules every PR follows.
- One PR per issue, against `main`, following `.github/pull_request_template.md`. Keep to the issue's scope, and list anything else under the PR's "Out of scope".
- Before pushing, `scripts/check.sh` passes (`--projects` when the change reaches what a project's content exercises). Windows (MSVC) and macOS are built only in CI.
- **Moving the engine's pin:** `git -C alpha fetch origin master && git -C alpha checkout <commit>`, then commit the submodule with the editor changes the new engine needs, in one commit that builds, and run `scripts/check.sh --all --projects`.
- Claude Code: `.claude/settings.json` reformats a C++ file after every edit (`.claude/hooks/format-cpp.sh`) and pre-approves the build and check commands.

## How to

- **Add a source file:** append it to `editor/CMakeLists.txt` (`target_sources(alpha_editor PRIVATE ...)`); a drawing file is wrapped in `#ifdef ALPHAENGINE_HAS_IMGUI`.
- **Add a test:** add `TEST_CASE`s to the `tests/editor/<area>_tests.cpp` that covers the area, or a new file there listed in `tests/CMakeLists.txt`, and run `alpha_editor_tests`.
- **Add a panel, make an edit undoable:** see `editor/CLAUDE.md`.

## CI

`.github/workflows/ci.yml` runs on every push and pull request to `main`, with the engine's submodule checked out:

- **`format`** (Ubuntu) — clang-format 18 `--dry-run -Werror` over `editor/` and `tests/`, and the SPDX-header check over those, `scripts/`, `.claude/hooks/`, `CMakeLists.txt` and `.github/workflows/`.
- **`tidy`** (Ubuntu, Clang 18 + libc++) — configures for `compile_commands.json` and runs `run-clang-tidy` over `editor/` and `tests/`.
- **`build-linux`** (matrix: GCC, Clang + libc++, GCC with the shared engine) — builds `AlphaEditor`, `AlphaOverlay` and `alpha_editor_tests` in Debug with warnings as errors and runs the unit tests; on the shared engine it also runs, headlessly on lavapipe with validation, `AlphaEditor` in edit and play mode and `AlphaOverlay` on the default project (120 frames each), failing on any `[ERR]`/`[FTL]` line.
- **`smoke`** (matrix: plain, ASan+UBSan) — builds Debug and runs the unit tests (under the sanitizers in the second entry), then runs, headlessly under `xvfb-run` on Mesa lavapipe with the Khronos validation layer, `AlphaEditor` on the default project with validation (300 frames) and synchronization validation (120), in play mode on the default project and `crate` (120 each), in its Assets panel with synchronization validation (120) and `AlphaOverlay` on the default project (120), then `AlphaEditor` on every other project under `samples/projects/` with validation and in play mode (120 frames each), failing on any `[ERR]`/`[FTL]` line.
- **`package`** (Ubuntu) — the Build window's acceptance: builds a Debug `AlphaEditor` with the prebuilt player, has it build `crate` and `lua_sample` (into an archive) on the player and `native_sample` through AlphaSamples' CMake project in Release, checks each zip, moves each folder and runs its game for 60 frames on lavapipe with validation, failing on any `[ERR]`/`[FTL]` line.
- **`build-windows`** (MSVC, matrix: Debug/Development/Release) — installs the Vulkan SDK, builds every target (the Release entry the prebuilt player too) and runs the unit tests, and checks that a Debug or Development build carries the Khronos validation layer and the shader compiler beside the editor.
- **`build-macos`** (arm64 macOS, Apple Clang, matrix: Debug/Development/Release) — installs the LunarG Vulkan SDK, builds every target (the Release entry the prebuilt player too) and runs the unit tests.
- **`smoke-macos-metal`** (arm64 macOS) — runs a Debug `AlphaEditor` on the Metal backend on the default project for 120 frames with Metal's API and shader validation, failing on any `[ERR]`/`[FTL]` line, a validation abort or a validation warning outside the engine's allowlist.
