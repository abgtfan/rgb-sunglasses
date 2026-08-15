/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Stuart Alldritt
 *
 * Memoryless RGBX v2 port of rgbx-demo-wave at registry revision
 * 9a0517a3d6236ba35d180f5a99da30b263b519e9. The original bounded sine wave
 * is evaluated in Q15 so the firmware can keep Wasm float support disabled.
 */
#include <stdint.h>

__attribute__((import_module("rgbx_v2"), import_name("param_u32"))) extern uint32_t rgbx_param_u32(
    uint32_t id);
__attribute__((import_module("rgbx_v2"), import_name("input_u32"))) extern uint32_t rgbx_input_u32(
    uint32_t kind, uint32_t index);
__attribute__((import_module("rgbx_v2"), import_name("set_good_moment"))) extern void
rgbx_set_good_moment(uint32_t value);
__attribute__((import_module("rgbx_v2"), import_name("set_span8"))) extern void rgbx_set_span8(
    uint32_t first_pixel, uint32_t color0, uint32_t color1, uint32_t color2, uint32_t color3,
    uint32_t color4, uint32_t color5, uint32_t color6, uint32_t color7);

#define RGBX_INPUT_AUDIO_DISPLAY_Q16 1u
#define RGBX_INPUT_AUDIO_BEAT_MASK 2u

static __attribute__((address_space(1))) uint32_t phase_ms;
static __attribute__((address_space(1))) uint32_t frame_amplitude_q8;
static __attribute__((address_space(1))) uint32_t frame_beat;
static __attribute__((address_space(1))) uint32_t frame_crest_x;
static __attribute__((address_space(1))) uint32_t frame_color;
static __attribute__((address_space(1))) uint32_t frame_dim;

static __attribute__((noinline)) uint32_t current_phase_ms(void) {
    return phase_ms;
}

static inline __attribute__((always_inline)) int32_t round_shift(int64_t value, uint32_t shift) {
    const int64_t half = (int64_t)1 << (shift - 1u);
    return value >= 0 ? (int32_t)((value + half) >> shift) : -(int32_t)((-value + half) >> shift);
}

static __attribute__((noinline)) int32_t bounded_sin_q15(int32_t value_q20) {
    const int32_t pi_q20 = 3294199;
    const int32_t half_pi_q20 = 1647099;
    const int32_t tau_q20 = 6588397;
    int32_t x = value_q20 % tau_q20;
    if (x > pi_q20) {
        x -= tau_q20;
    } else if (x < -pi_q20) {
        x += tau_q20;
    }
    if (x > half_pi_q20) {
        x = pi_q20 - x;
    } else if (x < -half_pi_q20) {
        x = -pi_q20 - x;
    }

    const int32_t x2_q20 = round_shift((int64_t)x * x, 20);
    int32_t polynomial_q30 = 2959;
    polynomial_q30 = -213044 + round_shift((int64_t)x2_q20 * polynomial_q30, 20);
    polynomial_q30 = 8947849 + round_shift((int64_t)x2_q20 * polynomial_q30, 20);
    polynomial_q30 = -178956971 + round_shift((int64_t)x2_q20 * polynomial_q30, 20);
    const int32_t factor_q30 = 1073741824 + round_shift((int64_t)x2_q20 * polynomial_q30, 20);
    return round_shift(round_shift((int64_t)x * factor_q30, 30), 5);
}

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {
    phase_ms = 0;
}

__attribute__((export_name("rgbx_tick"))) void rgbx_tick(uint32_t dt_ms) {
    const uint32_t speed = rgbx_param_u32(0);
    phase_ms = (phase_ms + dt_ms * speed / 50u) % 8000u;

    const uint32_t color = rgbx_param_u32(1) & 0x00ffffffu;
    frame_color = color;
    frame_dim = (((color >> 16u) & 0xffu) / 3u << 16u) | (((color >> 8u) & 0xffu) / 3u << 8u) |
                ((color & 0xffu) / 3u);
    uint32_t energy_q16 = rgbx_input_u32(RGBX_INPUT_AUDIO_DISPLAY_Q16, 0);
    if (energy_q16 > 65535u) {
        energy_q16 = 65535u;
    }
    frame_amplitude_q8 = 2u * 256u + energy_q16 * 5u / 256u;
    frame_beat = rgbx_input_u32(RGBX_INPUT_AUDIO_BEAT_MASK, 0) != 0;
    frame_crest_x = (phase_ms / 40u) % 40u;
    rgbx_set_good_moment(frame_crest_x == 0u);

    const int32_t angle_q20 = (int32_t)(((uint64_t)current_phase_ms() * 6588397u) / 4000u);
    const int32_t start_sine = bounded_sin_q15(angle_q20);
    const int32_t start_previous = bounded_sin_q15(angle_q20 - 164710);

    uint32_t first_pixel = 0;
    for (uint32_t y = 0; y < 12u; ++y) {
        int32_t sine = start_sine;
        int32_t previous = start_previous;
        for (uint32_t span = 0; span < 5u; ++span) {
#define NEXT_WAVE_PIXEL(destination, pixel_x)                                           \
    do {                                                                                \
        const int32_t scaled = sine * (int32_t)frame_amplitude_q8;                      \
        const int32_t offset = scaled >= 0 ? scaled >> 23 : -((-scaled) >> 23);         \
        const int32_t wave_y = 6 + offset;                                              \
        if (frame_beat && (pixel_x) == frame_crest_x) {                                 \
            (destination) = 0x00ffffffu;                                                \
        } else if ((int32_t)y == wave_y) {                                              \
            (destination) = frame_color;                                                \
        } else if ((int32_t)y == wave_y - 1 || (int32_t)y == wave_y + 1) {              \
            (destination) = frame_dim;                                                  \
        } else {                                                                        \
            (destination) = 0;                                                          \
        }                                                                               \
        const int32_t product = sine * 64730;                                           \
        const int32_t next_sine = ((product + 16384 - (product < 0)) >> 15) - previous; \
        previous = sine;                                                                \
        sine = next_sine;                                                               \
    } while (0)
            uint32_t color0;
            uint32_t color1;
            uint32_t color2;
            uint32_t color3;
            uint32_t color4;
            uint32_t color5;
            uint32_t color6;
            uint32_t color7;
            NEXT_WAVE_PIXEL(color0, span * 8u);
            NEXT_WAVE_PIXEL(color1, span * 8u + 1u);
            NEXT_WAVE_PIXEL(color2, span * 8u + 2u);
            NEXT_WAVE_PIXEL(color3, span * 8u + 3u);
            NEXT_WAVE_PIXEL(color4, span * 8u + 4u);
            NEXT_WAVE_PIXEL(color5, span * 8u + 5u);
            NEXT_WAVE_PIXEL(color6, span * 8u + 6u);
            NEXT_WAVE_PIXEL(color7, span * 8u + 7u);
            rgbx_set_span8(first_pixel, color0, color1, color2, color3, color4, color5, color6,
                           color7);
#undef NEXT_WAVE_PIXEL
            first_pixel += 8u;
        }
    }
}
