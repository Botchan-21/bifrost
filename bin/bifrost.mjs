#!/usr/bin/env node
/**
 * Bifröst CLI (`bifrost`) — Zero-dependency Node.js (>=20) builder, ELF64 RPATH sanitizer,
 * live Mali hardware prober, APK `jniLibs` stager, and GPU selftest runner.
 */
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, "..");
const DEFAULT_OUT = path.join(ROOT, "build", "arm64-v8a");

/**
 * Strips host/Termux `DT_RPATH` (15) and `DT_RUNPATH` (29) entries from an ELF64 `.dynamic`
 * table in-place by compacting the `Elf64_Dyn` array and padding trailing slots with `DT_NULL` (0),
 * preserving exact file size, section offsets, and 16 KB segment congruence.
 */
export function stripElf64Runpath(filePath) {
  const buf = fs.readFileSync(filePath);
  if (buf.length < 64 || buf[0] !== 0x7f || buf[1] !== 0x45 || buf[2] !== 0x4c || buf[3] !== 0x46 || buf[4] !== 2) {
    return false;
  }
  const phOff = Number(buf.readBigUInt64LE(32));
  const phEntSize = buf.readUInt16LE(54);
  const phNum = buf.readUInt16LE(56);

  let stripped = false;
  for (let i = 0; i < phNum; i++) {
    const off = phOff + i * phEntSize;
    const pType = buf.readUInt32LE(off);
    if (pType === 2 /* PT_DYNAMIC */) {
      const dynOff = Number(buf.readBigUInt64LE(off + 8));
      const dynSize = Number(buf.readBigUInt64LE(off + 32));
      const count = Math.floor(dynSize / 16);
      const kept = [];
      for (let j = 0; j < count; j++) {
        const eOff = dynOff + j * 16;
        const dTag = buf.readBigInt64LE(eOff);
        const dVal = buf.readBigUInt64LE(eOff + 8);
        if (dTag === 0n) break;
        if (dTag === 15n /* DT_RPATH */ || dTag === 29n /* DT_RUNPATH */) {
          stripped = true;
          continue;
        }
        kept.push({ dTag, dVal });
      }
      if (stripped) {
        let wOff = dynOff;
        for (const entry of kept) {
          buf.writeBigInt64LE(entry.dTag, wOff);
          buf.writeBigUInt64LE(entry.dVal, wOff + 8);
          wOff += 16;
        }
        while (wOff < dynOff + dynSize) {
          buf.writeBigInt64LE(0n, wOff);
          buf.writeBigUInt64LE(0n, wOff + 8);
          wOff += 16;
        }
      }
    }
  }
  if (stripped) {
    fs.writeFileSync(filePath, buf);
  }
  return stripped;
}

/**
 * Minimal built-in ELF64 16 KB alignment & congruence verifier.
 */
export function verifyElf64Alignment(filePath) {
  const buf = fs.readFileSync(filePath);
  const phOff = Number(buf.readBigUInt64LE(32));
  const phEntSize = buf.readUInt16LE(54);
  const phNum = buf.readUInt16LE(56);
  let minAlign = Infinity;
  let congruent = true;

  for (let i = 0; i < phNum; i++) {
    const off = phOff + i * phEntSize;
    const pType = buf.readUInt32LE(off);
    if (pType === 1 /* PT_LOAD */) {
      const pOffset = buf.readBigUInt64LE(off + 8);
      const pVaddr = buf.readBigUInt64LE(off + 16);
      const pAlign = Number(buf.readBigUInt64LE(off + 48));
      if (pAlign < minAlign) minAlign = pAlign;
      if ((pOffset % 16384n) !== (pVaddr % 16384n)) congruent = false;
    }
  }
  return {
    aligned16kb: minAlign >= 16384 && congruent,
    minAlign,
    congruent,
    sizeBytes: buf.length,
  };
}

function parseFlags(args) {
  const flags = { json: false, out: DEFAULT_OUT, mode: "both", profile: "helio-g99-balanced", positional: [] };
  for (let i = 0; i < args.length; i++) {
    const a = args[i];
    if (a === "--json") flags.json = true;
    else if (a === "--out" && args[i + 1]) flags.out = path.resolve(args[++i]);
    else if (a === "--mode" && args[i + 1]) flags.mode = args[++i];
    else if (a === "--profile" && args[i + 1]) flags.profile = args[++i];
    else flags.positional.push(a);
  }
  return flags;
}

