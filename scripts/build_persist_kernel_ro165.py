#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

M0 = Path('/opt/xzpios-lab/ios18/m0-20261029/source')
SRC = M0 / 'kernel'
M2 = Path('/opt/xzpios-lab/ios18/m2-20261031')
BASE_K = M2 / 'desktop-watchdog-midr-kernel-20261122'
W_KERN = M2 / 'dualboot-persist-kernel-ro165-20261202'

EXPECTED_M0_FILES = 734
EXPECTED_M0_SHA = 'd654dbf8207e60310c7aca6be505d4f2977dfbd2bee0f6dbeb1f06887fd5fefd'


def sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def m0_tree_sha256() -> tuple[int, str]:
    h = hashlib.sha256()
    cnt = 0
    for sub in ('drivers', 'tools/gpuctl', 'scripts'):
        for p in sorted(x for x in (M0 / sub).rglob('*') if x.is_file()):
            h.update(p.relative_to(M0).as_posix().encode('utf-8') + b'\0')
            h.update(hashlib.sha256(p.read_bytes()).digest())
            cnt += 1
    return cnt, h.hexdigest()


def edit_once(text: str, old: str, new: str, label: str) -> str:
    cnt = text.count(old)
    assert cnt == 1, f'{label}: expected 1 match, got {cnt}'
    return text.replace(old, new, 1)


SONY_UFS_CONTRACT_H = '''// SPDX-License-Identifier: MIT
// Shared, fixed-width UEFI/XNU ABI; all geometry comes from this SO-04J.
#pragma once
typedef unsigned long long SU64;
typedef unsigned int SU32;
#define SONY_UFS_MAGIC 0x314653554e4f5358ULL
#define SONY_UFS_FILES 4
#define SONY_UFS_EXTENTS 512
typedef struct {SU64 Bytes;SU32 First,Count;char Name[24];SU64 ProofFnv;} SONY_UFS_FILE;
typedef struct {SU64 Logical,Lba,Blocks;} SONY_UFS_EXTENT;
typedef struct {
 SU64 Magic;SU32 Version,Size;SU64 Hc,Area;
 SU32 AreaSize,UcdOffset,UcdSize,Slots,OldLo,OldHi,OldRun,FileCount;
 volatile SU32 TakeBack,ListIn,SwitchIn,SwitchOut,Cnr;
 SU32 ExtentCount;SU64 PartitionFirst,PartitionBlocks,DiskBlocks;SU32 Reserved[4];
 SONY_UFS_FILE File[SONY_UFS_FILES];SONY_UFS_EXTENT Extent[SONY_UFS_EXTENTS];
 unsigned char Padding[3776];
} SONY_UFS_CONTEXT;
_Static_assert(sizeof(SONY_UFS_FILE)==48,"Sony file ABI");
_Static_assert(__builtin_offsetof(SONY_UFS_CONTEXT,File)==128,"Sony table ABI");
_Static_assert(__builtin_offsetof(SONY_UFS_CONTEXT,Extent)==320,"Sony extent ABI");
_Static_assert(sizeof(SONY_UFS_CONTEXT)==16384,"Sony context 16K ABI");
'''

SONY_EXTENT_READ_H = '''// SPDX-License-Identifier: MIT
#pragma once
#include "SonyUfsContract.h"
typedef int (*SONY_PHYSICAL_READ)(SU64 Offset,unsigned char *Dst,SU64 Bytes);
typedef int (*SONY_PHYSICAL_WRITE)(SU64 Offset,const unsigned char *Src,SU64 Bytes);
static int SonyExtentValidate(const SONY_UFS_CONTEXT *C) {
 SU32 I,J;SU64 End;
 if(C->Magic!=SONY_UFS_MAGIC || C->Version!=2 || C->Size!=sizeof(*C) ||
    !C->FileCount || C->FileCount>SONY_UFS_FILES || !C->ExtentCount || C->ExtentCount>SONY_UFS_EXTENTS ||
    !C->PartitionFirst || !C->PartitionBlocks || C->DiskBlocks>0xffffffffULL ||
    C->PartitionFirst>=C->DiskBlocks || C->PartitionBlocks>C->DiskBlocks-C->PartitionFirst)return 0;
 for(I=0;I<C->FileCount;I++) {
  const SONY_UFS_FILE *F=&C->File[I];int Term=0;
  if(!F->Bytes || F->Bytes%4096 || !F->Count || F->First>=C->ExtentCount || F->Count>C->ExtentCount-F->First)return 0;
  for(J=0;J<sizeof(F->Name);J++) {
   unsigned char X=F->Name[J];if(!X){Term=J>0;break;}
   if(!((X>='a'&&X<='z')||(X>='0'&&X<='9')||X=='_'||X=='-'))return 0;
  }
  if(!Term)return 0;
  End=0;
  for(J=F->First;J<F->First+F->Count;J++) {
   const SONY_UFS_EXTENT *E=&C->Extent[J];SU64 N;
   if(E->Logical!=End || !E->Blocks || E->Lba<C->PartitionFirst ||
      E->Lba-C->PartitionFirst>=C->PartitionBlocks || E->Blocks>C->PartitionBlocks-(E->Lba-C->PartitionFirst))return 0;
   N=E->Blocks*4096;
   if(N>F->Bytes-End)return 0;
   End+=N;
  }
  if(End!=F->Bytes)return 0;
 }
 return 1;
}
static int SonyExtentRead(const SONY_UFS_CONTEXT *C,SU32 File,SU64 Offset,unsigned char *Dst,SU64 Bytes,SONY_PHYSICAL_READ Read) {
 const SONY_UFS_FILE *F;SU32 I;
 if(File>=C->FileCount)return -1;
 F=&C->File[File];
 if(Offset>F->Bytes || Bytes>F->Bytes-Offset)return -1;
 for(I=F->First;Bytes && I<F->First+F->Count;I++) {
  const SONY_UFS_EXTENT *E=&C->Extent[I];SU64 Size=E->Blocks*4096,Skip,Take;int Error;
  if(Offset<E->Logical || Offset-E->Logical>=Size)continue;
  Skip=Offset-E->Logical;Take=Size-Skip;if(Take>Bytes)Take=Bytes;
  Error=Read(E->Lba*4096+Skip,Dst,Take);if(Error)return Error;
  Offset+=Take;Dst+=Take;Bytes-=Take;
 }
 return Bytes?-1:0;
}
static int SonyExtentWrite(const SONY_UFS_CONTEXT *C,SU32 File,SU64 Offset,const unsigned char *Src,SU64 Bytes,SONY_PHYSICAL_WRITE Write) {
 const SONY_UFS_FILE *F;SU32 I;
 if(File>=C->FileCount)return -1;
 F=&C->File[File];
 if(Offset>F->Bytes || Bytes>F->Bytes-Offset)return -1;
 for(I=F->First;Bytes && I<F->First+F->Count;I++) {
  const SONY_UFS_EXTENT *E=&C->Extent[I];SU64 Size=E->Blocks*4096,Skip,Take;int Error;
  if(Offset<E->Logical || Offset-E->Logical>=Size)continue;
  Skip=Offset-E->Logical;Take=Size-Skip;if(Take>Bytes)Take=Bytes;
  Error=Write(E->Lba*4096+Skip,Src,Take);if(Error)return Error;
  Offset+=Take;Src+=Take;Bytes-=Take;
 }
 return Bytes?-1:0;
}
'''


def patch_redwood_ufshc_h(src: str) -> str:
    old = 'int ufshc_read(uint8_t lun, uint64_t offset, uint8_t *dst, uint64_t len);\n'
    new = (
        'struct ufshc_write_extent {\n'
        '\tuint64_t lba;\n'
        '\tuint64_t blocks;\n'
        '};\n'
        'int ufshc_set_write_extents(const struct ufshc_write_extent *extents, uint32_t count, '
        'uint64_t fixture_lba, uint64_t fixture_blocks);\n'
        'int ufshc_read(uint8_t lun, uint64_t offset, uint8_t *dst, uint64_t len);\n'
        'int ufshc_write(uint8_t lun, uint64_t offset, const uint8_t *src, uint64_t len);\n'
        'int ufshc_sync(uint8_t lun);\n'
    )
    return edit_once(src, old, new, 'redwood_ufshc.h')


