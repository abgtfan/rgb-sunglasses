# WebAssembly extension migration status

This ledger tracks the effects that must move from the LLEXT extension path to
the RGBX v2 WebAssembly path. Built-in firmware animations are not extension
migration targets.

## Current score

- Original LLEXT effects behaviorally ported to RGBX v2: **4 of 4 (100%)**.
- Complex pure-guest stateful proofs: **1 of 2** (`Fluid` complete,
  `Metaballs` next).
- Production-loadable RGBX packages: **0 of 4**.
- Shipped community effects behaviorally ported: **2 of 2 (100%)**.

All four original effects have behaviorally complete memoryless ports. The
proto0 candidate now embeds `Fluid`, an older emulator effect, as the first
stateful complex guest. Its WCSPH simulation, accelerometer gravity, four-band
onset and impulse policy, collisions, density splat, palette construction, and
frame emission all execute as Wasm bytecode. The host supplies bounded scalar
snapshots and accepts the same ordered native-RGB spans used by the memoryless
profile. Physics-only ticks use an explicit bounded `retain_frame` import and
publish the next complete guest-rendered frame after the staged simulation
step. There is no native Fluid accelerator and no packed framebuffer.

`cpptest` remains the hardware-verified focused fixture. The firmware has one
`APP_EXTENSION_RUNTIME` choice; proto0 selects Wasm3, so its generated
configuration, compile commands, and ELF omit LLEXT, the native extension host,
and the MCUmgr filesystem extension-upload surface. The legacy implementation
remains available only behind the mutually exclusive LLEXT comparison choice
until the production package path replaces it completely.

The proto0 sysbuild uses 832,980 of 900,608 application flash bytes. Zephyr's
RAM footprint report attributes 370,816 bytes to the application image. The RGBX v2
framebuffer remains 480 native `uint32_t` pixels; it is not packed to 24 bits.
Both span imports write directly into that native framebuffer, so there is no
packed-pixel decode in the render path.

The focused QEMU suite passes 20 of 20 cases. Representative memoryless ticks take 27.20
to 30.11 ms for `demo_wave`, 35.79 ms for `hello`, and 31.82 to 31.94 ms for
`plasma`. The six-particle Fluid profile measures 23.29 ms for its initial full
render, 6.12 ms for density, 4.38 ms for the first force half, 6.31 ms for the
second force half plus integration, and 23.08 ms for the next full render. Its
peak Wasm3 arena use is 43,252 of 49,152 bytes. The suite also proves the
fixed-memory admission rule, deterministic restart and frame retention, guest
trap and infinite-loop containment followed by recovery, and 1,000 reset and
recreate cycles without arena drift.

The retain-frame Fluid candidate is deployed on proto0. Its first full render
measured 7.08 ms guest CPU and 8.30 ms wall time. After activation settled, a
40-second console trace showed only isolated scheduler misses: one in 11.1
seconds, two in 6.1 seconds, and one in 6.8 seconds, rather than the earlier
continuous 30 to 60 misses per second. The deployed DFU package SHA-256 is
`97eb0da75e03118fc9dd4f7b29859b8a929be24e71f807481a677898557bd6b7`.

## Effect inventory

| Effect | Role | RGBX v2 status | Remaining work |
| --- | --- | --- | --- |
| `cpptest` | In-repo development and C++ integration fixture | Behaviorally ported and hardware-verified. QEMU matches the legacy integer plasma output for state, speed, color, and invert changes; proto0 sustained the frame target when this guest was embedded. | Reproducible phone compiler lowering, RGBX packaging, and production package-loader integration. |
| `plasma` | Registry-shipped community effect | Behaviorally ported and embedded in the current proto0 firmware candidate. Q15 sine initialization plus a second-order recurrence replaces per-pixel float math; palette-luma spans preserve the native framebuffer and pass golden parity and CPU gates. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |
| `demo_wave` | Registry-shipped community effect | Behaviorally ported from registry revision `9a0517a3d6236ba35d180f5a99da30b263b519e9`. Its 1,951-byte memoryless guest uses fixed-point sine, bounded audio and beat snapshots, ordered spans, and explicit good-moment signaling. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |
| `hello` | In-repo development and sandbox recovery fixture | Behaviorally ported as a 1,461-byte memoryless guest. It covers strings, buttons, IMU, audio, beats, parameters, good-moment signaling, and bounded numeric diagnostics. Legacy Crash and Hang parameters are inert; a test-only guest proves trap and timeout recovery. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |

## Complex guest proofs

| Effect | Source | Pure-guest status | Remaining work |
| --- | --- | --- | --- |
| `Fluid` | Older emulator effect | Complete, deployed MVP. The deterministic 6,532-byte module uses one fixed 16 KiB custom-page memory, f32 WCSPH, generation-tagged spatial hashing, staged pure-guest physics, and explicit retained-frame ticks. Six particles is the default; the guest accepts four through ten. `fw/scripts/build-fluid-v3-module.mjs` regenerates the embedded module from `fluid_v3.c` with LLVM 18 and records SHA-256 `d521d55f13e1fc6a89e2761ac1c51312898eb0a06fac4a54b879172285ac3081`. | Complete operator visual review, then turn the source and build recipe into a phone-compiler fixture and production RGBX package. |
| `Metaballs` | Older emulator effect | Not started on the stateful profile. | Port after Fluid hardware verification, using the same pure-guest and native-framebuffer constraints. |

