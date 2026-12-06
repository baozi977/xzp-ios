#include "SonyAksLabState.h"

static bool
sony_aks_lab_dt_flag(const DeviceTreeNode *node, const char *key)
{
    const void *data = nullptr;
    unsigned int length = 0;
    uint32_t value = 0;
    if (SecureDTGetProperty(node, key, &data, &length) != kSuccess || !data || length != sizeof(value)) {
        return false;
    }
    memcpy(&value, data, sizeof(value));
    return value == 1;
}

static IOReturn
sony_aks_lab_transparency_state(IOUserClient *client, uint32_t selector,
    IOExternalMethodArguments *args, IOReturn result)
{
    if (selector != 7 || result != kIOReturnNotReady || !args->scalarInput || !args->scalarOutput ||
        args->scalarInputCount != 1 || args->structureInputDescriptor || args->structureOutputDescriptor ||
        !sony_aks_lab_query_shape(selector, args->scalarInputCount, args->scalarInput[0],
            args->structureInputSize, args->scalarOutputCount, args->structureOutputSize,
            !!args->asyncWakePort)) {
        return result;
    }
    const OSMetaClass *meta = client->getMetaClass();
    const char *name = meta ? meta->getClassName() : nullptr;
    if (!name || strcmp(name, "AppleKeyStoreUserClient")) {
        return result;
    }
    char caller[MAXCOMLEN + 1] = {};
    proc_name(proc_selfpid(), caller, sizeof(caller));
    if (strcmp(caller, "transparencyd")) {
        return result;
    }
    const DeviceTreeNode *chosen = nullptr;
    bool allow_aks_state = false;
    int sony_m2_persist = 0;
    if (PE_parse_boot_argn("sony_m2_persist", &sony_m2_persist, sizeof(sony_m2_persist)) && sony_m2_persist == 1) {
        allow_aks_state = true;
    }
    if (SecureDTFindNodeWithStringProperty("name", "chosen", &chosen) != kSuccess ||
        !sony_aks_lab_dt_flag(chosen, "sony-lab-aks-state") ||
        (!allow_aks_state && !sony_aks_lab_dt_flag(chosen, "ephemeral-storage"))) {
        return result;
    }
    args->scalarOutput[0] = 4; // Unprotected device was unlocked since boot.
    static unsigned reported;
    if (!__atomic_exchange_n(&reported, 1u, __ATOMIC_RELAXED)) {
        printf("SONY_AKS_LAB_STATE caller=transparencyd selector=7 handle=0 status=4\n");
    }
    return kIOReturnSuccess;
}
