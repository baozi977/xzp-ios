/* Bounded Sony UFS content probe; no disk publication or write interface. */
#include <mach/mach_types.h>
#include <kern/startup.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <libkern/crypto/sha2.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/sysproto.h>
#include <sys/proc_internal.h>
#include <kern/task.h>
#include <mach/task_info.h>
#include <vm/vm_map_xnu.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
extern kern_return_t mach_vm_deallocate(vm_map_t, mach_vm_offset_ut, mach_vm_size_ut);
#include <sys/mount_internal.h>
#include <sys/vnode_internal.h>
#include <sys/uio.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <vm/memory_types.h>
#include <pexpert/pexpert.h>
#include "redwood_ufshc.h"
#include "SonyExtentRead.h"
#include "M2Expected.h"
SYSCTL_NODE(_kern, OID_AUTO, redwood, CTLFLAG_RD|CTLFLAG_LOCKED, 0, "Sony read-only diagnostics");
extern vm_offset_t ml_io_map_unmappable(vm_offset_t,vm_size_t,unsigned int);
extern void xzpios_m1_return(void);
extern void IOSleep(unsigned int);
static SONY_UFS_CONTEXT m2_layout;
static volatile SONY_UFS_CONTEXT *m2_shared;
#define M2_BUFFER_BYTES (256*1024)
static bool m2_persist_enabled;
static unsigned m2_persist_flushed;
static int m2_read(SU64 off,unsigned char *dst,SU64 bytes){return ufshc_read(0,off,dst,bytes);}
static int m2_write(SU64 off,const unsigned char *src,SU64 bytes){return ufshc_write(0,off,src,bytes);}
static int m2_full_hash(unsigned char *buffer){
 static const unsigned char expected[32]={0x24,0x8d,0x45,0xbc,0x34,0x64,0xa9,0x2f,0xff,0x79,0xfe,0x6e,0xfb,0x48,0xca,0x91,0x42,0xcb,0x4f,0x0b,0x84,0x29,0x06,0x46,0x3e,0x27,0x0f,0x7a,0x1c,0x90,0x0a,0x9e};
 SHA256_CTX context;unsigned char digest[32];uint64_t begin,now,ns,offset=0,next=512ULL*1024*1024;
 clock_get_uptime(&begin);SHA256_Init(&context);
 while(offset<m2_layout.File[1].Bytes){
  clock_get_uptime(&now);absolutetime_to_nanoseconds(now-begin,&ns);
  if(ns>100ULL*NSEC_PER_SEC){printf("M2B3_HASH_BUDGET bytes=%llu ns=%llu\n",offset,ns);return ETIMEDOUT;}
  uint64_t n=m2_layout.File[1].Bytes-offset;if(n>M2_BUFFER_BYTES)n=M2_BUFFER_BYTES;
  int error=SonyExtentRead(&m2_layout,1,offset,buffer,n,m2_read);if(error){printf("M2B3_HASH_READ_ERROR offset=%llu error=%d\n",offset,error);return error;}
  SHA256_Update(&context,buffer,n);offset+=n;
  if(offset>=next){printf("M2B3_HASH_PROGRESS bytes=%llu ns=%llu\n",offset,ns);next+=512ULL*1024*1024;}
 }
 SHA256_Final(digest,&context);clock_get_uptime(&now);absolutetime_to_nanoseconds(now-begin,&ns);
 printf("M2B3_HASH_RESULT bytes=%llu ns=%llu sha256=",offset,ns);for(unsigned i=0;i<32;i++)printf("%02x",digest[i]);printf("\n");
 if(memcmp(digest,expected,32))return EIO;
 printf("M2B3_FULL_SHA256_PASS bytes=%llu ns=%llu\n",offset,ns);return 0;
}
static int m2_acquire(void){
 uint64_t pa=0;int error=EINVAL;
 if(!PE_parse_boot_argn("sony_ufs_context",&pa,sizeof(pa)) || (pa&16383) || pa<0xa0200000 || pa>0xa3fc0000-16384)return error;
 vm_offset_t va=ml_io_map_unmappable(pa,16384,VM_WIMG_WCOMB);if(!va)return error;
 m2_shared=(volatile SONY_UFS_CONTEXT*)va;memcpy(&m2_layout,(const void*)va,sizeof(m2_layout));
 if(!SonyExtentValidate(&m2_layout) || m2_layout.Hc!=0x01da4000 || m2_layout.FileCount!=2 || m2_layout.ExtentCount!=m2_layout.File[1].Count+1 || m2_layout.File[0].First!=0 || m2_layout.File[0].Count!=1 || m2_layout.File[1].First!=1 ||
    (m2_layout.File[1].Bytes!=12654215168ULL && m2_layout.File[1].Bytes!=25769803776ULL) ||
    m2_layout.PartitionFirst!=270601 || m2_layout.PartitionBlocks!=13296370 ||
    m2_layout.DiskBlocks!=13566976 || m2_layout.Slots!=32 || m2_layout.UcdOffset!=1024 || m2_layout.UcdSize!=1152 ||
    m2_layout.OldRun!=1 || m2_layout.AreaSize!=65536 || (m2_layout.Area&16383) || m2_layout.Area<0xa0200000 ||
    m2_layout.Area>0xa3fc0000-65536 || (m2_layout.Area<pa+16384 && pa<m2_layout.Area+65536))return error;
 struct ufshc_loader offer={.hc_pa=m2_layout.Hc,.area_pa=m2_layout.Area,.area_size=m2_layout.AreaSize,
  .ucd_offset=m2_layout.UcdOffset,.ucd_size=m2_layout.UcdSize,.slots=m2_layout.Slots,.uefi_lo=m2_layout.OldLo,.uefi_hi=m2_layout.OldHi,
  .take_back=&m2_shared->TakeBack,.list_in=&m2_shared->ListIn,.switched_in=(uint32_t*)&m2_shared->SwitchIn,
  .switched_out=(uint32_t*)&m2_shared->SwitchOut,.cnr_at_switch=&m2_shared->Cnr};
 ufshc_set_luns(1);if(!ufshc_probe(&offer,false)){error=ENXIO;return error;}
 error=ufshc_switch_in(true);if(error)return error;
 return 0;
}
/* Same measured handoff and fixture proof as B3; only File[1] is published. */
static int m2_image_state;
int sony_m2_image_open(void);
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
 if(error){redwood_ufs_quiesce();__atomic_store_n(&m2_image_state,3,__ATOMIC_RELEASE);printf("M2B4_IMAGE_OPEN_FAILED error=%d\n",error);return error;}
 __atomic_store_n(&m2_image_state,2,__ATOMIC_RELEASE);
 printf("M2B4_IMAGE_OPEN_PASS bytes=%llu extents=%u physical_readonly=%u persistent=%u\n",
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
 printf("M2P_RETURN_FLUSH lookup=%d vfs_sync=%d ufs_sync=%d\n",lookup_err,sync_err,ufs_err);
}
static const struct {const char *path;uint64_t bytes;const char *sha;} m2_root_files[]={
 {"/sbin/launchd",560752,"856540621959abb7db19ca6125381a371ba6286acbb1435173beb99916786f17"},
 {"/usr/lib/dyld",988272,"bbde1aa845b5f01f325b9639078cd58a51fe7eb5fa8b6dd430debfbdb8a4eaf2"},
 {"/usr/libexec/backboardd",1260544,"4ec29d4bccb3192f2baf29f4de89e2844e92f1291813274fe39ef98479f1b606"},
 {"/System/Library/CoreServices/SpringBoard.app/SpringBoard",128144,"02a37a11e90611cce8feaa18e58b2a7ef05b8ac3dbd42e3f6c210fb33367e660"},
 {"/System/Library/CoreServices/SpringBoard.app/Info.plist",5539,"07517296fb5ce9a5ea3cd61a510aed9379c1e4cf0854c8136791f2f779994800"}
};
/* 22H374 APFS copies 324 bytes after the VFS device pointer.
 * Mode at +8: 0 is a root-container request; 1 is an ordinary device volume.
 * Put real arguments in the caller's address space so the normal mount/copyin
 * path and every native filesystem/credential check remain in effect.
 */
