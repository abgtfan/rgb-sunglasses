#pragma once

#include <animations/animation.h>

#include <cstddef>
#include <cstdint>

class AnimationAudioSource;
class AnimationImuSource;

class WasmMvpAnimation : public BaseAnimationTemplate<WasmMvpAnimation, Animation::WasmMvp> {
   public:
    void init() override;
    void setActive(bool active) override;
    void tick(AnimationRenderer& renderer, size_t timeSinceLastTickMs) override;
    void setAudioSource(AnimationAudioSource* source);
    void setImuSource(AnimationImuSource* source);

   private:
    void fill(AnimationRenderer& renderer, uint32_t color);

    uint32_t elapsedMs_ = 0;
    bool activationPending_ = false;
    bool ready_ = false;
    bool metricsReported_ = false;
    bool cadenceReported_ = false;
    uint32_t cadenceTickCount_ = 0;
    uint32_t cadenceFrameCount_ = 0;
    uint32_t cadencePeakCpuUs_ = 0;
    int64_t cadenceStartMs_ = 0;
    AnimationAudioSource* audioSource_ = nullptr;
    AnimationImuSource* imuSource_ = nullptr;
};

void wasm_mvp_animation_bind_default_sound_dependencies();
void wasm_mvp_animation_bind_default_imu_dependencies();
