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
stateful proto0 profile embeds `Fluid`, an older emulator effect, as the first
stateful complex guest. Its WCSPH simulation, accelerometer gravity, four-band
onset and impulse policy, collisions, density splat, palette construction, and
frame emission all execute as Wasm bytecode. The host supplies bounded scalar
snapshots and accepts the same ordered native-RGB spans used by the memoryless
profile. Physics-only ticks use an explicit bounded `retain_frame` import and
publish the next complete guest-rendered frame after the staged simulation
step. There is no native Fluid accelerator and no packed framebuffer.

The currently deployed diagnostic build temporarily selects the pure-guest
`Input Debug` module ahead of Fluid with
`CONFIG_APP_WASM3_INPUT_DEBUG_PROTOTYPE=y`. The left 27 columns show the raw
accelerometer Y/Z projection, transformed from the measured proto0 sensor axes
into the worn display frame, as an eight-direction gravity arrow. A centered
orange marker means gravity is mostly normal to the panel plane. The right side
shows the peak of the 20 audio display buckets as a ten-row meter and flashes
its top strip when any audio beat bit is set. The guest reads the input ABI and
renders a complete frame every tick, with no smoothing or simulation state, so
it isolates input acquisition and host-to-guest delivery from Fluid physics.

`cpptest` remains the hardware-verified focused fixture. The firmware has one
`APP_EXTENSION_RUNTIME` choice; proto0 selects Wasm3, so its generated
configuration, compile commands, and ELF omit LLEXT, the native extension host,
and the MCUmgr filesystem extension-upload surface. The legacy implementation
remains available only behind the mutually exclusive LLEXT comparison choice
until the production package path replaces it completely.

The 500-particle proto0 sysbuild uses 847,980 of 900,608 application flash bytes.
Zephyr's RAM footprint report attributes 385,440 of 450,560 bytes to the
application image, leaving 65,120 bytes. The RGBX v2 framebuffer remains 480
native `uint32_t` pixels; it is not packed to 24 bits.
Both span imports write directly into that native framebuffer, so there is no
packed-pixel decode in the render path.

The focused QEMU suite passes 21 of 21 cases. The 500-particle Fluid guest
publishes its deterministic initial frame after 38 retained ticks, publishes a
tilt-and-beat-reactive frame after 421 more ticks, peaks at 43.70 ms CPU and
44.55 ms wall time, and uses 59,444 of the 65,536-byte Wasm3 arena. The suite
also proves the 32 KiB fixed-memory admission rule, deterministic restart,
initial-frame retention, guest trap and infinite-loop containment followed by
recovery, and 1,000 reset and recreate cycles without arena drift. The added
input-debug case proves that changing accelerometer direction changes the
arrow, worn-upright sensor +Z maps to display-down, audio level changes the
meter, the beat mask changes the beat strip, and Z-only gravity produces the
downward arrow. Physical input capture in the worn pose confirmed approximately
1 g on the stationary Z axis, with X and Y near zero. That evidence supersedes
the stale coordinate-frame document: proto0 sensor +Z points toward the crown
and must drive vertical display motion, while X is normal to the panel.

The 500-particle capacity candidate was deployed and remains the memory-capacity
baseline. It proved that the original particle envelope fits the
bounded memory design and executes without weakening the 50 ms sandbox budget.
It is not cadence-complete: the first post-deploy trace reported approximately
96 to 226 missed 11.1 ms render intervals per five-second window. The deployed
DFU package SHA-256 is
`fe04db2f82501b0016c93836a22dd183f4927f41b55132823e5916b5e3963fd4`.

The input-debug image is now active and confirmed on proto0 as app image
`769d9093d9054a094b5f867d9abf702103f116e4b4db025564f88e3c0862a5fe`.
Its deterministic guest is 3,313 bytes, has a 4,096-byte linked image inside
the fixed 32 KiB page, and has module SHA-256
`ebc862b7f336357f2f8e01231fde7c7efe86a0044ba1eaf115512e79007e3bc4`.
`fw/scripts/build-input-debug-v2-module.mjs` regenerates it through the same
LLVM 18 and fixed-page validation path as Fluid. The full app uses 844,384 of
900,608 flash bytes and 385,440 of 450,560 RAM bytes. Its deployed DFU package
SHA-256 is
`b6fa3c5d232f773cf349f73d759f0f09c2da97c823283a7f845b2f04d5806abf`.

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
| `Fluid` | Older emulator effect | Pure-guest realtime MVP deployed. A 20 by 6 particle-in-cell field replaces the quadratic WCSPH neighbor pass while particle motion, grid pressure and viscosity, IMU gravity, audio impulses, and rendering remain in Wasm. The active profile uses 128 particles and publishes every four guest ticks; the bounded state and tests retain a 500-particle ceiling. The deterministic 5,290-byte module has a 14,496-byte linked image in one fixed 32 KiB page and SHA-256 `1e4906decfb78ef380ac34522fb20bd65bd4fbb99aa122664aaa5183fa66d665`. `fw/scripts/build-fluid-v3-module.mjs` regenerates it with LLVM 18 and rejects linked-image overflow. Proto0 measured 8 published frames in 398 ms across 33 ticks, 20.1 FPS, with 10,803 us peak guest CPU. | Complete operator visual review, decide whether the fidelity and cadence tradeoff is acceptable, then add production RGBX packaging. |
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
- the host-owned framebuffer starts as a complete black frame, so a guest may
  retain it while incrementally constructing its first output; mixing retention
  with drawing or calling retention more than once still traps the guest;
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
  custom 32 KiB page; the maximum makes memory growth impossible;
- no table, start function, data segment, or element segment;
- f32 instructions enabled for guest simulation;
- an 8 KiB module cap, 65,536-byte fixed Wasm3 arena, 4 KiB value stack, and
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

Fluid's first cadence pass used six particles, generation-tagged hashing, and a
four-tick simulation cycle. Restoring the emulator's 500-particle envelope
required a 32 KiB guest page and a 65,536-byte interpreter arena. Reset, hash,
density, force, integration, impulse application, density splatting, and frame
emission now advance incrementally while retaining the last complete frame.
The conservative QEMU schedule uses batches of 128, 128, 4, 2, 64, and 16
particles for those stages. This keeps all policy in Wasm and proves the memory
envelope under the unchanged safety timeout, but the deployed interpreter does
not yet meet the display cadence at 500 particles.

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

1. Optimize the pure-guest 500-particle Fluid profile to recover display cadence,
   then complete operator visual review and port Metaballs through the same
   stateful boundary.
2. Turn all checked guest sources into deterministic phone-compiler
   fixtures and load staged RGBX packages through the production candidate
   path.
3. Connect phone-to-firmware package deployment and activation, then collect
   proto0 CPU, visual, stack, flash, and RAM evidence for each effect.
4. Replace the remaining `mathtest` toolchain coverage with a Wasm fixture.
5. Delete the inactive LLEXT implementation and its remaining tooling.
