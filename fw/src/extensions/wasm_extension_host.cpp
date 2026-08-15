/*
 * Production RGBX package host for the Wasm3 runtime.
 *
 * Boot discovery reads each bounded .rgbx file into one immutable staging
 * owner, verifies its SHA-256 envelope and manifest policy, fully admits the
 * contained module in the K_USER Wasm3 sandbox, copies metadata out, then
 * releases both staging and runtime state. Only the selected extension is
 * loaded at steady state. Replacing a package on disk therefore needs a
 * restart to rescan metadata, but never a firmware rebuild or flash.
 */

#include <animations/animation_registry.h>
#include <animations/proto0_imu_calibration.h>
#include <extensions/extension_animation_proxy.h>
#include <extensions/extension_bt.h>
#include <extensions/extension_host.h>
#include <extensions/extension_param_persistence.h>
#include <extensions/extension_registry.h>
#include <extensions/rgbx_package_psa.h>
#include <extensions/rgbx_staged_package.h>
#include <extensions/wasm_mvp_runtime.h>
#include <led_controller.h>
#include <pattern_controller.h>
#include <psa/crypto.h>
#include <settings/persistent_value_registry.h>
#include <settings/persistent_value_store.h>
#include <strings.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

LOG_MODULE_REGISTER(wasm_ext_host, LOG_LEVEL_INF);

