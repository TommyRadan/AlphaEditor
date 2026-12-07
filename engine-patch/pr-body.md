## Summary

The second and last engine part of #604. The network transport (#801) gets a place in the engine: a network hub that makes servers and clients with the project's settings and updates them every frame, Lua's `net` table to open them from scripts, and their bandwidth in the profiler and the frame statistics. AlphaSamples' `network` project, two ends of a game exchanging messages under a simulated bad network, follows on this.

- **The network hub** (`runtime/networking.hpp`, `engine::network`, `engine_services::network`, with `ALPHAENGINE_WITH_NETWORKING`):
  - Makes servers (`host`) and clients (`join`) with the project's `networking` settings, a new settings section:
    - `key`, the key both sides share, as 64 hex digits (or `ALPHAENGINE_NETWORK_KEY`). Without one, a fixed development key is used, with a warning; an invalid one is logged as an error.
    - `timeout_seconds`.
    - The conditions to simulate on what each side sends: `simulate_latency_ms`, `simulate_jitter_ms`, `simulate_loss_percent` and `simulate_duplicate_percent`, also set with `--net-latency`, `--net-jitter`, `--net-loss` and `--net-duplicates`.
  - Holds them weakly, so whoever opened one closes it by letting go; `quit`, after the script host's, closes the rest.
  - Updates them every frame on its own monotonic clock, in a new `network` system (update stage, order -150). That is before the scripts' updates, in real time, and also while the game is paused.
- **Lua's `net` table** (`runtime/scripting/network_bindings.cpp`, documented in `lua_behavior.hpp` and `api.lua`):
  - `net.host{address, port, max_clients}` and `net.join(address, {id})` open a server or a client, raising with the reason when they can't.
  - A server has `send`, `broadcast`, `receive` (`{peer, data, delivery}`), `poll` (clients connecting and leaving), `stats`, `set_conditions`, `disconnect` and `close`.
  - A client has `status`, `failure`, `send`, `receive`, `stats`, `set_conditions` and `close`.
  - Payloads are Lua strings (any bytes). A delivery is `"reliable"` (the default) or `"unreliable"`.
  - `net.totals()` sums the traffic of every open server and client.
- **Bandwidth in the profiler:** the profiler records counters, which it didn't before. `record_counter` / `PROFILE_COUNTER(name, value)` keep a ring of samples per counter, which `snapshot` copies and the Chrome trace exports as counter tracks. Each frame the hub records `net.sent_kbps`, `net.received_kbps`, `net.rtt_ms`, `net.packet_loss_percent` and `net.connections`.
- **Frame statistics:** each `--stats-out` line carries a `network` object while a server or client is open. `compare_capture.py` reports it rather than compares it, since it follows the sockets.
- **Public API:** `<alpha/networking.hpp>` adds `network_hub` and `network_totals`, so native game code opens servers and clients the way scripts do.
- **Docs:** the root, `core` and `runtime` CLAUDE.md.

Closes #604

## Verification

- [x] `scripts/check.sh` on this branch rebased onto `master` (9a5783d): SPDX lines, clang-format, the build (warnings as errors), clang-tidy, the unit tests, the minimal game's cook, the plugin manifests and the run-time files all pass.
  - An earlier run, before the rebase, found three clang-tidy findings in `network_bindings.cpp` and the api.lua stub test failing because it didn't know the `net` table yet. All four are fixed.
  - The full unit test suite also passed three more times in a row.
- [x] New unit tests:
  - `tests/runtime/networking_tests.cpp`: the project's key, timeout and simulated conditions reach the hub's servers and clients; a bad or missing key falls back to the development key; the hub's update carries messages; the totals and the `net.*` profiler counters fill in; a time that goes back is held; a client let go of leaves the hub; `quit` closes the server still held.
  - `tests/runtime/lua_api_tests.cpp`: a script hosts a server and joins it. The two exchange reliable and unreliable messages, and the connect event carries the client's id. A bad port, a bad delivery name and a closed client each raise their error.
  - The api.lua stub test now covers the `net` table and the server and client methods, on live handles, and skips the `net` table in a build without networking.
  - `tests/core/profiler_tests.cpp`: counters keep their samples in order, wrap their ring, stop while recording is off, export as counter events, honour a snapshot's start time, and clear.
- [x] AlphaSamples' new `network` project, on the engine's consumer game (`tests/consumer/native_game`):
  - 120 frames with the Khronos validation layer and `--fail-on-error`, under 50 ms latency, 10 ms jitter, 10% loss and 2% duplicates each way: all 30 reliable messages each way arrived once and in order, about 1.4 s after start. Some unreliable ones were lost (the client heard 10 of 12 positions, the server 8 of 12 pings).
  - As two instances (`ALPHAENGINE_NET_ROLE=server` and `client`): the same, with both runs exiting 0.
  - A 3-frame run fails with "the run ended before every reliable message arrived".
  - Its shader variants are in the manifests.
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

n/a for the frame. A frame with no server or client open runs the `network` system's empty update and records nothing. The `--stats-out` lines of such a run are unchanged, and so is the Chrome trace of a run without counters.

## Out of scope

- An editor view of the network counters: the editor's profiler panel doesn't draw counter tracks yet.
- Replication, prediction and lag compensation, and dedicated servers (#605, #606, #607).
- Secure connect tokens from a backend; clients make their own from the shared key, as in #801.
