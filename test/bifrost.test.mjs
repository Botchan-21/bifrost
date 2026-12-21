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

test("vendored VkStructureType values match Khronos spec literals", () => {
  /* Regression: timeline + dynamic-rendering sTypes were rotated in the
   * hand-rolled header; layer+harness shared the wrong macros so host
   * tests passed while the Mali driver misread every struct (device
   * gate 2026-12-21). Compare against spec literals, never macros. */
  const spec = {
    "VK_STRUCTURE_TYPE_APPLICATION_INFO": 0,
    "VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO": 1000157000,
    "VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO": 1000157001,
    "VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2": 1000337004,
    "VK_STRUCTURE_TYPE_BUFFER_COPY_2": 1000337006,
    "VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO": 12,
    "VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2": 1000337009,
    "VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER": 44,
    "VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2": 1000314001,
    "VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2": 1000146000,
    "VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO": 40,
    "VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO": 42,
    "VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO": 1000044004,
    "VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO": 1000314006,
    "VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO": 39,
    "VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO": 29,
    "VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2": 1000337000,
    "VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2": 1000337002,
    "VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2": 1000337001,
    "VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2": 1000337003,
    "VK_STRUCTURE_TYPE_DEPENDENCY_INFO": 1000314003,
    "VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO": 33,
    "VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO": 34,
    "VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO": 32,
    "VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO": 3,
    "VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO": 2,
    "VK_STRUCTURE_TYPE_FENCE_CREATE_INFO": 8,
    "VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2": 1000059002,
    "VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3": 1000360000,
    "VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO": 37,
    "VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO": 28,
    "VK_STRUCTURE_TYPE_IMAGE_BLIT_2": 1000337008,
    "VK_STRUCTURE_TYPE_IMAGE_COPY_2": 1000337007,
    "VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO": 14,
    "VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO": 1000147000,
    "VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER": 45,
    "VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2": 1000314002,
    "VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2": 1000146001,
    "VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2": 1000337010,
    "VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO": 15,
    "VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO": 1000117002,
    "VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO": 1,
    "VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO": 48,
    "VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO": 47,
    "VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE": 6,
    "VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO": 5,
    "VK_STRUCTURE_TYPE_MEMORY_BARRIER": 46,
    "VK_STRUCTURE_TYPE_MEMORY_BARRIER_2": 1000314000,
    "VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2": 1000146003,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT": 1000287002,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT": 1000287001,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT": 1000102000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES": 1000044003,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT": 1000267000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2": 1000059000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2": 1000059001,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT": 1000286000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT": 1000286001,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES": 1000094000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES": 1000314007,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES": 1000207000,
    "VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES": 1000207001,
    "VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO": 26,
    "VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO": 25,
    "VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO": 27,
    "VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO": 20,
    "VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO": 30,
    "VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO": 24,
    "VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO": 23,
    "VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO": 1000044002,
    "VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO": 18,
    "VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO": 19,
    "VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO": 22,
    "VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO": 1000044001,
    "VK_STRUCTURE_TYPE_RENDERING_INFO": 1000044000,
    "VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO": 43,
    "VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO": 38,
    "VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO": 1000053000,
    "VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2": 1000337005,
    "VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO": 31,
    "VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT": 1000287000,
    "VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO": 9,
    "VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO": 1000207005,
    "VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO": 1000314005,
    "VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO": 1000207002,
    "VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO": 1000207004,
    "VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO": 16,
    "VK_STRUCTURE_TYPE_SUBMIT_INFO": 4,
    "VK_STRUCTURE_TYPE_SUBMIT_INFO_2": 1000314004,
    "VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR": 1000001000,
    "VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO": 1000207003,
    "VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET": 35
  };
  const header = fs.readFileSync(path.join(ROOT, "include/vulkan/vulkan_core.h"), "utf8");
  const found = {};
  for (const m of header.matchAll(/\b(VK_STRUCTURE_TYPE_[A-Z0-9_]+)\s*=\s*(\d+)/g)) {
    if (!(m[1] in found)) found[m[1]] = Number(m[2]);
  }
  assert.deepEqual(found, spec);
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
  assert.equal(counters.size, 43);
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

test("registry_impossible: transform-feedback/BDA are impossible, stubs are stubs, timeline/dynamic/EDS are variant", () => {
  const byId = Object.fromEntries(loadRegistry().map((e) => [e.id, e]));
  assert.equal(byId.timeline_semaphore.class, "variant");
  assert.equal(byId.timeline_semaphore.counter, "timeline_submit_translations");
  assert.equal(byId.timeline_semaphore.test_id, "timeline_core_host");
  for (const id of ["transform_feedback", "buffer_device_address"]) {
    assert.equal(byId[id].class, "impossible", id);
  }
  assert.equal(byId.dynamic_rendering.class, "variant");
  assert.equal(byId.dynamic_rendering.counter, "dynamic_rendering_translations");
  assert.equal(byId.dynamic_rendering.test_id, "dynamic_core_host");
  assert.equal(byId.extended_dynamic_state.class, "variant");
  assert.equal(byId.extended_dynamic_state.counter, "eds_variant_pipelines_created");
  assert.equal(byId.extended_dynamic_state.test_id, "dynamic_core_host");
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
    assert(x && x->cls == BIFROST_CLASS_VARIANT && x->counter_name != NULL);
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
bool bifrost_timeline_submit_needs_translation(BifrostDeviceDispatch* d, uint32_t n, const BifrostTimelineSubmitDesc* s) { (void)d;(void)n;(void)s; return false; }
VkResult bifrost_timeline_queue_submit(BifrostDeviceDispatch* d, VkQueue q, uint32_t n, const BifrostTimelineSubmitDesc* s, VkFence f) { (void)d;(void)q;(void)n;(void)s;(void)f; return VK_SUCCESS; }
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
  assert.equal(ok.features.find((f) => f.id === "timeline_semaphore").class, "variant");

  const needsTimeline = { ...balanced, requires: [{ id: "timeline_semaphore", max_class: "variant" }] };
  const timelineOk = buildReport(FIXTURE, needsTimeline);
  assert.equal(timelineOk.rejections.length, 0);
  const needsDynamic = { ...balanced, requires: [{ id: "dynamic_rendering", max_class: "variant" }] };
  const dynamicOk = buildReport(FIXTURE, needsDynamic);
  assert.equal(dynamicOk.rejections.length, 0);
  const needsBda = { ...balanced, requires: [{ id: "buffer_device_address", max_class: "variant" }] };
  const rejected = buildReport(FIXTURE, needsBda);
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
int g_gov_callbacks = 0;
static void gov_cb(void* user, const BifrostGovernorRecommendation* r) {
    (void)user; (void)r; g_gov_callbacks++;
}
int main(void) {
    BifrostHandle h = NULL;
    BifrostInitInfo bad = { sizeof(bad), 999u, NULL, NULL };
    assert(bifrost_init(&bad, &h) == BIFROST_ERROR_ABI_MISMATCH);
    BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
    assert(bifrost_init(&info, &h) == BIFROST_OK && h);
    BifrostFeatureInfo f = { sizeof(f), NULL, BIFROST_EMU_NATIVE, 0, NULL };
    assert(bifrost_query_feature(h, "timeline_semaphore", &f) == BIFROST_OK);
    assert(f.cls == BIFROST_EMU_VARIANT);
    assert(bifrost_query_feature(h, "depth_clamp", &f) == BIFROST_OK);
    assert(f.cls == BIFROST_EMU_STUB);
    assert(bifrost_query_feature(h, "nope", &f) == BIFROST_ERROR_INVALID_ARGUMENT);
    uint32_t count = 0;
    assert(bifrost_enumerate_features(h, NULL, &count) == BIFROST_OK && count >= 20);
    const char* impossible_profile =
        "{\\"id\\":\\"x\\",\\"mode\\":\\"balanced\\",\\"env\\":{\\"BIFROST_SPOOF\\":\\"honest\\"},"
        "\\"requires\\":[{\\"id\\":\\"buffer_device_address\\",\\"max_class\\":\\"variant\\"}],\\"tested\\":null}";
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
    /* governor: callback fires on overload step-down (governor_sdk_host) */
    assert(bifrost_governor_set_mode(h, BIFROST_GOVERNOR_BALANCED) == BIFROST_OK);
    assert(bifrost_governor_set_mode(h, (BifrostGovernorMode)9) == BIFROST_ERROR_INVALID_ARGUMENT);
    extern int g_gov_callbacks;
    assert(bifrost_governor_set_callback(h, gov_cb, NULL) == BIFROST_OK);
    for (int i = 0; i < 600; i++) bifrost_governor_feed_frame(h, 8000, 0);
    for (int i = 0; i < 2400; i++) bifrost_governor_feed_frame(h, 25000, 0);
    BifrostGovernorRecommendation rec = { sizeof(rec) };
    assert(bifrost_governor_get_recommendation(h, &rec) == BIFROST_OK);
    assert(rec.level == 4 && rec.porter_advised_render_scale_permille == 600);
    assert(g_gov_callbacks >= 4);
    assert(bifrost_governor_set_thermal(h, BIFROST_THERMAL_CRITICAL, 50, 0) == BIFROST_OK);
    assert(bifrost_governor_get_recommendation(h, &rec) == BIFROST_OK);
    assert(rec.level == 5);
    bifrost_shutdown(h);
    return 0;
}
`);
    const exe = path.join(tmp, "sdk_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "sdk/include")}`, `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/sdk.c"), path.join(ROOT, "src/registry.c"),
      path.join(ROOT, "src/telemetry.c"), path.join(ROOT, "src/governor.c"), "-ldl", "-lm", "-o", exe], { encoding: "utf8" });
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
    "bifrost_enumerate_features", "bifrost_get_report",
    "bifrost_governor_feed_frame", "bifrost_governor_feed_present",
    "bifrost_governor_get_recommendation", "bifrost_governor_set_callback",
    "bifrost_governor_set_mode", "bifrost_governor_set_thermal",
    "bifrost_init", "bifrost_query_feature", "bifrost_set_policy",
    "bifrost_shutdown",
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
      path.join(ROOT, "src/telemetry.c"), path.join(ROOT, "src/governor.c"), "-ldl", "-lm", "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /timeline_semaphore\s+variant/);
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
  const blocked = decide(report, [{ id: "buffer_device_address", max_class: "variant" }]);
  assert.equal(blocked.ok, false);
  assert.match(blocked.reasons[0], /buffer_device_address/);
  const dynamicOk = decide(report, [{ id: "dynamic_rendering", max_class: "variant" }]);
  assert.equal(dynamicOk.ok, true);
  const timelineOk = decide(report, [{ id: "timeline_semaphore", max_class: "variant" }]);
  assert.equal(timelineOk.ok, true);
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
    nanosleep(&(struct timespec){0, 50000000}, NULL);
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
    nanosleep(&(struct timespec){0, 50000000}, NULL);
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

test("timeline_layer_host: shadow objects, host ops, submit wait/signal translation, binary passthrough", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-timeline-layer-"));
  try {
    const src = path.join(tmp, "timeline_layer_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/bifrost.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Fake driver: binary semaphores/fences are heap tokens, submits recorded. */
static int g_binary_created = 0, g_binary_destroyed = 0, g_submits = 0;
static VkSemaphore g_last_wait = VK_NULL_HANDLE, g_last_signal = VK_NULL_HANDLE;
static VkFence g_last_fence = VK_NULL_HANDLE;
static VkResult fake_CreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo* i, const VkAllocationCallbacks* a, VkSemaphore* out) {
    (void)d; (void)a;
    assert(i->pNext == NULL); /* type-create must be stripped for the driver */
    *out = (VkSemaphore)calloc(1, 8);
    g_binary_created++;
    return VK_SUCCESS;
}
static void fake_DestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks* a) {
    (void)d; (void)a; g_binary_destroyed++; free((void*)s);
}
static VkResult fake_CreateFence(VkDevice d, const VkFenceCreateInfo* i, const VkAllocationCallbacks* a, VkFence* out) {
    (void)d; (void)i; (void)a; *out = (VkFence)calloc(1, 8); return VK_SUCCESS;
}
static void fake_DestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks* a) {
    (void)d; (void)a; free((void*)f);
}
static VkResult fake_WaitForFences(VkDevice d, uint32_t n, const VkFence* f, VkBool32 all, uint64_t t) {
    (void)d; (void)n; (void)f; (void)all; (void)t; return VK_SUCCESS;
}
static VkResult fake_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* infos, VkFence fence) {
    (void)q;
    g_submits++;
    g_last_fence = fence;
    g_last_wait = VK_NULL_HANDLE; g_last_signal = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < n; i++) {
        if (infos[i].waitSemaphoreCount) g_last_wait = infos[i].pWaitSemaphores[0];
        if (infos[i].signalSemaphoreCount) g_last_signal = infos[i].pSignalSemaphores[0];
        assert(infos[i].pNext == NULL); /* no timeline submit info reaches driver */
    }
    return VK_SUCCESS;
}
static bool wait_counter(BifrostDeviceDispatch* dev, VkSemaphore sem, uint64_t want) {
    for (int i = 0; i < 200; i++) {
        uint64_t v = 0;
        if (bifrost_timeline_get_counter(dev, sem, &v) == VK_SUCCESS && v >= want) return true;
        nanosleep(&(struct timespec){0, 5000000}, NULL);
    }
    return false;
}

int main(void) {
    BifrostDeviceDispatch dev;
    memset(&dev, 0, sizeof(dev));
    dev.device = (VkDevice)(uintptr_t)0x1000;
    dev.is_mali = true;
    dev.has_native_timeline_semaphore = false;
    dev.CreateSemaphore = fake_CreateSemaphore;
    dev.DestroySemaphore = fake_DestroySemaphore;
    dev.CreateFence = fake_CreateFence;
    dev.DestroyFence = fake_DestroyFence;
    dev.WaitForFences = fake_WaitForFences;
    dev.QueueSubmit = fake_QueueSubmit;
    bifrost_timeline_device_init(&dev);
    assert(dev.timeline_ctx != NULL);
    VkQueue queue = (VkQueue)(uintptr_t)0x2000;

    /* timeline create: shadow object, no driver semaphore */
    VkSemaphoreTypeCreateInfo type_info = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 7 };
    VkSemaphoreCreateInfo create_info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type_info, 0 };
    VkSemaphore tl = VK_NULL_HANDLE;
    assert(bifrost_timeline_create_semaphore(&dev, &create_info, NULL, &tl) == VK_SUCCESS);
    assert(tl != VK_NULL_HANDLE && g_binary_created == 0);
    assert(bifrost_timeline_is_emulated(&dev, tl));
    uint64_t counter = 0;
    assert(bifrost_timeline_get_counter(&dev, tl, &counter) == VK_SUCCESS && counter == 7);

    /* binary create: real driver object, not emulated */
    VkSemaphoreCreateInfo binary_info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    VkSemaphore binary = VK_NULL_HANDLE;
    assert(bifrost_timeline_create_semaphore(&dev, &binary_info, NULL, &binary) == VK_SUCCESS);
    assert(g_binary_created == 1 && !bifrost_timeline_is_emulated(&dev, binary));

    /* host signal/wait through layer API, monotonicity enforced */
    VkSemaphoreSignalInfo sig = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, tl, 7 };
    assert(bifrost_timeline_signal_semaphore(&dev, &sig) == VK_ERROR_VALIDATION_FAILED_EXT);
    sig.value = 9;
    assert(bifrost_timeline_signal_semaphore(&dev, &sig) == VK_SUCCESS);
    VkSemaphoreWaitInfo wait_info = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &tl, (uint64_t[]){9} };
    assert(bifrost_timeline_wait_semaphores(&dev, &wait_info, 0) == VK_SUCCESS);
    wait_info.pValues = (uint64_t[]){10};
    assert(bifrost_timeline_wait_semaphores(&dev, &wait_info, 1000000) == VK_TIMEOUT);

    /* submit signaling timeline value 12: applied by waiter after fence */
    BifrostTimelineSemValue sig_op = { tl, 12, 0 };
    BifrostTimelineSubmitDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.signal_count = 1; desc.signals = &sig_op;
    assert(bifrost_timeline_submit_needs_translation(&dev, 1, &desc));
    VkFence app_fence = (VkFence)calloc(1, 8);
    assert(bifrost_timeline_queue_submit(&dev, queue, 1, &desc, app_fence) == VK_SUCCESS);
    assert(wait_counter(&dev, tl, 12));
    assert(g_last_signal == VK_NULL_HANDLE); /* timeline signal not sent to driver */

    /* submit waiting on unreached value 20: binary shadow wait reaches
     * driver, waiter signals the shadow after host signal. */
    BifrostTimelineSemValue wait_op = { tl, 20, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT };
    memset(&desc, 0, sizeof(desc));
    desc.wait_count = 1; desc.waits = &wait_op;
    assert(bifrost_timeline_queue_submit(&dev, queue, 1, &desc, VK_NULL_HANDLE) == VK_SUCCESS);
    VkSemaphore shadow = g_last_wait;
    assert(shadow != VK_NULL_HANDLE && shadow != tl && shadow != binary);
    int submits_before = g_submits;
    sig.value = 20;
    assert(bifrost_timeline_signal_semaphore(&dev, &sig) == VK_SUCCESS);
    for (int i = 0; i < 200 && g_last_signal != shadow; i++) nanosleep(&(struct timespec){0, 5000000}, NULL);
    assert(g_last_signal == shadow); /* waiter signaled the shadow */
    assert(g_submits > submits_before);

    /* already-reached wait is dropped: no shadow wait reaches driver */
    wait_op.value = 20;
    assert(bifrost_timeline_queue_submit(&dev, queue, 1, &desc, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(g_last_wait == VK_NULL_HANDLE);

    /* binary-only batch needs no translation */
    BifrostTimelineSemValue binary_wait = { binary, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT };
    memset(&desc, 0, sizeof(desc));
    desc.wait_count = 1; desc.waits = &binary_wait;
    assert(!bifrost_timeline_submit_needs_translation(&dev, 1, &desc));

    /* destroy: timeline handled by layer, binary by driver */
    assert(bifrost_timeline_destroy_semaphore(&dev, tl));
    assert(!bifrost_timeline_destroy_semaphore(&dev, binary));
    dev.DestroySemaphore(dev.device, binary, NULL);
    free((void*)app_fence);
    bifrost_timeline_device_destroy(&dev);
    assert(dev.timeline_ctx == NULL);
    printf("timeline layer ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "timeline_layer_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/timeline.c"), path.join(ROOT, "src/timeline_layer.c"),
      path.join(ROOT, "src/registry.c"), path.join(ROOT, "src/telemetry.c"),
      path.join(ROOT, "src/handle_map.c"), "-lpthread", "-ldl", "-lm", "-o", exe],
      { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /timeline layer ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("dynamic_core_host: render-pass/framebuffer cache, eviction, pins, EDS key distinctness and bound", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-dynamic-"));
  try {
    const src = path.join(tmp, "dynamic_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/dynamic.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Fake backend: handles are counters; last descriptor is recorded. */
static uint64_t g_next = 100;
static int g_rp_created = 0, g_rp_destroyed = 0, g_fb_created = 0, g_fb_destroyed = 0;
static BifrostDynRenderingDesc g_last_desc;
static int fake_create_rp(void* ctx, const BifrostDynRenderingDesc* desc, uint64_t* out) {
    (void)ctx; g_last_desc = *desc; g_rp_created++; *out = g_next++; return 0;
}
static void fake_destroy_rp(void* ctx, uint64_t h) { (void)ctx; (void)h; g_rp_destroyed++; }
static int fake_create_fb(void* ctx, uint64_t rp, const uint64_t* views, uint32_t n,
                          uint32_t w, uint32_t hgt, uint32_t layers, uint64_t* out) {
    (void)ctx; (void)rp; (void)views; (void)n; (void)w; (void)hgt; (void)layers;
    g_fb_created++; *out = g_next++; return 0;
}
static void fake_destroy_fb(void* ctx, uint64_t h) { (void)ctx; (void)h; g_fb_destroyed++; }

static BifrostDynRenderingDesc base_desc(void) {
    BifrostDynRenderingDesc d;
    memset(&d, 0, sizeof(d));
    d.layer_count = 1;
    d.color_count = 1;
    d.colors[0].format = 44; /* B8G8R8A8_UNORM */
    d.colors[0].samples = 1;
    d.colors[0].load_op = BIFROST_LOAD_OP_CLEAR;
    d.colors[0].store_op = BIFROST_STORE_OP_STORE;
    d.colors[0].layout = 2; /* COLOR_ATTACHMENT_OPTIMAL */
    d.depth.format = 126; /* D32_SFLOAT */
    d.depth.samples = 1;
    d.depth.load_op = BIFROST_LOAD_OP_CLEAR;
    d.depth.store_op = BIFROST_STORE_OP_DONT_CARE;
    d.depth.stencil_load_op = BIFROST_LOAD_OP_DONT_CARE;
    d.depth.stencil_store_op = BIFROST_STORE_OP_DONT_CARE;
    d.depth.layout = 3; /* DEPTH_STENCIL_ATTACHMENT_OPTIMAL */
    return d;
}

int main(void) {
    BifrostDynBackend backend = { NULL, fake_create_rp, fake_destroy_rp,
                                  fake_create_fb, fake_destroy_fb };
    BifrostDynCache* cache = bifrost_dyn_cache_create(backend, 2, 2);
    assert(cache);

    /* miss then hit on identical descriptor */
    BifrostDynRenderingDesc d = base_desc();
    uint64_t rp1 = bifrost_dyn_cache_render_pass(cache, &d);
    assert(rp1 != 0 && g_rp_created == 1);
    assert(g_last_desc.color_count == 1 && g_last_desc.depth.format == 126);
    uint64_t rp1b = bifrost_dyn_cache_render_pass(cache, &d);
    assert(rp1b == rp1 && g_rp_created == 1);
    bifrost_dyn_cache_unpin_rp(cache, rp1);
    bifrost_dyn_cache_unpin_rp(cache, rp1b);

    /* every key field distinguishes: load/store/format/samples/layout/
     * resolve/viewMask/layerCount/depth ops */
    BifrostDynRenderingDesc v;
    v = d; v.colors[0].load_op = BIFROST_LOAD_OP_LOAD;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.colors[0].store_op = BIFROST_STORE_OP_DONT_CARE;
    uint64_t rp_store = bifrost_dyn_cache_render_pass(cache, &v);
    assert(rp_store != rp1);
    v = d; v.colors[0].format = 37;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.colors[0].samples = 4; v.depth.samples = 4;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.colors[0].layout = 1;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.colors[0].resolve_mode = 2; v.colors[0].resolve_format = 44; v.colors[0].resolve_layout = 2;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.view_mask = 0x3;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.layer_count = 2;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.depth.stencil_load_op = BIFROST_LOAD_OP_LOAD;
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);
    v = d; v.color_count = 2; v.colors[1] = v.colors[0];
    assert(bifrost_dyn_cache_render_pass(cache, &v) != rp1);

    /* suspend forces STORE, resume forces LOAD; NONE becomes DONT_CARE */
    v = d; v.flags = BIFROST_RENDERING_SUSPENDING; v.colors[0].store_op = BIFROST_STORE_OP_DONT_CARE;
    bifrost_dyn_cache_render_pass(cache, &v);
    assert(g_last_desc.colors[0].store_op == BIFROST_STORE_OP_STORE);
    v = d; v.flags = BIFROST_RENDERING_RESUMING; v.colors[0].load_op = BIFROST_LOAD_OP_DONT_CARE;
    bifrost_dyn_cache_render_pass(cache, &v);
    assert(g_last_desc.colors[0].load_op == BIFROST_LOAD_OP_LOAD);
    v = d; v.colors[0].load_op = BIFROST_LOAD_OP_NONE; v.colors[0].store_op = BIFROST_STORE_OP_NONE;
    bifrost_dyn_cache_render_pass(cache, &v);
    assert(g_last_desc.colors[0].load_op == BIFROST_LOAD_OP_DONT_CARE);
    assert(g_last_desc.colors[0].store_op == BIFROST_STORE_OP_DONT_CARE);

    /* separate stencil folds into depth on format match, refused on mismatch */
    v = d; v.depth.format = 130; v.stencil.format = 130;
    v.stencil.stencil_load_op = BIFROST_LOAD_OP_CLEAR;
    assert(bifrost_dyn_normalize_desc(&v));
    assert(v.stencil.format == 0 && v.depth.stencil_load_op == BIFROST_LOAD_OP_CLEAR);
    v = d; v.stencil.format = 127;
    assert(!bifrost_dyn_normalize_desc(&v));
    v = d; v.color_count = BIFROST_DYN_MAX_COLOR_ATTACHMENTS + 1;
    assert(!bifrost_dyn_normalize_desc(&v));

    /* framebuffer cache: hit/miss on views and extent */
    uint64_t views[2] = { 11, 12 };
    uint64_t fb1 = bifrost_dyn_cache_framebuffer(cache, rp1, views, 2, 64, 64, 1);
    assert(fb1 != 0);
    int fb_created_before = g_fb_created;
    assert(bifrost_dyn_cache_framebuffer(cache, rp1, views, 2, 64, 64, 1) == fb1);
    assert(g_fb_created == fb_created_before);
    views[1] = 13;
    assert(bifrost_dyn_cache_framebuffer(cache, rp1, views, 2, 64, 64, 1) != fb1);
    views[1] = 12;
    assert(bifrost_dyn_cache_framebuffer(cache, rp1, views, 2, 32, 64, 1) != fb1);

    BifrostDynCacheStats stats;
    bifrost_dyn_cache_stats(cache, &stats);
    assert(stats.rp_hits >= 1 && stats.fb_hits >= 1);
    assert(stats.rp_created == (uint64_t)g_rp_created);
    bifrost_dyn_cache_destroy(cache);
    assert(g_rp_destroyed == g_rp_created && g_fb_destroyed == g_fb_created);

    /* bounded eviction respects pins: capacity 1, pinned entry survives */
    g_rp_created = g_rp_destroyed = 0;
    BifrostDynCache* small = bifrost_dyn_cache_create(backend, 1, 1);
    uint64_t pinned = bifrost_dyn_cache_render_pass(small, &d);
    v = d; v.colors[0].format = 37;
    uint64_t other = bifrost_dyn_cache_render_pass(small, &v);
    assert(other != pinned);
    /* both pinned: bound exceeded rather than evicting a pinned pass */
    bifrost_dyn_cache_stats(small, &stats);
    assert(stats.rp_entries == 2 && g_rp_destroyed == 0);
    bifrost_dyn_cache_unpin_rp(small, pinned);
    bifrost_dyn_cache_unpin_rp(small, other);
    bifrost_dyn_cache_stats(small, &stats);
    assert(stats.rp_entries == 1 && stats.rp_evictions == 1 && g_rp_destroyed == 1);
    bifrost_dyn_cache_destroy(small);
    assert(g_rp_destroyed == g_rp_created);

    /* EDS key: unset fields take baked values; non-dynamic fields ignored */
    BifrostEdsState baked, state;
    bifrost_eds_state_reset(&baked);
    baked.cull_mode = 2; baked.front_face = 1; baked.primitive_topology = 3;
    baked.viewport_count = 1; baked.scissor_count = 1;
    baked.depth_test_enable = 1; baked.depth_write_enable = 1; baked.depth_compare_op = 1;
    bifrost_eds_state_reset(&state);
    uint32_t mask = BIFROST_EDS_CULL_MODE | BIFROST_EDS_FRONT_FACE |
                    BIFROST_EDS_DEPTH_COMPARE_OP;
    BifrostEdsKey k1, k2;
    bifrost_eds_make_key(&state, &baked, mask, &k1);
    state.cull_mode = 2; state.set_mask |= BIFROST_EDS_CULL_MODE;
    state.primitive_topology = 4; state.set_mask |= BIFROST_EDS_PRIMITIVE_TOPOLOGY;
    bifrost_eds_make_key(&state, &baked, mask, &k2);
    assert(bifrost_eds_key_equal(&k1, &k2)); /* topology not dynamic here */
    assert(bifrost_eds_key_hash(&k1) == bifrost_eds_key_hash(&k2));
    state.cull_mode = 1;
    bifrost_eds_make_key(&state, &baked, mask, &k2);
    assert(!bifrost_eds_key_equal(&k1, &k2));
    state.cull_mode = 2; state.depth_compare_op = 7;
    state.set_mask |= BIFROST_EDS_DEPTH_COMPARE_OP;
    bifrost_eds_make_key(&state, &baked, mask, &k2);
    assert(!bifrost_eds_key_equal(&k1, &k2));

    /* each EDS field distinguishes its key */
    struct { uint32_t bit; size_t off; } fields[] = {
        { BIFROST_EDS_CULL_MODE, offsetof(BifrostEdsState, cull_mode) },
        { BIFROST_EDS_FRONT_FACE, offsetof(BifrostEdsState, front_face) },
        { BIFROST_EDS_PRIMITIVE_TOPOLOGY, offsetof(BifrostEdsState, primitive_topology) },
        { BIFROST_EDS_VIEWPORT_WITH_COUNT, offsetof(BifrostEdsState, viewport_count) },
        { BIFROST_EDS_SCISSOR_WITH_COUNT, offsetof(BifrostEdsState, scissor_count) },
        { BIFROST_EDS_DEPTH_TEST_ENABLE, offsetof(BifrostEdsState, depth_test_enable) },
        { BIFROST_EDS_DEPTH_WRITE_ENABLE, offsetof(BifrostEdsState, depth_write_enable) },
        { BIFROST_EDS_DEPTH_COMPARE_OP, offsetof(BifrostEdsState, depth_compare_op) },
        { BIFROST_EDS_DEPTH_BOUNDS_TEST, offsetof(BifrostEdsState, depth_bounds_test_enable) },
        { BIFROST_EDS_STENCIL_TEST_ENABLE, offsetof(BifrostEdsState, stencil_test_enable) },
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        bifrost_eds_state_reset(&state);
        bifrost_eds_make_key(&state, &baked, fields[i].bit, &k1);
        *(uint32_t*)((char*)&state + fields[i].off) =
            *(uint32_t*)((char*)&baked + fields[i].off) + 1;
        state.set_mask |= fields[i].bit;
        bifrost_eds_make_key(&state, &baked, fields[i].bit, &k2);
        assert(!bifrost_eds_key_equal(&k1, &k2));
    }
    /* vertex stride and stencil op distinguish */
    bifrost_eds_state_reset(&state);
    bifrost_eds_make_key(&state, &baked, BIFROST_EDS_VERTEX_BINDING_STRIDE, &k1);
    state.vertex_strides[0] = 32; state.vertex_stride_mask |= 1u;
    bifrost_eds_make_key(&state, &baked, BIFROST_EDS_VERTEX_BINDING_STRIDE, &k2);
    assert(!bifrost_eds_key_equal(&k1, &k2));
    bifrost_eds_state_reset(&state);
    bifrost_eds_make_key(&state, &baked, BIFROST_EDS_STENCIL_OP, &k1);
    state.stencil_front.pass_op = 2; state.set_mask |= BIFROST_EDS_STENCIL_OP;
    bifrost_eds_make_key(&state, &baked, BIFROST_EDS_STENCIL_OP, &k2);
    assert(!bifrost_eds_key_equal(&k1, &k2));

    /* variant bound: finite for enum fields, saturates for app-valued */
    assert(bifrost_eds_variant_bound(0) == 1);
    assert(bifrost_eds_variant_bound(BIFROST_EDS_CULL_MODE) == 4);
    assert(bifrost_eds_variant_bound(BIFROST_EDS_CULL_MODE | BIFROST_EDS_FRONT_FACE) == 8);
    assert(bifrost_eds_variant_bound(BIFROST_EDS_VERTEX_BINDING_STRIDE) == UINT64_MAX);
    assert(bifrost_eds_variant_bound(BIFROST_EDS_ALL) == UINT64_MAX);
    uint64_t finite = bifrost_eds_variant_bound(BIFROST_EDS_ALL &
        ~(BIFROST_EDS_VERTEX_BINDING_STRIDE | BIFROST_EDS_STENCIL_OP));
    assert(finite > 0 && finite < (1ULL << 32));

    printf("dynamic core ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "dynamic_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/dynamic.c"), "-lpthread", "-o", exe],
      { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /dynamic core ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("dynamic_layer_host: begin/end translation, EDS variants, native passthrough", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-dynamic-layer-"));
  try {
    const src = path.join(tmp, "dynamic_layer_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/bifrost.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stubs for spoof_extensions.c externals not under test. */
bool bifrost_bcn_intercept_copy_buffer_to_image(BifrostDeviceDispatch* d, BifrostCmdBufState* c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r) { (void)d;(void)c;(void)b;(void)i;(void)l;(void)n;(void)r; return false; }
void bifrost_bcn_on_queue_submit(BifrostDeviceDispatch* d, VkQueue q, uint32_t n, const VkCommandBuffer* c, VkFence f, VkFence* o) { (void)d;(void)q;(void)n;(void)c;(void)f;(void)o; }
BifrostCmdBufState* bifrost_get_cmdbuf_state(VkCommandBuffer c) { (void)c; return NULL; }
BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer c) { (void)c; return NULL; }
BifrostDeviceDispatch* bifrost_get_device_by_queue(VkQueue q) { (void)q; return NULL; }
bool bifrost_timeline_submit_needs_translation(BifrostDeviceDispatch* d, uint32_t n, const BifrostTimelineSubmitDesc* s) { (void)d;(void)n;(void)s; return false; }
VkResult bifrost_timeline_queue_submit(BifrostDeviceDispatch* d, VkQueue q, uint32_t n, const BifrostTimelineSubmitDesc* s, VkFence f) { (void)d;(void)q;(void)n;(void)s;(void)f; return VK_SUCCESS; }
bool bifrost_tbdr_intercept_swapchain_blit(BifrostDeviceDispatch* d, BifrostCmdBufState* c, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl, uint32_t n, const VkImageBlit* r, VkFilter f) { (void)d;(void)c;(void)a;(void)al;(void)b;(void)bl;(void)n;(void)r;(void)f; return false; }
bool bifrost_bcn_lookup_image(BifrostDeviceDispatch* d, VkImage i, VkFormat* o, VkFormat* a) { (void)d;(void)i;(void)o;(void)a; return false; }

/* Fake driver recording synthesized objects and pipeline state. */
static int g_rp_created = 0, g_fb_created = 0, g_pipe_created = 0, g_pipe_destroyed = 0;
static uint32_t g_last_rp_attachments = 0, g_last_rp_color_format = 0, g_last_rp_depth_format = 0;
static uint32_t g_last_rp_color_load = 99, g_last_clear_count = 0;
static VkRenderPass g_last_begin_rp = VK_NULL_HANDLE;
static VkPipeline g_last_bound = VK_NULL_HANDLE;
static uint32_t g_last_pipe_cull = 99, g_last_pipe_compare = 99, g_last_pipe_dyn_count = 99;
static uint32_t g_last_pipe_dyn0 = 0, g_last_viewport_count = 0;
static int g_native_begin = 0, g_end_rp = 0;
static VkResult fake_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo* i, const VkAllocationCallbacks* a, VkRenderPass* out) {
    (void)d; (void)a; g_rp_created++;
    g_last_rp_attachments = i->attachmentCount;
    if (i->attachmentCount > 0) {
        g_last_rp_color_format = (uint32_t)i->pAttachments[0].format;
        g_last_rp_color_load = i->pAttachments[0].loadOp;
    }
    if (i->attachmentCount > 1) g_last_rp_depth_format = (uint32_t)i->pAttachments[1].format;
    assert(i->subpassCount == 1);
    *out = (VkRenderPass)calloc(1, 8); return VK_SUCCESS;
}
static void fake_DestroyRenderPass(VkDevice d, VkRenderPass r, const VkAllocationCallbacks* a) { (void)d; (void)a; free((void*)r); }
static VkResult fake_CreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo* i, const VkAllocationCallbacks* a, VkFramebuffer* out) {
    (void)d; (void)a; g_fb_created++;
    assert(i->attachmentCount == 2 && i->width == 64 && i->height == 64);
    *out = (VkFramebuffer)calloc(1, 8); return VK_SUCCESS;
}
static void fake_DestroyFramebuffer(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks* a) { (void)d; (void)a; free((void*)f); }
static VkResult fake_CreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n,
    const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* a, VkPipeline* out) {
    (void)d; (void)c; (void)a;
    for (uint32_t i = 0; i < n; i++) {
        g_pipe_created++;
        assert(infos[i].pNext == NULL); /* rendering info stripped for driver */
        assert(infos[i].renderPass != VK_NULL_HANDLE);
        g_last_pipe_cull = infos[i].pRasterizationState->cullMode;
        const VkPipelineDepthStencilStateCreateInfo* ds =
            (const VkPipelineDepthStencilStateCreateInfo*)infos[i].pDepthStencilState;
        g_last_pipe_compare = ds->depthCompareOp;
        const VkPipelineDynamicStateCreateInfo* dyn =
            (const VkPipelineDynamicStateCreateInfo*)infos[i].pDynamicState;
        g_last_pipe_dyn_count = dyn ? dyn->dynamicStateCount : 0;
        g_last_pipe_dyn0 = (dyn && dyn->dynamicStateCount) ? dyn->pDynamicStates[0] : 0;
        out[i] = (VkPipeline)calloc(1, 8);
    }
    return VK_SUCCESS;
}
static void fake_DestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks* a) {
    (void)d; (void)a; g_pipe_destroyed++; free((void*)p);
}
static void fake_CmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo* i, uint32_t contents) {
    (void)c; (void)contents; g_last_begin_rp = i->renderPass; g_last_clear_count = i->clearValueCount;
    assert(i->framebuffer != VK_NULL_HANDLE);
}
static void fake_CmdEndRenderPass(VkCommandBuffer c) { (void)c; g_end_rp++; }
static void fake_CmdBindPipeline(VkCommandBuffer c, uint32_t bp, VkPipeline p) {
    (void)c; (void)bp; g_last_bound = p;
}
static void fake_CmdSetViewport(VkCommandBuffer c, uint32_t first, uint32_t n, const VkViewport* v) {
    (void)c; (void)first; (void)v; g_last_viewport_count = n;
}
static void fake_CmdBeginRendering(VkCommandBuffer c, const VkRenderingInfo* i) {
    (void)c; (void)i; g_native_begin++;
}

int main(void) {
    bifrost_init_config_once();
    BifrostDeviceDispatch dev;
    memset(&dev, 0, sizeof(dev));
    dev.device = (VkDevice)(uintptr_t)0x1000;
    dev.is_mali = true;
    dev.has_native_dynamic_rendering = false;
    dev.has_native_extended_dynamic_state = false;
    dev.CreateRenderPass = fake_CreateRenderPass;
    dev.DestroyRenderPass = fake_DestroyRenderPass;
    dev.CreateFramebuffer = fake_CreateFramebuffer;
    dev.DestroyFramebuffer = fake_DestroyFramebuffer;
    dev.CreateGraphicsPipelines = fake_CreateGraphicsPipelines;
    dev.DestroyPipeline = fake_DestroyPipeline;
    dev.CmdBeginRenderPass = fake_CmdBeginRenderPass;
    dev.CmdEndRenderPass = fake_CmdEndRenderPass;
    dev.CmdBindPipeline = fake_CmdBindPipeline;
    dev.CmdSetViewport = fake_CmdSetViewport;
    dev.CmdBeginRendering = fake_CmdBeginRendering;
    bifrost_dynamic_device_init(&dev);
    assert(dev.dynamic_ctx != NULL);
    assert(bifrost_dynamic_emulates_rendering(&dev));
    assert(bifrost_dynamic_emulates_eds(&dev));

    /* Tracked color + depth images/views. */
    VkImage color_img = (VkImage)(uintptr_t)0x2000;
    VkImage depth_img = (VkImage)(uintptr_t)0x3000;
    VkImageView color_view = (VkImageView)(uintptr_t)0x4000;
    VkImageView depth_view = (VkImageView)(uintptr_t)0x5000;
    bifrost_dynamic_track_image(&dev, color_img, VK_FORMAT_B8G8R8A8_UNORM, 1);
    bifrost_dynamic_track_image(&dev, depth_img, VK_FORMAT_D32_SFLOAT, 1);
    bifrost_dynamic_track_view(&dev, color_view, color_img, VK_FORMAT_B8G8R8A8_UNORM);
    bifrost_dynamic_track_view(&dev, depth_view, depth_img, VK_FORMAT_D32_SFLOAT);

    /* Pipeline with rendering info + EDS dynamic states. */
    VkPipelineShaderStageCreateInfo stage;
    memset(&stage, 0, sizeof(stage));
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    stage.pName = "main";
    VkVertexInputBindingDescription binding = { 0, 16, 0 };
    VkPipelineVertexInputStateCreateInfo vertex_input;
    memset(&vertex_input, 0, sizeof(vertex_input));
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = 1;
    vertex_input.pVertexBindingDescriptions = &binding;
    VkPipelineInputAssemblyStateCreateInfo ia;
    memset(&ia, 0, sizeof(ia));
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport = { 0, 0, 64, 64, 0, 1 };
    VkRect2D scissor = { {0, 0}, {64, 64} };
    VkPipelineViewportStateCreateInfo vp;
    memset(&vp, 0, sizeof(vp));
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1; vp.pViewports = &viewport;
    vp.scissorCount = 1; vp.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster;
    memset(&raster, 0, sizeof(raster));
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_BACK_BIT;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms;
    memset(&ms, 0, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = 1;
    VkPipelineDepthStencilStateCreateInfo ds;
    memset(&ds, 0, sizeof(ds));
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = VK_TRUE; ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState blend_att;
    memset(&blend_att, 0, sizeof(blend_att));
    blend_att.colorWriteMask = VK_COLOR_COMPONENT_ALL_BITS;
    VkPipelineColorBlendStateCreateInfo blend;
    memset(&blend, 0, sizeof(blend));
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1; blend.pAttachments = &blend_att;
    uint32_t dyn_states[] = { VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                              VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT };
    VkPipelineDynamicStateCreateInfo dyn;
    memset(&dyn, 0, sizeof(dyn));
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 3; dyn.pDynamicStates = dyn_states;
    VkFormat color_fmt = VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo rendering;
    memset(&rendering, 0, sizeof(rendering));
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color_fmt;
    rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    VkGraphicsPipelineCreateInfo pipe_info;
    memset(&pipe_info, 0, sizeof(pipe_info));
    pipe_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe_info.pNext = &rendering;
    pipe_info.stageCount = 1; pipe_info.pStages = &stage;
    pipe_info.pVertexInputState = &vertex_input;
    pipe_info.pInputAssemblyState = &ia;
    pipe_info.pViewportState = &vp;
    pipe_info.pRasterizationState = &raster;
    pipe_info.pMultisampleState = &ms;
    pipe_info.pDepthStencilState = &ds;
    pipe_info.pColorBlendState = &blend;
    pipe_info.pDynamicState = &dyn;
    pipe_info.renderPass = VK_NULL_HANDLE;

    VkPipeline pipeline = VK_NULL_HANDLE;
    assert(bifrost_dynamic_create_graphics_pipelines(
        &dev, VK_NULL_HANDLE, 1, &pipe_info, NULL, &pipeline) == VK_SUCCESS);
    assert(pipeline != VK_NULL_HANDLE && g_pipe_created == 1);
    assert(g_rp_created == 1); /* compatible synthesized render pass */
    assert(g_last_pipe_cull == VK_CULL_MODE_BACK_BIT);
    assert(g_last_pipe_dyn_count == 1 && g_last_pipe_dyn0 == VK_DYNAMIC_STATE_VIEWPORT);

    /* Begin dynamic rendering: translated to classic render pass. */
    VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)0x6000;
    bifrost_dynamic_cmdbuf_begin(&dev, cmd, NULL);
    VkRenderingAttachmentInfo color_att, depth_att;
    memset(&color_att, 0, sizeof(color_att));
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = color_view;
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.clearValue.color.float32[0] = 1.0f;
    memset(&depth_att, 0, sizeof(depth_att));
    depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth_att.imageView = depth_view;
    depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_att.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth_att.clearValue.depthStencil.depth = 1.0f;
    VkRenderingInfo ri;
    memset(&ri, 0, sizeof(ri));
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width = 64; ri.renderArea.extent.height = 64;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1; ri.pColorAttachments = &color_att;
    ri.pDepthAttachment = &depth_att;
    bifrost_dynamic_cmd_begin_rendering(&dev, cmd, &ri);
    assert(g_native_begin == 0);
    assert(g_last_begin_rp != VK_NULL_HANDLE && g_fb_created == 1);
    assert(g_last_rp_attachments == 2);
    assert(g_last_rp_color_format == (uint32_t)VK_FORMAT_B8G8R8A8_UNORM);
    assert(g_last_rp_depth_format == (uint32_t)VK_FORMAT_D32_SFLOAT);
    assert(g_last_rp_color_load == VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(g_last_clear_count == 2);

    /* Bind: variant for current render pass; EDS change rebinds. */
    VkPipeline resolved = bifrost_dynamic_cmd_bind_pipeline(&dev, cmd, pipeline);
    dev.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resolved);
    assert(g_last_bound == resolved && resolved != VK_NULL_HANDLE);
    int pipes_before = g_pipe_created;
    bifrost_dynamic_cmd_set_cull_mode(&dev, cmd, VK_CULL_MODE_FRONT_BIT);
    assert(g_pipe_created == pipes_before + 1);
    assert(g_last_pipe_cull == VK_CULL_MODE_FRONT_BIT);
    assert(g_last_bound != resolved);
    VkPipeline front_variant = g_last_bound;
    bifrost_dynamic_cmd_set_cull_mode(&dev, cmd, VK_CULL_MODE_BACK_BIT);
    assert(g_pipe_created == pipes_before + 1); /* cache hit */
    assert(g_last_bound == resolved);
    bifrost_dynamic_cmd_set_depth_compare_op(&dev, cmd, VK_COMPARE_OP_GREATER);
    assert(g_pipe_created == pipes_before + 2);
    assert(g_last_pipe_compare == VK_COMPARE_OP_GREATER);
    VkViewport viewports[2] = { viewport, viewport };
    bifrost_dynamic_cmd_set_viewport_with_count(&dev, cmd, 2, viewports);
    assert(g_last_viewport_count == 2);

    bifrost_dynamic_cmd_end_rendering(&dev, cmd);
    assert(g_end_rp == 1);
    bifrost_dynamic_cmdbuf_reset(&dev, cmd);

    /* Destroy: variants destroyed with the app pipeline. */
    int destroyed_before = g_pipe_destroyed;
    assert(bifrost_dynamic_destroy_pipeline(&dev, pipeline));
    assert(g_pipe_destroyed > destroyed_before);
    dev.DestroyPipeline(dev.device, pipeline, NULL);
    (void)front_variant;
    bifrost_dynamic_cmdbuf_free(&dev, cmd);
    bifrost_dynamic_device_destroy(&dev);
    assert(dev.dynamic_ctx == NULL);

    /* Native device: no context, passthrough. */
    BifrostDeviceDispatch native_dev;
    memset(&native_dev, 0, sizeof(native_dev));
    native_dev.device = (VkDevice)(uintptr_t)0x7000;
    native_dev.is_mali = true;
    native_dev.has_native_dynamic_rendering = true;
    native_dev.has_native_extended_dynamic_state = true;
    native_dev.CmdBeginRendering = fake_CmdBeginRendering;
    bifrost_dynamic_device_init(&native_dev);
    assert(native_dev.dynamic_ctx == NULL);
    bifrost_dynamic_cmd_begin_rendering(&native_dev, cmd, &ri);
    assert(g_native_begin == 1);

    printf("dynamic layer ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "dynamic_layer_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/dynamic.c"), path.join(ROOT, "src/dynamic_layer.c"),
      path.join(ROOT, "src/registry.c"), path.join(ROOT, "src/telemetry.c"),
      path.join(ROOT, "src/handle_map.c"), path.join(ROOT, "src/spoof_extensions.c"),
      "-lpthread", "-ldl", "-lm", "-o", exe],
      { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /dynamic layer ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("governor_core_host: percentiles, step/noisy/thermal traces, anti-oscillation fuzz", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-governor-"));
  try {
    const src = path.join(tmp, "governor_unit.c");
    fs.writeFileSync(src, `
#include "bifrost/governor.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static BifrostGovernor* make(BifrostGovernorMode mode) {
    BifrostGovernorConfig cfg = { sizeof(cfg), mode, 0 };
    BifrostGovernor* g = bifrost_gov_create(&cfg);
    assert(g);
    return g;
}
static void feed(BifrostGovernor* g, uint32_t frame_us, int frames) {
    for (int i = 0; i < frames; i++) bifrost_gov_feed_frame(g, frame_us, 0);
}
static BifrostGovernorRecommendation rec(BifrostGovernor* g) {
    BifrostGovernorRecommendation r;
    bifrost_gov_poll(g, &r);
    return r;
}

int main(void) {
    /* Percentiles on a known window: 1..100 ms in us steps of 100. */
    BifrostGovernor* g = make(BIFROST_GOVERNOR_BALANCED);
    for (uint32_t i = 1; i <= 100; i++) bifrost_gov_feed_frame(g, i * 100u, 0);
    uint32_t p50, p95, p99;
    bifrost_gov_percentiles(g, &p50, &p95, &p99);
    assert(p50 == 5000 && p95 == 9500 && p99 == 9900);
    bifrost_gov_destroy(g);

    /* Step load: comfortable 8 ms, then sustained 25 ms at 60 fps
     * budget. Must step down monotonically to the balanced floor
     * (level 4, 0.60x), never step back up while overloaded, and the
     * recommendation must separate porter-advised scale from
     * layer-applied toggles. */
    g = make(BIFROST_GOVERNOR_BALANCED);
    feed(g, 8000, 600);
    assert(rec(g).level == 0);
    uint32_t prev_level = 0;
    for (int chunk = 0; chunk < 40; chunk++) {
        feed(g, 25000, 60);
        uint32_t lvl = rec(g).level;
        assert(lvl >= prev_level); /* monotone under sustained overload */
        prev_level = lvl;
    }
    BifrostGovernorRecommendation r = rec(g);
    assert(r.level == 4 && r.porter_advised_render_scale_permille == 600);
    assert(r.layer_afbc_guard && r.layer_lazy_transient_depth);
    assert(r.layer_approx_mask & BIFROST_GOVERNOR_APPROX_FP16);
    BifrostGovernorStats st;
    bifrost_gov_stats(g, &st);
    assert(st.level_switches == 4); /* one per level, no flapping */
    /* Recovery: sustained 6 ms headroom steps back up slowly. */
    feed(g, 6000, 60 * 60);
    assert(rec(g).level < 4);
    bifrost_gov_destroy(g);

    /* Noisy load alternating across the budget: switches stay bounded
     * by the rate limiter/guard instead of tracking every swing. */
    g = make(BIFROST_GOVERNOR_BALANCED);
    for (int i = 0; i < 20000; i++)
        bifrost_gov_feed_frame(g, (i / 45) % 2 ? 22000u : 9000u, 0);
    bifrost_gov_stats(g, &st);
    assert(st.level_switches <= 40);
    assert(rec(g).porter_advised_render_scale_permille >= 600);
    bifrost_gov_destroy(g);

    /* Thermal ramp caps immediately, quality floor respected by mode,
     * and clearing heat does not snap back instantly. */
    g = make(BIFROST_GOVERNOR_QUALITY);
    feed(g, 25000, 60 * 30);
    assert(rec(g).level <= 2); /* quality floor 0.80x */
    bifrost_gov_set_thermal(g, BIFROST_THERMAL_CRITICAL, 50, 0);
    r = rec(g);
    assert(r.level == 5 && r.reason == BIFROST_GOVERNOR_REASON_THERMAL);
    bifrost_gov_set_thermal(g, BIFROST_THERMAL_NOMINAL, 900, 0);
    assert(rec(g).level == 5); /* no instant snap-back */
    feed(g, 5000, 60 * 60);
    assert(rec(g).level < 5); /* gradual recovery */
    bifrost_gov_destroy(g);

    /* Mode budgets: stable targets 30 fps, balanced/quality 60. */
    g = make(BIFROST_GOVERNOR_STABLE);
    assert(rec(g).budget_us == 33333);
    bifrost_gov_set_mode(g, BIFROST_GOVERNOR_BALANCED);
    r = rec(g);
    assert(r.budget_us == 16666 && r.reason == BIFROST_GOVERNOR_REASON_MODE);
    bifrost_gov_destroy(g);

    /* Present-timestamp feeding derives frame times. */
    g = make(BIFROST_GOVERNOR_BALANCED);
    uint64_t t = 1000000;
    bifrost_gov_feed_present(g, t);
    for (int i = 0; i < 120; i++) { t += 16666; bifrost_gov_feed_present(g, t); }
    bifrost_gov_stats(g, &st);
    assert(st.frames_fed == 120);
    bifrost_gov_destroy(g);

    /* Deterministic fuzz: same seed, same switch count; scale always
     * inside the mode range; switches bounded over 200k frames. */
    uint64_t switches[2];
    for (int run = 0; run < 2; run++) {
        g = make(BIFROST_GOVERNOR_BALANCED);
        uint32_t rng = 0x1234567u;
        uint32_t load = 12000;
        for (int i = 0; i < 200000; i++) {
            rng = rng * 1664525u + 1013904223u;
            if ((rng >> 24) == 0) load = 5000u + (rng % 26000u); /* regime shift */
            uint32_t frame = load + (rng % 4000u);
            bifrost_gov_feed_frame(g, frame, 0);
            BifrostGovernorRecommendation cur;
            if (bifrost_gov_poll(g, &cur)) {
                assert(cur.porter_advised_render_scale_permille >= 600);
                assert(cur.porter_advised_render_scale_permille <= 1000);
            }
        }
        bifrost_gov_stats(g, &st);
        switches[run] = st.level_switches;
        assert(st.level_switches <= 400);
        bifrost_gov_destroy(g);
    }
    assert(switches[0] == switches[1]);
    printf("governor core ok switches=%llu\\n", (unsigned long long)switches[0]);
    return 0;
}
`);
    const exe = path.join(tmp, "governor_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror",
      `-I${path.join(ROOT, "include")}`, src,
      path.join(ROOT, "src/governor.c"), "-o", exe], { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /governor core ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("bench_protocol_host: median of 5, negative results, refuses to fabricate", async () => {
  const { buildBenchReport, validateBenchRuns } = await import("../bin/bifrost.mjs");
  /* No measured runs: plan only, null medians, unproven verdict. */
  const plan = buildBenchReport(null);
  assert.equal(plan.status, "device_unproven");
  assert.equal(plan.medians, null);
  assert.equal(plan.verdict, "unproven");
  assert.equal(plan.conditions.length, 3);
  const cliOut = execFileSync(process.execPath, [CLI, "bench-protocol", "--json"], { encoding: "utf8" });
  assert.equal(JSON.parse(cliOut).status, "device_unproven");

  const runs = (condition, p95s, fps) => p95s.map((p95) => ({
    condition, frame_p50_ms: p95 * 0.8, frame_p95_ms: p95,
    frame_p99_ms: p95 * 1.3, fps_mean: fps,
  }));
  const data = {
    schema_version: 1, kind: "bifrost-bench-runs",
    device: { gpu_name: "Mali-G57 MC2 (synthetic test fixture)", workload: "fixture" },
    runs: [
      ...runs("stock", [20, 21, 19, 20, 22], 50),
      ...runs("bifrost_honest", [18, 17, 18, 19, 18], 55),
      /* Governor condition slower than stock: must surface as negative. */
      ...runs("bifrost_governor_balanced", [24, 25, 24, 23, 24], 44),
    ],
  };
  assert.deepEqual(validateBenchRuns(data), []);
  const report = buildBenchReport(data);
  assert.equal(report.status, "measured");
  assert.equal(report.medians.stock.frame_p95_ms, 20);
  assert.equal(report.medians.bifrost_honest.frame_p95_ms, 18);
  assert.equal(report.deltas_vs_stock_percent.bifrost_honest.frame_p95_ms, -10);
  assert.equal(report.negative_results.length, 1);
  assert.equal(report.negative_results[0].condition, "bifrost_governor_balanced");
  assert.equal(report.verdict, "mixed");

  /* Protocol violations are rejected, not silently repaired. */
  const short = { ...data, runs: data.runs.slice(0, -1) };
  assert.ok(validateBenchRuns(short).some((e) => e.includes("exactly 5")));
  const noDevice = { ...data, device: {} };
  assert.ok(validateBenchRuns(noDevice).some((e) => e.includes("gpu_name")));
  assert.throws(() => buildBenchReport(short), /exactly 5/);
});

test("astc_spike_host: ISE/trit/quint exactness, quantize tables, subset roundtrip and rejection", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-astc-"));
  try {
    const src = path.join(tmp, "astc_unit.c");
    fs.writeFileSync(src, `
#include "${path.join(ROOT, "src/astc.c")}"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_rng = 999;
static uint32_t rnd(void) { g_rng = g_rng * 1664525u + 1013904223u; return g_rng >> 8; }

int main(void) {
    /* Trit/quint pack tables are exact inverses of spec unpacking. */
    for (uint32_t idx = 0; idx < 243; idx++) {
        uint32_t t[5];
        unpack_trits(kTritPack[idx], t);
        uint32_t back = t[0] + 3 * t[1] + 9 * t[2] + 27 * t[3] + 81 * t[4];
        assert(back == idx);
    }
    for (uint32_t idx = 0; idx < 125; idx++) {
        uint32_t q[3];
        unpack_quints(kQuintPack[idx], q);
        uint32_t back = q[0] + 5 * q[1] + 25 * q[2];
        assert(back == idx);
    }
    /* Quantize/unquantize tables agree with the spec functions and
     * every quantize entry is a true nearest value. */
    for (size_t ri = 0; ri < NUM_RANGES; ri++) {
        const IseRange* r = &kRanges[ri];
        if (r->max >= 5 || (!r->trits && !r->quints)) {
            for (uint32_t v = 0; v <= r->max; v++) {
                assert(kColorUnquant[ri][v] == unquant_color(v, r));
            }
            for (uint32_t target = 0; target < 256; target++) {
                uint32_t q = kColorQuant[ri][target];
                int err = (int)unquant_color(q, r) - (int)target;
                for (uint32_t v = 0; v <= r->max; v++) {
                    int e2 = (int)unquant_color(v, r) - (int)target;
                    assert(err * err <= e2 * e2);
                }
            }
        }
        if (r->max <= 31) {
            for (uint32_t v = 0; v <= r->max; v++) {
                assert(kWeightUnquant[ri][v] == unquant_weight(v, r));
            }
            for (uint32_t target = 0; target <= 64; target++) {
                uint32_t q = kWeightQuant[ri][target];
                int err = (int)unquant_weight(q, r) - (int)target;
                for (uint32_t v = 0; v <= r->max; v++) {
                    int e2 = (int)unquant_weight(v, r) - (int)target;
                    assert(err * err <= e2 * e2);
                }
            }
        }
        /* ISE roundtrip for every range and count, both directions. */
        for (uint32_t count = 1; count <= 16; count++) {
            if (ise_bits_range(count, r) > 111) continue; /* must fit block */
            uint16_t vals[16], back[16];
            for (uint32_t i = 0; i < count; i++) vals[i] = (uint16_t)(rnd() % (r->max + 1));
            uint8_t block[16];
            memset(block, 0, sizeof(block));
            ise_encode(block, false, 17, vals, count, r);
            ise_decode(block, false, 17, back, count, r);
            assert(memcmp(vals, back, count * sizeof(uint16_t)) == 0);
            memset(block, 0, sizeof(block));
            ise_encode(block, true, 0, vals, count, r);
            ise_decode(block, true, 0, back, count, r);
            assert(memcmp(vals, back, count * sizeof(uint16_t)) == 0);
        }
    }
    assert(bifrost_astc_ise_bits(16, 11) == 58);
    assert(bifrost_astc_ise_bits(6, 255) == 48);
    assert(bifrost_astc_ise_bits(8, 191) == 61);

    /* Block-mode encode/decode roundtrip for encoder shapes. */
    const struct { uint32_t gw, gh, wmax; } shapes[] = {
        {4,4,7},{4,4,11},{4,4,15},{3,3,31},{6,6,3},{6,6,2},{5,5,3},{4,6,5},{6,4,5}
    };
    for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
        uint32_t mode;
        assert(encode_block_mode(shapes[i].gw, shapes[i].gh, shapes[i].wmax, &mode));
        BlockMode bm = decode_block_mode(mode);
        assert(bm.valid && !bm.dual_plane && bm.gw == shapes[i].gw &&
               bm.gh == shapes[i].gh && bm.wmax == shapes[i].wmax);
    }

    /* Constant block: void-extent, exact. */
    uint8_t px[36 * 4], dec[36 * 4], block[16];
    for (int i = 0; i < 36; i++) {
        px[i * 4] = 10; px[i * 4 + 1] = 200; px[i * 4 + 2] = 90; px[i * 4 + 3] = 77;
    }
    assert(bifrost_astc_encode_block(px, 6, 6, block));
    assert(bifrost_astc_decode_block(block, 6, 6, dec));
    assert(memcmp(px, dec, 36 * 4) == 0);

    /* Smooth gradient: near-exact. Random blocks: decodable, bounded. */
    for (int trial = 0; trial < 2; trial++) {
        uint32_t bw = trial ? 6 : 4;
        double sse = 0;
        long cnt = 0;
        for (int blk = 0; blk < 256; blk++) {
            for (uint32_t y = 0; y < bw; y++) {
                for (uint32_t x = 0; x < bw; x++) {
                    uint32_t i = y * bw + x;
                    px[i * 4] = (uint8_t)(40 + blk / 2 + x * 3);
                    px[i * 4 + 1] = (uint8_t)(60 + y * 5 + blk / 4);
                    px[i * 4 + 2] = (uint8_t)(90 + x + y * 2);
                    px[i * 4 + 3] = 255;
                }
            }
            assert(bifrost_astc_encode_block(px, bw, bw, block));
            assert(bifrost_astc_decode_block(block, bw, bw, dec));
            for (uint32_t i = 0; i < bw * bw * 4; i++) {
                int e = dec[i] - px[i];
                sse += e * e;
                cnt++;
            }
        }
        double mse = sse / cnt;
        assert(mse < (trial ? 10.0 : 4.0));
    }
    for (int blk = 0; blk < 512; blk++) {
        int base[4];
        for (int c = 0; c < 4; c++) base[c] = (int)(rnd() % 256);
        for (int i = 0; i < 16; i++) {
            for (int c = 0; c < 4; c++) {
                int v = base[c] + (int)(rnd() % 65) - 32;
                px[i * 4 + c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
        assert(bifrost_astc_encode_block(px, 4, 4, block));
        assert(bifrost_astc_decode_block(block, 4, 4, dec));
    }

    /* Outside the subset: multi-partition and reserved modes rejected. */
    assert(bifrost_astc_encode_block(px, 4, 4, block));
    uint8_t bad[16];
    memcpy(bad, block, 16);
    bad[1] |= 0x08; /* partition count field bits 11..12 -> 2 partitions */
    assert(!bifrost_astc_decode_block(bad, 4, 4, dec));
    memset(bad, 0, 16); /* reserved block mode */
    assert(!bifrost_astc_decode_block(bad, 4, 4, dec));
    assert(!bifrost_astc_encode_block(px, 5, 5, block));

    printf("astc spike ok\\n");
    return 0;
}
`);
    const exe = path.join(tmp, "astc_unit");
    const cc = process.env.HOST_CC || "cc";
    execFileSync(cc, ["-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra",
      `-I${path.join(ROOT, "include")}`, src, "-lm", "-o", exe],
      { encoding: "utf8" });
    const out = execFileSync(exe, [], { encoding: "utf8" });
    assert.match(out, /astc spike ok/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
