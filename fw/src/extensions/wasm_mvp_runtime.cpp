#include <extensions/extension_tick_budget.h>
#include <extensions/wasm_mvp_runtime.h>
#include <m3_env.h>
#include <m3_function.h>
#include <wasm3.h>
#include <wasm3_zephyr_port.h>
#include <zephyr/app_memory/app_memdomain.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/libc-hooks.h>

#include <cstring>

LOG_MODULE_REGISTER(wasm_mvp_runtime, LOG_LEVEL_INF);

K_APPMEM_PARTITION_DEFINE(rgbx_wasm3_partition);

namespace wasm_mvp_runtime {
namespace {

using extension_host::evaluate_tick_budget;
using extension_host::TickBudgetLimits;
using extension_host::TickBudgetSample;
using extension_host::TickVerdict;

constexpr char kTickExport[] = "rgbx_tick";
constexpr uint32_t kMaxFunctions = 8;
// Plasma's bounded eight-pixel span needs 18 numeric locals. Keep a
// measured ceiling above it without admitting unbounded compiler output.
constexpr uint16_t kMaxLocalsPerFunction = 32;
constexpr int kPollMs = MAX(1, MIN(CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS, 10));
#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
constexpr char kImportModule[] = "rgbx_mvp";
constexpr char kFillImport[] = "fill";
constexpr uint32_t kMaxFillCallsPerTick = 1;
#endif
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
constexpr char kV2ImportModule[] = "rgbx_v2";
constexpr char kV2ParamU32Import[] = "param_u32";
constexpr char kV2InputU32Import[] = "input_u32";
constexpr char kV2SetGoodMomentImport[] = "set_good_moment";
constexpr char kV2DebugU32Import[] = "debug_u32";
constexpr char kV2SetSpan8Import[] = "set_span8";
constexpr char kV2SetLumaSpan8Import[] = "set_luma_span8";
constexpr char kV2RetainFrameImport[] = "retain_frame";
constexpr char kV2InitExport[] = "rgbx_init";
constexpr uint32_t kMaxV2Globals = 8;
constexpr uint32_t kStatefulPageSize = 32u * 1024u;
constexpr uint32_t kMaxV2ParamCallsPerTick = 16;
constexpr uint32_t kMaxV2InputCallsPerTick = 64;
constexpr uint32_t kV2PixelsPerSpan = 8;
constexpr uint32_t kV2SpanCallsPerTick = kV2PixelCount / kV2PixelsPerSpan;
static_assert(kV2PixelCount % kV2PixelsPerSpan == 0);

enum class RuntimeProfile : uint8_t {
#if defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
    Mvp,
#endif
    V2,
};

enum class V2SpanEncoding : uint8_t {
    None,
    Rgb24,
    PaletteLuma,
};
#endif

enum class SharedStatus : uint32_t {
    Empty,
    Ready,
    EnvironmentAllocationFailed,
    RuntimeAllocationFailed,
    ParseFailed,
    PolicyRejected,
    LoadFailed,
    LinkFailed,
    CompileFailed,
    ExportLookupFailed,
    TickCompleted,
    TickTrapped,
    HostImportRejected,
};

enum class RequestKind : uint32_t {
    Tick,
#if defined(CONFIG_ZTEST)
    MemoryFault,
#endif
};

enum class TrapReason : uint32_t {
    None,
    DivideByZero,
    IntegerOverflow,
    IntegerConversion,
    Abort,
    Unreachable,
    StackOverflow,
    Other,
};

struct SharedMailbox {
    uint8_t module[CONFIG_APP_WASM3_MVP_MODULE_MAX_SIZE];
    size_t moduleSize;
    uint32_t requestElapsedMs;
    uint32_t requestGeneration;
    uint32_t completedGeneration;
#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
    uint32_t pendingColor;
    uint32_t committedColor;
    uint32_t fillCallCount;
#endif
    SharedStatus status;
    TrapReason trapReason;
    RequestKind requestKind;
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    RuntimeProfile profile;
    V2SpanEncoding spanEncoding;
    bool inputImported;
    bool goodMomentImported;
    bool debugImported;
    bool retainFrameImported;
    bool frameCommitted;
    bool statefulModule;
    uint32_t params[kV2ParameterCount];
    char paramStrings[kV2StringParameterCount][kV2StringParameterSize];
    int32_t accelMilli[kV2ImuAxisCount];
    int32_t gyroMilli[kV2ImuAxisCount];
    uint32_t audioBandQ16[kV2AudioBandCount];
    uint32_t audioDisplayQ16[kV2AudioDisplayBucketCount];
    uint32_t audioBeatMask;
    uint32_t buttonsPressed;
    uint32_t pixels[kV2PixelCount];
    uint32_t paramCallCount;
    uint32_t inputCallCount;
    uint32_t setSpanCallCount;
    uint32_t retainFrameCallCount;
    uint32_t goodMomentCallCount;
    uint32_t goodMoment;
    V2Diagnostic diagnostics[kV2DiagnosticCount];
    uint32_t diagnosticCount;
#endif
#if defined(CONFIG_ZTEST)
    uintptr_t faultAddress;
#endif
};

K_APP_BMEM(rgbx_wasm3_partition) SharedMailbox sShared;

K_THREAD_STACK_DEFINE(sSandboxStack, CONFIG_APP_WASM3_MVP_THREAD_STACK_SIZE);
struct k_thread sSandboxThread;
struct k_mem_domain sSandboxDomain;
K_SEM_DEFINE(sRequestSem, 0, 1);
K_SEM_DEFINE(sDoneSem, 0, 1);
#if defined(CONFIG_ZTEST)
K_SEM_DEFINE(sRequestStartedForTest, 0, 1);
#endif
K_MUTEX_DEFINE(sRuntimeLock);

bool sSandboxAlive = false;
bool sReady = false;
uint32_t sNextGeneration = 1;
size_t sPeakArenaHighWater = 0;
size_t sPeakThreadStackUsed = 0;
#if defined(CONFIG_ZTEST)
volatile uint32_t sKernelOnlyCanary = 0x13579bdf;
#endif

BUILD_ASSERT(CONFIG_APP_WASM3_MVP_THREAD_PRIORITY > CONFIG_APP_PATTERN_CONTROLLER_THREAD_PRIORITY,
             "the Wasm sandbox must rank below pattern_controller_thread");
BUILD_ASSERT(CONFIG_APP_WASM3_MVP_THREAD_PRIORITY >= 0 &&
                 CONFIG_APP_WASM3_MVP_THREAD_PRIORITY < CONFIG_NUM_PREEMPT_PRIORITIES,
             "CONFIG_APP_WASM3_MVP_THREAD_PRIORITY must be preemptible");
BUILD_ASSERT(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS > CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS,
             "the Wasm wall backstop must exceed its CPU budget");
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
BUILD_ASSERT(CONFIG_APP_WASM3_V2_ADMISSION_CPU_BUDGET_MS > CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS,
             "v2 admission may be slower than one steady-state tick");
BUILD_ASSERT(CONFIG_APP_WASM3_MVP_WALL_BACKSTOP_MS > CONFIG_APP_WASM3_V2_ADMISSION_CPU_BUDGET_MS,
             "the wall backstop must exceed the v2 admission CPU budget");
#endif
#if !defined(CONFIG_SCHED_THREAD_USAGE)
#error "wasm_mvp_runtime requires CONFIG_SCHED_THREAD_USAGE for CPU accounting"
#endif
#if defined(CONFIG_THREAD_RUNTIME_STATS_USE_TIMING_FUNCTIONS)
#error "wasm_mvp_runtime CPU accounting requires k_cycle_get_32() clock-domain stats"
#endif

struct RuntimeLockGuard {
    RuntimeLockGuard() { k_mutex_lock(&sRuntimeLock, K_FOREVER); }
    ~RuntimeLockGuard() { k_mutex_unlock(&sRuntimeLock); }
};

void recordMemoryHighWater() {
    const size_t arena = m3_GetFixedHeapHighWater();
    if (arena > sPeakArenaHighWater) {
        sPeakArenaHighWater = arena;
    }

    size_t unused = 0;
    if (sSandboxAlive && k_thread_stack_space_get(&sSandboxThread, &unused) == 0) {
        const size_t stackSize = K_THREAD_STACK_SIZEOF(sSandboxStack);
        const size_t used = unused < stackSize ? stackSize - unused : 0;
        if (used > sPeakThreadStackUsed) {
            sPeakThreadStackUsed = used;
        }
    }
}

uint64_t sandboxExecutionCycles() {
    k_thread_runtime_stats_t stats;
    if (!sSandboxAlive || k_thread_runtime_stats_get(&sSandboxThread, &stats) != 0) {
        return 0;
    }
    return stats.execution_cycles;
}

bool sandboxThreadTerminated() {
    return sSandboxAlive && k_thread_join(&sSandboxThread, K_NO_WAIT) == 0;
}

enum class HandshakeAction : uint8_t {
    StartThread,
    PostRequest,
};

TickVerdict waitForSandbox(k_timepoint_t deadline, HandshakeAction action, uint32_t cpuBudgetMs,
                           uint32_t& cpuCycles, uint32_t& wallCycles) {
    const TickBudgetLimits limits{k_ms_to_cyc_ceil64(cpuBudgetMs)};
    const uint32_t startCycles = k_cycle_get_32();
    const uint64_t startExecution = sandboxExecutionCycles();

    if (action == HandshakeAction::StartThread) {
        k_thread_start(&sSandboxThread);
    } else {
        k_sem_give(&sRequestSem);
    }

    TickBudgetSample sample;
    TickVerdict verdict;
    do {
        sample.completed = k_sem_take(&sDoneSem, K_MSEC(kPollMs)) == 0;
        const uint64_t executionNow = sandboxExecutionCycles();
        sample.cpuCyc = executionNow > startExecution ? executionNow - startExecution : 0;
        sample.sandboxDied = sandboxThreadTerminated();
        sample.wallDeadlineExpired = sys_timepoint_expired(deadline);
        verdict = evaluate_tick_budget(sample, limits);
    } while (verdict == TickVerdict::Running);

    cpuCycles = static_cast<uint32_t>(sample.cpuCyc);
    wallCycles = k_cycle_get_32() - startCycles;
    return verdict;
}

Result resultFromVerdict(TickVerdict verdict) {
    switch (verdict) {
        case TickVerdict::Completed:
            return Result::Completed;
        case TickVerdict::CpuBudgetExceeded:
            return Result::CpuBudgetExceeded;
        case TickVerdict::SandboxDied:
            return Result::SandboxDied;
        case TickVerdict::WallBackstopExceeded:
            return Result::WallBackstopExceeded;
        default:
            return Result::RuntimeFailure;
    }
}

Result resultFromSharedStatus(SharedStatus status) {
    switch (status) {
        case SharedStatus::Ready:
        case SharedStatus::TickCompleted:
            return Result::Completed;
        case SharedStatus::ParseFailed:
        case SharedStatus::PolicyRejected:
        case SharedStatus::LoadFailed:
        case SharedStatus::LinkFailed:
        case SharedStatus::CompileFailed:
        case SharedStatus::ExportLookupFailed:
            return Result::InvalidModule;
        case SharedStatus::TickTrapped:
        case SharedStatus::HostImportRejected:
            return Result::Trap;
        default:
            return Result::RuntimeFailure;
    }
}

const char* describeSharedStatus(SharedStatus status) {
    switch (status) {
        case SharedStatus::Empty:
            return "empty";
        case SharedStatus::Ready:
            return "ready";
        case SharedStatus::EnvironmentAllocationFailed:
            return "environment allocation";
        case SharedStatus::RuntimeAllocationFailed:
            return "runtime allocation";
        case SharedStatus::ParseFailed:
            return "parse";
        case SharedStatus::PolicyRejected:
            return "policy";
        case SharedStatus::LoadFailed:
            return "load";
        case SharedStatus::LinkFailed:
            return "link";
        case SharedStatus::CompileFailed:
            return "compile";
        case SharedStatus::ExportLookupFailed:
            return "export lookup";
        case SharedStatus::TickCompleted:
            return "tick completed";
        case SharedStatus::TickTrapped:
            return "tick trap";
        case SharedStatus::HostImportRejected:
            return "host import";
    }
    return "unknown";
}

TrapReason trapReasonFromResult(M3Result result) {
    if (result == m3Err_none) {
        return TrapReason::None;
    }
    if (result == m3Err_trapDivisionByZero) {
        return TrapReason::DivideByZero;
    }
    if (result == m3Err_trapIntegerOverflow) {
        return TrapReason::IntegerOverflow;
    }
    if (result == m3Err_trapIntegerConversion) {
        return TrapReason::IntegerConversion;
    }
    if (result == m3Err_trapAbort) {
        return TrapReason::Abort;
    }
    if (result == m3Err_trapUnreachable) {
        return TrapReason::Unreachable;
    }
    if (result == m3Err_trapStackOverflow) {
        return TrapReason::StackOverflow;
    }
    return TrapReason::Other;
}

const char* describeTrapReason(TrapReason reason) {
    switch (reason) {
        case TrapReason::None:
            return "none";
        case TrapReason::DivideByZero:
            return "divide by zero";
        case TrapReason::IntegerOverflow:
            return "integer overflow";
        case TrapReason::IntegerConversion:
            return "integer conversion";
        case TrapReason::Abort:
            return "abort";
        case TrapReason::Unreachable:
            return "unreachable";
        case TrapReason::StackOverflow:
            return "stack overflow";
        case TrapReason::Other:
            return "other";
    }
    return "unknown";
}

bool modulePolicyAllows(IM3Module module) {
    if (module->numFunctions > kMaxFunctions || module->startFunction >= 0 || module->hasTable ||
        module->memoryImported || module->numElementSegments != 0) {
        return false;
    }

    bool statefulModule = false;
    if (module->memoryDeclared) {
#if defined(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
        if (module->memoryInfo.initPages != 1 || module->memoryInfo.maxPages != 1 ||
            module->memoryInfo.pageSize != kStatefulPageSize || module->numDataSegments != 0) {
            return false;
        }
        statefulModule = true;
#else
        return false;
#endif
    } else if (module->numDataSegments != 0) {
        return false;
    }

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    if (sShared.profile == RuntimeProfile::V2) {
        if (module->numFuncImports < 2 || module->numFuncImports > 6 ||
            module->numGlobals > kMaxV2Globals) {
            return false;
        }

        bool foundParamU32 = false;
        bool foundInputU32 = false;
        bool foundGoodMoment = false;
        bool foundDebugU32 = false;
        bool foundRetainFrame = false;
        V2SpanEncoding spanEncoding = V2SpanEncoding::None;
        for (uint32_t i = 0; i < module->numFuncImports; ++i) {
            const M3ImportInfo& import = module->functions[i].import;
            if (import.moduleUtf8 == nullptr || import.fieldUtf8 == nullptr ||
                std::strcmp(import.moduleUtf8, kV2ImportModule) != 0) {
                return false;
            }
            if (std::strcmp(import.fieldUtf8, kV2ParamU32Import) == 0 && !foundParamU32) {
                foundParamU32 = true;
            } else if (std::strcmp(import.fieldUtf8, kV2InputU32Import) == 0 && !foundInputU32) {
                foundInputU32 = true;
            } else if (std::strcmp(import.fieldUtf8, kV2SetGoodMomentImport) == 0 &&
                       !foundGoodMoment) {
                foundGoodMoment = true;
            } else if (std::strcmp(import.fieldUtf8, kV2DebugU32Import) == 0 && !foundDebugU32) {
                foundDebugU32 = true;
            } else if (std::strcmp(import.fieldUtf8, kV2SetSpan8Import) == 0 &&
                       spanEncoding == V2SpanEncoding::None) {
                spanEncoding = V2SpanEncoding::Rgb24;
            } else if (std::strcmp(import.fieldUtf8, kV2SetLumaSpan8Import) == 0 &&
                       spanEncoding == V2SpanEncoding::None) {
                spanEncoding = V2SpanEncoding::PaletteLuma;
            } else if (std::strcmp(import.fieldUtf8, kV2RetainFrameImport) == 0 &&
                       !foundRetainFrame) {
                foundRetainFrame = true;
            } else {
                return false;
            }
        }
        if (!foundParamU32 || spanEncoding == V2SpanEncoding::None) {
            return false;
        }
        sShared.spanEncoding = spanEncoding;
        sShared.inputImported = foundInputU32;
        sShared.goodMomentImported = foundGoodMoment;
        sShared.debugImported = foundDebugU32;
        sShared.retainFrameImported = foundRetainFrame;
        sShared.statefulModule = statefulModule;
        return true;
    }
#endif

#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
    if (module->numFuncImports != 1 || module->numGlobals != 0) {
        return false;
    }
    const M3ImportInfo& import = module->functions[0].import;
    return import.moduleUtf8 != nullptr && import.fieldUtf8 != nullptr &&
           std::strcmp(import.moduleUtf8, kImportModule) == 0 &&
           std::strcmp(import.fieldUtf8, kFillImport) == 0;
#else
    return false;
#endif
}

bool compiledModulePolicyAllows(IM3Module module) {
    for (uint32_t i = module->numFuncImports; i < module->numFunctions; ++i) {
        uint16_t maxLocals = kMaxLocalsPerFunction;
#if defined(CONFIG_APP_WASM3_STATEFUL_PROTOTYPE)
        if (sShared.statefulModule) {
            maxLocals = 48;
        }
#endif
        if (module->functions[i].numLocals > maxLocals) {
            return false;
        }
    }
    return true;
}

void stopLocked() {
    sReady = false;
    if (sSandboxAlive) {
        recordMemoryHighWater();
        if (k_thread_join(&sSandboxThread, K_NO_WAIT) != 0) {
            k_thread_abort(&sSandboxThread);
        }
        (void)k_thread_join(&sSandboxThread, K_FOREVER);
        sSandboxAlive = false;
    }

    // No Wasm3 handle crosses the privilege boundary. After termination the
    // supervisor invalidates the mailbox and bulk-resets the entire arena.
    std::memset(&sShared, 0, sizeof(sShared));
    m3_ResetFixedHeap();
    k_sem_reset(&sRequestSem);
    k_sem_reset(&sDoneSem);
#if defined(CONFIG_ZTEST)
    k_sem_reset(&sRequestStartedForTest);
#endif
}

#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
const void* fillHost(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack, void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiGetArg(uint32_t, color);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->requestGeneration == 0 ||
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
        shared->profile != RuntimeProfile::Mvp ||
#endif
        ++shared->fillCallCount > kMaxFillCallsPerTick) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    shared->pendingColor = color;
    m3ApiSuccess();
}
#endif

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
const void* paramU32Host(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                         void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, id);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 ||
        shared->requestGeneration == 0 || id >= kV2ParameterCount ||
        ++shared->paramCallCount > kMaxV2ParamCallsPerTick) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    m3ApiReturn(shared->params[id]);
}