namespace extension_host {
namespace {

constexpr size_t kNumButtons = 5;
constexpr uint32_t kFirmwareAbi = 1;
constexpr uint32_t kBudgetClassRealtime = 0;
constexpr uint32_t kStatefulGuestMemoryBytes = 32u * 1024u;

struct Slot {
    bool loaded = false;
    bool faulted = false;
    bool retired = false;
    bool shuffleInclude = true;
    bool metricsReported = false;
    size_t fileIndex = 0;
    char extensionId[rgbx_package::kMaxExtensionIdLen + 1] = {};
    rgbx_package::SemanticVersion version = {};
    uint8_t packageDigest[rgbx_package::kDigestSize] = {};
    uint32_t capabilities = 0;
    extension_manifest::Metadata meta = {};
    uint32_t paramValues[RGBX_MAX_PARAMS] = {};
    char stringValues[RGBX_MAX_STRING_PARAMS][RGBX_PARAM_STRING_MAX] = {};
    char settingsKey[extension_param_persistence::kKeyMaxLen] = {};
    char shuffleKey[extension_param_persistence::kShuffleKeyMaxLen] = {};
    bool persistRegistered = false;
    bool shufflePersistRegistered = false;
    PersistentValueRegistryEntry persistEntry = {};
    PersistentValueRegistryEntry shufflePersistEntry = {};
    persistent_value_store::PersistentValuePurge persistPurge = {};
    persistent_value_store::PersistentValuePurge shufflePurge = {};
    bool goodMoment = true;
};

Slot sSlots[kMaxExtensions];
size_t sSlotCount = 0;
int sActiveSlot = -1;
int sPendingLoadSlot = -1;
bool sRuntimeReady = false;
rgbx_package::StagedPackage sStagedPackage;
AnimationImuSource* sImuSource = nullptr;
AnimationAudioSource* sAudioSource = nullptr;
AnimationButtonSource* sButtonSource = nullptr;

K_MUTEX_DEFINE(sHostLock);

struct HostLockGuard {
    HostLockGuard() { k_mutex_lock(&sHostLock, K_FOREVER); }
    ~HostLockGuard() { k_mutex_unlock(&sHostLock); }
};

struct FileReader {
    fs_file_t file;
};

rgbx_package::ReadStatus readPackageChunk(void* context, uint8_t* destination, size_t capacity,
                                          size_t& bytesRead) {
    auto* reader = static_cast<FileReader*>(context);
    const ssize_t result = fs_read(&reader->file, destination, capacity);
    if (result < 0) {
        bytesRead = 0;
        return rgbx_package::ReadStatus::Error;
    }
    bytesRead = static_cast<size_t>(result);
    return result == 0 ? rgbx_package::ReadStatus::End : rgbx_package::ReadStatus::Data;
}

rgbx_package::Policy packagePolicy() {
    const LedConfig* config = get_current_led_config();
    return {
        .rgbxAbi = RGBX_ABI_VERSION,
        .firmwareAbi = kFirmwareAbi,
        .width = static_cast<uint32_t>(config->displayWidth),
        .height = static_cast<uint32_t>(config->displayHeight),
        .allowedCapabilities = rgbx_package::kKnownCapabilities,
        .maxMemoryBytes = kStatefulGuestMemoryBytes,
        .maxBudgetClass = kBudgetClassRealtime,
        .maxWasmBytes = CONFIG_APP_WASM3_MVP_MODULE_MAX_SIZE,
    };
}

bool stageFile(size_t fileIndex) {
    char path[64];
    if (!extension_registry::full_path(fileIndex, path, sizeof(path))) {
        return false;
    }

    FileReader reader;
    fs_file_t_init(&reader.file);
    const int openResult = fs_open(&reader.file, path, FS_O_READ);
    if (openResult < 0) {
        LOG_ERR("failed to open RGBX package %s: %d", path, openResult);
        return false;
    }

    sStagedPackage.reset();
    const auto outcome = sStagedPackage.load(readPackageChunk, &reader, packagePolicy(),
                                             rgbx_package::verifySha256Psa, nullptr);
    const int closeResult = fs_close(&reader.file);
    if (closeResult < 0) {
        LOG_ERR("failed to close RGBX package %s: %d", path, closeResult);
        sStagedPackage.reset();
        return false;
    }
    if (!outcome.ok()) {
        if (outcome.packageChecked) {
            LOG_ERR("RGBX package %s rejected: %s", path,
                    rgbx_package::describe(outcome.packageResult));
        } else {
            LOG_ERR("RGBX package %s staging failed: %s", path,
                    rgbx_package::describe(outcome.result));
        }
        sStagedPackage.reset();
        return false;
    }
    return true;
}

bool convertMetadata(const rgbx_package::Metadata& source, extension_manifest::Metadata& target) {
    target = {};
    std::strncpy(target.displayName, source.displayName, sizeof(target.displayName) - 1);
    target.width = source.width;
    target.height = source.height;
    target.paramCount = source.paramCount;

    size_t stringSlot = 0;
    for (size_t index = 0; index < source.paramCount; ++index) {
        const auto& input = source.params[index];
        auto& output = target.params[index];
        std::strncpy(output.name, input.name, sizeof(output.name) - 1);
        output.type = static_cast<rgbx_param_type>(input.type);
        output.defaultValue = input.scalarDefault;
        output.stringSlot = extension_manifest::kNoStringSlot;
        if (input.type == rgbx_package::ParamType::String) {
            if (stringSlot >= RGBX_MAX_STRING_PARAMS) {
                return false;
            }
            output.stringSlot = static_cast<uint8_t>(stringSlot);
            std::strncpy(target.stringDefaults[stringSlot], input.stringDefault,
                         RGBX_PARAM_STRING_MAX - 1);
            ++stringSlot;
        }
    }
    target.stringParamCount = stringSlot;
    return true;
}

void resetParamsToDefaults(Slot& slot) {
    std::memset(slot.paramValues, 0, sizeof(slot.paramValues));
    std::memset(slot.stringValues, 0, sizeof(slot.stringValues));
    for (size_t index = 0; index < slot.meta.paramCount; ++index) {
        slot.paramValues[index] = slot.meta.params[index].defaultValue;
    }
    std::memcpy(slot.stringValues, slot.meta.stringDefaults, sizeof(slot.stringValues));
}

void stopRuntime() {
    wasm_mvp_runtime::stop();
    sRuntimeReady = false;
    sStagedPackage.reset();
}

void deactivateRuntime() {
    stopRuntime();
    sActiveSlot = -1;
    sPendingLoadSlot = -1;
}

bool metadataMatches(const Slot& slot, const rgbx_package::PackageView& package) {
    const auto& metadata = package.metadata;
    const uint8_t* digest = package.wasm + package.wasmSize;
    return std::strcmp(slot.extensionId, metadata.extensionId) == 0 &&
           slot.version.major == metadata.version.major &&
           slot.version.minor == metadata.version.minor &&
           slot.version.patch == metadata.version.patch &&
           std::memcmp(slot.packageDigest, digest, rgbx_package::kDigestSize) == 0;
}

bool scanSlot(size_t fileIndex, size_t slotIndex) {
    if (!stageFile(fileIndex)) {
        return false;
    }
    const rgbx_package::PackageView* package = sStagedPackage.package();
    if (package == nullptr) {
        return false;
    }
    if (package->metadata.paramCount > kMaxRuntimeParams) {
        LOG_ERR("RGBX package %s has %zu params; runtime limit is %zu",
                extension_registry::name(fileIndex), package->metadata.paramCount,
                kMaxRuntimeParams);
        sStagedPackage.reset();
        return false;
    }

    Slot& slot = sSlots[slotIndex];
    if (!convertMetadata(package->metadata, slot.meta)) {
        LOG_ERR("RGBX package %s metadata conversion failed", extension_registry::name(fileIndex));
        sStagedPackage.reset();
        return false;
    }

    const k_timepoint_t deadline =
        sys_timepoint_calc(K_MSEC(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS));
    const auto admission = wasm_mvp_runtime::startV2(package->wasm, package->wasmSize, deadline);
    if (admission != wasm_mvp_runtime::Result::Completed) {
        LOG_ERR("RGBX package %s runtime admission failed: %s", extension_registry::name(fileIndex),
                wasm_mvp_runtime::describe(admission));
        stopRuntime();
        return false;
    }
    wasm_mvp_runtime::stop();

    const size_t wasmSize = package->wasmSize;
    slot.fileIndex = fileIndex;
    std::strncpy(slot.extensionId, package->metadata.extensionId, sizeof(slot.extensionId) - 1);
    slot.version = package->metadata.version;
    std::memcpy(slot.packageDigest, package->wasm + package->wasmSize, sizeof(slot.packageDigest));
    slot.capabilities = package->metadata.capabilities;
    resetParamsToDefaults(slot);
    extension_param_persistence::build_settings_key(slot.settingsKey, sizeof(slot.settingsKey),
                                                    slot.meta.displayName);
    extension_param_persistence::build_shuffle_settings_key(
        slot.shuffleKey, sizeof(slot.shuffleKey), slot.meta.displayName);
    slot.loaded = true;
    slot.shuffleInclude = true;
    slot.goodMoment = true;
    sStagedPackage.reset();
    LOG_INF("discovered RGBX extension '%s' from %s (%zu-byte Wasm, %zu params)",
            slot.meta.displayName, extension_registry::name(fileIndex), wasmSize,
            slot.meta.paramCount);
    return true;
}

bool loadActivePackage(size_t slotIndex, k_timepoint_t deadline) {
    Slot& slot = sSlots[slotIndex];
    if (!stageFile(slot.fileIndex)) {
        return false;
    }
    const rgbx_package::PackageView* package = sStagedPackage.package();
    if (package == nullptr || !metadataMatches(slot, *package)) {
        LOG_ERR("RGBX package %s changed since boot discovery; restart required",
                extension_registry::name(slot.fileIndex));
        sStagedPackage.reset();
        return false;
    }

    const auto result = wasm_mvp_runtime::startV2(package->wasm, package->wasmSize, deadline);
    sStagedPackage.reset();
    if (result != wasm_mvp_runtime::Result::Completed) {
        LOG_ERR("RGBX extension '%s' activation failed: %s", slot.meta.displayName,
                wasm_mvp_runtime::describe(result));
        wasm_mvp_runtime::stop();
        return false;
    }
    sRuntimeReady = true;
    slot.metricsReported = false;
    slot.goodMoment = true;
    LOG_INF("RGBX extension '%s' activated", slot.meta.displayName);
    return true;
}

void markFaulted(Slot& slot, const char* reason, bool resetParams) {
    LOG_ERR("RGBX extension '%s' faulted: %s", slot.meta.displayName, reason);
    const size_t slotIndex = static_cast<size_t>(&slot - sSlots);
    slot.faulted = true;
    stopRuntime();
    sActiveSlot = -1;
    sPendingLoadSlot = -1;
    animation_registry_set_is_active(animationId(slotIndex), false);
    if (resetParams) {
        resetParamsToDefaults(slot);
    }
}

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

void snapshotInputs(const Slot& slot, wasm_mvp_runtime::V2TickInputs& inputs) {
    std::copy(std::begin(slot.paramValues), std::end(slot.paramValues), inputs.params.begin());
    for (size_t stringSlot = 0; stringSlot < RGBX_MAX_STRING_PARAMS; ++stringSlot) {
        std::memcpy(inputs.paramStrings[stringSlot].data(), slot.stringValues[stringSlot],
                    RGBX_PARAM_STRING_MAX);
    }

    if ((slot.capabilities & rgbx_package::CapabilityImu) != 0 && sImuSource != nullptr) {
        sImuSource->update();
        const auto calibrated = proto0_imu_calibration::fromSensorAxes(
            toMilli(sImuSource->getAccelX()), toMilli(sImuSource->getAccelY()),
            toMilli(sImuSource->getAccelZ()), toMilli(sImuSource->getGyroX()),
            toMilli(sImuSource->getGyroY()), toMilli(sImuSource->getGyroZ()));
        inputs.accelMilli = calibrated.accelMilli;
        inputs.gyroMilli = calibrated.gyroMilli;
    }
    if ((slot.capabilities & rgbx_package::CapabilityAudio) != 0 && sAudioSource != nullptr) {
        sAudioSource->update();
        const size_t bands = std::min(sAudioSource->numBands(), inputs.audioBandQ16.size());
        for (size_t band = 0; band < bands; ++band) {
            inputs.audioBandQ16[band] = toQ16(sAudioSource->getBandEnergy(band));
            if (sAudioSource->isBeat(band)) {
                inputs.audioBeatMask |= 1u << band;
            }
        }
        const size_t buckets =
            std::min(sAudioSource->numDisplayBuckets(), inputs.audioDisplayQ16.size());
        for (size_t bucket = 0; bucket < buckets; ++bucket) {
            inputs.audioDisplayQ16[bucket] = toQ16(sAudioSource->getDisplayBucketEnergy(bucket));
        }
    }
    if ((slot.capabilities & rgbx_package::CapabilityButtons) != 0 && sButtonSource != nullptr) {
        sButtonSource->update();
        for (size_t button = 0; button < kNumButtons; ++button) {
            if (sButtonSource->wasPressed(button)) {
                inputs.buttonsPressed |= 1u << button;
            }
        }
    }
}

void extParamsLoad(void* target, const void* data, size_t length) {
    if (length != sizeof(extension_param_persistence::Blob)) {
        return;
    }
    extension_param_persistence::Blob blob;
    std::memcpy(&blob, data, sizeof(blob));
    auto* slot = static_cast<Slot*>(target);
    extension_param_persistence::apply_blob(blob, slot->meta, slot->paramValues,
                                            slot->stringValues);
}

void extParamsSave(void* target) {
    auto* slot = static_cast<Slot*>(target);
    extension_param_persistence::Blob blob;
    {
        HostLockGuard lock;
        extension_param_persistence::fill_blob(blob, slot->meta, slot->paramValues,
                                               slot->stringValues);
    }
    persistent_value_store::save_value(slot->settingsKey, &blob, sizeof(blob));
}

void extShuffleLoad(void* target, const void* data, size_t length) {
    if (length == sizeof(bool)) {
        std::memcpy(&static_cast<Slot*>(target)->shuffleInclude, data, sizeof(bool));
    }
}

void extShuffleSave(void* target) {
    auto* slot = static_cast<Slot*>(target);
    persistent_value_store::save_value(slot->shuffleKey, &slot->shuffleInclude,
                                       sizeof(slot->shuffleInclude));
}

void registerPersistence(size_t slotIndex) {
    if (!IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG)) {
        return;
    }
    Slot& slot = sSlots[slotIndex];
    if (persistent_value_registry_register(&slot.persistEntry, slot.settingsKey, &slot,
                                           extParamsLoad, extParamsSave) == 0) {
        slot.persistRegistered = true;
    } else {
        LOG_WRN("RGBX extension '%s': parameter persistence unavailable", slot.meta.displayName);
    }
    if (persistent_value_registry_register(&slot.shufflePersistEntry, slot.shuffleKey, &slot,
                                           extShuffleLoad, extShuffleSave) == 0) {
        slot.shufflePersistRegistered = true;
    } else {
        LOG_WRN("RGBX extension '%s': shuffle persistence unavailable", slot.meta.displayName);
    }
}

int cmdList(const shell* shell, size_t, char**) {
    for (size_t slot = 0; slot < sSlotCount; ++slot) {
        shell_print(shell, "[%zu] id=0x%02x '%s' package=%s%s%s", slot,
                    static_cast<unsigned>(kAnimationIdBase + slot), sSlots[slot].meta.displayName,
                    extension_registry::name(sSlots[slot].fileIndex),
                    sActiveSlot == static_cast<int>(slot) ? " [active]" : "",
                    sSlots[slot].faulted ? " [FAULTED]" : "");
    }
    if (sSlotCount == 0) {
        shell_print(shell, "no RGBX extensions loaded");
    }
    return 0;
}

int cmdSelect(const shell* shell, size_t argc, char** argv) {
    if (argc != 2) {
        return -EINVAL;
    }
    const size_t slot = std::strtoul(argv[1], nullptr, 10);
    if (!isLoaded(slot)) {
        shell_error(shell, "no extension in slot %zu", slot);
        return -ENOENT;
    }
    clearFault(slot);
    return pattern_controller_change_to_animation(animationId(slot));
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_ext,
                               SHELL_CMD(list, NULL, "List admitted RGBX extensions", cmdList),
                               SHELL_CMD_ARG(select, NULL, "Activate extension: ext select <slot>",
                                             cmdSelect, 2, 0),
                               SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(ext, &sub_ext, "RGBX WebAssembly extension host", NULL);

}  // namespace

void init() {
    const psa_status_t cryptoResult = psa_crypto_init();
    if (cryptoResult != PSA_SUCCESS) {
        LOG_ERR("PSA crypto initialization failed: %d", static_cast<int>(cryptoResult));
        return;
    }
    extension_registry::init();
    for (size_t file = 0; file < extension_registry::count() && sSlotCount < kMaxExtensions;
         ++file) {
        if (!scanSlot(file, sSlotCount)) {
            continue;
        }
        const size_t slot = sSlotCount++;
        int result = extension_bt_register(slot);
        if (result == 0) {
            result = extension_animation_proxy_register(slot);
        }
        if (result == 0) {
            result = extension_bt_bind_is_active(slot);
        }
        if (result != 0) {
            LOG_ERR("RGBX slot %zu registration failed: %d", slot, result);
            extension_bt_unregister(slot);
            sSlots[slot].loaded = false;
            --sSlotCount;
            continue;
        }
        registerPersistence(slot);
    }
    if (IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG) && sSlotCount > 0) {
        char subtree[16];
        std::snprintf(subtree, sizeof(subtree), "%s/ext", persistent_value_store::kSubtreeName);
        settings_load_subtree(subtree);
    }
    LOG_INF("registered %zu RGBX extension animation(s)", sSlotCount);
}

