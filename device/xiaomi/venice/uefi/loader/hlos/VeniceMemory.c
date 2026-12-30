// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "VeniceMemory.h"
#ifdef VENICE_MEMORY_HOST
#include <libfdt.h>
#define FdtCheckHeader fdt_check_header
#define FdtTotalSize fdt_totalsize
#define FdtGetName fdt_get_name
#define FdtGetProp fdt_getprop
#define FdtPathOffset fdt_path_offset
#define FdtFirstSubnode fdt_first_subnode
#define FdtGetNumberOfReserveMapEntries fdt_num_mem_rsv
#define FdtGetReserveMapEntry fdt_get_mem_rsv
#define FdtForEachSubnode fdt_for_each_subnode
#else
#include <Library/FdtLib.h>
#endif

#define UMAX (~(UINT64)0)
#define BANK 0x8c0000000ULL
#define BANK_END 0x980000000ULL
#define PAGE 4096U
#define NO_ENTRY (-1)

static UINT64 get(const UINT8 *p, UINTN length)
{
  UINT64 v = 0;
  for (UINTN i = 0; i < length; ++i) v = (v << 8) | p[i];
  return v;
}

static INT32 equal(const VOID *a, const VOID *b, UINTN len)
{
  const UINT8 *x = a, *y = b;
  for (UINTN i=0; i<len; ++i) if (x[i] != y[i]) return 0;
  return 1;
}

static INT32 valid(UINT64 a, UINT64 len)
{
  return len && len <= UMAX - a;
}

static INT32 conflict(UINT64 a, UINT64 len)
{
  return !valid(a,len) || (a < VENICE_REVIEW_END && VENICE_REVIEW_BASE < a + len);
}

static INT32 cells(const VOID *tree, INT32 node)
{
  INT32 n;
  const UINT8 *p = FdtGetProp(tree,node,"#address-cells",&n);
  if (!p || n != 4 || get(p,4) != 2) return 0;
  p = FdtGetProp(tree,node,"#size-cells",&n);
  return p && n == 4 && get(p,4) == 2;
}

static INT32 named(const VOID *tree, INT32 node, const CHAR8 *name, UINTN len)
{
  INT32 n;
  const CHAR8 *actual = FdtGetName(tree,node,&n);
  return actual && n >= 0 && (UINTN)n == len && equal(actual,name,len);
}

static INT32 forbidden_args(const UINT8 *p, INT32 len)
{
  if (len <= 0 || p[len-1]) return 1;
  for (INT32 i=0; i < len-1; ++i) {
    if (!p[i]) return 1;
    if (i && p[i-1]!=' ' && p[i-1]!='\t') continue;
#define ARG(s) ((UINTN)(len-i) >= sizeof(s) && equal(p+i,s,sizeof(s)-1))
    if (ARG("mem=") || ARG("memmap=") || ARG("crashkernel=") || ARG("elfcorehdr=")) return 1;
#undef ARG
  }
  return 0;
}

static INT32 memory(const VOID *tree, INT32 mem)
{
  INT32 n;
  const UINT8 *p = FdtGetProp(tree,mem,"device_type",&n);
  if (!p || n != 7 || !equal(p,"memory",7)) return VENICE_MEM_BAD_TREE;
  if (FdtGetProp(tree,mem,"linux,usable-memory",&n) || n != NO_ENTRY ||
      FdtGetProp(tree,mem,"no-map",&n) || n != NO_ENTRY ||
      FdtGetProp(tree,mem,"status",&n) || n != NO_ENTRY) return VENICE_MEM_UNRESOLVED;
  p = FdtGetProp(tree,mem,"reg",&n);
  if (!p || n <= 0 || n % 16 || n > 16*128) return VENICE_MEM_BAD_TREE;
  UINTN covered = 0;
  for (INT32 i=0; i<n; i+=16) {
    UINT64 start = get(p+i,8), len = get(p+i+8,8);
    if (!len) continue; /* measured empty reg entry */
    if (!valid(start,len)) return VENICE_MEM_BAD_TREE;
    for (INT32 j=0; j<i; j+=16) {
      UINT64 a=get(p+j,8), bytes=get(p+j+8,8);
      if (bytes && start < a+bytes && a < start+len) return VENICE_MEM_BAD_TREE;
    }
    if (start == BANK && start + len == BANK_END) ++covered;
  }
  return covered == 1 ? VENICE_MEM_CANDIDATE : VENICE_MEM_NO_SINGLE_BANK;
}

