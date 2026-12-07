## Summary

Designers without programming experience can now add logic. A **visual script** is a graph of events, flow and data in a `.vscript.json` file (`assets/visual_script.hpp`). The script host generates its Lua as it loads it, so it runs exactly as a Lua script does:
- attached as a `runtime::lua_behavior` (in a scene file, or with `node:add_script`);
- its variables are the script's properties, which a scene saves and the Inspector edits;
- it reloads when its file changes, under the same instruction budget and with the same error reports.

The graph:
- **Events** start a flow: `on_start`, `on_update`, `on_trigger_enter/exit`, `on_collision_enter`, and `on_event`, which listens to an event other scripts emit.
- **Flow** nodes run in turn: `branch`, `sequence`, `do_once`, `flip_flop`, `delay`, `set_variable`, `set_active`, `set_position`, `move_to` over time, `emit_event`, `play_audio`, `log`.
- **Data** nodes compute the values the flow reads: variables, constants, the script's node, nodes found by name, a node's name and position, comparisons, logic, math and vectors.

The generator checks the graph and names the node or variable an error is about (`"node 'id' ..."`), so a tool can mark it. `visual_script_node_types()` lists every node type with its fields, inputs and outputs for a tool's palette.

**Debugging while playing:** the generated code records the step at which each node last ran, in the instance. `lua_behavior::read_visual_script_trace()` reads that back for an editor.

The asset database lists the files under a `visual_script` importer, and the cook checks that each one generates.

Refs #601

## Verification

- [x] `scripts/check.sh`: SPDX lines, clang-format, the build (warnings as errors), clang-tidy, the unit tests, the cook of the minimal game, the plugin manifests and the run-time files.
- [x] New unit tests:
  - `tests/assets/visual_script_tests.cpp` covers:
    - the generated script's properties, hooks and timers;
    - every node type generating on its own, with identifiers as names;
    - errors naming the node or variable (unknown types, fields, inputs and outputs, a flow into a node that does not run, data cycles, bad names and defaults);
    - the asset database's importer.
  - `tests/runtime/lua_api_tests.cpp` covers:
    - a switch graph on a trigger plate and a door graph on another node, run on the engine's Lua fixture with physics: a box falls onto the plate, the plate's graph emits the event, the door's graph flips open and slides up by its offset, and each graph's trace shows its nodes ran in order and the other branch did not;
    - a graph that does not generate being logged with the node at fault and leaving its behaviour idle.
- [x] AlphaSamples' new `door_switch` project, built entirely in visual scripts, run on the consumer native game on lavapipe with validation (`--fail-on-error`, 240 frames): the plate logs "the plate is down", the door "the door is open", and the screenshot shows the door raised and the lamp lit.
- [ ] CI green, including the Windows (MSVC) builds

## Equivalence

n/a: a new kind of script. Lua scripts load and run as before; the host only generates the Lua of a file whose name ends in `.vscript.json`.

## Out of scope

- The editor's graph view and play-mode debugging (AlphaEditor, which closes #601), and the samples' `door_switch` project (AlphaSamples).
- A visual script's state in a save game: its variables are saved in a scene as properties, but it defines no `on_save` / `on_load`.
- Calling Lua functions or native code from a node, and loops other than through `delay`.
