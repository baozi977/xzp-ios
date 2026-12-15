
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#define STATIC static
#define CONST const
#define VOID void
#define SONY_USB_GIC_HANDLE 1u
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
static char cur_node[64];
static int saw_roots=0, saw_supplies=0, saw_power=0, saw_noc=0, saw_bus=0, saw_rail=0;
static void DtBegin(const char *name) { snprintf(cur_node, sizeof(cur_node), "%s", name); }
static void DtEnd(void) { cur_node[0] = 0; }
static void DtString(const char *k, const char *v) { (void)k; (void)v; }
static void DtU32(const char *k, uint32_t v) { (void)k; (void)v; }
static void DtProp(const char *k, const void *d, size_t n) {
    if (!strcmp(cur_node, "gpucc") && !strcmp(k, "qcom,owned-roots")) {
        assert(n == 8 * sizeof(uint32_t));
        const uint32_t *u = (const uint32_t *)d;
        assert(u[2] == 3 && u[3] == 670067049u);
        saw_roots = 1;
    } else if (!strcmp(cur_node, "gpucc") && !strcmp(k, "qcom,supply-points")) {
        const uint32_t *u = (const uint32_t *)d;
        assert(n >= 20 * sizeof(uint32_t));
        assert(u[10] == 3 && u[11] == 670067049u && u[13] == 0x1000u && u[14] == 384u);
        assert(u[15] == 3 && u[16] == 670067049u && u[18] == 0x1001u && u[19] == 384u);
        saw_supplies = 1;
    } else if (!strcmp(cur_node, "gpu@5000000") && !strcmp(k, "qcom,gpu-firmware-power")) {
        assert(n == 4 * sizeof(uint32_t));
        const uint32_t *u = (const uint32_t *)d;
        assert(u[0] == 1u && u[1] == 670000048u && u[2] == 1024000u && u[3] == 0u);
        saw_power = 1;
    } else if (!strcmp(cur_node, "gpu@5000000") && !strcmp(k, "qcom,gpu-noc-handoff")) {
        struct NocS { uint32_t v, f; uint64_t avg, peak; uint32_t port, rsv; } s;
        assert(sizeof(s) == 32 && n == 32);
        memcpy(&s, d, 32);
        assert(s.v == 0 && s.f == 0 && s.avg == 6400000000ULL && s.peak == 14431200000ULL && s.port == 1 && s.rsv == 0);
        saw_noc = 1;
    } else if (!strcmp(k, "qcom,rpm-interconnect-handoff")) {
        struct BusE { uint32_t id, rsv; uint64_t mx, act, slp; };
        assert(n >= 8 * sizeof(struct BusE));
        const struct BusE *b = (const struct BusE *)d;
        assert(b[2].id == 8194u && b[2].mx == 2000000000ULL && b[2].act == 492000000ULL && b[2].slp == 492000000ULL);
        assert(b[7].id == 8452u && b[7].mx == 16000000000ULL && b[7].act == 240000000ULL && b[7].slp == 240000000ULL);
        saw_bus = 1;
    } else if (!strcmp(k, "qcom,pm8005-regulators")) {
        assert(n == 5 * sizeof(uint32_t));
        const uint32_t *u = (const uint32_t *)d;
        assert(u[0] == 1u && u[1] == 5u && u[2] == 524000u && u[3] == 1088000u && u[4] == 0u);
        saw_rail = 1;
    }
}
#include "SonyGpuProviders.h"
int main(void) {
    SonyGpuEmitRpmPolicy();
    SonyGpuEmitSpmiPolicy();
    SonyGpuEmitProviders();
    assert(saw_roots && saw_supplies && saw_power && saw_noc && saw_bus && saw_rail);
    puts("TEST_SONY_GPU_PROVIDERS_RO171_PASSED");
    return 0;
}
