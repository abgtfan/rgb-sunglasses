#!/usr/bin/env node

import { createHash } from "node:crypto";
import {
  accessSync,
  mkdtempSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";

const scriptDir = dirname(fileURLToPath(import.meta.url));
const fwRoot = resolve(scriptDir, "..");
const fixtureName = process.env.RGBX_FIXTURE_NAME ?? "Fluid";
const fixtureSlug = process.env.RGBX_FIXTURE_SLUG ?? "fluid-v3";
const sourceName = process.env.RGBX_MODULE_SOURCE ?? "fluid_v3.c";
const headerName = process.env.RGBX_MODULE_HEADER ?? "fluid_v3_module.h";
const headerSymbol = process.env.RGBX_MODULE_SYMBOL ?? "kFluidV3Module";
const sourcePath = join(fwRoot, "src/animations", sourceName);
const headerPath = join(fwRoot, "src/animations", headerName);
const statefulMemorySize = 32 * 1024;

function findClang18() {
  if (process.env.RGBX_LLVM_CLANG) {
    return process.env.RGBX_LLVM_CLANG;
  }
  const candidates = ["/opt/homebrew/opt/llvm@18/bin/clang", "clang-18"];
  for (const candidate of candidates) {
    if (candidate.startsWith("/")) {
      try {
        accessSync(candidate);
      } catch {
        continue;
      }
    }
    const version = spawnSync(candidate, ["--version"], { encoding: "utf8" });
    if (version.status === 0 && /clang version 18\./.test(version.stdout)) {
      return candidate;
    }
  }
  throw new Error(
    `LLVM clang 18 is required for deterministic ${fixtureName} fixture generation; ` +
      "set RGBX_LLVM_CLANG to its path",
  );
}

function readU32(bytes, state) {
  let value = 0;
  let shift = 0;
  for (;;) {
    if (state.offset >= bytes.length || shift >= 35) {
      throw new Error("malformed unsigned LEB128");
    }
    const byte = bytes[state.offset++];
    value |= (byte & 0x7f) << shift;
    if ((byte & 0x80) === 0) {
      return value >>> 0;
    }
    shift += 7;
  }
}

function encodeU32(value) {
  const output = [];
  do {
    let byte = value & 0x7f;
    value >>>= 7;
    if (value !== 0) {
      byte |= 0x80;
    }
    output.push(byte);
  } while (value !== 0);
  return Buffer.from(output);
}

function readS32(bytes, state) {
  let value = 0;
  let shift = 0;
  let byte;
  do {
    if (state.offset >= bytes.length || shift >= 35) {
      throw new Error("malformed signed LEB128");
    }
    byte = bytes[state.offset++];
    value |= (byte & 0x7f) << shift;
    shift += 7;
  } while ((byte & 0x80) !== 0);
  if (shift < 32 && (byte & 0x40) !== 0) {
    value |= ~0 << shift;
  }
  return value | 0;
}

function readName(bytes, state) {
  const length = readU32(bytes, state);
  if (length > bytes.length - state.offset) {
    throw new Error("name extends beyond its section");
  }
  const name = bytes.subarray(state.offset, state.offset + length).toString("utf8");
  state.offset += length;
  return name;
}

function linkedI32Global(bytes, wantedName) {
  let cursor = 8;
  let importedGlobals = 0;
  const globals = [];
  let exportedIndex;
  while (cursor < bytes.length) {
    const id = bytes[cursor++];
    const sizeState = { offset: cursor };
    const size = readU32(bytes, sizeState);
    cursor = sizeState.offset;
    if (size > bytes.length - cursor) {
      throw new Error("section extends beyond the module");
    }
    const payload = bytes.subarray(cursor, cursor + size);
    cursor += size;
    const state = { offset: 0 };
    if (id === 2) {
      const count = readU32(payload, state);
      for (let i = 0; i < count; ++i) {
        readName(payload, state);
        readName(payload, state);
        const kind = payload[state.offset++];
        if (kind !== 0) {
          if (kind === 3) {
            ++importedGlobals;
          }
          throw new Error(`${fixtureName} fixture may import functions only`);
        }
        readU32(payload, state);
      }
    } else if (id === 6) {
      const count = readU32(payload, state);
      for (let i = 0; i < count; ++i) {
        const valueType = payload[state.offset++];
        state.offset += 1;
        const opcode = payload[state.offset++];
        if (valueType !== 0x7f || opcode !== 0x41) {
          throw new Error(`${fixtureName} fixture globals must use i32.const initializers`);
        }
        globals.push(readS32(payload, state));
        if (payload[state.offset++] !== 0x0b) {
          throw new Error("malformed global initializer");
        }
      }
    } else if (id === 7) {
      const count = readU32(payload, state);
      for (let i = 0; i < count; ++i) {
        const name = readName(payload, state);
        const kind = payload[state.offset++];
        const index = readU32(payload, state);
        if (name === wantedName) {
          if (kind !== 3) {
            throw new Error(`${wantedName} is not an exported global`);
          }
          exportedIndex = index;
        }
      }
    }
  }
  if (exportedIndex === undefined || exportedIndex < importedGlobals) {
    throw new Error(`missing linked ${wantedName} global`);
  }
  const value = globals[exportedIndex - importedGlobals];
  if (value === undefined || value < 0) {
    throw new Error(`invalid linked ${wantedName} value`);
  }
  return value;
}

function rewriteExports(payload) {
  const state = { offset: 0 };
  const count = readU32(payload, state);
  const entries = [];
  for (let i = 0; i < count; ++i) {
    const nameLength = readU32(payload, state);
    const name = payload.subarray(state.offset, state.offset + nameLength);
    state.offset += nameLength;
    const kind = payload[state.offset++];
    const index = readU32(payload, state);
    const exportName = name.toString("utf8");
    if (kind === 0 && (exportName === "rgbx_init" || exportName === "rgbx_tick")) {
      entries.push({ name, kind, index });
    }
  }
  const output = [encodeU32(entries.length)];
  for (const entry of entries) {
    output.push(
      encodeU32(entry.name.length),
      entry.name,
      Buffer.from([entry.kind]),
      encodeU32(entry.index),
    );
  }
  return Buffer.concat(output);
}

function prepareStatefulModule(input) {
  if (input.length < 8 || !input.subarray(0, 8).equals(Buffer.from([0, 97, 115, 109, 1, 0, 0, 0]))) {
    throw new Error("compiler did not emit a WebAssembly v1 module");
  }

  let cursor = 8;
  let memorySections = 0;
  const output = [input.subarray(0, 8)];
  while (cursor < input.length) {
    const id = input[cursor++];
    const sizeState = { offset: cursor };
    const size = readU32(input, sizeState);
    cursor = sizeState.offset;
    if (size > input.length - cursor) {
      throw new Error("section extends beyond the module");
    }
    let payload = input.subarray(cursor, cursor + size);
    cursor += size;

    if (id === 4) {
      continue;
    }
    if (id === 5) {
      ++memorySections;
      // One memory, min=max=1, custom 32 KiB page: flags 0x01 | 0x08,
      // followed by min, max, and log2(page size).
      payload = Buffer.from([0x01, 0x09, 0x01, 0x01, 0x0f]);
    } else if (id === 7) {
      payload = rewriteExports(payload);
    } else if (id === 9 || id === 11) {
      throw new Error(`${fixtureName} fixture must not contain element or data segments`);
    }
    output.push(Buffer.from([id]), encodeU32(payload.length), payload);
  }
  if (memorySections !== 1) {
    throw new Error(`expected one memory section, found ${memorySections}`);
  }
  return Buffer.concat(output);
}

function makeHeader(moduleBytes, sha256) {
  const rows = [];
  for (let offset = 0; offset < moduleBytes.length; offset += 16) {
    const values = Array.from(moduleBytes.subarray(offset, offset + 16), (value) =>
      `0x${value.toString(16).padStart(2, "0")}`,
    );
    rows.push(`    ${values.join(", ")},`);
  }
  return [
    "#pragma once",
    "",
    "#include <cstddef>",
    "#include <cstdint>",
    "",
    `// Pure-guest RGBX stateful profile form of ${sourceName}. LLVM 18.1.8 emits`,
    "// a fixed one-page module; the deterministic post-link step selects Wasm3's",
    "// 32 KiB custom page, removes the unused table, and hides internal exports.",
    "// All effect logic and rendering execute as Wasm bytecode.",
    `// SHA-256: ${sha256}.`,
    `inline constexpr uint8_t ${headerSymbol}[] = {`,
    ...rows,
    "};",
    "",
  ].join("\n");
}

const temporaryDir = mkdtempSync(join(tmpdir(), `rgbx-${fixtureSlug}-`));
try {
  const rawPath = join(temporaryDir, `${fixtureSlug}.raw.wasm`);
  const clang = findClang18();
  const result = spawnSync(
    clang,
    [
      "--target=wasm32-unknown-unknown",
      "-O2",
      "-fno-jump-tables",
      "-ffreestanding",
      "-fno-builtin",
      "-fno-math-errno",
      "-nostdlib",
      "-Wl,--no-entry",
      "-Wl,--allow-undefined",
      "-Wl,--export=rgbx_init",
      "-Wl,--export=rgbx_tick",
      "-Wl,--export=__heap_base",
      "-Wl,--compress-relocations",
      "-Wl,--strip-all",
      "-Wl,--stack-first",
      "-Wl,-z,stack-size=4096",
      "-Wl,--initial-memory=65536",
      "-Wl,--max-memory=65536",
      sourcePath,
      "-o",
      rawPath,
    ],
    { encoding: "utf8" },
  );
  if (result.status !== 0) {
    process.stderr.write(result.stdout);
    process.stderr.write(result.stderr);
    process.exit(result.status ?? 1);
  }

  const rawBytes = readFileSync(rawPath);
  const heapBase = linkedI32Global(rawBytes, "__heap_base");
  if (heapBase > statefulMemorySize) {
    throw new Error(
      `linked ${fixtureName} image needs ${heapBase} bytes, exceeding the ` +
        `${statefulMemorySize}-byte stateful page`,
    );
  }
  const moduleBytes = prepareStatefulModule(rawBytes);
  const sha256 = createHash("sha256").update(moduleBytes).digest("hex");
  const header = makeHeader(moduleBytes, sha256);
  let currentHeader = "";
  try {
    currentHeader = readFileSync(headerPath, "utf8");
  } catch (error) {
    if (error.code !== "ENOENT") {
      throw error;
    }
  }
  if (process.env.RGBX_SKIP_HEADER !== "1" && currentHeader !== header) {
    writeFileSync(headerPath, header);
  }
  if (process.env.RGBX_WASM_OUTPUT) {
    writeFileSync(resolve(process.env.RGBX_WASM_OUTPUT), moduleBytes);
  }
  console.log(
    `${fixtureName} RGBX module: ${moduleBytes.length} bytes, linked image ${heapBase}/` +
      `${statefulMemorySize} bytes, SHA-256 ${sha256}`,
  );
} finally {
  rmSync(temporaryDir, { recursive: true, force: true });
}