static INT32 dynamic(const VOID *tree, INT32 node, VENICE_MEMORY_RESULT *out)
{
  INT32 n;
  const UINT8 *p = FdtGetProp(tree,node,"size",&n);
  if (!p) {
    /* This one node describes an IOVA association only, not physical RAM. */
    if (n != NO_ENTRY || !named(tree,node,"fastrpc_far_region",sizeof("fastrpc_far_region")-1) ||
        !FdtGetProp(tree,node,"iommu-addresses",&n) || n <= 0) return VENICE_MEM_UNRESOLVED;
    return 0;
  }
  if (n != 8 || !get(p,8)) return VENICE_MEM_UNRESOLVED;
  UINT64 bytes = get(p,8);
  p = FdtGetProp(tree,node,"alignment",&n);
  if (p) {
    if (n != 8 || !get(p,8) || (get(p,8) & (get(p,8)-1))) return VENICE_MEM_UNRESOLVED;
  } else if (n != NO_ENTRY) return VENICE_MEM_BAD_TREE;
  p = FdtGetProp(tree,node,"alloc-ranges",&n);
  if (!p || n != 16) return VENICE_MEM_UNRESOLVED;
  UINT64 a=get(p,8), len=get(p+8,8);
  if (!valid(a,len) || bytes > len) return VENICE_MEM_UNRESOLVED;
  ++out->DynamicRequests;
  if (!conflict(a,len)) return 0;
  /* An allocation domain does not identify a placement. Admit only the observed
   * single 4K request spanning all DRAM. It remains an explicit outstanding
   * dependency and must be allocated/reserved elsewhere before any use. */
  if (a || len != UMAX || bytes != PAGE || out->WideRequests ||
      !named(tree,node,"debug_kinfo_region",sizeof("debug_kinfo_region")-1) ||
      !FdtGetProp(tree,node,"no-map",&n) || n != 0 ||
      FdtGetProp(tree,node,"alignment",&n) || n != NO_ENTRY) return VENICE_MEM_UNRESOLVED;
  ++out->WideRequests;
  return 0;
}

/* PCIe ranges describe CPU apertures in addition to controller reg entries.
 * These are translated through the already verified identity /soc bus. */
static INT32 apertures(const VOID *tree, INT32 node, VENICE_MEMORY_RESULT *out)
{
  INT32 n, width;
  const UINT8 *ranges = FdtGetProp(tree,node,"ranges",&n);
  if (!ranges) return n == NO_ENTRY ? 0 : VENICE_MEM_BAD_TREE;
  if (!n) return 0;
  const UINT8 *p = FdtGetProp(tree,node,"#address-cells",&width);
  if (!p || width != 4) return VENICE_MEM_MMIO;
  UINT64 ac = get(p,4);
  p = FdtGetProp(tree,node,"#size-cells",&width);
  if (!p || width != 4) return VENICE_MEM_MMIO;
  UINT64 sc = get(p,4);
  if (ac < 1 || ac > 3 || sc < 1 || sc > 2) return VENICE_MEM_MMIO;
  INT32 stride = (INT32)(4*(ac + 2 + sc));
  if (n < 0 || n % stride) return VENICE_MEM_MMIO;
  for (INT32 i=0; i<n; i+=stride) {
    const UINT8 *cpu = ranges+i+4*ac;
    if (conflict(get(cpu,8),get(cpu+8,4*sc))) return VENICE_MEM_MMIO;
    ++out->MmioRanges;
  }
  return 0;
}

