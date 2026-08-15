/* SPDX-License-Identifier: MIT */
/* Pure-guest RGBX Fluid effect. All simulation and rendering execute in Wasm. */
#include <stdint.h>

__attribute__((import_module("rgbx_v2"), import_name("param_u32"))) extern uint32_t rgbx_param_u32(
    uint32_t id);
__attribute__((import_module("rgbx_v2"), import_name("input_u32"))) extern uint32_t rgbx_input_u32(
    uint32_t kind, uint32_t index);
__attribute__((import_module("rgbx_v2"), import_name("set_span8"))) extern void rgbx_set_span8(
    uint32_t first_pixel, uint32_t color0, uint32_t color1, uint32_t color2, uint32_t color3,
    uint32_t color4, uint32_t color5, uint32_t color6, uint32_t color7);
__attribute__((import_module("rgbx_v2"), import_name("retain_frame"))) extern void
rgbx_retain_frame(void);

#define INPUT_AUDIO_BAND_Q16 0u
#define INPUT_AUDIO_BEAT_MASK 2u
#define INPUT_ACCEL_MILLI 4u

#define PANEL_W 40
#define PANEL_H 12
#define SIM_W 20
#define SIM_H 6
#define SIM_CELLS (SIM_W * SIM_H)
#define MIN_PARTICLES 4
#define MAX_PARTICLES 500
#define RESET_BATCH 250u
#define SCATTER_BATCH 128u
#define SOLVE_BATCH 120u
#define ADVECT_BATCH 64u
#define VELOCITY_DRAG_PER_SECOND 0.5f
#define ELASTICITY 0.35f
#define GRID_PRESSURE 0.90f
#define GRID_VISCOSITY 0.65f
#define RENDER_VOLUME_NUMERATOR 9u
#define RENDER_VOLUME_DENOMINATOR 32u

enum {
    PHASE_RESET,
    PHASE_SCATTER,
    PHASE_SOLVE,
    PHASE_ADVECT,
    PHASE_EMIT,
};

typedef struct {
    float x;
    float y;
    float vx;
    float vy;
} Particle;

static Particle particles[MAX_PARTICLES];
static uint16_t grid_mass[SIM_CELLS];
static uint16_t grid_column_mass[SIM_W];
static uint32_t grid_column_weighted_y[SIM_W];
static float grid_sum_vx[SIM_CELLS];
static float grid_sum_vy[SIM_CELLS];
static float grid_velocity_x[SIM_CELLS];
static float grid_velocity_y[SIM_CELLS];
static uint8_t render_level[SIM_CELLS];
static uint8_t render_column_height[SIM_W];
static uint8_t render_column_center[SIM_W];
static uint32_t render_column_remainder[SIM_W];
static uint32_t render_palette[16];
static float band_previous[4];
static float band_baseline[4];
static uint8_t band_cooldown[4];
static uint8_t band_glow[4];
static float music_energy;
static float smooth_gravity_x;
static float smooth_gravity_y;
static uint32_t previous_beat_mask;
static uint32_t particle_count;
static uint32_t initialized;
static uint32_t nose_wall;
static uint32_t phase;
static uint32_t work_index;
static uint32_t accumulated_ms;
static float step_dt;
static float velocity_damping;
static float gravity_scale;
static float pending_impulse[4];
static float cycle_impulse[4];

static inline float f_abs(float value) {
    return value < 0.0f ? -value : value;
}
static inline float f_min(float a, float b) {
    return a < b ? a : b;
}

static inline float f_max(float a, float b) {
    return a > b ? a : b;
}

static inline float f_clamp(float value, float low, float high) {
    return f_min(high, f_max(low, value));
}

static inline uint32_t u32_clamp(uint32_t value, uint32_t low, uint32_t high) {
    return value < low ? low : (value > high ? high : value);
}

static inline float square_root(float value) {
    return __builtin_sqrtf(value);
}

static inline int sim_x(float x) {
    int cell = (int)(x * 0.5f);
    return cell < 0 ? 0 : (cell >= SIM_W ? SIM_W - 1 : cell);
}

static inline int sim_y(float y) {
    int cell = (int)(y * 0.5f);
    return cell < 0 ? 0 : (cell >= SIM_H ? SIM_H - 1 : cell);
}

static inline int sim_index(float x, float y) {
    return sim_y(y) * SIM_W + sim_x(x);
}