static int m2_mount_data_native(void){
 enum { allocation_bytes=16384, apfs_bytes=324, args_offset=512 };
 vm_map_t map=current_map();if(map==kernel_map)return EINVAL;
 mach_vm_offset_ut address=0x10000000ULL;
 mach_vm_size_ut length=allocation_bytes;
 vm_map_kernel_flags_t vmflags=VM_MAP_KERNEL_FLAGS_NONE;
 vm_map_kernel_flags_set_vmflags(&vmflags,VM_FLAGS_FIXED);
 kern_return_t kr=mach_vm_allocate_kernel(map,&address,length,vmflags);
 if(kr!=KERN_SUCCESS){printf("M2C_DATA_USER_ARGS_ALLOC kr=%d\n",kr);return ENOMEM;}
 user_addr_t ua=(user_addr_t)address;
 unsigned char blob[1024];bzero(blob,sizeof(blob));
 bool wide=vfs_context_is64bit(vfs_context_current());unsigned width=wide?8:4;
 int error=0;
 if(!wide&&ua>UINT32_MAX){error=EOVERFLOW;goto out;}
 memcpy(blob+256,"apfs",5);memcpy(blob+272,"/private/var",13);memcpy(blob+320,"/dev/disk1s2",13);
 uint64_t device=ua+320;memcpy(blob+args_offset,&device,width);
 uint16_t mode=1;memcpy(blob+args_offset+width+8,&mode,sizeof(mode));
 uint32_t owner=UINT32_MAX;memcpy(blob+args_offset+width+316,&owner,4);memcpy(blob+args_offset+width+320,&owner,4);
 error=copyout(blob,ua,sizeof(blob));
 if(!error){
  struct mount_args args;bzero(&args,sizeof(args));args.type=ua+256;args.path=ua+272;
  args.flags=MNT_NOSUID|MNT_NODEV;args.data=ua+args_offset;int retval=0;
  error=mount(current_proc(),&args,&retval);
 }
 printf("M2C_DATA_MOUNT method=native-mount mode=1 args_bytes=324 path=/private/var error=%d caller_bits=%u\n",error,wide?64:32);
out:
 kr=mach_vm_deallocate(map,address,length);
 if(kr!=KERN_SUCCESS){printf("M2C_DATA_USER_ARGS_FREE kr=%d\n",kr);if(!error)error=EIO;}
 return error;
}

struct m2_setup_preference { const char *path; const unsigned char *bytes; size_t size; };
static const unsigned char m2_setup_payload_0[] = {
    0x62, 0x70, 0x6c, 0x69, 0x73, 0x74, 0x30, 0x30, 0xd7, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x5f,
    0x10, 0x1d, 0x53, 0x68, 0x6f, 0x75, 0x6c, 0x64, 0x52, 0x75, 0x6e, 0x44,
    0x69, 0x61, 0x67, 0x6e, 0x6f, 0x73, 0x74, 0x69, 0x63, 0x73, 0x4d, 0x69,
    0x6e, 0x69, 0x42, 0x75, 0x64, 0x64, 0x79, 0x5f, 0x10, 0x16, 0x53, 0x68,
    0x6f, 0x75, 0x6c, 0x64, 0x52, 0x75, 0x6e, 0x48, 0x53, 0x41, 0x32, 0x4d,
    0x69, 0x6e, 0x69, 0x42, 0x75, 0x64, 0x64, 0x79, 0x5f, 0x10, 0x1e, 0x53,
    0x68, 0x6f, 0x75, 0x6c, 0x64, 0x52, 0x75, 0x6e, 0x4b, 0x65, 0x79, 0x63,
    0x68, 0x61, 0x69, 0x6e, 0x53, 0x79, 0x6e, 0x63, 0x4d, 0x69, 0x6e, 0x69,
    0x42, 0x75, 0x64, 0x64, 0x79, 0x5f, 0x10, 0x16, 0x53, 0x68, 0x6f, 0x75,
    0x6c, 0x64, 0x52, 0x75, 0x6e, 0x4d, 0x65, 0x73, 0x61, 0x4d, 0x69, 0x6e,
    0x69, 0x42, 0x75, 0x64, 0x64, 0x79, 0x5f, 0x10, 0x19, 0x53, 0x68, 0x6f,
    0x75, 0x6c, 0x64, 0x52, 0x75, 0x6e, 0x50, 0x61, 0x79, 0x6d, 0x65, 0x6e,
    0x74, 0x4d, 0x69, 0x6e, 0x69, 0x42, 0x75, 0x64, 0x64, 0x79, 0x5f, 0x10,
    0x1a, 0x53, 0x68, 0x6f, 0x75, 0x6c, 0x64, 0x52, 0x75, 0x6e, 0x53, 0x74,
    0x61, 0x6e, 0x64, 0x61, 0x72, 0x64, 0x4d, 0x69, 0x6e, 0x69, 0x42, 0x75,
    0x64, 0x64, 0x79, 0x5f, 0x10, 0x11, 0x53, 0x69, 0x6c, 0x65, 0x6e, 0x74,
    0x49, 0x43, 0x44, 0x50, 0x55, 0x70, 0x67, 0x72, 0x61, 0x64, 0x65, 0x08,
    0x08, 0x17, 0x37, 0x50, 0x71, 0x8a, 0xa6, 0xc3, 0xd7, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xd8,
};
static const unsigned char m2_setup_payload_1[] = {
    0x62, 0x70, 0x6c, 0x69, 0x73, 0x74, 0x30, 0x30, 0xd4, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x05, 0x06, 0x07, 0x59, 0x53, 0x65, 0x74, 0x75, 0x70, 0x44,
    0x6f, 0x6e, 0x65, 0x5f, 0x10, 0x15, 0x53, 0x65, 0x74, 0x75, 0x70, 0x46,
    0x69, 0x6e, 0x69, 0x73, 0x68, 0x65, 0x64, 0x41, 0x6c, 0x6c, 0x53, 0x74,
    0x65, 0x70, 0x73, 0x5c, 0x53, 0x65, 0x74, 0x75, 0x70, 0x56, 0x65, 0x72,
    0x73, 0x69, 0x6f, 0x6e, 0x5f, 0x10, 0x13, 0x64, 0x61, 0x65, 0x6d, 0x6f,
    0x6e, 0x69, 0x7a, 0x65, 0x4e, 0x65, 0x65, 0x64, 0x73, 0x54, 0x6f, 0x52,
    0x75, 0x6e, 0x09, 0x10, 0x0b, 0x08, 0x08, 0x11, 0x1b, 0x33, 0x40, 0x56,
    0x57, 0x59, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5a,
};
static const struct m2_setup_preference m2_setup_preferences[] = {
    {"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist", m2_setup_payload_0, sizeof(m2_setup_payload_0)},
    {"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist", m2_setup_payload_1, sizeof(m2_setup_payload_1)},
};