const void* inputU32Host(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                         void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, kindValue);
    m3ApiGetArg(uint32_t, index);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 || !shared->inputImported ||
        shared->requestGeneration == 0 || ++shared->inputCallCount > kMaxV2InputCallsPerTick) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    uint32_t value = 0;
    const auto kind = static_cast<V2InputKind>(kindValue);
    switch (kind) {
        case V2InputKind::AudioBandQ16:
            if (index < kV2AudioBandCount) {
                value = shared->audioBandQ16[index];
                break;
            }
            goto rejected;
        case V2InputKind::AudioDisplayQ16:
            if (index < kV2AudioDisplayBucketCount) {
                value = shared->audioDisplayQ16[index];
                break;
            }
            goto rejected;
        case V2InputKind::AudioBeatMask:
            if (index == 0) {
                value = shared->audioBeatMask;
                break;
            }
            goto rejected;
        case V2InputKind::ButtonsPressed:
            if (index == 0) {
                value = shared->buttonsPressed;
                break;
            }
            goto rejected;
        case V2InputKind::AccelMilli:
            if (index < kV2ImuAxisCount) {
                value = static_cast<uint32_t>(shared->accelMilli[index]);
                break;
            }
            goto rejected;
        case V2InputKind::GyroMilli:
            if (index < kV2ImuAxisCount) {
                value = static_cast<uint32_t>(shared->gyroMilli[index]);
                break;
            }
            goto rejected;
        case V2InputKind::StringLength:
        case V2InputKind::StringByteSum:
            if (index < kV2StringParameterCount) {
                const char* string = shared->paramStrings[index];
                for (size_t i = 0; i < kV2StringParameterSize && string[i] != '\0'; ++i) {
                    if (kind == V2InputKind::StringLength) {
                        ++value;
                    } else {
                        value += static_cast<uint8_t>(string[i]);
                    }
                }
                break;
            }
            goto rejected;
    }

    m3ApiReturn(value);