size_t count() {
    return sSlotCount;
}
bool isLoaded(size_t slot) {
    return slot < sSlotCount && sSlots[slot].loaded;
}
bool isFaulted(size_t slot) {
    return slot < sSlotCount && sSlots[slot].faulted;
}
bool isRetired(size_t slot) {
    return slot < sSlotCount && sSlots[slot].retired;
}

void retire(size_t slot) {
    if (slot < sSlotCount) {
        HostLockGuard lock;
        sSlots[slot].retired = true;
    }
}

void unretire(size_t slot) {
    if (slot < sSlotCount) {
        HostLockGuard lock;
        sSlots[slot].retired = false;
    }
}

int unlinkQuiesced(const char* path) {
    HostLockGuard lock;
    return fs_unlink(path);
}

int activeSlot() {
    HostLockGuard lock;
    return sActiveSlot;
}

const char* fileName(size_t slot) {
    return slot < sSlotCount ? extension_registry::name(sSlots[slot].fileIndex) : nullptr;
}

int findSlotByFileName(const char* wanted) {
    if (wanted == nullptr) {
        return -1;
    }
    for (size_t slot = 0; slot < sSlotCount; ++slot) {
        const char* candidate = fileName(slot);
        if (candidate != nullptr && strcasecmp(candidate, wanted) == 0) {
            return static_cast<int>(slot);
        }
    }
    return -1;
}

