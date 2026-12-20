# First porter receipt: Portify consumption contract

Portify is the first porter for the 1.1.0 Honest Core contract. What exists
and is proven on the Bifröst side:

- `bifrost report --device-report <file> --profile <name> --json` emits the
  schema-v1 report (verdict, per-feature effective class, rejections).
- `examples/portify/report-reader.mjs` consumes that report with no
  Bifröst-internal dependency and turns requirements
  (`feature:max_class`) into a proceed/blocked decision with reasons.
  Host tests run it against the synthetic G99 fixture report in both the
  proceed and blocked directions.
- The C SDK answers the same classes (`bifrost_query_feature`), proven equal
  to the CLI registry by host test.

What remains on the Portify side (separate repo, separate decision): wiring
the reader into Portify's doctor/verify lane and recording the receipt there.
Until a device report is captured from real Mali hardware, every fixture
report is labeled `synthetic` and no device claim is made from it.
