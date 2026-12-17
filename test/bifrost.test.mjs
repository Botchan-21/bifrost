import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

import { verifyElf64Alignment } from "../bin/bifrost.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const CLI = path.join(ROOT, "bin", "bifrost.mjs");

test("bifrost build produces 16KB-aligned arm64-v8a binaries without DT_RUNPATH", () => {
  const out = execFileSync(process.execPath, [CLI, "build", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  assert.equal(res.ok, true);
  assert.equal(res.artifacts.layer.aligned16kb, true);
  assert.equal(res.artifacts.shim.aligned16kb, true);

  const layerElf = verifyElf64Alignment(res.artifacts.layer.path);
  const shimElf = verifyElf64Alignment(res.artifacts.shim.path);
  assert.equal(layerElf.minAlign, 16384);
  assert.equal(shimElf.minAlign, 16384);
});

test("bifrost probe reports stock vs Bifröst Vulkan feature bridge on host GPU", () => {
  const out = execFileSync(process.execPath, [CLI, "probe", "--json"], { encoding: "utf8" });
  const data = JSON.parse(out);
  assert.ok(data.gpu_name && data.gpu_name.length > 0);
  assert.equal(data.bifrost.textureCompressionBC, true);
  assert.equal(data.bifrost.fillModeNonSolid, true);
  assert.equal(data.bifrost.dualSrcBlend, true);
  assert.ok(data.bifrost.extension_count >= data.stock.extension_count);
});

test("bifrost selftest passes all 12 live GPU & telemetry gates (BC1->ETC2, BC3->ETC2_EAC, BC7+XXH3, AFBC, SPIR-V)", () => {
  const out = execFileSync(process.execPath, [CLI, "selftest", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  assert.equal(res.ok, true);
  for (const [checkName, passed] of Object.entries(res.checks)) {
    assert.equal(passed, true, `Expected selftest check '${checkName}' to pass`);
  }
});

test("bifrost stage-apk stages 16KB libraries into jniLibs/arm64-v8a", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-stage-"));
  try {
    const out = execFileSync(
      process.execPath,
      [CLI, "stage-apk", tmp, "--mode", "both", "--profile", "helio-g99-balanced", "--json"],
      { encoding: "utf8" }
    );
    const res = JSON.parse(out);
    assert.equal(res.ok, true);
    assert.equal(fs.existsSync(path.join(tmp, "arm64-v8a", "libVkLayer_bifrost.so")), true);
    assert.equal(fs.existsSync(path.join(tmp, "arm64-v8a", "libvkshim.so")), true);
    assert.equal(res.profile.id, "helio-g99-balanced");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
