#include <animations/cpptest_v2_module.h>
#include <animations/demo_wave_v2_module.h>
#include <animations/fluid_v3_module.h>
#include <animations/hello_v2_module.h>
#include <animations/input_debug_v2_module.h>
#include <animations/plasma_v2_module.h>
#include <animations/proto0_imu_calibration.h>
#include <animations/wasm_mvp_module.h>
#include <extensions/wasm_mvp_runtime.h>
#include <zephyr/ztest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "fault_v2_module.h"

namespace {

constexpr uint32_t kExpectedCyan = 0x00ffff;
constexpr uint32_t kExpectedMagenta = 0xff00ff;

ZTEST(wasm_mvp_runtime, test_proto0_imu_calibration_maps_sensor_axes_to_worn_frame) {
    const auto frame = proto0_imu_calibration::fromSensorAxes(101, 202, 303, 404, 505, 606);

    zassert_equal(frame.accelMilli[0], 303, "sensor Z must map to display normal");
    zassert_equal(frame.accelMilli[1], 202, "sensor Y must map to display left");
    zassert_equal(frame.accelMilli[2], 101, "sensor X must map to display up");
    zassert_equal(frame.gyroMilli[0], 606, "roll gyro must map to display normal");
    zassert_equal(frame.gyroMilli[1], 505, "pitch gyro must map to display left");
    zassert_equal(frame.gyroMilli[2], 404, "remaining gyro axis must map to display up");
}

uint32_t wave8(uint32_t angle) {
    const uint8_t t = angle & 0xffu;
    const uint8_t half = t & 0x7fu;
    const uint32_t hump = static_cast<uint32_t>(half) * (127u - half) / 32u;
    return (t & 0x80u) ? 128u - hump : 128u + hump;
}

uint32_t cpptestReferencePixel(uint32_t timeMs, uint32_t color, bool invert, size_t x, size_t y) {
    const uint32_t red = (color >> 16u) & 0xffu;
    const uint32_t green = (color >> 8u) & 0xffu;
    const uint32_t blue = color & 0xffu;
    uint32_t value = (wave8(x * 13u + timeMs / 9u) + wave8(y * 23u + timeMs / 14u) +
                      wave8((x + y) * 11u + timeMs / 6u)) /
                     3u;
    if (invert) {
        value = 255u - value;
    }
    return ((red * value / 255u) << 16u) | ((green * value / 255u) << 8u) | (blue * value / 255u);
}

void expectV2Frame(const wasm_mvp_runtime::V2TickOutput& output, uint32_t timeMs, uint32_t color,
                   bool invert) {
    for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
        for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
            const size_t pixel = y * wasm_mvp_runtime::kV2Width + x;
            zassert_equal(output.pixels[pixel], cpptestReferencePixel(timeMs, color, invert, x, y),
                          "pixel %zu differs", pixel);
        }
    }
    zassert_true(output.goodMoment);
    zassert_true(output.arenaHighWater > 0);
    zassert_true(output.arenaHighWater <= CONFIG_APP_WASM3_MVP_HEAP_SIZE);
    zassert_true(output.cpuTimeUs <= CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS * 1000u);
    zassert_true(output.wallTimeUs <= CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS * 1000u);
    TC_PRINT("cpptest v2 tick: cpu %u us, wall %u us\n", output.cpuTimeUs, output.wallTimeUs);
}

uint8_t colorChannel(uint32_t color, uint32_t shift) {
    return static_cast<uint8_t>((color >> shift) & 0xffu);
}

uint32_t frameHash(const wasm_mvp_runtime::V2TickOutput& output) {
    uint32_t hash = 2166136261u;
    for (uint32_t pixel : output.pixels) {
        hash ^= pixel;
        hash *= 16777619u;
    }
    return hash;
}

size_t litPixelCount(const wasm_mvp_runtime::V2TickOutput& output) {
    return static_cast<size_t>(std::count_if(output.pixels.begin(), output.pixels.end(),
                                             [](uint32_t pixel) { return pixel != 0; }));
}

size_t litColumnCount(const wasm_mvp_runtime::V2TickOutput& output) {
    size_t columns = 0;
    for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
        bool lit = false;
        for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
            lit |= output.pixels[y * wasm_mvp_runtime::kV2Width + x] != 0;
        }
        columns += lit ? 1u : 0u;
    }
    return columns;
}

size_t litPixelCountInRow(const wasm_mvp_runtime::V2TickOutput& output, size_t y) {
    size_t pixels = 0;
    for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
        pixels += output.pixels[y * wasm_mvp_runtime::kV2Width + x] != 0 ? 1u : 0u;
    }
    return pixels;
}

uint8_t maxRedChannel(const wasm_mvp_runtime::V2TickOutput& output) {
    uint8_t maximum = 0;
    for (uint32_t pixel : output.pixels) {
        maximum = std::max(maximum, colorChannel(pixel, 16u));
    }
    return maximum;
}

int32_t topLitRow(const wasm_mvp_runtime::V2TickOutput& output, size_t x) {
    for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
        if (output.pixels[y * wasm_mvp_runtime::kV2Width + x] != 0) {
            return static_cast<int32_t>(y);
        }
    }
    return static_cast<int32_t>(wasm_mvp_runtime::kV2Height);
}

template <size_t N>
size_t sectionPayloadOffset(const std::array<uint8_t, N>& module, uint8_t wantedId) {
    size_t cursor = 8;
    while (cursor < module.size()) {
        const uint8_t id = module[cursor++];
        uint32_t size = 0;
        uint32_t shift = 0;
        uint8_t byte;
        do {
            if (cursor >= module.size() || shift >= 32) {
                return module.size();
            }
            byte = module[cursor++];
            size |= static_cast<uint32_t>(byte & 0x7fu) << shift;
            shift += 7;
        } while ((byte & 0x80u) != 0);
        if (id == wantedId) {
            return cursor;
        }
        if (size > module.size() - cursor) {
            return module.size();
        }
        cursor += size;
    }
    return module.size();
}