/* Development Setup preferences on the verified, volatile APFS Data mount. */
static int
m2_verify_setup_preference(vnode_t file, mount_t data_mount, size_t expected_size,
    vfs_context_t context)
{
    if (!vnode_isreg(file) || vnode_mount(file) != data_mount) {
        return EINVAL;
    }
    struct vnode_attr attr;
    VATTR_INIT(&attr);
    VATTR_WANTED(&attr, va_uid);
    VATTR_WANTED(&attr, va_gid);
    VATTR_WANTED(&attr, va_mode);
    VATTR_WANTED(&attr, va_data_size);
    int error = vnode_getattr(file, &attr, context);
    if (error) {
        return error;
    }
    if (!VATTR_IS_SUPPORTED(&attr, va_uid) || !VATTR_IS_SUPPORTED(&attr, va_gid) ||
        !VATTR_IS_SUPPORTED(&attr, va_mode) || !VATTR_IS_SUPPORTED(&attr, va_data_size) ||
        attr.va_uid != 501 || attr.va_gid != 501 || (attr.va_mode & 07777) != 0600 ||
        attr.va_data_size != expected_size) {
        return EIO;
    }
    return 0;
}

static int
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
    }

    const char *directory_path = "/private/var/mobile/Library/Preferences";
    vnode_t directory = NULLVP;
    int error = vnode_lookup(directory_path, 0, &directory, context);
    if (error) {
        return error;
    }
    bool valid_directory = vnode_isdir(directory) && vnode_mount(directory) == data_mount;
    vnode_put(directory);
    if (!valid_directory) {
        return EINVAL;
    }

    if (!preseeded) {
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
        printf("M2C_SETUP_PREF_PASS path=%s bytes=%llu uid=501 gid=501 preseeded=%u\n",
            preference->path, (unsigned long long)verified_bytes, preseeded ? 1 : 0);
    }
    return 0;
}

static int m2_audit_data(unsigned char *buffer){
 vfs_context_t ctx=vfs_context_kernel();vnode_t directory=NULLVP,vp=NULLVP;
 extern vnode_t rootvnode;
 const char *proof=m2_persist_enabled?"/private/var/.xzpios-m2-persist-proof":"/private/var/.xzpios-m2-cow-proof";
 int error=m2_mount_data_native();
 if(error)return error;
 error=vnode_lookup("/private/var",0,&directory,ctx);if(error)return error;
 mount_t mp=vnode_mount(directory);struct vfs_attr attr;bzero(&attr,sizeof(attr));VFSATTR_INIT(&attr);VFSATTR_WANTED(&attr,f_uuid);
 error=vfs_getattr(mp,&attr,ctx);
 const unsigned char expected[16]={0xaa,0xc7,0x1d,0xb8,0x89,0x62,0x45,0x66,0x91,0xb5,0x8e,0x1f,0x18,0x99,0x00,0xa3};
 char uuidhex[33];for(unsigned i=0;i<16;i++){uuidhex[i*2]="0123456789abcdef"[attr.f_uuid[i]>>4];uuidhex[i*2+1]="0123456789abcdef"[attr.f_uuid[i]&15];}uuidhex[32]=0;
 printf("M2C_DATA_ID fs=%s readonly=%u uuid=%s getattr_error=%d uuid_supported=%u\n",vfs_statfs(mp)->f_fstypename,(vfs_flags(mp)&MNT_RDONLY)!=0,uuidhex,error,VFSATTR_IS_SUPPORTED(&attr,f_uuid)!=0);
 if(!error&&(!VFSATTR_IS_SUPPORTED(&attr,f_uuid)||memcmp(attr.f_uuid,expected,16)||strcmp(vfs_statfs(mp)->f_fstypename,"apfs")||(vfs_flags(mp)&MNT_RDONLY)))error=EINVAL;
 vnode_put(directory);if(error)return error;
 error=vnode_open("/.xzpios-m2-ro-proof",FWRITE|O_CREAT|O_EXCL,0600,0,&vp,ctx);
 printf("M2C_SYSTEM_WRITE_REJECT error=%d expected=%d\n",error,EROFS);
 if(!error){vnode_close(vp,FWRITE,ctx);return EIO;}
 if(error!=EROFS)return error;
 const int proof_flags=m2_persist_enabled?(FREAD|FWRITE|O_CREAT|O_TRUNC):(FREAD|FWRITE|O_CREAT|O_EXCL);
 error=vnode_open(proof,proof_flags,0600,0,&vp,ctx);if(error)return error;
 for(uint64_t off=0;off<131072&&!error;off+=65536){
  for(unsigned j=0;j<65536;j++)buffer[j]=(unsigned char)(((off+j)*17)^((off+j)>>8)^0xa7);
  int residual=0;error=vn_rdwr(UIO_WRITE,vp,(caddr_t)buffer,65536,(off_t)off,UIO_SYSSPACE,IO_SYNC,vfs_context_ucred(ctx),&residual,vfs_context_proc(ctx));
  if(!error&&residual)error=EIO;
 }
 int close_error=vnode_close(vp,FREAD|FWRITE,ctx);vp=NULLVP;
 if(error)return error;if(close_error)return close_error;
 error=vnode_open(proof,FREAD,0,0,&vp,ctx);if(error)return error;
 SHA256_CTX sha;SHA256_Init(&sha);
 for(uint64_t off=0;off<131072&&!error;off+=65536){
  int residual=0;error=vn_rdwr(UIO_READ,vp,(caddr_t)buffer,65536,(off_t)off,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&residual,vfs_context_proc(ctx));
  if(!error&&residual)error=EIO;
  if(!error){for(unsigned j=0;j<65536;j++)if(buffer[j]!=(unsigned char)(((off+j)*17)^((off+j)>>8)^0xa7)){error=EIO;break;}}
  if(!error)SHA256_Update(&sha,buffer,65536);
 }
 close_error=vnode_close(vp,FREAD,ctx);if(error)return error;if(close_error)return close_error;
 unsigned char digest[32];char hex[65];SHA256_Final(digest,&sha);
 for(unsigned i=0;i<32;i++){hex[i*2]="0123456789abcdef"[digest[i]>>4];hex[i*2+1]="0123456789abcdef"[digest[i]&15];}hex[64]=0;
 if(m2_persist_enabled)printf("M2P_DATA_FILE_PASS path=%s bytes=131072 sha256=%s reopened=1 persistent=1\n",proof,hex);
 else printf("M2C_DATA_FILE_PASS path=%s bytes=131072 sha256=%s reopened=1 physical_writes=0\n",proof,hex);
 uint32_t setup_profile = 0;
 if (PE_parse_boot_argn("sony_m2_initial_setup", &setup_profile, sizeof(setup_profile))) {
  if (setup_profile != 1 && setup_profile != 2) return EINVAL;
  error = m2_prepare_initial_setup(mp, buffer, ctx, setup_profile == 2);
  printf("M2C_SETUP_PROFILE_END error=%d target=%s preseeded=%d\n", error, m2_persist_enabled ? "persistent-data" : "volatile-data", setup_profile == 2);
  if (error) return error;
 }
 return 0;
}

