## Summary

Client prediction and lag compensation on top of replication (#605). A client's own player answers its input at once whatever the latency, the nodes it doesn't predict show smoothly as they were a moment ago, and the server tests a client's shot against what that client saw. AlphaSamples' `prediction` sample shows both at 150 ms of latency each way.

- **Prediction** (`runtime/replication/replication.hpp`):
  - A new authority, `predicted`, for a node the server decides from its owner's inputs. The `replicated` component's `authority` takes `"predicted"`.
  - Both sides share a simulation, `replicator::set_simulation(fn(node, input, delta))`.
  - The owning client hands each step's input to `client_replicator::input(node, values, delta)`. That runs the input through the simulation at once, with the delta rounded as the wire carries it, and sends it to the server with the inputs not yet acknowledged (up to 16, so a lost packet loses none).
  - The server runs each input once, in order, from the owner only, and no faster than real time (half a second of slack). An input out of range or ahead of time is acknowledged unrun.
  - Every snapshot of the node to its owner carries the last input the server ran. The client puts the node in the server's state and runs the later inputs again (reconciliation). It counts the reconciliations that moved the node (`corrections`, `largest_correction`).
- **Interpolation:**
  - Snapshots carry the server's time.
  - A client estimates the server's clock from the fastest snapshot (drifting later by 2 ms a second) and shows the position and rotation of the nodes it doesn't predict at its `view_time`: that clock less two snapshots and 25 ms (`set_interpolation_delay` to change it).
  - It interpolates between the snapshots around that time. A node that stood still while unsent gets a held sample, so it doesn't drift over the gap.
  - This replaces the first part's easing between snapshots.
- **Lag compensation:**
  - A node's `hit_radius` (a new `replicated` field; 0 means never hit) makes the server keep a second of its world positions.
  - `server_replicator::position_at(id, time)` reads one.
  - `raycast_at(time, origin, direction, max_distance, ignore)` tests a ray against the nodes' spheres as they were at a time in that second: the view time a client sent with its shot.
- **Lua** (`net_replicator`):
  - Prediction: `simulate(fn)`, `input(node, values, delta)`, `view_time()` and `set_interpolation_delay(seconds)`.
  - Lag compensation: `time()`, `position_at(node_or_id, time)` and `raycast_at(...)` (`{id, node, point, distance}`).
  - The statistics gain the input, correction and rewind counts.
  - A method on the wrong side raises.
  - Option reads go through the bindings' `field_or`.
- **Docs:** `runtime/CLAUDE.md`, the replication header's notes and the component list.

Closes #606

## Verification

- [x] `scripts/check.sh` on this branch rebased onto `master` c1d59fb8: SPDX lines, clang-format, the build (GCC, warnings as errors), clang-tidy, the unit tests, the minimal game's cook, the plugin manifests and the run-time files all pass.
  - The rebase conflicted only in `runtime/CLAUDE.md` and the bindings' `field_or`, which master already had.
- [x] The `debug-clang` preset (Clang 18 + libc++) with `ALPHAENGINE_WARNINGS_AS_ERRORS=ON`, before the rebase: `alpha_tests` builds, and all 1501 unit tests pass.
- [x] New unit tests, at 150 ms of simulated latency each way:
  - `tests/runtime/replication_tests.cpp`:
    - The owner's first input moves its node before the server hears of it. After a second of walking the client is there while the server is still behind. Then both agree, with 60 inputs predicted and run and no corrections.
    - Inputs for a node the client doesn't predict, or with a delta out of range, are refused.
    - A server wall the client doesn't know of is reconciled to: corrections are counted, and both end at the wall.
    - Inputs that claim twelve times real time are refused past the slack, and the client is corrected back.
    - A target crossing at 6 m/s shows on the client exactly where the server had it at the view time (within 5 cm), only moving forward. 80 shots at what the client saw all hit after the rewind, and all would have missed at the server's current time. `ignore` and the clamp to the window are checked too.
  - `tests/runtime/lua_api_tests.cpp`:
    - A script predicts its player and shoots by remote call with its view time: the first input moves it at once, 60 inputs, 0 corrections, and 60 of 60 rewound shots hit.
    - A server calling a client's method raises.
- [x] AlphaSamples' `prediction` project (the patch with this PR) on the engine's consumer game, 120 frames with the Khronos validation layer and `--fail-on-error`:
  - The client predicted 36 inputs, every one moving its player at once, with no corrections.
  - The server took 9 shots: 9 hit after the rewind, and 4 would have hit without it.
  - Again on the rebased tip: 42 inputs with no corrections, and 8 of 8 shots hit (5 without the rewind).
  - As two instances (`ALPHAENGINE_NET_ROLE=server` and `client`), both runs exited 0 (8 of 8 hits, 3 without the rewind).
- [x] AlphaSamples' `replication` project still passes on this (the interpolation changed): 33 nodes, largest snapshot 297 of 300 bytes.
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

n/a for the frame. Nothing replicates until a game makes a replicator. Snapshots gain four bytes for the server's time.

## Out of scope

- Smoothing a correction over a few frames instead of applying it at once. With a simulation that agrees on both sides there are none to smooth.
- Rewinding the physics world for hit tests: the rewind tests spheres at the kept positions, which covers shots at players and other moving targets.
- The dedicated server build (#607).