export function cmdBuild(flags) {
  const spvHeader = path.join(ROOT, "shaders", "generated", "bifrost_shaders_spv.h");
  if (!fs.existsSync(spvHeader)) {
    execFileSync(process.execPath, [path.join(ROOT, "scripts", "compile-shaders.mjs")], {
      stdio: flags.json ? "ignore" : "inherit",
    });
  }

  fs.mkdirSync(flags.out, { recursive: true });
  const cc = process.env.CC || "clang";
  const coreSrcs = [
    "src/telemetry.c",
    "src/spoof_extensions.c",
    "src/afbc_tbdr.c",
    "src/bcn_transcode.c",
    "src/spirv_patch.c",
    "src/layer_entry.c",
  ].map((s) => path.join(ROOT, s));

  const commonFlags = [
    "-std=c11",
    "-O3",
    "--target=aarch64-linux-android28",
    "-fPIC",
    "-fvisibility=hidden",
    "-Wall",
    "-Wextra",
    `-I${path.join(ROOT, "include")}`,
  ];
  const link16k = [
    "-shared",
    "-Wl,-z,max-page-size=16384",
    "-Wl,-z,common-page-size=16384",
    "-Wl,--no-undefined",
    "-ldl",
    "-lm",
    "-lc",
  ];

  const layerOut = path.join(flags.out, "libVkLayer_bifrost.so");
  const shimOut = path.join(flags.out, "libvkshim.so");
  const benchOut = path.join(flags.out, "bifrost_bench");

  execFileSync(cc, [...commonFlags, ...coreSrcs, ...link16k, "-Wl,-soname,libVkLayer_bifrost.so", "-o", layerOut], {
    stdio: "inherit",
  });
  execFileSync(
    cc,
    [...commonFlags, ...coreSrcs, path.join(ROOT, "src/vkshim_entry.c"), ...link16k, "-Wl,-soname,libvkshim.so", "-o", shimOut],
    { stdio: "inherit" }
  );
  execFileSync(
    cc,
    [
      "-std=c11",
      "-O2",
      "--target=aarch64-linux-android28",
      "-Wall",
      "-Wextra",
      `-I${path.join(ROOT, "include")}`,
      path.join(ROOT, "src/tools/bifrost_bench.c"),
      path.join(ROOT, "src/spirv_patch.c"),
      path.join(ROOT, "src/telemetry.c"),
      "-ldl",
      "-lm",
      "-lc",
      "-o",
      benchOut,
    ],
    { stdio: "inherit" }
  );

  stripElf64Runpath(layerOut);
  stripElf64Runpath(shimOut);

  const layerCheck = verifyElf64Alignment(layerOut);
  const shimCheck = verifyElf64Alignment(shimOut);

  const result = {
    ok: layerCheck.aligned16kb && shimCheck.aligned16kb,
    outDir: flags.out,
    artifacts: {
      layer: { path: layerOut, ...layerCheck },
      shim: { path: shimOut, ...shimCheck },
      bench: { path: benchOut, sizeBytes: fs.statSync(benchOut).size },
    },
  };

  if (flags.json) {
    console.log(JSON.stringify(result, null, 2));
  } else {
    console.log(`[Bifröst] Built arm64-v8a artifacts -> ${flags.out}`);
    console.log(`  - libVkLayer_bifrost.so (${layerCheck.sizeBytes} B, 16KB=${layerCheck.aligned16kb})`);
    console.log(`  - libvkshim.so          (${shimCheck.sizeBytes} B, 16KB=${shimCheck.aligned16kb})`);
    console.log(`  - bifrost_bench         (${result.artifacts.bench.sizeBytes} B)`);
  }
  return result.ok ? 0 : 1;
}

function cleanBionicEnv(extra = {}) {
  const env = { ...process.env, ...extra };
  delete env.LD_LIBRARY_PATH;
  delete env.LD_PRELOAD;
  return env;
}

