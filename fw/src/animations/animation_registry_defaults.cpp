#include <animations/animation_activator.h>
#include <animations/animation_active_state_observer.h>
#include <animations/animation_is_active_binding.h>
#include <animations/animation_registry.h>
#include <animations/animation_shuffle_include_binding.h>
#include <animations/color_mode_source.h>
#include <animations/my_eyes_animation.h>
#include <animations/null_animation.h>
#include <animations/rainbow_animation.h>
#include <animations/text_animation.h>
#include <animations/zigzag_animation.h>
#include <pattern_controller.h>

#if defined(CONFIG_ANIMATION_BEAT)
#include <animations/beat_animation.h>
#endif

#if defined(CONFIG_ANIMATION_FFT_BARS)
#include <animations/fft_bars_animation.h>
#endif

#if defined(CONFIG_ANIMATION_GLIM_PLAYER)
#include <animations/glim_player_animation.h>
#endif

#if defined(CONFIG_ANIMATION_MATRIX_CODE)
#include <animations/matrix_code_animation.h>
#endif

#if defined(CONFIG_ANIMATION_TILT)
#include <animations/tilt_animation.h>
#endif

#if defined(CONFIG_ANIMATION_PULSE)
#include <animations/pulse_animation.h>
#endif

#if defined(CONFIG_APP_WASM3_EMBEDDED_DEMO)
#include <animations/wasm_mvp_animation.h>
#endif

#if defined(CONFIG_APP_EXTENSION_HOST)
#include <extensions/extension_host.h>
#endif

namespace {
class RegistryActiveStateObserver : public AnimationActiveStateObserver {
   public:
    void onActiveStateChanged(Animation id, bool active) override {
        animation_registry_set_is_active(id, active);
    }
};

class PatternControllerActivator : public AnimationActivator {
   public:
    void changeToAnimation(Animation id) override { pattern_controller_change_to_animation(id); }

    void deactivateAnimation(Animation id) override {
        if (pattern_controller_get_current_animation() == id) {
            pattern_controller_change_to_animation(Animation::None);
        }
    }
};

static RegistryActiveStateObserver sRegistryObserver;
static PatternControllerActivator sActivator;

using TextAnimationIsActive = AnimationIsActiveBinding<Animation::Text>;

#if defined(CONFIG_ANIMATION_ZIGZAG)
using ZigZagAnimationIsActive = AnimationIsActiveBinding<Animation::ZigZag>;
#endif

#if defined(CONFIG_ANIMATION_RAINBOW)
using RainbowAnimationIsActive = AnimationIsActiveBinding<Animation::Rainbow>;
#endif

#if defined(CONFIG_ANIMATION_MY_EYES)
using MyEyesAnimationIsActive = AnimationIsActiveBinding<Animation::MyEyes>;
#endif

#if defined(CONFIG_ANIMATION_BEAT)
using BeatAnimationIsActive = AnimationIsActiveBinding<Animation::Beat>;
#endif

#if defined(CONFIG_ANIMATION_FFT_BARS)
using FftBarsAnimationIsActive = AnimationIsActiveBinding<Animation::FftBars>;
#endif

#if defined(CONFIG_ANIMATION_GLIM_PLAYER)
using GlimPlayerAnimationIsActive = AnimationIsActiveBinding<Animation::GlimPlayer>;
#endif

#if defined(CONFIG_ANIMATION_MATRIX_CODE)
using MatrixCodeAnimationIsActive = AnimationIsActiveBinding<Animation::MatrixCode>;
#endif

#if defined(CONFIG_ANIMATION_TILT)
using TiltAnimationIsActive = AnimationIsActiveBinding<Animation::Tilt>;
#endif

#if defined(CONFIG_ANIMATION_PULSE)
using PulseAnimationIsActive = AnimationIsActiveBinding<Animation::Pulse>;
#endif

#if defined(CONFIG_APP_WASM3_EMBEDDED_DEMO)
using WasmMvpAnimationIsActive = AnimationIsActiveBinding<Animation::WasmMvp>;
#endif

BaseAnimation* null_animation_factory() {
    return NullAnimation::getInstance();
}

BaseAnimation* text_animation_factory() {
    return TextAnimation::getInstance();
}

#if defined(CONFIG_ANIMATION_ZIGZAG)
BaseAnimation* zigzag_animation_factory() {
    return ZigZagAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_RAINBOW)
BaseAnimation* rainbow_animation_factory() {
    return RainbowAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_MY_EYES)
BaseAnimation* my_eyes_animation_factory() {
    return MyEyesAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_BEAT)
BaseAnimation* beat_animation_factory() {
    return BeatAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_FFT_BARS)
BaseAnimation* fft_bars_animation_factory() {
    return FftBarsAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_GLIM_PLAYER)
BaseAnimation* glim_player_animation_factory() {
    return GlimPlayerAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_MATRIX_CODE)
BaseAnimation* matrix_code_animation_factory() {
    return MatrixCodeAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_TILT)
BaseAnimation* tilt_animation_factory() {
    return TiltAnimation::getInstance();
}
#endif

#if defined(CONFIG_ANIMATION_PULSE)
BaseAnimation* pulse_animation_factory() {
    return PulseAnimation::getInstance();
}
#endif

#if defined(CONFIG_APP_WASM3_EMBEDDED_DEMO)
BaseAnimation* wasm_mvp_animation_factory() {
    return WasmMvpAnimation::getInstance();
}
#endif
}  // namespace