/* Check the actual cache mount before attempting any original Apple process. */
static int m2_audit_cryptex(void){
 const char *path="/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64";
 vfs_context_t ctx=vfs_context_kernel();vnode_t vp=NULLVP,anchor=NULLVP,preboot=NULLVP;
 int error=vnode_lookup("/private/preboot",0,&preboot,ctx);if(error)return error;
 struct vfs_attr attr;bzero(&attr,sizeof(attr));VFSATTR_INIT(&attr);VFSATTR_WANTED(&attr,f_uuid);
 error=vfs_getattr(vnode_mount(preboot),&attr,ctx);
 const unsigned char preboot_uuid[16]={0x64,0xa5,0x92,0xd2,0x10,0x52,0x5c,0x05,0x98,0x14,0xd5,0x09,0xd2,0x37,0x03,0xd2};
 if(!error&&(!VFSATTR_IS_SUPPORTED(&attr,f_uuid)||memcmp(attr.f_uuid,preboot_uuid,16)))error=EINVAL;
 vnode_put(preboot);if(error)return error;
 error=vnode_lookup("/private/preboot/Cryptexes",0,&anchor,ctx);if(error)return error;
 mount_t mp=vnode_mount(anchor);bzero(&attr,sizeof(attr));VFSATTR_INIT(&attr);VFSATTR_WANTED(&attr,f_uuid);
 error=vfs_getattr(mp,&attr,ctx);
 const unsigned char cryptex_uuid[16]={0x4a,0x77,0xba,0x00,0x28,0x26,0x44,0xc4,0xb8,0x83,0x1f,0xa9,0x2a,0xc3,0x68,0x80};
 if(!error&&(!VFSATTR_IS_SUPPORTED(&attr,f_uuid)||memcmp(attr.f_uuid,cryptex_uuid,16)||strcmp(vfs_statfs(mp)->f_fstypename,"apfs")||!(vfs_flags(mp)&MNT_RDONLY)))error=EINVAL;
 if(error){vnode_put(anchor);return error;}
 error=vnode_open(path,FREAD,0,0,&vp,ctx);if(error){vnode_put(anchor);return error;}
 bool same=vnode_mount(vp)==mp;
 unsigned char header[16]={0};int remaining=16;
 error=vn_rdwr(UIO_READ,vp,(caddr_t)header,16,0,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&remaining,vfs_context_proc(ctx));
 int closed=vnode_close(vp,FREAD,ctx);vnode_put(anchor);
 if(!error&&closed)error=closed;
 static const unsigned char expected[16]={0x64,0x79,0x6c,0x64,0x5f,0x76,0x31,0x20,0x20,0x20,0x61,0x72,0x6d,0x36,0x34,0};
 if(!error&&(!same||remaining||memcmp(header,expected,16)))error=EIO;
 printf("M2C_CRYPTEX_CACHE_AUDIT error=%d bytes=%d readonly=1 mount_matches=%u uuid=4A77BA00-2826-44C4-B883-1FA92AC36880\n",error,16-remaining,same);
 return error;
}

