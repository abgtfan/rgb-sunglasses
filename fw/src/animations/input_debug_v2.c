/* SPDX-License-Identifier: MIT */
/* Pure-guest RGBX input-path diagnostic: projected gravity plus live audio. */
#include <stdint.h>

__attribute__((import_module("rgbx_v2"), import_name("param_u32"))) extern uint32_t rgbx_param_u32(
    uint32_t id);
__attribute__((import_module("rgbx_v2"), import_name("input_u32"))) extern uint32_t rgbx_input_u32(
    uint32_t kind, uint32_t index);
__attribute__((import_module("rgbx_v2"), import_name("set_span8"))) extern void rgbx_set_span8(
    uint32_t first_pixel, uint32_t color0, uint32_t color1, uint32_t color2, uint32_t color3,
    uint32_t color4, uint32_t color5, uint32_t color6, uint32_t color7);

#define INPUT_AUDIO_DISPLAY_Q16 1u
#define INPUT_AUDIO_BEAT_MASK 2u
#define INPUT_ACCEL_MILLI 4u

#define PANEL_W 40
#define PANEL_H 12
#define ARROW_CX 13
#define ARROW_CY 6

#define COLOR_AXIS 0x00041420u
#define COLOR_ARROW 0x0000ff60u
#define COLOR_ARROW_HEAD 0x00ffffffu
#define COLOR_NO_PROJECTION 0x00ff6000u
#define COLOR_DIVIDER 0x00101828u
#define COLOR_METER_FRAME 0x00201030u
#define COLOR_METER_LOW 0x0000a0ffu
#define COLOR_METER_HIGH 0x00ff20c0u
#define COLOR_BEAT_IDLE 0x00200020u

static __attribute__((address_space(1))) int32_t frame_dir_x;
static __attribute__((address_space(1))) int32_t frame_dir_y;
static __attribute__((address_space(1))) uint32_t frame_audio_height;
static __attribute__((address_space(1))) uint32_t frame_beat_mask;
static __attribute__((address_space(1))) uint32_t frame_has_projection;

static inline int32_t iabs(int32_t value) {
    return value < 0 ? -value : value;
}

static inline int32_t imax(int32_t left, int32_t right) {
    return left > right ? left : right;
}

static inline __attribute__((always_inline)) uint32_t arrow_pixel(int32_t x, int32_t y) {
    if (!frame_has_projection) {
        return iabs(x - ARROW_CX) <= 1 && iabs(y - ARROW_CY) <= 1 ? COLOR_NO_PROJECTION : 0;
    }

    const int32_t end_x = ARROW_CX + frame_dir_x * (frame_dir_y == 0 ? 9 : 6);
    const int32_t end_y = ARROW_CY + frame_dir_y * (frame_dir_x == 0 ? 5 : 4);
    if (iabs(x - end_x) <= 1 && iabs(y - end_y) <= 1) {
        return COLOR_ARROW_HEAD;
    }

    const int32_t relative_x = x - ARROW_CX;
    const int32_t relative_y = y - ARROW_CY;
    if (frame_dir_y == 0) {
        if (relative_y == 0 && relative_x * frame_dir_x >= 0 &&
            relative_x * frame_dir_x <= 9) {
            return COLOR_ARROW;
        }
    } else if (frame_dir_x == 0) {
        if (relative_x == 0 && relative_y * frame_dir_y >= 0 &&
            relative_y * frame_dir_y <= 5) {
            return COLOR_ARROW;
        }
    } else if (relative_x * frame_dir_x >= 0 && relative_x * frame_dir_x <= 6 &&
               relative_y * frame_dir_y >= 0 && relative_y * frame_dir_y <= 4 &&
               iabs(relative_x * 2 * frame_dir_y - relative_y * 3 * frame_dir_x) <= 1) {
        return COLOR_ARROW;
    }
    return 0;
}

static inline __attribute__((always_inline)) uint32_t input_debug_pixel(uint32_t x, uint32_t y) {
    if (x == 27u) {
        return COLOR_DIVIDER;
    }

    if (x < 27u) {
        const uint32_t arrow = arrow_pixel((int32_t)x, (int32_t)y);
        if (arrow != 0) {
            return arrow;
        }
        if ((int32_t)x == ARROW_CX || (int32_t)y == ARROW_CY) {
            return COLOR_AXIS;
        }
        return 0;
    }

    if (y == 0u && x >= 30u) {
        return frame_beat_mask != 0 ? COLOR_ARROW_HEAD : COLOR_BEAT_IDLE;
    }
    if ((x == 30u || x == 38u) && y >= 1u && y <= 11u) {
        return COLOR_METER_FRAME;
    }
    if ((y == 1u || y == 11u) && x >= 30u && x <= 38u) {
        return COLOR_METER_FRAME;
    }
    if (x > 30u && x < 38u && y >= 11u - frame_audio_height && y < 11u) {
        return frame_audio_height >= 8u ? COLOR_METER_HIGH : COLOR_METER_LOW;
    }
    return 0;
}

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {
    frame_dir_x = 0;
    frame_dir_y = 0;
    frame_audio_height = 0;
    frame_beat_mask = 0;
    frame_has_projection = 0;
}

__attribute__((export_name("rgbx_tick"))) void rgbx_tick(uint32_t dt_ms) {
    (void)dt_ms;
    /* Required by the v2 ABI profile. Reading the reserved slot also proves
     * that the standard parameter import is linked, without affecting output. */
    (void)rgbx_param_u32(0);
    const int32_t accel_normal = (int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 0);
    const int32_t accel_left = (int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 1);
    const int32_t accel_up = (int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 2);
    (void)accel_normal;

    /* Physical capture on proto0 establishes that raw +Z points toward the
     * crown; the board layout places +Y toward the wearer's left and +X normal
     * to the display. An accelerometer at rest measures proper
     * acceleration opposite physical gravity. In the front-facing display
     * frame, down is therefore +accel_up and screen-right is -accel_left. */
    const int32_t screen_right = -accel_left;
    const int32_t screen_down = accel_up;
    const int32_t abs_right = iabs(screen_right);
    const int32_t abs_down = iabs(screen_down);
    const int32_t projection = imax(abs_right, abs_down);
    frame_has_projection = projection >= 500;
    frame_dir_x = abs_right * 2 < abs_down ? 0 : (screen_right < 0 ? -1 : 1);
    frame_dir_y = abs_down * 2 < abs_right ? 0 : (screen_down < 0 ? -1 : 1);

    uint32_t peak = 0;
    for (uint32_t bucket = 0; bucket < 20u; ++bucket) {
        uint32_t level = rgbx_input_u32(INPUT_AUDIO_DISPLAY_Q16, bucket);
        if (level > 65535u) {
            level = 65535u;
        }
        if (level > peak) {
            peak = level;
        }
    }
    frame_audio_height = (peak * 10u + 65534u) / 65535u;
    frame_beat_mask = rgbx_input_u32(INPUT_AUDIO_BEAT_MASK, 0);

    uint32_t first = 0;
    for (uint32_t y = 0; y < PANEL_H; ++y) {
        for (uint32_t span = 0; span < PANEL_W / 8u; ++span) {
            const uint32_t x = span * 8u;
            rgbx_set_span8(first, input_debug_pixel(x, y), input_debug_pixel(x + 1u, y),
                           input_debug_pixel(x + 2u, y), input_debug_pixel(x + 3u, y),
                           input_debug_pixel(x + 4u, y), input_debug_pixel(x + 5u, y),
                           input_debug_pixel(x + 6u, y), input_debug_pixel(x + 7u, y));
            first += 8u;
        }
    }
}