uint8_t plasmaLerp8(uint8_t from, uint8_t to, uint32_t amount) {
    const int32_t delta = static_cast<int32_t>(to) - static_cast<int32_t>(from);
    return static_cast<uint8_t>(static_cast<int32_t>(from) +
                                delta * static_cast<int32_t>(amount) / 255);
}

uint32_t plasmaReferencePixel(uint32_t timeMs, uint32_t foreground, bool invert,
                              uint32_t background, size_t x, size_t y) {
    constexpr float kTau = 6.2831853f;
    const float time = static_cast<float>(timeMs) * 0.001f;
    const float fx = static_cast<float>(x) / static_cast<float>(wasm_mvp_runtime::kV2Width);
    const float fy = static_cast<float>(y) / static_cast<float>(wasm_mvp_runtime::kV2Height);
    const float wave = std::sin(fx * kTau * 1.5f + time * 1.1f) +
                       std::sin(fy * kTau + time * 0.7f) + std::sin((fx + fy) * kTau + time * 1.7f);
    float value = (wave + 3.0f) * (255.0f / 6.0f);
    if (invert) {
        value = 255.0f - value;
    }
    const uint32_t amount = static_cast<uint32_t>(value);
    return (static_cast<uint32_t>(
                plasmaLerp8(colorChannel(background, 16), colorChannel(foreground, 16), amount))
            << 16u) |
           (static_cast<uint32_t>(
                plasmaLerp8(colorChannel(background, 8), colorChannel(foreground, 8), amount))
            << 8u) |
           static_cast<uint32_t>(
               plasmaLerp8(colorChannel(background, 0), colorChannel(foreground, 0), amount));
}

void expectPlasmaFrame(const wasm_mvp_runtime::V2TickOutput& output, uint32_t timeMs,
                       const wasm_mvp_runtime::V2TickInputs& inputs) {
    for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
        for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
            const size_t pixel = y * wasm_mvp_runtime::kV2Width + x;
            const uint32_t expected = plasmaReferencePixel(
                timeMs, inputs.params[1], inputs.params[2] != 0, inputs.params[3], x, y);
            for (uint32_t shift : {0u, 8u, 16u}) {
                const int32_t actualChannel = colorChannel(output.pixels[pixel], shift);
                const int32_t expectedChannel = colorChannel(expected, shift);
                const int32_t difference = std::abs(actualChannel - expectedChannel);
                zassert_true(difference <= 1, "pixel %zu channel %u differs by %d", pixel, shift,
                             difference);
            }
        }
    }
    zassert_true(output.goodMoment);
    zassert_true(output.arenaHighWater > 0);
    zassert_true(output.arenaHighWater <= CONFIG_APP_WASM3_MVP_HEAP_SIZE);
    zassert_true(output.cpuTimeUs <= CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS * 1000u);
    zassert_true(output.wallTimeUs <= CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS * 1000u);
    TC_PRINT("plasma v2 tick: cpu %u us, wall %u us\n", output.cpuTimeUs, output.wallTimeUs);
}

int32_t demoWaveLegacyY(uint32_t phaseMs, uint32_t energyQ16, size_t x) {
    constexpr float kTau = 6.2831853f;
    const float energy = static_cast<float>(energyQ16) / 65535.0f;
    const float amplitude = 2.0f + energy * 5.0f;
    const float fx = static_cast<float>(x) / 40.0f;
    const float time = static_cast<float>(phaseMs) * 0.001f;
    const float offset = std::sin(fx * kTau + time * kTau * 0.25f) * amplitude;
    return 6 + static_cast<int32_t>(offset);
}

void expectDemoWaveFrame(const wasm_mvp_runtime::V2TickOutput& output, uint32_t phaseMs,
                         const wasm_mvp_runtime::V2TickInputs& inputs) {
    const uint32_t color = inputs.params[1] & 0x00ffffffu;
    const uint32_t dim = ((((color >> 16u) & 0xffu) / 3u) << 16u) |
                         ((((color >> 8u) & 0xffu) / 3u) << 8u) | ((color & 0xffu) / 3u);
    const uint32_t crest = (phaseMs / 40u) % 40u;
    const bool beat = inputs.audioBeatMask != 0;
    for (size_t x = 0; x < 40; ++x) {
        if (beat && x == crest) {
            for (size_t y = 0; y < 12; ++y) {
                zassert_equal(output.pixels[y * 40 + x], 0x00ffffffu,
                              "beat crest pixel (%zu,%zu) differs", x, y);
            }
            continue;
        }

        int32_t actualY = -1;
        for (size_t y = 0; y < 12; ++y) {
            if (output.pixels[y * 40 + x] == color) {
                actualY = static_cast<int32_t>(y);
            }
        }
        const int32_t expectedY = demoWaveLegacyY(phaseMs, inputs.audioDisplayQ16[0], x);
        if (expectedY >= 0 && expectedY < 12) {
            zassert_true(actualY >= 0 && std::abs(actualY - expectedY) <= 1,
                         "wave column %zu expected near %d, got %d", x, expectedY, actualY);
            if (actualY > 0) {
                zassert_equal(output.pixels[(actualY - 1) * 40 + x], dim,
                              "upper wave body differs at column %zu", x);
            }
            if (actualY + 1 < 12) {
                zassert_equal(output.pixels[(actualY + 1) * 40 + x], dim,
                              "lower wave body differs at column %zu", x);
            }
        }
    }
    zassert_equal(output.goodMoment, crest == 0u);
    zassert_true(output.cpuTimeUs <= CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS * 1000u);
    TC_PRINT("demo_wave v2 tick: cpu %u us, wall %u us\n", output.cpuTimeUs, output.wallTimeUs);
}