/* Read-only, bounded snapshots from the volatile project Data volume. */
#include <kern/debug.h>
extern void xzpios_m1_log_putc(char c);
static void m2_resident_record(const char *data,unsigned length){
 uint64_t daif=__builtin_arm_rsr64("DAIF");
 __asm__ volatile("msr daifset,#15\nisb":::"memory");
 for(unsigned i=0;i<length;i++)xzpios_m1_log_putc(data[i]);
 __builtin_arm_wsr64("DAIF",daif);__asm__ volatile("isb":::"memory");
}
static void m2_dependency_file(const char *path,unsigned tick){
 vfs_context_t ctx=vfs_context_kernel();vnode_t vp=NULLVP;
 static unsigned char bytes[2048];static char hex[4097];
 int error=vnode_open(path,FREAD|O_NOFOLLOW,0,0,&vp,ctx),residual=0,got=0;
 uint64_t size=0,offset=0;uint32_t uid=0,gid=0,mode=0,hash=2166136261u;
 if(!error){
  struct vnode_attr attr;VATTR_INIT(&attr);VATTR_WANTED(&attr,va_data_size);VATTR_WANTED(&attr,va_uid);VATTR_WANTED(&attr,va_gid);VATTR_WANTED(&attr,va_mode);
  error=vnode_getattr(vp,&attr,ctx);
  if(!error && (!VATTR_IS_SUPPORTED(&attr,va_data_size)||attr.va_data_size>1073741824ULL))error=EFBIG;
  if(!error){
   size=attr.va_data_size;uid=attr.va_uid;gid=attr.va_gid;mode=attr.va_mode;
   offset=size>sizeof(bytes)?size-sizeof(bytes):0;
   unsigned count=(unsigned)(size-offset);residual=(int)count;
   error=vn_rdwr(UIO_READ,vp,(caddr_t)bytes,(int)count,(off_t)offset,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&residual,vfs_context_proc(ctx));
   if(!error)got=(int)count-residual;
  }
  int closed=vnode_close(vp,FREAD,ctx);if(!error&&closed)error=closed;
 }
 for(int i=0;i<got;i++){unsigned c=bytes[i];hash=(hash^c)*16777619u;hex[2*i]="0123456789abcdef"[c>>4];hex[2*i+1]="0123456789abcdef"[c&15];}hex[2*got]=0;
 /* Kernel printf truncates formatted lines at 255 bytes. Append this whole
  * snapshot to the existing resident channel, without console I/O. */
 char header[320];
 int n=snprintf(header,sizeof(header),"M2C_DEPENDENCY_FILE tick=%u path=%s error=%d size=%llu offset=%llu bytes=%d uid=%u gid=%u mode=%o fnv32=%x hex=",tick,path,error,size,offset,got,uid,gid,mode,hash);
 if(n>0 && (unsigned)n<sizeof(header)){
  uint64_t daif=__builtin_arm_rsr64("DAIF");
  __asm__ volatile("msr daifset,#15\nisb":::"memory");
  for(int i=0;i<n;i++)xzpios_m1_log_putc(header[i]);
  for(int i=0;i<2*got;i++)xzpios_m1_log_putc(hex[i]);
  xzpios_m1_log_putc('\n');
  __builtin_arm_wsr64("DAIF",daif);__asm__ volatile("isb":::"memory");
 }
}
static void m2_dependency_files(unsigned tick){
 m2_dependency_file("/private/var/keybags/persona.kb",tick);
 m2_dependency_file("/private/var/logs/usermanagerd.log.0",tick);
 m2_dependency_file("/private/var/logs/containermanagerd.log.0",tick);
 m2_dependency_file("/private/var/logs/lsd.log.0",tick);
 m2_dependency_file("/private/var/mobile/Library/Preferences/com.apple.migration.plist",tick);
 m2_dependency_file("/private/var/root/Library/Preferences/com.apple.migration.plist",tick);
 m2_dependency_file("/private/var/datamigrator/migrate",tick);
}

/* XNU's documented kernel-consumer interface; no task-port or MAC change. */
static unsigned m2_native_stackshot_bounded(pid_t pid,unsigned tick,unsigned maximum){
 enum {capacity=256*1024,chunk=96};
 static unsigned sequence;unsigned id=++sequence,bytes=0;
 vm_offset_t buffer=0;char line[256];
 uint64_t flags=STACKSHOT_KCDATA_FORMAT|STACKSHOT_SAVE_LOADINFO|STACKSHOT_THREAD_WAITINFO|STACKSHOT_NO_IO_STATS|STACKSHOT_TRYLOCK|STACKSHOT_DISABLE_LATENCY_INFO|STACKSHOT_ENABLE_BT_FAULTING;
 int n=snprintf(line,sizeof(line),"M2C_STACKSHOT_BEGIN id=%u pid=%d tick=%u capacity=%u flags=%llx\n",id,pid,tick,capacity,flags);
 if(n>0&&(unsigned)n<sizeof(line))m2_resident_record(line,(unsigned)n);
 kern_return_t kr=kmem_alloc(kernel_map,&buffer,capacity,KMA_ZERO|KMA_DATA,VM_KERN_MEMORY_DIAG);
 if(kr==KERN_SUCCESS)kr=stack_snapshot_from_kernel(pid,(void *)buffer,capacity,flags,0,0,&bytes);
 if(kr==KERN_SUCCESS && (!bytes||bytes>capacity))kr=KERN_FAILURE;
 if(kr==KERN_SUCCESS && bytes>maximum){printf("M2C_STACKSHOT_EXPORT_LIMIT id=%u pid=%d bytes=%u maximum=%u\n",id,pid,bytes,maximum);kr=KERN_RESOURCE_SHORTAGE;bytes=0;}
 uint32_t hash=2166136261u;
 if(kr==KERN_SUCCESS){
  static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const unsigned char *data=(const unsigned char *)buffer;
  for(unsigned i=0;i<bytes;i++)hash=(hash^data[i])*16777619u;
  for(unsigned off=0;off<bytes;off+=chunk){
   unsigned count=bytes-off<chunk?bytes-off:chunk;
   n=snprintf(line,sizeof(line),"M2C_STACKSHOT_DATA id=%u offset=%u bytes=%u b64=",id,off,count);
   if(n<=0||(unsigned)n+4*((count+2)/3)+1>=sizeof(line)){kr=KERN_FAILURE;break;}
   for(unsigned i=0;i<count;i+=3){
    unsigned word=(unsigned)data[off+i]<<16;
    if(i+1<count)word|=(unsigned)data[off+i+1]<<8;
    if(i+2<count)word|=data[off+i+2];
    line[n++]=alphabet[(word>>18)&63];line[n++]=alphabet[(word>>12)&63];
    line[n++]=i+1<count?alphabet[(word>>6)&63]:'=';
    line[n++]=i+2<count?alphabet[word&63]:'=';
   }
   line[n++]='\n';m2_resident_record(line,(unsigned)n);
  }
 }
 n=snprintf(line,sizeof(line),"M2C_STACKSHOT_END id=%u pid=%d error=%d bytes=%u fnv32=%x\n",id,pid,kr,bytes,hash);
 if(n>0&&(unsigned)n<sizeof(line))m2_resident_record(line,(unsigned)n);
 if(buffer)kmem_free(kernel_map,buffer,capacity);
 return kr==KERN_SUCCESS?bytes:0;
}
static void m2_native_stackshot(pid_t pid,unsigned tick){(void)m2_native_stackshot_bounded(pid,tick,256*1024);}


