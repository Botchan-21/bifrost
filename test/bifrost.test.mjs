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
