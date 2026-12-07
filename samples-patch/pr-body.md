## Summary

A new project, `door_switch`, is a door-and-switch puzzle built entirely in visual scripts: graphs of events, flow and data that the engine turns into Lua as it loads them (engine #601's runtime).

- A crate falls onto a pressure plate. The plate's graph (`content/scripts/door_switch/plate.vscript.json`) counts what rests on it. It emits `plate_down` when the first thing arrives and `plate_up` when the last one leaves.
- The door's graph (`door.vscript.json`) remembers where the door stands. It slides the door up by its `lift` over `seconds` while the plate is down, then marks it open and logs "the door is open". When the plate is released it slides the door back down.
- The lamp's graph (`lamp.vscript.json`) finds the lamp's light by name and turns it on and off with the plate.

Each graph keeps its node positions for the editor's Visual Script panel. The scene is boxes, lights and a camera alone (`content/scenes/door_switch.scene.json`), and `CLAUDE.md` lists the project.

Refs TommyRadan/AlphaEngine#601

## Verification

- [x] On the engine with visual scripts, run headless on lavapipe with validation (`--fail-on-error`, 240 frames, 1/60 s steps), with no error or warning: the plate logs "the plate is down", the door "the door is open", and the screenshot shows the crate on the plate, the door raised above the lintel and the lamp lit.
- [ ] `scripts/check.sh --demos` and CI. The project needs the engine pin moved past the engine's visual script commit.

## Out of scope

- The editor's Visual Script panel, which edits these graphs and highlights their nodes as they run (AlphaEditor).