void purgePersistence(size_t slotIndex) {
    if (slotIndex >= sSlotCount || !IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG)) {
        return;
    }
    Slot& slot = sSlots[slotIndex];
    bool purgeParams;
    bool purgeShuffle;
    {
        HostLockGuard lock;
        purgeParams = slot.persistRegistered;
        slot.persistRegistered = false;
        purgeShuffle = slot.shufflePersistRegistered;
        slot.shufflePersistRegistered = false;
    }
    if (purgeParams) {
        persistent_value_store::purge_value(&slot.persistPurge, &slot.persistEntry,
                                            slot.settingsKey);
    }
    if (purgeShuffle) {
        persistent_value_store::purge_value(&slot.shufflePurge, &slot.shufflePersistEntry,
                                            slot.shuffleKey);
    }
}

bool atGoodSwitchPoint(size_t slot) {
    return slot >= sSlotCount || sSlots[slot].faulted || sSlots[slot].retired ||
           sSlots[slot].goodMoment;
}

bool shuffleIncluded(size_t slot) {
    return slot < sSlotCount && !sSlots[slot].faulted && !sSlots[slot].retired &&
           sSlots[slot].shuffleInclude;
}

void setShuffleInclude(size_t slot, bool include) {
    if (slot >= sSlotCount) {
        return;
    }
    sSlots[slot].shuffleInclude = include;
    if (IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG) && sSlots[slot].shufflePersistRegistered) {
        persistent_value_registry_mark_dirty(sSlots[slot].shuffleKey);
        persistent_value_store::request_save();
    }
}

