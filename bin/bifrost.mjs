#!/usr/bin/env node
/**
 * Bifröst CLI (`bifrost` v1.5.0) — Zero-dependency Node.js (>=20) builder, ELF64 RPATH & symbol
 * hygiene verifier, live Mali hardware prober, APK `jniLibs` stager, and 10-stage GPU certification runner.
 */
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync, spawnSync } from "node:child_process";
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
 * Built-in ELF64 16 KB alignment, congruence, DT_RUNPATH & DT_TEXTREL hygiene verifier.
 */
export function verifyElf64Alignment(filePath) {
  const buf = fs.readFileSync(filePath);
  const phOff = Number(buf.readBigUInt64LE(32));
  const phEntSize = buf.readUInt16LE(54);
  const phNum = buf.readUInt16LE(56);
  let minAlign = Infinity;
  let congruent = true;
  let hasRunpath = false;
  let hasTextrel = false;

  for (let i = 0; i < phNum; i++) {
    const off = phOff + i * phEntSize;
    const pType = buf.readUInt32LE(off);
    if (pType === 1 /* PT_LOAD */) {
      const pOffset = buf.readBigUInt64LE(off + 8);
      const pVaddr = buf.readBigUInt64LE(off + 16);
      const pAlign = Number(buf.readBigUInt64LE(off + 48));
      if (pAlign < minAlign) minAlign = pAlign;
      if ((pOffset % 16384n) !== (pVaddr % 16384n)) congruent = false;
    } else if (pType === 2 /* PT_DYNAMIC */) {
      const dynOff = Number(buf.readBigUInt64LE(off + 8));
      const dynSize = Number(buf.readBigUInt64LE(off + 32));
      const count = Math.floor(dynSize / 16);
      for (let j = 0; j < count; j++) {
        const dTag = buf.readBigInt64LE(dynOff + j * 16);
        const dVal = buf.readBigUInt64LE(dynOff + j * 16 + 8);
        if (dTag === 0n) break;
        if (dTag === 15n || dTag === 29n) hasRunpath = true;
        if (dTag === 22n /* DT_TEXTREL */) hasTextrel = true;
        if (dTag === 30n /* DT_FLAGS */ && (dVal & 4n /* DF_TEXTREL */) !== 0n) hasTextrel = true;
      }
    }
  }
  return {
    aligned16kb: minAlign >= 16384 && congruent && !hasRunpath && !hasTextrel,
    minAlign,
    congruent,
    hasRunpath,
    hasTextrel,
    sizeBytes: buf.length,
  };
}


/* ---- Capability registry (single source of truth: src/registry.c) ---- */

const CLASS_NAMES = {
  BIFROST_CLASS_NATIVE: "native",
  BIFROST_CLASS_EXACT: "exact",
  BIFROST_CLASS_VARIANT: "variant",
  BIFROST_CLASS_APPROX: "approx",
  BIFROST_CLASS_STUB: "stub",
  BIFROST_CLASS_IMPOSSIBLE: "impossible",
};
const RISK_NAMES = {
  BIFROST_RISK_TILE_FLUSH: "tile_flush",
  BIFROST_RISK_LOSSY: "lossy",
  BIFROST_RISK_EXTRA_MEMORY: "extra_memory",
  BIFROST_RISK_EXTRA_THREAD: "extra_thread",
  BIFROST_RISK_STATE_REWRITE: "state_rewrite",
};

export function parseRegistry(sourceText) {
  const entries = [];
  const re = /\{\s*"([a-z0-9_]+)",\s*(BIFROST_CLASS_[A-Z]+),\s*("(?:[^"\\]|\\.)*"|NULL),\s*([^,]+),\s*("(?:[^"\\]|\\.)*"|NULL),\s*"([a-z0-9_]+)",\s*"((?:[^"\\]|\\.)*)"\s*\}/g;
  let m;
  while ((m = re.exec(sourceText)) !== null) {
    const unq = (s) => (s === "NULL" ? null : JSON.parse(s));
    const risks = m[4]
      .split("|")
      .map((s) => s.trim())
      .filter((s) => s && s !== "0")
      .map((s) => {
        if (!RISK_NAMES[s]) throw new Error(`registry: unknown risk flag ${s} in entry ${m[1]}`);
        return RISK_NAMES[s];
      });
    if (!CLASS_NAMES[m[2]]) throw new Error(`registry: unknown class ${m[2]} in entry ${m[1]}`);
    entries.push({
      id: m[1],
      class: CLASS_NAMES[m[2]],
      vk_feature: unq(m[3]),
      risks,
      counter: unq(m[5]),
      test_id: m[6],
      note: JSON.parse(`"${m[7]}"`),
    });
  }
  if (entries.length === 0) throw new Error("registry: no entries parsed from src/registry.c");
  const seen = new Set();
  for (const e of entries) {
    if (seen.has(e.id)) throw new Error(`registry: duplicate feature id ${e.id}`);
    seen.add(e.id);
    if (e.class !== "impossible" && e.class !== "native" && !e.counter) {
      throw new Error(`registry: entry ${e.id} (${e.class}) has no telemetry counter`);
    }
    if (e.class === "impossible" && e.counter) {
      throw new Error(`registry: impossible entry ${e.id} must not name a counter`);
    }
  }
  return entries;
}

