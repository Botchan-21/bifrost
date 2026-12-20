# Contributing to Bifröst

## Ground rules

- Read `AGENTS.md` first: pure C11, 16 KB ELF alignment, version-script symbol
  hygiene, Valhall warp-16 shaders, and the verify steps are hard rules.
- **Honesty contract:** a feature may only be advertised if it has an entry in
  the capability registry (`src/registry.c`) with an emulation class, a
  telemetry counter, and a test. Adding a feature means adding all four, or it
  does not merge. Stub behavior is classified `STUB` and is never advertised
  in the default honest mode.
- Clean-room: read references for principles, write your own code. Imported
  code needs a compatible license recorded in `THIRD_PARTY.md` with its source
  commit. Never bundle vendor libraries.
- Tests are tiered: `npm test` is the host tier (no GPU) and must pass in CI;
  `npm run test:device` is the Mali hardware gate and is never claimed from
  host results.

## Developer Certificate of Origin

Contributions are accepted under the Developer Certificate of Origin 1.1.
Sign off every commit:

```
Signed-off-by: Your Name <your@email.example>
```

By signing off you certify that you wrote the contribution or otherwise have
the right to submit it under the MIT License, as described at
<https://developercertificate.org/>.