int animation_registry_register_defaults() {
    BaseAnimation::registerActiveStateObserver(&sRegistryObserver);
    AnimationIsActiveBinding<Animation::Text>::registerActivator(&sActivator);
#if defined(CONFIG_ANIMATION_ZIGZAG)
    AnimationIsActiveBinding<Animation::ZigZag>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_RAINBOW)
    AnimationIsActiveBinding<Animation::Rainbow>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_MY_EYES)
    AnimationIsActiveBinding<Animation::MyEyes>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_BEAT)
    AnimationIsActiveBinding<Animation::Beat>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_FFT_BARS)
    AnimationIsActiveBinding<Animation::FftBars>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_GLIM_PLAYER)
    AnimationIsActiveBinding<Animation::GlimPlayer>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_MATRIX_CODE)
    AnimationIsActiveBinding<Animation::MatrixCode>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_TILT)
    AnimationIsActiveBinding<Animation::Tilt>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_ANIMATION_PULSE)
    AnimationIsActiveBinding<Animation::Pulse>::registerActivator(&sActivator);
#endif
#if defined(CONFIG_APP_WASM3_EMBEDDED_DEMO)
    AnimationIsActiveBinding<Animation::WasmMvp>::registerActivator(&sActivator);
#endif

    animation_registry_reset();

    int ret = animation_registry_register(Animation::None, null_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register(Animation::Text, text_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::Text,
                                                TextAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::Text, AnimationShuffleIncludeBinding<Animation::Text>::included);
    if (ret) {
        return ret;
    }

    text_animation_bind_default_dependencies();

#if defined(CONFIG_ANIMATION_ZIGZAG)
    ret = animation_registry_register(Animation::ZigZag, zigzag_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::ZigZag,
                                                ZigZagAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::ZigZag, AnimationShuffleIncludeBinding<Animation::ZigZag>::included);
    if (ret) {
        return ret;
    }

    zigzag_animation_bind_default_dependencies();
#endif

#if defined(CONFIG_ANIMATION_RAINBOW)
    ret = animation_registry_register(Animation::Rainbow, rainbow_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::Rainbow,
                                                RainbowAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::Rainbow, AnimationShuffleIncludeBinding<Animation::Rainbow>::included);
    if (ret) {
        return ret;
    }

    rainbow_animation_bind_default_dependencies();
#endif

#if defined(CONFIG_ANIMATION_MY_EYES)
    ret = animation_registry_register(Animation::MyEyes, my_eyes_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::MyEyes,
                                                MyEyesAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::MyEyes, AnimationShuffleIncludeBinding<Animation::MyEyes>::included);
    if (ret) {
        return ret;
    }

    my_eyes_animation_bind_default_dependencies();
#endif

#if defined(CONFIG_ANIMATION_BEAT)
    ret = animation_registry_register(Animation::Beat, beat_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::Beat,
                                                BeatAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::Beat, AnimationShuffleIncludeBinding<Animation::Beat>::included);
    if (ret) {
        return ret;
    }

    beat_animation_bind_default_sound_dependencies();
    beat_animation_bind_default_bt_dependencies();
#endif

#if defined(CONFIG_ANIMATION_FFT_BARS)
    ret = animation_registry_register(Animation::FftBars, fft_bars_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::FftBars,
                                                FftBarsAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::FftBars, AnimationShuffleIncludeBinding<Animation::FftBars>::included);
    if (ret) {
        return ret;
    }

    fft_bars_animation_bind_default_sound_dependencies();
    fft_bars_animation_bind_default_bt_dependencies();
#endif

#if defined(CONFIG_ANIMATION_GLIM_PLAYER)
    ret = animation_registry_register(Animation::GlimPlayer, glim_player_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::GlimPlayer,
                                                GlimPlayerAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::GlimPlayer, AnimationShuffleIncludeBinding<Animation::GlimPlayer>::included);
    if (ret) {
        return ret;
    }

    glim_player_animation_bind_default_button_dependencies();
    glim_player_animation_bind_default_bt_dependencies();
#endif

#if defined(CONFIG_ANIMATION_MATRIX_CODE)
    ret = animation_registry_register(Animation::MatrixCode, matrix_code_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::MatrixCode,
                                                MatrixCodeAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::MatrixCode, AnimationShuffleIncludeBinding<Animation::MatrixCode>::included);
    if (ret) {
        return ret;
    }

    matrix_code_animation_bind_default_dependencies();
#endif

#if defined(CONFIG_ANIMATION_TILT)
    ret = animation_registry_register(Animation::Tilt, tilt_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::Tilt,
                                                TiltAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::Tilt, AnimationShuffleIncludeBinding<Animation::Tilt>::included);
    if (ret) {
        return ret;
    }

    tilt_animation_bind_default_imu_dependencies();
    tilt_animation_bind_default_bt_dependencies();
#endif

#if defined(CONFIG_ANIMATION_PULSE)
    ret = animation_registry_register(Animation::Pulse, pulse_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::Pulse,
                                                PulseAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::Pulse, AnimationShuffleIncludeBinding<Animation::Pulse>::included);
    if (ret) {
        return ret;
    }

    pulse_animation_bind_default_dependencies();
#if defined(CONFIG_AUDIO)
    // Feeds the beat-sync brightness envelope (issue #148). Never bound on audio-less
    // builds, where the toggle degrades to constant full brightness rather than a dark
    // panel — see PulseAnimation::setBeatSource.
    pulse_animation_bind_default_sound_dependencies();
#endif
#endif

#if defined(CONFIG_APP_WASM3_EMBEDDED_DEMO)
    ret = animation_registry_register(Animation::WasmMvp, wasm_mvp_animation_factory);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_is_active(Animation::WasmMvp,
                                                WasmMvpAnimationIsActive::setLocalActiveState);
    if (ret) {
        return ret;
    }

    ret = animation_registry_register_shuffle_include(
        Animation::WasmMvp, AnimationShuffleIncludeBinding<Animation::WasmMvp>::included);
    if (ret) {
        return ret;
    }
#if defined(CONFIG_AUDIO)
    wasm_mvp_animation_bind_default_sound_dependencies();
#endif
#if defined(CONFIG_IMU)
    wasm_mvp_animation_bind_default_imu_dependencies();
#endif
#endif

#if defined(CONFIG_APP_EXTENSION_HOST) && defined(CONFIG_IMU)
    // Give sandboxed extensions the shared IMU snapshot source (rgbx_inputs
    // accel/gyro read as zeros when this isn't wired, e.g. IMU-less builds).
    extension_host_bind_default_imu_dependencies();
#endif

#if defined(CONFIG_APP_EXTENSION_HOST) && defined(CONFIG_AUDIO)
    // Same for the audio analysis source (band energies / beats / display
    // buckets in rgbx_inputs; zeros on audio-less builds). NOTE: the adapter
    // lives in audio_animations_sound.cpp, which is only compiled when a
    // built-in audio animation is enabled OR the extension host is on — see
    // fw/CMakeLists.txt.
    extension_host_bind_default_sound_dependencies();
#endif

#if defined(CONFIG_APP_EXTENSION_HOST)
    // And the always-registered button source (buttons_pressed bitmask).
    extension_host_bind_default_button_dependencies();
#endif

#if defined(CONFIG_AUDIO)
    // Beat feed for the RandomOnBeat color mode (issue #259) — every color
    // characteristic's ColorModeSource resolver, built-in or extension, shares
    // this default. When audio is disabled the bind never runs and RandomOnBeat
    // degrades to RandomOnActivate (see color_mode_source.h).
    color_mode_bind_default_beat_source();
#endif

    return 0;
}
