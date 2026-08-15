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
#define MIN_PARTICLES 4
#define MAX_PARTICLES 500
/* Batches are measured against the 50 ms QEMU sandbox budget at MAX_PARTICLES. */
#define RESET_BATCH 128u
#define HASH_BATCH 128u
#define DENSITY_BATCH 4u
#define FORCE_BATCH 2u
#define INTEGRATE_BATCH 64u
#define RENDER_BATCH 16u
#define GRID_W 27
#define GRID_H 10
#define GRID_CELLS (GRID_W * GRID_H)
#define H 1.6f
#define H2 2.56f
#define INV_H 0.625f
#define POLY6 0.029644918f
#define SPIKY_GRAD -0.91069189f
#define VISC_LAP 1.21425585f
#define REST_DENSITY 4.0f
#define PRESSURE_K 18.0f
#define VISCOSITY 0.30f
#define DAMPING 0.992f
#define ELASTICITY 0.35f

enum {
    PHASE_RESET,
    PHASE_HASH,
    PHASE_DENSITY,
    PHASE_FORCE,
    PHASE_INTEGRATE,
    PHASE_RENDER_CLEAR,
    PHASE_RENDER_SPLAT,
    PHASE_RENDER_EMIT,
};

typedef struct {
    float x;
    float y;
    float vx;
    float vy;
} Particle;

typedef union {
    uint16_t pixels[PANEL_W * PANEL_H];
    uint64_t words[(PANEL_W * PANEL_H * sizeof(uint16_t)) / sizeof(uint64_t)];
} RenderDensity;

static Particle particles[MAX_PARTICLES];
static float density[MAX_PARTICLES];
static float pressure[MAX_PARTICLES];
static float force_x[MAX_PARTICLES];
static float force_y[MAX_PARTICLES];
static int16_t grid_head[GRID_CELLS];
static uint32_t grid_generation[GRID_CELLS];
static int16_t grid_next[MAX_PARTICLES];
static RenderDensity render_density;
static uint32_t render_palette[16];
static float band_previous[4];
static float band_baseline[4];
static uint8_t band_cooldown[4];
static uint8_t band_glow[4];
static float music_energy;
static float smooth_gravity_x;
static float smooth_gravity_y;
static uint32_t rng_state;
static uint32_t particle_count;
static uint32_t initialized;
static uint32_t nose_wall;
static uint32_t physics_phase;
static uint32_t current_grid_generation;
static float step_dt;
static float gravity_scale;
static float force_gravity_x;
static float force_gravity_y;
static uint32_t work_index;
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

static uint32_t random_u32(void) {
    uint32_t value = rng_state;
    value ^= value << 13u;
    value ^= value >> 17u;
    value ^= value << 5u;
    rng_state = value;
    return value;
}

static float random_range(float low, float high) {
    const float unit = (float)(random_u32() & 0x00ffffffu) / 16777216.0f;
    return low + (high - low) * unit;
}

static void begin_reset(uint32_t count) {
    particle_count = count;
    physics_phase = PHASE_RESET;
    work_index = 0;
    rng_state = 0x00c0ffeeu;
    initialized = 0;
    for (uint32_t band = 0; band < 4u; ++band) {
        pending_impulse[band] = 0.0f;
        cycle_impulse[band] = 0.0f;
    }
}

static void reset_simulation(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        particles[i].x = random_range(2.0f, 38.0f);
        particles[i].y = random_range(6.0f, 11.5f);
        particles[i].vx = 0.0f;
        particles[i].vy = 0.0f;
        density[i] = REST_DENSITY;
        pressure[i] = 0.0f;
        force_x[i] = 0.0f;
        force_y[i] = 0.0f;
    }
}

static inline int grid_x(float x) {
    int cell = (int)(x * INV_H);
    return cell < 0 ? 0 : (cell >= GRID_W ? GRID_W - 1 : cell);
}

static inline int grid_y(float y) {
    int cell = (int)(y * INV_H);
    return cell < 0 ? 0 : (cell >= GRID_H ? GRID_H - 1 : cell);
}

