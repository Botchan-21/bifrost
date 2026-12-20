#!/usr/bin/env node
/* First-porter consumption example (Portify): read a `bifrost report --json`
 * and turn feature classes into a doctor/verify decision. Portify can vendor
 * this logic; it depends only on the report schema, not on Bifröst internals.
 *
 * Usage: node examples/portify/report-reader.mjs <report.json>
 * Exit 0 = proceed, 1 = blocked with reasons, 2 = invalid input. */
import fs from "node:fs";

const RANK = { native: 0, exact: 1, variant: 2, approx: 3, stub: 4, impossible: 5 };

export function decide(report, requirements = []) {
  if (!report || report.kind !== "bifrost-report" || !Array.isArray(report.features)) {
    return { ok: false, code: 2, reasons: ["not a bifrost-report"] };
  }
  const byId = Object.fromEntries(report.features.map((f) => [f.id, f]));
  const reasons = [];
  for (const r of requirements) {
    const f = byId[r.id];
    if (!f) reasons.push(`unknown feature ${r.id}`);
    else if (RANK[f.class] > RANK[r.max_class]) {
      reasons.push(`${r.id}: need at most ${r.max_class}, device provides ${f.class} (${f.note})`);
    }
  }
  if (report.verdict === "not_supported") {
    for (const r of report.rejections ?? []) reasons.push(`${r.id}: ${r.reason}`);
  }
  return {
    ok: reasons.length === 0,
    code: reasons.length === 0 ? 0 : 1,
    verdict: report.verdict,
    synthetic: report.synthetic_device_report === true,
    reasons,
  };
}

const isMain = process.argv[1] && import.meta.url === new URL(`file://${process.argv[1]}`).href;
if (isMain) {
  const file = process.argv[2];
  if (!file) {
    console.error("usage: report-reader.mjs <report.json> [feature:max_class ...]");
    process.exit(2);
  }
  const report = JSON.parse(fs.readFileSync(file, "utf8"));
  const requirements = process.argv.slice(3).map((s) => {
    const [id, max_class] = s.split(":");
    return { id, max_class };
  });
  const decision = decide(report, requirements);
  console.log(JSON.stringify(decision, null, 2));
  process.exit(decision.code);
}
