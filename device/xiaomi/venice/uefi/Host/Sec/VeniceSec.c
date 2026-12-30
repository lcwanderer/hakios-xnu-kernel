// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standalone HLOS Image resident. Only the caller's own low envelope supplies
// memory. No external bank, display, device protocol or secondary processor.
#include <PiPei.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/PrePiLib.h>
#include <Library/PrePiHobListPointerLib.h>
#include <VeniceRange.h>

VOID EFIAPI ProcessLibraryConstructorList (VOID);

STATIC UINT64 Number (CONST UINT8 *Data, INT32 Bytes)
{
  return Bytes == 8 ? SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)Data)) :
                      SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)Data));
}

STATIC BOOLEAN Cells (CONST VOID *Tree, INT32 Node, CONST CHAR8 *Key)
{
  INT32 N;
  CONST UINT8 *P = FdtGetProp (Tree, Node, Key, &N);
  return P != NULL && N == 4 && Number (P, N) == 2;
}

STATIC BOOLEAN Absent (CONST VOID *Tree, INT32 Node, CONST CHAR8 *Key)
{
  INT32 N;
  return FdtGetProp (Tree, Node, Key, &N) == NULL && N == -1;
}

STATIC BOOLEAN Conflict (UINT64 Base, UINT64 Bytes, UINT64 Low, UINT64 High)
{
  return Bytes > MAX_UINT64 - Base ||
         (Bytes != 0 && Base < High && Low < Base + Bytes);
}

STATIC BOOLEAN Board (CONST VOID *Tree)
{
  STATIC CONST CHAR8 Model[] = "Qualcomm Technologies, Inc. Venice based on SM8950";
  INT32 N;
  CONST UINT8 *P = FdtGetProp (Tree, 0, "model", &N);
  if (!P || N != sizeof (Model) || CompareMem (P, Model, sizeof (Model)) != 0) { return FALSE; }
  P = FdtGetProp (Tree, 0, "qcom,board-id", &N);
  if (!P || N != 8 || Number (P, 8) != 0x0001000800000000ULL) { return FALSE; }
  P = FdtGetProp (Tree, 0, "qcom,msm-id", &N);
  if (!P || N <= 0 || N > 1024 || N % 8) { return FALSE; }
  UINTN Matches = 0;
  for (INT32 I = 0; I < N; I += 8) {
    if (Number (P + I, 8) == ((735ULL << 32) | 65536ULL)) { ++Matches; }
  }
  return Matches == 1;
}

STATIC BOOLEAN Memory (CONST VOID *Tree, INT32 Node)
{
  INT32 N;
  CONST UINT8 *P = FdtGetProp (Tree, Node, "device_type", &N);
  if (!P || N != 7 || CompareMem (P, "memory", 7) ||
      !Absent (Tree, Node, "linux,usable-memory") || !Absent (Tree, Node, "no-map") ||
      !Absent (Tree, Node, "status")) { return FALSE; }
  P = FdtGetProp (Tree, Node, "reg", &N);
  if (!P || N <= 0 || N > 16 * 128 || N % 16) { return FALSE; }
  UINTN Covered = 0;
  for (INT32 I = 0; I < N; I += 16) {
    UINT64 A = Number (P + I, 8), B = Number (P + I + 8, 8);
    if (!B) { continue; } /* One zero-length bank in the measured FDT. */
    if (B > MAX_UINT64 - A) { return FALSE; }
    for (INT32 J = 0; J < I; J += 16) {
      if (Conflict (Number (P + J, 8), Number (P + J + 8, 8), A, A+B)) { return FALSE; }
    }
    if (A <= VENICE_IMAGE_BASE && A + B >= VENICE_IMAGE_END) { ++Covered; }
  }
  return Covered == 1;
}

STATIC BOOLEAN Reservations (CONST VOID *Tree, INT32 Parent)
{
  INT32 N, Node;
  UINTN Fixed = 0, Dynamic = 0, Iova = 0, Children = 0;
  CONST UINT8 *P = FdtGetProp (Tree, Parent, "ranges", &N);
  if (!P || N != 0 || !Cells (Tree, Parent, "#address-cells") ||
      !Cells (Tree, Parent, "#size-cells") || FdtGetNumberOfReserveMapEntries (Tree) != 0) {
    return FALSE;
  }
  FdtForEachSubnode (Node, Tree, Parent) {
    if (++Children > 128) { return FALSE; }
    P = FdtGetProp (Tree, Node, "reg", &N);
    if (P) {
      if (N <= 0 || N > 16 * 128 || N % 16) { return FALSE; }
      for (INT32 I = 0; I < N; I += 16) {
        UINT64 Start = Number (P + I, 8), Size = Number (P + I + 8, 8);
        if (!Size || Conflict (Start, Size, VENICE_IMAGE_BASE, VENICE_IMAGE_END)) { return FALSE; }
        ++Fixed;
      }
      continue;
    }
    if (N != -1) { return FALSE; }
    // An unplaced Linux allocation request is not a grant. This firmware uses
    // only Image bytes and never services any of the later GKI's requests.
    P = FdtGetProp (Tree, Node, "size", &N);
    if (P) {
      if (N != 8 || !Number (P, 8)) { return FALSE; }
      CONST UINT64 Size = Number (P, 8);
      P = FdtGetProp (Tree, Node, "alloc-ranges", &N);
      if (!P || N != 16 || Number (P + 8, 8) < Size ||
          Number (P + 8, 8) > MAX_UINT64 - Number (P, 8)) { return FALSE; }
      ++Dynamic;
      continue;
    }
    if (N != -1 || !FdtGetProp (Tree, Node, "iommu-addresses", &N) || N <= 0) { return FALSE; }
    ++Iova;
  }
  return Node == -1 && Fixed == 58 && Dynamic == 13 && Iova == 1;
}