export function cmdProbe(flags) {
  const benchOut = path.join(flags.out, "bifrost_bench");
  const shimOut = path.join(flags.out, "libvkshim.so");
  if (!fs.existsSync(benchOut) || !fs.existsSync(shimOut)) {
    cmdBuild({ ...flags, json: true });
  }
  const raw = execFileSync(benchOut, ["--probe-json", shimOut, "/system/lib64/libvulkan.so"], {
    env: cleanBionicEnv(),
    encoding: "utf8",
  });
  const data = JSON.parse(raw);
  if (flags.json) {
    console.log(JSON.stringify(data, null, 2));
    return 0;
  }
  console.log(`=== Bifröst Live Hardware Probe ===`);
  console.log(`GPU           : ${data.gpu_name} (vendor=${data.vendor_id}, device=${data.device_id})`);
  console.log(`Stock API     : Vulkan ${data.api_version} (driver=${data.driver_version_raw})`);
  console.log(`Valhall Warp  : ${data.valhall_subgroup_size} threads/subgroup`);
  console.log(`Extensions    : ${data.stock.extension_count} stock -> ${data.bifrost.extension_count} via Bifröst`);
  console.log(`BCn Textures  : ${data.stock.textureCompressionBC} (${data.stock.bc1_optimal_features}) -> ${data.bifrost.textureCompressionBC} (${data.bifrost.bc1_optimal_features})`);
  console.log(`Wireframe     : ${data.stock.fillModeNonSolid} -> ${data.bifrost.fillModeNonSolid}`);
  console.log(`DualSrcBlend  : ${data.stock.dualSrcBlend} -> ${data.bifrost.dualSrcBlend}`);
  console.log(`LogicOp       : ${data.stock.logicOp} -> ${data.bifrost.logicOp}`);
  return 0;
}