def patch_redwood_ufshc_c(src: str) -> str:
    src = edit_once(
        src,
        'static uint64_t hc_requests, hc_errors, hc_bytes, hc_wait_us, hc_refused, hc_most_in_flight, hc_proofs;\n',
        'static uint64_t hc_requests, hc_errors, hc_bytes, hc_wait_us, hc_refused, hc_most_in_flight, hc_proofs;\n'
        'static uint64_t hc_writes, hc_write_bytes, hc_syncs;\n'
        'static struct ufshc_write_extent hc_write_extents[512];\n'
        'static uint32_t hc_write_extent_count;\n'
        'static uint64_t hc_fixture_lba, hc_fixture_blocks;\n'
        'static volatile bool hc_write_enabled;\n',
        'ufshc globals',
    )
    src = edit_once(
        src,
        'SYSCTL_QUAD(_kern_redwood, OID_AUTO, ufs_native_most_in_flight, CTLFLAG_RD | CTLFLAG_LOCKED, &hc_most_in_flight,\n'
        '    "the most reads this kernel\'s own UFS driver has had in flight at once");\n',
        'SYSCTL_QUAD(_kern_redwood, OID_AUTO, ufs_native_most_in_flight, CTLFLAG_RD | CTLFLAG_LOCKED, &hc_most_in_flight,\n'
        '    "the most reads this kernel\'s own UFS driver has had in flight at once");\n'
        'SYSCTL_QUAD(_kern_redwood, OID_AUTO, ufs_native_writes, CTLFLAG_RD | CTLFLAG_LOCKED, &hc_writes,\n'
        '    "writes this kernel\'s own UFS driver has committed to extent whitelist");\n'
        'SYSCTL_QUAD(_kern_redwood, OID_AUTO, ufs_native_write_bytes, CTLFLAG_RD | CTLFLAG_LOCKED, &hc_write_bytes,\n'
        '    "bytes this kernel\'s own UFS driver has written");\n'
        'SYSCTL_QUAD(_kern_redwood, OID_AUTO, ufs_native_syncs, CTLFLAG_RD | CTLFLAG_LOCKED, &hc_syncs,\n'
        '    "cache syncs this kernel\'s own UFS driver has completed");\n',
        'ufshc sysctls',
    )

    old_whitelist = '''static const char *
hc_refusal(const uint8_t *upiu, uint32_t dw0, uint32_t lun_mask, bool any_command_type)
{
	const uint8_t *cdb = upiu + 16;
	uint32_t dd = dw0 & UTRD_DD_MASK;
	uint64_t expected = (uint64_t)upiu[12] << 24 | (uint64_t)upiu[13] << 16 | (uint64_t)upiu[14] << 8 | upiu[15];
	uint8_t lun = upiu[2];

	/* the data direction: from the device, or none -- never to it */
	if (dd == UTRD_DD_OUT || dd == UTRD_DD_MASK) {
		return "data from host to device";
	}
	if (!any_command_type && (dw0 & UTRD_CT_MASK) != UTRD_CT_UFS) {
		return "not a UFS storage command type";
	}
	/* a SCSI command, and its flags: never W */
	if ((upiu[0] & 0x3f) != UPIU_COMMAND) {
		return "not a SCSI command (a query, task management, NOP, ...)";
	}
	if (upiu[1] & UPIU_FLAG_WRITE) {
		return "the W flag";
	}
	if (upiu[4] & 0x0f) {
		return "not the SCSI command set";
	}
	/* a normal logical unit, and one reads may go to now */
	if (lun & LUN_WELL_KNOWN) {
		return "a well-known logical unit";
	}
	if (lun >= 8 || (lun_mask & (1u << lun)) == 0) {
		return "a logical unit reads do not go to now";
	}
	/* the operation */
	switch (cdb[0]) {
	case 0x28:      /* READ(10) */
	case 0x88: {    /* READ(16) */
		uint64_t blocks = cdb[0] == 0x28 ? ((uint64_t)cdb[7] << 8 | cdb[8]) :
		    ((uint64_t)cdb[10] << 24 | (uint64_t)cdb[11] << 16 | (uint64_t)cdb[12] << 8 | cdb[13]);

		if (dd != UTRD_DD_IN || (upiu[1] & UPIU_FLAG_READ) == 0) {
			return "a read without data from the device";
		}
		if (blocks == 0 || expected != blocks * BLOCK) {
			return "a read whose length is not what the UPIU expects";
		}
		return NULL;
	}
	case 0x00:      /* TEST UNIT READY */
		return dd == UTRD_DD_NONE && expected == 0 && (upiu[1] & UPIU_FLAG_READ) == 0 ? NULL :
		       "TEST UNIT READY with data";
	case 0x03:      /* REQUEST SENSE */
	case 0x12:      /* INQUIRY */
	case 0x25:      /* READ CAPACITY(10) */
		return NULL;
	case 0x9e:      /* SERVICE ACTION IN(16): READ CAPACITY(16) only */
		return (cdb[1] & 0x1f) == 0x10 ? NULL : "a SERVICE ACTION IN other than READ CAPACITY(16)";
	default:
		return "a SCSI operation not on the list";
	}
}

static bool
ufshc_permitted(const uint8_t *upiu, uint32_t dw0)
{
	const char *why = hc_refusal(upiu, dw0, hc_lun_mask, false);'''

    new_whitelist = '''static bool
hc_ranges_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1)
{
	return a0 < b1 && b0 < a1;
}

static bool
hc_lba_write_permitted_table(const struct ufshc_write_extent *extents, uint32_t count,
    uint64_t fixture_lba, uint64_t fixture_blocks, uint64_t lba, uint64_t blocks)
{
	if (!extents || count == 0 || blocks == 0 || lba + blocks <= lba || lba + blocks > 0xffffffffULL) {
		return false;
	}
	if (fixture_blocks && hc_ranges_overlap(lba, lba + blocks, fixture_lba, fixture_lba + fixture_blocks)) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (lba >= extents[i].lba && lba + blocks <= extents[i].lba + extents[i].blocks) {
			return true;
		}
	}
	return false;
}

int
ufshc_set_write_extents(const struct ufshc_write_extent *extents, uint32_t count,
    uint64_t fixture_lba, uint64_t fixture_blocks)
{
	lck_mtx_lock(&hc_lock);
	hc_write_enabled = false;
	hc_write_extent_count = 0;
	if (!extents || count == 0 || count > 512 || !fixture_blocks || fixture_lba + fixture_blocks <= fixture_lba) {
		lck_mtx_unlock(&hc_lock);
		return EINVAL;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (!extents[i].blocks || extents[i].lba + extents[i].blocks <= extents[i].lba ||
		    extents[i].lba + extents[i].blocks > 0xffffffffULL) {
			lck_mtx_unlock(&hc_lock);
			return EINVAL;
		}
		if (hc_ranges_overlap(extents[i].lba, extents[i].lba + extents[i].blocks,
		    fixture_lba, fixture_lba + fixture_blocks)) {
			lck_mtx_unlock(&hc_lock);
			return EINVAL;
		}
		hc_write_extents[i] = extents[i];
	}
	hc_fixture_lba = fixture_lba;
	hc_fixture_blocks = fixture_blocks;
	hc_write_extent_count = count;
	__asm__ volatile ("dsb sy" ::: "memory");
	hc_write_enabled = true;
	lck_mtx_unlock(&hc_lock);
	hc_say("ufs: native: persistent write whitelist armed (%u extents, fixture %llu+%llu protected)\\n",
	    count, fixture_lba, fixture_blocks);
	return 0;
}

static const char *
hc_refusal_with_extents(const uint8_t *upiu, uint32_t dw0, uint32_t lun_mask, bool any_command_type,
    bool allow_write, const struct ufshc_write_extent *extents, uint32_t extent_count,
    uint64_t fixture_lba, uint64_t fixture_blocks)
{
	const uint8_t *cdb = upiu + 16;
	uint32_t dd = dw0 & UTRD_DD_MASK;
	uint64_t expected = (uint64_t)upiu[12] << 24 | (uint64_t)upiu[13] << 16 | (uint64_t)upiu[14] << 8 | upiu[15];
	uint8_t lun = upiu[2];

	if (dd == UTRD_DD_MASK) {
		return "invalid data direction";
	}
	if (!allow_write && dd == UTRD_DD_OUT) {
		return "data from host to device";
	}
	if (!any_command_type && (dw0 & UTRD_CT_MASK) != UTRD_CT_UFS) {
		return "not a UFS storage command type";
	}
	if ((upiu[0] & 0x3f) != UPIU_COMMAND) {
		return "not a SCSI command (a query, task management, NOP, ...)";
	}
	if (!allow_write && (upiu[1] & UPIU_FLAG_WRITE)) {
		return "the W flag";
	}
	if ((upiu[1] & (UPIU_FLAG_READ | UPIU_FLAG_WRITE)) == (UPIU_FLAG_READ | UPIU_FLAG_WRITE)) {
		return "both R and W flags set";
	}
	if (upiu[4] & 0x0f) {
		return "not the SCSI command set";
	}
	if (lun & LUN_WELL_KNOWN) {
		return "a well-known logical unit";
	}
	if (lun >= 8 || (lun_mask & (1u << lun)) == 0) {
		return "a logical unit reads do not go to now";
	}
	switch (cdb[0]) {
	case 0x28:      /* READ(10) */
	case 0x88: {    /* READ(16) */
		uint64_t blocks = cdb[0] == 0x28 ? ((uint64_t)cdb[7] << 8 | cdb[8]) :
		    ((uint64_t)cdb[10] << 24 | (uint64_t)cdb[11] << 16 | (uint64_t)cdb[12] << 8 | cdb[13]);

		if (dd != UTRD_DD_IN || (upiu[1] & UPIU_FLAG_READ) == 0) {
			return "a read without data from the device";
		}
		if (blocks == 0 || expected != blocks * BLOCK) {
			return "a read whose length is not what the UPIU expects";
		}
		return NULL;
	}
	case 0x2a: {    /* WRITE(10) -- only inside validated File[1] LBA extents */
		uint64_t lba, blocks;

		if (!allow_write || lun != 0) {
			return "WRITE(10) not permitted";
		}
		if (dd != UTRD_DD_OUT || (upiu[1] & UPIU_FLAG_WRITE) == 0) {
			return "a write without data from host to device";
		}
		lba = ((uint64_t)cdb[2] << 24) | ((uint64_t)cdb[3] << 16) | ((uint64_t)cdb[4] << 8) | cdb[5];
		blocks = ((uint64_t)cdb[7] << 8) | cdb[8];
		if (blocks == 0 || expected != blocks * BLOCK) {
			return "a write whose length is not what the UPIU expects";
		}
		if (!hc_lba_write_permitted_table(extents, extent_count, fixture_lba, fixture_blocks, lba, blocks)) {
			return "WRITE(10) outside validated extent whitelist";
		}
		return NULL;
	}
	case 0x35:      /* SYNCHRONIZE CACHE(10) */
		if (!allow_write || lun != 0) {
			return "SYNCHRONIZE CACHE(10) not permitted";
		}
		if (dd != UTRD_DD_NONE || (upiu[1] & (UPIU_FLAG_READ | UPIU_FLAG_WRITE)) != 0 || expected != 0 ||
		    cdb[1] != 0 || cdb[6] != 0 || cdb[7] != 0 || cdb[8] != 0) {
			return "SYNCHRONIZE CACHE(10) with unexpected flags or length";
		}
		return NULL;
	case 0x00:      /* TEST UNIT READY */
		return dd == UTRD_DD_NONE && expected == 0 && (upiu[1] & UPIU_FLAG_READ) == 0 ? NULL :
		       "TEST UNIT READY with data";
	case 0x03:      /* REQUEST SENSE */
	case 0x12:      /* INQUIRY */
	case 0x25:      /* READ CAPACITY(10) */
		return (dd == UTRD_DD_OUT || (upiu[1] & UPIU_FLAG_WRITE)) ? "write on read-only cmd" : NULL;
	case 0x9e:      /* SERVICE ACTION IN(16): READ CAPACITY(16) only */
		return ((cdb[1] & 0x1f) == 0x10 && dd != UTRD_DD_OUT && !(upiu[1] & UPIU_FLAG_WRITE)) ?
		       NULL : "a SERVICE ACTION IN other than READ CAPACITY(16)";
	default:
		return "a SCSI operation not on the list";
	}
}

static const char *
hc_refusal(const uint8_t *upiu, uint32_t dw0, uint32_t lun_mask, bool any_command_type)
{
	return hc_refusal_with_extents(upiu, dw0, lun_mask, any_command_type, false, NULL, 0, 0, 0);
}

static bool
ufshc_permitted(const uint8_t *upiu, uint32_t dw0)
{
	const char *why = hc_refusal_with_extents(upiu, dw0, hc_lun_mask, false,
	    hc_write_enabled, hc_write_extents, hc_write_extent_count, hc_fixture_lba, hc_fixture_blocks);'''
    src = edit_once(src, old_whitelist, new_whitelist, 'hc_refusal + ufshc_permitted')

    old_make = '''static void
hc_make_tur(struct hc_cmd *c, uint8_t lun, uint8_t tag)'''
    new_make = '''static void
hc_make_write(struct hc_cmd *c, uint8_t lun, uint8_t tag, uint32_t lba, uint32_t blocks)
{
	uint32_t bytes = blocks * BLOCK;

	bzero(c, sizeof(*c));
	c->upiu[0] = UPIU_COMMAND;
	c->upiu[1] = UPIU_FLAG_WRITE;
	c->upiu[2] = lun;
	c->upiu[3] = tag;
	c->upiu[12] = (uint8_t)(bytes >> 24);
	c->upiu[13] = (uint8_t)(bytes >> 16);
	c->upiu[14] = (uint8_t)(bytes >> 8);
	c->upiu[15] = (uint8_t)bytes;
	c->upiu[16] = 0x2a;                     /* WRITE(10) */
	c->upiu[18] = (uint8_t)(lba >> 24);
	c->upiu[19] = (uint8_t)(lba >> 16);
	c->upiu[20] = (uint8_t)(lba >> 8);
	c->upiu[21] = (uint8_t)lba;
	c->upiu[23] = (uint8_t)(blocks >> 8);
	c->upiu[24] = (uint8_t)blocks;
	c->dw0 = UTRD_CT_UFS | UTRD_DD_OUT;
}

static void
hc_make_sync(struct hc_cmd *c, uint8_t lun, uint8_t tag)
{
	bzero(c, sizeof(*c));
	c->upiu[0] = UPIU_COMMAND;
	c->upiu[2] = lun;
	c->upiu[3] = tag;
	c->upiu[16] = 0x35;                     /* SYNCHRONIZE CACHE(10) */
	c->dw0 = UTRD_CT_UFS | UTRD_DD_NONE;
}

static void
hc_make_tur(struct hc_cmd *c, uint8_t lun, uint8_t tag)'''
    src = edit_once(src, old_make, new_make, 'hc_make_write + hc_make_sync')

    old_selftest_end = '''\t\thc_make_tur(&c, 0, 0);
\t\tright &= hc_refusal(c.upiu, c.dw0, 1u << 0, false) == NULL;
\t}'''
    new_selftest_end = '''\t\thc_make_tur(&c, 0, 0);
\t\tright &= hc_refusal(c.upiu, c.dw0, 1u << 0, false) == NULL;
\t\tstatic const struct ufshc_write_extent mock_ext = { .lba = 1000, .blocks = 64 };
\t\thc_make_write(&c, 0, 1, 1000, 16);
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, false, &mock_ext, 1, 2000, 16) != NULL;
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, true, &mock_ext, 1, 2000, 16) == NULL;
\t\thc_make_write(&c, 0, 1, 1060, 8);
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, true, &mock_ext, 1, 2000, 16) != NULL;
\t\thc_make_write(&c, 0, 1, 2000, 4);
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, true, &mock_ext, 1, 2000, 16) != NULL;
\t\thc_make_sync(&c, 0, 1);
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, false, &mock_ext, 1, 2000, 16) != NULL;
\t\tright &= hc_refusal_with_extents(c.upiu, c.dw0, 1u << 0, false, true, &mock_ext, 1, 2000, 16) == NULL;
\t}'''
    src = edit_once(src, old_selftest_end, new_selftest_end, 'selftest write checks')

    old_read_end = '''\treturn error;
}

/* ---- the proof, and the switches ---- */'''
    new_write_sync = '''\treturn error;
}

int
ufshc_write(uint8_t lun, uint64_t offset, const uint8_t *src, uint64_t len)
{
	struct {
		struct hc_slot *slot;
		uint32_t lba, blocks, take;
	} q[SLOTS];
	uint32_t head = 0, tail = 0, per = hc_slot_buffer / BLOCK;
	int error = 0;

	if (!hc_usable || !hc_in || hc_dead || hc_closed || !hc_write_enabled) {
		return ENXIO;
	}
	if (lun != 0 || !src || !len || (offset % BLOCK) != 0 || (len % BLOCK) != 0) {
		return EINVAL;
	}
	while ((len > 0 && error == 0) || head != tail) {
		while (len > 0 && error == 0 && tail - head < SLOTS) {
			uint64_t first = offset / BLOCK;
			uint64_t blocks = len / BLOCK, take;
			struct hc_slot *s = hc_take(head == tail);
			struct hc_cmd c;
			int e;

			if (s == NULL) {
				if (head == tail) {
					error = ENXIO;
				}
				break;
			}
			if (blocks > per) {
				blocks = per;
			}
			if (first + blocks > 0xffffffffULL) {
				hc_give(s);
				error = EINVAL;
				break;
			}
			take = blocks * BLOCK;
			memcpy(s->data, src, take);
			FlushPoC_DcacheRegion((vm_offset_t)s->data, (size_t)take);
			hc_make_write(&c, lun, (uint8_t)s->number, (uint32_t)first, (uint32_t)blocks);
			e = hc_place(s, &c, (uint32_t)take);
			if (e == 0) {
				e = hc_ring(s);
			}
			if (e != 0) {
				hc_give(s);
				error = e;
				break;
			}
			q[tail % SLOTS].slot = s;
			q[tail % SLOTS].lba = (uint32_t)first;
			q[tail % SLOTS].blocks = (uint32_t)blocks;
			q[tail % SLOTS].take = (uint32_t)take;
			tail++;
			offset += take;
			src += take;
			len -= take;
		}
		if (head != tail) {
			typeof(q[0]) *e = &q[head % SLOTS];
			char what[48];
			int r;

			snprintf(what, sizeof(what), "WRITE LUN %u, blocks %u..%u", lun, e->lba, e->lba + e->blocks - 1);
			r = hc_complete(e->slot, what, false);
			if (r == 0) {
				os_atomic_inc(&hc_writes, relaxed);
				os_atomic_add(&hc_write_bytes, (uint64_t)e->blocks * BLOCK, relaxed);
			} else if (error == 0) {
				error = r;
			}
			if (r != ETIMEDOUT) {
				hc_give(e->slot);
			}
			head++;
		}
	}
	return error;
}

int
ufshc_sync(uint8_t lun)
{
	struct hc_slot *s;
	struct hc_cmd c;
	int error;

	if (!hc_usable || !hc_in || hc_dead || hc_closed || !hc_write_enabled) {
		return ENXIO;
	}
	if (lun != 0) {
		return EINVAL;
	}
	s = hc_take(true);
	if (s == NULL) {
		return ENXIO;
	}
	hc_make_sync(&c, lun, (uint8_t)s->number);
	error = hc_place(s, &c, 0);
	if (error == 0) {
		error = hc_ring(s);
	}
	if (error == 0) {
		error = hc_complete(s, "SYNCHRONIZE CACHE(10)", false);
		if (error == 0) {
			os_atomic_inc(&hc_syncs, relaxed);
		}
	}
	if (error != ETIMEDOUT) {
		hc_give(s);
	}
	return error;
}

/* ---- the proof, and the switches ---- */'''
    src = edit_once(src, old_read_end, new_write_sync, 'ufshc_write + ufshc_sync')

    src = edit_once(
        src,
        '\t(late ? hc_say_late : hc_say)("ufs: native: %s: %llu reads, %llu errors, %llu bytes, %llu ms waiting (summed over reads), at most %llu "',
        '\t(late ? hc_say_late : hc_say)("ufs: native: %s: %llu writes (%llu bytes, %llu syncs); "\n'
        '\t    "%llu reads, %llu errors, %llu bytes, %llu ms waiting (summed over reads), at most %llu "',
        'hc_report fmt',
    )
    src = edit_once(
        src,
        '\t    "in flight, %llu refused, list in %llu times and out %llu times, %llu proofs%s\\n", when, hc_requests, hc_errors,',
        '\t    "in flight, %llu refused, list in %llu times and out %llu times, %llu proofs%s\\n", when, '
        'hc_writes, hc_write_bytes, hc_syncs, hc_requests, hc_errors,',
        'hc_report args',
    )

    old_quiesce = '\thc_in = false;\n\tif (hc_leave) {'
    new_quiesce = '''\tif (hc_in && !hc_dead && hc_write_enabled && hc_writes > 0 &&
	    hc_read(UFSHC_UTRLBA) == hc_list_lo && hc_read(UFSHC_UTRLBAU) == hc_list_hi &&
	    (hc_read(UFSHC_UTRLRSR) & 1)) {
		uint64_t wt;
		for (wt = mach_absolute_time(); hc_read(UFSHC_UTRLDBR) != 0 && hc_us_since(wt) < 1000000;) {
			__builtin_arm_yield();
		}
		if (hc_read(UFSHC_UTRLDBR) == 0) {
			struct hc_cmd sc;
			struct hc_slot *s0 = &hc_slots[SLOT_PROOF];
			hc_make_sync(&sc, 0, SLOT_PROOF);
			if (hc_refusal_with_extents(sc.upiu, sc.dw0, hc_lun_mask, false, true,
			    hc_write_extents, hc_write_extent_count, hc_fixture_lba, hc_fixture_blocks) == NULL) {
				hc_put(s0->ucd, sc.upiu, sizeof(sc.upiu));
				for (uint32_t i = sizeof(sc.upiu) / 4; i < UCD_PRDT / 4; i++) {
					s0->ucd[i] = 0;
				}
				s0->utrd[0] = sc.dw0;
				s0->utrd[1] = 0;
				s0->utrd[2] = OCS_INVALID;
				s0->utrd[3] = 0;
				s0->utrd[4] = (uint32_t)s0->ucd_pa;
				s0->utrd[5] = (uint32_t)(s0->ucd_pa >> 32);
				s0->utrd[6] = ((UCD_RESPONSE / 4) << 16) | (UCD_RESPONSE / 4);
				s0->utrd[7] = (UCD_PRDT / 4) << 16;
				__asm__ volatile ("dsb sy" ::: "memory");
				hc_write(UFSHC_UTRLDBR, 1u << SLOT_PROOF);
				for (wt = mach_absolute_time();
				    (hc_read(UFSHC_UTRLDBR) & (1u << SLOT_PROOF)) && hc_us_since(wt) < 2000000;) {
					__builtin_arm_yield();
				}
				__asm__ volatile ("dsb sy" ::: "memory");
				volatile const uint8_t *rsp = (volatile const uint8_t *)s0->ucd + UCD_RESPONSE;
				uint32_t ocs = s0->utrd[2] & 0xff;
				if (!(hc_read(UFSHC_UTRLDBR) & (1u << SLOT_PROOF)) && ocs == OCS_SUCCESS &&
				    rsp[6] == 0 && rsp[7] == 0) {
					hc_syncs++;
				}
				hc_say_late("ufs: native: quiesce sync ocs=%x resp=%02x status=%02x db=%08x\\n",
				    ocs, rsp[6], rsp[7], hc_read(UFSHC_UTRLDBR));
				hc_make_tur(&sc, 0, SLOT_PROOF);
				hc_put(s0->ucd, sc.upiu, sizeof(sc.upiu));
				s0->utrd[0] = sc.dw0;
			}
		}
	}
	hc_in = false;
	if (hc_leave) {'''
    src = edit_once(src, old_quiesce, new_quiesce, 'quiesce sync')
    return src


