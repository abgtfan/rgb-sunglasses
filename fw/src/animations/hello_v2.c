/*
 * SPDX-License-Identifier: MIT
 *
 * Memoryless RGBX v2 port of fw/extensions/hello/hello.c. Pointer-bearing
 * string and printk exports are replaced by bounded scalar snapshot and
 * diagnostic imports. Legacy Crash and Hang parameters are deliberately inert;
 * sandbox containment is covered by a dedicated test-only guest instead.
 */
#include <stdint.h>

__attribute__((import_module("rgbx_v2"), import_name("param_u32"))) extern uint32_t rgbx_param_u32(
    uint32_t id);
__attribute__((import_module("rgbx_v2"), import_name("input_u32"))) extern uint32_t rgbx_input_u32(
    uint32_t kind, uint32_t index);
__attribute__((import_module("rgbx_v2"), import_name("set_good_moment"))) extern void
rgbx_set_good_moment(uint32_t value);
__attribute__((import_module("rgbx_v2"), import_name("debug_u32"))) extern void rgbx_debug_u32(
    uint32_t tag, uint32_t value);
__attribute__((import_module("rgbx_v2"), import_name("set_span8"))) extern void rgbx_set_span8(
    uint32_t first_pixel, uint32_t color0, uint32_t color1, uint32_t color2, uint32_t color3,
    uint32_t color4, uint32_t color5, uint32_t color6, uint32_t color7);

#define RGBX_INPUT_AUDIO_DISPLAY_Q16 1u
#define RGBX_INPUT_AUDIO_BEAT_MASK 2u
#define RGBX_INPUT_BUTTONS_PRESSED 3u
#define RGBX_INPUT_ACCEL_MILLI 4u
#define RGBX_INPUT_STRING_LENGTH 6u
#define RGBX_INPUT_STRING_BYTE_SUM 7u

static __attribute__((address_space(1))) uint32_t pos_ms;
static __attribute__((address_space(1))) uint32_t glow0;
static __attribute__((address_space(1))) uint32_t glow1;
static __attribute__((address_space(1))) uint32_t glow2;
static __attribute__((address_space(1))) uint32_t glow3;
static __attribute__((address_space(1))) uint32_t glow4;

static __attribute__((noinline)) uint32_t hello_pixel(uint32_t x, uint32_t y, uint32_t base,
                                                      uint32_t message_length, int32_t tilt,
                                                      uint32_t scan_color, uint32_t scan_dim,
                                                      uint32_t beat_mask) {
    uint32_t pixel = 0;
    const uint32_t step = 40u / message_length;
    const uint32_t delta = (x + 40u - base) % 40u;
    const uint32_t column = delta / step;
    if (y > 0 && y < 11u && delta % step == 0 && column < message_length) {
        pixel = ((int32_t)y == 6 + tilt) ? scan_color : scan_dim;
    }
    if (y == 0 && (beat_mask & (1u << (x / 10u)))) {
        pixel = 0x00ffffffu;
    }
    if ((glow0 && x == 0 && y == 0) || (glow2 && x == 39u && y == 0) ||
        (glow4 && x == 20u && y == 0)) {
        pixel = 0x00ffffffu;
    }
    return pixel;
}

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {
    pos_ms = 0;
    glow0 = 0;
    glow1 = 0;
    glow2 = 0;
    glow3 = 0;
    glow4 = 0;
}

