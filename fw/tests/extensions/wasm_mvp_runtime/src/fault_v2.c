/* Test-only RGBX v2 guest for trap and CPU-budget recovery. */
#include <stdint.h>

__attribute__((import_module("rgbx_v2"), import_name("param_u32"))) extern uint32_t rgbx_param_u32(
    uint32_t id);
__attribute__((import_module("rgbx_v2"), import_name("set_span8"))) extern void rgbx_set_span8(
    uint32_t first_pixel, uint32_t color0, uint32_t color1, uint32_t color2, uint32_t color3,
    uint32_t color4, uint32_t color5, uint32_t color6, uint32_t color7);

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {}

__attribute__((export_name("rgbx_tick"))) void rgbx_tick(uint32_t dt_ms) {
    (void)dt_ms;
    const uint32_t mode = rgbx_param_u32(0);
    if (mode == 1) {
        __builtin_trap();
    }
    if (mode == 2) {
        while (1) {
        }
    }
    for (uint32_t first = 0; first < 480u; first += 8u) {
        rgbx_set_span8(first, 0, 0, 0, 0, 0, 0, 0, 0);
    }
}