def patch_sony_m2_readprobe(src: str) -> str:
    # Apply verified_setup_profile + SMP + emergency note first (same as BASE_K worker),
    # then add persistent 24 GiB UFS write/sync/flush + Boot #2+ compatibility.
    src = edit_once(
        src,
        'static int m2_read(SU64 off,unsigned char *dst,SU64 bytes){return ufshc_read(0,off,dst,bytes);}\n',
        'static bool m2_persist_enabled;\n'
        'static unsigned m2_persist_flushed;\n'
        'static int m2_read(SU64 off,unsigned char *dst,SU64 bytes){return ufshc_read(0,off,dst,bytes);}\n'
        'static int m2_write(SU64 off,const unsigned char *src,SU64 bytes){return ufshc_write(0,off,src,bytes);}\n',
        'readprobe m2_write decl',
    )
    src = edit_once(
        src,
        '    m2_layout.File[1].Bytes!=12654215168ULL || m2_layout.PartitionFirst!=270601 || m2_layout.PartitionBlocks!=13296370 ||\n',
        '    (m2_layout.File[1].Bytes!=12654215168ULL && m2_layout.File[1].Bytes!=25769803776ULL) ||\n'
        '    m2_layout.PartitionFirst!=270601 || m2_layout.PartitionBlocks!=13296370 ||\n',
        'm2_acquire sizes',
    )
    old_open = '''int sony_m2_image_open(void);
int sony_m2_image_read(uint64_t,unsigned char *,uint64_t);
void sony_m2_audit_root(void);
int sony_m2_image_open(void){
 uint32_t enabled=0;PE_parse_boot_argn("sony_ufs_publish",&enabled,sizeof(enabled));if(enabled!=1)return ENXIO;
 int old=0;
 if(!__atomic_compare_exchange_n(&m2_image_state,&old,1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return old==2?0:ENXIO;
 int error=m2_acquire();unsigned char *buffer=NULL;
 if(!error){buffer=kalloc_data(65536,Z_WAITOK);if(!buffer)error=ENOMEM;}
 if(!error){
  error=SonyExtentRead(&m2_layout,0,0,buffer,65536,m2_read);
  uint64_t hash=0xcbf29ce484222325ULL;
  if(!error){for(unsigned i=0;i<65536;i++){hash^=buffer[i];hash*=0x100000001b3ULL;}if(hash!=m2_layout.File[0].ProofFnv)error=EIO;}
 }
 if(buffer)kfree_data(buffer,65536);
 if(error){redwood_ufs_quiesce();__atomic_store_n(&m2_image_state,3,__ATOMIC_RELEASE);printf("M2B4_IMAGE_OPEN_FAILED error=%d\\n",error);return error;}
 __atomic_store_n(&m2_image_state,2,__ATOMIC_RELEASE);
 printf("M2B4_IMAGE_OPEN_PASS bytes=%llu extents=%u physical_readonly=1\\n",m2_layout.File[1].Bytes,m2_layout.File[1].Count);return 0;
}
int sony_m2_image_read(uint64_t offset,unsigned char *dst,uint64_t bytes){
 if(__atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2)return ENXIO;
 if(!dst||!bytes||bytes>65536)return EINVAL;
 return SonyExtentRead(&m2_layout,1,offset,dst,bytes,m2_read);
}'''
    new_open = '''int sony_m2_image_open(void);
int sony_m2_image_read(uint64_t,unsigned char *,uint64_t);
int sony_m2_image_write(uint64_t,const unsigned char *,uint64_t);
int sony_m2_image_sync(void);
uint64_t sony_m2_image_bytes(void);
void sony_m2_persist_flush_for_return(void);
void sony_m2_audit_root(void);
int sony_m2_image_open(void){
 uint32_t enabled=0,persist=0,cow=0;
 PE_parse_boot_argn("sony_ufs_publish",&enabled,sizeof(enabled));if(enabled!=1)return ENXIO;
 PE_parse_boot_argn("sony_m2_persist",&persist,sizeof(persist));
 PE_parse_boot_argn("sony_m2_cow",&cow,sizeof(cow));
 if(persist>1 || cow>1 || (persist==1 && cow==1))return EINVAL;
 int old=0;
 if(!__atomic_compare_exchange_n(&m2_image_state,&old,1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return old==2?0:ENXIO;
 int error=m2_acquire();unsigned char *buffer=NULL;
 if(!error){buffer=kalloc_data(65536,Z_WAITOK);if(!buffer)error=ENOMEM;}
 if(!error){
  error=SonyExtentRead(&m2_layout,0,0,buffer,65536,m2_read);
  uint64_t hash=0xcbf29ce484222325ULL;
  if(!error){for(unsigned i=0;i<65536;i++){hash^=buffer[i];hash*=0x100000001b3ULL;}if(hash!=m2_layout.File[0].ProofFnv)error=EIO;}
 }
 if(!error && persist==1){
  struct ufshc_write_extent *wexts=kalloc_data(sizeof(struct ufshc_write_extent)*m2_layout.File[1].Count,Z_WAITOK);
  if(!wexts){error=ENOMEM;}
  else{
   for(uint32_t i=0;i<m2_layout.File[1].Count;i++){
    const SONY_UFS_EXTENT *e=&m2_layout.Extent[m2_layout.File[1].First+i];
    wexts[i].lba=e->Lba;wexts[i].blocks=e->Blocks;
   }
   error=ufshc_set_write_extents(wexts,m2_layout.File[1].Count,m2_layout.Extent[0].Lba,m2_layout.Extent[0].Blocks);
   kfree_data(wexts,sizeof(struct ufshc_write_extent)*m2_layout.File[1].Count);
   if(!error)m2_persist_enabled=true;
  }
 }
 if(buffer)kfree_data(buffer,65536);
 if(error){redwood_ufs_quiesce();__atomic_store_n(&m2_image_state,3,__ATOMIC_RELEASE);printf("M2B4_IMAGE_OPEN_FAILED error=%d\\n",error);return error;}
 __atomic_store_n(&m2_image_state,2,__ATOMIC_RELEASE);
 printf("M2B4_IMAGE_OPEN_PASS bytes=%llu extents=%u physical_readonly=%u persistent=%u\\n",
     m2_layout.File[1].Bytes,m2_layout.File[1].Count,persist==1?0:1,persist==1?1:0);
 return 0;
}
int sony_m2_image_read(uint64_t offset,unsigned char *dst,uint64_t bytes){
 if(__atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2)return ENXIO;
 if(!dst||!bytes||bytes>65536)return EINVAL;
 return SonyExtentRead(&m2_layout,1,offset,dst,bytes,m2_read);
}
int sony_m2_image_write(uint64_t offset,const unsigned char *src,uint64_t bytes){
 if(__atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2 || !m2_persist_enabled)return ENXIO;
 if(!src||!bytes||bytes>65536||(offset%4096)!=0||(bytes%4096)!=0)return EINVAL;
 return SonyExtentWrite(&m2_layout,1,offset,src,bytes,m2_write);
}
int sony_m2_image_sync(void){
 if(__atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2 || !m2_persist_enabled)return ENXIO;
 return ufshc_sync(0);
}
uint64_t sony_m2_image_bytes(void){
 if(__atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2)return 0;
 return m2_layout.File[1].Bytes;
}
void sony_m2_persist_flush_for_return(void){
 if(!m2_persist_enabled || __atomic_load_n(&m2_image_state,__ATOMIC_ACQUIRE)!=2)return;
 if(__atomic_exchange_n(&m2_persist_flushed,1,__ATOMIC_ACQ_REL)!=0)return;
 vnode_t vp=NULLVP;
 vfs_context_t ctx=vfs_context_kernel();
 int lookup_err=vnode_lookup("/private/var",0,&vp,ctx);
 int sync_err=0;
 if(!lookup_err && vp){
  sync_err=VFS_SYNC(vnode_mount(vp),MNT_WAIT,ctx);
  vnode_put(vp);
 }
 int ufs_err=ufshc_sync(0);
 printf("M2P_RETURN_FLUSH lookup=%d vfs_sync=%d ufs_sync=%d\\n",lookup_err,sync_err,ufs_err);
}'''
    src = edit_once(src, old_open, new_open, 'sony_m2_image_open/write/sync')

    # Setup profile: accept persist==1 as well as cow==1, and relax exact size/bytes equality on persistent preseeded boots
    old_setup_fn = '''static int
m2_prepare_initial_setup(mount_t data_mount, unsigned char *scratch, vfs_context_t context)
{
    uint32_t copy_on_write = 0;
    uint32_t launch_apple = 0;
    if (!PE_parse_boot_argn("sony_m2_cow", &copy_on_write, sizeof(copy_on_write)) ||
        copy_on_write != 1 ||
        !PE_parse_boot_argn("sony_m2_apple_exec", &launch_apple, sizeof(launch_apple)) ||
        launch_apple != 1) {
        return EINVAL;
    }'''
    new_setup_fn = '''static int
m2_prepare_initial_setup(mount_t data_mount, unsigned char *scratch, vfs_context_t context, bool preseeded)
{
    uint32_t copy_on_write = 0;
    uint32_t persist = 0;
    uint32_t launch_apple = 0;
    PE_parse_boot_argn("sony_m2_cow", &copy_on_write, sizeof(copy_on_write));
    PE_parse_boot_argn("sony_m2_persist", &persist, sizeof(persist));
    if ((copy_on_write != 1 && persist != 1) ||
        !PE_parse_boot_argn("sony_m2_apple_exec", &launch_apple, sizeof(launch_apple)) ||
        launch_apple != 1) {
        return EINVAL;
    }'''
    src = edit_once(src, old_setup_fn, new_setup_fn, 'm2_prepare_initial_setup sig')

    old_pref_loop = '''    for (unsigned i = 0; i < sizeof(m2_setup_preferences) / sizeof(m2_setup_preferences[0]); ++i) {
        const struct m2_setup_preference *preference = &m2_setup_preferences[i];
        vnode_t file = NULLVP;
        error = vnode_lookup(preference->path, VNODE_LOOKUP_NOFOLLOW, &file, context);
        if (!error) {
            vnode_put(file);
            return EEXIST;
        }
        if (error != ENOENT) {
            return error;
        }
    }

    for (unsigned i = 0; i < sizeof(m2_setup_preferences) / sizeof(m2_setup_preferences[0]); ++i) {
        const struct m2_setup_preference *preference = &m2_setup_preferences[i];
        vnode_t file = NULLVP;
        const int write_mode = FWRITE | O_CREAT | O_EXCL | O_NOFOLLOW;
        error = vnode_open(preference->path, write_mode, 0600, 0, &file, context);
        if (error) {
            return error;
        }
        if (!vnode_isreg(file) || vnode_mount(file) != data_mount) {
            error = EINVAL;
        } else {
            int residual = 0;
            error = vn_rdwr(UIO_WRITE, file, (caddr_t)preference->bytes,
                (int)preference->size, 0, UIO_SYSSPACE, IO_SYNC,
                vfs_context_ucred(context), &residual, vfs_context_proc(context));
            if (!error && residual) {
                error = EIO;
            }
            if (!error) {
                struct vnode_attr attr;
                VATTR_INIT(&attr);
                VATTR_SET(&attr, va_uid, 501);
                VATTR_SET(&attr, va_gid, 501);
                VATTR_SET(&attr, va_mode, 0600);
                error = vnode_setattr(file, &attr, context);
            }
        }
        int close_error = vnode_close(file, FWRITE, context);
        if (error || close_error) {
            return error ? error : close_error;
        }

        error = vnode_open(preference->path, FREAD | O_NOFOLLOW, 0, 0, &file, context);
        if (error) {
            return error;
        }
        error = m2_verify_setup_preference(file, data_mount, preference->size, context);
        if (!error) {
            int residual = 0;
            error = vn_rdwr(UIO_READ, file, (caddr_t)scratch, (int)preference->size,
                0, UIO_SYSSPACE, 0, vfs_context_ucred(context), &residual,
                vfs_context_proc(context));
            if (!error && (residual || memcmp(scratch, preference->bytes, preference->size))) {
                error = EIO;
            }
        }
        close_error = vnode_close(file, FREAD, context);
        if (error || close_error) {
            return error ? error : close_error;
        }
        printf("M2C_SETUP_PREF_PASS path=%s bytes=%lu uid=501 gid=501 mode=0600\\n",
            preference->path, (unsigned long)preference->size);
    }'''

    new_pref_loop = '''    if (!preseeded) {
        for (unsigned i = 0; i < sizeof(m2_setup_preferences) / sizeof(m2_setup_preferences[0]); ++i) {
            const struct m2_setup_preference *preference = &m2_setup_preferences[i];
            vnode_t file = NULLVP;
            error = vnode_lookup(preference->path, VNODE_LOOKUP_NOFOLLOW, &file, context);
            if (!error) {
                vnode_put(file);
                return EEXIST;
            }
            if (error != ENOENT) {
                return error;
            }
        }
    }

    for (unsigned i = 0; i < sizeof(m2_setup_preferences) / sizeof(m2_setup_preferences[0]); ++i) {
        const struct m2_setup_preference *preference = &m2_setup_preferences[i];
        vnode_t file = NULLVP;
        if (!preseeded) {
            const int write_mode = FWRITE | O_CREAT | O_EXCL | O_NOFOLLOW;
            error = vnode_open(preference->path, write_mode, 0600, 0, &file, context);
            if (error) {
                return error;
            }
            if (!vnode_isreg(file) || vnode_mount(file) != data_mount) {
                error = EINVAL;
            } else {
                int residual = 0;
                error = vn_rdwr(UIO_WRITE, file, (caddr_t)preference->bytes,
                    (int)preference->size, 0, UIO_SYSSPACE, IO_SYNC,
                    vfs_context_ucred(context), &residual, vfs_context_proc(context));
                if (!error && residual) {
                    error = EIO;
                }
                if (!error) {
                    struct vnode_attr attr;
                    VATTR_INIT(&attr);
                    VATTR_SET(&attr, va_uid, 501);
                    VATTR_SET(&attr, va_gid, 501);
                    VATTR_SET(&attr, va_mode, 0600);
                    error = vnode_setattr(file, &attr, context);
                }
            }
            int close_error = vnode_close(file, FWRITE, context);
            if (error || close_error) {
                return error ? error : close_error;
            }
        }

        error = vnode_open(preference->path, FREAD | O_NOFOLLOW, 0, 0, &file, context);
        if (error) {
            return error;
        }
        uint64_t verified_bytes = preference->size;
        if (persist == 1 && preseeded) {
            if (!vnode_isreg(file) || vnode_mount(file) != data_mount) {
                error = EINVAL;
            } else {
                struct vnode_attr attr;
                VATTR_INIT(&attr);
                VATTR_WANTED(&attr, va_uid);
                VATTR_WANTED(&attr, va_gid);
                VATTR_WANTED(&attr, va_data_size);
                error = vnode_getattr(file, &attr, context);
                if (!error && (!VATTR_IS_SUPPORTED(&attr, va_uid) || !VATTR_IS_SUPPORTED(&attr, va_gid) ||
                    !VATTR_IS_SUPPORTED(&attr, va_data_size) || attr.va_uid != 501 || attr.va_gid != 501 ||
                    attr.va_data_size == 0)) {
                    error = EIO;
                } else if (!error) {
                    verified_bytes = attr.va_data_size;
                }
            }
        } else {
            error = m2_verify_setup_preference(file, data_mount, preference->size, context);
            if (!error) {
                int residual = 0;
                error = vn_rdwr(UIO_READ, file, (caddr_t)scratch, (int)preference->size,
                    0, UIO_SYSSPACE, 0, vfs_context_ucred(context), &residual,
                    vfs_context_proc(context));
                if (!error && (residual || memcmp(scratch, preference->bytes, preference->size))) {
                    error = EIO;
                }
            }
        }
        int close_error = vnode_close(file, FREAD, context);
        if (error || close_error) {
            return error ? error : close_error;
        }
        printf("M2C_SETUP_PREF_PASS path=%s bytes=%llu uid=501 gid=501 preseeded=%u\\n",
            preference->path, (unsigned long long)verified_bytes, preseeded ? 1 : 0);
    }'''
    src = edit_once(src, old_pref_loop, new_pref_loop, 'pref loop')

    old_data_audit = ''' const char *proof="/private/var/.xzpios-m2-cow-proof";
 int error=m2_mount_data_native();'''
    new_data_audit = ''' const char *proof=m2_persist_enabled?"/private/var/.xzpios-m2-persist-proof":"/private/var/.xzpios-m2-cow-proof";
 int error=m2_mount_data_native();'''
    src = edit_once(src, old_data_audit, new_data_audit, 'proof path')

    old_open_proof = ''' error=vnode_open(proof,FREAD|FWRITE|O_CREAT|O_EXCL,0600,0,&vp,ctx);if(error)return error;'''
    new_open_proof = ''' const int proof_flags=m2_persist_enabled?(FREAD|FWRITE|O_CREAT|O_TRUNC):(FREAD|FWRITE|O_CREAT|O_EXCL);
 error=vnode_open(proof,proof_flags,0600,0,&vp,ctx);if(error)return error;'''
    src = edit_once(src, old_open_proof, new_open_proof, 'proof flags')

    src = edit_once(
        src,
        ' printf("M2C_DATA_FILE_PASS path=%s bytes=131072 sha256=%s reopened=1 physical_writes=0\\n",proof,hex);\n',
        ' if(m2_persist_enabled)printf("M2P_DATA_FILE_PASS path=%s bytes=131072 sha256=%s reopened=1 persistent=1\\n",proof,hex);\n'
        ' else printf("M2C_DATA_FILE_PASS path=%s bytes=131072 sha256=%s reopened=1 physical_writes=0\\n",proof,hex);\n',
        'M2P_DATA_FILE_PASS',
    )

    src = edit_once(
        src,
        '  if (setup_profile != 1) return EINVAL;\n'
        '  error = m2_prepare_initial_setup(mp, buffer, ctx);\n'
        '  printf("M2C_SETUP_PROFILE_END error=%d target=volatile-data\\n", error);\n',
        '  if (setup_profile != 1 && setup_profile != 2) return EINVAL;\n'
        '  error = m2_prepare_initial_setup(mp, buffer, ctx, setup_profile == 2);\n'
        '  printf("M2C_SETUP_PROFILE_END error=%d target=%s preseeded=%d\\n", error, '
        'm2_persist_enabled ? "persistent-data" : "volatile-data", setup_profile == 2);\n',
        'setup_profile dispatch',
    )

    src = edit_once(
        src,
        ' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);',
        ' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);\n'
        ' extern bool sony_smp_activity(unsigned *, unsigned *);\n'
        ' static bool reported_smp;\n'
        ' if(!reported_smp){\n'
        '  unsigned timers,ipis;\n'
        '  reported_smp=sony_smp_activity(&timers,&ipis);\n'
        '  if(reported_smp||sample.tick==1)printf("SONY_SMP_ACTIVITY timer_mask=%x ipi_mask=%x complete=%u\\n",timers,ipis,reported_smp);\n'
        ' }\n'
        ' extern void sony_emergency_note(unsigned, unsigned);\n'
        ' sony_emergency_note(1, sample.tick);',
        'm2_process_monitor SMP + emergency note',
    )
    return src


