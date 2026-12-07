## Summary

The first engine part of #605: the replication model and its wire form. A server's scene is mirrored to its clients node by node, for the nodes a new `replicated` component marks, in snapshots delta-compressed against what each client acknowledged and held within a per-client byte rate. RPCs and the Lua and `<alpha/...>` API follow in the next part, and AlphaSamples' two-player sample after that.

- **The `replicated` component** (`runtime/replication/replicated_component.hpp`, registered as `"replicated"` with `ALPHAENGINE_WITH_NETWORKING`):
  - `properties`: what is replicated. That is `position`, `rotation`, `scale`, `active`, and `<type>.<field>` for a field of a component or behaviour on the node (`rigidbody.linear_velocity`, say), instance fields included, with `script.<property>` for the node's Lua script. They are read and written through the engine's reflection (`replication::read_property`, `write_property`). Empty means `position, rotation`.
  - `authority` (`server` or `owner`) and `owner` (a client id).
  - `priority`, `relevancy` (a distance; 0 means always relevant) and `interpolate`.
  - The network id the server gives a node is not saved.
- **The wire form** (`runtime/replication/replication_codec.hpp`), device-free:
  - A byte writer and reader with variable-length and zig-zag integers.
  - Every kind of reflected field value, written with its kind, floats bit for bit.
  - `encode_delta` / `decode_delta`: a node's state as the values that differ from a baseline, after a bit mask of which ones.
  - Wrapping sequence-number comparison.
- **The server replicator** (`runtime/replication/replication.hpp`):
  - Gives each replicated node of its scene a network id.
  - `rate_hz` times a second, sends each connected client an unreliable snapshot of the relevant nodes that changed since the state that client last acknowledged. Each node goes as a delta against that state, which must be at most 32 snapshots old, else in full.
  - A node's first entry says how to make it: from its prefab (a node spawned at run time), or as the node of the same save key in the client's scene (a node the level placed). It also carries its owner and authority.
  - A node destroyed or out of relevancy is named as removed in every snapshot until one of them is acknowledged.
- **Bounded bandwidth:**
  - Each snapshot holds at most `bytes_per_second / rate_hz` bytes (16000 / 20 = 800 by default, and never past a message's inline capacity).
  - When the changed nodes don't fit, the ones that waited longest, scaled by their priority, go first and the rest wait for the next snapshot.
  - A node that didn't change costs nothing, and with nothing changed no snapshot is sent.
- **The client replicator:**
  - Makes the nodes it lacks and writes their properties, easing position and rotation over the time between snapshots.
  - Makes a dynamic rigidbody kinematic, so the server's simulation drives it.
  - Removes what is named removed: it destroys a spawned node and deactivates a node of its scene.
  - Drops snapshots older than one it applied.
  - Acknowledges each snapshot with the newest sequence number and a mask of the 32 before it. It keeps the last 64 states of each node, so it always holds the baseline a delta names.
  - An entry it cannot apply is counted and skipped, and the rest of the snapshot still applies.
- **Authority and relevancy:**
  - A node with `owner` authority is decided by its owning client, which sends its properties with each acknowledgement. The server takes them from that owner alone, sends them on to the others, and stops sending the node to its owner once the owner has it.
  - A node with a `relevancy` reaches a client while it is within that distance of a node the client owns (always, for a client that owns none). A node a client owns always reaches that client.
- **The transport and the hub:**
  - `core::net` gets a `message_filter` (`server::set_message_filter`, `client::set_message_filter`): it sees each message as `update` receives it and takes the ones it claims before they are queued. Replication messages start with two bytes of their own, so the game's `receive` never sees them.
  - `client::id()` is the id a client connected as.
  - `network_hub::replicate` holds a replicator weakly and updates it after the servers and clients each frame.
- **Docs:** the root, `core` and `runtime` CLAUDE.md, and the component list in `component_types.cpp`.

Refs #605

## Verification

- [x] `scripts/check.sh` on this branch (on `master` 7f3f6229): SPDX lines, clang-format, the build (warnings as errors), clang-tidy, the unit tests, the minimal game's cook, the plugin manifests and the run-time files.
  - The first run found one clang-tidy finding, a `std::move` of a trivially copyable component in a test. It is fixed.
- [x] `scripts/check.sh --samples <AlphaSamples main bfc14277> --demos`: every project's smoke runs, with validation and synchronization validation, the cooked projects and the shader variants all pass.
- [x] New unit tests:
  - `tests/runtime/replication_codec_tests.cpp`:
    - Integers round-trip, and small ones stay short.
    - A read past the end fails and stays failed.
    - Every kind of field value round-trips.
    - Floats compare bit for bit.
    - Bytes that aren't a value decode to nothing.
    - A delta carries only the changed values and decodes onto its baseline, a full state decodes without one and a delta doesn't, and a baseline of another count gets the full state.
    - Sequence numbers compare across the wrap.
    - The component's property list splits as documented.
  - `tests/runtime/replication_tests.cpp`, a server's and a client's scene in one process over loopback:
    - Properties read and write the transform, the active flag and component fields.
    - Level nodes reach the client's nodes of the same path, moves arrive as deltas, and a still scene stops sending.
    - The game's own messages still reach it.
    - With a 200-byte budget and 60 moving nodes, no snapshot exceeds 200 bytes, some entries wait, and every node arrives once they stop.
    - An owner-authority node follows its client, and a node with a relevancy distance leaves and comes back with the client's node.
    - A destroyed node is destroyed on the client.
    - A node the client can't make is counted while the rest arrive.
    - A prefab instance is made from its prefab on the client, with its owner and scale, and removed when destroyed.
    - With physics, the client's dynamic rigidbody becomes kinematic.
  - `tests/core/net_transport_tests.cpp`: a message filter takes what it claims on either side before `receive`, and without one everything is the game's again; `client::id()`.
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

n/a for the frame. Nothing replicates until a game makes a replicator. A server or client without one receives every message as before, and the hub's update does no more than it did.

## Out of scope

- RPCs, the Lua and `<alpha/...>` API, and the project settings for the rate and byte budget: the next part of #605.
- The two-player sample: AlphaSamples, after the next part.
- Client-side prediction and lag compensation (#606). Snapshots carry sequence numbers and clients keep a history of each node's states, which prediction can reconcile against.
- The dedicated server build (#607). The replicators need no window or renderer.
- A client spawning replicated nodes of its own: clients take part through the nodes the server gives them to own.