static void begin_hash(void) {
    ++current_grid_generation;
    if (current_grid_generation == 0u) {
        for (int i = 0; i < GRID_CELLS; ++i) {
            grid_generation[i] = 0u;
        }
        current_grid_generation = 1u;
    }
    for (uint32_t band = 0; band < 4u; ++band) {
        cycle_impulse[band] = pending_impulse[band];
        pending_impulse[band] = 0.0f;
    }
}

static void rebuild_hash(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        const int cell = grid_y(particles[i].y) * GRID_W + grid_x(particles[i].x);
        if (grid_generation[cell] != current_grid_generation) {
            grid_generation[cell] = current_grid_generation;
            grid_head[cell] = -1;
        }
        grid_next[i] = grid_head[cell];
        grid_head[cell] = (int16_t)i;
    }
}

static inline float poly6(float distance_squared) {
    if (distance_squared >= H2) {
        return 0.0f;
    }
    const float t = H2 - distance_squared;
    return POLY6 * t * t * t;
}

static void compute_density_pressure(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        const Particle pi = particles[i];
        const int cx = grid_x(pi.x);
        const int cy = grid_y(pi.y);
        float rho = poly6(0.0f);
        for (int dy = -1; dy <= 1; ++dy) {
            const int ny = cy + dy;
            if (ny < 0 || ny >= GRID_H) {
                continue;
            }
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = cx + dx;
                if (nx < 0 || nx >= GRID_W) {
                    continue;
                }
                const int cell = ny * GRID_W + nx;
                if (grid_generation[cell] != current_grid_generation) {
                    continue;
                }
                for (int j = grid_head[cell]; j >= 0; j = grid_next[j]) {
                    if ((uint32_t)j == i) {
                        continue;
                    }
                    const float rx = pi.x - particles[j].x;
                    const float ry = pi.y - particles[j].y;
                    rho += poly6(rx * rx + ry * ry);
                }
            }
        }
        density[i] = rho;
        pressure[i] = f_max(0.0f, PRESSURE_K * (rho - REST_DENSITY));
    }
}

