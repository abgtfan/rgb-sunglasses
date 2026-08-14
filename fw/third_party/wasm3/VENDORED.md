# Wasm3 vendoring record

- Upstream: https://github.com/wasm3/wasm3
- Revision: `8815edc280e6fb039dbdc40dbb4cdebd20d769f5`
- Retrieved: 2026-08-14
- License: MIT, preserved in `LICENSE`

The `source/` directory and `LICENSE` are copied from the pinned upstream
revision. The parent `CMakeLists.txt` is project-owned integration code and
builds only the core interpreter. WASI and the optional libc bindings are not
linked into the firmware.

To update, review the upstream diff from the revision above, replace `source/`
and `LICENSE` from one exact commit, update this record, then rerun the firmware
build, module contract test, memory attribution, and hardware smoke test.