static inline uint16_t mass_at(int x, int y) {
    /* The panel edges are solid walls, not zero-density cells. Clamp samples
     * to the nearest interior cell so the pressure gradient has a no-flux
     * boundary. Treating the exterior as vacuum makes -grad(density) point
     * into a wall and traps the fluid there under even a shallow tilt. */
    x = x < 0 ? 0 : (x >= SIM_W ? SIM_W - 1 : x);
    y = y < 0 ? 0 : (y >= SIM_H ? SIM_H - 1 : y);
    return grid_mass[y * SIM_W + x];
}

static uint32_t target_render_cells(uint32_t count) {
    return u32_clamp((count * RENDER_VOLUME_NUMERATOR + RENDER_VOLUME_DENOMINATOR - 1u) /
                         RENDER_VOLUME_DENOMINATOR,
                     1u, SIM_CELLS);
}

static void begin_reset(uint32_t count) {
    particle_count = count;
    phase = PHASE_RESET;
    work_index = 0;
    initialized = 0;
    accumulated_ms = 0;
    for (uint32_t band = 0; band < 4u; ++band) {
        pending_impulse[band] = 0.0f;
        cycle_impulse[band] = 0.0f;
    }
}

static void reset_particles(uint32_t begin, uint32_t end) {
    /* Start in a deterministic hydrostatic-looking pack instead of making the
     * wearer watch a random cloud settle. Forty physical columns keep the
     * bottom row covered at the default profile. The layer depth follows the
     * same visual-volume contract as rendering, including the 500-particle
     * capacity profile. */
    const uint32_t layers = (particle_count + PANEL_W - 1u) / PANEL_W;
    const float target_height = (float)(target_render_cells(particle_count) * 4u) / PANEL_W;
    const float layer_step = target_height / (float)layers;
    for (uint32_t i = begin; i < end; ++i) {
        const uint32_t layer = i / PANEL_W;
        particles[i].x = 0.5f + (float)(i % PANEL_W);
        particles[i].y = f_max(0.5f, 11.5f - (float)layer * layer_step);
        particles[i].vx = 0.0f;
        particles[i].vy = 0.0f;
    }
}

static void begin_scatter(uint32_t max_step_ms) {
    for (uint32_t cell = 0; cell < SIM_CELLS; ++cell) {
        grid_mass[cell] = 0;
        grid_sum_vx[cell] = 0.0f;
        grid_sum_vy[cell] = 0.0f;
    }
    for (uint32_t x = 0; x < SIM_W; ++x) {
        grid_column_mass[x] = 0;
        grid_column_weighted_y[x] = 0;
    }
    for (uint32_t band = 0; band < 4u; ++band) {
        cycle_impulse[band] = pending_impulse[band];
        pending_impulse[band] = 0.0f;
    }
    const uint32_t frame_ms = u32_clamp(accumulated_ms, 5u, max_step_ms);
    step_dt = (float)frame_ms / 1000.0f;
    /* Express drag in simulated seconds so a slow renderer and the phone
     * simulator settle at the same rate. The old 0.994-per-cycle multiplier
     * retained coherent beat velocity for several seconds. */
    velocity_damping = 1.0f / (1.0f + VELOCITY_DRAG_PER_SECOND * step_dt);
    accumulated_ms = 0;
}

static void scatter_particles(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        const int x = sim_x(particles[i].x);
        const int y = sim_y(particles[i].y);
        const int cell = y * SIM_W + x;
        if (grid_mass[cell] != UINT16_MAX) {
            ++grid_mass[cell];
        }
        if (grid_column_mass[x] != UINT16_MAX) {
            ++grid_column_mass[x];
            grid_column_weighted_y[x] += (uint32_t)y;
        }
        grid_sum_vx[cell] += particles[i].vx;
        grid_sum_vy[cell] += particles[i].vy;
    }
}

static void solve_grid(uint32_t begin, uint32_t end) {
    for (uint32_t cell = begin; cell < end; ++cell) {
        const int x = (int)(cell % SIM_W);
        const int y = (int)(cell / SIM_W);
        const uint16_t mass = grid_mass[cell];
        const float average_vx = mass == 0 ? 0.0f : grid_sum_vx[cell] / (float)mass;
        const float average_vy = mass == 0 ? 0.0f : grid_sum_vy[cell] / (float)mass;
        const float gradient_x = (float)mass_at(x + 1, y) - (float)mass_at(x - 1, y);
        const float gradient_y = (float)mass_at(x, y + 1) - (float)mass_at(x, y - 1);

        grid_velocity_x[cell] =
            average_vx * velocity_damping - gradient_x * GRID_PRESSURE * step_dt +
            smooth_gravity_x * gravity_scale * step_dt;
        grid_velocity_y[cell] =
            average_vy * velocity_damping - gradient_y * GRID_PRESSURE * step_dt +
            smooth_gravity_y * gravity_scale * step_dt;
    }
}

