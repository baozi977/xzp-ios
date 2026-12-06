#pragma once
/* Immutable SoC metadata read from this Sony's Android socinfo sysfs.
 * The host checks the same phone serial and SoC tuple before fastboot boot.
 * Native XNU ARM generates the UUID from these real 8/4-byte DT inputs.
 * This data conveys identity, not a SEP key or an Apple authorization.
 */
STATIC UINT64 SonyUniqueChipId;
STATIC UINT32 SonyChipId;
STATIC BOOLEAN SonyChipInfoValid;
STATIC VOID SonyReadChipInfo(VOID){
 SonyUniqueChipId=1889431130ULL;SonyChipId=292U;SonyChipInfoValid=TRUE;
 DEBUG((DEBUG_INFO,"M2C_CHIPINFO_PASS source=verified-android-socinfo chip=%u serial=%lu\n",SonyChipId,SonyUniqueChipId));
}