rejected:
    shared->status = SharedStatus::HostImportRejected;
    return m3Err_trapAbort;
}

const void* setGoodMomentHost(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                              void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiGetArg(uint32_t, value);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 || !shared->goodMomentImported ||
        shared->requestGeneration == 0 || value > 1 || ++shared->goodMomentCallCount > 1) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }
    shared->goodMoment = value;
    m3ApiSuccess();
}

const void* debugU32Host(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                         void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiGetArg(uint32_t, tag);
    m3ApiGetArg(uint32_t, value);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 || !shared->debugImported ||
        shared->requestGeneration == 0 || shared->diagnosticCount >= kV2DiagnosticCount) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }
    shared->diagnostics[shared->diagnosticCount++] = {tag, value};
    m3ApiSuccess();
}

const void* setSpan8Host(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                         void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiGetArg(uint32_t, firstPixel);
    m3ApiGetArg(uint32_t, color0);
    m3ApiGetArg(uint32_t, color1);
    m3ApiGetArg(uint32_t, color2);
    m3ApiGetArg(uint32_t, color3);
    m3ApiGetArg(uint32_t, color4);
    m3ApiGetArg(uint32_t, color5);
    m3ApiGetArg(uint32_t, color6);
    m3ApiGetArg(uint32_t, color7);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 ||
        shared->spanEncoding != V2SpanEncoding::Rgb24 || shared->requestGeneration == 0 ||
        shared->retainFrameCallCount != 0 || shared->setSpanCallCount >= kV2SpanCallsPerTick ||
        firstPixel != shared->setSpanCallCount * kV2PixelsPerSpan) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    const uint32_t colors[kV2PixelsPerSpan] = {color0, color1, color2, color3,
                                               color4, color5, color6, color7};
    for (size_t i = 0; i < kV2PixelsPerSpan; ++i) {
        shared->pixels[firstPixel + i] = colors[i] & 0x00ffffffu;
    }
    ++shared->setSpanCallCount;
    m3ApiSuccess();
}