def patch_sony_m1_return(src: str) -> str:
    src = edit_once(
        src,
        'extern void redwood_ufs_quiesce(void);',
        'extern void redwood_ufs_quiesce(void);\nextern void sony_m2_persist_flush_for_return(void);',
        'm1_return decl',
    )
    src = edit_once(
        src,
        'static void xzpios_m1_timeout(__unused thread_call_param_t a, __unused thread_call_param_t b)\n{\n    const char *s = "\\nXZPIOS M1 TIMER EXPIRED\\n";\n    while (*s) xzpios_m1_log_putc(*s++);\n    xzpios_m1_return();\n}',
        'static void xzpios_m1_timeout(__unused thread_call_param_t a, __unused thread_call_param_t b)\n{\n    sony_m2_persist_flush_for_return();\n    const char *s = "\\nXZPIOS M1 TIMER EXPIRED\\n";\n    while (*s) xzpios_m1_log_putc(*s++);\n    xzpios_m1_return();\n}',
        'm1_timeout flush',
    )
    src = edit_once(
        src,
        '    sony_emergency_note(4, 0);\n    xzpios_m1_return();',
        '    sony_m2_persist_flush_for_return();\n    sony_emergency_note(4, 0);\n    xzpios_m1_return();',
        'sony_explicit_return flush',
    )
    return src