`fw/sdk/tests/consumer/mathtest.c` is not a user-visible effect and is not part
of the four-effect denominator. Its symbol and toolchain coverage still needs a
WebAssembly replacement before the old SDK and LLEXT tooling are removed.

## RGBX v2 prototype contracts

The base profile is deliberately small and memoryless:

- required exports: `rgbx_init()` and `rgbx_tick(dt_ms)`;
- required imports: `rgbx_v2.param_u32(id)` plus exactly one drawing primitive,
  either `rgbx_v2.set_span8(first_pixel, color0, ..., color7)` or
  `rgbx_v2.set_luma_span8(first_pixel, foreground, background, luma0, ...,
  luma7)`;
- optional allowlisted imports: `rgbx_v2.input_u32(kind, index)`,
  `rgbx_v2.set_good_moment(value)`, `rgbx_v2.debug_u32(tag, value)`, and
  `rgbx_v2.retain_frame()`, with duplicate or unknown imports rejected;
- scalar input snapshots expose four audio-band Q16 values, 20 audio-display Q16
  values, a beat mask, a button mask, three-axis accelerometer and gyroscope
  milli-units, and the length or byte sum of four bounded 31-byte strings;
- each tick permits at most 16 parameter reads, 64 input reads, one
  good-moment update, and four numeric diagnostics;
- drawing calls must cover linear pixel offsets `0, 8, ..., 472` in order;
- palette luma is limited to 0 through 255 and is interpolated by the trusted
  host directly into native 24-bit RGB values held in `uint32_t` pixels;
- a tick commits exactly one output action: either exactly 60 valid spans
  produce all 480 pixels, or one `retain_frame()` call preserves the previous
  complete frame;
- retention is rejected before the first complete frame, and mixing retention
  with drawing or calling retention more than once traps the guest;
- no linear memory, table, start function, data segments, or element segments;
- one host-owned 480-pixel `uint32_t` framebuffer, with no packed-pixel decode
  in the render path;
- a 2 KiB module cap, 16 KiB fixed arena, 2 KiB Wasm value stack, at most eight
  functions, eight numeric globals, and 32 locals per function;
- a separate 250 ms activation compilation budget and the unchanged 50 ms
  steady-state tick CPU budget.

The stateful complex-guest prototype keeps the same import, framebuffer,
commit, timeout, MPU, and recovery boundaries, with these explicit deltas:

- exactly one guest-declared linear memory with minimum and maximum both one
  custom 16 KiB page; the maximum makes memory growth impossible;
- no table, start function, data segment, or element segment;
- f32 instructions enabled for guest simulation;
- an 8 KiB module cap, 49,152-byte fixed Wasm3 arena, 4 KiB value stack, and
  at most 48 locals per function;
- a 400 ms one-time activation compilation budget, while every frame retains
  the 50 ms CPU budget and 500 ms wall backstop.

The eight-pixel primitive is a measured requirement, not an aesthetic choice.
A faithful port using 480 `set_pixel` crossings exceeded the 50 ms QEMU tick
budget at about 55 ms. Replacing those with 60 spans but leaving interpreted
helper calls remained too close to the cap. The final plasma guest uses
branchless fixed-point rounding, a one-multiply second-order sine recurrence,
and palette-luma spans. It measures about 31.8 ms without floats, packed pixels,
or a 64 KiB WebAssembly memory page.

Fluid initially spent about 81 ms at only eight particles because it repeated
color interpolation and division for all 480 pixels. Palette construction and
ordered spans reduced that to about 41.3 ms in QEMU, but the first proto0 build
still used 11.75 ms of guest CPU and missed the approximately 11.1 ms display
cadence continuously. The final guest defaults to six particles, removes the
fixed 270-cell hash clear with generation tags, and stages density, two force
halves, integration, and rendering over four ticks. Physics ticks explicitly
retain the last complete frame; the guest publishes a new 60-span frame at
22.5 Hz. This keeps simulation and rendering policy in Wasm, preserves the
native framebuffer, and avoids weakening the sandbox budget or adding a packed
framebuffer path.

## What counts as complete

A behavioral port is complete when its admitted RGBX v2 guest matches the
legacy effect's framebuffer, state progression, parameter behavior, and
good-moment behavior under focused tests while respecting resource limits.

A production migration additionally requires:

1. deterministic on-phone source lowering and package emission;
2. firmware validation of the exact emitted profile;
3. the staged RGBX package connected to the production loader and animation
   registry;
4. phone-to-firmware deployment and activation;
5. proto0 CPU, flash, RAM, stack, and visual verification;
6. the Wasm runtime selected as the only active model, with the LLEXT host and
   upload surfaces absent from that build;
7. deletion of the now-inactive LLEXT host, SDK, simulator, and release paths
   after the remaining effects and recovery fixtures have replacements.

## Recommended order

1. Complete operator visual review of the cadence-verified pure-guest Fluid
   profile, then port Metaballs through the same stateful boundary.
2. Turn all checked guest sources into deterministic phone-compiler
   fixtures and load staged RGBX packages through the production candidate
   path.
3. Connect phone-to-firmware package deployment and activation, then collect
   proto0 CPU, visual, stack, flash, and RAM evidence for each effect.
4. Replace the remaining `mathtest` toolchain coverage with a Wasm fixture.
5. Delete the inactive LLEXT implementation and its remaining tooling.