BOOLEAN EFIAPI
VeniceValidate (CONST VOID *Tree)
{
  UINT64 Fdt = (UINTN)Tree;
  // Copy starts at +0x40000. Reserve the 32,936 bytes added by BootShim.
  if (Fdt < VENICE_IMAGE_END || Fdt >= VENICE_FDT_LIMIT || (Fdt & 7) ||
      FdtCheckHeader (Tree) != 0) { return FALSE; }
  UINT32 Bytes = FdtTotalSize (Tree);
  if (Bytes < 76 || Bytes > 0x1C0000U - 32936U || Bytes > VENICE_RAM_END - Fdt ||
      FdtVersion (Tree) != 17 || FdtLastCompVersion (Tree) != 16 ||
      FdtOffsetMemRsvmap (Tree) != 40 || FdtOffsetDtStruct (Tree) != 56 ||
      FdtOffsetDtStrings (Tree) <= 56 || FdtOffsetDtStrings (Tree) >= Bytes ||
      FdtSizeDtStruct (Tree) != FdtOffsetDtStrings (Tree) - 56 ||
      FdtSizeDtStrings (Tree) != Bytes - FdtOffsetDtStrings (Tree) ||
      !Cells (Tree, 0, "#address-cells") || !Cells (Tree, 0, "#size-cells") ||
      !Board (Tree) || !Absent (Tree, 0, "unixnu,venice-stage")) { return FALSE; }
  INT32 M = FdtPathOffset (Tree, "/memory"), R = FdtPathOffset (Tree, "/reserved-memory");
  INT32 C = FdtPathOffset (Tree, "/chosen");
  if (M < 0 || R < 0 || C < 0 || !Memory (Tree, M) || !Reservations (Tree, R) ||
      !Absent (Tree, C, "linux,usable-memory-range") || !Absent (Tree, C, "linux,elfcorehdr") ||
      !Absent (Tree, C, "linux,uefi-system-table") || !Absent (Tree, C, "linux,uefi-mmap-start")) {
    return FALSE;
  }
  INT32 N, EndLen;
  CONST UINT8 *P = FdtGetProp (Tree, C, "linux,initrd-start", &N);
  CONST UINT8 *End = FdtGetProp (Tree, C, "linux,initrd-end", &EndLen);
  if (!P || !End || N != 8 || EndLen != N) { return FALSE; }
  UINT64 From = Number (P, N), To = Number (End, EndLen);
  return Fdt + Bytes <= From && From < To && To <= VENICE_RAM_END;
}

VOID EFIAPI
VenicePrePi (UINT64 FdtAddress)
{
  CONST UINT64 Heap = VENICE_HEAP;
  CONST UINT64 Top = VENICE_STACK_BASE;
  EFI_HOB_HANDOFF_INFO_TABLE *Hobs = HobConstructor (
    (VOID *)(UINTN)Heap, Top - Heap, (VOID *)(UINTN)Heap, (VOID *)(UINTN)Top);
  if (Hobs == NULL || EFI_ERROR (PrePeiSetHobList (Hobs))) { return; }
  BuildResourceDescriptorHob (EFI_RESOURCE_SYSTEM_MEMORY, EFI_RESOURCE_ATTRIBUTE_PRESENT |
      EFI_RESOURCE_ATTRIBUTE_INITIALIZED | EFI_RESOURCE_ATTRIBUTE_TESTED |
      EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE, VENICE_BASE, VENICE_WORK_BYTES);
  BuildMemoryAllocationHob (VENICE_BASE, VENICE_FV_BYTES, EfiBootServicesCode);
  BuildMemoryAllocationHob (VENICE_GAP, VENICE_WINDOW - VENICE_GAP, EfiBootServicesData);
  BuildMemoryAllocationHob (VENICE_XNUP, VENICE_XNUP_LEN, EfiLoaderData);
  BuildStackHob (Top, VENICE_STACK);
  BuildCpuHob (ArmGetPhysicalAddressBits (), 0);
  BuildFvHob (VENICE_BASE + SIZE_256KB, VENICE_FV_BYTES - SIZE_256KB);
  if (EFI_ERROR (SetBootMode (BOOT_WITH_DEFAULT_SETTINGS)) ||
      BuildGuidDataHob (&gSiliciumEntryArgHobGuid, &FdtAddress, sizeof (FdtAddress)) == NULL) {
    return;
  }
  ProcessLibraryConstructorList ();
  LoadDxeCoreFromFv (NULL, 0);
  return;
}
