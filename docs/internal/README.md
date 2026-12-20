# Internal: adding a feature

A feature merges only with all four:

1. An entry in `src/registry.c` with an honest class. Stub behavior is
   `STUB`; no emulation path is `IMPOSSIBLE`. Do not round up.
2. A telemetry counter in `BifrostTelemetry`, incremented where the
   emulation/stub actually runs, exported in the telemetry JSON.
3. A test whose id is the entry's `test_id`: host tier when host-verifiable,
   device tier when it needs Mali hardware. Sabotage tests must prove the
   guard refuses.
4. Regenerated docs: `node bin/bifrost.mjs docs` (CI runs `--check`).

Advertising code reads the registry and the active policy
(`bifrost_advertise_decision`). Never add a second feature list.
