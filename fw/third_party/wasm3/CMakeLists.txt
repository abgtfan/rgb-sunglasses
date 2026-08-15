zephyr_library_named(rgbx_wasm3)

zephyr_library_sources(
  source/m3_bind.c
  source/m3_code.c
  source/m3_compile.c
  source/m3_core.c
  source/m3_env.c
  source/m3_exec.c
  source/m3_function.c
  source/m3_info.c
  source/m3_module.c
  source/m3_parse.c
  source/m3_validate.c
)

zephyr_library_include_directories(source ${CMAKE_CURRENT_SOURCE_DIR})

# Route every mutable interpreter global, including the fixed arena and parser
# tables, into the one partition granted to the K_USER Wasm sandbox. This is an
# automatic library partition so an upstream-added global cannot silently land
# in kernel-owned application data during a future vendor update.
zephyr_library_app_memory(rgbx_wasm3_partition)

if(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
  set(RGBX_WASM3_HAS_FLOAT 1)
else()
  set(RGBX_WASM3_HAS_FLOAT 0)
endif()

# The prototype runs one explicitly bounded module. Keep Wasm3's arena and
# compiler bounds explicit so enabling either profile cannot consume the system
# heap or silently inherit desktop-sized defaults.
zephyr_library_compile_definitions(
  d_m3CodePageAlignSize=1024
  d_m3MaxFunctionStackHeight=128
  # Keep Wasm3's same opcode surface but use its faster cascaded dispatch.
  # Plasma's measured steady-state tick needs this path to stay below budget.
  d_m3CascadedOpcodes=1
  d_m3VerboseErrorMessages=0
  d_m3FixedHeap=${CONFIG_APP_WASM3_MVP_HEAP_SIZE}
  d_m3HasFloat=${RGBX_WASM3_HAS_FLOAT}
  d_m3MaxLinearMemoryPages=1
  d_m3RecordBacktraces=0
  RGBX_WASM3_ZEPHYR_PORT=1
)

# Keep upstream-only warning workarounds scoped to the vendored interpreter.
# The unused locals feed logging expressions compiled out by the configuration
# above. v_read_blocktype() writes its output on every success path and the
# caller returns on every error path, but GCC 12 cannot prove that interprocedurally.
zephyr_library_compile_options(
  -Wno-sign-compare
  -Wno-unused-variable
  -Wno-maybe-uninitialized
)
