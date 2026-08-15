#!/usr/bin/env node

process.env.RGBX_FIXTURE_NAME = "Input Debug";
process.env.RGBX_FIXTURE_SLUG = "input-debug-v2";
process.env.RGBX_MODULE_SOURCE = "input_debug_v2.c";
process.env.RGBX_MODULE_HEADER = "input_debug_v2_module.h";
process.env.RGBX_MODULE_SYMBOL = "kInputDebugV2Module";

await import("./build-fluid-v3-module.mjs");
