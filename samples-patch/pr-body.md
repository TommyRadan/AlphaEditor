## Summary

#605's acceptance: a two-player sample that replicates players and physics objects with bounded bandwidth, checked headless. It is built on the engine's replication (TommyRadan/AlphaEngine, both parts of #605).

- **`projects/replication`**:
  - Two players and 30 physics crates are replicated from a server to a client.
  - It runs under 40 ms latency, 5 ms jitter and 5% loss each way, within `networking.replication_bytes_per_second` 6000 at 20 snapshots a second, so 300 bytes a snapshot.
  - The script on its root (`content/scripts/replication/arena.lua`) hosts a server and joins it in one process. The client's world is loaded beside the server's (`scenes/replication_mirror.scene.json`, 16 m along +y), and the client makes what the server spawns under it.
- **What it plays:**
  - The server simulates the crates (`prefabs/replication_crate.prefab.json`), drives the orange host round a circle and raises and lowers the lift, a level node both scenes place.
  - It spawns the blue guest for the client and gives the client ownership of it: the client drives it and the server takes its moves, so both players push the crates.
  - Every second the client asks the server, by a remote call, to shove the crates round its player. The server first checks that the caller owns that player, then shoves and answers.
- **What it checks:**
  - The client: it made every crate, both players and the lift, and had two shoves answered.
  - The server: the guest follows its owner, it took the shoves, no snapshot went over its 300-byte share, and no more bytes went than the budget allows over the run.
  - Each side logs once when it is done, with the bytes sent. It logs an error when the run ends before then or goes over the budget, so a smoke run with `--fail-on-error` fails on either.
- **Two instances:** `ALPHAENGINE_NET_ROLE=server` or `client` runs one side on port 40405, so two instances of the game play each other.
- `CLAUDE.md` lists the project.

Refs TommyRadan/AlphaEngine#605

## Verification

- [x] The engine's `scripts/check.sh --samples <this branch> --demos`, with the engine at both parts of #605 (master ea8ac4a9 with part 2): every project's smoke runs (`replication` among them) with validation and synchronization validation, the cooked projects and the shader variants all pass.
- [x] `replication` on the engine's consumer game, 120 frames with the Khronos validation layer and `--fail-on-error`:
  - The server sent 38 snapshots, 10976 bytes in 2.71 s (about 4000 B/s of the 6000 allowed). The largest snapshot was 298 bytes of 300, and 516 entries were deferred to later snapshots.
  - The client made all 33 nodes and had 2 shoves answered.
- [x] As two instances (`ALPHAENGINE_NET_ROLE=server` and `client`): both sides were done and both runs exited 0. The server sent 12005 bytes in 2.43 s, largest 295 of 300, and the client made 33 nodes.
- [ ] CI green

## Out of scope

- Moving the engine pin: a commit on this, once both engine parts of #605 are merged.
- Prediction and lag compensation (#606), dedicated servers (#607).
