#!/usr/bin/env node

import { createHash } from "node:crypto";
import { readFileSync, writeFileSync } from "node:fs";
import { dirname, resolve } from "node:path";

function fail(message) {
  throw new Error(message);
}

function typeAndLength(major, value) {
  if (!Number.isInteger(value) || value < 0 || value > 0xffffffff) {
    fail(`CBOR length/value is outside uint32: ${value}`);
  }
  if (value < 24) return Buffer.from([(major << 5) | value]);
  if (value <= 0xff) return Buffer.from([(major << 5) | 24, value]);
  if (value <= 0xffff) {
    const output = Buffer.alloc(3);
    output[0] = (major << 5) | 25;
    output.writeUInt16BE(value, 1);
    return output;
  }
  const output = Buffer.alloc(5);
  output[0] = (major << 5) | 26;
  output.writeUInt32BE(value, 1);
  return output;
}

function cborUint(value) {
  return typeAndLength(0, value);
}

function cborBool(value) {
  return Buffer.from([value ? 0xf5 : 0xf4]);
}

function cborText(value) {
  const bytes = Buffer.from(value, "ascii");
  if (bytes.toString("ascii") !== value || /[^\x20-\x7e]/.test(value)) {
    fail(`manifest text must be printable ASCII: ${JSON.stringify(value)}`);
  }
  return Buffer.concat([typeAndLength(3, bytes.length), bytes]);
}

function cborBytes(value) {
  return Buffer.concat([typeAndLength(2, value.length), value]);
}

function cborArray(items) {
  return Buffer.concat([typeAndLength(4, items.length), ...items]);
}

const capabilityBits = { buttons: 1, imu: 2, audio: 4 };
const paramTypes = { uint32: 0, color: 1, bool: 2, string: 3 };

function boundedText(value, name, maxLength) {
  if (typeof value !== "string" || value.length === 0 || value.length > maxLength) {
    fail(`${name} must contain 1..${maxLength} ASCII bytes`);
  }
  return cborText(value);
}

function encodeManifest(spec, specPath) {
  if (!/^[a-z0-9][a-z0-9._-]{0,30}$/.test(spec.extensionId ?? "")) {
    fail("extensionId must match ^[a-z0-9][a-z0-9._-]{0,30}$");
  }
  if (!Array.isArray(spec.version) || spec.version.length !== 3) {
    fail("version must be [major, minor, patch]");
  }
  if (!Array.isArray(spec.geometry) || spec.geometry.length !== 2) {
    fail("geometry must be [width, height]");
  }

  let capabilities = 0;
  for (const capability of spec.capabilities ?? []) {
    if (!(capability in capabilityBits)) fail(`unknown capability: ${capability}`);
    capabilities |= capabilityBits[capability];
  }

  let sourceDigest = Buffer.alloc(0);
  if (spec.sourceFile) {
    const sourcePath = resolve(dirname(specPath), spec.sourceFile);
    sourceDigest = createHash("sha256").update(readFileSync(sourcePath)).digest();
  } else if (spec.sourceDigest) {
    if (!/^[0-9a-fA-F]{64}$/.test(spec.sourceDigest)) {
      fail("sourceDigest must be 64 hexadecimal characters");
    }
    sourceDigest = Buffer.from(spec.sourceDigest, "hex");
  }

  const params = spec.parameters ?? [];
  if (!Array.isArray(params) || params.length > 8) {
    fail("this glasses runtime admits at most 8 parameters per RGBX package");
  }
  let stringParams = 0;
  const encodedParams = params.map((param) => {
    if (!(param.type in paramTypes)) fail(`unknown parameter type: ${param.type}`);
    if (param.type === "string" && ++stringParams > 4) fail("at most four string parameters are allowed");
    let encodedDefault;
    if (param.type === "bool") {
      if (typeof param.default !== "boolean") fail(`${param.name} default must be boolean`);
      encodedDefault = cborBool(param.default);
    } else if (param.type === "string") {
      if (typeof param.default !== "string" || param.default.length > 31) {
        fail(`${param.name} string default must contain at most 31 ASCII bytes`);
      }
      encodedDefault = cborText(param.default);
    } else {
      if (!Number.isInteger(param.default) || param.default < 0 || param.default > 0xffffffff) {
        fail(`${param.name} default must be a uint32`);
      }
      if (param.type === "color" && param.default > 0xffffff) {
        fail(`${param.name} color default must be 0x000000..0xffffff`);
      }
      encodedDefault = cborUint(param.default);
    }
    return cborArray([
      cborUint(paramTypes[param.type]),
      boundedText(param.name, "parameter name", 19),
      encodedDefault,
    ]);
  });

  return cborArray([
    cborUint(1),
    cborText(spec.extensionId),
    boundedText(spec.displayName, "displayName", 31),
    cborArray(spec.version.map(cborUint)),
    cborUint(spec.rgbxAbi ?? 1),
    cborUint(spec.minimumFirmwareAbi ?? 1),
    cborArray(spec.geometry.map(cborUint)),
    cborUint(capabilities),
    cborUint(spec.memoryMaxBytes ?? 0),
    cborUint(spec.budgetClass ?? 0),
    boundedText(spec.sourceLanguage, "sourceLanguage", 15),
    boundedText(spec.compilerId, "compilerId", 31),
    boundedText(spec.compilerVersion, "compilerVersion", 15),
    cborBytes(sourceDigest),
    cborArray(encodedParams),
  ]);
}

function usage() {
  console.error("Usage: package-rgbx.mjs <manifest.json> <module.wasm> <output.rgbx>");
  process.exit(2);
}

const [manifestArg, wasmArg, outputArg] = process.argv.slice(2);
if (!manifestArg || !wasmArg || !outputArg) usage();

const manifestPath = resolve(manifestArg);
const wasmPath = resolve(wasmArg);
const outputPath = resolve(outputArg);
const spec = JSON.parse(readFileSync(manifestPath, "utf8"));
const manifest = encodeManifest(spec, manifestPath);
const wasm = readFileSync(wasmPath);
if (manifest.length === 0 || manifest.length > 2048) fail(`manifest is ${manifest.length} bytes`);
if (wasm.length < 8 || wasm.length > 8192) fail(`Wasm module is ${wasm.length} bytes`);
if (!wasm.subarray(0, 8).equals(Buffer.from([0, 97, 115, 109, 1, 0, 0, 0]))) {
  fail("input is not a WebAssembly v1 module");
}

const header = Buffer.alloc(20);
header.write("RGBX", 0, "ascii");
header.writeUInt16LE(1, 4);
header.writeUInt16LE(20, 6);
header.writeUInt32LE(manifest.length, 8);
header.writeUInt32LE(wasm.length, 12);
header.writeUInt32LE(0, 16);
const covered = Buffer.concat([header, manifest, wasm]);
const digest = createHash("sha256").update(covered).digest();
const output = Buffer.concat([covered, digest]);
writeFileSync(outputPath, output);
console.log(
  `${spec.displayName}: ${output.length}-byte RGBX package, ${wasm.length}-byte Wasm, ` +
    `SHA-256 ${createHash("sha256").update(output).digest("hex")}`,
);