const void* setLumaSpan8Host(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                             void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    m3ApiGetArg(uint32_t, firstPixel);
    m3ApiGetArg(uint32_t, foreground);
    m3ApiGetArg(uint32_t, background);
    m3ApiGetArg(uint32_t, luma0);
    m3ApiGetArg(uint32_t, luma1);
    m3ApiGetArg(uint32_t, luma2);
    m3ApiGetArg(uint32_t, luma3);
    m3ApiGetArg(uint32_t, luma4);
    m3ApiGetArg(uint32_t, luma5);
    m3ApiGetArg(uint32_t, luma6);
    m3ApiGetArg(uint32_t, luma7);
    (void)runtime;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    const uint32_t lumas[kV2PixelsPerSpan] = {luma0, luma1, luma2, luma3,
                                              luma4, luma5, luma6, luma7};
    bool invalidLuma = false;
    for (uint32_t luma : lumas) {
        invalidLuma = invalidLuma || luma > 255u;
    }
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 ||
        shared->spanEncoding != V2SpanEncoding::PaletteLuma || shared->requestGeneration == 0 ||
        shared->retainFrameCallCount != 0 || shared->setSpanCallCount >= kV2SpanCallsPerTick ||
        firstPixel != shared->setSpanCallCount * kV2PixelsPerSpan || invalidLuma) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    foreground &= 0x00ffffffu;
    background &= 0x00ffffffu;
    const int32_t red0 = static_cast<int32_t>(background >> 16u);
    const int32_t green0 = static_cast<int32_t>((background >> 8u) & 0xffu);
    const int32_t blue0 = static_cast<int32_t>(background & 0xffu);
    const int32_t redDelta = static_cast<int32_t>(foreground >> 16u) - red0;
    const int32_t greenDelta = static_cast<int32_t>((foreground >> 8u) & 0xffu) - green0;
    const int32_t blueDelta = static_cast<int32_t>(foreground & 0xffu) - blue0;
    for (size_t i = 0; i < kV2PixelsPerSpan; ++i) {
        const int32_t amount = static_cast<int32_t>(lumas[i]);
        const uint32_t red = static_cast<uint32_t>(red0 + redDelta * amount / 255);
        const uint32_t green = static_cast<uint32_t>(green0 + greenDelta * amount / 255);
        const uint32_t blue = static_cast<uint32_t>(blue0 + blueDelta * amount / 255);
        shared->pixels[firstPixel + i] = (red << 16u) | (green << 8u) | blue;
    }
    ++shared->setSpanCallCount;
    m3ApiSuccess();
}