static void project_nose(Particle* particle) {
    if (!nose_wall || particle->x < 15.0f || particle->x > 25.0f || particle->y < 6.0f) {
        return;
    }
    const float left = particle->x - 15.0f;
    const float right = 25.0f - particle->x;
    const float top = particle->y - 6.0f;
    if (f_min(left, right) <= top) {
        particle->x = left < right ? 15.0f : 25.0f;
        particle->vx *= -ELASTICITY;
    } else {
        particle->y = 6.0f;
        particle->vy *= -ELASTICITY;
    }
}

static void apply_particle_radial_impulse(Particle* particle, float center_x, float center_y,
                                          float radius, float strength) {
    if (strength <= 0.0f) {
        return;
    }
    const float dx = particle->x - center_x;
    const float dy = particle->y - center_y;
    const float distance_squared = dx * dx + dy * dy;
    if (distance_squared >= radius * radius || distance_squared == 0.0f) {
        return;
    }
    const float distance = square_root(distance_squared);
    const float impulse = strength * (1.0f - distance / radius);
    particle->vx += impulse * dx / distance;
    particle->vy += impulse * dy / distance;
}

static void apply_particle_impulses(Particle* particle) {
    if (cycle_impulse[0] > 0.0f && particle->y >= 7.92f && particle->y <= 12.0f) {
        particle->vy -= cycle_impulse[0];
    }
    if (cycle_impulse[1] > 0.0f && particle->y >= 6.0f && particle->y <= 10.2f) {
        particle->vy -= cycle_impulse[1];
    }
    apply_particle_radial_impulse(particle, 20.0f, 6.0f, 4.0f, cycle_impulse[2]);
    apply_particle_radial_impulse(particle, 2.5f, 2.5f, 2.0f, cycle_impulse[3]);
    apply_particle_radial_impulse(particle, 37.5f, 2.5f, 2.0f, cycle_impulse[3]);
}

static void advect_particles(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        Particle* particle = &particles[i];
        const int cell = sim_index(particle->x, particle->y);
        particle->vx =
            particle->vx * (1.0f - GRID_VISCOSITY) * velocity_damping +
            grid_velocity_x[cell] * GRID_VISCOSITY;
        particle->vy =
            particle->vy * (1.0f - GRID_VISCOSITY) * velocity_damping +
            grid_velocity_y[cell] * GRID_VISCOSITY;
        apply_particle_impulses(particle);
        particle->x += step_dt * particle->vx;
        particle->y += step_dt * particle->vy;

        if (particle->x < 0.0f) {
            particle->x = 0.0f;
            particle->vx = f_abs(particle->vx) * ELASTICITY;
        } else if (particle->x > 39.999f) {
            particle->x = 39.999f;
            particle->vx = -f_abs(particle->vx) * ELASTICITY;
        }
        if (particle->y < 0.0f) {
            particle->y = 0.0f;
            particle->vy = f_abs(particle->vy) * ELASTICITY;
        } else if (particle->y > 11.999f) {
            particle->y = 11.999f;
            particle->vy = -f_abs(particle->vy) * ELASTICITY;
        }
        project_nose(particle);
    }
}

static void apply_band_impulse(uint32_t band, float energy, float beat_scale) {
    float strength;
    if (band == 0u) {
        strength = f_clamp(1.5f + 10.0f * energy, 0.8f, 3.5f) * beat_scale;
    } else if (band == 1u) {
        strength = f_clamp(1.2f + 9.0f * energy, 0.6f, 3.0f) * beat_scale;
        strength *= 0.8f;
    } else if (band == 2u) {
        strength = f_clamp(1.0f + 8.0f * energy, 0.5f, 2.5f) * beat_scale;
    } else {
        strength = f_clamp(0.5f + 2.5f * energy, 0.3f, 1.2f) * beat_scale;
    }
    pending_impulse[band] = f_max(pending_impulse[band], strength);
}

