#include <animations/wasm_mvp_animation.h>
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
#if defined(CONFIG_APP_WASM3_INPUT_DEBUG_PROTOTYPE)
#include <animations/input_debug_v2_module.h>
#elif defined(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
#include <animations/fluid_v3_module.h>
#else
#include <animations/plasma_v2_module.h>
#endif
#else
#include <animations/wasm_mvp_module.h>
#endif
#include <animations/animation_audio_source.h>
#include <animations/animation_imu_source.h>
#include <animations/proto0_imu_calibration.h>
#include <extensions/wasm_mvp_runtime.h>
#include <zephyr/logging/log.h>

#include <algorithm>
#include <cmath>

LOG_MODULE_REGISTER(wasm_mvp_animation, LOG_LEVEL_INF);

namespace {
uint32_t toQ16(float value) {
    if (!std::isfinite(value) || value <= 0.0f) {
        return 0;
    }
    if (value >= 1.0f) {
        return 65535;
    }
    return static_cast<uint32_t>(value * 65535.0f + 0.5f);
}

int32_t toMilli(float value) {
    if (!std::isfinite(value)) {
        return 0;
    }
    return static_cast<int32_t>(std::clamp(value, -20000.0f, 20000.0f) * 1000.0f);
}
}  // namespace

void WasmMvpAnimation::setAudioSource(AnimationAudioSource* source) {
    audioSource_ = source;
}

void WasmMvpAnimation::setImuSource(AnimationImuSource* source) {
    imuSource_ = source;
}

void WasmMvpAnimation::init() {
    elapsedMs_ = 0;
    metricsReported_ = false;
    cadenceReported_ = false;
    cadenceTickCount_ = 0;
    cadenceFrameCount_ = 0;
    cadencePeakCpuUs_ = 0;
    cadenceStartMs_ = 0;
}

void WasmMvpAnimation::setActive(bool active) {
    BaseAnimationTemplate::setActive(active);
    if (!active) {
        wasm_mvp_runtime::stop();
        activationPending_ = false;
        ready_ = false;
        metricsReported_ = false;
        cadenceReported_ = false;
        return;
    }

    elapsedMs_ = 0;
    activationPending_ = true;
    ready_ = false;
    metricsReported_ = false;
    cadenceReported_ = false;
    cadenceTickCount_ = 0;
    cadenceFrameCount_ = 0;
    cadencePeakCpuUs_ = 0;
    cadenceStartMs_ = 0;
}

void WasmMvpAnimation::fill(AnimationRenderer& renderer, uint32_t color) {
    const uint8_t red = static_cast<uint8_t>((color >> 16) & 0xffu);
    const uint8_t green = static_cast<uint8_t>((color >> 8) & 0xffu);
    const uint8_t blue = static_cast<uint8_t>(color & 0xffu);

    for (size_t x = 0; x < renderer.displayWidth(); ++x) {
        for (size_t y = 0; y < renderer.displayHeight(); ++y) {
            renderer.setPixel(x, y, red, green, blue);
        }
    }
}

