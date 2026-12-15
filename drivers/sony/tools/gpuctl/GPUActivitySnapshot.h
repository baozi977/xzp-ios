// SPDX-License-Identifier: BSD-2-Clause
#pragma once
// Pure C++ read-only GPU activity snapshot evaluator and formatter (ro146).
// Contains zero Metal, Objective-C, or submission calls; shared directly by
// metalctl (iOS ARM64) and test_activity_snapshot (Linux host).
// Extends schema_version 1 backwards-compatibly with:
//   (a) LiveSnapshot / GPUStatistics 34-stage CPU/GPU pipeline timings,
//   (b) GPUJobHistory::Record CPU lifecycle timestamps & stage ticks,
//   (c) per-type GPUResourceActivity failure/byte/tick breakdowns, and
//   (d) GPUFaultStatus/IRQs/CPError/Rptr/Wptr/Sequence/PID + GPURecovery* IORegistry state.

#include "GPUJobActivity.h"
#include "GPUNativeCompletion.h"
#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace GPU { namespace ActivitySnapshot {

static_assert(sizeof(GPU::JobActivity::Record) == 248, "GPUJobActivity Record ABI");
static_assert(sizeof(GPU::JobActivity::History) == 507960, "GPUJobActivity History ABI");
static_assert(sizeof(GPU::JobActivity::Resources) == 1208, "GPUResourceActivity ABI");
static_assert(sizeof(GPU::JobActivity::ShaderObjects) == 48, "GPUShaderObjectActivity ABI");
static_assert(sizeof(GPU::JobActivity::RasterStates) == 64, "GPURasterStateActivity ABI");
static_assert(sizeof(GPU::Diagnostics::LiveSnapshot) == 2960, "GPUDiagnostics LiveSnapshot ABI");
static_assert(sizeof(GPU::Diagnostics::Snapshot) == 3216, "GPUDiagnostics Snapshot ABI");
static_assert(sizeof(GPU::Diagnostics::AddressSpaces::Snapshot) == 1120, "GPUAddressSpaces Snapshot ABI");
static_assert(GPU::Diagnostics::StageCount == 34, "GPUDiagnostics 34-stage timing array ABI");

constexpr unsigned MaxRecentJobs = 48;
constexpr unsigned MaxRecentBucket = 24;

struct ByteSlice {
    const uint8_t *data = nullptr;
    size_t size = 0;
    bool present = false;
    bool wrongType = false;
};

struct FallbackRegistryScalars {
    bool hasNativeSubmitted = false, hasNativeCompleted = false, hasNativeFailed = false, hasNativeShaderOps = false;
    uint64_t nativeSubmitted = 0, nativeCompleted = 0, nativeFailed = 0, nativeShaderOps = 0;
    bool hasCompositorSubmitted = false, hasCompositorCompleted = false, hasCompositorFailed = false, hasCompositorShaderOps = false;
    uint64_t compositorSubmitted = 0, compositorCompleted = 0, compositorFailed = 0, compositorShaderOps = 0;
};

struct FaultRegistryScalars {
    bool hasFaultStatus = false, hasFaultIRQs = false, hasFaultCPError = false;
    bool hasFaultRptr = false, hasFaultWptr = false, hasFaultSequence = false, hasFaultPID = false;
    uint64_t faultStatus = 0, faultIRQs = 0, faultCPError = 0;
    uint64_t faultRptr = 0, faultWptr = 0, faultSequence = 0, faultPID = 0;

    bool hasRecoveryAttempts = false, hasRecoveryCount = false, hasRecoveryStage = false, hasRecoveryResult = false;
    uint64_t recoveryAttempts = 0, recoveryCount = 0, recoveryStage = 0, recoveryResult = 0;

    bool hasRecoveryPending = false, recoveryPending = false;
    bool hasHardwareReady = false, hardwareReady = false;
    bool hasNativeSubmission = false, nativeSubmission = false;

    bool anyFaultProperty() const {
        return hasFaultStatus || hasFaultIRQs || hasFaultCPError || hasFaultRptr || hasFaultWptr ||
               hasFaultSequence || hasFaultPID;
    }
    bool anyPresent() const {
        return anyFaultProperty() || hasRecoveryAttempts || hasRecoveryCount || hasRecoveryStage ||
               hasRecoveryResult || hasRecoveryPending || hasHardwareReady || hasNativeSubmission;
    }
};

struct RawInput {
    const char *serviceClass = "QcomGPU";
    uint64_t registryID = 0;
    uint64_t sinceOrdinal = 0;

    bool liveAccessible = false;
    int32_t liveOpenStatus = 0;

    int32_t liveScope0Status = 0;
    size_t liveScope0Bytes = 0;
    uint32_t liveScope0Scalars = 0;
    GPU::Diagnostics::LiveSnapshot liveScope0{};

    int32_t liveScope1Status = 0;
    size_t liveScope1Bytes = 0;
    uint32_t liveScope1Scalars = 0;
    GPU::Diagnostics::LiveSnapshot liveScope1{};

    ByteSlice gpuStatistics{};
    ByteSlice gpuJobHistory{};
    ByteSlice gpuResourceActivity{};
    ByteSlice gpuShaderObjectActivity{};
    ByteSlice gpuRasterStateActivity{};
    ByteSlice gpuAddressSpaceStatistics{};
    FallbackRegistryScalars fallbackScalars{};
    FaultRegistryScalars faultScalars{};
};

struct KindTotals {
    uint64_t marker = 0;
    uint64_t transfer = 0;
    uint64_t compute = 0;
    uint64_t render = 0;
};

struct ScopeSummary {
    const char *source = "unavailable";
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t failed = 0;
    uint64_t shaderOperations = 0;
    uint64_t accepted = 0;
    uint64_t rejected = 0;
    uint32_t lastResult = 0;
    GPU::Diagnostics::Kinds kinds{};
    GPU::Diagnostics::Timing timing[GPU::Diagnostics::StageCount]{};
    GPU::Diagnostics::CoreClock core{};
    GPU::Diagnostics::CoreClock busy{};
    uint64_t addressSpaceValidationFailures = 0;
};

struct ResourceScopeSummary {
    uint64_t calls = 0;
    uint64_t failures = 0;
    uint64_t bytes = 0;
    uint64_t ticks = 0;
    uint64_t invalid = 0;
    uint64_t byTypeCalls[GPU::JobActivity::ResourceTypes]{};
    uint64_t byTypeFailures[GPU::JobActivity::ResourceTypes]{};
    uint64_t byTypeBytes[GPU::JobActivity::ResourceTypes]{};
    uint64_t byTypeTicks[GPU::JobActivity::ResourceTypes]{};
};

struct PidSummary {
    uint32_t pid = 0;
    std::string name;
    uint64_t admitted = 0;
    uint64_t successful = 0;
    uint64_t failed = 0;
    uint64_t compositor = 0;
    uint64_t hardwareInterval = 0;
    uint64_t positiveGpuInterval = 0;
    KindTotals kinds{};
    uint64_t shaderOperations = 0;
    uint64_t gpuTicksSum = 0;
    uint64_t gpuTicksMax = 0;
    uint64_t encodingTicksSum = 0;
    uint64_t encodingTicksMax = 0;
    uint64_t addressSpaceTicksSum = 0;
    uint64_t addressSpaceTicksMax = 0;
    uint64_t fenceTicksSum = 0;
    uint64_t fenceTicksMax = 0;
    uint64_t cpuLifecycleTicksSum = 0;
    uint64_t cpuLifecycleTicksMax = 0;
    uint64_t surfaceOverflowJobs = 0;
    std::vector<uint32_t> writtenSurfaces;
};

struct JobSummary {
    uint64_t ordinal = 0;
    uint32_t pid = 0;
    std::string name;
    uint32_t sequence = 0;
    uint32_t stamp = 0;
    uint32_t flags = 0;
    uint32_t kinds = 0;
    uint32_t shaderOperations = 0;
    uint32_t ringDepth = 0;
    uint64_t prepareBegin = 0;
    uint64_t admitted = 0;
    uint64_t submitted = 0;
    uint64_t observed = 0;
    uint64_t retireBegin = 0;
    uint64_t retireEnd = 0;
    uint64_t preflightTicks = 0;
    uint64_t encodingTicks = 0;
    uint64_t addressSpaceTicks = 0;
    uint64_t fenceTicks = 0;
    uint32_t gmemTiles = 0;
    uint64_t gmemLoadTicks = 0;
    uint64_t gmemDrawTicks = 0;
    uint64_t gmemStoreTicks = 0;
    uint64_t gpuBegin = 0;
    uint64_t gpuEnd = 0;
    uint64_t gpuTicks = 0;
    std::vector<uint32_t> writtenSurfaces;
};