void setV2String(wasm_mvp_runtime::V2TickInputs& inputs, size_t slot, const char* value) {
    auto& destination = inputs.paramStrings[slot];
    size_t i = 0;
    for (; i + 1 < destination.size() && value[i] != '\0'; ++i) {
        destination[i] = value[i];
    }
    destination[i] = '\0';
}

size_t v2StringLength(const std::array<char, wasm_mvp_runtime::kV2StringParameterSize>& value) {
    size_t length = 0;
    while (length < value.size() && value[length] != '\0') {
        ++length;
    }
    return length;
}

uint32_t v2StringSum(const std::array<char, wasm_mvp_runtime::kV2StringParameterSize>& value) {
    uint32_t sum = 0;
    for (size_t i = 0; i < value.size() && value[i] != '\0'; ++i) {
        sum += static_cast<uint8_t>(value[i]);
    }
    return sum;
}

uint32_t helloReferencePixel(const wasm_mvp_runtime::V2TickInputs& inputs, uint32_t posMs,
                             const std::array<uint32_t, 5>& glows, size_t x, size_t y) {
    uint32_t length = static_cast<uint32_t>(v2StringLength(inputs.paramStrings[0]));
    const uint32_t sum = v2StringSum(inputs.paramStrings[0]);
    if (length == 0) {
        length = 1;
    }
    const uint32_t color = inputs.params[1];
    const uint32_t red = ((color >> 16u) & 0xffu) ^ ((sum * 37u) & 0xffu);
    const uint32_t green = ((color >> 8u) & 0xffu) ^ ((sum * 101u) & 0xffu);
    const uint32_t blue = (color & 0xffu) ^ ((sum * 197u) & 0xffu);
    const uint32_t scan = (red << 16u) | (green << 8u) | blue;
    const uint32_t dim = ((red / 2u) << 16u) | ((green / 2u) << 8u) | (blue / 2u);
    int32_t tilt = inputs.accelMilli[0] / 1000;
    tilt = tilt > 5 ? 5 : (tilt < -5 ? -5 : tilt);
    const uint32_t base = (posMs / 50u) % 40u;
    const uint32_t step = 40u / length;
    const uint32_t delta = (static_cast<uint32_t>(x) + 40u - base) % 40u;
    uint32_t pixel = 0;
    if (y > 0 && y < 11 && delta % step == 0 && delta / step < length) {
        pixel = static_cast<int32_t>(y) == 6 + tilt ? scan : dim;
    }
    if (y == 11) {
        const uint32_t energy = std::min(inputs.audioDisplayQ16[x / 2], 65535u);
        const uint32_t level = energy * 255u / 65535u;
        pixel = (level << 16u) | (level << 8u);
    }
    if (y == 0 && (inputs.audioBeatMask & (1u << (x / 10u)))) {
        pixel = 0x00ffffffu;
    }
    const bool marker = (glows[0] && x == 0 && y == 0) || (glows[1] && x == 0 && y == 11) ||
                        (glows[2] && x == 39 && y == 0) || (glows[3] && x == 39 && y == 11) ||
                        (glows[4] && x == 20 && y == 0);
    return marker ? 0x00ffffffu : pixel;
}

void expectHelloFrame(const wasm_mvp_runtime::V2TickOutput& output,
                      const wasm_mvp_runtime::V2TickInputs& inputs, uint32_t posMs,
                      const std::array<uint32_t, 5>& glows) {
    for (size_t y = 0; y < 12; ++y) {
        for (size_t x = 0; x < 40; ++x) {
            const size_t pixel = y * 40 + x;
            zassert_equal(output.pixels[pixel], helloReferencePixel(inputs, posMs, glows, x, y),
                          "hello pixel %zu differs", pixel);
        }
    }
    zassert_equal(output.goodMoment, ((posMs / 50u) % 40u) == 0);
    zassert_equal(output.diagnosticCount, 3);
    zassert_equal(output.diagnostics[0].tag, 1);
    zassert_equal(output.diagnostics[1].tag, 2);
    zassert_equal(output.diagnostics[1].value, inputs.params[0]);
    zassert_equal(output.diagnostics[2].tag, 3);
    zassert_equal(output.diagnostics[2].value, v2StringSum(inputs.paramStrings[0]));
    zassert_true(output.cpuTimeUs <= CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS * 1000u);
    TC_PRINT("hello v2 tick: cpu %u us, wall %u us\n", output.cpuTimeUs, output.wallTimeUs);
}

K_THREAD_STACK_DEFINE(sConcurrentTickStack, 2048);
struct k_thread sConcurrentTickThread;

struct ConcurrentTickState {
    wasm_mvp_runtime::Result result = wasm_mvp_runtime::Result::RuntimeFailure;
    wasm_mvp_runtime::TickOutput output{0xdeadbeef, 0};
};

wasm_mvp_runtime::V2TickOutput sV2Output;
std::array<uint8_t, sizeof(kFluidV3Module)> sMutableFluidModule;

k_timepoint_t deadline() {
    return sys_timepoint_calc(K_MSEC(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS));
}

