# WebAssembly extension migration status

This ledger tracks the effects that must move from the LLEXT extension path to
the RGBX v2 WebAssembly path. Built-in firmware animations are not extension
migration targets.

## Current score

- Behaviorally ported to the RGBX v2 prototype: **4 of 4 (100%)**.
- Production-loadable RGBX packages: **0 of 4**.
- Shipped community effects behaviorally ported: **2 of 2 (100%)**.

All four known effects now have behaviorally complete memoryless ports.
`cpptest` remains the hardware-verified focused fixture, while the proto0
firmware candidate still embeds `plasma`. The firmware has one
`APP_EXTENSION_RUNTIME` choice; proto0 selects Wasm3, so its generated
configuration, compile commands, and ELF omit LLEXT, the native extension host,
and the MCUmgr filesystem extension-upload surface. The legacy implementation
remains available only behind the mutually exclusive LLEXT comparison choice
until the production package path replaces it completely.

The pristine proto0 build uses 767,808 of 900,608 flash bytes. Zephyr's RAM
footprint report attributes 332,064 bytes to the image. The RGBX v2
framebuffer remains 480 native `uint32_t` pixels; it is not packed to 24 bits.
The palette-luma span import writes directly into that native framebuffer, so
there is no packed-pixel decode in the render path.

The focused QEMU suite passes 18 of 18 cases. Representative ticks take 27.20
to 30.11 ms for `demo_wave`, 35.79 ms for `hello`, and 31.82 to 31.94 ms for
`plasma` against the unchanged 50 ms CPU cap. The suite also proves guest trap
and infinite-loop containment followed by a fresh successful `hello` run, plus
1,000 reset and recreate cycles without arena drift. The latest hardware
deployment remains the earlier cpptest image; this candidate has been built but
not flashed.

## Effect inventory

| Effect | Role | RGBX v2 status | Remaining work |
| --- | --- | --- | --- |
| `cpptest` | In-repo development and C++ integration fixture | Behaviorally ported and hardware-verified. QEMU matches the legacy integer plasma output for state, speed, color, and invert changes; proto0 sustained the frame target when this guest was embedded. | Reproducible phone compiler lowering, RGBX packaging, and production package-loader integration. |
| `plasma` | Registry-shipped community effect | Behaviorally ported and embedded in the current proto0 firmware candidate. Q15 sine initialization plus a second-order recurrence replaces per-pixel float math; palette-luma spans preserve the native framebuffer and pass golden parity and CPU gates. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |
| `demo_wave` | Registry-shipped community effect | Behaviorally ported from registry revision `9a0517a3d6236ba35d180f5a99da30b263b519e9`. Its 1,951-byte memoryless guest uses fixed-point sine, bounded audio and beat snapshots, ordered spans, and explicit good-moment signaling. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |
| `hello` | In-repo development and sandbox recovery fixture | Behaviorally ported as a 1,461-byte memoryless guest. It covers strings, buttons, IMU, audio, beats, parameters, good-moment signaling, and bounded numeric diagnostics. Legacy Crash and Hang parameters are inert; a test-only guest proves trap and timeout recovery. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |

`fw/sdk/tests/consumer/mathtest.c` is not a user-visible effect and is not part
of the four-effect denominator. Its symbol and toolchain coverage still needs a
WebAssembly replacement before the old SDK and LLEXT tooling are removed.

## First port contract

The focused prototype accepts a deliberately small, memoryless profile:

- required exports: `rgbx_init()` and `rgbx_tick(dt_ms)`;
- required imports: `rgbx_v2.param_u32(id)` plus exactly one drawing primitive,
  either `rgbx_v2.set_span8(first_pixel, color0, ..., color7)` or
  `rgbx_v2.set_luma_span8(first_pixel, foreground, background, luma0, ...,
  luma7)`;
- optional allowlisted imports: `rgbx_v2.input_u32(kind, index)`,
  `rgbx_v2.set_good_moment(value)`, and `rgbx_v2.debug_u32(tag, value)`, with
  duplicate or unknown imports rejected;
- scalar input snapshots expose 32 audio-band Q16 values, 20 audio-display Q16
  values, a beat mask, a button mask, three-axis accelerometer and gyroscope
  milli-units, and the length or byte sum of four bounded 31-byte strings;
- each tick permits at most 16 parameter reads, 64 input reads, one
  good-moment update, and four numeric diagnostics;
- drawing calls must cover linear pixel offsets `0, 8, ..., 472` in order;
- palette luma is limited to 0 through 255 and is interpolated by the trusted
  host directly into native 24-bit RGB values held in `uint32_t` pixels;
- a frame commits only after exactly 60 valid spans produce all 480 pixels;
- no linear memory, table, start function, data segments, or element segments;
- one host-owned 480-pixel `uint32_t` framebuffer, with no packed-pixel decode
  in the render path;
- a 2 KiB module cap, 16 KiB fixed arena, 2 KiB Wasm value stack, at most eight
  functions, eight numeric globals, and 32 locals per function;
- a separate 250 ms activation compilation budget and the unchanged 50 ms
  steady-state tick CPU budget.

The eight-pixel primitive is a measured requirement, not an aesthetic choice.
A faithful port using 480 `set_pixel` crossings exceeded the 50 ms QEMU tick
budget at about 55 ms. Replacing those with 60 spans but leaving interpreted
helper calls remained too close to the cap. The final plasma guest uses
branchless fixed-point rounding, a one-multiply second-order sine recurrence,
and palette-luma spans. It measures about 31.8 ms without floats, packed pixels,
or a 64 KiB WebAssembly memory page.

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

1. Turn all four checked guest sources into deterministic phone-compiler
   fixtures and load staged RGBX packages through the production candidate
   path.
2. Connect phone-to-firmware package deployment and activation, then collect
   proto0 CPU, visual, stack, flash, and RAM evidence for each effect.
3. Replace the remaining `mathtest` toolchain coverage with a Wasm fixture.
4. Delete the inactive LLEXT implementation and its remaining tooling.