def patch_exports(src: str) -> str:
    old = '_sony_m2_image_open\n_sony_m2_image_read\n'
    new = (
        '_sony_m2_image_open\n'
        '_sony_m2_image_read\n'
        '_sony_m2_image_write\n'
        '_sony_m2_image_sync\n'
        '_sony_m2_image_bytes\n'
    )
    return edit_once(src, old, new, 'Private.arm64.exports')



def patch_sony_aks_lab_state_ro165(src: str) -> str:
    old = """    const DeviceTreeNode *chosen = nullptr;
    if (SecureDTFindNodeWithStringProperty("name", "chosen", &chosen) != kSuccess ||
        !sony_aks_lab_dt_flag(chosen, "ephemeral-storage") || !sony_aks_lab_dt_flag(chosen, "sony-lab-aks-state")) {
        return result;
    }"""
    new = """    const DeviceTreeNode *chosen = nullptr;
    bool allow_aks_state = false;
    int sony_m2_persist = 0;
    if (PE_parse_boot_argn("sony_m2_persist", &sony_m2_persist, sizeof(sony_m2_persist)) && sony_m2_persist == 1) {
        allow_aks_state = true;
    }
    if (SecureDTFindNodeWithStringProperty("name", "chosen", &chosen) != kSuccess ||
        !sony_aks_lab_dt_flag(chosen, "sony-lab-aks-state") ||
        (!allow_aks_state && !sony_aks_lab_dt_flag(chosen, "ephemeral-storage"))) {
        return result;
    }"""
    return edit_once(src, old, new, 'SonyAksLabState.inc ro165')