/* Read-only native thread-to-process inventory. Never wait for a task lock. */
extern kern_return_t sony_m2_thread_ids(task_t,uint64_t *,unsigned,unsigned *);
struct m2_owner_context { unsigned tick,rows,skipped_tasks,overflow; };
static int m2_thread_owner_one(proc_t p,void *argument){
 struct m2_owner_context *ctx=argument;
 if(ctx->rows>=4096){++ctx->overflow;return PROC_RETURNED;}
 task_t task=proc_task(p);if(task==TASK_NULL)return PROC_RETURNED;
 uint64_t tids[128];unsigned thread_total=0;
 if(sony_m2_thread_ids(task,tids,128,&thread_total)!=KERN_SUCCESS){++ctx->skipped_tasks;return PROC_RETURNED;}
 unsigned count=thread_total<128?thread_total:128;
 if(thread_total>count)ctx->overflow+=thread_total-count;
 pid_t pid=proc_pid(p);const char *name=proc_best_name(p);char line[192];
 for(unsigned i=0;i<count;i++){
  if(ctx->rows>=4096){ctx->overflow+=count-i;break;}
  int bytes=snprintf(line,sizeof(line),"M2C_THREAD_OWNER tick=%u pid=%d name=%.64s tid=%llu\n",ctx->tick,pid,name,tids[i]);
  if(bytes<=0||(unsigned)bytes>=sizeof(line)){++ctx->overflow;continue;}
  m2_resident_record(line,(unsigned)bytes);
  ++ctx->rows;
 }
 return PROC_RETURNED;
}
static void m2_thread_owner_list(unsigned tick){
 struct m2_owner_context ctx={.tick=tick};uint64_t now,start,end;char line[192];int bytes;
 clock_get_uptime(&now);absolutetime_to_nanoseconds(now,&start);
 bytes=snprintf(line,sizeof(line),"M2C_THREAD_OWNER_BEGIN tick=%u max_rows=4096 max_threads_per_task=128 uptime_ns=%llu\n",tick,start);
 if(bytes<=0||(unsigned)bytes>=sizeof(line))return;
 m2_resident_record(line,(unsigned)bytes);
 proc_iterate(PROC_ALLPROCLIST,m2_thread_owner_one,&ctx,NULL,NULL);
 clock_get_uptime(&now);absolutetime_to_nanoseconds(now,&end);
 bytes=snprintf(line,sizeof(line),"M2C_THREAD_OWNER_END tick=%u rows=%u skipped_tasks=%u overflow=%u uptime_ns=%llu\n",tick,ctx.rows,ctx.skipped_tasks,ctx.overflow,end);
 if(bytes>0&&(unsigned)bytes<sizeof(line))m2_resident_record(line,(unsigned)bytes);
}

static thread_call_t m2_process_call;
static unsigned m2_process_tick;
struct m2_process_sample {unsigned tick,total,selected;pid_t stack_targets[9];pid_t support_targets[16];unsigned support_count,support_overflow;pid_t commcenter,keybag;};
static int m2_process_one(proc_t p,void *argument){
 struct m2_process_sample *sample=argument;sample->total++;
 const char *name=proc_best_name(p);pid_t pid=proc_pid(p);
 if(!strcmp(name,"CommCenter"))sample->commcenter=pid;
 if(!strcmp(name,"keybagd"))sample->keybag=pid;
 if(!strcmp(name,"lsd"))sample->stack_targets[0]=pid;else if(!strcmp(name,"containermanagerd"))sample->stack_targets[1]=pid;else if(!strcmp(name,"usermanagerd"))sample->stack_targets[2]=pid;else if(!strcmp(name,"backboardd"))sample->stack_targets[3]=pid;else if(!strcmp(name,"SpringBoard"))sample->stack_targets[4]=pid;else if(strnstr(name,"datamigrator",64)&&!strnstr(name,"helper",64))sample->stack_targets[5]=pid;else if(!strcmp(name,"PreBoard"))sample->stack_targets[6]=pid;else if(!strcmp(name,"chronod"))sample->stack_targets[7]=pid;else if(!strcmp(name,"splashboardd"))sample->stack_targets[8]=pid;
 if(pid==1||!strcmp(name,"lsd")||!strcmp(name,"cfprefsd")||!strncmp(name,"containermanager",15)||!strcmp(name,"usermanagerd")||!strcmp(name,"dasd")||!strcmp(name,"runningboardd")||!strcmp(name,"biomed")){if(sample->support_count<16)sample->support_targets[sample->support_count++]=pid;else ++sample->support_overflow;}
 if(pid!=1&&strcmp(name,"backboardd")&&strcmp(name,"SpringBoard")&&strcmp(name,"runningboardd")&&strcmp(name,"securityd")&&strcmp(name,"watchdogd")&&strcmp(name,"lsd")&&strcmp(name,"usermanagerd")&&strncmp(name,"containermanager",15)&&!strnstr(name,"datamigrator",64)&&strcmp(name,"PreBoard")&&strcmp(name,"chronod")&&strcmp(name,"splashboardd")&&strcmp(name,"cfprefsd")&&strcmp(name,"dasd")&&strcmp(name,"biomed")&&strcmp(name,"CommCenter")&&strcmp(name,"keybagd"))return PROC_RETURNED;
 task_t task=proc_task(p);task_thread_times_info_data_t info;bzero(&info,sizeof(info));mach_msg_type_number_t count=TASK_THREAD_TIMES_INFO_COUNT;
 kern_return_t kr=task_info(task,TASK_THREAD_TIMES_INFO,(task_info_t)&info,&count);
 uint64_t user=(uint64_t)info.user_time.seconds*1000000ULL+info.user_time.microseconds;
 uint64_t system=(uint64_t)info.system_time.seconds*1000000ULL+info.system_time.microseconds;
 printf("M2C_PROCESS tick=%u pid=%d name=%s csflags=%llx user_us=%llu system_us=%llu time_kr=%d footprint=%llu\n",sample->tick,pid,name,(uint64_t)proc_getcsflags(p),user,system,kr,get_task_phys_footprint(task));
 sample->selected++;return PROC_RETURNED;
}
/* Bounded pre/post-hang evidence; complete snapshots only, with explicit
 * missing/oversized results. No process restart or watchdog policy change. */
