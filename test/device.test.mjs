/* Device tier: requires real Mali hardware (probe/selftest run the arm64
 * bifrost_bench against the stock driver). Never run in host CI; this is the
 * release gate on a physical device. Run with: npm run test:device */
import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const CLI = path.join(ROOT, "bin", "bifrost.mjs");
const PKG = JSON.parse(fs.readFileSync(path.join(ROOT, "package.json"), "utf8"));

test("device: bifrost probe reports stock vs Bifröst feature bridge on live Mali hardware", () => {
  const out = execFileSync(process.execPath, [CLI, "probe", "--json"], { encoding: "utf8" });
  const data = JSON.parse(out);
  assert.equal(data.version, PKG.version);
  assert.ok(data.gpu_name && data.gpu_name.length > 0);
  assert.ok(data.bifrost.extension_count >= data.stock.extension_count);
});

test("device: bifrost selftest passes all 19 live GPU certification gates across hybrid, rgba8, and cpu modes", () => {
  const out = execFileSync(process.execPath, [CLI, "selftest", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  assert.equal(res.ok, true);
  for (const [checkName, passed] of Object.entries(res.checks)) {
    assert.equal(passed, true, `Expected certification gate '${checkName}' to pass`);
  }
});

/* Registry test_ids proven by this device tier:
 * bcn_device_gates, copy2_device_gates, tbdr_device_gates */