const void* retainFrameHost(IM3Runtime runtime, IM3ImportContext context, uint64_t* stack,
                            void* memory) {
    uint64_t* _sp = stack;
    void* _mem = memory;
    IM3ImportContext _ctx = context;
    (void)runtime;
    (void)_sp;
    (void)_mem;

    auto* shared = static_cast<SharedMailbox*>(const_cast<void*>(_ctx->userdata));
    if (shared == nullptr || shared->profile != RuntimeProfile::V2 ||
        !shared->retainFrameImported || !shared->frameCommitted || shared->requestGeneration == 0 ||
        shared->setSpanCallCount != 0 || ++shared->retainFrameCallCount > 1) {
        if (shared != nullptr) {
            shared->status = SharedStatus::HostImportRejected;
        }
        return m3Err_trapAbort;
    }

    m3ApiSuccess();
}
#endif

void sandboxEntry(void* p1, void* p2, void* p3) {
    auto* shared = static_cast<SharedMailbox*>(p1);
    (void)p2;
    (void)p3;

    IM3Environment environment = m3_NewEnvironment();
    if (environment == nullptr) {
        shared->status = SharedStatus::EnvironmentAllocationFailed;
        k_sem_give(&sDoneSem);
        return;
    }

    IM3Runtime runtime = m3_NewRuntime(environment, CONFIG_APP_WASM3_MVP_VALUE_STACK_SIZE, shared);
    if (runtime == nullptr) {
        shared->status = SharedStatus::RuntimeAllocationFailed;
        k_sem_give(&sDoneSem);
        return;
    }

    IM3Module module = nullptr;
    M3Result result = m3_ParseModule(environment, &module, shared->module, shared->moduleSize);
    if (result != m3Err_none) {
        shared->status = SharedStatus::ParseFailed;
        k_sem_give(&sDoneSem);
        return;
    }

    // Inspect before m3_LoadModule(), which may execute a start function. The
    // embedded-only profile has an exact import set and no memory, table, data,
    // element, or implicit-start surface.
    if (!modulePolicyAllows(module)) {
        shared->status = SharedStatus::PolicyRejected;
        k_sem_give(&sDoneSem);
        return;
    }

    result = m3_LoadModule(runtime, module);
    if (result != m3Err_none) {
        shared->status = SharedStatus::LoadFailed;
        k_sem_give(&sDoneSem);
        return;
    }

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    if (shared->profile == RuntimeProfile::V2) {
        result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2ParamU32Import, "i(i)",
                                      paramU32Host, shared);
        if (result == m3Err_none && shared->inputImported) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2InputU32Import, "i(ii)",
                                          inputU32Host, shared);
        }
        if (result == m3Err_none && shared->goodMomentImported) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2SetGoodMomentImport, "v(i)",
                                          setGoodMomentHost, shared);
        }
        if (result == m3Err_none && shared->debugImported) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2DebugU32Import, "v(ii)",
                                          debugU32Host, shared);
        }
        if (result == m3Err_none && shared->retainFrameImported) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2RetainFrameImport, "v()",
                                          retainFrameHost, shared);
        }
        if (result == m3Err_none && shared->spanEncoding == V2SpanEncoding::Rgb24) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2SetSpan8Import,
                                          "v(iiiiiiiii)", setSpan8Host, shared);
        } else if (result == m3Err_none && shared->spanEncoding == V2SpanEncoding::PaletteLuma) {
            result = m3_LinkRawFunctionEx(module, kV2ImportModule, kV2SetLumaSpan8Import,
                                          "v(iiiiiiiiiii)", setLumaSpan8Host, shared);
        }