static void m2_service_stackshot(pid_t pid,unsigned tick,unsigned *remaining){
 if(!*remaining){printf("M2C_SERVICE_SNAPSHOT_SKIPPED pid=%d cause=export-budget\n",pid);return;}
 unsigned limit=*remaining<65536?*remaining:65536;
 unsigned bytes=m2_native_stackshot_bounded(pid,tick,limit);
 if(bytes<=*remaining)*remaining-=bytes;
}
static void m2_late_service_snapshots(const struct m2_process_sample *sample,uint64_t ns){
 static unsigned captured,remaining=512*1024;uint32_t enabled=0;
 if(!PE_parse_boot_argn("sony_m2_late_services",&enabled,sizeof(enabled))||enabled!=1)return;
 const unsigned seconds[]={600,900,1000,1080,1300,1460};
 for(unsigned i=0;i<sizeof(seconds)/sizeof(seconds[0]);++i){
  if((captured&(1u<<i))||ns<(uint64_t)seconds[i]*NSEC_PER_SEC)continue;
  captured|=1u<<i;
  printf("M2C_LATE_SERVICE_SCOPE tick=%u uptime_ns=%llu threshold=%u commcenter=%d keybag=%d export_remaining=%u\n",sample->tick,ns,seconds[i],sample->commcenter,sample->keybag,remaining);
  if(sample->commcenter>0)m2_service_stackshot(sample->commcenter,sample->tick,&remaining);
  else printf("M2C_LATE_SERVICE_MISSING name=CommCenter threshold=%u\n",seconds[i]);
  if(seconds[i]==900||seconds[i]==1460){
   if(sample->keybag>0)m2_service_stackshot(sample->keybag,sample->tick,&remaining);
   else printf("M2C_LATE_SERVICE_MISSING name=keybagd threshold=%u\n",seconds[i]);
  }
  if(seconds[i]==1080||seconds[i]==1460)
   for(unsigned target=3;target<=4;++target)if(sample->stack_targets[target]>0)m2_service_stackshot(sample->stack_targets[target],sample->tick,&remaining);
 }
}
static void m2_process_monitor(__unused thread_call_param_t a,__unused thread_call_param_t b){
 struct m2_process_sample sample={.tick=++m2_process_tick};
 proc_iterate(PROC_ALLPROCLIST,m2_process_one,&sample,NULL,NULL);
 extern bool sony_smp_activity(unsigned *, unsigned *);
 static bool reported_smp;
 if(!reported_smp){
  unsigned timers,ipis;
  reported_smp=sony_smp_activity(&timers,&ipis);
  if(reported_smp||sample.tick==1)printf("SONY_SMP_ACTIVITY timer_mask=%x ipi_mask=%x complete=%u\n",timers,ipis,reported_smp);
 }
 extern void sony_emergency_note(unsigned, unsigned);
 sony_emergency_note(1, sample.tick);
 uint32_t ownerMode=0;PE_parse_boot_argn("sony_m2_backend_snapshots",&ownerMode,sizeof(ownerMode));if(ownerMode>1&&(sample.tick==48||sample.tick==72))m2_thread_owner_list(sample.tick);
 uint32_t coreEarly=0;PE_parse_boot_argn("sony_m2_early_core_snapshots",&coreEarly,sizeof(coreEarly));
 if(sample.tick==16||sample.tick==64||sample.tick==112||sample.tick==160||(coreEarly&&sample.tick==72)||(coreEarly>1&&sample.tick==48))for(unsigned i=0;i<9;i++)if(((i==0&&sample.tick!=72)||(i>=3&&(coreEarly?(sample.tick==64||sample.tick==72||(coreEarly>1&&sample.tick==48)):sample.tick>=112)))&&sample.stack_targets[i]>0)m2_native_stackshot(sample.stack_targets[i],sample.tick);
 uint32_t backends=0;PE_parse_boot_argn("sony_m2_backend_snapshots",&backends,sizeof(backends));
 if(backends&&(sample.tick==72||(backends>1&&sample.tick==48))){printf("M2C_BACKEND_SNAPSHOT_SCOPE tick=%u count=%u overflow=%u\n",sample.tick,sample.support_count,sample.support_overflow);for(unsigned i=0;i<sample.support_count;i++)m2_native_stackshot(sample.support_targets[i],sample.tick);}
 if(sample.tick==3||sample.tick==8||sample.tick==16||sample.tick==32||sample.tick==48||sample.tick==112||sample.tick==160)m2_dependency_files(sample.tick);
 uint64_t now,ns;clock_get_uptime(&now);absolutetime_to_nanoseconds(now,&ns);
 m2_late_service_snapshots(&sample,ns);
 printf("M2C_PROCESS_SAMPLE tick=%u uptime_ns=%llu total=%u selected=%u\n",sample.tick,ns,sample.total,sample.selected);
 uint32_t observed_window=90;PE_parse_boot_argn("loader_return_after",&observed_window,sizeof(observed_window));if(observed_window<65||observed_window>1800)observed_window=90;
 if(sample.tick<360 && ns<(uint64_t)observed_window*NSEC_PER_SEC){uint64_t deadline;clock_interval_to_deadline(5,NSEC_PER_SEC,&deadline);thread_call_enter_delayed(m2_process_call,deadline);}
}
static void m2_process_monitor_start(void){
 m2_process_call=thread_call_allocate(m2_process_monitor,NULL);
 if(!m2_process_call)panic("M2C process monitor allocation failed");
 uint64_t deadline;clock_interval_to_deadline(2,NSEC_PER_SEC,&deadline);thread_call_enter_delayed(m2_process_call,deadline);
}