__attribute__((export_name("rgbx_tick"))) void rgbx_tick(uint32_t dt_ms) {
    const uint32_t speed = rgbx_param_u32(0);
    const uint32_t color = rgbx_param_u32(1) & 0x00ffffffu;
    uint32_t message_length = rgbx_input_u32(RGBX_INPUT_STRING_LENGTH, 0);
    const uint32_t message_sum = rgbx_input_u32(RGBX_INPUT_STRING_BYTE_SUM, 0);
    if (message_length == 0) {
        message_length = 1;
    }

    rgbx_debug_u32(1, dt_ms);
    rgbx_debug_u32(2, speed);
    rgbx_debug_u32(3, message_sum);

    pos_ms += dt_ms * speed / 50u;
    const uint32_t base = (pos_ms / 50u) % 40u;
    rgbx_set_good_moment(base == 0u);

    int32_t tilt = (int32_t)rgbx_input_u32(RGBX_INPUT_ACCEL_MILLI, 0) / 1000;
    if (tilt > 5) {
        tilt = 5;
    } else if (tilt < -5) {
        tilt = -5;
    }

    const uint32_t red = ((color >> 16u) & 0xffu) ^ ((message_sum * 37u) & 0xffu);
    const uint32_t green = ((color >> 8u) & 0xffu) ^ ((message_sum * 101u) & 0xffu);
    const uint32_t blue = (color & 0xffu) ^ ((message_sum * 197u) & 0xffu);
    const uint32_t scan_color = (red << 16u) | (green << 8u) | blue;
    const uint32_t scan_dim = ((red / 2u) << 16u) | ((green / 2u) << 8u) | (blue / 2u);
    const uint32_t beat_mask = rgbx_input_u32(RGBX_INPUT_AUDIO_BEAT_MASK, 0);
    const uint32_t buttons = rgbx_input_u32(RGBX_INPUT_BUTTONS_PRESSED, 0);

#define UPDATE_GLOW(glow, bit)                             \
    do {                                                   \
        if (buttons & (1u << (bit))) {                     \
            (glow) = 500u;                                 \
        }                                                  \
        if ((glow) > 0) {                                  \
            (glow) = (glow) > dt_ms ? (glow) - dt_ms : 0u; \
        }                                                  \
    } while (0)
    UPDATE_GLOW(glow0, 0);
    UPDATE_GLOW(glow1, 1);
    UPDATE_GLOW(glow2, 2);
    UPDATE_GLOW(glow3, 3);
    UPDATE_GLOW(glow4, 4);
#undef UPDATE_GLOW

    uint32_t first_pixel = 0;
    for (uint32_t y = 0; y < 12u; ++y) {
        for (uint32_t span = 0; span < 5u; ++span) {
            const uint32_t x = span * 8u;
            if (y == 11u) {
                uint32_t level0 = rgbx_input_u32(RGBX_INPUT_AUDIO_DISPLAY_Q16, x / 2u);
                uint32_t level1 = rgbx_input_u32(RGBX_INPUT_AUDIO_DISPLAY_Q16, x / 2u + 1u);
                uint32_t level2 = rgbx_input_u32(RGBX_INPUT_AUDIO_DISPLAY_Q16, x / 2u + 2u);
                uint32_t level3 = rgbx_input_u32(RGBX_INPUT_AUDIO_DISPLAY_Q16, x / 2u + 3u);
#define AUDIO_COLOR(level)          \
    ((level) > 65535u ? 0x00ffff00u \
                      : ((((level) * 255u / 65535u) << 16u) | (((level) * 255u / 65535u) << 8u)))
                level0 = AUDIO_COLOR(level0);
                level1 = AUDIO_COLOR(level1);
                level2 = AUDIO_COLOR(level2);
                level3 = AUDIO_COLOR(level3);
#undef AUDIO_COLOR
                const uint32_t color0 = glow1 && x == 0 ? 0x00ffffffu : level0;
                const uint32_t color7 = glow3 && x == 32u ? 0x00ffffffu : level3;
                rgbx_set_span8(first_pixel, color0, level0, level1, level1, level2, level2, level3,
                               color7);
            } else {
                rgbx_set_span8(
                    first_pixel,
                    hello_pixel(x, y, base, message_length, tilt, scan_color, scan_dim, beat_mask),
                    hello_pixel(x + 1u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 2u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 3u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 4u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 5u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 6u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask),
                    hello_pixel(x + 7u, y, base, message_length, tilt, scan_color, scan_dim,
                                beat_mask));
            }
            first_pixel += 8u;
        }
    }
}