static inline uint32_t mix_channel(uint32_t from, uint32_t to, uint32_t amount) {
    return (from * (255u - amount) + to * amount + 127u) / 255u;
}

static uint32_t color_density(uint32_t density_value, uint32_t base, uint32_t highlight,
                              uint32_t music_mix, uint32_t accent, uint32_t accent_strength) {
    if (density_value == 0u) {
        return 0;
    }
    const uint32_t density_mix = 255u - density_value;
    const uint32_t background_mix = density_mix > music_mix ? density_mix : music_mix;
    uint32_t red = mix_channel((base >> 16u) & 0xffu, (highlight >> 16u) & 0xffu, background_mix);
    uint32_t green = mix_channel((base >> 8u) & 0xffu, (highlight >> 8u) & 0xffu, background_mix);
    uint32_t blue = mix_channel(base & 0xffu, highlight & 0xffu, background_mix);
    red = mix_channel(red, (accent >> 16u) & 0xffu, accent_strength);
    green = mix_channel(green, (accent >> 8u) & 0xffu, accent_strength);
    blue = mix_channel(blue, accent & 0xffu, accent_strength);
    red = (red * density_value + 127u) / 255u;
    green = (green * density_value + 127u) / 255u;
    blue = (blue * density_value + 127u) / 255u;
    return (red << 16u) | (green << 8u) | blue;
}

static void rebuild_render_palette(uint32_t base, uint32_t highlight, uint32_t music_mix,
                                   uint32_t accent, uint32_t accent_strength) {
    render_palette[0] = 0;
    for (uint32_t level = 1; level < 16u; ++level) {
        render_palette[level] =
            color_density(level * 17u, base, highlight, music_mix, accent, accent_strength);
    }
}

/* Preserve the visual volume of the incompressible guest fluid even when many
 * particles share one coarse simulation cell. Each column receives a height
 * proportional to its particle mass, then follows that column's vertical center
 * of mass. At the default 128 particles this is 36 coarse cells: 144 of 480
 * physical pixels, exactly 30 percent. */
static void rebuild_render_levels(void) {
    for (uint32_t cell = 0; cell < SIM_CELLS; ++cell) {
        render_level[cell] = 0;
    }
    const uint32_t target_cells = target_render_cells(particle_count);

    uint32_t allocated_cells = 0;
    const uint32_t filtered_total_mass = particle_count * 4u;
    for (uint32_t x = 0; x < SIM_W; ++x) {
        const uint32_t left = x == 0u ? 0u : x - 1u;
        const uint32_t right = x + 1u == SIM_W ? SIM_W - 1u : x + 1u;
        /* A conservative 1-2-1 reconstruction removes single-cell surface
         * jumps without inventing a level line. Clamping the edge taps means
         * every particle contributes total weight four, including at walls. */
        const uint32_t column_mass = (uint32_t)grid_column_mass[left] +
                                     (uint32_t)grid_column_mass[x] * 2u +
                                     (uint32_t)grid_column_mass[right];
        const uint32_t column_weighted_y = grid_column_weighted_y[left] +
                                           grid_column_weighted_y[x] * 2u +
                                           grid_column_weighted_y[right];
        if (column_mass == 0u) {
            render_column_height[x] = 0;
            render_column_center[x] = SIM_H - 1u;
            render_column_remainder[x] = 0;
            continue;
        }
        const uint32_t scaled_volume = column_mass * target_cells;
        render_column_height[x] =
            (uint8_t)u32_clamp(scaled_volume / filtered_total_mass, 0u, SIM_H);
        render_column_center[x] =
            (uint8_t)((column_weighted_y + column_mass / 2u) / column_mass);
        render_column_remainder[x] = scaled_volume % filtered_total_mass;
        allocated_cells += render_column_height[x];
    }

    /* Largest remainders distribute the fractional cells without an unbounded
     * sort. The deficit is less than the 20-column field in the normal profile. */
    while (allocated_cells < target_cells) {
        uint32_t best_column = SIM_W;
        uint32_t best_remainder = 0;
        for (uint32_t x = 0; x < SIM_W; ++x) {
            if (render_column_height[x] < SIM_H &&
                (best_column == SIM_W || render_column_remainder[x] > best_remainder)) {
                best_column = x;
                best_remainder = render_column_remainder[x];
            }
        }
        if (best_column == SIM_W || best_remainder == 0u) {
            break;
        }
        ++render_column_height[best_column];
        render_column_remainder[best_column] = 0;
        ++allocated_cells;
    }

    for (uint32_t x = 0; x < SIM_W; ++x) {
        const uint32_t height = render_column_height[x];
        if (height == 0u) {
            continue;
        }
        int32_t top = (int32_t)render_column_center[x] - (int32_t)(height / 2u);
        top = top < 0 ? 0 : top;
        top = top + (int32_t)height > SIM_H ? SIM_H - (int32_t)height : top;
        for (uint32_t depth = 0; depth < height; ++depth) {
            render_level[(uint32_t)(top + (int32_t)depth) * SIM_W + x] =
                (uint8_t)(5u + ((depth + 1u) * 10u) / height);
        }
    }
}

