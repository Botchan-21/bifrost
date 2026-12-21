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

/* Timeline semaphore device gate (1.2.0): host signal/wait, GPU signal via
 * submit, queue wait on host signal, wait-any/all, timeout. This is the
 * gate that proves timeline_semaphore on real Mali hardware; until it has
 * been run on a physical device, the registry/docs state it as unproven.
 * Host results never claim this gate. */
test("device: timeline_device_gate passes on live Mali hardware (NOT run in host CI)", () => {
  const out = execFileSync(process.execPath, [CLI, "build", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  const raw = execFileSync(res.artifacts.bench.path,
    ["--timeline-test", res.artifacts.shim.path], { encoding: "utf8" });
  const data = JSON.parse(raw.trim().split("\n").pop());
  assert.equal(data.kind, "bifrost-timeline-device-test");
  assert.equal(data.ok, true, raw);
  for (const [checkName, passed] of Object.entries(data.checks)) {
    assert.equal(passed, true, `Expected timeline gate '${checkName}' to pass`);
  }
});

/* Registry test_ids proven by this device tier:
 * bcn_device_gates, copy2_device_gates, tbdr_device_gates,
 * timeline_device_gate (timeline_semaphore, once run on hardware) */

test('dynamic_device_gate: dynamic rendering vs classic + EDS + suspend/resume on real Mali (NOT run in host CI)', () => {
  execFileSync('node', ['bin/bifrost.mjs', 'build'], { cwd: ROOT, stdio: 'inherit' });
  const bench = path.join(ROOT, 'build', 'arm64-v8a', 'bifrost_bench');
  const shim = path.join(ROOT, 'build', 'arm64-v8a', 'libvkshim.so');
  assert.ok(fs.existsSync(bench), 'bifrost_bench built');
  assert.ok(fs.existsSync(shim), 'libvkshim.so built');
  const out = execFileSync(bench, ['--dynamic-rendering-test', shim], {
    cwd: ROOT, encoding: 'utf8',
  });
  const lines = out.trim().split('\n').filter((l) => l.trim().startsWith('{'));
  const result = JSON.parse(lines[lines.length - 1]);
  assert.equal(result.kind, 'bifrost-dynamic-rendering-device-test');
  assert.equal(result.ok, true, JSON.stringify(result));
  for (const [name, value] of Object.entries(result.checks)) {
    assert.equal(value, true, `dynamic rendering check ${name}`);
  }
});

/* Governor device gate (1.5.0): policy traces on device CPU + benchmark
 * protocol plan. Workload medians still require 3x5 measured runs fed to
 * `bifrost bench-protocol --input`; this gate does not claim them. */
test("device: governor_device_gate passes on live Mali hardware (NOT run in host CI)", () => {
  const out = execFileSync(process.execPath, [CLI, "build", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  const raw = execFileSync(res.artifacts.bench.path, ["--governor-test"], { encoding: "utf8" });
  const data = JSON.parse(raw.trim().split("\n").pop());
  assert.equal(data.kind, "bifrost-governor-device-test");
  assert.equal(data.ok, true, raw);
  for (const [checkName, passed] of Object.entries(data.checks)) {
    assert.equal(passed, true, `Expected governor gate '${checkName}' to pass`);
  }
});