#if defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
    } else {
        result = m3_LinkRawFunctionEx(module, kImportModule, kFillImport, "v(i)", fillHost, shared);
#endif
    }
#else
    result = m3_LinkRawFunctionEx(module, kImportModule, kFillImport, "v(i)", fillHost, shared);
#endif
    if (result != m3Err_none) {
        shared->status = SharedStatus::LinkFailed;
        k_sem_give(&sDoneSem);
        return;
    }

    result = m3_CompileModule(module);
    if (result != m3Err_none) {
        shared->status = SharedStatus::CompileFailed;
        k_sem_give(&sDoneSem);
        return;
    }
    if (!compiledModulePolicyAllows(module)) {
        shared->status = SharedStatus::PolicyRejected;
        k_sem_give(&sDoneSem);
        return;
    }

    IM3Function tickFunction = nullptr;
    result = m3_FindFunction(&tickFunction, runtime, kTickExport);
    if (result != m3Err_none) {
        shared->status = SharedStatus::ExportLookupFailed;
        k_sem_give(&sDoneSem);
        return;
    }

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    if (shared->profile == RuntimeProfile::V2) {
        IM3Function initFunction = nullptr;
        result = m3_FindFunction(&initFunction, runtime, kV2InitExport);
        if (result != m3Err_none) {
            shared->status = SharedStatus::ExportLookupFailed;
            k_sem_give(&sDoneSem);
            return;
        }
        result = m3_CallV(initFunction);
        if (result != m3Err_none) {
            shared->status = SharedStatus::TickTrapped;
            k_sem_give(&sDoneSem);
            return;
        }
    }
#endif

    shared->status = SharedStatus::Ready;
    k_sem_give(&sDoneSem);

    while (true) {
        k_sem_take(&sRequestSem, K_FOREVER);
#if defined(CONFIG_ZTEST)
        k_sem_give(&sRequestStartedForTest);
        if (shared->requestKind == RequestKind::MemoryFault) {
            // The supervisor supplies an address in kernel-owned application
            // data, outside the sandbox domain. This read must raise an MPU
            // fault before the done semaphore can be signalled.
            const auto* forbidden =
                reinterpret_cast<volatile const uint32_t*>(shared->faultAddress);
            volatile uint32_t value = *forbidden;
            (void)value;
            k_sem_give(&sDoneSem);
            continue;
        }
#endif
        const uint32_t generation = shared->requestGeneration;
#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
        shared->fillCallCount = 0;
        shared->pendingColor = 0;
#endif
        shared->status = SharedStatus::Empty;
        shared->trapReason = TrapReason::None;
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
        if (shared->profile == RuntimeProfile::V2) {
            shared->paramCallCount = 0;
            shared->inputCallCount = 0;
            shared->setSpanCallCount = 0;
            shared->retainFrameCallCount = 0;
            shared->goodMomentCallCount = 0;
            shared->goodMoment = shared->goodMomentImported ? 0 : 1;
            shared->diagnosticCount = 0;
        }
#endif

        result = m3_CallV(tickFunction, shared->requestElapsedMs);
        shared->trapReason = trapReasonFromResult(result);
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
        const bool frameCompleted = shared->setSpanCallCount == kV2SpanCallsPerTick;
        const bool frameRetained = shared->retainFrameCallCount == 1;
        if (shared->profile == RuntimeProfile::V2 && result == m3Err_none &&
            (frameCompleted != frameRetained) &&
            (!shared->goodMomentImported || shared->goodMomentCallCount == 1)) {
            shared->frameCommitted = true;
            shared->completedGeneration = generation;
            shared->status = SharedStatus::TickCompleted;
#if defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
        } else if (shared->profile == RuntimeProfile::Mvp && result == m3Err_none &&
                   shared->fillCallCount == 1) {
#endif
#else
        if (result == m3Err_none && shared->fillCallCount == 1) {
#endif
#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
            shared->committedColor = shared->pendingColor;
#endif
            shared->completedGeneration = generation;
            shared->status = SharedStatus::TickCompleted;
        } else if (shared->status != SharedStatus::HostImportRejected) {
            shared->status = SharedStatus::TickTrapped;
        }
        k_sem_give(&sDoneSem);
    }
}

}  // namespace