static inline uint32_t color_cell(int cell_x, int cell_y) {
    return render_palette[render_level[cell_y * SIM_W + cell_x]];
}

static void emit_frame(uint32_t base, uint32_t highlight, uint32_t music_mix, uint32_t accent,
                       uint32_t accent_strength) {
    rebuild_render_palette(base, highlight, music_mix, accent, accent_strength);
    uint32_t row[SIM_W];
    for (uint32_t sim_y = 0; sim_y < SIM_H; ++sim_y) {
        for (uint32_t sim_x = 0; sim_x < SIM_W; ++sim_x) {
            row[sim_x] = color_cell((int)sim_x, (int)sim_y);
        }
        for (uint32_t copy_y = 0; copy_y < 2u; ++copy_y) {
            uint32_t first = (sim_y * 2u + copy_y) * PANEL_W;
            for (uint32_t sim_x = 0; sim_x < SIM_W; sim_x += 4u) {
                rgbx_set_span8(first, row[sim_x], row[sim_x], row[sim_x + 1u],
                               row[sim_x + 1u], row[sim_x + 2u], row[sim_x + 2u],
                               row[sim_x + 3u], row[sim_x + 3u]);
                first += 8u;
            }
        }
    }
}

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {
    initialized = 0;
    phase = PHASE_RESET;
    work_index = 0;
    accumulated_ms = 0;
    music_energy = 0.0f;
    smooth_gravity_x = 0.0f;
    smooth_gravity_y = 1.0f;
    previous_beat_mask = 0;
    for (uint32_t band = 0; band < 4u; ++band) {
        band_previous[band] = 0.0f;
        band_baseline[band] = 0.0f;
        band_cooldown[band] = 0;
        band_glow[band] = 0;
        pending_impulse[band] = 0.0f;
        cycle_impulse[band] = 0.0f;
    }
}