export function loadRegistry() {
  return parseRegistry(fs.readFileSync(path.join(ROOT, "src", "registry.c"), "utf8"));
}

export function registryMarkdownTable(entries) {
  const lines = [
    "| Feature | Class | Vulkan name | Risks | Telemetry counter |",
    "|---|---|---|---|---|",
  ];
  for (const e of entries) {
    lines.push(
      `| \`${e.id}\` | ${e.class} | ${e.vk_feature ? `\`${e.vk_feature}\`` : "—"} | ${e.risks.join(", ") || "—"} | ${e.counter ? `\`${e.counter}\`` : "—"} |`
    );
  }
  return lines.join("\n");
}

export function cmdRegistry(flags) {
  const entries = loadRegistry();
  if (flags.json) {
    console.log(JSON.stringify({ version: "1.5.0", features: entries }, null, 2));
  } else {
    for (const e of entries) {
      console.log(`${e.id.padEnd(28)} ${e.class.padEnd(11)} ${e.vk_feature ?? ""}`);
    }
  }
  return 0;
}

export function cmdDocs(flags) {
  const entries = loadRegistry();
  const readmePath = path.join(ROOT, "README.md");
  const readme = fs.readFileSync(readmePath, "utf8");
  const begin = "<!-- BEGIN GENERATED REGISTRY TABLE -->";
  const end = "<!-- END GENERATED REGISTRY TABLE -->";
  const bi = readme.indexOf(begin);
  const ei = readme.indexOf(end);
  if (bi < 0 || ei < 0 || ei < bi) {
    console.error("README.md is missing the generated registry table markers");
    return 2;
  }
  const generated = `${begin}\n${registryMarkdownTable(entries)}\n${end}`;
  const updated = readme.slice(0, bi) + generated + readme.slice(ei + end.length);
  if (flags.check) {
    if (updated !== readme) {
      console.error("README registry table is stale; run: node bin/bifrost.mjs docs");
      return 1;
    }
    console.log("README registry table is up to date");
    return 0;
  }
  fs.writeFileSync(readmePath, updated);
  console.log(`README registry table regenerated (${entries.length} features)`);
  return 0;
}

function parseFlags(args) {
  const flags = { json: false, cmake: false, check: false, out: DEFAULT_OUT, mode: "both", profile: "helio-g99-balanced", deviceReport: null, input: null, positional: [] };
  for (let i = 0; i < args.length; i++) {
    const a = args[i];
    if (a === "--json") flags.json = true;
    else if (a === "--check") flags.check = true;
    else if (a === "--device-report" && args[i + 1]) flags.deviceReport = path.resolve(args[++i]);
    else if (a === "--input" && args[i + 1]) flags.input = path.resolve(args[++i]);
    else if (a === "--cmake") flags.cmake = true;
    else if (a === "--out" && args[i + 1]) flags.out = path.resolve(args[++i]);
    else if (a === "--mode" && args[i + 1]) flags.mode = args[++i];
    else if (a === "--profile" && args[i + 1]) flags.profile = args[++i];
    else flags.positional.push(a);
  }
  return flags;
}


/* ---- Device report + profile schemas (profiles/schema/*.schema.json) ---- */

const FORBIDDEN_REPORT_FIELDS = [
  "user_name", "username", "device_serial", "serial", "android_id", "imei",
  "ip_address", "location", "installed_apps", "home_dir", "file_paths",
];
const CLASS_RANK = { native: 0, exact: 1, variant: 2, approx: 3, stub: 4, impossible: 5 };

export function validateDeviceReport(data) {
  const errors = [];
  if (!data || typeof data !== "object") return ["device report is not an object"];
  if (data.schema_version !== 1) errors.push("schema_version must be 1");
  if (data.kind !== "bifrost-device-report") errors.push('kind must be "bifrost-device-report"');
  for (const f of ["version", "gpu_name", "vendor_id", "device_id", "driver_version_raw", "api_version"]) {
    if (typeof data[f] !== "string" || !data[f]) errors.push(`${f} must be a non-empty string`);
  }
  if (!Array.isArray(data.native_extensions)) errors.push("native_extensions must be an array");
  if (!data.native_features || typeof data.native_features !== "object") errors.push("native_features must be an object");
  if (!data.formats || typeof data.formats !== "object") errors.push("formats must be an object");
  if (!Array.isArray(data.micro_tests)) errors.push("micro_tests must be an array");
  else {
    for (const mt of data.micro_tests) {
      if (!mt.group || !["passed", "failed", "crashed", "timeout", "not_applicable"].includes(mt.status)) {
        errors.push(`micro_tests entry invalid: ${JSON.stringify(mt)}`);
      }
    }
  }
  for (const f of FORBIDDEN_REPORT_FIELDS) {
    if (f in data) errors.push(`forbidden privacy field present: ${f}`);
  }
  return errors;
}

export function validateProfile(data, registry = loadRegistry()) {
  const errors = [];
  if (!data || typeof data !== "object") return ["profile is not an object"];
  if (!/^[a-z0-9][a-z0-9-]*$/.test(data.id ?? "")) errors.push("id must be kebab-case");
  if (!data.label) errors.push("label is required");
  if (!["stable", "balanced", "quality"].includes(data.mode)) errors.push("mode must be stable|balanced|quality");
  if (!data.env || typeof data.env !== "object") errors.push("env must be an object");
  if (!Array.isArray(data.requires)) errors.push("requires must be an array");
  else {
    const ids = new Set(registry.map((e) => e.id));
    for (const r of data.requires) {
      if (!ids.has(r.id)) errors.push(`requires unknown feature id: ${r.id}`);
      if (!(r.max_class in CLASS_RANK) || r.max_class === "impossible") {
        errors.push(`requires ${r.id}: max_class must be native|exact|variant|approx|stub`);
      }
    }
  }
  if (!("tested" in data)) errors.push("tested is required (null when untested)");
  else if (data.tested !== null) {
    for (const f of ["device", "bifrost_version", "date"]) {
      if (!data.tested[f]) errors.push(`tested.${f} is required`);
    }
  }
  return errors;
}

/* Effective class of a registry entry on a device: native wins. */
export function effectiveClass(entry, deviceReport) {
  if (entry.vk_feature && deviceReport.native_extensions?.includes(entry.vk_feature)) return "native";
  if (entry.vk_feature && deviceReport.native_features?.[entry.vk_feature] === true) return "native";
  return entry.class;
}

export function buildReport(deviceReport, profile, registry = loadRegistry()) {
  const deviceErrors = validateDeviceReport(deviceReport);
  if (deviceErrors.length) throw new Error(`invalid device report: ${deviceErrors.join("; ")}`);
  const profileErrors = validateProfile(profile, registry);
  if (profileErrors.length) throw new Error(`invalid profile: ${profileErrors.join("; ")}`);

  const spoofMode = profile.env.BIFROST_SPOOF ?? "honest";
  const features = registry.map((e) => ({
    id: e.id,
    class: effectiveClass(e, deviceReport),
    registry_class: e.class,
    vk_feature: e.vk_feature,
    risks: e.risks,
    counter: e.counter,
    note: e.note,
  }));
  const byId = Object.fromEntries(features.map((f) => [f.id, f]));

  const rejections = [];
  for (const r of profile.requires) {
    const f = byId[r.id];
    if (CLASS_RANK[f.class] > CLASS_RANK[r.max_class]) {
      rejections.push({
        id: r.id,
        reason: `profile accepts at most ${r.max_class}, device provides ${f.class}: ${f.note}`,
      });
    }
    if (f.class === "stub" && spoofMode !== "compat") {
      rejections.push({
        id: r.id,
        reason: "stub features are not advertised in honest mode; use a compat profile explicitly",
      });
    }
  }
  const approxCount = features.filter((f) => f.class === "approx").length;
  const verdict = rejections.length
    ? "not_supported"
    : approxCount > 0
      ? "maybe"
      : "supported";
  return {
    schema_version: 1,
    kind: "bifrost-report",
    version: "1.5.0",
    synthetic_device_report: deviceReport.synthetic === true,
    device: {
      gpu_name: deviceReport.gpu_name,
      vendor_id: deviceReport.vendor_id,
      device_id: deviceReport.device_id,
      driver_version_raw: deviceReport.driver_version_raw,
      api_version: deviceReport.api_version,
    },
    profile: { id: profile.id, mode: profile.mode, spoof_mode: spoofMode, tested: profile.tested },
    verdict,
    rejections,
    features,
    micro_tests: deviceReport.micro_tests,
    player_summary:
      verdict === "supported"
        ? `Supported on ${deviceReport.gpu_name}`
        : verdict === "maybe"
          ? `Maybe on ${deviceReport.gpu_name}: ${approxCount} approximated feature(s)`
          : `Not supported on ${deviceReport.gpu_name}: ${rejections.map((r) => r.id).join(", ")}`,
  };
}

export function cmdReport(flags) {
  let deviceReport;
  if (flags.deviceReport) {
    deviceReport = JSON.parse(fs.readFileSync(flags.deviceReport, "utf8"));
  } else {
    /* On-device path: probe this hardware first. */
    const benchOut = path.join(flags.out, "bifrost_bench");
    const shimOut = path.join(flags.out, "libvkshim.so");
    if (!fs.existsSync(benchOut) || !fs.existsSync(shimOut)) cmdBuild({ ...flags, json: true });
    const raw = execFileSync(benchOut, ["--probe-json", shimOut, "/system/lib64/libvulkan.so"], {
      env: cleanBionicEnv(),
      encoding: "utf8",
    });
    deviceReport = JSON.parse(raw);
    deviceReport.micro_tests = runMicroTests(benchOut);
  }
  const profilePath = path.join(ROOT, "profiles", `${flags.profile}.json`);
  if (!fs.existsSync(profilePath)) {
    console.error(`Unknown profile: ${flags.profile}`);
    return 2;
  }
  const profile = JSON.parse(fs.readFileSync(profilePath, "utf8"));
  let report;
  try {
    report = buildReport(deviceReport, profile);
  } catch (err) {
    console.error(String(err.message ?? err));
    return 2;
  }
  if (flags.json) {
    console.log(JSON.stringify(report, null, 2));
  } else {
    console.log(report.player_summary);
    console.log(`profile ${report.profile.id} (${report.profile.mode}, spoof=${report.profile.spoof_mode}, tested=${report.profile.tested ? "yes" : "no"})`);
    if (report.synthetic_device_report) console.log("note: synthetic device report fixture, not captured from hardware");
    for (const f of report.features) console.log(`  ${f.id.padEnd(28)} ${f.class}`);
    for (const r of report.rejections) console.log(`  REJECT ${r.id}: ${r.reason}`);
  }
  return report.verdict === "not_supported" ? 1 : 0;
}

export function runMicroTests(benchOut, stockSo = "/system/lib64/libvulkan.so") {
  const results = [];
  for (const group of ["format_props", "robust_access", "swapchain_blit"]) {
    const r = spawnSync(benchOut, ["--micro-test", group, stockSo], {
      env: cleanBionicEnv(),
      encoding: "utf8",
      timeout: 10000,
    });
    if (r.error && r.error.code === "ETIMEDOUT") {
      results.push({ group, status: "timeout", detail: "micro-test exceeded 10s" });
    } else if (r.signal) {
      results.push({ group, status: "crashed", detail: `killed by ${r.signal}` });
    } else {
      try {
        results.push(JSON.parse(r.stdout.trim().split("\n").pop()));
      } catch {
        results.push({ group, status: "crashed", detail: `unparseable output, exit ${r.status}` });
      }
    }
  }
  return results;
}


/* ---- Benchmark protocol (1.5.0): three conditions x five runs, median.
 * The protocol refuses to fabricate: without measured device runs it
 * emits the plan with status "device_unproven" and null medians. With
 * runs it reports medians, deltas vs stock, and negative results
 * (conditions where Bifröst is slower) as first-class output. ---- */

export const BENCH_CONDITIONS = [
  { id: "stock", label: "Stock driver, no Bifröst", env: {} },
  { id: "bifrost_honest", label: "Bifröst honest mode, governor off",
    env: { BIFROST_SPOOF: "honest" } },
  { id: "bifrost_governor_balanced", label: "Bifröst honest + governor Seimbang",
    env: { BIFROST_SPOOF: "honest", BIFROST_GOVERNOR: "balanced" } },
];
export const BENCH_RUNS_REQUIRED = 5;
const BENCH_METRICS = ["frame_p50_ms", "frame_p95_ms", "frame_p99_ms", "fps_mean"];

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const mid = Math.floor(sorted.length / 2);
  return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

export function validateBenchRuns(data) {
  const errors = [];
  if (!data || typeof data !== "object") return ["benchmark input is not an object"];
  if (data.schema_version !== 1) errors.push("schema_version must be 1");
  if (data.kind !== "bifrost-bench-runs") errors.push('kind must be "bifrost-bench-runs"');
  if (!data.device || typeof data.device.gpu_name !== "string" || !data.device.gpu_name)
    errors.push("device.gpu_name is required (measured runs must name the device)");
  if (!Array.isArray(data.runs)) { errors.push("runs must be an array"); return errors; }
  const ids = new Set(BENCH_CONDITIONS.map((c) => c.id));
  const counts = {};
  for (const run of data.runs) {
    if (!ids.has(run.condition)) { errors.push(`unknown condition: ${run.condition}`); continue; }
    counts[run.condition] = (counts[run.condition] ?? 0) + 1;
    for (const m of BENCH_METRICS) {
      if (typeof run[m] !== "number" || !(run[m] > 0))
        errors.push(`run ${run.condition}: ${m} must be a positive number`);
    }
  }
  for (const c of BENCH_CONDITIONS) {
    if (counts[c.id] !== BENCH_RUNS_REQUIRED)
      errors.push(`condition ${c.id}: protocol requires exactly ${BENCH_RUNS_REQUIRED} runs, got ${counts[c.id] ?? 0}`);
  }
  for (const f of FORBIDDEN_REPORT_FIELDS) {
    if (f in data) errors.push(`forbidden privacy field present: ${f}`);
  }
  return errors;
}

export function buildBenchReport(data) {
  if (!data) {
    return {
      schema_version: 1,
      kind: "bifrost-bench-report",
      status: "device_unproven",
      note: "No measured device runs supplied. Medians are null, not estimated. " +
            "Run the three conditions five times each on the target Mali device " +
            "(bifrost_bench --governor-test) and pass the runs JSON via --input.",
      conditions: BENCH_CONDITIONS,
      runs_required_per_condition: BENCH_RUNS_REQUIRED,
      medians: null,
      deltas_vs_stock_percent: null,
      negative_results: [],
      verdict: "unproven",
    };
  }
  const errors = validateBenchRuns(data);
  if (errors.length) throw new Error(`invalid benchmark runs: ${errors.join("; ")}`);
  const medians = {};
  for (const c of BENCH_CONDITIONS) {
    const runs = data.runs.filter((r) => r.condition === c.id);
    medians[c.id] = Object.fromEntries(
      BENCH_METRICS.map((m) => [m, median(runs.map((r) => r[m]))]));
  }
  const deltas = {};
  const negative = [];
  for (const c of BENCH_CONDITIONS.slice(1)) {
    deltas[c.id] = {};
    for (const m of BENCH_METRICS) {
      const pct = (medians[c.id][m] - medians.stock[m]) / medians.stock[m] * 100;
      deltas[c.id][m] = Math.round(pct * 100) / 100;
    }
    /* Negative result: frame-time medians worse than stock beyond a 2%
     * noise band, or mean fps lower beyond the same band. Reported,
     * never hidden. */
    if (deltas[c.id].frame_p95_ms > 2 || deltas[c.id].fps_mean < -2) {
      negative.push({
        condition: c.id,
        frame_p95_delta_percent: deltas[c.id].frame_p95_ms,
        fps_mean_delta_percent: deltas[c.id].fps_mean,
        note: "Bifröst median is worse than stock on this device/workload; " +
              "the protocol reports it instead of averaging it away.",
      });
    }
  }
  const helps = BENCH_CONDITIONS.slice(1).some(
    (c) => deltas[c.id].frame_p95_ms < -2 || deltas[c.id].fps_mean > 2);
  return {
    schema_version: 1,
    kind: "bifrost-bench-report",
    status: "measured",
    device: data.device,
    conditions: BENCH_CONDITIONS,
    runs_required_per_condition: BENCH_RUNS_REQUIRED,
    medians,
    deltas_vs_stock_percent: deltas,
    negative_results: negative,
    verdict: negative.length && helps ? "mixed" :
             negative.length ? "hurts" : helps ? "helps" : "no_difference",
  };
}

export function cmdBenchProtocol(flags) {
  let data = null;
  if (flags.input) {
    try {
      data = JSON.parse(fs.readFileSync(flags.input, "utf8"));
    } catch (e) {
      console.error(`bench-protocol: cannot read --input: ${e.message}`);
      return 2;
    }
  }
  let report;
  try {
    report = buildBenchReport(data);
  } catch (e) {
    console.error(`bench-protocol: ${e.message}`);
    return 2;
  }
  if (flags.json) {
    console.log(JSON.stringify(report, null, 2));
    return 0;
  }
  console.log("=== Bifröst benchmark protocol: 3 conditions x 5 runs, median ===");
  for (const c of BENCH_CONDITIONS) console.log(`  ${c.id.padEnd(28)} ${c.label}`);
  if (report.status === "device_unproven") {
    console.log(`Status: device_unproven — ${report.note}`);
    return 0;
  }
  console.log(`Device: ${report.device.gpu_name}`);
  for (const c of BENCH_CONDITIONS) {
    const m = report.medians[c.id];
    console.log(`  ${c.id.padEnd(28)} p50=${m.frame_p50_ms}ms p95=${m.frame_p95_ms}ms p99=${m.frame_p99_ms}ms fps=${m.fps_mean}`);
  }
  for (const n of report.negative_results) {
    console.log(`  NEGATIVE ${n.condition}: p95 ${n.frame_p95_delta_percent}% fps ${n.fps_mean_delta_percent}% vs stock`);
  }
  console.log(`Verdict: ${report.verdict}`);
  return 0;
}

export function cmdBuild(flags) {
  const spvHeader = path.join(ROOT, "shaders", "generated", "bifrost_shaders_spv.h");
  if (!fs.existsSync(spvHeader)) {
    execFileSync(process.execPath, [path.join(ROOT, "scripts", "compile-shaders.mjs")], {
      stdio: flags.json ? "ignore" : "inherit",
    });
  }

  fs.mkdirSync(flags.out, { recursive: true });
  const layerOut = path.join(flags.out, "libVkLayer_bifrost.so");
  const shimOut = path.join(flags.out, "libvkshim.so");
  const sdkOut = path.join(flags.out, "libbifrost_sdk.so");
  const benchOut = path.join(flags.out, "bifrost_bench");

  if (flags.cmake) {
    const cmakeDir = path.join(flags.out, "cmake-build");
    fs.mkdirSync(cmakeDir, { recursive: true });
    execFileSync(
      "cmake",
      [
        "-S",
        ROOT,
        "-B",
        cmakeDir,
        `-DCMAKE_LIBRARY_OUTPUT_DIRECTORY=${flags.out}`,
        `-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${flags.out}`,
        "-DCMAKE_C_FLAGS=--target=aarch64-linux-android28",
      ],
      { stdio: flags.json ? "ignore" : "inherit" }
    );
    execFileSync("cmake", ["--build", cmakeDir, "--parallel"], {
      stdio: flags.json ? "ignore" : "inherit",
    });
  } else {
    const cc = process.env.CC || "clang";
    const coreSrcs = [
      "src/registry.c",
      "src/handle_map.c",
      "src/telemetry.c",
      "src/spoof_extensions.c",
      "src/timeline.c",
      "src/timeline_layer.c",
      "src/dynamic.c",
      "src/dynamic_layer.c",
      "src/governor.c",
      "src/governor_layer.c",
      "src/afbc_tbdr.c",
      "src/bcn_cpu_ref.c",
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

    const layerMap = path.join(ROOT, "src", "vk_layer.map");
    const shimMap = path.join(ROOT, "src", "vkshim.map");
    const stdioMode = flags.json ? "pipe" : "inherit";

    execFileSync(
      cc,
      [
        ...commonFlags,
        ...coreSrcs,
        ...link16k,
        `-Wl,--version-script=${layerMap}`,
        "-Wl,-soname,libVkLayer_bifrost.so",
        "-o",
        layerOut,
      ],
      { stdio: stdioMode }
    );
    execFileSync(
      cc,
      [
        ...commonFlags,
        ...coreSrcs,
        path.join(ROOT, "src/vkshim_entry.c"),
        ...link16k,
        `-Wl,--version-script=${shimMap}`,
        "-Wl,-soname,libvkshim.so",
        "-o",
        shimOut,
      ],
      { stdio: stdioMode }
    );
    execFileSync(
      cc,
      [
        ...commonFlags,
        path.join(ROOT, "src/sdk.c"),
        path.join(ROOT, "src/registry.c"),
        path.join(ROOT, "src/telemetry.c"),
        path.join(ROOT, "src/governor.c"),
        ...link16k,
        `-Wl,--version-script=${path.join(ROOT, "src/sdk.map")}`,
        "-Wl,-soname,libbifrost_sdk.so",
        "-o",
        sdkOut,
      ],
      { stdio: stdioMode }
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
        path.join(ROOT, "src/governor.c"),
        path.join(ROOT, "src/bcn_cpu_ref.c"),
        path.join(ROOT, "src/spirv_patch.c"),
        path.join(ROOT, "src/telemetry.c"),
        "-ldl",
        "-lm",
        "-lc",
        "-o",
        benchOut,
      ],
      { stdio: stdioMode }
    );
  }

  stripElf64Runpath(layerOut);
  stripElf64Runpath(shimOut);
  if (fs.existsSync(sdkOut)) stripElf64Runpath(sdkOut);
  stripElf64Runpath(benchOut);

  const layerCheck = verifyElf64Alignment(layerOut);
  const shimCheck = verifyElf64Alignment(shimOut);
  const sdkCheck = fs.existsSync(sdkOut) ? verifyElf64Alignment(sdkOut) : null;

  const result = {
    ok: layerCheck.aligned16kb && shimCheck.aligned16kb && (sdkCheck ? sdkCheck.aligned16kb : true),
    version: "1.5.0",
    outDir: flags.out,
    artifacts: {
      layer: { path: layerOut, ...layerCheck },
      shim: { path: shimOut, ...shimCheck },
      sdk: sdkCheck ? { path: sdkOut, ...sdkCheck } : null,
      bench: { path: benchOut, sizeBytes: fs.statSync(benchOut).size },
    },
  };

  if (flags.json) {
    console.log(JSON.stringify(result, null, 2));
  } else {
    console.log(`[Bifröst v1.5.0] Built arm64-v8a artifacts -> ${flags.out}`);
    console.log(`  - libVkLayer_bifrost.so (${layerCheck.sizeBytes} B, 16KB=${layerCheck.aligned16kb})`);
    console.log(`  - libvkshim.so          (${shimCheck.sizeBytes} B, 16KB=${shimCheck.aligned16kb})`);
    if (sdkCheck) console.log(`  - libbifrost_sdk.so     (${sdkCheck.sizeBytes} B, 16KB=${sdkCheck.aligned16kb})`);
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
  data.micro_tests = runMicroTests(benchOut);
  if (flags.json) {
    console.log(JSON.stringify(data, null, 2));
    return 0;
  }
  console.log(`=== Bifröst v1.5.0 Live Hardware Probe ===`);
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
  if (!fs.existsSync(benchOut) || !fs.existsSync(shimOut) || !fs.existsSync(layerOut)) {
    cmdBuild({ ...flags, json: true });
  }

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "bifrost-selftest-"));
  const telemetryPath = path.join(tmpDir, "telemetry.json");
  const cacheDir = path.join(tmpDir, "cache");
  fs.mkdirSync(cacheDir, { recursive: true });

  try {
    const stdout = execFileSync(benchOut, ["--selftest", shimOut, "/system/lib64/libvulkan.so", layerOut], {
      env: cleanBionicEnv({
        BIFROST_CACHE_DIR: cacheDir,
        BIFROST_TELEMETRY_PATH: telemetryPath,
        BIFROST_SPIRV_FIX: "1",
        BIFROST_SPIRV_FP16: "1",
        BIFROST_SWAPCHAIN_BLIT_RP: "on",
      }),
      encoding: "utf8",
    });

    /* Also run rgba8 (`mali-strict-compat`) and `cpu` reference mode live GPU verification */
    const rgba8TelPath = path.join(tmpDir, "telemetry_rgba8.json");
    const rgba8Out = execFileSync(benchOut, ["--selftest-modes", shimOut], {
      env: cleanBionicEnv({
        BIFROST_BCN_MODE: "rgba8",
        BIFROST_TELEMETRY_PATH: rgba8TelPath,
      }),
      encoding: "utf8",
    });
    const cpuTelPath = path.join(tmpDir, "telemetry_cpu.json");
    const cpuOut = execFileSync(benchOut, ["--selftest-modes", shimOut], {
      env: cleanBionicEnv({
        BIFROST_BCN_MODE: "cpu",
        BIFROST_TELEMETRY_PATH: cpuTelPath,
      }),
      encoding: "utf8",
    });

    const telemetry = JSON.parse(fs.readFileSync(telemetryPath, "utf8"));
    const rgba8Tel = JSON.parse(fs.readFileSync(rgba8TelPath, "utf8"));
    const cpuTel = JSON.parse(fs.readFileSync(cpuTelPath, "utf8"));
    const layerElf = verifyElf64Alignment(layerOut);
    const shimElf = verifyElf64Alignment(shimOut);

    const checks = {
      elf16kb_layer: layerElf.aligned16kb,
      elf16kb_shim: shimElf.aligned16kb,
      bcn_etc2_transcoded: telemetry.counters.bcn_blocks_transcoded_etc2 >= 32,
      bcn_hdr_bc6h_decoded: telemetry.counters.bcn_blocks_decoded_hdr >= 16,
      bcn_bc7_decoded: telemetry.counters.bcn_blocks_decoded_rgba8 >= 4096,
      bcn_rgba8_mode_verified: rgba8Tel.counters.bcn_blocks_decoded_rgba8 >= 32,
      bcn_cpu_mode_verified: cpuTel.counters.bcn_cpu_blocks_decoded >= 32,
      bcn_xxh3_disk_cache_hit: telemetry.counters.bcn_disk_cache_hits >= 1,
      bcn_vram_saved: telemetry.counters.bcn_vram_saved_bytes > 0,
      afbc_format_list_injected: telemetry.counters.afbc_format_list_injected >= 1,
      afbc_storage_bit_stripped: telemetry.counters.afbc_storage_bit_stripped >= 1,
      tbdr_lazy_tile_sram_bound: telemetry.counters.transient_lazy_depth_bound >= 1,
      tbdr_swapchain_blit_rp_rewritten: telemetry.counters.swapchain_blits_rewritten_rp >= 1,
      spirv_barriers_injected: telemetry.counters.spirv_barriers_injected >= 1,
      spirv_fp16_decorated: telemetry.counters.spirv_fp16_decorations_added >= 1,
      spirv_uv_highp_preserved: telemetry.counters.spirv_tainted_highp_preserved >= 1,
      sync2_translated: telemetry.counters.sync2_barriers_translated >= 1,
      queue_submit2_translated: telemetry.counters.queue_submit2_translated >= 1,
      copy2_translated: telemetry.counters.copy2_commands_translated >= 1,
    };

    const allOk = Object.values(checks).every(Boolean);

    if (flags.json) {
      console.log(JSON.stringify({ ok: allOk, checks, telemetry, rgba8Tel, cpuTel }, null, 2));
    } else {
      process.stdout.write(stdout);
      process.stdout.write(rgba8Out);
      process.stdout.write(cpuOut);
      console.log(`\n=== Bifröst v1.5.0 Certification Gates (${telemetry.gpu_name}) ===`);
      for (const [k, v] of Object.entries(checks)) {
        console.log(`  [${v ? "OK" : "FAIL"}] ${k}`);
      }
      console.log(`  VRAM saved on test textures: ${telemetry.counters.bcn_vram_saved_bytes} bytes`);
    }
    return allOk ? 0 : 1;
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
}

export function cmdStageApk(flags) {
  const target = flags.positional[0];
  if (!target) {
    console.error("Usage: bifrost stage-apk <path/to/app/src/main/jniLibs> [--mode both|layer|shim|sdk] [--profile helio-g99-balanced]");
    return 2;
  }
  const layerOut = path.join(flags.out, "libVkLayer_bifrost.so");
  const shimOut = path.join(flags.out, "libvkshim.so");
  const sdkOut = path.join(flags.out, "libbifrost_sdk.so");
  if (!fs.existsSync(layerOut) || !fs.existsSync(shimOut) || !fs.existsSync(sdkOut)) {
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
  if (flags.mode === "both" || flags.mode === "sdk") {
    const dst = path.join(abiDir, "libbifrost_sdk.so");
    fs.copyFileSync(sdkOut, dst);
    staged.push(dst);
    const headerDst = path.join(abiDir, "..", "bifrost_sdk.h");
    fs.copyFileSync(path.join(ROOT, "sdk/include/bifrost/bifrost_sdk.h"), headerDst);
    staged.push(headerDst);
  }

  const profilePath = path.join(ROOT, "profiles", `${flags.profile}.json`);
  const profile = fs.existsSync(profilePath) ? JSON.parse(fs.readFileSync(profilePath, "utf8")) : null;
  let profileManifest = null;
  if (profile) {
    profileManifest = path.join(abiDir, "..", "bifrost-profile.json");
    fs.writeFileSync(profileManifest, JSON.stringify(profile, null, 2) + "\n");
    staged.push(profileManifest);
  }

  if (flags.json) {
    console.log(JSON.stringify({ ok: true, abiDir, staged, profile, profileManifest }, null, 2));
  } else {
    console.log(`[Bifröst v1.5.0] Staged ${staged.length} 16KB arm64-v8a binaries into ${abiDir}`);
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
  else if (cmd === "registry") code = cmdRegistry(flags);
  else if (cmd === "docs") code = cmdDocs(flags);
  else if (cmd === "report") code = cmdReport(flags);
  else if (cmd === "bench-protocol") code = cmdBenchProtocol(flags);
  else {
    console.log(`Bifröst CLI (v1.5.0) — ARM Mali / Valhall Vulkan-on-Vulkan Bridge`);
    console.log(`Usage:`);
    console.log(`  bifrost build [--out dir] [--cmake] [--json] Compile 16KB arm64-v8a libVkLayer_bifrost.so & libvkshim.so`);
    console.log(`  bifrost probe [--json]                       Compare stock Mali Vulkan vs Bifröst on live hardware`);
    console.log(`  bifrost selftest [--json]                    Run 10-stage live GPU BC1-7/TBDR/SPIR-V/Sync2 certification`);
    console.log(`  bifrost stage-apk <jniLibsDir> [opts]        Stage 16KB binaries into an Android APK project`);
    console.log(`  bifrost profile [list|show|env] [name]       Inspect Helio G99 / Mali tuning profiles`);
    console.log(`  bifrost registry [--json]                    Capability registry: honest class per feature`);
    console.log(`  bifrost docs [--check]                       Regenerate README feature table from the registry`);
    console.log(`  bifrost report [--profile name] [--device-report file] [--json]  Porter/player report from device report + profile`);
    console.log(`  bifrost bench-protocol [--input runs.json] [--json]  3-condition x 5-run median benchmark; no input = device_unproven`);
    code = cmd ? 2 : 0;
  }
  process.exit(code);
}
