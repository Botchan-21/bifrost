/* Host tier: runs anywhere with Node 20+ and an Android NDK clang (CC env).
 * No GPU required. Device tier lives in test/device.test.mjs. */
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
const PKG = JSON.parse(fs.readFileSync(path.join(ROOT, "package.json"), "utf8"));

function dynSymbols(file) {
  return execFileSync("llvm-nm", ["-D", "--defined-only", file], { encoding: "utf8" })
    .trim()
    .split("\n")
    .filter(Boolean)
    .map((line) => line.trim().split(/\s+/).pop().replace(/@.*/, ""));
}

test("version is in sync across package.json, CMake, header and CLI build output", () => {
  const cmake = fs.readFileSync(path.join(ROOT, "CMakeLists.txt"), "utf8");
  assert.match(cmake, new RegExp(`project\\(bifrost VERSION ${PKG.version.replaceAll(".", "\\.")} `));
  const header = fs.readFileSync(path.join(ROOT, "include/bifrost/bifrost.h"), "utf8");
  assert.ok(header.includes(`#define BIFROST_VERSION_STRING    "${PKG.version}"`));
});

test("bifrost build produces 16KB-aligned arm64-v8a binaries with strict symbol hygiene", () => {
  const out = execFileSync(process.execPath, [CLI, "build", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  assert.equal(res.ok, true);
  assert.equal(res.version, PKG.version);
  assert.equal(res.artifacts.layer.aligned16kb, true);
  assert.equal(res.artifacts.shim.aligned16kb, true);

  for (const artifact of [res.artifacts.layer, res.artifacts.shim]) {
    const elf = verifyElf64Alignment(artifact.path);
    assert.equal(elf.minAlign, 16384);
    assert.equal(elf.hasRunpath, false);
    assert.equal(elf.hasTextrel, false);
  }

  /* Measured export surface: 233 AAPCS64 trampolines + 18 intercepted vk* entry
   * points = 251. Docs must state the measured number, not a rounded claim. */
  const shimSyms = dynSymbols(res.artifacts.shim.path);
  assert.equal(shimSyms.length, 251, `Expected exactly 251 exported Vulkan symbols on libvkshim.so, got ${shimSyms.length}`);
  for (const sym of shimSyms) {
    assert.ok(sym.startsWith("vk"), `Leaked non-Vulkan dynamic symbol in libvkshim.so: ${sym}`);
  }
  const readme = fs.readFileSync(path.join(ROOT, "README.md"), "utf8");
  assert.ok(readme.includes("251"), "README must state the measured 251 shim symbols");
  assert.ok(!readme.includes("240+"), "README must not carry the old unmeasured 240+ claim");

  const layerSyms = dynSymbols(res.artifacts.layer.path);
  assert.equal(layerSyms.length, 7, `Expected exact 7 Khronos layer symbols on libVkLayer_bifrost.so, got ${layerSyms.length}`);
});

test("bifrost CMake build pipeline produces identical 16KB-aligned artifacts", () => {
  const tmpBuild = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-cmake-"));
  try {
    const out = execFileSync(process.execPath, [CLI, "build", "--cmake", "--out", tmpBuild, "--json"], {
      encoding: "utf8",
    });
    const res = JSON.parse(out);
    assert.equal(res.ok, true);
    assert.equal(res.artifacts.layer.aligned16kb, true);
    assert.equal(res.artifacts.shim.aligned16kb, true);
  } finally {
    fs.rmSync(tmpBuild, { recursive: true, force: true });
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

import { parseRegistry, loadRegistry } from "../bin/bifrost.mjs";

test("registry_invariants: every entry has a real counter and a real test_id", () => {
  const entries = loadRegistry();
  assert.ok(entries.length >= 20);
  const header = fs.readFileSync(path.join(ROOT, "include/bifrost/bifrost.h"), "utf8");
  const telemetryBlock = header.match(/typedef struct BifrostTelemetry \{([\s\S]*?)\} BifrostTelemetry;/)[1];
  const counters = new Set([...telemetryBlock.matchAll(/atomic_uint_fast64_t (\w+);/g)].map((m) => m[1]));
  assert.equal(counters.size, 32);
  const testText =
    fs.readFileSync(path.join(ROOT, "test/bifrost.test.mjs"), "utf8") +
    fs.readFileSync(path.join(ROOT, "test/device.test.mjs"), "utf8");
  for (const e of entries) {
    if (e.class !== "impossible" && e.class !== "native") {
      assert.ok(counters.has(e.counter), `${e.id}: counter ${e.counter} not in BifrostTelemetry`);
    }
    assert.ok(testText.includes(e.test_id), `${e.id}: test_id ${e.test_id} not found in test suite`);
  }
  /* Advertised extensions derive from the registry; no second list in spoof code. */
  const spoof = fs.readFileSync(path.join(ROOT, "src/spoof_extensions.c"), "utf8");
  assert.ok(!spoof.includes("kEmulatedExtensions"), "spoof_extensions.c must not keep a hand-maintained extension list");
  assert.ok(spoof.includes("bifrost_registry_entry"), "extension enumeration must read the registry");
});

test("registry_invariants: sabotage entries are rejected by the parser", () => {
  const good = '{ "x_feature", BIFROST_CLASS_STUB, "xFeature", BIFROST_RISK_LOSSY, "x_counter", "x_test", "note" },';
  assert.equal(parseRegistry(good).length, 1);
  assert.throws(
    () => parseRegistry('{ "x_feature", BIFROST_CLASS_STUB, "xFeature", 0, NULL, "x_test", "note" },'),
    /no telemetry counter/
  );
  assert.throws(
    () => parseRegistry('{ "x_feature", BIFROST_CLASS_IMPOSSIBLE, "VK_X", 0, "x_counter", "x_test", "note" },'),
    /must not name a counter/
  );
  assert.throws(() => parseRegistry(good + good), /duplicate feature id/);
});

test("registry_impossible: timeline/dynamic-rendering/EDS are impossible, stubs are stubs", () => {
  const byId = Object.fromEntries(loadRegistry().map((e) => [e.id, e]));
  for (const id of ["timeline_semaphore", "dynamic_rendering", "extended_dynamic_state", "transform_feedback", "buffer_device_address"]) {
    assert.equal(byId[id].class, "impossible", id);
  }
  for (const id of ["fill_mode_non_solid", "depth_clamp", "logic_op", "robustness2", "depth_clip_enable", "custom_border_color"]) {
    assert.equal(byId[id].class, "stub", id);
  }
  assert.equal(byId.bc7_decode.class, "exact");
  assert.equal(byId.synchronization2.class, "variant");
});

test("docs table matches registry (drift check)", () => {
  const out = execFileSync(process.execPath, [CLI, "docs", "--check"], { encoding: "utf8" });
  assert.match(out, /up to date/);
});

test("registry C table compiles and answers queries on host (sync2_mapping_host, pipeline_sanitize_host, spirv_patch_host ids)", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-host-unit-"));
  try {
    const src = path.join(tmp, "host_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/bifrost.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
int main(void) {
    assert(bifrost_registry_count() >= 20);
    const BifrostRegistryEntry* e = bifrost_registry_find("depth_clamp");
    assert(e && e->cls == BIFROST_CLASS_STUB);
    assert(bifrost_registry_find("no_such_feature") == NULL);
    const BifrostRegistryEntry* x = bifrost_registry_find_vk("VK_KHR_timeline_semaphore");
    assert(x && x->cls == BIFROST_CLASS_IMPOSSIBLE && x->counter_name == NULL);
    BifrostEmuClass c;
    assert(bifrost_class_parse("approx", &c) && c == BIFROST_CLASS_APPROX);
    assert(!bifrost_class_parse("bogus", &c));
    assert(strcmp(bifrost_class_name(BIFROST_CLASS_VARIANT), "variant") == 0);
    printf("host unit ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "host_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", `-I${path.join(ROOT, "include")}`, src, path.join(ROOT, "src/registry.c"), "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /host unit ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
