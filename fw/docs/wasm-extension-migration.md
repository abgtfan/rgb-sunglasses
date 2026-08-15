# WebAssembly extension migration status

This ledger tracks the effects that must move from the LLEXT extension path to
the RGBX v2 WebAssembly path. Built-in firmware animations are not extension
migration targets.

## Current score

- Behaviorally ported to the RGBX v2 prototype: **1 of 4 (25%)**.
- Production-loadable RGBX packages: **0 of 4**.
- Shipped community effects migrated: **0 of 2**.

`cpptest` is the first behaviorally complete port. It is intentionally enabled
in both the focused QEMU test profile and the proto0 firmware. The firmware has
one `APP_EXTENSION_RUNTIME` choice; proto0 selects Wasm3, so its generated
configuration, compile commands, and ELF omit LLEXT, the native extension host,
and the MCUmgr filesystem extension-upload surface. The legacy implementation
remains available behind the mutually exclusive LLEXT choice while effects are
ported one at a time.

The verified proto0 build uses 762,632 of 900,608 flash bytes and 330,560 of
450,560 RAM bytes, leaving 137,976 flash bytes and 120,000 RAM bytes free. The
RGBX v2 framebuffer stays as 480 native `uint32_t` pixels; it is not packed to
24 bits. Removing the inactive runtime provides the margin instead.

The focused QEMU suite passes 14 of 14 cases, with representative cpptest ticks
at 36.1 ms. App image `01a8488fe79490b3ef37588830168acdb0f8718c5f03bb05ed225bd043355600`
was deployed and confirmed on proto0. After 5,623 hardware frames, `led_stats`
reported a 33,135 us average interval against the 33,300 us target, a 34,637 us
maximum, zero frames later than twice the target, and one overrun. The Wasm
sandbox stack peaked at 1,784 of 4,096 bytes (43%), and the pattern-controller
stack peaked at 2,608 of 4,096 bytes (63%).

## Effect inventory

| Effect | Role | RGBX v2 status | Remaining work |
| --- | --- | --- | --- |
| `cpptest` | In-repo development and C++ integration fixture | Behaviorally ported and deployed as the embedded proto0 Wasm effect. QEMU matches the legacy integer plasma output for state, speed, color, and invert changes; proto0 sustains the frame target. | Reproducible phone compiler lowering, RGBX packaging, and production package-loader integration. |
| `plasma` | Registry-shipped community effect | Not ported. | Scalar parameters are covered, but its three `sinf` evaluations per pixel need a bounded math strategy and golden parity tests. |
| `demo_wave` | Registry-shipped community effect | Not ported. | Needs bounded sine, audio display buckets, beat inputs, and `set_good_moment`. |
| `hello` | In-repo development and sandbox recovery fixture | Not ported. | Needs string parameters, buttons, IMU, audio buckets and beats, good-moment signaling, and replacements for deliberate crash and hang test hooks. |

`fw/sdk/tests/consumer/mathtest.c` is not a user-visible effect and is not part
of the four-effect denominator. Its symbol and toolchain coverage still needs a
WebAssembly replacement before the old SDK and LLEXT tooling are removed.

## First port contract

The focused prototype accepts a deliberately small, memoryless profile:

- required exports: `rgbx_init()` and `rgbx_tick(dt_ms)`;
- exact imports: `rgbx_v2.param_u32(id)` and
  `rgbx_v2.set_span8(first_pixel, color0, ..., color7)`;
- `set_span8` calls must cover linear pixel offsets `0, 8, ..., 472` in order;
- a frame commits only after exactly 60 valid spans produce all 480 pixels;
- no linear memory, table, start function, data segments, or element segments;
- one host-owned 480-pixel `uint32_t` framebuffer, with no packed-pixel decode
  in the render path;
- at most eight functions, eight numeric globals, and 32 locals per function;
- a separate 250 ms activation compilation budget and the unchanged 50 ms
  steady-state tick CPU budget.

The eight-pixel primitive is a measured requirement, not an aesthetic choice.
A faithful port using 480 `set_pixel` crossings exceeded the 50 ms QEMU tick
budget at about 55 ms. Replacing those with 60 spans but leaving interpreted
helper calls also measured about 55 ms. Compiler inlining plus the span ABI
passes the same 50 ms gate without allocating a 64 KiB WebAssembly memory page.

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

1. Add bounded math and port the shipped `plasma` effect.
2. Turn the `cpptest` and `plasma` lowering into deterministic compiler
   fixtures and load staged RGBX packages through the production candidate
   path.
3. Add audio inputs and good-moment signaling, then port `demo_wave`.
4. Add the remaining development-only inputs and sandbox test replacements,
   then port `hello`.
5. Delete the inactive LLEXT implementation and its remaining tooling.