const char* name(size_t slot) {
    return slot < sSlotCount ? sSlots[slot].meta.displayName : nullptr;
}

size_t paramCount(size_t slot) {
    return slot < sSlotCount ? sSlots[slot].meta.paramCount : 0;
}

const ParamInfo* paramInfo(size_t slot, size_t index) {
    return slot < sSlotCount && index < sSlots[slot].meta.paramCount
               ? &sSlots[slot].meta.params[index]
               : nullptr;
}

uint32_t paramValue(size_t slot, size_t index) {
    return slot < sSlotCount && index < sSlots[slot].meta.paramCount
               ? sSlots[slot].paramValues[index]
               : 0;
}

void setParamValue(size_t slot, size_t index, uint32_t value) {
    if (slot >= sSlotCount || index >= sSlots[slot].meta.paramCount) {
        return;
    }
    HostLockGuard lock;
    if (sSlots[slot].meta.params[index].type == RGBX_PARAM_BOOL) {
        value = value != 0 ? 1u : 0u;
    }
    sSlots[slot].paramValues[index] = value;
    if (IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG) && sSlots[slot].persistRegistered) {
        persistent_value_registry_mark_dirty(sSlots[slot].settingsKey);
        persistent_value_store::request_save();
    }
}

const char* paramString(size_t slot, size_t index) {
    const ParamInfo* info = paramInfo(slot, index);
    return info != nullptr && info->type == RGBX_PARAM_STRING &&
                   info->stringSlot < RGBX_MAX_STRING_PARAMS
               ? sSlots[slot].stringValues[info->stringSlot]
               : "";
}