static INT32 assess(const VOID *tree, UINTN capacity, UINT64 pa, UINT64 image, UINT64 bytes,
                    const VENICE_MEMORY_RANGE *extra, UINTN count, VENICE_MEMORY_RESULT *out)
{
  if (!tree || ((UINTN)tree & 7) || !pa || (pa & 7) || !image || capacity < 40 ||
      (count && !extra) || count > 128 || !valid(image,bytes)) return VENICE_MEM_BAD_INPUT;
  const UINT8 *head = tree;
  UINT64 size = get(head+4,4);
  if (size < 56 || size > capacity || size > (2U<<20) ||
      get(head+20,4) != 17 || get(head+24,4)>17 || get(head+16,4)<40 ||
      get(head+16,4)%8 || get(head+8,4)%4 || get(head+16,4)+16 > get(head+8,4) ||
      get(head+8,4)+get(head+36,4)>get(head+12,4) ||
      get(head+12,4)+get(head+32,4)>size || FdtCheckHeader(tree) || FdtTotalSize(tree)!=size)
    return VENICE_MEM_BAD_TREE;
  if (conflict(pa,size) || conflict(image,bytes)) return VENICE_MEM_OVERLAP;
  for (UINTN i=0; i<count; ++i) if (conflict(extra[i].Base,extra[i].Bytes)) return VENICE_MEM_OVERLAP;
  INT32 mem=FdtPathOffset(tree,"/memory"), chosen=FdtPathOffset(tree,"/chosen");
  INT32 res=FdtPathOffset(tree,"/reserved-memory"), soc=FdtPathOffset(tree,"/soc");
  if (mem<0 || chosen<0 || res<0 || soc<0 || !cells(tree,0) || !cells(tree,res) || !cells(tree,soc))
    return VENICE_MEM_BAD_TREE;
  INT32 n, node;
  /* Reject duplicate critical paths and any new root-level physical mapping.
   * This program is restricted to the observed board topology. */
  UINT32 mask=0;
  FdtForEachSubnode(node,tree,0) {
    UINT32 tag=0;
    if (named(tree,node,"memory",6)) tag=1;
    if (named(tree,node,"reserved-memory",15)) tag=2;
    if (named(tree,node,"chosen",6)) tag=4;
    if (named(tree,node,"soc",3)) tag=8;
    if (mask & tag) return VENICE_MEM_BAD_TREE;
    mask |= tag;
    if (node!=mem && (FdtGetProp(tree,node,"reg",&n) || n!=NO_ENTRY))
      return VENICE_MEM_MMIO;
    if (node!=res && node!=soc) {
      const UINT8 *range=FdtGetProp(tree,node,"ranges",&n);
      if (range && named(tree,node,"vsoc",4) && !n && FdtFirstSubnode(tree,node)==NO_ENTRY)
        continue;  /* Measured empty identity bus, with no mappings or children. */
      if (range || n!=NO_ENTRY) return VENICE_MEM_MMIO;
    }
  }
  if (node!=NO_ENTRY || mask!=15) return VENICE_MEM_BAD_TREE;
  const CHAR8 model[]="Qualcomm Technologies, Inc. Venice based on SM8950";
  const UINT8 *p = FdtGetProp(tree,0,"model",&n);
  if (!p || n!=(INT32)sizeof(model) || !equal(p,model,sizeof(model))) return VENICE_MEM_WRONG_BOARD;
  p=FdtGetProp(tree,0,"qcom,board-id",&n);
  if (!p || n!=8 || get(p,4)!=0x10008 || get(p+4,4)) return VENICE_MEM_WRONG_BOARD;
  p=FdtGetProp(tree,0,"qcom,msm-id",&n);
  if (!p || n<=0 || n%8) return VENICE_MEM_WRONG_BOARD;
  INT32 found=0;
  for (INT32 i=0;i<n;i+=8) if (get(p+i,4)==735 && get(p+i+4,4)==65536) ++found;
  if (found!=1) return VENICE_MEM_WRONG_BOARD;
  INT32 status=memory(tree,mem);
  if (status) return status;
  /* Reject restricted boot descriptions instead of guessing their effective map. */
  const CHAR8 *keys[]={"linux,usable-memory-range","linux,elfcorehdr","linux,usable-memory",
                       "linux,uefi-system-table","linux,uefi-mmap-start","linux,crashkernel"};
  for (UINTN i=0;i<sizeof(keys)/sizeof(keys[0]);++i)
    if (FdtGetProp(tree,chosen,keys[i],&n) || n!=NO_ENTRY) return VENICE_MEM_UNRESOLVED;
  p=FdtGetProp(tree,chosen,"bootargs",&n);
  if (p ? forbidden_args(p,n) : n!=NO_ENTRY) return VENICE_MEM_UNRESOLVED;
  p=FdtGetProp(tree,chosen,"linux,initrd-start",&n);
  if (!p || n!=8) return VENICE_MEM_BAD_TREE;
  UINT64 start=get(p,8);
  p=FdtGetProp(tree,chosen,"linux,initrd-end",&n);
  if (!p || n!=8 || get(p,8)<=start || conflict(start,get(p,8)-start)) return VENICE_MEM_OVERLAP;

  INT32 nr=FdtGetNumberOfReserveMapEntries(tree);
  if (nr<0 || nr>1024 || get(head+16,4)+((UINT64)nr+1)*16>get(head+8,4)) return VENICE_MEM_BAD_TREE;
  for (INT32 i=0;i<nr;++i) {
    UINT64 a, len;
    if (FdtGetReserveMapEntry(tree,i,&a,&len)<0 || conflict(a,len)) return VENICE_MEM_RESERVED;
  }
  if (!FdtGetProp(tree,res,"ranges",&n) || n!=0) return VENICE_MEM_BAD_TREE;
  FdtForEachSubnode(node,tree,res) {
    p=FdtGetProp(tree,node,"reg",&n);
    if (!p) {
      if (n!=NO_ENTRY) return VENICE_MEM_BAD_TREE;
      status=dynamic(tree,node,out);
      if (status) return status;
      continue;
    }
    if (n<=0 || n%16) return VENICE_MEM_BAD_TREE;
    for (INT32 i=0;i<n;i+=16) {
      if (conflict(get(p+i,8),get(p+i+8,8))) return VENICE_MEM_RESERVED;
      ++out->FixedRanges;
    }
  }
  if (node!=NO_ENTRY || out->FixedRanges<58 || out->DynamicRequests!=13 || out->WideRequests!=1)
    return VENICE_MEM_UNRESOLVED;
  p=FdtGetProp(tree,soc,"ranges",&n);
  if (!p || n!=24 || get(p,8) || get(p+8,8) || get(p+16,8)!=0x1000000000ULL) return VENICE_MEM_MMIO;
  FdtForEachSubnode(node,tree,soc) {
    status=apertures(tree,node,out);
    if (status) return status;
    p=FdtGetProp(tree,node,"reg",&n);
    if (!p) { if (n!=NO_ENTRY) return VENICE_MEM_BAD_TREE; continue; }
    if (n<=0 || (n%16 && n!=8)) return VENICE_MEM_MMIO;
    /* The observed legacy 1+1 cell rows are below 4 GiB. */
    if (n==8) {
      if (get(p,4)+get(p+4,4) > (1ULL<<32)) return VENICE_MEM_MMIO;
      continue;
    }
    for (INT32 i=0;i<n;i+=16) {
      UINT64 a=get(p+i,8), len=get(p+i+8,8);
      if (!len) continue;
      if (conflict(a,len)) return VENICE_MEM_MMIO;
      ++out->MmioRanges;
    }
  }
  if (node!=NO_ENTRY || !out->MmioRanges) return VENICE_MEM_MMIO;
  return VENICE_MEM_CANDIDATE;
}

INT32 VeniceMemoryAssess(const VOID *Tree, UINTN Capacity, UINT64 FdtPhysical,
                         UINT64 ImageBase, UINT64 ImageBytes,
                         const VENICE_MEMORY_RANGE *Extra, UINTN ExtraCount,
                         VENICE_MEMORY_RESULT *Result)
{
  if (!Result) return VENICE_MEM_BAD_INPUT;
  Result->Candidate.Base=0;
  Result->Candidate.Bytes=0;
  Result->FixedRanges=Result->DynamicRequests=Result->WideRequests=Result->MmioRanges=0;
  INT32 status=assess(Tree,Capacity,FdtPhysical,ImageBase,ImageBytes,Extra,ExtraCount,Result);
  if (status==VENICE_MEM_CANDIDATE) {
    Result->Candidate.Base=VENICE_REVIEW_BASE;
    Result->Candidate.Bytes=VENICE_REVIEW_BYTES;
  }
  return status;
}
