## Summary

The engine plays **sequences**: timelines for cutscenes and scripted moments. Until now a game scripted each piece by hand in `on_update`, with no file a tool could edit and no way to pose the scene at a given time. This is the engine's half of #581; AlphaEditor's Sequencer timeline and AlphaSamples' `cutscene` project build on it.

- **The asset:** a `.sequence.json` (`assets/sequence.hpp`). It holds a length and tracks bound to nodes by name:
  - `transform`: position, rotation and scale keys, interpolated linearly or eased (`"interpolation": "smooth"`), a rotation along the shortest arc;
  - `camera`: which camera node renders from a key on;
  - `active`: shows or hides the target;
  - `animation`: plays a clip on the target's animator, with a fade, looping or once;
  - `audio`: plays the target's audio source;
  - `event`: emits a named event.

  `parse_sequence` names the track and the reason for anything it refuses: an unknown type or field, a missing target, a key outside the length or missing what its kind needs. The asset database lists the file under the `sequence` importer, and the cook checks it. An `editor` field is left for tools.
- **The player:** `runtime::sequence_player_component`, registered as `"sequence_player"`: its sequence (an asset reference), `autoplay`, `loop` and `speed`. The engine's new `sequences` system advances every player each frame of game time, in the update stage after the scripts' updates (`engine_order::sequences`, 470), so a cutscene has the last word on the nodes it drives.
  - It poses the state tracks at its time. It fires the trigger keys its time passes, keys at 0 included.
  - A camera key raises the camera it names to `sequence_camera_priority` (1 << 16, below the editor's camera) with a cut, and puts the one it raised before back to its own priority.
  - Stopping, finishing, deactivating or destroying the player puts its camera back, so the game's camera renders again.
  - Players are collected before any is advanced, so a player can show and hide nodes, which a scene refuses during a pool walk, and a listener can add or remove players.
- **Events:** an event key goes out as a `runtime::sequence_event` on the event bus. The scripts hear it as the event it names (`events.on`), with `{sequence = <player node>, time = <key time>}` as the payload. An engine event's name is refused with a warning.
- **Lua:** a `sequence_player` component has `play()`, `pause()`, `stop()`, `seek(time)`, `time()`, `length()` and `is_playing()` (documented in `lua_behavior.hpp` and `api.lua`).
- **Tools:**
  - `runtime::pose_sequence(owner, sequence, time)` poses the transform and active tracks at a time without playing, and returns the camera the camera tracks name there. AlphaEditor's timeline scrubs with it.
  - `runtime::load_sequence` reads a sequence by GUID or path.
- **Public API:** `<alpha/components.hpp>` adds the player, the event, `load_sequence`, `sequence` and `parse_sequence`.

Refs #581

## Verification

- [x] `scripts/check.sh`: SPDX lines, clang-format, the build (warnings as errors), the unit tests (1323 cases), the minimal game's cook, the plugin manifests and the run-time files all pass.
  - clang-tidy's first run found three string concatenations in `assets/sequence.cpp`. After the fix, clang-tidy is clean on that file, and the full unit test run passes again on `master` (ff1d601).
- [x] New unit tests:
  - `tests/assets/sequence_tests.cpp`:
    - every track kind read, keys sorted by time;
    - each refusal and the track it names;
    - interpolation of each channel, linear and eased, skipping keys that don't hold the channel;
    - the keys a time passes, and the key in effect at a time;
    - the asset database's importer.
  - `tests/runtime/sequence_player_tests.cpp`:
    - a sequence added from Lua with `autoplay` moves a node, cuts camera A in and then B (each with a cut, A back to its own priority), and hides a node;
    - it emits events that a Lua listener hears with the player's node and the key's time;
    - it finishes holding its last pose, with the cameras put back, and fires its last event once;
    - played again it starts over; stopped, it is back at 0;
    - seeking poses at once without firing the earlier keys, a loop wraps, and `pose_sequence` returns the camera in effect;
    - the registration and `load_sequence`, including its errors.
- [x] AlphaSamples' new `cutscene` project ran on the consumer game (`tests/consumer/native_game`) for 900 frames with the Khronos validation layer and `--fail-on-error`: no warnings or errors, and the sequence played nine times through Lua with its three events logged each time.
  - Screenshots at fixed frame times show the tracking shot of the robot walking, the cut to the close shot with the trophy risen, and the game's camera back after the end.
  - The shader variants it compiled are all in the manifests (`record_shader_variants.py --check`).
- [ ] CI green, including the Windows (MSVC) builds

## Equivalence

n/a: a new asset, component and system. Nothing runs unless a scene has a `sequence_player`.

## Out of scope

- Curves other than linear and smoothstep (per-key tangents, Bézier handles), and blending two sequences.
- Sub-sequences (a track that plays another sequence) and properties keyed on arbitrary component fields (a light's intensity, a material parameter).
- Scrubbing audio and animation: `pose_sequence` poses the state tracks only, and the trigger tracks fire while playing.
- A sequence's camera blend (cuts only).