struct WindowSummary {
    uint64_t sinceOrdinal = 0;
    uint32_t matchedJobs = 0;
    uint64_t admitted = 0;
    uint64_t successful = 0;
    uint64_t failed = 0;
    uint64_t compositor = 0;
    uint64_t compositorSuccessful = 0;
    uint64_t compositorFailed = 0;
    uint64_t hardwareInterval = 0;
    uint64_t positiveGpuInterval = 0;
    KindTotals kinds{};
    uint64_t shaderOperations = 0;
    uint64_t gpuTicksSum = 0;
    uint64_t gpuTicksMax = 0;
    uint64_t encodingTicksSum = 0;
    uint64_t encodingTicksMax = 0;
    uint64_t addressSpaceTicksSum = 0;
    uint64_t addressSpaceTicksMax = 0;
    uint64_t fenceTicksSum = 0;
    uint64_t fenceTicksMax = 0;
    uint64_t cpuLifecycleTicksSum = 0;
    uint64_t cpuLifecycleTicksMax = 0;
    std::vector<uint32_t> writtenSurfaces;
    std::vector<uint32_t> compositorWrittenSurfaces;
};

struct Report {
    bool valid = false;
    std::string error;

    std::string serviceClass = "QcomGPU";
    uint64_t registryID = 0;
    uint64_t sinceOrdinal = 0;

    bool liveAvailable = false;
    int32_t liveOpenStatus = 0;
    GPU::Diagnostics::LiveSnapshot live0{};
    GPU::Diagnostics::LiveSnapshot live1{};

    bool statisticsPresent = false;
    GPU::Diagnostics::Snapshot statistics{};

    bool addressSpacesPresent = false;
    GPU::Diagnostics::AddressSpaces::Snapshot addressSpaces{};

    bool historyPresent = false;
    uint64_t historySequence = 0;
    uint64_t historyTotal = 0;
    uint32_t historyCount = 0;
    uint32_t historyCapacity = GPU::JobActivity::Capacity;
    uint64_t historyTimebaseTicks = 0;
    uint64_t historyTimebaseNs = 0;
    uint64_t oldestOrdinal = 0;
    uint64_t newestOrdinal = 0;
    bool ringWrapped = false;
    uint64_t gapOrdinals = 0;

    bool resourcesPresent = false;
    uint64_t resourcesSequence = 0;
    ResourceScopeSummary nativeResources{};
    ResourceScopeSummary compositorResources{};

    bool shaderObjectsPresent = false;
    uint64_t shaderObjectsSequence = 0;
    GPU::JobActivity::ShaderObjectMetrics nativeShaderObjects{};
    GPU::JobActivity::ShaderObjectMetrics compositorShaderObjects{};

    bool rasterStatesPresent = false;
    uint64_t rasterStatesSequence = 0;
    GPU::JobActivity::RasterStateMetrics nativeRasterStates{};
    GPU::JobActivity::RasterStateMetrics compositorRasterStates{};

    FaultRegistryScalars fault{};

    ScopeSummary native{};
    ScopeSummary compositor{};
    WindowSummary window{};
    std::vector<PidSummary> perPid;
    std::vector<JobSummary> recentJobs;
};

inline bool parseSinceOrdinal(const char *text, uint64_t &value) {
    if (!text || !text[0]) return false;
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
    }
    errno = 0;
    char *end = nullptr;
    unsigned long long parsed = strtoull(text, &end, 10);
    if (errno != 0 || !end || *end != '\0') return false;
    value = uint64_t(parsed);
    return true;
}

inline bool validAddressSpaces(const GPU::Diagnostics::AddressSpaces::Snapshot &as) {
    using namespace GPU::Diagnostics::AddressSpaces;
    return as.version == Version &&
           as.bytes == sizeof(as) &&
           as.phaseCount == PhaseCount &&
           as.detailPeriod == DetailPeriod &&
           as.timebaseSpanTicks != 0 &&
           as.enabled <= 1 &&
           as.capacity == 64 &&
           as.cached <= as.capacity;
}

inline bool validWorkCountsPair(const GPU::Diagnostics::WorkCounts &all,
                                const GPU::Diagnostics::WorkCounts &comp) {
    return comp.submitted <= all.submitted &&
           comp.completed <= all.completed &&
           comp.failed <= all.failed &&
           comp.shaderOperations <= all.shaderOperations;
}

inline bool validLiveSnapshot(const GPU::Diagnostics::LiveSnapshot &s, uint32_t expectedScope) {
    return s.version == GPU::Diagnostics::LiveVersion &&
           s.bytes == sizeof(s) &&
           s.scope == expectedScope &&
           s.reserved == 0 &&
           s.sequence != 0 &&
           s.endTicks >= s.beginTicks &&
           s.timebaseSpanTicks != 0 &&
           s.poolCapacity == GPU::MaxJobs &&
           s.poolCached <= s.poolCapacity &&
           s.metrics.reserved == 0 &&
           validAddressSpaces(s.addressSpaces) &&
           validWorkCountsPair(s.native, s.compositor);
}

inline bool validDiagnosticsSnapshot(const GPU::Diagnostics::Snapshot &s) {
    return s.version == GPU::Diagnostics::Version &&
           s.bytes == sizeof(s) &&
           s.kindCount == GPU::Diagnostics::KindCount &&
           s.stageCount == GPU::Diagnostics::StageCount &&
           s.timebaseSpanTicks != 0 &&
           s.poolCapacity == GPU::MaxJobs &&
           s.poolCached <= s.poolCapacity &&
           s.native.reserved == 0 &&
           s.compositor.reserved == 0;
}

inline bool validJobRecord(const GPU::JobActivity::Record &r, uint64_t expectedOrdinal) {
    if (r.ordinal != expectedOrdinal ||
        r.reserved != 0 ||
        (r.flags & ~31u) != 0 ||
        !(r.flags & GPU::JobActivity::Admitted) ||
        r.writtenSurfaceCount > 4 ||
        ((r.flags & GPU::JobActivity::HardwareInterval) && (!r.gpuBegin || r.gpuEnd < r.gpuBegin)) ||
        r.prepareBegin > r.admitted ||
        r.retireBegin < r.admitted ||
        r.retireEnd < r.retireBegin ||
        r.indexBytes > GPU::Native::IndexSnapshotLimit ||
        r.indexSnapshotTicks > r.encodingTicks ||
        r.indexAcquireTicks > r.encodingTicks ||
        ((r.flags & GPU::JobActivity::Successful) && (!r.sequence || !r.submitted || r.observed < r.submitted))) {
        return false;
    }
    for (unsigned i = r.writtenSurfaceCount; i < 4; ++i) {
        if (r.writtenSurfaces[i] != 0) return false;
    }
    return true;
}

inline bool validJobHistory(const GPU::JobActivity::History &h, std::string &why) {
    if (h.version != GPU::JobActivity::Version ||
        h.bytes != sizeof(GPU::JobActivity::History) ||
        h.capacity != GPU::JobActivity::Capacity ||
        h.count > GPU::JobActivity::Capacity ||
        h.next >= GPU::JobActivity::Capacity ||
        h.total < h.count ||
        (h.count < GPU::JobActivity::Capacity && h.count != h.total) ||
        (h.total < UINT64_MAX && h.next != (h.total % GPU::JobActivity::Capacity)) ||
        h.reserved != 0 ||
        h.timebaseTicks == 0) {
        why = "invalid-job-history-header";
        return false;
    }
    for (unsigned i = 0; i < h.count; ++i) {
        const auto &r = h.oldest(i);
        const uint64_t expectedOrdinal = (h.total - h.count) + uint64_t(i) + 1;
        if (!validJobRecord(r, expectedOrdinal)) {
            why = "invalid-job-history-record";
            return false;
        }
    }
    return true;
}

inline bool validResources(const GPU::JobActivity::Resources &r) {
    if (r.version != GPU::JobActivity::Version ||
        r.bytes != sizeof(GPU::JobActivity::Resources) ||
        r.types != GPU::JobActivity::ResourceTypes ||
        r.classes != GPU::JobActivity::SizeClasses ||
        r.timebaseTicks == 0) {
        return false;
    }
    const GPU::JobActivity::ResourceMetrics *scopes[2] = {&r.native, &r.compositor};
    for (const auto *scope : scopes) {
        for (unsigned t = 0; t < GPU::JobActivity::ResourceTypes; ++t) {
            for (unsigned c = 0; c < GPU::JobActivity::SizeClasses; ++c) {
                const auto &bin = scope->bins[t][c];
                if (bin.calls < UINT64_MAX && bin.failures > bin.calls) return false;
            }
        }
    }
    return true;
}

inline ResourceScopeSummary summarizeResources(const GPU::JobActivity::ResourceMetrics &m) {
    ResourceScopeSummary out{};
    out.invalid = m.invalid;
    for (unsigned t = 0; t < GPU::JobActivity::ResourceTypes; ++t) {
        for (unsigned c = 0; c < GPU::JobActivity::SizeClasses; ++c) {
            const auto &bin = m.bins[t][c];
            GPU::Diagnostics::add(out.calls, bin.calls);
            GPU::Diagnostics::add(out.failures, bin.failures);
            GPU::Diagnostics::add(out.bytes, bin.bytes);
            GPU::Diagnostics::add(out.ticks, bin.ticks);
            GPU::Diagnostics::add(out.byTypeCalls[t], bin.calls);
            GPU::Diagnostics::add(out.byTypeFailures[t], bin.failures);
            GPU::Diagnostics::add(out.byTypeBytes[t], bin.bytes);
            GPU::Diagnostics::add(out.byTypeTicks[t], bin.ticks);
        }
    }
    return out;
}

