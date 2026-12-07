## Summary

A new `cutscene` project: a short cutscene authored as a sequence (`content/cutscenes/arrival.sequence.json`). The engine's sequence player plays it on the scene's nodes, which the sequence names (TommyRadan/AlphaEngine#581's runtime).

- A director script on the root (`content/scripts/cutscene/director.lua`) starts the root's `sequence_player` from Lua once the actor (`content/scripts/cutscene/actor.lua`) has spawned the robot model. It plays the sequence again two seconds after it ends.
- The sequence cuts to a camera that tracks the robot as it walks the path, playing the robot's walk and idle clips on its animator. It then cuts to a close shot of the stage, where a spotlight comes on, the trophy rises turning and the speaker plays.
- It emits `robot_arrived`, `trophy_shown` and `cutscene_done`, which the director logs. Once it ends, the game's own camera renders again.
- The engine pin moves to 8671e45 (TommyRadan/AlphaEngine#787) in a commit of its own, ahead of the content. CLAUDE.md describes the project.

Refs TommyRadan/AlphaEngine#581

## Verification

- [x] The project ran on the engine's consumer game for 900 frames with the Khronos validation layer and `--fail-on-error`, with no warnings or errors. The sequence played nine times, with its three events logged each time.
- [x] Screenshots at fixed frame times show the tracking shot, the cut to the close shot with the trophy raised, and the game camera back after the end.
- [x] The shader variants the run compiled are all in the engine's and the runner's manifests (`record_shader_variants.py --check --game projects/showcase`).
- [x] AlphaEditor's Sequencer rehearsal runs on this project: it authors a sequence, gives it to the root's player and plays it to its end in the game.
- [ ] CI green
