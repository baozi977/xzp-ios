// SPDX-License-Identifier: GPL-2.0-only
#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/CacheMaintenanceLib.h>
#include "bridge.h"
static unsigned char *TreeFirst,*TreeEnd;
static uint32_t Read32(const void *P){const unsigned char *B=P;return B[0]|(uint32_t)B[1]<<8|(uint32_t)B[2]<<16|(uint32_t)B[3]<<24;}
static int Equal(const char *A,const char *B,unsigned N){for(unsigned I=0;I<N;++I){if(A[I]!=B[I])return 0;if(!A[I])return 1;}return 0;}
static unsigned char *Walk(unsigned char *P,unsigned Depth,const char *Node,const char *Prop,void **Result,uint32_t *Length) {
 if(Depth>31 || P<TreeFirst || P>TreeEnd || (unsigned)(TreeEnd-P)<8)return NULL;
 unsigned Count=Read32(P),Children=Read32(P+4);P+=8;
 if(Count>512 || Children>512)return NULL;
 unsigned char *Properties=P;const char *Name=NULL;
 for(unsigned I=0;I<Count;++I){
  if((unsigned)(TreeEnd-P)<36)return NULL;unsigned N=Read32(P+32);
  if(N>0x400000 || (uint64_t)N+3>0xffffffffu || ((N+3)&~3u)>(unsigned)(TreeEnd-P)-36)return NULL;
  if(Equal((const char *)P,"name",32))Name=(const char *)P+36;
  if(Name==(const char *)P+36 && (!N || Name[N-1]))return NULL;
  P+=36+((N+3)&~3u);
 }
 if(Name && Node && Equal(Name,Node,64)){
  unsigned char *Q=Properties;
  for(unsigned I=0;I<Count;++I){unsigned N=Read32(Q+32);
   if(Equal((const char *)Q,Prop,32)){if(*Result)return NULL;*Result=Q+36;*Length=N;}
   Q+=36+((N+3)&~3u);
  }
 }
 for(unsigned I=0;I<Children;++I){P=Walk(P,Depth+1,Node,Prop,Result,Length);if(!P)return NULL;}
 return P;
}
extern uint32_t sony_resident_tree_capacity(void *);
int sony_gpu_bind_tree(void *Tree,uint32_t Bytes) {
 if(!Tree || !Bytes || Bytes>sony_resident_tree_capacity(Tree))return -1;
 TreeFirst=Tree;TreeEnd=TreeFirst+Bytes;void *Ignored=NULL;uint32_t N=0;
 if(Walk(Tree,0,NULL,NULL,&Ignored,&N)!=TreeEnd){TreeFirst=TreeEnd=NULL;return -1;}return 0;
}
void *dt_property(void *Tree,const char *Node,const char *Prop,uint32_t *Bytes) {
 if(!Bytes || Tree!=TreeFirst || !Node || !Prop)return NULL;void *Found=NULL;*Bytes=0;
 if(Walk(Tree,0,Node,Prop,&Found,Bytes)!=TreeEnd){*Bytes=0;return NULL;}return Found;
}
void bridge_clean(uint64_t First,uint64_t End){if(End>First)WriteBackDataCacheRange((void *)(uintptr_t)First,End-First);}
void bridge_puts(const char *S){DEBUG((DEBUG_INFO,"%a",S));}
void bridge_hex(uint64_t Value){DEBUG((DEBUG_INFO,"%lx",Value));}