inline void addKindMask(KindTotals &totals, uint32_t rawMask) {
    const uint32_t mask = GPU::Diagnostics::normalizeKinds(rawMask);
    if (mask & GPU::Diagnostics::Marker) GPU::Diagnostics::add(totals.marker);
    if (mask & GPU::Diagnostics::Transfer) GPU::Diagnostics::add(totals.transfer);
    if (mask & GPU::Diagnostics::Compute) GPU::Diagnostics::add(totals.compute);
    if (mask & GPU::Diagnostics::Render) GPU::Diagnostics::add(totals.render);
}

inline void insertUniqueSurface(std::vector<uint32_t> &vec, uint32_t id) {
    if (!id) return;
    auto it = std::lower_bound(vec.begin(), vec.end(), id);
    if (it == vec.end() || *it != id) {
        vec.insert(it, id);
    }
}

template <typename NameResolver>
inline Report evaluate(const RawInput &in, NameResolver &&resolveName) {
    Report out{};
    out.serviceClass = in.serviceClass ? in.serviceClass : "QcomGPU";
    out.registryID = in.registryID;
    out.sinceOrdinal = in.sinceOrdinal;
    out.liveOpenStatus = in.liveOpenStatus;
    out.fault = in.faultScalars;

    auto fail = [&](const char *reason) -> Report {
        out.valid = false;
        out.error = reason;
        return out;
    };

    if (in.liveAccessible) {
        if (in.liveScope0Status != 0 || in.liveScope0Scalars != 0 ||
            in.liveScope0Bytes != sizeof(GPU::Diagnostics::LiveSnapshot) ||
            !validLiveSnapshot(in.liveScope0, 0)) {
            return fail("invalid-live-scope0");
        }
        if (in.liveScope1Status != 0 || in.liveScope1Scalars != 0 ||
            in.liveScope1Bytes != sizeof(GPU::Diagnostics::LiveSnapshot) ||
            !validLiveSnapshot(in.liveScope1, 1) ||
            in.liveScope1.sequence < in.liveScope0.sequence) {
            return fail("invalid-live-scope1");
        }
        out.liveAvailable = true;
        out.live0 = in.liveScope0;
        out.live1 = in.liveScope1;
    }

    if (in.gpuStatistics.present) {
        if (in.gpuStatistics.wrongType || !in.gpuStatistics.data ||
            in.gpuStatistics.size != sizeof(GPU::Diagnostics::Snapshot)) {
            return fail("malformed-gpu-statistics-size");
        }
        memcpy(&out.statistics, in.gpuStatistics.data, sizeof(out.statistics));
        if (!validDiagnosticsSnapshot(out.statistics)) {
            return fail("malformed-gpu-statistics-fields");
        }
        out.statisticsPresent = true;
    }

    if (in.gpuAddressSpaceStatistics.present) {
        if (in.gpuAddressSpaceStatistics.wrongType || !in.gpuAddressSpaceStatistics.data ||
            in.gpuAddressSpaceStatistics.size != sizeof(GPU::Diagnostics::AddressSpaces::Snapshot)) {
            return fail("malformed-gpu-address-space-statistics-size");
        }
        memcpy(&out.addressSpaces, in.gpuAddressSpaceStatistics.data, sizeof(out.addressSpaces));
        if (!validAddressSpaces(out.addressSpaces)) {
            return fail("malformed-gpu-address-space-statistics-fields");
        }
        out.addressSpacesPresent = true;
    }

    if (!out.liveAvailable && !out.statisticsPresent) {
        return fail("no-gpu-telemetry-available");
    }

    if (out.liveAvailable) {
        if (!in.gpuJobHistory.present) return fail("missing-gpu-job-history");
        if (!in.gpuResourceActivity.present) return fail("missing-gpu-resource-activity");
        if (!in.gpuShaderObjectActivity.present) return fail("missing-gpu-shader-object-activity");
        if (!in.gpuRasterStateActivity.present) return fail("missing-gpu-raster-state-activity");
    }

    if (in.gpuResourceActivity.present) {
        if (in.gpuResourceActivity.wrongType || !in.gpuResourceActivity.data ||
            in.gpuResourceActivity.size != sizeof(GPU::JobActivity::Resources)) {
            return fail("malformed-gpu-resource-activity-size");
        }
        GPU::JobActivity::Resources res{};
        memcpy(&res, in.gpuResourceActivity.data, sizeof(res));
        if (!validResources(res)) {
            return fail("malformed-gpu-resource-activity-fields");
        }
        out.resourcesPresent = true;
        out.resourcesSequence = res.sequence;
        out.nativeResources = summarizeResources(res.native);
        out.compositorResources = summarizeResources(res.compositor);
    }

    if (in.gpuShaderObjectActivity.present) {
        if (in.gpuShaderObjectActivity.wrongType || !in.gpuShaderObjectActivity.data ||
            in.gpuShaderObjectActivity.size != sizeof(GPU::JobActivity::ShaderObjects)) {
            return fail("malformed-gpu-shader-object-activity-size");
        }
        GPU::JobActivity::ShaderObjects so{};
        memcpy(&so, in.gpuShaderObjectActivity.data, sizeof(so));
        if (so.version != GPU::JobActivity::Version || so.bytes != sizeof(so)) {
            return fail("malformed-gpu-shader-object-activity-fields");
        }
        out.shaderObjectsPresent = true;
        out.shaderObjectsSequence = so.sequence;
        out.nativeShaderObjects = so.native;
        out.compositorShaderObjects = so.compositor;
    }

    if (in.gpuRasterStateActivity.present) {
        if (in.gpuRasterStateActivity.wrongType || !in.gpuRasterStateActivity.data ||
            in.gpuRasterStateActivity.size != sizeof(GPU::JobActivity::RasterStates)) {
            return fail("malformed-gpu-raster-state-activity-size");
        }
        GPU::JobActivity::RasterStates rs{};
        memcpy(&rs, in.gpuRasterStateActivity.data, sizeof(rs));
        if (rs.version != GPU::JobActivity::Version || rs.bytes != sizeof(rs)) {
            return fail("malformed-gpu-raster-state-activity-fields");
        }
        out.rasterStatesPresent = true;
        out.rasterStatesSequence = rs.sequence;
        out.nativeRasterStates = rs.native;
        out.compositorRasterStates = rs.compositor;
    }

    // Populate global native & compositor ScopeSummary from LiveSnapshot (preferred) or GPUStatistics fallback.
    if (out.liveAvailable) {
        out.native.source = "live";
        out.native.submitted = out.live0.native.submitted;
        out.native.completed = out.live0.native.completed;
        out.native.failed = out.live0.native.failed;
        out.native.shaderOperations = out.live0.native.shaderOperations;
        out.native.accepted = out.live0.metrics.accepted;
        out.native.rejected = out.live0.metrics.rejected;
        out.native.lastResult = out.live0.metrics.lastResult;
        out.native.kinds = out.live0.metrics.kinds;
        memcpy(out.native.timing, out.live0.metrics.timing, sizeof(out.native.timing));
        out.native.core = out.live0.core;
        out.native.busy = out.live0.busy;
        out.native.addressSpaceValidationFailures = out.live0.addressSpaces.validationFailures;

        out.compositor.source = "live";
        out.compositor.submitted = out.live1.compositor.submitted;
        out.compositor.completed = out.live1.compositor.completed;
        out.compositor.failed = out.live1.compositor.failed;
        out.compositor.shaderOperations = out.live1.compositor.shaderOperations;
        out.compositor.accepted = out.live1.metrics.accepted;
        out.compositor.rejected = out.live1.metrics.rejected;
        out.compositor.lastResult = out.live1.metrics.lastResult;
        out.compositor.kinds = out.live1.metrics.kinds;
        memcpy(out.compositor.timing, out.live1.metrics.timing, sizeof(out.compositor.timing));
        out.compositor.core = out.live1.core;
        out.compositor.busy = out.live1.busy;
        out.compositor.addressSpaceValidationFailures = out.live1.addressSpaces.validationFailures;
    } else if (out.statisticsPresent) {
        const auto &fb = in.fallbackScalars;
        out.native.source = "registry";
        out.native.accepted = out.statistics.native.accepted;
        out.native.rejected = out.statistics.native.rejected;
        out.native.lastResult = out.statistics.native.lastResult;
        out.native.kinds = out.statistics.native.kinds;
        memcpy(out.native.timing, out.statistics.native.timing, sizeof(out.native.timing));
        out.native.core = out.statistics.nativeCore;
        out.native.busy = out.statistics.nativeBusy;
        out.native.submitted = fb.hasNativeSubmitted ? fb.nativeSubmitted : out.statistics.native.accepted;
        out.native.completed = fb.hasNativeCompleted ? fb.nativeCompleted : 0;
        out.native.failed = fb.hasNativeFailed ? fb.nativeFailed : 0;
        out.native.shaderOperations = fb.hasNativeShaderOps ? fb.nativeShaderOps : 0;
        out.native.addressSpaceValidationFailures = out.addressSpacesPresent ? out.addressSpaces.validationFailures : 0;

        out.compositor.source = "registry";
        out.compositor.accepted = out.statistics.compositor.accepted;
        out.compositor.rejected = out.statistics.compositor.rejected;
        out.compositor.lastResult = out.statistics.compositor.lastResult;
        out.compositor.kinds = out.statistics.compositor.kinds;
        memcpy(out.compositor.timing, out.statistics.compositor.timing, sizeof(out.compositor.timing));
        out.compositor.core = out.statistics.compositorCore;
        out.compositor.busy = out.statistics.compositorBusy;
        out.compositor.submitted = fb.hasCompositorSubmitted ? fb.compositorSubmitted : out.statistics.compositor.accepted;
        out.compositor.completed = fb.hasCompositorCompleted ? fb.compositorCompleted : 0;
        out.compositor.failed = fb.hasCompositorFailed ? fb.compositorFailed : 0;
        out.compositor.shaderOperations = fb.hasCompositorShaderOps ? fb.compositorShaderOps : 0;
        out.compositor.addressSpaceValidationFailures = out.addressSpacesPresent ? out.addressSpaces.validationFailures : 0;
    }

    out.window.sinceOrdinal = in.sinceOrdinal;

    if (in.gpuJobHistory.present) {
        if (in.gpuJobHistory.wrongType || !in.gpuJobHistory.data ||
            in.gpuJobHistory.size != sizeof(GPU::JobActivity::History)) {
            return fail("malformed-gpu-job-history-size");
        }
        auto historyPtr = std::make_unique<GPU::JobActivity::History>();
        memcpy(historyPtr.get(), in.gpuJobHistory.data, sizeof(GPU::JobActivity::History));
        const auto &h = *historyPtr;
        std::string historyErr;
        if (!validJobHistory(h, historyErr)) {
            return fail(historyErr.c_str());
        }
        out.historyPresent = true;
        out.historySequence = h.sequence;
        out.historyTotal = h.total;
        out.historyCount = h.count;
        out.historyCapacity = h.capacity;
        out.historyTimebaseTicks = h.timebaseTicks;
        out.historyTimebaseNs = h.timebaseNs;
        out.oldestOrdinal = h.count ? (h.total - h.count + 1) : 0;
        out.newestOrdinal = h.count ? h.total : 0;
        out.ringWrapped = h.total > h.capacity;
        if (h.count > 0 && in.sinceOrdinal < UINT64_MAX && out.oldestOrdinal > in.sinceOrdinal + 1) {
            out.gapOrdinals = out.oldestOrdinal - (in.sinceOrdinal + 1);
        }

        std::vector<unsigned> matchedIndices;
        matchedIndices.reserve(h.count);
        for (unsigned i = 0; i < h.count; ++i) {
            const auto &r = h.oldest(i);
            if (r.ordinal <= in.sinceOrdinal) continue;
            matchedIndices.push_back(i);

            ++out.window.matchedJobs;
            ++out.window.admitted;
            const bool ok = (r.flags & GPU::JobActivity::Successful) != 0;
            const bool comp = (r.flags & GPU::JobActivity::Compositor) != 0;
            const bool hw = (r.flags & GPU::JobActivity::HardwareInterval) != 0;
            const uint64_t ticks = hw ? (r.gpuEnd - r.gpuBegin) : 0;
            const uint64_t cpuLife = (r.retireEnd >= r.prepareBegin && r.prepareBegin != 0) ? (r.retireEnd - r.prepareBegin) : 0;

            if (ok) ++out.window.successful;
            else ++out.window.failed;
            if (comp) {
                ++out.window.compositor;
                if (ok) ++out.window.compositorSuccessful;
                else ++out.window.compositorFailed;
            }
            if (hw) {
                ++out.window.hardwareInterval;
                if (ticks > 0) ++out.window.positiveGpuInterval;
                GPU::Diagnostics::add(out.window.gpuTicksSum, ticks);
                if (ticks > out.window.gpuTicksMax) out.window.gpuTicksMax = ticks;
            }
            GPU::Diagnostics::add(out.window.encodingTicksSum, r.encodingTicks);
            if (r.encodingTicks > out.window.encodingTicksMax) out.window.encodingTicksMax = r.encodingTicks;
            GPU::Diagnostics::add(out.window.addressSpaceTicksSum, r.addressSpaceTicks);
            if (r.addressSpaceTicks > out.window.addressSpaceTicksMax) out.window.addressSpaceTicksMax = r.addressSpaceTicks;
            GPU::Diagnostics::add(out.window.fenceTicksSum, r.fenceTicks);
            if (r.fenceTicks > out.window.fenceTicksMax) out.window.fenceTicksMax = r.fenceTicks;
            GPU::Diagnostics::add(out.window.cpuLifecycleTicksSum, cpuLife);
            if (cpuLife > out.window.cpuLifecycleTicksMax) out.window.cpuLifecycleTicksMax = cpuLife;

            addKindMask(out.window.kinds, r.kinds);
            GPU::Diagnostics::add(out.window.shaderOperations, r.shaderOperations);
            for (unsigned s = 0; s < r.writtenSurfaceCount; ++s) {
                insertUniqueSurface(out.window.writtenSurfaces, r.writtenSurfaces[s]);
                if (comp) insertUniqueSurface(out.window.compositorWrittenSurfaces, r.writtenSurfaces[s]);
            }

            auto pidIt = std::lower_bound(out.perPid.begin(), out.perPid.end(), r.pid,
                [](const PidSummary &entry, uint32_t targetPid) { return entry.pid < targetPid; });
            if (pidIt == out.perPid.end() || pidIt->pid != r.pid) {
                PidSummary created{};
                created.pid = r.pid;
                created.name = resolveName(r.pid);
                pidIt = out.perPid.insert(pidIt, std::move(created));
            }
            auto &ps = *pidIt;
            ++ps.admitted;
            if (ok) ++ps.successful;
            else ++ps.failed;
            if (comp) ++ps.compositor;
            if (hw) {
                ++ps.hardwareInterval;
                if (ticks > 0) ++ps.positiveGpuInterval;
                GPU::Diagnostics::add(ps.gpuTicksSum, ticks);
                if (ticks > ps.gpuTicksMax) ps.gpuTicksMax = ticks;
            }
            GPU::Diagnostics::add(ps.encodingTicksSum, r.encodingTicks);
            if (r.encodingTicks > ps.encodingTicksMax) ps.encodingTicksMax = r.encodingTicks;
            GPU::Diagnostics::add(ps.addressSpaceTicksSum, r.addressSpaceTicks);
            if (r.addressSpaceTicks > ps.addressSpaceTicksMax) ps.addressSpaceTicksMax = r.addressSpaceTicks;
            GPU::Diagnostics::add(ps.fenceTicksSum, r.fenceTicks);
            if (r.fenceTicks > ps.fenceTicksMax) ps.fenceTicksMax = r.fenceTicks;
            GPU::Diagnostics::add(ps.cpuLifecycleTicksSum, cpuLife);
            if (cpuLife > ps.cpuLifecycleTicksMax) ps.cpuLifecycleTicksMax = cpuLife;

            if (r.flags & GPU::JobActivity::SurfaceOverflow) ++ps.surfaceOverflowJobs;
            addKindMask(ps.kinds, r.kinds);
            GPU::Diagnostics::add(ps.shaderOperations, r.shaderOperations);
            for (unsigned s = 0; s < r.writtenSurfaceCount; ++s) {
                insertUniqueSurface(ps.writtenSurfaces, r.writtenSurfaces[s]);
            }
        }

        // Select up to MaxRecentJobs recent records, preserving both newest
        // Compositor records and newest non-compositor surface-writing UI jobs.
        std::vector<unsigned> selected;
        selected.reserve(MaxRecentJobs);
        if (matchedIndices.size() <= MaxRecentJobs) {
            selected = matchedIndices;
        } else {
            unsigned compAdded = 0;
            for (size_t rev = matchedIndices.size(); rev > 0 && compAdded < MaxRecentBucket; --rev) {
                unsigned idx = matchedIndices[rev - 1];
                if (h.oldest(idx).flags & GPU::JobActivity::Compositor) {
                    selected.push_back(idx);
                    ++compAdded;
                }
            }
            unsigned uiAdded = 0;
            for (size_t rev = matchedIndices.size(); rev > 0 && uiAdded < MaxRecentBucket; --rev) {
                unsigned idx = matchedIndices[rev - 1];
                const auto &r = h.oldest(idx);
                if (!(r.flags & GPU::JobActivity::Compositor) && r.writtenSurfaceCount > 0) {
                    selected.push_back(idx);
                    ++uiAdded;
                }
            }
            for (size_t rev = matchedIndices.size(); rev > 0 && selected.size() < MaxRecentJobs; --rev) {
                unsigned idx = matchedIndices[rev - 1];
                if (std::find(selected.begin(), selected.end(), idx) == selected.end()) {
                    selected.push_back(idx);
                }
            }
            std::sort(selected.begin(), selected.end());
        }

        out.recentJobs.reserve(selected.size());
        for (unsigned idx : selected) {
            const auto &r = h.oldest(idx);
            JobSummary js{};
            js.ordinal = r.ordinal;
            js.pid = r.pid;
            auto pidIt = std::lower_bound(out.perPid.begin(), out.perPid.end(), r.pid,
                [](const PidSummary &entry, uint32_t targetPid) { return entry.pid < targetPid; });
            if (pidIt != out.perPid.end() && pidIt->pid == r.pid) {
                js.name = pidIt->name;
            }
            js.sequence = r.sequence;
            js.stamp = r.stamp;
            js.flags = r.flags;
            js.kinds = r.kinds;
            js.shaderOperations = r.shaderOperations;
            js.ringDepth = r.ringDepth;
            js.prepareBegin = r.prepareBegin;
            js.admitted = r.admitted;
            js.submitted = r.submitted;
            js.observed = r.observed;
            js.retireBegin = r.retireBegin;
            js.retireEnd = r.retireEnd;
            js.preflightTicks = r.preflightTicks;
            js.encodingTicks = r.encodingTicks;
            js.addressSpaceTicks = r.addressSpaceTicks;
            js.fenceTicks = r.fenceTicks;
            js.gmemTiles = r.gmemTiles;
            js.gmemLoadTicks = r.gmemLoadTicks;
            js.gmemDrawTicks = r.gmemDrawTicks;
            js.gmemStoreTicks = r.gmemStoreTicks;
            js.gpuBegin = r.gpuBegin;
            js.gpuEnd = r.gpuEnd;
            js.gpuTicks = (r.flags & GPU::JobActivity::HardwareInterval) ? (r.gpuEnd - r.gpuBegin) : 0;
            for (unsigned s = 0; s < r.writtenSurfaceCount; ++s) {
                if (r.writtenSurfaces[s]) js.writtenSurfaces.push_back(r.writtenSurfaces[s]);
            }
            out.recentJobs.push_back(std::move(js));
        }
    }

    out.valid = true;
    return out;
}

