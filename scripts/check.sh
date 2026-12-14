#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# Runs, on Linux, the checks CI runs on a pull request and prints a
# pass / fail summary: the SPDX lines, clang-format, the build (with
# compiler warnings as errors), clang-tidy, the editor's unit tests, and
# the headless smoke runs of the editor on lavapipe with validation and
# with synchronization validation, in edit mode, in play mode, in its
# Derived Data panel, in its Assets panel, in its Material Graph panel,
# in its Sequencer, in its State Tree panel, in its Sound panel, in its
# Audio Graph panel and in its Particle Effect panel, and of the game with
# the editor's debug overlay.
#
# By default the SPDX, format and clang-tidy steps look only at the files
# that differ from the merge base with origin/main (committed, staged,
# unstaged and untracked); --all checks every file, as CI does. clang-tidy
# checks a changed header through the translation units in its directory.
#
# Usage: scripts/check.sh [options]
#   --all            check every file, not only the changed ones
#   --base <ref>     compare against <ref> instead of origin/main
#   --fix            reformat with clang-format instead of failing on a diff
#   --preset <name>  configure / build preset from CMakePresets.json (default: debug)
#   --frames <n>     smoke-run length in frames on the default project (default: 300, as in CI)
#   --projects       also smoke-run the editor on every project under samples/projects/ besides the
#                    default one, with validation and in play mode, for 120 frames as in CI
#   --package        also build the prebuilt player and have the editor build, through its Build window's
#                    rehearsal, a scripted project with loose content (crate) and one into an archive
#                    (lua_sample) on it, and a native project (native_sample) through its CMake project in
#                    Release (a full Release build of the engine), moving each folder and running its game
#                    for 60 frames, and has the editor make a scripted and a native project from its
#                    template, build and run each the same way (the native one against the editor's own
#                    engine) and open it again, as CI's package job does
#   --no-tidy        skip clang-tidy
#   --no-tests       skip the unit tests
#   --no-smoke       skip the smoke runs
#   --no-build       skip the build and every step that needs it
#   -h, --help       print this help
#
# Needs: cmake, ninja, gcc / clang 18, clang-format-18, clang-tidy-18
# (run-clang-tidy-18), xvfb-run, the Vulkan loader, Mesa's lavapipe and the
# Khronos validation layer (see CLAUDE.md for the package names), and the
# engine's and the samples' submodules checked out (git submodule update --init).

set -uo pipefail

repo_root=$(git rev-parse --show-toplevel)
cd "$repo_root"

all=0
base=origin/main
fix=0
preset=debug
frames=300
projects=0
package=0
project_frames=120
run_tidy=1
run_tests=1
run_smoke=1
run_build=1

while [ $# -gt 0 ]; do
    case "$1" in
        --all) all=1 ;;
        --base) base=$2; shift ;;
        --fix) fix=1 ;;
        --preset) preset=$2; shift ;;
        --frames) frames=$2; shift ;;
        --projects) projects=1 ;;
        --package) package=1 ;;
        --no-tidy) run_tidy=0 ;;
        --no-tests) run_tests=0 ;;
        --no-smoke) run_smoke=0 ;;
        --no-build) run_build=0 ;;
        -h | --help) awk 'NR > 4 && /^#/ { sub(/^# ?/, ""); print; next } NR > 4 { exit }' "$0"; exit 0 ;;
        *) echo "check.sh: unknown option '$1' (see --help)" >&2; exit 2 ;;
    esac
    shift
done

if [ ! -f alpha/CMakeLists.txt ] || [ ! -f samples/projects/showcase/project.json ]; then
    echo "check.sh: the engine's or the samples' submodule is not checked out; run git submodule update --init" >&2
    exit 2
fi

source_dirs=(editor tests)
spdx_paths=(editor tests scripts .claude/hooks CMakeLists.txt .github/workflows)
log_dir="$repo_root/build-logs"
mkdir -p "$log_dir"

# A preset's build directory: "build" for debug, "build-<preset>" for the rest (see CMakePresets.json).
build_dir_for() { if [ "$1" = debug ]; then echo build; else echo "build-$1"; fi; }
build_dir=$(build_dir_for "$preset")

launcher_args=()
if command -v ccache > /dev/null; then
    launcher_args=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