__attribute__((export_name("rgbx_tick"))) void rgbx_tick(uint32_t elapsed_ms) {
    const uint32_t max_step_ms = u32_clamp(rgbx_param_u32(0), 5u, 200u);
    const uint32_t base = rgbx_param_u32(1) & 0x00ffffffu;
    const uint32_t highlight = rgbx_param_u32(2) & 0x00ffffffu;
    const uint32_t requested_particles = u32_clamp(rgbx_param_u32(3), MIN_PARTICLES, MAX_PARTICLES);
    const uint32_t gravity_x1000 = u32_clamp(rgbx_param_u32(4), 0u, 4000u);
    const uint32_t beat_x1000 = u32_clamp(rgbx_param_u32(5), 0u, 4000u);
    const uint32_t requested_dynamics_x1000 = rgbx_param_u32(7);
    const uint32_t dynamics_x1000 =
        requested_dynamics_x1000 == 0u ? 1000u : u32_clamp(requested_dynamics_x1000, 500u, 3000u);
    nose_wall = rgbx_param_u32(6) != 0u;
    gravity_scale = 6.0f * (float)gravity_x1000 / 1000.0f;
    const uint32_t bounded_elapsed_ms = u32_clamp(elapsed_ms, 0u, max_step_ms);
    const uint32_t simulated_elapsed_ms = bounded_elapsed_ms * dynamics_x1000 / 1000u;
    accumulated_ms = u32_clamp(accumulated_ms + simulated_elapsed_ms, 0u, max_step_ms);

    if (!initialized || particle_count != requested_particles) {
        if (particle_count != requested_particles || work_index == 0u) {
            begin_reset(requested_particles);
        }
    }

    /* RGBX axes are display-normal, display-left, and display-up. Fluid uses
     * screen-right and screen-down, so ignore normal acceleration and flip the
     * horizontal component. */
    const float accel_x = -(float)(int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 1);
    const float accel_y = (float)(int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 2);
    const float accel_magnitude = square_root(accel_x * accel_x + accel_y * accel_y);
    if (accel_magnitude >= 500.0f) {
        smooth_gravity_x = smooth_gravity_x * 0.75f + accel_x / accel_magnitude * 0.25f;
        smooth_gravity_y = smooth_gravity_y * 0.75f + accel_y / accel_magnitude * 0.25f;
    }

    const uint32_t beat_mask = rgbx_input_u32(INPUT_AUDIO_BEAT_MASK, 0);
    const uint32_t rising_beat_mask = beat_mask & ~previous_beat_mask;
    previous_beat_mask = beat_mask;
    const float beat_scale = (float)beat_x1000 / 1000.0f;
    float total_energy = 0.0f;
    uint32_t dominant_band = 0;
    uint32_t dominant_glow = 0;
    for (uint32_t band = 0; band < 4u; ++band) {
        const float energy =
            (float)u32_clamp(rgbx_input_u32(INPUT_AUDIO_BAND_Q16, band), 0u, 65535u) / 65535.0f;
        total_energy += energy;
        if (band_cooldown[band] > 0) {
            --band_cooldown[band];
        }
        band_glow[band] = (uint8_t)((uint32_t)band_glow[band] * 243u >> 8u);
        const float previous = band_previous[band];
        band_previous[band] = energy;
        band_baseline[band] = band_baseline[band] * 0.975f + energy * 0.025f;
        const float absolute_floor = 0.020f / f_max(0.25f, beat_scale);
        const uint32_t custom_beat =
            ((beat_mask >> band) & 1u) == 0u && band_cooldown[band] == 0 &&
            energy > absolute_floor && energy > band_baseline[band] * 1.10f &&
            energy > previous * 1.20f;
        if (beat_scale > 0.0f && (((rising_beat_mask >> band) & 1u) || custom_beat)) {
            apply_band_impulse(band, energy, beat_scale);
            band_cooldown[band] = 3;
            const uint32_t glow = band_glow[band] + 140u;
            band_glow[band] = (uint8_t)(glow > 255u ? 255u : glow);
        }
        if (band_glow[band] > dominant_glow) {
            dominant_glow = band_glow[band];
            dominant_band = band;
        }
    }
    music_energy = music_energy * 0.90f + total_energy * 0.10f;

    uint32_t end;
    uint32_t emitted = 0;
    if (phase == PHASE_RESET) {
        end = u32_clamp(work_index + RESET_BATCH, 0u, particle_count);
        reset_particles(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            initialized = 1;
            work_index = 0;
            phase = PHASE_SCATTER;
        }
    } else if (phase == PHASE_SCATTER) {
        if (work_index == 0u) {
            begin_scatter(max_step_ms);
        }
        end = u32_clamp(work_index + SCATTER_BATCH, 0u, particle_count);
        scatter_particles(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            rebuild_render_levels();
            work_index = 0;
            phase = PHASE_SOLVE;
        }
    } else if (phase == PHASE_SOLVE) {
        end = u32_clamp(work_index + SOLVE_BATCH, 0u, SIM_CELLS);
        solve_grid(work_index, end);
        work_index = end;
        if (work_index == SIM_CELLS) {
            work_index = 0;
            phase = PHASE_ADVECT;
        }
    } else if (phase == PHASE_ADVECT) {
        end = u32_clamp(work_index + ADVECT_BATCH, 0u, particle_count);
        advect_particles(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0;
            phase = PHASE_EMIT;
        }
    }
    if (phase == PHASE_EMIT) {
        const uint32_t music_mix =
            (uint32_t)(f_clamp(music_energy * 2.0f * beat_scale, 0.0f, 1.0f) * 255.0f);
        const uint32_t accent_strength =
            (uint32_t)(f_clamp((float)dominant_glow / 255.0f * beat_scale, 0.0f, 1.0f) * 255.0f);
        uint32_t accent = 0x00ff2626u;
        if (dominant_band == 1u) {
            accent = 0x00ff8c1au;
        } else if (dominant_band == 2u) {
            accent = 0x004f7fffu;
        } else if (dominant_band == 3u) {
            accent = 0x00b83dffu;
        }
        emit_frame(base, highlight, music_mix, accent, accent_strength);
        emitted = 1;
        phase = PHASE_SCATTER;
    }
    if (!emitted) {
        rgbx_retain_frame();
    }
}