namespace {
Result startLocked(const uint8_t* module, size_t moduleSize, k_timepoint_t deadline) {
    if (module == nullptr || moduleSize == 0 || moduleSize > sizeof(sShared.module)) {
        return Result::InvalidModule;
    }
    std::memcpy(sShared.module, module, moduleSize);
    sShared.moduleSize = moduleSize;

    struct k_mem_partition* partitions[] = {&rgbx_wasm3_partition, &z_libc_partition};
    int ret = k_mem_domain_init(&sSandboxDomain, ARRAY_SIZE(partitions), partitions);
    if (ret != 0) {
        LOG_ERR("Wasm sandbox domain init failed: %d", ret);
        stopLocked();
        return Result::RuntimeFailure;
    }

    k_tid_t tid = k_thread_create(
        &sSandboxThread, sSandboxStack, K_THREAD_STACK_SIZEOF(sSandboxStack), sandboxEntry,
        &sShared, nullptr, nullptr, CONFIG_APP_WASM3_MVP_THREAD_PRIORITY, K_USER, K_FOREVER);
    k_thread_name_set(tid, "wasm_sandbox");
#if defined(CONFIG_ZTEST)
    k_thread_access_grant(tid, &sRequestSem, &sDoneSem, &sRequestStartedForTest);
#else
    k_thread_access_grant(tid, &sRequestSem, &sDoneSem);
#endif
    ret = k_mem_domain_add_thread(&sSandboxDomain, tid);
    if (ret != 0) {
        LOG_ERR("Wasm sandbox domain attach failed: %d", ret);
        k_thread_abort(tid);
        (void)k_thread_join(tid, K_FOREVER);
        stopLocked();
        return Result::RuntimeFailure;
    }

    // Set before start so an immediate user-mode fault is recognized by the
    // lock-free fatal handler and by the supervisor's death check.
    sSandboxAlive = true;
    uint32_t cpuCycles = 0;
    uint32_t wallCycles = 0;
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
    uint32_t admissionCpuBudgetMs = CONFIG_APP_WASM3_V2_ADMISSION_CPU_BUDGET_MS;
#if defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
    if (sShared.profile == RuntimeProfile::Mvp) {
        admissionCpuBudgetMs = CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS;
    }
#endif
#else
    uint32_t admissionCpuBudgetMs = CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS;
#endif
    const TickVerdict verdict = waitForSandbox(deadline, HandshakeAction::StartThread,
                                               admissionCpuBudgetMs, cpuCycles, wallCycles);
    recordMemoryHighWater();

    Result result = resultFromVerdict(verdict);
    if (result == Result::Completed) {
        result = resultFromSharedStatus(sShared.status);
    }
    if (result != Result::Completed || sShared.status != SharedStatus::Ready) {
        LOG_ERR("Wasm sandbox admission failed at %s: %s (cpu %u us, wall %u us, arena %zu / %u B)",
                describeSharedStatus(sShared.status), describe(result),
                k_cyc_to_us_near32(cpuCycles), k_cyc_to_us_near32(wallCycles),
                m3_GetFixedHeapHighWater(),
                static_cast<unsigned int>(CONFIG_APP_WASM3_MVP_HEAP_SIZE));
        stopLocked();
        return result;
    }

    sReady = true;
    static bool readinessReported = false;
    if (!readinessReported) {
        readinessReported = true;
        LOG_INF("Wasm sandbox ready: module %zu B, arena %zu / %u B, stack peak %zu / %zu B",
                moduleSize, m3_GetFixedHeapHighWater(),
                static_cast<unsigned int>(CONFIG_APP_WASM3_MVP_HEAP_SIZE), sPeakThreadStackUsed,
                K_THREAD_STACK_SIZEOF(sSandboxStack));
    }
    return Result::Completed;
}
}  // namespace

#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
Result start(const uint8_t* module, size_t moduleSize, k_timepoint_t deadline) {
    RuntimeLockGuard lock;
    stopLocked();
    return startLocked(module, moduleSize, deadline);
}
#endif

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
Result startV2(const uint8_t* module, size_t moduleSize, k_timepoint_t deadline) {
    RuntimeLockGuard lock;
    stopLocked();
    sShared.profile = RuntimeProfile::V2;
    // The host-owned framebuffer has an explicit black initial state, so a
    // guest may retain it while incrementally constructing its first frame.
    sShared.frameCommitted = true;
    return startLocked(module, moduleSize, deadline);
}
#endif

#if !defined(CONFIG_APP_WASM3_V2_PROTOTYPE) || defined(CONFIG_APP_WASM3_MVP_COMPAT_TEST)
Result tick(uint32_t elapsedMs, k_timepoint_t deadline, TickOutput& output) {
    RuntimeLockGuard lock;
    if (!sReady || !sSandboxAlive
#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
        || sShared.profile != RuntimeProfile::Mvp
#endif
    ) {
        return Result::NotReady;
    }

    uint32_t generation = sNextGeneration++;
    if (generation == 0) {
        generation = sNextGeneration++;
    }
    sShared.requestElapsedMs = elapsedMs;
    sShared.requestGeneration = generation;
    sShared.completedGeneration = 0;
    sShared.committedColor = 0;
    sShared.status = SharedStatus::Empty;
    sShared.requestKind = RequestKind::Tick;

    uint32_t cpuCycles = 0;
    uint32_t wallCycles = 0;
    const TickVerdict verdict =
        waitForSandbox(deadline, HandshakeAction::PostRequest, CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS,
                       cpuCycles, wallCycles);
    recordMemoryHighWater();

    Result result = resultFromVerdict(verdict);
    if (result == Result::Completed) {
        result = resultFromSharedStatus(sShared.status);
    }
    if (result == Result::Completed && sShared.completedGeneration == generation &&
        sShared.status == SharedStatus::TickCompleted) {
        output.color = sShared.committedColor;
        output.arenaHighWater = m3_GetFixedHeapHighWater();
        return Result::Completed;
    }

    if (result == Result::Completed) {
        result = Result::Trap;
    }
    LOG_ERR("Wasm sandbox tick failed: %s (cpu %u us, wall %u us)", describe(result),
            k_cyc_to_us_near32(cpuCycles), k_cyc_to_us_near32(wallCycles));
    stopLocked();
    return result;
}
#endif

