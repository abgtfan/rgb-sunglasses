# WebAssembly extension migration status

This ledger tracks the effects that must move from the LLEXT extension path to
the RGBX v2 WebAssembly path. Built-in firmware animations are not extension
migration targets.

## Current score

- Behaviorally ported to the RGBX v2 prototype: **2 of 4 (50%)**.
- Production-loadable RGBX packages: **0 of 4**.
- Shipped community effects migrated: **1 of 2 (50%)**.

`cpptest` and the registry-pinned `plasma` effect are behaviorally complete
ports. `cpptest` remains a focused regression fixture, while the proto0 firmware
candidate now embeds `plasma`. The firmware has one `APP_EXTENSION_RUNTIME`
choice; proto0 selects Wasm3, so its generated configuration, compile commands,
and ELF omit LLEXT, the native extension host, and the MCUmgr filesystem
extension-upload surface. The legacy implementation remains available behind
the mutually exclusive LLEXT choice while effects are ported one at a time.

The verified plasma proto0 build uses 765,612 of 900,608 flash bytes. Zephyr's
RAM footprint report attributes 331,685 bytes to the image. The RGBX v2
framebuffer remains 480 native `uint32_t` pixels; it is not packed to 24 bits.
The palette-luma span import writes directly into that native framebuffer, so
there is no packed-pixel decode in the render path.

The focused QEMU suite passes 15 of 15 cases. Representative plasma ticks take
31.81 to 31.83 ms against the unchanged 50 ms CPU cap, leaving about 36% budget
headroom. The 1,867-byte guest has 18 locals in its largest function and stays
within one value out of 255 per color channel of the pinned native effect across
state, speed, foreground, background, invert, and widened speed-multiply cases.
The latest hardware deployment remains the earlier cpptest image; the plasma
candidate has been built but not yet flashed.

## Effect inventory

| Effect | Role | RGBX v2 status | Remaining work |
| --- | --- | --- | --- |
| `cpptest` | In-repo development and C++ integration fixture | Behaviorally ported and hardware-verified. QEMU matches the legacy integer plasma output for state, speed, color, and invert changes; proto0 sustained the frame target when this guest was embedded. | Reproducible phone compiler lowering, RGBX packaging, and production package-loader integration. |
| `plasma` | Registry-shipped community effect | Behaviorally ported and embedded in the current proto0 firmware candidate. Q15 sine initialization plus a second-order recurrence replaces per-pixel float math; palette-luma spans preserve the native framebuffer and pass golden parity and CPU gates. | Reproducible phone compiler lowering, RGBX packaging, production package-loader integration, and proto0 hardware verification. |
| `demo_wave` | Registry-shipped community effect | Not ported. | Needs bounded sine, audio display buckets, beat inputs, and `set_good_moment`. |
| `hello` | In-repo development and sandbox recovery fixture | Not ported. | Needs string parameters, buttons, IMU, audio buckets and beats, good-moment signaling, and replacements for deliberate crash and hang test hooks. |

`fw/sdk/tests/consumer/mathtest.c` is not a user-visible effect and is not part
of the four-effect denominator. Its symbol and toolchain coverage still needs a
WebAssembly replacement before the old SDK and LLEXT tooling are removed.

## First port contract

The focused prototype accepts a deliberately small, memoryless profile:

- required exports: `rgbx_init()` and `rgbx_tick(dt_ms)`;
- exact imports: `rgbx_v2.param_u32(id)` plus exactly one drawing primitive,
  either `rgbx_v2.set_span8(first_pixel, color0, ..., color7)` or
  `rgbx_v2.set_luma_span8(first_pixel, foreground, background, luma0, ...,
  luma7)`;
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

1. Turn the `cpptest` and `plasma` lowering into deterministic compiler
   fixtures and load staged RGBX packages through the production candidate
   path.
2. Add audio inputs and good-moment signaling, then port `demo_wave`.
3. Add the remaining development-only inputs and sandbox test replacements,
   then port `hello`.
4. Delete the inactive LLEXT implementation and its remaining tooling.