bool writeParamString(size_t slot, size_t index, size_t offset, const void* data, size_t length) {
    const ParamInfo* info = paramInfo(slot, index);
    if (info == nullptr || info->type != RGBX_PARAM_STRING ||
        info->stringSlot >= RGBX_MAX_STRING_PARAMS || offset > RGBX_PARAM_STRING_MAX ||
        length >= RGBX_PARAM_STRING_MAX - offset) {
        return false;
    }
    HostLockGuard lock;
    char* destination = sSlots[slot].stringValues[info->stringSlot];
    std::memcpy(destination + offset, data, length);
    destination[offset + length] = '\0';
    if (IS_ENABLED(CONFIG_APP_PERSIST_BT_CONFIG) && sSlots[slot].persistRegistered) {
        persistent_value_registry_mark_dirty(sSlots[slot].settingsKey);
        persistent_value_store::request_save();
    }
    return true;
}

Animation animationId(size_t slot) {
    return static_cast<Animation>(kAnimationIdBase + slot);
}

void set_imu_source(AnimationImuSource* source) {
    sImuSource = source;
}
void set_audio_source(AnimationAudioSource* source) {
    sAudioSource = source;
}
void set_button_source(AnimationButtonSource* source) {
    sButtonSource = source;
}

bool activate(size_t slot) {
    if (!isLoaded(slot)) {
        return false;
    }
    HostLockGuard lock;
    if (sSlots[slot].faulted || sSlots[slot].retired) {
        return false;
    }
    deactivateRuntime();
    sActiveSlot = static_cast<int>(slot);
    sPendingLoadSlot = static_cast<int>(slot);
    return true;
}

