## Summary

The second engine part of #605, on top of the first (the replication model, #810). A server and its clients call each other across the network, and scripts and native code get replication: Lua's `net.replicate` and `<alpha/networking.hpp>`. AlphaSamples' two-player `replication` sample follows on this.

- **Remote calls** (`runtime/replication/replication.hpp`, `replication::rpc_call`):
  - A call is a name (1 to 64 bytes), the node it is about (by network id; none for 0) and up to 16 field values.
  - It goes on the channel the caller picks: reliable (once, in order) or unreliable.
  - `server_replicator::call(client, node, name, arguments, delivery)` calls one client by id, or every client for 0, and returns how many it was queued for. `client_replicator::call(node, name, arguments, delivery)` calls the server.
  - Calls received wait for `replicator::receive_call` (at most 1024, the oldest dropped with a warning). Each carries the caller's client id (0 for the server) and the node, where this side has it.
  - What a call may do is the receiver's to decide: the server knows who called and who owns the node.
  - A call about a node with no network id yet, a name or arguments that aren't a call's, or a client that isn't there sends nothing.
  - Calls are counted in the replication statistics (`calls_sent`, `calls_received`).
- **Scene lifetime:** a replicator whose scene is unloaded does nothing more (`replicator::scene_loaded`), so a script can hold one past its scene.
- **Spawn parent:** a client makes the nodes the server spawned from a prefab under a parent of its choosing (`client_replicator::set_spawn_parent`, the scene's root by default). One process playing both sides uses it to keep the client's world beside the server's.
- **Settings:** the project's `networking.replication_rate_hz` (20) and `networking.replication_bytes_per_second` (16000) give the rate and per-client budget, which the hub hands out (`network_hub::replication`). The settings struct is its own small header, `runtime/replication/replication_settings.hpp`.
- **Lua** (`runtime/scripting/network_bindings.cpp`, documented in `api.lua`):
  - `net.replicate(server_or_client, scene, {rate_hz, bytes_per_second, parent})` makes a replicator over a server or client from `net.host` / `net.join`.
  - The replicator (`net_replicator`) has `call(node, name, arguments, {delivery, to})`, `receive()` (`{name, id, node, arguments, sender, delivery}`), `node(id)`, `id(node)`, `stats()` (with the server's `budget`), `is_server`, `open` and `close`.
  - Arguments are booleans, integers, numbers, strings, vectors and quaternions.
- **Public API:** `<alpha/networking.hpp>` adds `alpha::replication` (the replicators, `rpc_call`, the settings and the codec), `replicated_component` and `replication_authority`. `app/api_headers.cmake` lists the four replication headers.
- **Docs:** `runtime/CLAUDE.md` and the replication header's notes.

Refs #605

## Verification

- [x] `scripts/check.sh --samples <AlphaSamples with the replication sample> --demos` on this branch rebased onto `master` ea8ac4a9:
  - SPDX lines, clang-format, the GCC build (warnings as errors), clang-tidy, the unit tests, the minimal game's cook, the plugin manifests and the run-time files all pass.
  - Every project's smoke runs (the new `replication` project among them) pass with validation and synchronization validation, as do the cooked projects and the shader variants.
- [x] The `debug-clang` preset (Clang 18 + libc++) with `ALPHAENGINE_WARNINGS_AS_ERRORS=ON`: everything builds, and all 1496 unit tests pass.
- [x] New unit tests:
  - `tests/runtime/replication_tests.cpp`:
    - Calls carry a name, a node and arguments each way, reliable and unreliable, to one client or to all.
    - A call to a client that isn't there, an empty or long name, too many arguments or a node with no network id sends nothing.
    - A replicator whose scene is unloaded does nothing more.
    - A client makes spawned nodes under its spawn parent.
  - `tests/runtime/lua_api_tests.cpp`:
    - A script replicates its scene over a server to a client's additive scene and the two call each other, the arguments of every kind coming back as sent.
    - The node and id lookups agree on both sides.
    - The statistics show the budget.
    - A bad endpoint and a bad argument raise.
    - The api.lua stub test covers `net.replicate` and the `net_replicator` methods on a live handle.
  - `tests/runtime/networking_tests.cpp`: the project's replication rate and budget reach the hub.
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

n/a for the frame. Nothing replicates or calls until a game makes a replicator.

## Out of scope

- The two-player sample: AlphaSamples, on this.
- Client-side prediction and lag compensation (#606), and the dedicated server build (#607).
- Calling a script function of the call's name on its node: scripts take calls with `receive`, like the transport's messages, and decide what each may do.
