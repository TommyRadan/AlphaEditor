#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2015-2026 Tomislav Radanovic

# Opens AlphaSamples' native sample in the standalone editor built with the
# shared engine, plays it (the play rehearsal), and while it plays puts the
# second build of its game module library (next/, whose crate rain falls
# twice as fast) in place of the first, as a rebuild would: the editor's
# application reloads it into the running game. Checks that it reloaded,
# that the crate rain came back from the second build with the crates it had
# spawned, and that the editor exited cleanly.
#
#   scripts/check_editor_reload.sh [<binaries directory>] [launcher...]
#
# The binaries directory is where AlphaEditor and AlphaSamplesGameplay are
# (Binaries/ by default); a launcher (xvfb-run -a) runs the editor.

set -euo pipefail

directory="${1:-Binaries}"
shift || true
launcher=("$@")

case "$(uname -s)" in
    Linux) editor="${directory}/AlphaEditor"; library="AlphaSamplesGameplay.so" ;;
    Darwin) editor="${directory}/AlphaEditor"; library="AlphaSamplesGameplay.dylib" ;;
    *) editor="${directory}/AlphaEditor.exe"; library="AlphaSamplesGameplay.dll" ;;
esac
test -f "${directory}/${library}"
test -f "${directory}/next/${library}"

project="$(cd "$(dirname "$0")/.." && pwd)/samples/projects/native_sample"
log="$(mktemp)"
first="$(mktemp)"
cp "${directory}/${library}" "${first}"
# The first build goes back in place, whatever happens, for the runs after.
trap 'cp "${first}" "${directory}/${library}"; rm -f "${log}" "${first}"' EXIT

wait_for() {
    local pattern="$1" seconds="$2"
    echo "Waiting up to ${seconds} s for '${pattern}'"
    for _ in $(seq $((seconds * 4))); do
        if grep -Eq -- "${pattern}" "${log}"; then
            return 0
        fi
        if ! kill -0 "${pid}" 2>/dev/null; then
            break
        fi
        sleep 0.25
    done
    echo "Did not see '${pattern}':" >&2
    cat "${log}" >&2
    exit 1
}

ALPHAENGINE_EDITOR_PLAY_REHEARSAL=1 ${launcher[@]+"${launcher[@]}"} "${editor}" --project "${project}" \
    --width 640 --height 360 --frames "${RELOAD_FRAMES:-400}" --fail-on-error > "${log}" 2>&1 &
pid=$!

wait_for "native sample crate rain: speed 1" 120
wait_for "editor: play rehearsal: Play" 120
# Let it rain a moment, then put the second build in place: copied beside
# the library and renamed over it, so the editor's file watcher never sees
# it half written.
sleep 1
cp "${directory}/next/${library}" "${directory}/${library}.next"
mv -f "${directory}/${library}.next" "${directory}/${library}"
echo "Put the second build in place of ${library}"
wait_for "Module library 'AlphaSamplesGameplay' reloaded" 60
wait_for "native sample crate rain: speed 2" 30

status=0
wait "${pid}" || status=$?
grep -E "Module library|native sample crate rain|play rehearsal" "${log}"
if [ "${status}" -ne 0 ]; then
    echo "The editor exited with ${status}:" >&2
    cat "${log}" >&2
    exit 1
fi
spawned="$(grep -Eo 'native sample crate rain: speed 2, spawned [0-9]+' "${log}" | head -1 | awk '{print $NF}')"
if [ -z "${spawned}" ] || [ "${spawned}" -lt 1 ]; then
    echo "The reloaded crate rain started from ${spawned:-nothing} crates spawned, not the count it had" >&2
    exit 1
fi
echo "The editor reloaded AlphaSamplesGameplay while playing: the second build runs, with ${spawned} crates spawned"