def patch_kern_descrip_ro165(src: str) -> str:
    src = edit_once(
        src,
        """#if CONFIG_MACF
#include <security/mac_framework.h>
#endif""",
        """#if CONFIG_MACF
#include <security/mac_framework.h>
#endif
#include <sys/content_protection.h>
#include <pexpert/pexpert.h>""",
        'kern_descrip.c includes',
    )
    src = edit_once(
        src,
        """\t\tif (!error) {
\t\t\tif (VATTR_IS_SUPPORTED(&va, va_dataprotect_class)) {
\t\t\t\t*retval = va.va_dataprotect_class;
\t\t\t} else {
\t\t\t\terror = ENOTSUP;
\t\t\t}
\t\t}

\t\tvnode_put(vp);
\t\tbreak;""",
        """\t\tif (!error) {
\t\t\tif (VATTR_IS_SUPPORTED(&va, va_dataprotect_class)) {
\t\t\t\t*retval = va.va_dataprotect_class;
\t\t\t} else {
\t\t\t\terror = ENOTSUP;
\t\t\t}
\t\t}
\t\tif ((error == ENOTSUP || error == EOPNOTSUPP) &&
\t\t    !(vfs_flags(vnode_mount(vp)) & MNT_CPROTECT)) {
\t\t\tint sony_m2_persist = 0;
\t\t\tif (PE_parse_boot_argn("sony_m2_persist", &sony_m2_persist, sizeof(sony_m2_persist)) &&
\t\t\t    sony_m2_persist == 1) {
\t\t\t\t*retval = PROTECTION_CLASS_D;
\t\t\t\terror = 0;
\t\t\t}
\t\t}

\t\tvnode_put(vp);
\t\tbreak;""",
        'kern_descrip.c F_GETPROTECTIONCLASS',
    )
    src = edit_once(
        src,
        """\t\tVATTR_INIT(&va);
\t\tVATTR_SET(&va, va_dataprotect_class, tmp);

\t\terror = VNOP_SETATTR(vp, &va, ctx);

\t\tvnode_put(vp);
\t\tbreak;""",
        """\t\tVATTR_INIT(&va);
\t\tVATTR_SET(&va, va_dataprotect_class, tmp);

\t\terror = VNOP_SETATTR(vp, &va, ctx);
\t\tif ((error == ENOTSUP || error == EOPNOTSUPP) &&
\t\t    !(vfs_flags(vnode_mount(vp)) & MNT_CPROTECT)) {
\t\t\tint sony_m2_persist = 0;
\t\t\tif (PE_parse_boot_argn("sony_m2_persist", &sony_m2_persist, sizeof(sony_m2_persist)) &&
\t\t\t    sony_m2_persist == 1) {
\t\t\t\tstatic int sony_dp_logged = 0;
\t\t\t\tif (!__atomic_exchange_n(&sony_dp_logged, 1, __ATOMIC_RELAXED)) {
\t\t\t\t\tprintf("SONY_DP_NONCPROTECT_F_SETPROTECTIONCLASS fallback=0 class=%u\\n", tmp);
\t\t\t\t}
\t\t\t\terror = 0;
\t\t\t}
\t\t}

\t\tvnode_put(vp);
\t\tbreak;""",
        'kern_descrip.c F_SETPROTECTIONCLASS',
    )
    return src

