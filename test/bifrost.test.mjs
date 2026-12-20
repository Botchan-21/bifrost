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

test("policy: honest mode hides stubs, compat mode advertises them (pipeline_sanitize_host)", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-policy-"));
  try {
    const src = path.join(tmp, "policy_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/bifrost.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
/* stubs for spoof_extensions.c externals not under test */
bool bifrost_bcn_intercept_copy_buffer_to_image(BifrostDeviceDispatch* d, BifrostCmdBufState* c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r) { (void)d;(void)c;(void)b;(void)i;(void)l;(void)n;(void)r; return false; }
void bifrost_bcn_on_queue_submit(BifrostDeviceDispatch* d, VkQueue q, uint32_t n, const VkCommandBuffer* c, VkFence f, VkFence* o) { (void)d;(void)q;(void)n;(void)c;(void)f;(void)o; }
BifrostCmdBufState* bifrost_get_cmdbuf_state(VkCommandBuffer c) { (void)c; return NULL; }
BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer c) { (void)c; return NULL; }
BifrostDeviceDispatch* bifrost_get_device_by_queue(VkQueue q) { (void)q; return NULL; }
bool bifrost_tbdr_intercept_swapchain_blit(BifrostDeviceDispatch* d, BifrostCmdBufState* c, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl, uint32_t n, const VkImageBlit* r, VkFilter f) { (void)d;(void)c;(void)a;(void)al;(void)b;(void)bl;(void)n;(void)r;(void)f; return false; }
int main(int argc, char** argv) {
    assert(argc == 2);
    setenv("BIFROST_SPOOF", argv[1], 1);
    bifrost_init_config_once();
    VkPhysicalDeviceFeatures feats; memset(&feats, 0, sizeof(feats));
    bifrost_spoof_features(&feats);
    printf("bc=%d dual=%d fill=%d logic=%d clamp=%d mode=%d\\n",
        feats.textureCompressionBC, feats.dualSrcBlend, feats.fillModeNonSolid,
        feats.logicOp, feats.depthClamp, (int)g_bifrost_cfg.spoof_mode);
    /* pure decision table */
    assert(bifrost_advertise_decision(BIFROST_CLASS_EXACT, BIFROST_SPOOF_HONEST, false));
    assert(bifrost_advertise_decision(BIFROST_CLASS_VARIANT, BIFROST_SPOOF_HONEST, false));
    assert(!bifrost_advertise_decision(BIFROST_CLASS_APPROX, BIFROST_SPOOF_HONEST, false));
    assert(bifrost_advertise_decision(BIFROST_CLASS_APPROX, BIFROST_SPOOF_HONEST, true));
    assert(!bifrost_advertise_decision(BIFROST_CLASS_STUB, BIFROST_SPOOF_HONEST, true));
    assert(bifrost_advertise_decision(BIFROST_CLASS_STUB, BIFROST_SPOOF_COMPAT, false));
    assert(!bifrost_advertise_decision(BIFROST_CLASS_IMPOSSIBLE, BIFROST_SPOOF_COMPAT, true));
    assert(!bifrost_advertise_decision(BIFROST_CLASS_EXACT, BIFROST_SPOOF_OFF, true));
    return 0;
}
`);
    const exe = path.join(tmp, "policy_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/registry.c"), path.join(ROOT, "src/telemetry.c"),
      path.join(ROOT, "src/spoof_extensions.c"), "-ldl", "-lm", "-o", exe], { encoding: "utf8" });
    const honest = execFileSync(exe, ["honest"], { encoding: "utf8" });
    assert.match(honest, /bc=1 dual=1 fill=0 logic=0 clamp=0 mode=0/, honest);
    const compat = execFileSync(exe, ["compat"], { encoding: "utf8" });
    assert.match(compat, /bc=1 dual=1 fill=1 logic=1 clamp=1 mode=1/, compat);
    const legacy = execFileSync(exe, ["1"], { encoding: "utf8" });
    assert.match(legacy, /fill=1 .* mode=1/, legacy);
    const off = execFileSync(exe, ["off"], { encoding: "utf8" });
    assert.match(off, /bc=0 dual=0 fill=0 logic=0 clamp=0 mode=2/, off);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("policy: bundled profiles declare honest/compat explicitly", () => {
  const prof = (n) => JSON.parse(fs.readFileSync(path.join(ROOT, "profiles", `${n}.json`), "utf8"));
  assert.equal(prof("helio-g99-balanced").env.BIFROST_SPOOF, "honest");
  assert.equal(prof("helio-g99-performance").env.BIFROST_SPOOF, "honest");
  assert.equal(prof("mali-compat-legacy").env.BIFROST_SPOOF, "compat");
});

import { validateDeviceReport, validateProfile, buildReport } from "../bin/bifrost.mjs";

const FIXTURE = JSON.parse(fs.readFileSync(path.join(ROOT, "test/fixtures/device-report-g99.json"), "utf8"));
const loadProfile = (n) => JSON.parse(fs.readFileSync(path.join(ROOT, "profiles", `${n}.json`), "utf8"));

test("report: bundled profiles and fixture validate against schema v1", () => {
  assert.deepEqual(validateDeviceReport(FIXTURE), []);
  for (const n of ["helio-g99-balanced", "helio-g99-performance", "mali-strict-compat", "mali-compat-legacy"]) {
    assert.deepEqual(validateProfile(loadProfile(n)), [], n);
    assert.equal(loadProfile(n).tested, null, `${n} must not claim device testing it has not had`);
  }
});

test("report: validators reject broken and privacy-leaking input", () => {
  assert.ok(validateDeviceReport({ ...FIXTURE, schema_version: 2 }).length > 0);
  assert.ok(validateDeviceReport({ ...FIXTURE, android_id: "x" }).some((e) => e.includes("privacy")));
  assert.ok(validateDeviceReport({ ...FIXTURE, micro_tests: [{ group: "g", status: "ok" }] }).length > 0);
  const bad = loadProfile("helio-g99-balanced");
  assert.ok(validateProfile({ ...bad, mode: "turbo" }).length > 0);
  assert.ok(validateProfile({ ...bad, requires: [{ id: "nope", max_class: "exact" }] }).length > 0);
  assert.ok(validateProfile({ ...bad, requires: [{ id: "depth_clamp", max_class: "impossible" }] }).length > 0);
  const { tested, ...noTested } = bad;
  assert.ok(validateProfile(noTested).length > 0);
});

test("report: impossible and honest-stub requirements are rejected with reasons", () => {
  const balanced = loadProfile("helio-g99-balanced");
  const ok = buildReport(FIXTURE, balanced);
  assert.equal(ok.verdict, "maybe");
  assert.equal(ok.synthetic_device_report, true);
  assert.equal(ok.features.find((f) => f.id === "extended_dynamic_state").class, "native");
  assert.equal(ok.features.find((f) => f.id === "timeline_semaphore").class, "impossible");

  const needsTimeline = { ...balanced, requires: [{ id: "timeline_semaphore", max_class: "variant" }] };
  const rejected = buildReport(FIXTURE, needsTimeline);
  assert.equal(rejected.verdict, "not_supported");
  assert.match(rejected.rejections[0].reason, /impossible/);

  const needsStubHonest = { ...balanced, requires: [{ id: "depth_clamp", max_class: "stub" }] };
  const stubRejected = buildReport(FIXTURE, needsStubHonest);
  assert.equal(stubRejected.verdict, "not_supported");
  assert.match(stubRejected.rejections[0].reason, /honest mode/);

  const legacy = buildReport(FIXTURE, loadProfile("mali-compat-legacy"));
  assert.equal(legacy.rejections.length, 0);
});

test("report: CLI renders porter/player report from fixture", () => {
  const out = execFileSync(process.execPath,
    [CLI, "report", "--device-report", path.join(ROOT, "test/fixtures/device-report-g99.json"),
     "--profile", "helio-g99-balanced", "--json"], { encoding: "utf8" });
  const report = JSON.parse(out);
  assert.equal(report.kind, "bifrost-report");
  assert.match(report.player_summary, /Maybe/);
});

test("sdk: public C API answers, rejects impossible policy, report parses", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-sdk-"));
  try {
    const src = path.join(tmp, "sdk_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/bifrost_sdk.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    BifrostHandle h = NULL;
    BifrostInitInfo bad = { sizeof(bad), 999u, NULL, NULL };
    assert(bifrost_init(&bad, &h) == BIFROST_ERROR_ABI_MISMATCH);
    BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
    assert(bifrost_init(&info, &h) == BIFROST_OK && h);
    BifrostFeatureInfo f = { sizeof(f), NULL, BIFROST_EMU_NATIVE, 0, NULL };
    assert(bifrost_query_feature(h, "timeline_semaphore", &f) == BIFROST_OK);
    assert(f.cls == BIFROST_EMU_IMPOSSIBLE);
    assert(bifrost_query_feature(h, "depth_clamp", &f) == BIFROST_OK);
    assert(f.cls == BIFROST_EMU_STUB);
    assert(bifrost_query_feature(h, "nope", &f) == BIFROST_ERROR_INVALID_ARGUMENT);
    uint32_t count = 0;
    assert(bifrost_enumerate_features(h, NULL, &count) == BIFROST_OK && count >= 20);
    const char* impossible_profile =
        "{\\"id\\":\\"x\\",\\"mode\\":\\"balanced\\",\\"env\\":{\\"BIFROST_SPOOF\\":\\"honest\\"},"
        "\\"requires\\":[{\\"id\\":\\"timeline_semaphore\\",\\"max_class\\":\\"variant\\"}],\\"tested\\":null}";
    assert(bifrost_set_policy(h, impossible_profile) == BIFROST_ERROR_FEATURE_IMPOSSIBLE);
    const char* stub_honest =
        "{\\"id\\":\\"x\\",\\"mode\\":\\"balanced\\",\\"env\\":{\\"BIFROST_SPOOF\\":\\"honest\\"},"
        "\\"requires\\":[{\\"id\\":\\"depth_clamp\\",\\"max_class\\":\\"stub\\"}],\\"tested\\":null}";
    assert(bifrost_set_policy(h, stub_honest) == BIFROST_ERROR_FEATURE_IMPOSSIBLE);
    const char* ok_profile =
        "{\\"id\\":\\"x\\",\\"mode\\":\\"balanced\\",\\"env\\":{\\"BIFROST_SPOOF\\":\\"honest\\",\\"BIFROST_ALLOW_APPROX\\":\\"bcn,dualsrc\\"},"
        "\\"requires\\":[{\\"id\\":\\"texture_compression_bc\\",\\"max_class\\":\\"approx\\"}],\\"tested\\":null}";
    assert(bifrost_set_policy(h, ok_profile) == BIFROST_OK);
    size_t len = 0;
    assert(bifrost_get_report(h, NULL, &len) == BIFROST_OK && len > 100);
    char* buf = (char*)malloc(len);
    assert(bifrost_get_report(h, buf, &len) == BIFROST_OK);
    printf("%s\\n", buf);
    free(buf);
    bifrost_shutdown(h);
    return 0;
}
`);
    const exe = path.join(tmp, "sdk_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "sdk/include")}`, `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/sdk.c"), path.join(ROOT, "src/registry.c"),
      path.join(ROOT, "src/telemetry.c"), "-ldl", "-lm", "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    const report = JSON.parse(out);
    assert.equal(report.kind, "bifrost-sdk-report");
    assert.equal(report.features.find((f) => f.id === "depth_clamp").class, "stub");
    /* SDK answers must match CLI registry answers. */
    const cli = loadRegistry();
    for (const f of report.features) {
      assert.equal(f.registry_class, cli.find((e) => e.id === f.id).class, f.id);
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("sdk: arm64 libbifrost_sdk.so exports exactly the public API, 16KB aligned", () => {
  const out = execFileSync(process.execPath, [CLI, "build", "--json"], { encoding: "utf8" });
  const res = JSON.parse(out);
  assert.ok(res.artifacts.sdk, "build must produce libbifrost_sdk.so");
  assert.equal(res.artifacts.sdk.aligned16kb, true);
  const syms = dynSymbols(res.artifacts.sdk.path).sort();
  assert.deepEqual(syms, [
    "bifrost_enumerate_features", "bifrost_get_report", "bifrost_init",
    "bifrost_query_feature", "bifrost_set_policy", "bifrost_shutdown",
  ]);
});

test("examples: query-only runs on host; all examples compile", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-examples-"));
  try {
    const cc = process.env.HOST_CC || "cc";
    const exe = path.join(tmp, "query_only");
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "sdk/include")}`, `-I${path.join(ROOT, "include")}`,
      path.join(ROOT, "examples/query_only.c"),
      path.join(ROOT, "src/sdk.c"), path.join(ROOT, "src/registry.c"),
      path.join(ROOT, "src/telemetry.c"), "-ldl", "-lm", "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /timeline_semaphore\s+impossible/);
    assert.match(out, /depth_clamp\s+stub/);
    /* Compile-check the device examples for arm64 (run needs real hardware). */
    const ndkCc = process.env.CC || "clang";
    for (const ex of ["shim_wrapper", "layer_triangle"]) {
      execFileSync(ndkCc, ["-std=c11", "-Wall", "-Wextra", "--target=aarch64-linux-android28",
        `-I${path.join(ROOT, "sdk/include")}`, `-I${path.join(ROOT, "include")}`,
        "-c", path.join(ROOT, `examples/${ex}.c`), "-o", path.join(tmp, `${ex}.o`)],
        { encoding: "utf8" });
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("stage-apk sdk mode stages SDK, header and profile manifest", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-stage-sdk-"));
  try {
    const out = execFileSync(process.execPath,
      [CLI, "stage-apk", tmp, "--mode", "sdk", "--profile", "helio-g99-balanced", "--json"],
      { encoding: "utf8" });
    const res = JSON.parse(out);
    assert.equal(fs.existsSync(path.join(tmp, "arm64-v8a", "libbifrost_sdk.so")), true);
    assert.equal(fs.existsSync(path.join(tmp, "bifrost_sdk.h")), true);
    const manifest = JSON.parse(fs.readFileSync(path.join(tmp, "bifrost-profile.json"), "utf8"));
    assert.equal(manifest.id, "helio-g99-balanced");
    assert.equal(manifest.env.BIFROST_SPOOF, "honest");
    assert.ok(res.profileManifest.endsWith("bifrost-profile.json"));
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("aar: Gradle Prefab module is declared for sdk/layer/shim arm64 only", () => {
  const gradle = fs.readFileSync(path.join(ROOT, "sdk/android/build.gradle"), "utf8");
  assert.match(gradle, /prefabPublishing true/);
  for (const mod of ["bifrost_sdk", "VkLayer_bifrost", "vkshim"]) assert.ok(gradle.includes(mod), mod);
  assert.match(gradle, /abiFilters "arm64-v8a"/);
  const ci = fs.readFileSync(path.join(ROOT, ".github/workflows/ci.yml"), "utf8");
  assert.match(ci, /assembleRelease/);
});

test("portify reader: proceed and blocked decisions from report fixture", async () => {
  const { decide } = await import("../examples/portify/report-reader.mjs");
  const report = buildReport(FIXTURE, loadProfile("helio-g99-balanced"));
  const ok = decide(report, [{ id: "texture_compression_bc", max_class: "approx" }]);
  assert.equal(ok.ok, true);
  assert.equal(ok.synthetic, true);
  const blocked = decide(report, [{ id: "timeline_semaphore", max_class: "variant" }]);
  assert.equal(blocked.ok, false);
  assert.match(blocked.reasons[0], /timeline_semaphore/);
});

test("timeline_core_host: monotonic counter, host wait/signal, timeout, wait-any/all, destroy with waiters, pool reuse", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-timeline-"));
  try {
    const src = path.join(tmp, "timeline_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/timeline.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static void* signal_later(void* arg) {
    BifrostTimeline* tl = (BifrostTimeline*)arg;
    usleep(50000);
    assert(bifrost_timeline_signal(tl, 5));
    return NULL;
}
static BifrostTimelineWaitResult g_wait_result;
static void* wait_forever(void* arg) {
    BifrostTimeline* tl = (BifrostTimeline*)arg;
    g_wait_result = bifrost_timeline_wait(tl, 100, UINT64_MAX);
    return NULL;
}

typedef struct FakeBackend { uint64_t next; int creates; int destroys; } FakeBackend;
static int fake_create(void* ctx, uint64_t* out) {
    FakeBackend* f = (FakeBackend*)ctx;
    f->creates++;
    *out = ++f->next;
    return 0;
}
static void fake_destroy(void* ctx, uint64_t h) {
    FakeBackend* f = (FakeBackend*)ctx;
    (void)h;
    f->destroys++;
}

int main(void) {
    /* initial value + counter query */
    BifrostTimeline* tl = bifrost_timeline_create(3);
    assert(tl && bifrost_timeline_counter(tl) == 3);
    assert(bifrost_timeline_wait(tl, 3, 0) == BIFROST_TL_OK);
    assert(bifrost_timeline_wait(tl, 4, 0) == BIFROST_TL_TIMEOUT);

    /* monotonicity: equal/lower signals rejected, counter unchanged */
    assert(!bifrost_timeline_signal(tl, 3));
    assert(!bifrost_timeline_signal(tl, 1));
    assert(bifrost_timeline_counter(tl) == 3);
    assert(bifrost_timeline_signal(tl, 4));
    assert(bifrost_timeline_counter(tl) == 4);

    /* host wait wakes on signal from another thread */
    pthread_t th;
    pthread_create(&th, NULL, signal_later, tl);
    assert(bifrost_timeline_wait(tl, 5, 5000000000ULL) == BIFROST_TL_OK);
    pthread_join(th, NULL);

    /* wait timeout actually elapses */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    assert(bifrost_timeline_wait(tl, 99, 30000000ULL) == BIFROST_TL_TIMEOUT);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    assert(elapsed_ms >= 25 && elapsed_ms < 2000);

    /* wait-any vs wait-all */
    BifrostTimeline* a = bifrost_timeline_create(0);
    BifrostTimeline* b = bifrost_timeline_create(0);
    BifrostTimeline* both[2] = { a, b };
    uint64_t vals[2] = { 1, 1 };
    assert(bifrost_timeline_wait_many(both, vals, 2, false, 0) == BIFROST_TL_TIMEOUT);
    assert(bifrost_timeline_signal(a, 1));
    assert(bifrost_timeline_wait_many(both, vals, 2, false, 0) == BIFROST_TL_OK);
    assert(bifrost_timeline_wait_many(both, vals, 2, true, 0) == BIFROST_TL_TIMEOUT);
    assert(bifrost_timeline_signal(b, 2));
    assert(bifrost_timeline_wait_many(both, vals, 2, true, 0) == BIFROST_TL_OK);
    assert(bifrost_timeline_wait_many(both, vals, 0, true, 0) == BIFROST_TL_INVALID);
    bifrost_timeline_destroy(a);
    bifrost_timeline_destroy(b);

    /* destroy with a pending waiter wakes it with DESTROYED, no UAF */
    BifrostTimeline* doomed = bifrost_timeline_create(0);
    pthread_create(&th, NULL, wait_forever, doomed);
    usleep(50000);
    bifrost_timeline_destroy(doomed);
    pthread_join(th, NULL);
    assert(g_wait_result == BIFROST_TL_DESTROYED);

    /* binary pool: reuse before create, discard destroys, stats track */
    FakeBackend fake = { 0, 0, 0 };
    BifrostBinaryBackend backend = { &fake, fake_create, fake_destroy };
    BifrostBinaryPool* pool = bifrost_binary_pool_create(backend);
    assert(pool);
    uint64_t h1 = bifrost_binary_pool_acquire(pool);
    uint64_t h2 = bifrost_binary_pool_acquire(pool);
    assert(h1 != 0 && h2 != 0 && h1 != h2 && fake.creates == 2);
    bifrost_binary_pool_release(pool, h1);
    uint64_t h3 = bifrost_binary_pool_acquire(pool);
    assert(h3 == h1 && fake.creates == 2); /* reused, not created */
    uint64_t created = 0, reused = 0, free_count = 0;
    bifrost_binary_pool_stats(pool, &created, &reused, &free_count);
    assert(created == 2 && reused == 1 && free_count == 0);
    bifrost_binary_pool_discard(pool, h2);
    assert(fake.destroys == 1);
    bifrost_binary_pool_release(pool, h3);
    bifrost_binary_pool_destroy(pool);
    assert(fake.destroys == 2); /* pooled handle destroyed with pool */

    bifrost_timeline_destroy(tl);
    printf("timeline core ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "timeline_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/timeline.c"), "-lpthread", "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /timeline core ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