void expectGoodActivationAndTick(uint32_t elapsedMs, uint32_t expectedColor) {
    zassert_equal(wasm_mvp_runtime::start(kWasmMvpModule, sizeof(kWasmMvpModule), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    wasm_mvp_runtime::TickOutput output;
    zassert_equal(wasm_mvp_runtime::tick(elapsedMs, deadline(), output),
                  wasm_mvp_runtime::Result::Completed);
    zassert_equal(output.color, expectedColor);
    zassert_true(output.arenaHighWater > 0);
    zassert_true(output.arenaHighWater <= CONFIG_APP_WASM3_MVP_HEAP_SIZE);
    wasm_mvp_runtime::stop();
}

std::array<uint8_t, sizeof(kWasmMvpModule)> moduleCopy() {
    std::array<uint8_t, sizeof(kWasmMvpModule)> copy{};
    for (size_t i = 0; i < copy.size(); ++i) {
        copy[i] = kWasmMvpModule[i];
    }
    return copy;
}

std::vector<uint8_t> moduleVector() {
    return std::vector<uint8_t>(kWasmMvpModule, kWasmMvpModule + sizeof(kWasmMvpModule));
}

void insertBytes(std::vector<uint8_t>& module, size_t offset,
                 std::initializer_list<uint8_t> bytes) {
    module.insert(module.begin() + static_cast<std::ptrdiff_t>(offset), bytes);
}

std::array<uint8_t, sizeof(kWasmMvpModule)> infiniteLoopModule() {
    auto module = moduleCopy();
    // loop { br 0 }, followed by unreachable nops to preserve the body size.
    module[58] = 0x03;
    module[59] = 0x40;
    module[60] = 0x0c;
    module[61] = 0x00;
    module[62] = 0x0b;
    for (size_t i = 63; i < 84; ++i) {
        module[i] = 0x01;
    }
    module[84] = 0x0b;
    return module;
}

void concurrentTickEntry(void* p1, void* p2, void* p3) {
    auto* state = static_cast<ConcurrentTickState*>(p1);
    (void)p2;
    (void)p3;
    state->result = wasm_mvp_runtime::tick(0, deadline(), state->output);
}

}  // namespace

ZTEST_SUITE(wasm_mvp_runtime, nullptr, nullptr, nullptr, nullptr, nullptr);

ZTEST(wasm_mvp_runtime, test_actual_wasm3_parse_compile_link_and_call) {
    expectGoodActivationAndTick(0, kExpectedCyan);
    expectGoodActivationAndTick(499, kExpectedCyan);
    expectGoodActivationAndTick(500, kExpectedMagenta);
    expectGoodActivationAndTick(1000, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_cpptest_v2_matches_legacy_effect_across_state_and_parameters) {
    zassert_equal(wasm_mvp_runtime::startV2(kCppTestV2Module, sizeof(kCppTestV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);

    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 50;
    inputs.params[1] = 0x00ff40ff;
    inputs.params[2] = 0;

    uint32_t timeMs = 0;
    zassert_equal(wasm_mvp_runtime::tickV2(17, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    timeMs += 17;
    expectV2Frame(sV2Output, timeMs, inputs.params[1], false);

    inputs.params[0] = 100;
    inputs.params[1] = 0x00102080;
    zassert_equal(wasm_mvp_runtime::tickV2(25, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    timeMs += 50;
    expectV2Frame(sV2Output, timeMs, inputs.params[1], false);

    inputs.params[2] = 1;
    zassert_equal(wasm_mvp_runtime::tickV2(0, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    expectV2Frame(sV2Output, timeMs, inputs.params[1], true);

    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_plasma_v2_matches_registry_effect_with_bounded_math) {
    zassert_equal(wasm_mvp_runtime::startV2(kPlasmaV2Module, sizeof(kPlasmaV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);

    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 50;
    inputs.params[1] = 0x00ff40ff;
    inputs.params[2] = 0;
    inputs.params[3] = 0;

    uint32_t timeMs = 0;
    zassert_equal(wasm_mvp_runtime::tickV2(17, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    timeMs += 17;
    expectPlasmaFrame(sV2Output, timeMs, inputs);

    inputs.params[0] = 100;
    inputs.params[1] = 0x00102080;
    inputs.params[3] = 0x00ffffff;
    zassert_equal(wasm_mvp_runtime::tickV2(25, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    timeMs += 50;
    expectPlasmaFrame(sV2Output, timeMs, inputs);

    inputs.params[2] = 1;
    zassert_equal(wasm_mvp_runtime::tickV2(0, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    expectPlasmaFrame(sV2Output, timeMs, inputs);

    inputs.params[0] = 390451573u;
    inputs.params[1] = 0x00f02040;
    inputs.params[2] = 0;
    inputs.params[3] = 0x00102030;
    constexpr uint32_t kDtMs = 11;
    constexpr uint32_t kPeriodMs = 62832;
    const uint32_t step =
        static_cast<uint32_t>((static_cast<uint64_t>(kDtMs) * inputs.params[0] / 50u) % kPeriodMs);
    timeMs = (timeMs + step) % kPeriodMs;
    zassert_equal(wasm_mvp_runtime::tickV2(kDtMs, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    expectPlasmaFrame(sV2Output, timeMs, inputs);

    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_fluid_v3_runs_as_a_deterministic_stateful_pure_guest) {
    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 200;
    inputs.params[1] = 0x003aa3ff;
    inputs.params[2] = 0x00a8eaff;
    inputs.params[3] = 128;
    inputs.params[4] = 700;
    inputs.params[5] = 150;
    inputs.params[6] = 0;
    inputs.params[7] = 1500;
    inputs.accelMilli[2] = 9810;

    zassert_equal(wasm_mvp_runtime::startV2(kFluidV3Module, sizeof(kFluidV3Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    uint32_t peakCpuUs = 0;
    uint32_t peakWallUs = 0;
    uint32_t measuredTick = 0;
    const auto runTick = [&]() {
        const auto result = wasm_mvp_runtime::tickV2(33, inputs, deadline(), sV2Output);
        ++measuredTick;
        if (result != wasm_mvp_runtime::Result::Completed) {
            TC_PRINT("fluid failed at measured tick %u\n", measuredTick);
        }
        zassert_equal(result, wasm_mvp_runtime::Result::Completed);
        zassert_true(sV2Output.goodMoment);
        zassert_true(sV2Output.arenaHighWater <= CONFIG_APP_WASM3_MVP_HEAP_SIZE);
        zassert_true(sV2Output.cpuTimeUs <= CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS * 1000u);
        zassert_true(sV2Output.wallTimeUs <= CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS * 1000u);
        peakCpuUs = std::max(peakCpuUs, sV2Output.cpuTimeUs);
        peakWallUs = std::max(peakWallUs, sV2Output.wallTimeUs);
    };

    uint32_t firstTicks = 0;
    bool firstFramePublished = false;
    for (; firstTicks < 24u; ++firstTicks) {
        runTick();
        if (sV2Output.frameCommitted) {
            ++firstTicks;
            firstFramePublished = true;
            break;
        }
    }
    zassert_true(firstFramePublished, "Fluid did not publish its initial real-time frame");
    zassert_true(std::any_of(sV2Output.pixels.begin(), sV2Output.pixels.end(),
                            [](uint32_t pixel) { return pixel != 0; }),
                 "Fluid marked a retained black frame as newly published");
    zassert_equal(litPixelCount(sV2Output), 144u,
                  "default Fluid volume must occupy exactly 30 percent of the panel");
    zassert_equal(litPixelCountInRow(sV2Output, wasm_mvp_runtime::kV2Height - 1u),
                  wasm_mvp_runtime::kV2Width,
                  "initial Fluid state must be pre-settled across the bottom row");
    for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
        zassert_true(topLitRow(sV2Output, x) >= 8,
                     "initial Fluid column %zu must start in the bottom rows", x);
    }
    const uint32_t firstHash = frameHash(sV2Output);
    const uint8_t silentMaxRed = maxRedChannel(sV2Output);
    TC_PRINT(
        "fluid v3 128-particle coarse-grid first frame: %u ticks, hash %08x, peak cpu %u us, "
        "wall %u us, arena %zu B\n",
        firstTicks, firstHash, peakCpuUs, peakWallUs, sV2Output.arenaHighWater);

    runTick();
    zassert_false(sV2Output.frameCommitted,
                  "Fluid retained physics tick was reported as a new frame");
    zassert_equal(frameHash(sV2Output), firstHash,
                  "Fluid retained physics tick changed the committed frame");

    /* A host beat flag may span multiple guest ticks. It is one event, not a
     * request to inject force on every retained phase. Hold it across two
     * complete Fluid cycles, then require both color and geometry to settle
     * promptly after silence. */
    inputs.audioBandQ16[0] = 65535u;
    inputs.audioBeatMask = 1u;
    uint8_t beatMaxRed = silentMaxRed;
    for (uint32_t tick = 0; tick < 8u; ++tick) {
        runTick();
        beatMaxRed = std::max(beatMaxRed, maxRedChannel(sV2Output));
    }
    zassert_true(beatMaxRed > silentMaxRed,
                 "held host beat did not produce a visible Fluid response");
    inputs.audioBandQ16[0] = 0;
    inputs.audioBeatMask = 0;

    uint32_t quietFrames = 0;
    uint32_t recoveredFrames = 0;
    while (quietFrames < 12u && recoveredFrames < 3u) {
        runTick();
        if (sV2Output.frameCommitted) {
            zassert_equal(litPixelCount(sV2Output), 144u,
                          "default Fluid volume drifted after a sound impulse");
            ++quietFrames;
            bool bottomSettled =
                litPixelCountInRow(sV2Output, wasm_mvp_runtime::kV2Height - 1u) ==
                wasm_mvp_runtime::kV2Width;
            for (size_t x = 0; x < wasm_mvp_runtime::kV2Width && bottomSettled; ++x) {
                bottomSettled = topLitRow(sV2Output, x) >= 8;
            }
            const bool colorSettled = maxRedChannel(sV2Output) <= silentMaxRed + 2u;
            recoveredFrames = bottomSettled && colorSettled ? recoveredFrames + 1u : 0u;
        }
    }
    zassert_equal(recoveredFrames, 3u,
                  "Fluid did not settle within 12 frames after a held sound impulse");
    TC_PRINT("fluid v3 held-beat recovery: %u quiet frames\n", quietFrames);

    /* A five-degree right tilt has sin(5 deg) ~= 0.087 and cos(5 deg) ~=
     * 0.996. It should slope the free surface, not drain the volume into the
     * right wall. */
    inputs.accelMilli[1] = -855;
    inputs.accelMilli[2] = 9773;
    uint32_t shallowTiltFrames = 0;
    while (shallowTiltFrames < 96u) {
        runTick();
        if (sV2Output.frameCommitted) {
            ++shallowTiltFrames;
        }
    }
    TC_PRINT("fluid v3 five-degree equilibrium: %zu lit columns, %zu lit pixels\n",
             litColumnCount(sV2Output), litPixelCount(sV2Output));
    TC_PRINT("fluid v3 five-degree surface:");
    for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; x += 2u) {
        TC_PRINT(" %d", topLitRow(sV2Output, x));
    }
    TC_PRINT("\n");
    zassert_true(litColumnCount(sV2Output) >= 30u,
                 "five-degree tilt collapsed Fluid into too few columns");
    int32_t leftSurfaceSum = 0;
    int32_t rightSurfaceSum = 0;
    int32_t leftSurfaceColumns = 0;
    int32_t rightSurfaceColumns = 0;
    for (size_t x = 0; x < 10u; ++x) {
        const int32_t row = topLitRow(sV2Output, x);
        if (row < static_cast<int32_t>(wasm_mvp_runtime::kV2Height)) {
            leftSurfaceSum += row;
            ++leftSurfaceColumns;
        }
    }
    for (size_t x = wasm_mvp_runtime::kV2Width - 10u; x < wasm_mvp_runtime::kV2Width; ++x) {
        const int32_t row = topLitRow(sV2Output, x);
        if (row < static_cast<int32_t>(wasm_mvp_runtime::kV2Height)) {
            rightSurfaceSum += row;
            ++rightSurfaceColumns;
        }
    }
    zassert_true(leftSurfaceColumns >= 8 && rightSurfaceColumns >= 8,
                 "five-degree surface does not reach both panel quarters");
    const int32_t surfaceDenominator = leftSurfaceColumns * rightSurfaceColumns;
    const int32_t surfaceRise =
        leftSurfaceSum * rightSurfaceColumns - rightSurfaceSum * leftSurfaceColumns;
    zassert_true(surfaceRise >= 2 * surfaceDenominator,
                 "five-degree surface does not rise toward screen-right");
    zassert_true(surfaceRise <= 6 * surfaceDenominator,
                 "five-degree surface is substantially steeper than its input tilt");

    inputs.accelMilli[1] = 9810;
    inputs.accelMilli[2] = 1962;
    inputs.audioBandQ16[0] = 65535;
    inputs.audioBeatMask = 1;
    uint32_t reactiveTicks = 0;
    uint32_t reactiveHash = firstHash;
    for (; reactiveTicks < 24u; ++reactiveTicks) {
        runTick();
        inputs.audioBandQ16[0] = 0;
        inputs.audioBeatMask = 0;
        reactiveHash = frameHash(sV2Output);
        if (sV2Output.frameCommitted && reactiveHash != firstHash) {
            ++reactiveTicks;
            break;
        }
    }
    zassert_not_equal(reactiveHash, firstHash, "tilt and beat did not evolve Fluid state");
    TC_PRINT(
        "fluid v3 128-particle coarse-grid reactive frame: %u ticks, hash %08x, peak cpu %u us, "
        "wall %u us\n",
        reactiveTicks, reactiveHash, peakCpuUs, peakWallUs);
    wasm_mvp_runtime::stop();

    zassert_equal(wasm_mvp_runtime::startV2(kFluidV3Module, sizeof(kFluidV3Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    inputs.accelMilli = {0, 0, 9810};
    inputs.audioBandQ16 = {};
    inputs.audioBeatMask = 0;
    for (uint32_t tick = 0; tick < firstTicks; ++tick) {
        runTick();
    }
    zassert_equal(frameHash(sV2Output), firstHash, "Fluid reset is not deterministic");
    wasm_mvp_runtime::stop();

    inputs.params[3] = 500;
    zassert_equal(wasm_mvp_runtime::startV2(kFluidV3Module, sizeof(kFluidV3Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    bool ceilingFramePublished = false;
    for (uint32_t tick = 0; tick < 24u; ++tick) {
        runTick();
        if (sV2Output.frameCommitted) {
            ceilingFramePublished = true;
            break;
        }
    }
    zassert_true(ceilingFramePublished, "Fluid did not publish its 500-particle ceiling frame");
    zassert_true(std::any_of(sV2Output.pixels.begin(), sV2Output.pixels.end(),
                            [](uint32_t pixel) { return pixel != 0; }),
                 "Fluid capacity path reported publication before rendering");
    zassert_true(sV2Output.arenaHighWater <= CONFIG_APP_WASM3_MVP_HEAP_SIZE);
    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_input_debug_v2_visualizes_imu_audio_and_beats) {
    zassert_equal(
        wasm_mvp_runtime::startV2(kInputDebugV2Module, sizeof(kInputDebugV2Module), deadline()),
        wasm_mvp_runtime::Result::Completed);

    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.accelMilli = {0, 0, 9810};
    zassert_equal(wasm_mvp_runtime::tickV2(11, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    const uint32_t downHash = frameHash(sV2Output);
    zassert_equal(sV2Output.pixels[9u * 40u + 13u], 0x0000ff60u,
                  "worn-upright positive sensor Z must point down on the display");
    zassert_equal(sV2Output.pixels[10u * 40u + 34u], 0u,
                  "silent input must leave the meter empty");

    inputs.accelMilli = {0, -9810, 0};
    inputs.audioDisplayQ16[7] = 32768;
    inputs.audioBeatMask = 1;
    zassert_equal(wasm_mvp_runtime::tickV2(11, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    zassert_not_equal(frameHash(sV2Output), downHash, "rotated IMU input must change the frame");
    zassert_equal(sV2Output.pixels[6u * 40u + 20u], 0x0000ff60u,
                  "negative sensor Y must point right in the display frame");
    zassert_equal(sV2Output.pixels[10u * 40u + 34u], 0x0000a0ffu,
                  "half-scale audio must fill the lower meter rows");
    zassert_equal(sV2Output.pixels[0u * 40u + 34u], 0x00ffffffu,
                  "beat mask must illuminate the beat strip");

    inputs.accelMilli = {9810, 0, 0};
    inputs.audioDisplayQ16[7] = 65535;
    inputs.audioBeatMask = 0;
    zassert_equal(wasm_mvp_runtime::tickV2(11, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    zassert_equal(sV2Output.pixels[6u * 40u + 13u], 0x00ff6000u,
                  "gravity normal to the panel must show no projected direction");
    zassert_equal(sV2Output.pixels[2u * 40u + 34u], 0x00ff20c0u,
                  "full-scale audio must fill the meter with the high-level color");
    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_demo_wave_v2_matches_registry_effect_and_input_behavior) {
    zassert_equal(
        wasm_mvp_runtime::startV2(kDemoWaveV2Module, sizeof(kDemoWaveV2Module), deadline()),
        wasm_mvp_runtime::Result::Completed);

    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 50;
    inputs.params[1] = 0x0020ff60;
    uint32_t phaseMs = 0;
    zassert_equal(wasm_mvp_runtime::tickV2(17, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    phaseMs = 17;
    expectDemoWaveFrame(sV2Output, phaseMs, inputs);

    inputs.params[0] = 100;
    inputs.params[1] = 0x00e02080;
    inputs.audioDisplayQ16[0] = 65535;
    inputs.audioBeatMask = 0x0f;
    zassert_equal(wasm_mvp_runtime::tickV2(25, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    phaseMs = 67;
    expectDemoWaveFrame(sV2Output, phaseMs, inputs);

    inputs.params[0] = 50;
    inputs.audioBeatMask = 0;
    zassert_equal(wasm_mvp_runtime::tickV2(7933, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    phaseMs = 0;
    expectDemoWaveFrame(sV2Output, phaseMs, inputs);
    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_hello_v2_matches_kitchen_sink_effect_with_safe_fault_params) {
    zassert_equal(wasm_mvp_runtime::startV2(kHelloV2Module, sizeof(kHelloV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);

    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 50;
    inputs.params[1] = 0x0000ff80;
    inputs.params[2] = 1;
    inputs.params[3] = 1;
    setV2String(inputs, 0, "HELLO");
    inputs.accelMilli[0] = 4200;
    inputs.audioBeatMask = 0x05;
    inputs.buttonsPressed = 0x13;
    for (size_t i = 0; i < inputs.audioDisplayQ16.size(); ++i) {
        inputs.audioDisplayQ16[i] = static_cast<uint32_t>(i * 3000u);
    }

    std::array<uint32_t, 5> glows{};
    for (size_t i = 0; i < glows.size(); ++i) {
        if (inputs.buttonsPressed & (1u << i)) {
            glows[i] = 500;
        }
        glows[i] = glows[i] > 17 ? glows[i] - 17 : 0;
    }
    zassert_equal(wasm_mvp_runtime::tickV2(17, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed,
                  "legacy Crash/Hang parameter slots must be inert in the safe port");
    zassert_equal(sV2Output.diagnostics[0].value, 17);
    expectHelloFrame(sV2Output, inputs, 17, glows);

    inputs.buttonsPressed = 0;
    inputs.audioBeatMask = 0;
    inputs.accelMilli[0] = -6100;
    for (uint32_t& glow : glows) {
        glow = glow > 483 ? glow - 483 : 0;
    }
    zassert_equal(wasm_mvp_runtime::tickV2(483, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    zassert_equal(sV2Output.diagnostics[0].value, 483);
    expectHelloFrame(sV2Output, inputs, 500, glows);
    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_v2_fault_fixtures_are_contained_then_hello_recovers) {
    wasm_mvp_runtime::V2TickInputs inputs;
    inputs.params[0] = 1;
    zassert_equal(wasm_mvp_runtime::startV2(kFaultV2Module, sizeof(kFaultV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    sV2Output.pixels[0] = 0x00abcdefu;
    zassert_equal(wasm_mvp_runtime::tickV2(0, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Trap);
    zassert_equal(sV2Output.pixels[0], 0x00abcdefu, "trapped v2 generation must not commit output");

    inputs.params[0] = 2;
    zassert_equal(wasm_mvp_runtime::startV2(kFaultV2Module, sizeof(kFaultV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    const auto hangResult = wasm_mvp_runtime::tickV2(0, inputs, deadline(), sV2Output);
    zassert_true(hangResult == wasm_mvp_runtime::Result::CpuBudgetExceeded ||
                     hangResult == wasm_mvp_runtime::Result::WallBackstopExceeded,
                 "v2 hang returned unexpected result %u", static_cast<unsigned int>(hangResult));

    zassert_equal(wasm_mvp_runtime::startV2(kHelloV2Module, sizeof(kHelloV2Module), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    inputs = {};
    inputs.params[0] = 50;
    inputs.params[1] = 0x0000ff80;
    setV2String(inputs, 0, "HELLO");
    zassert_equal(wasm_mvp_runtime::tickV2(17, inputs, deadline(), sV2Output),
                  wasm_mvp_runtime::Result::Completed);
    wasm_mvp_runtime::stop();
}

ZTEST(wasm_mvp_runtime, test_v2_and_mvp_profiles_reject_each_others_modules) {
    zassert_equal(wasm_mvp_runtime::start(kCppTestV2Module, sizeof(kCppTestV2Module), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    zassert_equal(wasm_mvp_runtime::startV2(kWasmMvpModule, sizeof(kWasmMvpModule), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_malformed_module_fails_then_good_module_recovers) {
    auto malformed = moduleCopy();
    malformed[0] = 0xff;
    zassert_equal(wasm_mvp_runtime::start(malformed.data(), malformed.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(500, kExpectedMagenta);
}

ZTEST(wasm_mvp_runtime, test_missing_import_fails_then_good_module_recovers) {
    auto missingImport = moduleCopy();
    // "fill" begins at byte 28. Rename it to "fall" without changing shape.
    missingImport[29] = 'a';
    zassert_equal(wasm_mvp_runtime::start(missingImport.data(), missingImport.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_extra_import_is_rejected_before_load) {
    auto extraImport = moduleVector();
    // Grow the import payload from 17 to 34 bytes, change its count to two,
    // and append rgbx_mvp.other with the same function type.
    extraImport[16] = 0x22;
    extraImport[17] = 0x02;
    insertBytes(
        extraImport, 34,
        {0x08, 'r', 'g', 'b', 'x', '_', 'm', 'v', 'p', 0x05, 'o', 't', 'h', 'e', 'r', 0x00, 0x00});
    zassert_equal(wasm_mvp_runtime::start(extraImport.data(), extraImport.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_start_function_is_rejected_before_load) {
    auto startFunction = moduleVector();
    // Section 8 names function index 1 as the start function. Insert it before
    // the original code section at byte 53 so section ordering stays valid.
    insertBytes(startFunction, 53, {0x08, 0x01, 0x01});
    zassert_equal(wasm_mvp_runtime::start(startFunction.data(), startFunction.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_memory_and_table_sections_are_rejected) {
    auto memory = moduleVector();
    // One memory with minimum one 64 KiB page, inserted before export section.
    insertBytes(memory, 38, {0x05, 0x03, 0x01, 0x00, 0x01});
    zassert_equal(wasm_mvp_runtime::start(memory.data(), memory.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);

    auto table = moduleVector();
    // One funcref table with minimum one entry, also before export section.
    insertBytes(table, 38, {0x04, 0x04, 0x01, 0x70, 0x00, 0x01});
    zassert_equal(wasm_mvp_runtime::start(table.data(), table.size(), deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_stateful_profile_requires_one_fixed_32k_page) {
    std::copy(std::begin(kFluidV3Module), std::end(kFluidV3Module), sMutableFluidModule.begin());
    const size_t memory = sectionPayloadOffset(sMutableFluidModule, 5);
    zassert_true(memory + 4 < sMutableFluidModule.size(), "fixture memory section missing");
    zassert_equal(sMutableFluidModule[memory], 0x01, "fixture memory count changed");
    zassert_equal(sMutableFluidModule[memory + 1], 0x09, "fixture memory flags changed");
    zassert_equal(sMutableFluidModule[memory + 4], 0x0f, "fixture custom page size changed");
    sMutableFluidModule[memory + 4] = 0x10;
    zassert_equal(wasm_mvp_runtime::startV2(sMutableFluidModule.data(), sMutableFluidModule.size(),
                                            deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);

    sMutableFluidModule[memory + 4] = 0x0f;
    sMutableFluidModule[memory + 3] = 0x02;
    zassert_equal(wasm_mvp_runtime::startV2(sMutableFluidModule.data(), sMutableFluidModule.size(),
                                            deadline()),
                  wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_excessive_locals_are_rejected_after_full_compile) {
    auto excessiveLocals = moduleVector();
    // Replace the zero local-group count with one group of 33 i32 locals.
    excessiveLocals[54] = 0x20;
    excessiveLocals[56] = 0x1e;
    excessiveLocals[57] = 0x01;
    insertBytes(excessiveLocals, 58, {0x21, 0x7f});
    zassert_equal(
        wasm_mvp_runtime::start(excessiveLocals.data(), excessiveLocals.size(), deadline()),
        wasm_mvp_runtime::Result::InvalidModule);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_guest_trap_discards_output_then_good_module_recovers) {
    auto trap = moduleCopy();
    // Keep the original 28-byte function body valid, but replace its first
    // instruction with unreachable and pad the remainder with nops.
    trap[58] = 0x00;
    for (size_t i = 59; i < 84; ++i) {
        trap[i] = 0x01;
    }
    trap[84] = 0x0b;

    zassert_equal(wasm_mvp_runtime::start(trap.data(), trap.size(), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    wasm_mvp_runtime::TickOutput output{0xdeadbeef, 0};
    zassert_equal(wasm_mvp_runtime::tick(0, deadline(), output), wasm_mvp_runtime::Result::Trap);
    zassert_equal(output.color, 0xdeadbeef, "a trapped generation must not commit partial output");
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_infinite_loop_is_aborted_then_good_module_recovers) {
    auto infiniteLoop = infiniteLoopModule();

    zassert_equal(wasm_mvp_runtime::start(infiniteLoop.data(), infiniteLoop.size(), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    wasm_mvp_runtime::TickOutput output{0xdeadbeef, 0};
    const auto result = wasm_mvp_runtime::tick(0, deadline(), output);
    zassert_true(result == wasm_mvp_runtime::Result::CpuBudgetExceeded ||
                     result == wasm_mvp_runtime::Result::WallBackstopExceeded,
                 "infinite guest returned unexpected result %u", static_cast<unsigned int>(result));
    zassert_equal(output.color, 0xdeadbeef, "an aborted generation must not commit partial output");
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_concurrent_stop_discards_in_flight_output_then_recovers) {
    auto infiniteLoop = infiniteLoopModule();
    zassert_equal(wasm_mvp_runtime::start(infiniteLoop.data(), infiniteLoop.size(), deadline()),
                  wasm_mvp_runtime::Result::Completed);

    ConcurrentTickState state;
    k_tid_t tid = k_thread_create(&sConcurrentTickThread, sConcurrentTickStack,
                                  K_THREAD_STACK_SIZEOF(sConcurrentTickStack), concurrentTickEntry,
                                  &state, nullptr, nullptr, 4, 0, K_NO_WAIT);
    zassert_not_null(tid);
    zassert_true(wasm_mvp_runtime::waitForRequestStartForTest(K_SECONDS(1)));

    wasm_mvp_runtime::stop();
    zassert_equal(k_thread_join(tid, K_SECONDS(1)), 0);
    zassert_true(state.result == wasm_mvp_runtime::Result::CpuBudgetExceeded ||
                     state.result == wasm_mvp_runtime::Result::WallBackstopExceeded,
                 "in-flight guest returned unexpected result %u",
                 static_cast<unsigned int>(state.result));
    zassert_equal(state.output.color, 0xdeadbeef,
                  "concurrent stop must not expose an aborted generation's output");
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_mpu_fault_kills_only_sandbox_then_good_module_recovers) {
    zassert_equal(wasm_mvp_runtime::start(kWasmMvpModule, sizeof(kWasmMvpModule), deadline()),
                  wasm_mvp_runtime::Result::Completed);
    zassert_equal(wasm_mvp_runtime::triggerMemoryFaultForTest(deadline()),
                  wasm_mvp_runtime::Result::SandboxDied);
    expectGoodActivationAndTick(0, kExpectedCyan);
}

ZTEST(wasm_mvp_runtime, test_one_thousand_bulk_reset_recreate_cycles_do_not_drift) {
    size_t firstHighWater = 0;
    for (size_t i = 0; i < 1000; ++i) {
        zassert_equal(wasm_mvp_runtime::start(kWasmMvpModule, sizeof(kWasmMvpModule), deadline()),
                      wasm_mvp_runtime::Result::Completed, "activation %zu failed", i);
        wasm_mvp_runtime::TickOutput output;
        zassert_equal(wasm_mvp_runtime::tick(static_cast<uint32_t>(i), deadline(), output),
                      wasm_mvp_runtime::Result::Completed, "tick %zu failed", i);
        if (i == 0) {
            firstHighWater = output.arenaHighWater;
        }
        zassert_equal(output.arenaHighWater, firstHighWater, "fixed-arena use drifted at cycle %zu",
                      i);
        wasm_mvp_runtime::stop();
    }
}