void sony_m2_audit_root(void){
 extern vnode_t rootvnode;
 mount_t mp=vnode_mount(rootvnode);uint64_t flags=vfs_flags(mp);int error=0;unsigned passed=0;
 const char *name=vfs_statfs(mp)->f_fstypename;unsigned char *buffer=NULL;
 printf("M2B4_ROOT_AUDIT_BEGIN fs=%s flags=%llx readonly=%u\n",name,flags,(flags&MNT_RDONLY)!=0);
 if(strcmp(name,"apfs")||!(flags&MNT_RDONLY)){error=EINVAL;goto done;}
 buffer=kalloc_data(65536,Z_WAITOK);if(!buffer){error=ENOMEM;goto done;}
 for(unsigned i=0;i<sizeof(m2_root_files)/sizeof(m2_root_files[0]);i++){
  vnode_t vp=NULLVP;vfs_context_t ctx=vfs_context_kernel();
  error=vnode_lookup(m2_root_files[i].path,0,&vp,ctx);if(error){printf("M2B4_LOOKUP_ERROR path=%s error=%d\n",m2_root_files[i].path,error);goto done;}
  struct vnode_attr va;VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);error=vnode_getattr(vp,&va,ctx);
  if(!error&&(!VATTR_IS_SUPPORTED(&va,va_data_size)||va.va_data_size!=m2_root_files[i].bytes))error=EIO;
  SHA256_CTX sha;SHA256_Init(&sha);uint64_t off=0;
  while(!error&&off<m2_root_files[i].bytes){
   uint64_t n=m2_root_files[i].bytes-off;if(n>65536)n=65536;int remaining=0;
   error=vn_rdwr(UIO_READ,vp,(caddr_t)buffer,(int)n,(off_t)off,UIO_SYSSPACE,0,vfs_context_ucred(ctx),&remaining,vfs_context_proc(ctx));
   if(!error&&remaining)error=EIO;if(!error){SHA256_Update(&sha,buffer,n);off+=n;}
  }
  vnode_put(vp);if(error){printf("M2B4_FILE_ERROR path=%s error=%d\n",m2_root_files[i].path,error);goto done;}
  unsigned char digest[32];char hex[65];SHA256_Final(digest,&sha);
  for(unsigned j=0;j<32;j++){hex[j*2]="0123456789abcdef"[digest[j]>>4];hex[j*2+1]="0123456789abcdef"[digest[j]&15];}hex[64]=0;
  printf("M2B4_VFS_FILE path=%s bytes=%llu sha256=%s\n",m2_root_files[i].path,off,hex);
  if(strcmp(hex,m2_root_files[i].sha)){error=EIO;goto done;}passed++;
 }
 if(!error){uint32_t enabled=0;PE_parse_boot_argn("sony_m2_data_audit",&enabled,sizeof(enabled));if(enabled==1){error=m2_audit_data(buffer);printf("M2C_DATA_AUDIT_END error=%d system_readonly=%u\n",error,(vfs_flags(mp)&MNT_RDONLY)!=0);}}
 if(!error){error=m2_audit_cryptex();}
done:
 if(buffer)kfree_data(buffer,65536);
 printf("M2B4_ROOT_AUDIT_END error=%d files=%u readonly=%u\n",error,passed,(flags&MNT_RDONLY)!=0);
 uint32_t apple=0;PE_parse_boot_argn("sony_m2_apple_exec",&apple,sizeof(apple));
 if(!error&&apple==1){printf("M2C_APPLE_EXEC_READY path=/sbin/launchd original_hash_verified=1\n");m2_process_monitor_start();return;}
 redwood_ufs_quiesce();IOSleep(100);xzpios_m1_return();panic("M2B4 diagnostic return failed");
}

static void m2_run(__unused thread_call_param_t a,__unused thread_call_param_t b){
 uint32_t selftest=0;PE_parse_boot_argn("sony_m2_stackshot_selftest",&selftest,sizeof(selftest));if(selftest==1){m2_native_stackshot(1,0);m2_thread_owner_list(0);}
 uint32_t budget_test=0;PE_parse_boot_argn("sony_m2_stackshot_budget_selftest",&budget_test,sizeof(budget_test));if(budget_test==1){unsigned exported=m2_native_stackshot_bounded(1,0,1);printf("M2C_STACKSHOT_BUDGET_TEST exported=%u expected=0 complete_snapshot_required=1\n",exported);if(exported)panic("M2C stackshot budget test failed");}
 uint64_t hash;unsigned char *buffer=NULL;int error=EINVAL;bool acquired=false;
 printf("M2B3_BEGIN build=20261104-ro59\n");
 error=m2_acquire();if(error)goto done;acquired=true;
 buffer=kalloc_data(M2_BUFFER_BYTES,Z_WAITOK|Z_ZERO);if(!buffer){error=ENOMEM;goto done;}
 error=SonyExtentRead(&m2_layout,0,0,buffer,65536,m2_read);if(error)goto done;
 hash=0xcbf29ce484222325ULL;for(unsigned i=0;i<65536;i++){hash^=buffer[i];hash*=0x100000001b3ULL;}
 if(hash!=m2_layout.File[0].ProofFnv){error=EIO;goto done;}
 printf("M2B3_FIXTURE_PASS fnv=%llx\n",hash);
 for(unsigned i=0;i<sizeof(m2_checks)/sizeof(m2_checks[0]);i++){
  const M2_CHECK *c=&m2_checks[i];if(!c->bytes)continue;error=SonyExtentRead(&m2_layout,1,c->offset,buffer,c->bytes,m2_read);if(error)goto done;
  hash=0xcbf29ce484222325ULL;for(uint64_t j=0;j<c->bytes;j++){hash^=buffer[j];hash*=0x100000001b3ULL;}
  if(hash!=c->fnv){printf("M2B3_MISMATCH index=%u offset=%llu got=%llx expected=%llx\n",i,c->offset,hash,c->fnv);error=EIO;goto done;}
 }
 printf("M2B3_BOUNDARIES_PASS checks=%lu bytes=%llu files=%u extents=%u capacity=%u\n",sizeof(m2_checks)/sizeof(m2_checks[0]),m2_layout.File[1].Bytes,m2_layout.FileCount,m2_layout.ExtentCount,SONY_UFS_EXTENTS);
 uint32_t full=0;PE_parse_boot_argn("sony_m2_full_hash",&full,sizeof(full));
 if(full==1){error=m2_full_hash(buffer);if(error)goto done;}
 else if(full){error=EINVAL;goto done;}
 error=0;
done:
 if(buffer)kfree_data(buffer,M2_BUFFER_BYTES);
 if(acquired){int back=ufshc_switch_out("M2B3 bounded read proof");if(!error)error=back;}
 redwood_ufs_quiesce();
 printf("M2B3_END error=%d list_in=%u build=20261104-ro59\n",error,m2_shared?m2_shared->ListIn:0);
 IOSleep(100);xzpios_m1_return();
}
static void m2_init(void){
 uint32_t publish=0;PE_parse_boot_argn("sony_ufs_publish",&publish,sizeof(publish));if(publish==1){printf("M2B4_IMAGE_DEVICE_MODE\n");return;}
 uint64_t deadline;uint32_t seconds=8;
 PE_parse_boot_argn("sony_m2_probe_delay",&seconds,sizeof(seconds));if(seconds<8 || seconds>60)seconds=8;
 thread_call_t call=thread_call_allocate(m2_run,NULL);if(!call)return;
 clock_interval_to_deadline(seconds,NSEC_PER_SEC,&deadline);thread_call_enter_delayed(call,deadline);
}
STARTUP(EARLY_BOOT,STARTUP_RANK_LAST,m2_init);