void deactivate(size_t slot) {
    HostLockGuard lock;
    if (sActiveSlot == static_cast<int>(slot)) {
        deactivateRuntime();
    }
}

void clearFault(size_t slot) {
    if (slot < sSlotCount) {
        HostLockGuard lock;
        sSlots[slot].faulted = false;
    }
}

bool tick(size_t slotIndex, uint32_t dtMs, AnimationRenderer& renderer) {
    HostLockGuard lock;
    if (!isLoaded(slotIndex) || sActiveSlot != static_cast<int>(slotIndex) ||
        sSlots[slotIndex].faulted || sSlots[slotIndex].retired) {
        return false;
    }
    Slot& slot = sSlots[slotIndex];
    if (renderer.displayWidth() != wasm_mvp_runtime::kV2Width ||
        renderer.displayHeight() != wasm_mvp_runtime::kV2Height) {
        markFaulted(slot, "display geometry changed", false);
        return false;
    }

    const k_timepoint_t deadline =
        sys_timepoint_calc(K_MSEC(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS));
    if (sPendingLoadSlot == static_cast<int>(slotIndex)) {
        sPendingLoadSlot = -1;
        if (!loadActivePackage(slotIndex, deadline)) {
            markFaulted(slot, "package activation failed", false);
            return false;
        }
    }
    if (!sRuntimeReady) {
        return false;
    }

    wasm_mvp_runtime::V2TickInputs inputs;
    snapshotInputs(slot, inputs);
    wasm_mvp_runtime::V2TickOutput output;
    const auto result = wasm_mvp_runtime::tickV2(dtMs, inputs, deadline, output);
    if (result != wasm_mvp_runtime::Result::Completed) {
        markFaulted(slot, wasm_mvp_runtime::describe(result), true);
        return false;
    }
    slot.goodMoment = output.goodMoment;
    if (!slot.metricsReported) {
        slot.metricsReported = true;
        LOG_INF("RGBX extension '%s' first tick: cpu %u us, wall %u us, arena %zu bytes",
                slot.meta.displayName, output.cpuTimeUs, output.wallTimeUs, output.arenaHighWater);
    }
    for (size_t y = 0; y < wasm_mvp_runtime::kV2Height; ++y) {
        for (size_t x = 0; x < wasm_mvp_runtime::kV2Width; ++x) {
            const uint32_t color = output.pixels[y * wasm_mvp_runtime::kV2Width + x];
            renderer.setPixel(x, y, static_cast<uint8_t>((color >> 16) & 0xffu),
                              static_cast<uint8_t>((color >> 8) & 0xffu),
                              static_cast<uint8_t>(color & 0xffu));
        }
    }
    return true;
}

bool isCurrentSandboxThread() {
    return wasm_mvp_runtime::isCurrentSandboxThread();
}

}  // namespace extension_host