void WasmMvpAnimation::tick(AnimationRenderer& renderer, size_t timeSinceLastTickMs) {
    // One wall deadline covers a lazy sandbox admission plus its first guest
    // call. Two independent deadlines would double the advertised backstop.
    const k_timepoint_t deadline =
        sys_timepoint_calc(K_MSEC(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS));

    if (activationPending_) {
        activationPending_ = false;
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
#if defined(CONFIG_APP_WASM3_INPUT_DEBUG_PROTOTYPE)
        const auto result =
            wasm_mvp_runtime::startV2(kInputDebugV2Module, sizeof(kInputDebugV2Module), deadline);
#elif defined(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
        const auto result =
            wasm_mvp_runtime::startV2(kFluidV3Module, sizeof(kFluidV3Module), deadline);
#else
        const auto result =
            wasm_mvp_runtime::startV2(kPlasmaV2Module, sizeof(kPlasmaV2Module), deadline);
#endif
#else
        const auto result =
            wasm_mvp_runtime::start(kWasmMvpModule, sizeof(kWasmMvpModule), deadline);
#endif
        ready_ = result == wasm_mvp_runtime::Result::Completed;
        if (!ready_) {
            LOG_ERR("Wasm3 sandbox activation failed: %s", wasm_mvp_runtime::describe(result));
        }
    }

    if (!ready_) {
        fill(renderer, 0);
        return;
    }
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    if (renderer.displayWidth() != wasm_mvp_runtime::kV2Width ||
        renderer.displayHeight() != wasm_mvp_runtime::kV2Height) {
        LOG_ERR("RGBX v2 display geometry mismatch: %zu by %zu", renderer.displayWidth(),
                renderer.displayHeight());
        ready_ = false;
        fill(renderer, 0);
        return;
    }

    wasm_mvp_runtime::V2TickInputs inputs;
#if defined(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
    inputs.params[0] = 200;
    inputs.params[1] = 0x003aa3ff;
    inputs.params[2] = 0x00a8eaff;
    /* The guest retains storage and bounded execution support for 500
     * particles. The coarse 20 by 6 field makes 128 particles dense enough to
     * read as fluid while leaving enough interpreter time for live frames. */
    inputs.params[3] = 128;
    inputs.params[4] = 700;
    /* Keep motion from audio subordinate to gravity in the default profile.
     * Color remains fully audio-reactive, and extensions can opt into a
     * stronger physical response through the beat multiplier. */
    inputs.params[5] = 150;
    inputs.params[6] = 0;
    /* Advance guest physics faster than wall time without increasing work per
     * render tick. This keeps the coarse pure-guest solver responsive even
     * when the controller cannot sustain its nominal 90 Hz cadence. */
    inputs.params[7] = 1500;
#else
    inputs.params[0] = 50;
    inputs.params[1] = 0x00ff40ff;
    inputs.params[2] = 0;
    inputs.params[3] = 0;
#endif
    if (imuSource_ != nullptr) {
        imuSource_->update();
        const auto calibrated = proto0_imu_calibration::fromSensorAxes(
            toMilli(imuSource_->getAccelX()), toMilli(imuSource_->getAccelY()),
            toMilli(imuSource_->getAccelZ()), toMilli(imuSource_->getGyroX()),
            toMilli(imuSource_->getGyroY()), toMilli(imuSource_->getGyroZ()));
        inputs.accelMilli = calibrated.accelMilli;
        inputs.gyroMilli = calibrated.gyroMilli;
    }
    if (audioSource_ != nullptr) {
        audioSource_->update();
        const size_t bands = std::min(audioSource_->numBands(), inputs.audioBandQ16.size());
        for (size_t band = 0; band < bands; ++band) {
            inputs.audioBandQ16[band] = toQ16(audioSource_->getBandEnergy(band));
            if (audioSource_->isBeat(band)) {
                inputs.audioBeatMask |= 1u << band;
            }
        }
        const size_t buckets =
            std::min(audioSource_->numDisplayBuckets(), inputs.audioDisplayQ16.size());
        for (size_t bucket = 0; bucket < buckets; ++bucket) {
            inputs.audioDisplayQ16[bucket] = toQ16(audioSource_->getDisplayBucketEnergy(bucket));
        }
    }
    wasm_mvp_runtime::V2TickOutput output;
    const auto result = wasm_mvp_runtime::tickV2(static_cast<uint32_t>(timeSinceLastTickMs), inputs,
                                                 deadline, output);
    if (result != wasm_mvp_runtime::Result::Completed) {
        LOG_ERR("Wasm3 v2 tick failed: %s", wasm_mvp_runtime::describe(result));
        ready_ = false;
        fill(renderer, 0);
        return;
    }

    if (!metricsReported_) {
        metricsReported_ = true;
        LOG_INF("Wasm v2 first tick: cpu %u us, wall %u us", output.cpuTimeUs, output.wallTimeUs);
    }

    if (!cadenceReported_) {
        if (cadenceTickCount_ == 0) {
            cadenceStartMs_ = k_uptime_get();
        }
        ++cadenceTickCount_;
        cadencePeakCpuUs_ = std::max(cadencePeakCpuUs_, output.cpuTimeUs);
        if (output.frameCommitted) {
            ++cadenceFrameCount_;
        }
        /* A one-shot activation metric gives hardware evidence without adding
         * a permanent steady-state log. Eight frames is long enough to cover
         * multiple full Fluid cycles but quick enough for bring-up. */
        if (cadenceFrameCount_ >= 8u) {
            cadenceReported_ = true;
            const int64_t elapsed = std::max<int64_t>(1, k_uptime_get() - cadenceStartMs_);
            LOG_INF("Wasm v2 cadence: %u frames in %lld ms across %u ticks, peak cpu %u us",
                    cadenceFrameCount_, elapsed, cadenceTickCount_, cadencePeakCpuUs_);
        }
    }

    for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
        for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
            const uint32_t color = output.pixels[y * wasm_mvp_runtime::kV2Width + x];
            renderer.setPixel(x, y, static_cast<uint8_t>((color >> 16) & 0xffu),
                              static_cast<uint8_t>((color >> 8) & 0xffu),
                              static_cast<uint8_t>(color & 0xffu));
        }
    }
#else
    elapsedMs_ += static_cast<uint32_t>(timeSinceLastTickMs);
    wasm_mvp_runtime::TickOutput output;
    const auto result = wasm_mvp_runtime::tick(elapsedMs_, deadline, output);
    if (result != wasm_mvp_runtime::Result::Completed) {
        LOG_ERR("Wasm3 sandbox tick failed: %s", wasm_mvp_runtime::describe(result));
        ready_ = false;
        fill(renderer, 0);
        return;
    }
    fill(renderer, output.color);
#endif
}
