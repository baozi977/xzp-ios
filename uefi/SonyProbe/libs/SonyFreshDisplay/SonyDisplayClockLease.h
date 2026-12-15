// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <Uefi.h>
#include <stdint.h>
#include "clock_protocol.h"

namespace SonyDisplayClock {

// Tracks the 3 display SMMU clocks in strict acquisition order and guarantees:
// - Reverse-order disable on any get_id / enable / is_on failure
// - Reverse-order disable on normal release (post-handoff / Android return)
// - Idempotent double-release (second release never invokes disable again)
// - Preservation of any disable error, blocking releaseComplete()
struct ClockLease {
    using DisableFn = EFI_STATUS (EFIAPI *)(BridgeClock *, UINTN);

    static constexpr unsigned Count = 3u;
    static constexpr EFI_GUID Guid = {
        0x241afae6, 0x885f, 0x4f6c, {0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5}
    };
    static constexpr const char *Names[Count] = {
        "mmss_mnoc_ahb_clk",
        "mmss_bimc_smmu_ahb_clk",
        "mmss_bimc_smmu_axi_clk",
    };

    BridgeClock *clock = nullptr;
    UINTN ids[Count] = {0, 0, 0};
    uint32_t votes = 0;
    bool acquired = false;
    bool released = false;
    bool releaseError = false;
    EFI_STATUS lastError = EFI_SUCCESS;

    bool acquire(EFI_BOOT_SERVICES *bs) {
        clock = nullptr;
        ids[0] = ids[1] = ids[2] = 0;
        votes = 0;
        acquired = false;
        released = false;
        releaseError = false;
        lastError = EFI_SUCCESS;

        if (!bs || !bs->LocateProtocol) {
            lastError = EFI_INVALID_PARAMETER;
            return false;
        }

        EFI_GUID guid = Guid;
        EFI_STATUS rc = bs->LocateProtocol(&guid, nullptr, reinterpret_cast<void **>(&clock));
        if (EFI_ERROR(rc) || !clock || clock->version < 0x10005ULL ||
            !clock->get_id || !clock->enable || !clock->disable || !clock->is_on) {
            clock = nullptr;
            lastError = EFI_ERROR(rc) ? rc : EFI_UNSUPPORTED;
            return false;
        }

        for (unsigned i = 0; i < Count; ++i) {
            UINTN id = 0;
            BOOLEAN on = FALSE;
            rc = clock->get_id(clock, reinterpret_cast<const CHAR8 *>(Names[i]), &id);
            if (EFI_ERROR(rc)) {
                lastError = rc;
                rollback();
                return false;
            }
            rc = clock->enable(clock, id);
            if (EFI_ERROR(rc)) {
                lastError = rc;
                rollback();
                return false;
            }
            // Record active vote immediately after enable succeeds so a subsequent
            // is_on failure also undoes this clock's enable in strict reverse order.
            ids[votes++] = id;
            rc = clock->is_on(clock, id, &on);
            if (EFI_ERROR(rc) || !on) {
                lastError = EFI_ERROR(rc) ? rc : EFI_NOT_READY;
                rollback();
                return false;
            }
        }

        acquired = true;
        return true;
    }

    bool release() {
        if (released) {
            // Idempotent: never invoke disable a second time, while still
            // refusing to report success if a prior disable failed.
            return !releaseError;
        }
        released = true;
        if (!clock || !clock->disable) {
            if (votes > 0) {
                releaseError = true;
                if (!EFI_ERROR(lastError)) lastError = EFI_DEVICE_ERROR;
                votes = 0;
            }
            return !releaseError;
        }

        auto disableFn = reinterpret_cast<DisableFn>(clock->disable);
        EFI_STATUS firstDisableErr = EFI_SUCCESS;
        while (votes > 0) {
            const UINTN id = ids[--votes];
            const EFI_STATUS rc = disableFn(clock, id);
            if (EFI_ERROR(rc) && !releaseError) {
                releaseError = true;
                firstDisableErr = rc;
            }
        }
        if (releaseError) {
            lastError = firstDisableErr;
        }
        return !releaseError;
    }

    bool releaseComplete() const {
        return released && votes == 0 && !releaseError && !EFI_ERROR(lastError);
    }

private:
    void rollback() {
        const EFI_STATUS cause = lastError;
        (void)release();
        // If rollback disable succeeded, keep the original acquisition error;
        // if rollback disable itself errored, release() preserved that error.
        if (!releaseError) {
            lastError = cause;
        }
    }
};

} // namespace SonyDisplayClock