static void compute_forces(uint32_t begin, uint32_t end, float gravity_x, float gravity_y) {
    for (uint32_t i = begin; i < end; ++i) {
        const Particle pi = particles[i];
        const int cx = grid_x(pi.x);
        const int cy = grid_y(pi.y);
        float fx = 0.0f;
        float fy = 0.0f;
        for (int dy = -1; dy <= 1; ++dy) {
            const int ny = cy + dy;
            if (ny < 0 || ny >= GRID_H) {
                continue;
            }
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = cx + dx;
                if (nx < 0 || nx >= GRID_W) {
                    continue;
                }
                const int cell = ny * GRID_W + nx;
                if (grid_generation[cell] != current_grid_generation) {
                    continue;
                }
                for (int j = grid_head[cell]; j >= 0; j = grid_next[j]) {
                    if ((uint32_t)j == i) {
                        continue;
                    }
                    const Particle pj = particles[j];
                    const float rx = pi.x - pj.x;
                    const float ry = pi.y - pj.y;
                    const float distance_squared = rx * rx + ry * ry;
                    if (distance_squared >= H2 || distance_squared == 0.0f) {
                        continue;
                    }
                    const float distance = square_root(distance_squared);
                    const float kernel_distance = H - distance;
                    const float pressure_coefficient =
                        (pressure[i] + pressure[j]) * 0.5f / density[j];
                    const float gradient = SPIKY_GRAD * kernel_distance * kernel_distance;
                    fx -= pressure_coefficient * gradient * rx / distance;
                    fy -= pressure_coefficient * gradient * ry / distance;
                    const float viscosity_coefficient =
                        VISCOSITY * VISC_LAP * kernel_distance / density[j];
                    fx += viscosity_coefficient * (pj.vx - pi.vx);
                    fy += viscosity_coefficient * (pj.vy - pi.vy);
                }
            }
        }
        force_x[i] = fx + density[i] * gravity_x * gravity_scale;
        force_y[i] = fy + density[i] * gravity_y * gravity_scale;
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

static void integrate(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        Particle* particle = &particles[i];
        apply_particle_impulses(particle);
        const float inverse_density = 1.0f / f_max(density[i], 0.000001f);
        particle->vx = (particle->vx + step_dt * force_x[i] * inverse_density) * DAMPING;
        particle->vy = (particle->vy + step_dt * force_y[i] * inverse_density) * DAMPING;
        particle->x += step_dt * particle->vx;
        particle->y += step_dt * particle->vy;
        if (particle->x < 0.0f) {
            particle->x = 0.0f;
            particle->vx = f_abs(particle->vx) * ELASTICITY;
        } else if (particle->x > 40.0f) {
            particle->x = 40.0f;
            particle->vx = -f_abs(particle->vx) * ELASTICITY;
        }
        if (particle->y < 0.0f) {
            particle->y = 0.0f;
            particle->vy = f_abs(particle->vy) * ELASTICITY;
        } else if (particle->y > 12.0f) {
            particle->y = 12.0f;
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

static uint16_t splat_weight(int dx, int dy) {
    const int x = dx < 0 ? -dx : dx;
    const int y = dy < 0 ? -dy : dy;
    if (y == 0) {
        return x == 0 ? 102 : (x == 1 ? 73 : (x == 2 ? 41 : 17));
    }
    if (y == 1) {
        return x == 0 ? 73 : (x == 1 ? 60 : (x == 2 ? 33 : 14));
    }
    if (y == 2) {
        return x == 0 ? 41 : (x == 1 ? 33 : (x == 2 ? 18 : 8));
    }
    return x == 0 ? 17 : (x == 1 ? 14 : (x == 2 ? 8 : 3));
}

static void clear_render_density(void) {
    for (uint32_t i = 0; i < sizeof(render_density.words) / sizeof(render_density.words[0]); ++i) {
        render_density.words[i] = 0;
    }
}

static void rebuild_render_density(uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) {
        int center_x = (int)particles[i].x;
        int center_y = (int)particles[i].y;
        center_x = center_x >= PANEL_W ? PANEL_W - 1 : center_x;
        center_y = center_y >= PANEL_H ? PANEL_H - 1 : center_y;
        for (int dy = -3; dy <= 3; ++dy) {
            const int y = center_y + dy;
            if (y < 0 || y >= PANEL_H) {
                continue;
            }
            for (int dx = -3; dx <= 3; ++dx) {
                const int x = center_x + dx;
                if (x < 0 || x >= PANEL_W) {
                    continue;
                }
                const int pixel = y * PANEL_W + x;
                uint32_t next = render_density.pixels[pixel] + splat_weight(dx, dy);
                render_density.pixels[pixel] = (uint16_t)(next > 255u ? 255u : next);
            }
        }
    }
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

static inline uint32_t color_pixel(uint32_t index) {
    return render_palette[render_density.pixels[index] >> 4u];
}

static void emit_frame(uint32_t base, uint32_t highlight, uint32_t music_mix, uint32_t accent,
                       uint32_t accent_strength) {
    rebuild_render_palette(base, highlight, music_mix, accent, accent_strength);
    for (uint32_t first = 0; first < PANEL_W * PANEL_H; first += 8u) {
        rgbx_set_span8(first, color_pixel(first), color_pixel(first + 1u), color_pixel(first + 2u),
                       color_pixel(first + 3u), color_pixel(first + 4u), color_pixel(first + 5u),
                       color_pixel(first + 6u), color_pixel(first + 7u));
    }
}

__attribute__((export_name("rgbx_init"))) void rgbx_init(void) {
    initialized = 0;
    physics_phase = PHASE_RESET;
    work_index = 0;
    current_grid_generation = 0;
    music_energy = 0.0f;
    smooth_gravity_x = 0.0f;
    smooth_gravity_y = 1.0f;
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
    (void)elapsed_ms;
    const uint32_t step_ms = u32_clamp(rgbx_param_u32(0), 5u, 200u);
    const uint32_t base = rgbx_param_u32(1) & 0x00ffffffu;
    const uint32_t highlight = rgbx_param_u32(2) & 0x00ffffffu;
    const uint32_t requested_particles = u32_clamp(rgbx_param_u32(3), MIN_PARTICLES, MAX_PARTICLES);
    const uint32_t gravity_x1000 = u32_clamp(rgbx_param_u32(4), 0u, 4000u);
    const uint32_t beat_x1000 = u32_clamp(rgbx_param_u32(5), 0u, 4000u);
    nose_wall = rgbx_param_u32(6) != 0u;
    step_dt = (float)step_ms / 1000.0f;
    gravity_scale = 6.0f * (float)gravity_x1000 / 1000.0f;
    if (!initialized || particle_count != requested_particles) {
        if (particle_count != requested_particles || work_index == 0u) {
            begin_reset(requested_particles);
        }
    }

    const float accel_x = (float)(int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 0);
    const float accel_y = (float)(int32_t)rgbx_input_u32(INPUT_ACCEL_MILLI, 1);
    const float accel_magnitude = square_root(accel_x * accel_x + accel_y * accel_y);
    if (accel_magnitude >= 500.0f) {
        smooth_gravity_x = smooth_gravity_x * 0.75f + accel_x / accel_magnitude * 0.25f;
        smooth_gravity_y = smooth_gravity_y * 0.75f + accel_y / accel_magnitude * 0.25f;
    }

    const uint32_t beat_mask = rgbx_input_u32(INPUT_AUDIO_BEAT_MASK, 0);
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
            band_cooldown[band] == 0 && energy > absolute_floor &&
            (energy > band_baseline[band] * 1.10f || energy > previous * 1.20f);
        if (beat_scale > 0.0f && (((beat_mask >> band) & 1u) || custom_beat)) {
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

    uint32_t render_now = 0u;
    uint32_t end;
    if (physics_phase == PHASE_RESET) {
        end = u32_clamp(work_index + RESET_BATCH, 0u, particle_count);
        reset_simulation(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            initialized = 1;
            work_index = 0u;
            physics_phase = PHASE_RENDER_CLEAR;
        }
    } else if (physics_phase == PHASE_HASH) {
        if (work_index == 0u) {
            begin_hash();
        }
        end = u32_clamp(work_index + HASH_BATCH, 0u, particle_count);
        rebuild_hash(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0u;
            physics_phase = PHASE_DENSITY;
        }
        force_gravity_x = smooth_gravity_x;
        force_gravity_y = smooth_gravity_y;
    } else if (physics_phase == PHASE_DENSITY) {
        end = u32_clamp(work_index + DENSITY_BATCH, 0u, particle_count);
        compute_density_pressure(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0u;
            physics_phase = PHASE_FORCE;
        }
    } else if (physics_phase == PHASE_FORCE) {
        end = u32_clamp(work_index + FORCE_BATCH, 0u, particle_count);
        compute_forces(work_index, end, force_gravity_x, force_gravity_y);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0u;
            physics_phase = PHASE_INTEGRATE;
        }
    } else if (physics_phase == PHASE_INTEGRATE) {
        end = u32_clamp(work_index + INTEGRATE_BATCH, 0u, particle_count);
        integrate(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0u;
            physics_phase = PHASE_RENDER_CLEAR;
        }
    } else if (physics_phase == PHASE_RENDER_CLEAR) {
        clear_render_density();
        work_index = 0u;
        physics_phase = PHASE_RENDER_SPLAT;
    } else if (physics_phase == PHASE_RENDER_SPLAT) {
        end = u32_clamp(work_index + RENDER_BATCH, 0u, particle_count);
        rebuild_render_density(work_index, end);
        work_index = end;
        if (work_index == particle_count) {
            work_index = 0u;
            physics_phase = PHASE_RENDER_EMIT;
        }
    } else {
        physics_phase = PHASE_HASH;
        render_now = 1u;
    }
    if (!render_now) {
        rgbx_retain_frame();
        return;
    }
    const uint32_t music_mix =
        (uint32_t)(f_clamp(music_energy * 2.0f * beat_scale, 0.0f, 1.0f) * 255.0f);
    const uint32_t accent_strength =
        (uint32_t)(f_clamp((float)dominant_glow / 255.0f * beat_scale, 0.0f, 1.0f) * 255.0f);
    uint32_t accent = 0x00ff2626u;
    if (dominant_band == 1u) {
        accent = 0x00ff8c1au;
    } else if (dominant_band == 2u) {
        accent = 0x0059ff4du;
    } else if (dominant_band == 3u) {
        accent = 0x00cc66ffu;
    }
    emit_frame(base, highlight, music_mix, accent, accent_strength);
}
