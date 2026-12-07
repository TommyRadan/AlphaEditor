## Summary

#606's acceptance: at 150 ms of simulated latency, the local player moves responsively and hits register fairly, checked headless. It is built on the engine's prediction and lag compensation (TommyRadan/AlphaEngine, #606).

- **`projects/prediction`**:
  - A client's player and a shooting gallery at 150 ms latency each way, with 10 ms jitter and 2% loss.
  - The script on its root (`content/scripts/prediction/duel.lua`) hosts a server and joins it in one process. The client's world is beside the server's (`scenes/prediction_mirror.scene.json`, 16 m along +y).
- **Prediction:**
  - The client owns the blue player (`prefabs/prediction_player.prefab.json`, of `predicted` authority). It hands each frame's strafe to its replicator, which moves the player through the simulation both sides share at once.
  - The server runs the inputs and sends back the state the client reconciles to.
- **Lag compensation:**
  - The server sweeps three red targets (`prefabs/prediction_target.prefab.json`, with a hit radius of 0.5 m) at 4 to 6 m/s. The client shows them as they were at its view time.
  - Four times a second the client shoots at the nearest one it sees, sending its aim and view time. The server tests each shot against the targets as they were then and answers the hits.
- **What it checks:**
  - The client: every input moved its player at once, and the server never corrected it.
  - The server: at least 9 shots in 10 hit. It logs how many would have hit without the rewind.
  - Each side logs once when it is done, and an error otherwise, so a smoke run with `--fail-on-error` fails.
- **Two instances:** `ALPHAENGINE_NET_ROLE=server` or `client` runs one side on port 40406.
- `CLAUDE.md` lists the project.

Refs TommyRadan/AlphaEngine#606

## Verification

- [x] `prediction` on the engine's consumer game with #606, 120 frames with the Khronos validation layer and `--fail-on-error`:
  - The client predicted 36 inputs, every one at once, with 0 corrections.
  - The server took 9 shots: 9 hit after the rewind, and 4 would have hit without it.
- [x] As two instances: both runs exited 0. The server took 8 shots and all 8 hit (3 without the rewind); the client predicted 40 inputs with 0 corrections.
- [ ] CI green

## Out of scope

- Moving the engine pin: for the batch, once #606 is merged.
