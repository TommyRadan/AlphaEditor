## Summary

The first part of #604: a network transport, `core::net` (`core/net/transport.hpp`), on yojimbo. It sits behind a new feature option, `ALPHAENGINE_WITH_NETWORKING` (on by default), which leaves all of it out when off. The engine integration (a networking system, settings, the Lua API and bandwidth counters in the profiler) and AlphaSamples' two-instance sample follow in their own PRs.

- **Library:** yojimbo v1.9.1 (BSD-3), fetched `SYSTEM` and pinned by tag (`cmake/networking.cmake`). It carries netcode, reliable, serialize, tlsf and the libsodium subset it uses in its own tree, so nothing else is fetched. It is built here from an explicit file list, as the audio codecs are, so its build's global settings, samples and install rules stay out. It is linked privately into `alpha_core`, so no yojimbo header reaches an engine header, and it is listed in the installed package's dependencies.
- **Server and client:**
  - A `server` listens for up to `max_clients` clients on the address its clients reach it by. Port 0 takes a free port from the system.
  - A `client` connects with a connect token it makes from a `key` the two sides share (`random_key`, `key_to_hex`, `key_from_hex`). The server checks the token against its key, its address and the protocol id, and every packet after the handshake is encrypted (ChaCha20-Poly1305).
  - The client reports its `status` (connecting, connected, failed, disconnected) and the `failure` reason. The server reports clients connecting and leaving through `poll_event`.
- **Messages:**
  - `delivery::reliable`: exactly once, in order, resent until acknowledged. A payload past `inline_capacity` (1 KiB) goes as a block, fragmented across packets and resent fragment by fragment, up to `max_block_bytes` (256 KiB by default).
  - `delivery::unreliable`: at most `inline_capacity` bytes, sent once.
  - Packets past 1 KiB are fragmented and reassembled. `send` refuses a payload too large for its channel or a full queue instead of asserting.
- **Time and timeouts:** neither side reads a clock. `update(time)` sends what was queued, receives, and advances resends, timeouts and the simulator to the time given. A connection silent for `timeout_seconds` times out.
- **Simulated conditions and statistics:** `set_conditions` adds latency, jitter, loss and duplicated packets to what a side sends, at any time. `stats` gives a connection's round trip, jitter, loss, bandwidth sent, received and acknowledged, and its packet counts. The next PR shows these in the profiler and the frame statistics.
- **Logging:** yojimbo's log, and netcode's and reliable's, go to the engine's under the `net` category. Errors and failed asserts are logged as errors.
- **Build and docs:**
  - The feature is in `<alpha/config.hpp>` (`ALPHA_WITH_NETWORKING`, `alpha::config::networking`), `ALPHAENGINE_FEATURES` and the presets' feature sets (`features-minimal` leaves it out).
  - A public header, `<alpha/networking.hpp>` (`alpha::net`), is an `#error` without the feature, and `<alpha/alpha.hpp>` includes it when the feature is on.
  - CI's minimal Linux consumer build turns the feature off and checks that its executables carry no `core::net::` or `yojimbo::` symbol.
  - Documented in the root and `core` CLAUDE.md.

Refs #604

## Verification

- [x] `scripts/check.sh`: SPDX lines, clang-format, the build (warnings as errors), the unit tests (1375 cases), the minimal game's cook, the plugin manifests and the run-time files all pass.
  - clang-tidy's one finding (a decrement inside a condition in `transport.cpp`) is fixed, and clang-tidy is clean on the new files.
  - After rebasing onto `master` (f7ae36d), all unit tests pass again.
- [x] New unit tests, `tests/core/net_transport_tests.cpp`, over the loopback interface, with the time advanced by the test:
  - keys and their hexadecimal form;
  - a client connecting, both sides exchanging reliable and unreliable messages, the connect and disconnect events, and the statistics counting packets and bandwidth;
  - under 120 ms latency, 30 ms jitter, 25% loss and 5% duplicates both ways: 200 numbered reliable messages all arrive once and in order, only some unreliable ones arrive, and the round trip and loss show in the statistics;
  - a 100 KiB reliable payload arriving intact as a block under 10% loss, ahead of the message sent after it, and the size limits of each channel;
  - a token made with another key timing out, a full server denying a client, a silent client timing out on the server, and a stopped server ending its clients' connections;
  - invalid addresses, a client id of 0 and a port already taken, each refused with its reason.

  Three runs in a row all passed.
- [x] With `ALPHAENGINE_WITH_NETWORKING=OFF`, the engine configures without fetching yojimbo, and the unit tests build without the transport.
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

n/a: a new optional module. Nothing in the engine uses it yet, and a build with the feature off is the same as before.

## Out of scope

- The engine's networking system, its settings, the Lua API and the profiler's bandwidth counters (the next PR for #604), and AlphaSamples' two-instance sample.
- Secure connect tokens handed out by a backend: a client makes its own token from the shared key, so anyone holding the game's key can connect. Matchmaking and dedicated servers come with #607.
- Replication, prediction and lag compensation (#605, #606).