inline std::string sanitizeToken(const std::string &raw) {
    if (raw.empty()) return "unknown";
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.') {
            out.push_back(char(ch));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? std::string("unknown") : out;
}

inline std::string surfacesCsv(const std::vector<uint32_t> &surfaces) {
    if (surfaces.empty()) return "none";
    std::string out;
    char buf[16];
    for (size_t i = 0; i < surfaces.size(); ++i) {
        if (i) out.push_back(',');
        snprintf(buf, sizeof(buf), "%u", surfaces[i]);
        out += buf;
    }
    return out;
}

inline void appendJsonString(std::string &out, const std::string &raw) {
    out.push_back('"');
    for (unsigned char ch : raw) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20 || ch >= 0x7f) {
                char hex[8];
                snprintf(hex, sizeof(hex), "\\u%04x", unsigned(ch));
                out += hex;
            } else {
                out.push_back(char(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

inline void appendU64(std::string &out, uint64_t v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(v));
    out += buf;
}

inline void appendI64(std::string &out, int64_t v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
    out += buf;
}

inline void appendSurfacesJson(std::string &out, const std::vector<uint32_t> &surfaces) {
    out.push_back('[');
    for (size_t i = 0; i < surfaces.size(); ++i) {
        if (i) out.push_back(',');
        appendU64(out, surfaces[i]);
    }
    out.push_back(']');
}

inline void appendCoreClockJson(std::string &out, const GPU::Diagnostics::CoreClock &c) {
    out += "{\"samples\":"; appendU64(out, c.samples);
    out += ",\"alwaysonTicks\":"; appendU64(out, c.alwaysonTicks);
    out += ",\"cycles\":"; appendU64(out, c.cycles);
    out += ",\"minHz\":"; appendU64(out, c.minHz);
    out += ",\"maxHz\":"; appendU64(out, c.maxHz);
    out += ",\"invalid\":"; appendU64(out, c.invalid);
    out.push_back('}');
}

inline void appendDiagKindsJson(std::string &out, const GPU::Diagnostics::Kinds &k) {
    out.push_back('{');
    for (unsigned i = 0; i < GPU::Diagnostics::KindCount; ++i) {
        if (i) out.push_back(',');
        appendJsonString(out, GPU::Diagnostics::kindName(i));
        out += ":{\"submitted\":"; appendU64(out, k.submitted[i]);
        out += ",\"completed\":"; appendU64(out, k.completed[i]);
        out += ",\"failed\":"; appendU64(out, k.failed[i]);
        out.push_back('}');
    }
    out.push_back('}');
}

inline void appendStageTimingsJson(std::string &out, const GPU::Diagnostics::Timing (&timing)[GPU::Diagnostics::StageCount]) {
    out.push_back('{');
    for (unsigned i = 0; i < GPU::Diagnostics::StageCount; ++i) {
        if (i) out.push_back(',');
        appendJsonString(out, GPU::Diagnostics::stageName(i));
        out += ":{\"samples\":"; appendU64(out, timing[i].samples);
        out += ",\"lastTicks\":"; appendU64(out, timing[i].lastTicks);
        out += ",\"maxTicks\":"; appendU64(out, timing[i].maxTicks);
        out += ",\"totalTicks\":"; appendU64(out, timing[i].totalTicks);
        out += ",\"invalidDeltas\":"; appendU64(out, timing[i].invalidDeltas);
        out.push_back('}');
    }
    out.push_back('}');
}

inline void appendLiveScopeJson(std::string &out, const GPU::Diagnostics::LiveSnapshot &s, bool compositorScope) {
    const auto &wc = compositorScope ? s.compositor : s.native;
    out += "{\"scope\":"; appendU64(out, s.scope);
    out += ",\"sequence\":"; appendU64(out, s.sequence);
    out += ",\"beginTicks\":"; appendU64(out, s.beginTicks);
    out += ",\"endTicks\":"; appendU64(out, s.endTicks);
    out += ",\"timebaseTicks\":"; appendU64(out, s.timebaseSpanTicks);
    out += ",\"timebaseNs\":"; appendU64(out, s.timebaseSpanNanoseconds);
    out += ",\"submitted\":"; appendU64(out, wc.submitted);
    out += ",\"completed\":"; appendU64(out, wc.completed);
    out += ",\"failed\":"; appendU64(out, wc.failed);
    out += ",\"shaderOperations\":"; appendU64(out, wc.shaderOperations);
    out += ",\"metrics\":{\"accepted\":"; appendU64(out, s.metrics.accepted);
    out += ",\"rejected\":"; appendU64(out, s.metrics.rejected);
    out += ",\"lastResult\":"; appendU64(out, s.metrics.lastResult);
    out += ",\"kinds\":"; appendDiagKindsJson(out, s.metrics.kinds);
    out += ",\"timing\":"; appendStageTimingsJson(out, s.metrics.timing);
    out += "},\"core\":"; appendCoreClockJson(out, s.core);
    out += ",\"busy\":"; appendCoreClockJson(out, s.busy);
    out += ",\"addressSpaces\":{\"enabled\":"; appendU64(out, s.addressSpaces.enabled);
    out += ",\"hits\":"; appendU64(out, s.addressSpaces.hits);
    out += ",\"allocations\":"; appendU64(out, s.addressSpaces.allocations);
    out += ",\"cached\":"; appendU64(out, s.addressSpaces.cached);
    out += ",\"capacity\":"; appendU64(out, s.addressSpaces.capacity);
    out += ",\"validationFailures\":"; appendU64(out, s.addressSpaces.validationFailures);
    out += "}}";
}

inline void appendScopeSummaryJson(std::string &out, const ScopeSummary &s) {
    out += "{\"source\":"; appendJsonString(out, s.source);
    out += ",\"submitted\":"; appendU64(out, s.submitted);
    out += ",\"completed\":"; appendU64(out, s.completed);
    out += ",\"failed\":"; appendU64(out, s.failed);
    out += ",\"shaderOperations\":"; appendU64(out, s.shaderOperations);
    out += ",\"accepted\":"; appendU64(out, s.accepted);
    out += ",\"rejected\":"; appendU64(out, s.rejected);
    out += ",\"lastResult\":"; appendU64(out, s.lastResult);
    out += ",\"kinds\":"; appendDiagKindsJson(out, s.kinds);
    out += ",\"timing\":"; appendStageTimingsJson(out, s.timing);
    out += ",\"core\":"; appendCoreClockJson(out, s.core);
    out += ",\"busy\":"; appendCoreClockJson(out, s.busy);
    out += ",\"addressSpaceValidationFailures\":"; appendU64(out, s.addressSpaceValidationFailures);
    out.push_back('}');
}

inline void appendResourceScopeJson(std::string &out, const ResourceScopeSummary &r) {
    out += "{\"calls\":"; appendU64(out, r.calls);
    out += ",\"failures\":"; appendU64(out, r.failures);
    out += ",\"bytes\":"; appendU64(out, r.bytes);
    out += ",\"ticks\":"; appendU64(out, r.ticks);
    out += ",\"invalid\":"; appendU64(out, r.invalid);
    out += ",\"byType\":{\"buffer\":"; appendU64(out, r.byTypeCalls[0]);
    out += ",\"client\":"; appendU64(out, r.byTypeCalls[1]);
    out += ",\"surface\":"; appendU64(out, r.byTypeCalls[2]);
    out += "},\"byTypeFailures\":{\"buffer\":"; appendU64(out, r.byTypeFailures[0]);
    out += ",\"client\":"; appendU64(out, r.byTypeFailures[1]);
    out += ",\"surface\":"; appendU64(out, r.byTypeFailures[2]);
    out += "},\"byTypeBytes\":{\"buffer\":"; appendU64(out, r.byTypeBytes[0]);
    out += ",\"client\":"; appendU64(out, r.byTypeBytes[1]);
    out += ",\"surface\":"; appendU64(out, r.byTypeBytes[2]);
    out += "},\"byTypeTicks\":{\"buffer\":"; appendU64(out, r.byTypeTicks[0]);
    out += ",\"client\":"; appendU64(out, r.byTypeTicks[1]);
    out += ",\"surface\":"; appendU64(out, r.byTypeTicks[2]);
    out += "}}";
}

inline void appendFaultJson(std::string &out, const FaultRegistryScalars &f) {
    auto optU64 = [&](const char *key, bool has, uint64_t val) {
        out += ",\""; out += key; out += "\":";
        if (has) appendU64(out, val);
        else out += "null";
    };
    auto optBool = [&](const char *key, bool has, bool val) {
        out += ",\""; out += key; out += "\":";
        if (has) out += (val ? "true" : "false");
        else out += "null";
    };
    out += "{\"present\":"; out += (f.anyFaultProperty() ? "true" : "false");
    out += ",\"anyRegistryState\":"; out += (f.anyPresent() ? "true" : "false");
    optU64("status", f.hasFaultStatus, f.faultStatus);
    optU64("irqs", f.hasFaultIRQs, f.faultIRQs);
    optU64("cpError", f.hasFaultCPError, f.faultCPError);
    optU64("rptr", f.hasFaultRptr, f.faultRptr);
    optU64("wptr", f.hasFaultWptr, f.faultWptr);
    optU64("sequence", f.hasFaultSequence, f.faultSequence);
    optU64("pid", f.hasFaultPID, f.faultPID);
    optU64("recoveryAttempts", f.hasRecoveryAttempts, f.recoveryAttempts);
    optU64("recoveryCount", f.hasRecoveryCount, f.recoveryCount);
    optU64("recoveryStage", f.hasRecoveryStage, f.recoveryStage);
    optU64("recoveryResult", f.hasRecoveryResult, f.recoveryResult);
    optBool("recoveryPending", f.hasRecoveryPending, f.recoveryPending);
    optBool("hardwareReady", f.hasHardwareReady, f.hardwareReady);
    optBool("nativeSubmission", f.hasNativeSubmission, f.nativeSubmission);
    out.push_back('}');
}

inline std::string formatJson(const Report &r) {
    std::string j;
    j.reserve(24576);
    j += "{\"schema_version\":1,\"mode\":\"read-only-iokit\",\"metal_device_created\":false,\"gpu_work_submitted\":false";
    j += ",\"service_class\":"; appendJsonString(j, r.serviceClass);
    j += ",\"registry_id\":"; appendU64(j, r.registryID);
    j += ",\"since_ordinal\":"; appendU64(j, r.sinceOrdinal);
    j += ",\"history_total\":"; appendU64(j, r.historyTotal);
    j += ",\"history_count\":"; appendU64(j, r.historyCount);
    j += ",\"history_capacity\":"; appendU64(j, r.historyCapacity);
    j += ",\"oldest_ordinal\":"; appendU64(j, r.oldestOrdinal);
    j += ",\"newest_ordinal\":"; appendU64(j, r.newestOrdinal);
    j += ",\"ring_wrapped\":"; j += (r.ringWrapped ? "true" : "false");
    j += ",\"gap_ordinals\":"; appendU64(j, r.gapOrdinals);
    j += ",\"matched_jobs\":"; appendU64(j, r.window.matchedJobs);

    j += ",\"live\":{\"available\":"; j += (r.liveAvailable ? "true" : "false");
    j += ",\"open_status\":"; appendI64(j, r.liveOpenStatus);
    if (r.liveAvailable) {
        j += ",\"scope0\":"; appendLiveScopeJson(j, r.live0, false);
        j += ",\"scope1\":"; appendLiveScopeJson(j, r.live1, true);
    } else {
        j += ",\"scope0\":null,\"scope1\":null";
    }
    j.push_back('}');

    j += ",\"native\":"; appendScopeSummaryJson(j, r.native);
    j += ",\"compositor\":"; appendScopeSummaryJson(j, r.compositor);
    j += ",\"fault\":"; appendFaultJson(j, r.fault);

    j += ",\"registry\":{\"GPUStatistics\":{\"present\":"; j += (r.statisticsPresent ? "true" : "false");
    if (r.statisticsPresent) {
        j += ",\"version\":"; appendU64(j, r.statistics.version);
        j += ",\"nativeAccepted\":"; appendU64(j, r.statistics.native.accepted);
        j += ",\"nativeRejected\":"; appendU64(j, r.statistics.native.rejected);
        j += ",\"compositorAccepted\":"; appendU64(j, r.statistics.compositor.accepted);
        j += ",\"compositorRejected\":"; appendU64(j, r.statistics.compositor.rejected);
        j += ",\"poolHits\":"; appendU64(j, r.statistics.poolHits);
        j += ",\"poolAllocations\":"; appendU64(j, r.statistics.poolAllocations);
        j += ",\"poolCached\":"; appendU64(j, r.statistics.poolCached);
        j += ",\"poolCapacity\":"; appendU64(j, r.statistics.poolCapacity);
    }
    j += "},\"GPUJobHistory\":{\"present\":"; j += (r.historyPresent ? "true" : "false");
    if (r.historyPresent) {
        j += ",\"sequence\":"; appendU64(j, r.historySequence);
        j += ",\"total\":"; appendU64(j, r.historyTotal);
        j += ",\"count\":"; appendU64(j, r.historyCount);
        j += ",\"capacity\":"; appendU64(j, r.historyCapacity);
        j += ",\"timebaseTicks\":"; appendU64(j, r.historyTimebaseTicks);
        j += ",\"timebaseNs\":"; appendU64(j, r.historyTimebaseNs);
    }
    j += "},\"GPUResourceActivity\":{\"present\":"; j += (r.resourcesPresent ? "true" : "false");
    if (r.resourcesPresent) {
        j += ",\"sequence\":"; appendU64(j, r.resourcesSequence);
        j += ",\"native\":"; appendResourceScopeJson(j, r.nativeResources);
        j += ",\"compositor\":"; appendResourceScopeJson(j, r.compositorResources);
    }
    j += "},\"GPUShaderObjectActivity\":{\"present\":"; j += (r.shaderObjectsPresent ? "true" : "false");
    if (r.shaderObjectsPresent) {
        j += ",\"sequence\":"; appendU64(j, r.shaderObjectsSequence);
        j += ",\"native\":{\"reused\":"; appendU64(j, r.nativeShaderObjects.reused);
        j += ",\"avoidedBytes\":"; appendU64(j, r.nativeShaderObjects.avoidedBytes);
        j += "},\"compositor\":{\"reused\":"; appendU64(j, r.compositorShaderObjects.reused);
        j += ",\"avoidedBytes\":"; appendU64(j, r.compositorShaderObjects.avoidedBytes);
        j.push_back('}');
    }
    j += "},\"GPURasterStateActivity\":{\"present\":"; j += (r.rasterStatesPresent ? "true" : "false");
    if (r.rasterStatesPresent) {
        j += ",\"sequence\":"; appendU64(j, r.rasterStatesSequence);
        j += ",\"native\":{\"fullSetups\":"; appendU64(j, r.nativeRasterStates.fullSetups);
        j += ",\"reusedPrimitives\":"; appendU64(j, r.nativeRasterStates.reusedPrimitives);
        j += ",\"driverUpdates\":"; appendU64(j, r.nativeRasterStates.driverUpdates);
        j += "},\"compositor\":{\"fullSetups\":"; appendU64(j, r.compositorRasterStates.fullSetups);
        j += ",\"reusedPrimitives\":"; appendU64(j, r.compositorRasterStates.reusedPrimitives);
        j += ",\"driverUpdates\":"; appendU64(j, r.compositorRasterStates.driverUpdates);
        j.push_back('}');
    }
    j += "}}";

    j += ",\"window\":{\"since_ordinal\":"; appendU64(j, r.window.sinceOrdinal);
    j += ",\"matched_jobs\":"; appendU64(j, r.window.matchedJobs);
    j += ",\"admitted\":"; appendU64(j, r.window.admitted);
    j += ",\"successful\":"; appendU64(j, r.window.successful);
    j += ",\"failed\":"; appendU64(j, r.window.failed);
    j += ",\"compositor\":"; appendU64(j, r.window.compositor);
    j += ",\"compositor_successful\":"; appendU64(j, r.window.compositorSuccessful);
    j += ",\"compositor_failed\":"; appendU64(j, r.window.compositorFailed);
    j += ",\"hardware_interval\":"; appendU64(j, r.window.hardwareInterval);
    j += ",\"positive_gpu_interval\":"; appendU64(j, r.window.positiveGpuInterval);
    j += ",\"kinds\":{\"marker\":"; appendU64(j, r.window.kinds.marker);
    j += ",\"transfer\":"; appendU64(j, r.window.kinds.transfer);
    j += ",\"compute\":"; appendU64(j, r.window.kinds.compute);
    j += ",\"render\":"; appendU64(j, r.window.kinds.render);
    j += "},\"shaderOperations\":"; appendU64(j, r.window.shaderOperations);
    j += ",\"gpuTicksSum\":"; appendU64(j, r.window.gpuTicksSum);
    j += ",\"gpuTicksMax\":"; appendU64(j, r.window.gpuTicksMax);
    j += ",\"encodingTicksSum\":"; appendU64(j, r.window.encodingTicksSum);
    j += ",\"encodingTicksMax\":"; appendU64(j, r.window.encodingTicksMax);
    j += ",\"addressSpaceTicksSum\":"; appendU64(j, r.window.addressSpaceTicksSum);
    j += ",\"addressSpaceTicksMax\":"; appendU64(j, r.window.addressSpaceTicksMax);
    j += ",\"fenceTicksSum\":"; appendU64(j, r.window.fenceTicksSum);
    j += ",\"fenceTicksMax\":"; appendU64(j, r.window.fenceTicksMax);
    j += ",\"cpuLifecycleTicksSum\":"; appendU64(j, r.window.cpuLifecycleTicksSum);
    j += ",\"cpuLifecycleTicksMax\":"; appendU64(j, r.window.cpuLifecycleTicksMax);
    j += ",\"writtenSurfaces\":"; appendSurfacesJson(j, r.window.writtenSurfaces);
    j += ",\"compositorWrittenSurfaces\":"; appendSurfacesJson(j, r.window.compositorWrittenSurfaces);
    j.push_back('}');

    j += ",\"per_pid\":[";
    for (size_t i = 0; i < r.perPid.size(); ++i) {
        if (i) j.push_back(',');
        const auto &p = r.perPid[i];
        j += "{\"pid\":"; appendU64(j, p.pid);
        j += ",\"name\":"; appendJsonString(j, p.name);
        j += ",\"admitted\":"; appendU64(j, p.admitted);
        j += ",\"successful\":"; appendU64(j, p.successful);
        j += ",\"failed\":"; appendU64(j, p.failed);
        j += ",\"compositor\":"; appendU64(j, p.compositor);
        j += ",\"hardware_interval\":"; appendU64(j, p.hardwareInterval);
        j += ",\"positive_gpu_interval\":"; appendU64(j, p.positiveGpuInterval);
        j += ",\"kinds\":{\"marker\":"; appendU64(j, p.kinds.marker);
        j += ",\"transfer\":"; appendU64(j, p.kinds.transfer);
        j += ",\"compute\":"; appendU64(j, p.kinds.compute);
        j += ",\"render\":"; appendU64(j, p.kinds.render);
        j += "},\"shaderOperations\":"; appendU64(j, p.shaderOperations);
        j += ",\"gpuTicksSum\":"; appendU64(j, p.gpuTicksSum);
        j += ",\"gpuTicksMax\":"; appendU64(j, p.gpuTicksMax);
        j += ",\"encodingTicksSum\":"; appendU64(j, p.encodingTicksSum);
        j += ",\"encodingTicksMax\":"; appendU64(j, p.encodingTicksMax);
        j += ",\"addressSpaceTicksSum\":"; appendU64(j, p.addressSpaceTicksSum);
        j += ",\"addressSpaceTicksMax\":"; appendU64(j, p.addressSpaceTicksMax);
        j += ",\"fenceTicksSum\":"; appendU64(j, p.fenceTicksSum);
        j += ",\"fenceTicksMax\":"; appendU64(j, p.fenceTicksMax);
        j += ",\"cpuLifecycleTicksSum\":"; appendU64(j, p.cpuLifecycleTicksSum);
        j += ",\"cpuLifecycleTicksMax\":"; appendU64(j, p.cpuLifecycleTicksMax);
        j += ",\"surfaceOverflowJobs\":"; appendU64(j, p.surfaceOverflowJobs);
        j += ",\"writtenSurfaces\":"; appendSurfacesJson(j, p.writtenSurfaces);
        j.push_back('}');
    }
    j.push_back(']');

    j += ",\"recent_jobs\":[";
    for (size_t i = 0; i < r.recentJobs.size(); ++i) {
        if (i) j.push_back(',');
        const auto &job = r.recentJobs[i];
        j += "{\"ordinal\":"; appendU64(j, job.ordinal);
        j += ",\"pid\":"; appendU64(j, job.pid);
        j += ",\"name\":"; appendJsonString(j, job.name);
        j += ",\"sequence\":"; appendU64(j, job.sequence);
        j += ",\"stamp\":"; appendU64(j, job.stamp);
        j += ",\"flags\":"; appendU64(j, job.flags);
        j += ",\"compositor\":"; j += ((job.flags & GPU::JobActivity::Compositor) ? "true" : "false");
        j += ",\"successful\":"; j += ((job.flags & GPU::JobActivity::Successful) ? "true" : "false");
        j += ",\"hardwareInterval\":"; j += ((job.flags & GPU::JobActivity::HardwareInterval) ? "true" : "false");
        j += ",\"kinds\":"; appendU64(j, job.kinds);
        j += ",\"shaderOperations\":"; appendU64(j, job.shaderOperations);
        j += ",\"ringDepth\":"; appendU64(j, job.ringDepth);
        j += ",\"prepareBegin\":"; appendU64(j, job.prepareBegin);
        j += ",\"admitted\":"; appendU64(j, job.admitted);
        j += ",\"submitted\":"; appendU64(j, job.submitted);
        j += ",\"observed\":"; appendU64(j, job.observed);
        j += ",\"retireBegin\":"; appendU64(j, job.retireBegin);
        j += ",\"retireEnd\":"; appendU64(j, job.retireEnd);
        j += ",\"preflightTicks\":"; appendU64(j, job.preflightTicks);
        j += ",\"encodingTicks\":"; appendU64(j, job.encodingTicks);
        j += ",\"addressSpaceTicks\":"; appendU64(j, job.addressSpaceTicks);
        j += ",\"fenceTicks\":"; appendU64(j, job.fenceTicks);
        j += ",\"gmemTiles\":"; appendU64(j, job.gmemTiles);
        j += ",\"gmemLoadTicks\":"; appendU64(j, job.gmemLoadTicks);
        j += ",\"gmemDrawTicks\":"; appendU64(j, job.gmemDrawTicks);
        j += ",\"gmemStoreTicks\":"; appendU64(j, job.gmemStoreTicks);
        j += ",\"gpuBegin\":"; appendU64(j, job.gpuBegin);
        j += ",\"gpuEnd\":"; appendU64(j, job.gpuEnd);
        j += ",\"gpuTicks\":"; appendU64(j, job.gpuTicks);
        j += ",\"writtenSurfaces\":"; appendSurfacesJson(j, job.writtenSurfaces);
        j.push_back('}');
    }
    j += "]}";
    return j;
}

inline std::string formatOutput(const Report &r) {
    std::string out;
    out.reserve(28672);
    char line[512];

    snprintf(line, sizeof(line),
        "GPU_ACTIVITY_HEADER registry=%llu service=%s live=%u live_seq=%llu,%llu since_ordinal=%llu "
        "history_total=%llu history_count=%u oldest_ordinal=%llu newest_ordinal=%llu ring_wrapped=%u "
        "gap_ordinals=%llu matched_jobs=%u metal_device_created=0 gpu_work_submitted=0\n",
        static_cast<unsigned long long>(r.registryID),
        sanitizeToken(r.serviceClass).c_str(),
        unsigned(r.liveAvailable),
        static_cast<unsigned long long>(r.liveAvailable ? r.live0.sequence : 0),
        static_cast<unsigned long long>(r.liveAvailable ? r.live1.sequence : 0),
        static_cast<unsigned long long>(r.sinceOrdinal),
        static_cast<unsigned long long>(r.historyTotal),
        r.historyCount,
        static_cast<unsigned long long>(r.oldestOrdinal),
        static_cast<unsigned long long>(r.newestOrdinal),
        unsigned(r.ringWrapped),
        static_cast<unsigned long long>(r.gapOrdinals),
        r.window.matchedJobs);
    out += line;

    if (r.fault.anyFaultProperty() || (r.fault.hasRecoveryCount && r.fault.recoveryCount > 0) ||
        (r.fault.hasRecoveryAttempts && r.fault.recoveryAttempts > 0)) {
        snprintf(line, sizeof(line),
            "GPU_ACTIVITY_FAULT fault_present=%u status=0x%llx irqs=0x%llx cp_error=0x%llx rptr=0x%llx wptr=0x%llx "
            "seq=%llu pid=%llu recovery_attempts=%llu recovery_count=%llu recovery_stage=%llu recovery_pending=%u "
            "hw_ready=%u native_submission=%u\n",
            unsigned(r.fault.anyFaultProperty()),
            static_cast<unsigned long long>(r.fault.faultStatus),
            static_cast<unsigned long long>(r.fault.faultIRQs),
            static_cast<unsigned long long>(r.fault.faultCPError),
            static_cast<unsigned long long>(r.fault.faultRptr),
            static_cast<unsigned long long>(r.fault.faultWptr),
            static_cast<unsigned long long>(r.fault.faultSequence),
            static_cast<unsigned long long>(r.fault.faultPID),
            static_cast<unsigned long long>(r.fault.recoveryAttempts),
            static_cast<unsigned long long>(r.fault.recoveryCount),
            static_cast<unsigned long long>(r.fault.recoveryStage),
            unsigned(r.fault.recoveryPending),
            unsigned(r.fault.hardwareReady),
            unsigned(r.fault.nativeSubmission));
        out += line;
    }

    for (unsigned s = 0; s < 2; ++s) {
        const auto &sc = s ? r.compositor : r.native;
        snprintf(line, sizeof(line),
            "GPU_ACTIVITY_GLOBAL scope=%s source=%s submitted=%llu completed=%llu failed=%llu "
            "shader_operations=%llu accepted=%llu rejected=%llu transfer_completed=%llu "
            "compute_completed=%llu render_completed=%llu core_cycles=%llu core_alwayson=%llu "
            "busy_cycles=%llu busy_alwayson=%llu as_validation_failures=%llu\n",
            s ? "compositor" : "native",
            sc.source,
            static_cast<unsigned long long>(sc.submitted),
            static_cast<unsigned long long>(sc.completed),
            static_cast<unsigned long long>(sc.failed),
            static_cast<unsigned long long>(sc.shaderOperations),
            static_cast<unsigned long long>(sc.accepted),
            static_cast<unsigned long long>(sc.rejected),
            static_cast<unsigned long long>(sc.kinds.completed[1]),
            static_cast<unsigned long long>(sc.kinds.completed[2]),
            static_cast<unsigned long long>(sc.kinds.completed[3]),
            static_cast<unsigned long long>(sc.core.cycles),
            static_cast<unsigned long long>(sc.core.alwaysonTicks),
            static_cast<unsigned long long>(sc.busy.cycles),
            static_cast<unsigned long long>(sc.busy.alwaysonTicks),
            static_cast<unsigned long long>(sc.addressSpaceValidationFailures));
        out += line;
    }

    const std::string compSurf = surfacesCsv(r.window.compositorWrittenSurfaces);
    const std::string allSurf = surfacesCsv(r.window.writtenSurfaces);
    out += "GPU_ACTIVITY_WINDOW";
    snprintf(line, sizeof(line),
        " since_ordinal=%llu matched_jobs=%u admitted=%llu successful=%llu failed=%llu "
        "compositor=%llu compositor_successful=%llu compositor_failed=%llu hardware_interval=%llu "
        "positive_gpu_interval=%llu transfer=%llu compute=%llu render=%llu shader_operations=%llu "
        "gpu_ticks_sum=%llu gpu_ticks_max=%llu encoding_ticks_sum=%llu address_space_ticks_sum=%llu "
        "fence_ticks_sum=%llu compositor_surfaces=",
        static_cast<unsigned long long>(r.window.sinceOrdinal),
        r.window.matchedJobs,
        static_cast<unsigned long long>(r.window.admitted),
        static_cast<unsigned long long>(r.window.successful),
        static_cast<unsigned long long>(r.window.failed),
        static_cast<unsigned long long>(r.window.compositor),
        static_cast<unsigned long long>(r.window.compositorSuccessful),
        static_cast<unsigned long long>(r.window.compositorFailed),
        static_cast<unsigned long long>(r.window.hardwareInterval),
        static_cast<unsigned long long>(r.window.positiveGpuInterval),
        static_cast<unsigned long long>(r.window.kinds.transfer),
        static_cast<unsigned long long>(r.window.kinds.compute),
        static_cast<unsigned long long>(r.window.kinds.render),
        static_cast<unsigned long long>(r.window.shaderOperations),
        static_cast<unsigned long long>(r.window.gpuTicksSum),
        static_cast<unsigned long long>(r.window.gpuTicksMax),
        static_cast<unsigned long long>(r.window.encodingTicksSum),
        static_cast<unsigned long long>(r.window.addressSpaceTicksSum),
        static_cast<unsigned long long>(r.window.fenceTicksSum));
    out += line;
    out += compSurf;
    out += " all_surfaces=";
    out += allSurf;
    out.push_back('\n');

    for (const auto &p : r.perPid) {
        const std::string tok = sanitizeToken(p.name);
        const std::string surf = surfacesCsv(p.writtenSurfaces);
        snprintf(line, sizeof(line),
            "GPU_ACTIVITY_PID pid=%u name=%s admitted=%llu successful=%llu failed=%llu "
            "compositor=%llu hardware_interval=%llu positive_gpu_interval=%llu transfer=%llu "
            "compute=%llu render=%llu shader_operations=%llu gpu_ticks_sum=%llu gpu_ticks_max=%llu "
            "encoding_ticks_sum=%llu address_space_ticks_sum=%llu fence_ticks_sum=%llu surfaces=",
            p.pid,
            tok.c_str(),
            static_cast<unsigned long long>(p.admitted),
            static_cast<unsigned long long>(p.successful),
            static_cast<unsigned long long>(p.failed),
            static_cast<unsigned long long>(p.compositor),
            static_cast<unsigned long long>(p.hardwareInterval),
            static_cast<unsigned long long>(p.positiveGpuInterval),
            static_cast<unsigned long long>(p.kinds.transfer),
            static_cast<unsigned long long>(p.kinds.compute),
            static_cast<unsigned long long>(p.kinds.render),
            static_cast<unsigned long long>(p.shaderOperations),
            static_cast<unsigned long long>(p.gpuTicksSum),
            static_cast<unsigned long long>(p.gpuTicksMax),
            static_cast<unsigned long long>(p.encodingTicksSum),
            static_cast<unsigned long long>(p.addressSpaceTicksSum),
            static_cast<unsigned long long>(p.fenceTicksSum));
        out += line;
        out += surf;
        out.push_back('\n');
    }

    for (const auto &job : r.recentJobs) {
        const std::string tok = sanitizeToken(job.name);
        const std::string surf = surfacesCsv(job.writtenSurfaces);
        snprintf(line, sizeof(line),
            "GPU_ACTIVITY_JOB ordinal=%llu pid=%u name=%s flags=0x%x compositor=%u successful=%u "
            "hw_interval=%u kinds=0x%x shader_operations=%u gpu_begin=%llu gpu_end=%llu gpu_ticks=%llu "
            "enc_ticks=%llu as_ticks=%llu fence_ticks=%llu surfaces=",
            static_cast<unsigned long long>(job.ordinal),
            job.pid,
            tok.c_str(),
            job.flags,
            unsigned((job.flags & GPU::JobActivity::Compositor) != 0),
            unsigned((job.flags & GPU::JobActivity::Successful) != 0),
            unsigned((job.flags & GPU::JobActivity::HardwareInterval) != 0),
            job.kinds,
            job.shaderOperations,
            static_cast<unsigned long long>(job.gpuBegin),
            static_cast<unsigned long long>(job.gpuEnd),
            static_cast<unsigned long long>(job.gpuTicks),
            static_cast<unsigned long long>(job.encodingTicks),
            static_cast<unsigned long long>(job.addressSpaceTicks),
            static_cast<unsigned long long>(job.fenceTicks));
        out += line;
        out += surf;
        out.push_back('\n');
    }

    out += "GPU_ACTIVITY_JSON ";
    out += formatJson(r);
    out.push_back('\n');
    return out;
}

} } // namespace GPU::ActivitySnapshot