#if defined(CONFIG_APP_WASM3_V2_PROTOTYPE)
Result tickV2(uint32_t dtMs, const V2TickInputs& inputs, k_timepoint_t deadline,
              V2TickOutput& output) {
    RuntimeLockGuard lock;
    if (!sReady || !sSandboxAlive || sShared.profile != RuntimeProfile::V2) {
        return Result::NotReady;
    }

    uint32_t generation = sNextGeneration++;
    if (generation == 0) {
        generation = sNextGeneration++;
    }
    sShared.requestElapsedMs = dtMs;
    sShared.requestGeneration = generation;
    sShared.completedGeneration = 0;
    std::memcpy(sShared.params, inputs.params.data(), sizeof(sShared.params));
    std::memcpy(sShared.paramStrings, inputs.paramStrings.data(), sizeof(sShared.paramStrings));
    for (size_t i = 0; i < kV2StringParameterCount; ++i) {
        sShared.paramStrings[i][kV2StringParameterSize - 1] = '\0';
    }
    std::memcpy(sShared.accelMilli, inputs.accelMilli.data(), sizeof(sShared.accelMilli));
    std::memcpy(sShared.gyroMilli, inputs.gyroMilli.data(), sizeof(sShared.gyroMilli));
    std::memcpy(sShared.audioBandQ16, inputs.audioBandQ16.data(), sizeof(sShared.audioBandQ16));
    std::memcpy(sShared.audioDisplayQ16, inputs.audioDisplayQ16.data(),
                sizeof(sShared.audioDisplayQ16));
    sShared.audioBeatMask = inputs.audioBeatMask;
    sShared.buttonsPressed = inputs.buttonsPressed;
    sShared.status = SharedStatus::Empty;
    sShared.requestKind = RequestKind::Tick;

    uint32_t cpuCycles = 0;
    uint32_t wallCycles = 0;
    const TickVerdict verdict =
        waitForSandbox(deadline, HandshakeAction::PostRequest, CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS,
                       cpuCycles, wallCycles);
    recordMemoryHighWater();

    Result result = resultFromVerdict(verdict);
    if (result == Result::Completed) {
        result = resultFromSharedStatus(sShared.status);
    }
    if (result == Result::Completed && sShared.completedGeneration == generation &&
        sShared.status == SharedStatus::TickCompleted) {
        std::memcpy(output.pixels.data(), sShared.pixels, sizeof(sShared.pixels));
        // frameCommitted in the mailbox means that a complete host-owned frame
        // exists and may be retained. Report whether this tick published a new
        // frame separately, otherwise every retained tick looks like a publish.
        output.frameCommitted = sShared.setSpanCallCount == kV2SpanCallsPerTick;
        output.goodMoment = sShared.goodMoment != 0;
        output.diagnosticCount = sShared.diagnosticCount;
        std::memcpy(output.diagnostics.data(), sShared.diagnostics,
                    sShared.diagnosticCount * sizeof(V2Diagnostic));
        output.arenaHighWater = m3_GetFixedHeapHighWater();
        output.cpuTimeUs = k_cyc_to_us_near32(cpuCycles);
        output.wallTimeUs = k_cyc_to_us_near32(wallCycles);
        return Result::Completed;
    }

    if (result == Result::Completed) {
        result = Result::Trap;
    }
    LOG_ERR("Wasm v2 sandbox tick failed: %s, trap %s (cpu %u us, wall %u us)", describe(result),
            describeTrapReason(sShared.trapReason), k_cyc_to_us_near32(cpuCycles),
            k_cyc_to_us_near32(wallCycles));
    stopLocked();
    return result;
}
#endif

void stop() {
    RuntimeLockGuard lock;
    stopLocked();
}

bool isCurrentSandboxThread() {
    return k_current_get() == &sSandboxThread;
}

size_t peakArenaHighWater() {
    return sPeakArenaHighWater;
}

const char* describe(Result result) {
    switch (result) {
        case Result::Completed:
            return "completed";
        case Result::NotReady:
            return "not ready";
        case Result::InvalidModule:
            return "module admission failed";
        case Result::RuntimeFailure:
            return "runtime setup failed";
        case Result::Trap:
            return "guest trapped or produced invalid output";
        case Result::CpuBudgetExceeded:
            return "CPU budget exceeded";
        case Result::SandboxDied:
            return "sandbox thread died";
        case Result::WallBackstopExceeded:
            return "wall backstop exceeded";
    }
    return "unknown";
}

#if defined(CONFIG_ZTEST)
Result triggerMemoryFaultForTest(k_timepoint_t deadline) {
    RuntimeLockGuard lock;
    if (!sReady || !sSandboxAlive) {
        return Result::NotReady;
    }

    sShared.requestKind = RequestKind::MemoryFault;
    sShared.faultAddress = reinterpret_cast<uintptr_t>(&sKernelOnlyCanary);
    uint32_t cpuCycles = 0;
    uint32_t wallCycles = 0;
    const TickVerdict verdict =
        waitForSandbox(deadline, HandshakeAction::PostRequest, CONFIG_APP_WASM3_MVP_CPU_BUDGET_MS,
                       cpuCycles, wallCycles);
    const Result result = resultFromVerdict(verdict);
    stopLocked();
    return result;
}

bool waitForRequestStartForTest(k_timeout_t timeout) {
    return k_sem_take(&sRequestStartedForTest, timeout) == 0;
}
#endif

}  // namespace wasm_mvp_runtime
