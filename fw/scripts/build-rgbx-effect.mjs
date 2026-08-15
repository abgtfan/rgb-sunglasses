#!/usr/bin/env node

import { mkdtempSync, mkdirSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const fwRoot = resolve(scriptDir, "..");
const effect = process.argv[2];
if (!effect || !/^[a-z0-9][a-z0-9_-]*$/.test(effect)) {
  console.error("Usage: build-rgbx-effect.mjs <effect> [output.rgbx]");
  process.exit(2);
}

const manifestPath = join(fwRoot, "rgbx", `${effect}.json`);
const manifest = JSON.parse(readFileSync(manifestPath, "utf8"));
const outputPath = resolve(
  process.argv[3] ?? join(fwRoot, "build", "extensions", `${effect}.rgbx`),
);
mkdirSync(dirname(outputPath), { recursive: true });

const temporaryDir = mkdtempSync(join(tmpdir(), `rgbx-package-${effect}-`));
try {
  const wasmPath = join(temporaryDir, `${effect}.wasm`);
  const sourceName = basename(resolve(dirname(manifestPath), manifest.sourceFile));
  const compile = spawnSync(process.execPath, [join(scriptDir, "build-fluid-v3-module.mjs")], {
    stdio: "inherit",
    env: {
      ...process.env,
      RGBX_FIXTURE_NAME: manifest.displayName,
      RGBX_FIXTURE_SLUG: effect,
      RGBX_MODULE_SOURCE: sourceName,
      RGBX_SKIP_HEADER: "1",
      RGBX_WASM_OUTPUT: wasmPath,
    },
  });
  if (compile.status !== 0) process.exit(compile.status ?? 1);

  const pack = spawnSync(
    process.execPath,
    [join(scriptDir, "package-rgbx.mjs"), manifestPath, wasmPath, outputPath],
    { stdio: "inherit" },
  );
  if (pack.status !== 0) process.exit(pack.status ?? 1);
  console.log(`Wrote ${outputPath}`);
} finally {
  rmSync(temporaryDir, { recursive: true, force: true });
}