summary=()
failed=0
record() { # name status [detail]
    summary+=("$(printf '%-30s %-5s %s' "$1" "$2" "${3:-}")")
    if [ "$2" = FAIL ]; then failed=1; fi
}
section() { printf '\n==== %s ====\n' "$1"; }

# The files this run looks at, repository-relative; the submodules are not among them.
changed_files() {
    if [ "$all" = 1 ]; then
        git ls-files
        return
    fi
    local merge_base
    if ! merge_base=$(git merge-base HEAD "$base" 2> /dev/null); then
        echo "check.sh: cannot find the merge base with '$base'; checking every file" >&2
        git ls-files
        return
    fi
    { git diff --name-only --diff-filter=ACMR "$merge_base"; git ls-files --others --exclude-standard; } | sort -u
}
mapfile -t files < <(changed_files | while read -r f; do [ -f "$f" ] && echo "$f"; done)

in_dirs() { # path dir...
    local path=$1; shift
    for dir in "$@"; do
        case "$path" in "$dir" | "$dir"/*) return 0 ;; esac
    done
    return 1
}

# ---- SPDX lines ---------------------------------------------------------
section "SPDX licence lines"
spdx_failed=0
spdx_count=0
for f in "${files[@]}"; do
    in_dirs "$f" "${spdx_paths[@]}" || continue
    [[ "$f" =~ (\.(cpp|hpp|h|c|cmake|ps1|yml|sh|py)|CMakeLists\.txt)$ ]] || continue
    spdx_count=$((spdx_count + 1))
    line=1
    head -1 "$f" | grep -q '^#!' && line=2
    if ! sed -n "${line}p" "$f" | grep -q 'SPDX-License-Identifier: MIT'; then
        echo "missing SPDX line: $f"
        spdx_failed=1
    fi
done
if [ "$spdx_failed" = 1 ]; then record "SPDX lines" FAIL "$spdx_count files"; else record "SPDX lines" pass "$spdx_count files"; fi

# ---- clang-format -------------------------------------------------------
section "clang-format"
format_files=()
for f in "${files[@]}"; do
    in_dirs "$f" "${source_dirs[@]}" && [[ "$f" =~ \.(cpp|hpp)$ ]] && format_files+=("$f")
done
if [ ${#format_files[@]} -eq 0 ]; then
    record "clang-format" skip "no C++ files"
elif [ "$fix" = 1 ]; then
    clang-format-18 --style=file -i "${format_files[@]}" && record "clang-format" pass "fixed ${#format_files[@]} files" || record "clang-format" FAIL
elif clang-format-18 --style=file --dry-run -Werror "${format_files[@]}"; then
    record "clang-format" pass "${#format_files[@]} files"
else
    record "clang-format" FAIL "rerun with --fix"
fi

# ---- build --------------------------------------------------------------
built=0
tests_built=0
if [ "$run_build" = 1 ]; then
    section "configure and build ($preset)"
    targets=(AlphaEditor AlphaOverlay)
    [ "$package" = 1 ] && targets+=(alpha_player)
    if [ "$run_tests" = 1 ]; then
        targets+=(alpha_editor_tests)
        tests_built=1
    fi
    if cmake --preset "$preset" "${launcher_args[@]}" -DALPHAENGINE_WARNINGS_AS_ERRORS=ON \
        -DALPHAEDITOR_BUILD_PLAYER=$([ "$package" = 1 ] && echo ON || echo OFF) > "$log_dir/configure-$preset.log" 2>&1; then
        if cmake --build "$build_dir" --target "${targets[@]}" 2>&1 | tee "$log_dir/build-$preset.log" | grep -E 'error|warning:|FAILED' | head -40; [ "${PIPESTATUS[0]}" = 0 ]; then
            record "build ($preset)" pass "${targets[*]}"
            built=1
        else
            record "build ($preset)" FAIL "see build-logs/build-$preset.log"
        fi
    else
        tail -20 "$log_dir/configure-$preset.log"
        record "configure ($preset)" FAIL "see build-logs/configure-$preset.log"
    fi
else
    record "build" skip "--no-build"
fi

# ---- clang-tidy ---------------------------------------------------------
# Only this repository's sources: the pattern is anchored at its root, so the engine's own editor/ and tests/
# under alpha/ never match.
if [ "$run_tidy" = 1 ]; then
    section "clang-tidy"
    tidy_sources=()
    for f in "${files[@]}"; do
        in_dirs "$f" "${source_dirs[@]}" || continue
        case "$f" in
            *.cpp) tidy_sources+=("$repo_root/$f") ;;
            *.hpp | *.h)
                for cpp in "$(dirname "$f")"/*.cpp; do [ -f "$cpp" ] && tidy_sources+=("$repo_root/$cpp"); done ;;
        esac
    done
    if [ "$all" = 1 ]; then
        tidy_pattern="$repo_root/(editor|tests)/"
    elif [ ${#tidy_sources[@]} -gt 0 ]; then
        tidy_pattern=$(printf '%s\n' "${tidy_sources[@]}" | sort -u | sed 's/[.[\*^$()+?{|]/\\&/g' | paste -sd '|')
    else
        tidy_pattern=""
    fi
    if [ -z "$tidy_pattern" ]; then
        record "clang-tidy" skip "no C++ files"
    elif ! cmake --preset tidy > "$log_dir/configure-tidy.log" 2>&1; then
        record "clang-tidy" FAIL "configure failed: build-logs/configure-tidy.log"
    else
        run-clang-tidy-18 -p build-tidy -quiet "$tidy_pattern" > "$log_dir/tidy.log" 2>&1
        tidy_exit=$?
        warnings=$(grep -E "^$repo_root/(editor|tests)/.*(warning|error):" "$log_dir/tidy.log" | sort -u)
        if [ "$tidy_exit" != 0 ] || [ -n "$warnings" ]; then
            echo "$warnings" | head -40
            record "clang-tidy" FAIL "see build-logs/tidy.log"
        else
            record "clang-tidy" pass
        fi
    fi
else
    record "clang-tidy" skip "--no-tidy"
fi

# ---- unit tests ---------------------------------------------------------
if [ "$run_tests" = 1 ] && [ "$built" = 1 ] && [ "$tests_built" = 1 ]; then
    section "unit tests"
    if ./Binaries/alpha_editor_tests > "$log_dir/tests.log" 2>&1; then
        record "unit tests" pass "$(tail -1 "$log_dir/tests.log")"
    else
        tail -30 "$log_dir/tests.log"
        record "unit tests" FAIL "see build-logs/tests.log"
    fi
fi

# ---- smoke runs ---------------------------------------------------------
# The projects --projects adds: every directory under samples/projects/ but the default one, showcase, which the build
# writes beside the executables as the project.json they run with no --project.
other_projects=()
if [ "$projects" = 1 ]; then
    for dir in samples/projects/*/; do
        name=$(basename "$dir")
        [ "$name" = showcase ] || [ ! -f "$dir/project.json" ] || other_projects+=("$name")
    done
fi
# The executable a smoke run starts: AlphaEditor, or AlphaOverlay for the game with the debug overlay
# (smoke_binary=AlphaOverlay smoke ...).
smoke_binary=AlphaEditor
# Options a smoke run adds to the executable's (a project elsewhere, a screenshot), as an array set before the call.
smoke_options=()
smoke() { # name log frames [project name] -- [extra env...]
    local name=$1 log=$2 run_frames=$3 project_args=()
    shift 3
    if [ "${1:-}" != -- ]; then
        project_args=(--project "samples/projects/$1")
        shift
    fi
    shift
    if env VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation "$@" \
        VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
        ALPHAENGINE_GRAPHICS_BACKEND=vulkan SDL_AUDIO_DRIVER=dummy \
        xvfb-run -a "./Binaries/$smoke_binary" "${project_args[@]}" "${smoke_options[@]}" --width 640 --height 360 --frames "$run_frames" \
        --fail-on-error > "$log" 2>&1; then
        record "$name" pass "$run_frames frames"
    else
        grep -E '\[ERR\]|\[FTL\]|Validation' "$log" | head -20
        record "$name" FAIL "see ${log#"$repo_root"/}"
    fi
}
sync_validation=VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
if [ "$run_smoke" = 1 ] && [ "$built" = 1 ]; then
    section "smoke runs"
    # The standalone editor on the default project, with validation and with synchronization validation.
    smoke "smoke editor" "$log_dir/smoke-editor.log" "$frames" --
    smoke "smoke editor (sync)" "$log_dir/smoke-editor-sync.log" "$project_frames" -- "$sync_validation"
    # Play mode: the editor presses Play, Pause, Step, Resume and Stop on fixed frames, twice over, on the default
    # project (played in place) and on crate (a scene file, played as a copy).
    smoke "smoke editor play" "$log_dir/smoke-editor-play.log" "$project_frames" -- \
        ALPHAENGINE_EDITOR_PLAY_REHEARSAL=1
    smoke "smoke editor play crate" "$log_dir/smoke-editor-play-crate.log" "$project_frames" crate -- \
        ALPHAENGINE_EDITOR_PLAY_REHEARSAL=1
    # The Derived Data panel: the editor shows it on crate and logs the derived data cache's lookups and its local
    # store's size, failing the run when the project's loads made no lookup.
    smoke "smoke editor derived data" "$log_dir/smoke-editor-derived-data.log" "$project_frames" crate -- \
        ALPHAENGINE_EDITOR_DERIVED_DATA_REHEARSAL=1
    if ! grep -q "derived data rehearsal: local store" "$log_dir/smoke-editor-derived-data.log"; then
        record "smoke editor derived data shown" FAIL "the rehearsal did not log the panel's counts"
    fi
    # The UI Designer's stylesheets and inspector: the editor opens AlphaSamples' widgets document, forces :hover on its
    # card, finds where its computed style comes from, adds a rule for the hovered card and undoes it, checking the
    # preview, then adds a widget of every kind and inspects each, lays the card out as a flex column and gives a label
    # a text key read in German, and undoes it all; previews it on three screens, keeping the card to a phone's safe
    # area and showing a label's text right to left in Arabic, and undoes that; then presses Play, lists the running
    # game's view model and checks the document's bindings against it, saves an edit the running game takes in place
    # and puts the file back; then keys an animation of the card, previews it at a time and undoes it.
    smoke "smoke editor ui styles" "$log_dir/smoke-editor-ui-styles.log" 170 widgets -- \
        ALPHAENGINE_EDITOR_UI_STYLE_REHEARSAL=1
    if ! grep -q "UI style rehearsal: a forced state's rule previewed and undone" \
        "$log_dir/smoke-editor-ui-styles.log"; then
        record "smoke editor ui styles previewed" FAIL "the forced state's rule was not previewed and undone"
    fi
    if ! grep -q "UI inspector rehearsal: every edit undone" "$log_dir/smoke-editor-ui-styles.log"; then
        record "smoke editor ui inspector" FAIL "the widget kinds, layout and text key were not inspected and undone"
    fi
    if ! grep -q "UI preview rehearsal: every edit undone" "$log_dir/smoke-editor-ui-styles.log"; then
        record "smoke editor ui previews" FAIL "the previews' safe area and right-to-left text were not checked and undone"
    fi
    if ! grep -q "UI binding rehearsal: the document saved, reloaded live and put back" \
        "$log_dir/smoke-editor-ui-styles.log"; then
        record "smoke editor ui bindings" FAIL "the view model was not listed or the save not reloaded into the game"
    fi
    if ! grep -q "UI animation rehearsal: every edit undone" "$log_dir/smoke-editor-ui-styles.log"; then
        record "smoke editor ui animations" FAIL "the card's animation was not keyed, previewed and undone"
    fi
    # The Assets panel: the editor renders the models' thumbnails off-screen, shows the textures', places the crate
    # model in the scene and undoes it, with synchronization validation.
    smoke "smoke editor assets" "$log_dir/smoke-editor-assets.log" "$project_frames" -- \
        "$sync_validation" ALPHAENGINE_EDITOR_ASSET_REHEARSAL=1
    # The Material Graph panel: the editor builds the standard material as a graph from an empty one, previews it
    # beside a standard material, edits a default and undoes it (its template registered again in place each time),
    # compares the two pictures and saves the graph, which the engine loads; with synchronization validation.
    graph_file="$(mktemp -d)/rehearsal.matgraph.json"
    smoke "smoke editor material graph" "$log_dir/smoke-editor-material-graph.log" 900 -- \
        "$sync_validation" ALPHAENGINE_EDITOR_MATERIAL_GRAPH_REHEARSAL="$graph_file"
    if ! grep -q "material graph rehearsal: saved .*, which the engine loads" \
        "$log_dir/smoke-editor-material-graph.log"; then
        record "smoke editor material graph saved" FAIL "the rehearsal did not save the graph"
    fi
    # The Visual Script panel: the editor plays the door-and-switch puzzle, built in visual scripts, follows the
    # door's graph and logs the nodes it runs, with synchronization validation; the door's graph has to reach its
    # open door.
    smoke "smoke editor visual script" "$log_dir/smoke-editor-visual-script.log" 400 door_switch -- \
        "$sync_validation" ALPHAENGINE_EDITOR_VISUAL_SCRIPT_REHEARSAL=door
    if ! grep -q "visual script rehearsal: 'door' ran .*now_open" "$log_dir/smoke-editor-visual-script.log"; then
        record "smoke editor visual script door" FAIL "the door's graph did not run to its open door"
    fi
    # The Sequencer: the editor authors a cutscene from an empty sequence on AlphaSamples' cutscene project (a camera
    # cut, a node keyed twice, a light shown, an event), scrubs it in edit mode, saves it, gives it to the scene's
    # sequence player and plays the game, which has to play it to its end with its cut and its event; with
    # synchronization validation.
    sequence_file="$(mktemp -d)/rehearsal.sequence.json"
    smoke "smoke editor sequencer" "$log_dir/smoke-editor-sequencer.log" 900 cutscene -- \
        "$sync_validation" ALPHAENGINE_EDITOR_SEQUENCER_REHEARSAL="$sequence_file"
    if ! grep -q "sequencer rehearsal: the sequence played to its end in the game" \
        "$log_dir/smoke-editor-sequencer.log"; then
        record "smoke editor sequencer played" FAIL "the authored sequence did not play to its end in the game"
    fi
    # The State Tree panel: the editor authors a three-state tree from an empty one on AlphaSamples' sentry project,
    # undoes and redoes each edit, saves it, gives it to a node of its own and plays the game, and the panel has to
    # show the active state change through each state; with synchronization validation.
    state_tree_file="$(mktemp -d)/rehearsal.statetree.json"
    smoke "smoke editor state tree" "$log_dir/smoke-editor-state-tree.log" 500 sentry -- \
        "$sync_validation" ALPHAENGINE_EDITOR_STATE_TREE_REHEARSAL="$state_tree_file"
    if ! grep -q "state tree rehearsal: the panel showed the active state change" \
        "$log_dir/smoke-editor-state-tree.log"; then
        record "smoke editor state tree live" FAIL "the panel did not show the played tree's active state change"
    fi
    # The Sound panel: the editor authors a sound container from a new one on AlphaSamples' sound_containers project,
    # undoes and redoes each edit, saves it and checks it reads back unchanged, then auditions it, moves a blend
    # parameter while it plays and stops it.
    sound_file="$(mktemp -d)/rehearsal.sound.json"
    smoke "smoke editor sound" "$log_dir/smoke-editor-sound.log" "$project_frames" sound_containers -- \
        ALPHAENGINE_EDITOR_SOUND_REHEARSAL="$sound_file"
    if ! grep -q "sound rehearsal: stopped; the sound was authored, saved and auditioned" \
        "$log_dir/smoke-editor-sound.log"; then
        record "smoke editor sound auditioned" FAIL "the sound was not authored, saved and auditioned"
    fi
    # The Rig Graph panel: the editor opens AlphaSamples' pointer rig, edits a node, undoes and redoes it, saves it
    # and checks it reopens unchanged, then plays the rig_graphs project and previews the rig on the robot.
    rig_file="$(mktemp -d)/rehearsal.rig.json"
    smoke "smoke editor rig graph" "$log_dir/smoke-editor-rig-graph.log" 400 rig_graphs -- \
        ALPHAENGINE_EDITOR_RIG_GRAPH_REHEARSAL="$rig_file"
    if ! grep -q "rig graph rehearsal: done; the rig was edited, saved, reopened unchanged and previewed" \
        "$log_dir/smoke-editor-rig-graph.log"; then
        record "smoke editor rig graph previewed" FAIL "the rig was not edited, saved, reopened and previewed"
    fi
    # The Audio Graph panel: the editor builds AlphaSamples' click from a new graph on the procedural_audio project,
    # undoes and redoes each edit, shows a compile error on the node it names, saves the graph and checks that it
    # reads back unchanged, compiles and is the content's click, then auditions it, moves its pitch and fires its
    # click while it plays and stops it.
    audio_graph_file="$(mktemp -d)/rehearsal.audiograph.json"
    smoke "smoke editor audio graph" "$log_dir/smoke-editor-audio-graph.log" "$project_frames" procedural_audio -- \
        ALPHAENGINE_EDITOR_AUDIO_GRAPH_REHEARSAL="$audio_graph_file"
    if ! grep -q "audio graph rehearsal: stopped; the graph was built, saved and auditioned" \
        "$log_dir/smoke-editor-audio-graph.log"; then
        record "smoke editor audio graph auditioned" FAIL "the graph was not built, saved and auditioned"
    elif [ ! -s "$audio_graph_file" ]; then
        record "smoke editor audio graph saved" FAIL "the rehearsal wrote no graph to $audio_graph_file"
    fi
    # The Particle Effect panel: the editor rebuilds each of AlphaSamples' particle effects from an empty one through
    # the panel's edits, saves it, checks that it reads back as the content's and plays it in the preview; with
    # synchronization validation.
    particle_dir="$(mktemp -d)"
    smoke "smoke editor particles" "$log_dir/smoke-editor-particles.log" 400 particles -- \
        "$sync_validation" ALPHAENGINE_EDITOR_PARTICLE_REHEARSAL="$particle_dir"
    if ! grep -q "particle rehearsal: every effect was rebuilt from an empty one and matches" \
        "$log_dir/smoke-editor-particles.log"; then
        record "smoke editor particles rebuilt" FAIL "the panel did not rebuild every particle effect to match"
    fi
    # The Lighting panel on a copy of the engine's window-lit room: the editor cancels a bake partway, then rebakes
    # the room in place, with synchronization validation; check_room.py holds the far wall and the sphere, lit by
    # the bake alone, to being brighter than before it.
    room="$log_dir/baked-room"
    rm -rf "$room"
    cp -r alpha/tests/fixtures/baked_room "$room"
    smoke_options=(--project "$room" --frame-time 0.0166667 --screenshot "$log_dir/room-unbaked.png")
    smoke "smoke editor room" "$log_dir/smoke-editor-room.log" 60 --
    smoke_options=(--project "$room" --frame-time 0.0166667 --screenshot "$log_dir/room-baked.png")
    smoke "smoke editor lighting" "$log_dir/smoke-editor-lighting.log" 400 -- \
        "$sync_validation" ALPHAENGINE_EDITOR_LIGHTING_REHEARSAL=1
    smoke_options=()
    if grep -q "lighting rehearsal: rebaked" "$log_dir/smoke-editor-lighting.log" &&
        python3 alpha/tests/fixtures/baked_room/check_room.py "$log_dir/room-unbaked.png" "$log_dir/room-baked.png" \
            > "$log_dir/check-room.log" 2>&1; then
        record "editor rebakes the room" pass "$(tr '\n' ' ' < "$log_dir/check-room.log")"
    else
        cat "$log_dir/check-room.log" 2>/dev/null
        record "editor rebakes the room" FAIL "see ${log_dir#"$repo_root"/}/smoke-editor-lighting.log"
    fi
    # The game with the editor's debug overlay drawn over it, on the default project.
    smoke_binary=AlphaOverlay smoke "smoke overlay" "$log_dir/smoke-overlay.log" "$project_frames" --
    for project in "${other_projects[@]}"; do
        smoke "smoke editor $project" "$log_dir/smoke-editor-$project.log" "$project_frames" "$project" --
        smoke "smoke editor $project play" "$log_dir/smoke-editor-$project-play.log" "$project_frames" "$project" -- \
            ALPHAENGINE_EDITOR_PLAY_REHEARSAL=1
    done
elif [ "$run_smoke" = 1 ]; then
    record "smoke" skip "nothing built"
fi

# ---- packaging ----------------------------------------------------------
# The editor builds a project into build-package/<folder> through its build rehearsal; the folder is then moved and
# its game run with no arguments, as a player on a clean machine would.
package_game() { # name project-path folder game [extra env...]
    local name=$1 project=$2 folder=$3 game=$4
    shift 4
    local out="$repo_root/build-package/$folder" moved="$repo_root/build-package/moved/$folder"
    if ! env VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json ALPHAENGINE_GRAPHICS_BACKEND=vulkan \
        SDL_AUDIO_DRIVER=dummy ALPHAENGINE_EDITOR_BUILD_REHEARSAL="$out" "$@" \
        xvfb-run -a ./Binaries/AlphaEditor --project "$project" --width 640 --height 360 \
        --frames 10 --fail-on-error > "$log_dir/package-$folder-build.log" 2>&1 || [ ! -f "$out.zip" ]; then
        grep -E '\[ERR\]|\[FTL\]|error' "$log_dir/package-$folder-build.log" | tail -20
        record "$name" FAIL "see build-logs/package-$folder-build.log"
        return
    fi
    rm -rf "$moved" && mkdir -p "$(dirname "$moved")" && mv "$out" "$moved"
    if (cd / && env VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
        ALPHAENGINE_GRAPHICS_BACKEND=vulkan SDL_AUDIO_DRIVER=dummy \
        xvfb-run -a "$moved/$game" --width 640 --height 360 --frames 60 --fail-on-error) \
        > "$log_dir/package-$folder-run.log" 2>&1; then
        record "$name" pass "built, moved and ran 60 frames"
    else
        grep -E '\[ERR\]|\[FTL\]' "$log_dir/package-$folder-run.log" | head -20
        record "$name" FAIL "see build-logs/package-$folder-run.log"
    fi
}
# Has the editor make a project of @kind from its template (the project
# rehearsal), builds and runs it as package_game does, then opens it in the
# editor again.
new_project() { # name kind folder game [extra env...]
    local name=$1 kind=$2 folder=$3 game=$4
    shift 4
    local parent="$repo_root/build-package/new-$kind"
    local project="$parent/rehearsal_game"
    rm -rf "$parent" && mkdir -p "$parent"
    if ! env VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json ALPHAENGINE_GRAPHICS_BACKEND=vulkan \
        SDL_AUDIO_DRIVER=dummy ALPHAENGINE_EDITOR_NEW_PROJECT="$parent" ALPHAENGINE_EDITOR_NEW_PROJECT_KIND="$kind" \
        xvfb-run -a ./Binaries/AlphaEditor --width 640 --height 360 --frames 10 --fail-on-error \
        > "$log_dir/new-$kind-create.log" 2>&1 || [ ! -f "$project/project.json" ]; then
        grep -E '\[ERR\]|\[FTL\]' "$log_dir/new-$kind-create.log" | tail -20
        record "$name" FAIL "see build-logs/new-$kind-create.log"
        return
    fi
    package_game "$name (built)" "$project" "$folder" "$game" "$@"
    if env VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
        ALPHAENGINE_GRAPHICS_BACKEND=vulkan SDL_AUDIO_DRIVER=dummy \
        xvfb-run -a ./Binaries/AlphaEditor --project "$project" --width 640 --height 360 --frames 60 \
        --fail-on-error > "$log_dir/new-$kind-reopen.log" 2>&1; then
        record "$name (reopened)" pass "the editor opened it again, 60 frames"
    else
        grep -E '\[ERR\]|\[FTL\]' "$log_dir/new-$kind-reopen.log" | head -20
        record "$name (reopened)" FAIL "see build-logs/new-$kind-reopen.log"
    fi
}
if [ "$package" = 1 ] && [ "$built" = 1 ]; then
    section "packaging"
    rm -rf "$repo_root/build-package"
    package_game "package crate" samples/projects/crate Crate AlphaPlayer
    package_game "package lua_sample (archive)" samples/projects/lua_sample LuaSample AlphaPlayer \
        ALPHAENGINE_EDITOR_BUILD_ARCHIVE=1
    package_game "package native_sample" samples/projects/native_sample NativeSample AlphaSamples \
        "ALPHAENGINE_EDITOR_BUILD_CMAKE_ARGUMENTS=-G Ninja -DALPHAENGINE_DIR=$repo_root/alpha ${launcher_args[*]}"
    new_project "new scripted project" scripted NewScripted AlphaPlayer
    new_project "new native project" native NewNative RehearsalGame \
        "ALPHAENGINE_EDITOR_BUILD_CMAKE_ARGUMENTS=-G Ninja ${launcher_args[*]}"
fi

# ---- summary ------------------------------------------------------------
section "summary"
printf '%s\n' "${summary[@]}"
if [ "$failed" = 1 ]; then
    echo "check.sh: FAILED"
    exit 1
fi
echo "check.sh: all checks passed"