def main() -> int:
    m0_cnt_before, m0_sha_before = m0_tree_sha256()
    assert m0_cnt_before == EXPECTED_M0_FILES and m0_sha_before == EXPECTED_M0_SHA

    W_KERN.mkdir(parents=True, exist_ok=True)
    snap_dir = BASE_K / 'source-snapshot'
    assert snap_dir.is_dir()

    # Copy helper files from BASE_K (retaining SonyRetainedAksLog.h, SonyUsbBootLogFormat.h, SonyAksLabState.*)
    for fn in ('SonyRetainedAksLog.h', 'SonyUsbBootLogFormat.h', 'SonyAksLabState.h', 'SonyAksLabState.inc',
               'sony_usb_kernel_worker.py', 'test_retained_aks_log.c', 'test_sony_aks_lab_state.cpp'):
        shutil.copy2(BASE_K / fn, W_KERN / fn)
    (W_KERN / 'SonyAksLabState.inc').write_text(patch_sony_aks_lab_state_ro165((W_KERN / 'SonyAksLabState.inc').read_text()))

    # Collect every file we will temporarily overwrite in M0/kernel
    overlays: dict[Path, bytes] = {}
    for p in snap_dir.rglob('*'):
        if p.is_file():
            overlays[p.relative_to(snap_dir)] = p.read_bytes()

    overlays[Path('config/Private.arm64.exports')] = patch_exports((SRC / 'config/Private.arm64.exports').read_text()).encode()
    overlays[Path('bsd/dev/SonyUfsContract.h')] = SONY_UFS_CONTRACT_H.encode()
    overlays[Path('bsd/dev/SonyExtentRead.h')] = SONY_EXTENT_READ_H.encode()
    overlays[Path('bsd/dev/redwood_ufshc.h')] = patch_redwood_ufshc_h((SRC / 'bsd/dev/redwood_ufshc.h').read_text()).encode()
    overlays[Path('bsd/dev/redwood_ufshc.c')] = patch_redwood_ufshc_c((SRC / 'bsd/dev/redwood_ufshc.c').read_text()).encode()
    overlays[Path('bsd/dev/sony_m2_readprobe.c')] = patch_sony_m2_readprobe((SRC / 'bsd/dev/sony_m2_readprobe.c').read_text()).encode()
    overlays[Path('osfmk/arm64/sony_m1_return.c')] = patch_sony_m1_return(
        overlays[Path('osfmk/arm64/sony_m1_return.c')].decode()
    ).encode()
    overlays[Path('bsd/kern/kern_descrip.c')] = patch_kern_descrip_ro165((SRC / 'bsd/kern/kern_descrip.c').read_text()).encode()

    # Save exact snapshot of all modified files into W_KERN/source-snapshot
    w_snap = W_KERN / 'source-snapshot'
    if w_snap.exists():
        shutil.rmtree(w_snap)
    for rel, data in overlays.items():
        dst = w_snap / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)

    # Adapt sony_usb_kernel_worker.py: disable its regex verified_setup_profile since we already patched sony_m2_readprobe.c cleanly
    worker_py = W_KERN / 'sony_usb_kernel_worker.py'
    wtxt = worker_py.read_text()
    wtxt = edit_once(
        wtxt,
        '    if setup_original is not None:\n'
        '        assert not options.mux_stackshots\n'
        "        assert sha(setup_original) == '4b2ef719ebd6475d3488fdf2f08840088dd1468c99f35cd9443ab8486a5c6821'\n"
        '        configured_setup = verified_setup_profile(setup_original.decode())\n'
        '        configured_setup = edit(configured_setup, \' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);\', \' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);\\n extern bool sony_smp_activity(unsigned *, unsigned *);\\n static bool reported_smp;\\n if(!reported_smp){\\n  unsigned timers,ipis;\\n  reported_smp=sony_smp_activity(&timers,&ipis);\\n  if(reported_smp||sample.tick==1)printf("SONY_SMP_ACTIVITY timer_mask=%x ipi_mask=%x complete=%u\\\\n",timers,ipis,reported_smp);\\n }\')\n'
        '        configured_setup = edit(configured_setup, \' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);\', \' proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);\\n extern void sony_emergency_note(unsigned, unsigned);\\n sony_emergency_note(1, sample.tick);\')\n'
        '        process_monitor.write_text(configured_setup)\n'
        "        result['verify_preseeded_setup_sha256'] = sha(configured_setup.encode())\n",
        '    if setup_original is not None:\n'
        '        assert not options.mux_stackshots\n'
        '        assert b"M2P_RETURN_FLUSH" in setup_original\n'
        "        result['verify_preseeded_setup_sha256'] = sha(setup_original)\n",
        'worker setup hook',
    )
    wtxt = edit_once(
        wtxt,
        '    if setup_original is not None:\n'
        '        assert b\'M2C_SETUP_PROFILE_END error=%d target=volatile-data preseeded=%d\' in data\n',
        '    if setup_original is not None:\n'
        '        assert b\'M2C_SETUP_PROFILE_END error=%d target=%s preseeded=%d\' in data\n'
        '        assert b\'M2P_RETURN_FLUSH\' in data\n',
        'worker string assert',
    )
    worker_py.write_text(wtxt)

    originals = {rel: (SRC / rel).read_bytes() for rel in overlays}
    try:
        for rel, data in overlays.items():
            (SRC / rel).write_bytes(data)
        subprocess.run([sys.executable, '-Bu', str(worker_py)], check=True, timeout=1800)
    finally:
        for rel, orig in originals.items():
            (SRC / rel).write_bytes(orig)

    for rel, orig in originals.items():
        assert (SRC / rel).read_bytes() == orig, f'Failed to restore {rel}'

    m0_cnt_after, m0_sha_after = m0_tree_sha256()
    assert (m0_cnt_after, m0_sha_after) == (m0_cnt_before, m0_sha_before)

    mach_out = W_KERN / 'mach.development.sdm835.unstripped'
    assert mach_out.is_file()
    sys.path.insert(0, str(M2.parent / 'm1-20261029'))
    spec = importlib.util.spec_from_file_location('sony_xnu_toolchain', M0 / 'scripts/toolchain.py')
    tc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tc)
    env = dict(os.environ)
    env['LD_LIBRARY_PATH'] = '/opt/xzpios/tools/kext-compat-noble/root/usr/lib/x86_64-linux-gnu:' + env.get('LD_LIBRARY_PATH', '')
    nm_out = subprocess.check_output([str(tc.BIN / 'arm-apple-darwin11-nm'), '-j', '-U', str(mach_out)], env=env, text=True).splitlines()
    for sym in (
        '_sony_m2_image_open',
        '_sony_m2_image_read',
        '_sony_m2_image_write',
        '_sony_m2_image_sync',
        '_sony_m2_image_bytes',
        '_sony_m2_persist_flush_for_return',
        '_ufshc_write',
        '_ufshc_sync',
        '_ufshc_set_write_extents',
    ):
        assert sym in nm_out, f'Missing kernel symbol {sym}'

    rcpt = {
        'passed': True,
        'kernel_dir': str(W_KERN),
        'kernel_sha256': sha_bytes(mach_out.read_bytes()),
        'm0_tree_count': m0_cnt_after,
        'm0_tree_sha256': m0_sha_after,
        'production_source_restored': True,
        'verified_symbols': [
            '_sony_m2_image_open', '_sony_m2_image_read', '_sony_m2_image_write',
            '_sony_m2_image_sync', '_sony_m2_image_bytes', '_sony_m2_persist_flush_for_return',
        ],
    }
    (W_KERN / 'persist-kernel-receipt.json').write_text(json.dumps(rcpt, indent=2) + '\n')
    print(json.dumps(rcpt, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
