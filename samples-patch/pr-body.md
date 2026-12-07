## Summary

A new `network` project: a server and a client exchange reliable and unreliable messages on the engine's network transport, through Lua's `net` table, under the network its project simulates. That is 50 ms latency, 10 ms jitter, 10% of the packets lost and 2% duplicated each way, set in the project's `networking` settings along with its own key.

- **One script, two sides:** `content/scripts/network/link.lua`, on the scene's root, hosts a server and joins it in one process.
  - The server moves the orange ball and streams its position unreliably every frame; the client's blue ghost follows it, trailing by the latency and skipping lost packets.
  - The server sends 30 numbered events reliably, a few a frame. The client answers each with a numbered reply, reliably too, while it pings the server unreliably every frame.
  - A label shows each side's counts and the connection's round trip, loss and bandwidth.
- **The check:**
  - Each side logs an error at the first reliable message that arrives out of order or twice.
  - It also logs one when the run ends before every event and reply arrived, so a smoke run with `--fail-on-error` fails on a missed reliable message.
  - When they've all arrived, it logs once, with how many of the unreliable messages got through.
- **Two instances:** `ALPHAENGINE_NET_ROLE=server` or `client` runs one side only, on port 40404, so two instances of the game talk to each other (start the server first).
- **Pins:** the engine pin moves to 7f3f622 (the network hub and Lua's `net` table, TommyRadan/AlphaEngine#807) in a commit of its own, ahead of the content. CLAUDE.md describes the project.

Refs TommyRadan/AlphaEngine#604

## Verification

- [x] `scripts/check.sh --demos --engine <engine at 7f3f622>`: every step passes (118), including `smoke network` and `smoke network (sync)` at 120 frames each. Each run logged "all 30 reliable messages each way arrived once and in order", with the client hearing 9 of 11 and 10 of 12 positions.
- [x] As two instances on the engine's consumer game (`ALPHAENGINE_NET_ROLE=server` and `client`): both sides got every reliable message, and both runs exited 0.
- [x] A 3-frame run fails with "the run ended before every reliable message arrived (0 of 30 replies)".
- [x] The run's shader variants are in the engine's and the runner's manifests.
- [ ] CI green