export function cmdSelftest(flags) {
  const benchOut = path.join(flags.out, "bifrost_bench");
  const shimOut = path.join(flags.out, "libvkshim.so");
  const layerOut = path.join(flags.out, "libVkLayer_bifrost.so");
  if (!fs.existsSync(benchOut) || !fs.existsSync(shimOut)) {
    cmdBuild({ ...flags, json: flags.json });
  }

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-selftest-"));
  const telemetryPath = path.join(tmpDir, "telemetry.json");
  const cacheDir = path.join(tmpDir, "cache");
  fs.mkdirSync(cacheDir, { recursive: true });

  try {
    const stdout = execFileSync(benchOut, ["--selftest", shimOut], {
      env: cleanBionicEnv({
        BIFROST_CACHE_DIR: cacheDir,
        BIFROST_TELEMETRY_PATH: telemetryPath,
        BIFROST_SPIRV_FIX: "1",
        BIFROST_SPIRV_FP16: "1",
      }),
      encoding: "utf8",
    });

    const telemetry = JSON.parse(fs.readFileSync(telemetryPath, "utf8"));
    const layerElf = verifyElf64Alignment(layerOut);
    const shimElf = verifyElf64Alignment(shimOut);

    const checks = {
      elf16kb_layer: layerElf.aligned16kb,
      elf16kb_shim: shimElf.aligned16kb,
      bcn_etc2_transcoded: telemetry.counters.bcn_blocks_transcoded_etc2 >= 32,
      bcn_bc7_decoded: telemetry.counters.bcn_blocks_decoded_rgba8 >= 4096,
      bcn_xxh3_disk_cache_hit: telemetry.counters.bcn_disk_cache_hits >= 1,
      bcn_vram_saved: telemetry.counters.bcn_vram_saved_bytes > 0,
      afbc_format_list_injected: telemetry.counters.afbc_format_list_injected >= 1,
      afbc_storage_bit_stripped: telemetry.counters.afbc_storage_bit_stripped >= 1,
      spirv_barriers_injected: telemetry.counters.spirv_barriers_injected >= 1,
      spirv_fp16_decorated: telemetry.counters.spirv_fp16_decorations_added >= 1,
      sync2_translated: telemetry.counters.sync2_barriers_translated >= 1,
      copy2_translated: telemetry.counters.copy2_commands_translated >= 1,
    };

    const allOk = Object.values(checks).every(Boolean);

    if (flags.json) {
      console.log(JSON.stringify({ ok: allOk, checks, telemetry }, null, 2));
    } else {
      process.stdout.write(stdout);
      console.log(`\n=== Bifröst Telemetry Verification (${telemetry.gpu_name}) ===`);
      for (const [k, v] of Object.entries(checks)) {
        console.log(`  [${v ? "OK" : "FAIL"}] ${k}`);
      }
      console.log(`  VRAM saved on micro-textures: ${telemetry.counters.bcn_vram_saved_bytes} bytes`);
    }
    return allOk ? 0 : 1;
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
}

export function cmdStageApk(flags) {
  const target = flags.positional[0];
  if (!target) {
    console.error("Usage: bifrost stage-apk <path/to/app/src/main/jniLibs> [--mode both|layer|shim] [--profile helio-g99-balanced]");
    return 2;
  }
  const layerOut = path.join(flags.out, "libVkLayer_bifrost.so");
  const shimOut = path.join(flags.out, "libvkshim.so");
  if (!fs.existsSync(layerOut) || !fs.existsSync(shimOut)) {
    cmdBuild({ ...flags, json: true });
  }

  let abiDir = path.resolve(target);
  if (!abiDir.endsWith("arm64-v8a")) {
    abiDir = path.join(abiDir, "arm64-v8a");
  }
  fs.mkdirSync(abiDir, { recursive: true });

  const staged = [];
  if (flags.mode === "both" || flags.mode === "layer") {
    const dst = path.join(abiDir, "libVkLayer_bifrost.so");
    fs.copyFileSync(layerOut, dst);
    staged.push(dst);
  }
  if (flags.mode === "both" || flags.mode === "shim") {
    const dst = path.join(abiDir, "libvkshim.so");
    fs.copyFileSync(shimOut, dst);
    staged.push(dst);
  }

  const profilePath = path.join(ROOT, "profiles", `${flags.profile}.json`);
  const profile = fs.existsSync(profilePath) ? JSON.parse(fs.readFileSync(profilePath, "utf8")) : null;

  if (flags.json) {
    console.log(JSON.stringify({ ok: true, abiDir, staged, profile }, null, 2));
  } else {
    console.log(`[Bifröst] Staged ${staged.length} 16KB arm64-v8a binaries into ${abiDir}`);
    if (profile) {
      console.log(`\nRecommended PAL / SDL3 Init Environment (${profile.id}):`);
      console.log(`  setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);`);
      for (const [k, v] of Object.entries(profile.env)) {
        console.log(`  setenv("${k}", "${v}", 1);`);
      }
    }
  }
  return 0;
}

export function cmdProfile(flags) {
  const sub = flags.positional[0] || "list";
  const profDir = path.join(ROOT, "profiles");
  if (sub === "list") {
    const files = fs.readdirSync(profDir).filter((f) => f.endsWith(".json")).sort();
    const list = files.map((f) => JSON.parse(fs.readFileSync(path.join(profDir, f), "utf8")));
    if (flags.json) {
      console.log(JSON.stringify(list, null, 2));
    } else {
      for (const p of list) {
        console.log(`- ${p.id}: ${p.label}`);
      }
    }
    return 0;
  }
  const name = flags.positional[1] || "helio-g99-balanced";
  const pFile = path.join(profDir, `${name}.json`);
  if (!fs.existsSync(pFile)) {
    console.error(`Unknown profile: ${name}`);
    return 2;
  }
  const prof = JSON.parse(fs.readFileSync(pFile, "utf8"));
  if (sub === "env") {
    for (const [k, v] of Object.entries(prof.env)) {
      console.log(`export ${k}="${v}"`);
    }
    return 0;
  }
  console.log(JSON.stringify(prof, null, 2));
  return 0;
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const [cmd, ...rest] = process.argv.slice(2);
  const flags = parseFlags(rest);
  let code = 0;
  if (cmd === "build") code = cmdBuild(flags);
  else if (cmd === "probe") code = cmdProbe(flags);
  else if (cmd === "selftest") code = cmdSelftest(flags);
  else if (cmd === "stage-apk") code = cmdStageApk(flags);
  else if (cmd === "profile") code = cmdProfile(flags);
  else {
    console.log(`Bifröst CLI (v0.1.0) — ARM Mali / Valhall Vulkan-on-Vulkan Bridge`);
    console.log(`Usage:`);
    console.log(`  bifrost build [--out dir] [--json]       Compile 16KB arm64-v8a libVkLayer_bifrost.so & libvkshim.so`);
    console.log(`  bifrost probe [--json]                   Compare stock Mali Vulkan vs Bifröst on live hardware`);
    console.log(`  bifrost selftest [--json]                Run 6-stage live GPU BCn/ETC2/AFBC/SPIR-V verification`);
    console.log(`  bifrost stage-apk <jniLibsDir> [opts]    Stage 16KB binaries into an Android APK project`);
    console.log(`  bifrost profile [list|show|env] [name]   Inspect Helio G99 / Mali tuning profiles`);
    code = cmd ? 2 : 0;
  }
  process.exit(code);
}
