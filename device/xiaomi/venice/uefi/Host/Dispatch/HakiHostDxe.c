// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synchronous RAM-only application launcher. No device protocols or console.
#include <PiDxe.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/HobLib.h>
#include "VeniceReceipt.h"
#include <VeniceRange.h>

#define VPM_EDK
#include "boot_mailbox.h"
STATIC EFI_GUID mProgressId = VPM_GUID;
STATIC struct vpm_exchange mProgress;
STATIC_ASSERT (sizeof (struct vpm_summary) == 32, "summary wire format");

#define HOST_LOG_BYTES     0x4000U
#define MAP_CAPACITY       (HOST_LOG_BYTES - OFFSET_OF (VENICE_RECEIPT, Map))
#define APP                ((VOID *)(UINTN)0xC7880000ULL)
#define XNUP               VENICE_XNUP
#define XNUP_SPAN          VENICE_XNUP_LEN
#define BOTTOM             VENICE_BASE
#define TOP                VENICE_END
STATIC_ASSERT (sizeof (VENICE_RECEIPT) == 0x8000, "32 KiB receipt");
STATIC_ASSERT (OFFSET_OF (VENICE_RECEIPT, Map) == 512, "map offset");
STATIC_ASSERT (OFFSET_OF (VENICE_RECEIPT, KernelBytesRead) == 128, "XNUP length offset");
STATIC_ASSERT (VENICE_LOG_PA + HOST_LOG_BYTES == 0xC7814000ULL, "private log start");
STATIC_ASSERT (HAKI_EFI_BYTES >= 64 && HAKI_EFI_BYTES <= 0x40000, "EFI size");
STATIC_ASSERT (HAKI_XNUP_BYTES > 0 && HAKI_XNUP_BYTES < XNUP_SPAN, "XNUP size");
VOID EFIAPI VeniceDispatchReturn (UINT64 Fdt, UINT64 Result);

STATIC BOOLEAN
ValidMap (CONST VENICE_RECEIPT *R)
{
  UINTN Count = 0, Window = 0, Gap = 0, Fv = 0;
  UINT64 PriorEnd = BOTTOM;
  if (!R->MapBytes || R->MapBytes > MAP_CAPACITY ||
      R->DescriptorSize < sizeof (EFI_MEMORY_DESCRIPTOR) || R->DescriptorSize > 256 || (R->DescriptorSize & 7) ||
      R->MapBytes % R->DescriptorSize ||
      R->DescriptorVersion != EFI_MEMORY_DESCRIPTOR_VERSION) { return FALSE; }
  for (UINTN I = 0; I < R->MapBytes; I += R->DescriptorSize) {
    CONST EFI_MEMORY_DESCRIPTOR *D = (CONST EFI_MEMORY_DESCRIPTOR *)(R->Map + I);
    if (D->PhysicalStart != PriorEnd || D->PhysicalStart >= TOP || !D->NumberOfPages ||
        D->NumberOfPages > (TOP - D->PhysicalStart) / EFI_PAGE_SIZE) { return FALSE; }
    PriorEnd += D->NumberOfPages * EFI_PAGE_SIZE;
    if (D->PhysicalStart == BOTTOM && PriorEnd == VENICE_GAP && D->Type == EfiBootServicesCode) { ++Fv; }
    if (D->PhysicalStart == VENICE_GAP && PriorEnd == VENICE_WINDOW && D->Type == EfiBootServicesData) { ++Gap; }
    if (D->PhysicalStart == VENICE_WINDOW && PriorEnd == XNUP && D->Type == EfiConventionalMemory &&
        D->Attribute == EFI_MEMORY_WB && D->VirtualStart == 0) { ++Window; }
    if (D->PhysicalStart == XNUP && PriorEnd == XNUP + XNUP_SPAN && D->Type == EfiLoaderData) {
      ++Count;
    }
  }
  return Fv == 1 && Gap == 1 && Window == 1 && Count == 1 && PriorEnd == TOP;
}

EFI_STATUS EFIAPI
HakiHostEntry (EFI_HANDLE Parent, EFI_SYSTEM_TABLE *SystemTable)
{
  VENICE_RECEIPT *R = (VENICE_RECEIPT *)(UINTN)VENICE_LOG_PA;
  CONST UINT64 Fdt = R->Fdt;
  EFI_HOB_GUID_TYPE *Hob;
  EFI_BOOT_SERVICES *Bs;
  EFI_STATUS Status = EFI_COMPROMISED_DATA;
  EFI_HANDLE Child = NULL;
  UINTN Bytes = MAP_CAPACITY, Key = 0, Stride = 0;
  UINT32 Version = 0;

  // The remaining 16 KiB are opaque to this driver, including on error.
  ZeroMem (R, HOST_LOG_BYTES);
  R->Magic = VENICE_LOG_MAGIC;
  R->Stage = 1;
  R->Fdt = Fdt;
  R->DxeImage = (UINTN)Parent;
  R->SystemTable = (UINTN)SystemTable;
  R->MapStatus = R->LoadStatus = R->StartStatus = R->LocateStatus = EFI_NOT_STARTED;
  R->BootStatus = R->VolumeStatus = EFI_NOT_STARTED;
  R->KernelBytesRead = HAKI_XNUP_BYTES;
  R->Reserved[0] = HAKI_EFI_BYTES;
  Hob = GetFirstGuidHob (&gSiliciumEntryArgHobGuid);
  if (!Hob || GET_GUID_HOB_DATA_SIZE (Hob) < sizeof (UINT64) ||
      Fdt != ReadUnaligned64 ((CONST UINT64 *)GET_GUID_HOB_DATA (Hob)) ||
      Fdt < VENICE_IMAGE_END || Fdt >= VENICE_FDT_LIMIT || (Fdt & 7) ||
      !Parent || !SystemTable || !SystemTable->BootServices) { goto Done; }
  Bs = SystemTable->BootServices;
  R->BootServices = (UINTN)Bs;
  if (!Bs->GetMemoryMap || !Bs->InstallConfigurationTable || !Bs->LoadImage || !Bs->StartImage) {
    Status = EFI_UNSUPPORTED;
    goto Done;
  }
  Status = R->MapStatus = Bs->GetMemoryMap (&Bytes, (EFI_MEMORY_DESCRIPTOR *)R->Map,
                                          &Key, &Stride, &Version);
  R->MapBytes = Bytes;
  R->MapKey = Key;
  R->DescriptorSize = Stride;
  R->DescriptorVersion = Version;
  if (EFI_ERROR (Status)) { goto Done; }
  if (!ValidMap (R) || CompareMem (APP, "MZ", 2)) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  R->Stage = 2;
  Status = R->LocateStatus = Bs->InstallConfigurationTable (&gFdtTableGuid, (VOID *)(UINTN)Fdt);
  if (EFI_ERROR (Status)) { goto Done; }
  R->Stage = 3;
  Status = R->LoadStatus = Bs->LoadImage (FALSE, Parent, NULL, APP, HAKI_EFI_BYTES, &Child);
  if (EFI_ERROR (Status)) { goto Done; }
  if (!Child) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  // Publish only to this synchronous start. Never replace an existing table.
  for (UINTN I = 0; I < SystemTable->NumberOfTableEntries; ++I) {
    if (CompareGuid (&SystemTable->ConfigurationTable[I].VendorGuid, &mProgressId)) {
      Status = EFI_ALREADY_STARTED;
      goto Done;
    }
  }
  ZeroMem (&mProgress, sizeof (mProgress));
  mProgress.child = Child;
  mProgress.summary.magic = VPM_TAG;
  mProgress.summary.bytes = sizeof (mProgress.summary);
  Status = Bs->InstallConfigurationTable (&mProgressId, &mProgress);
  if (EFI_ERROR (Status)) { goto Done; }
  R->Stage = 4;
  Status = R->StartStatus = Bs->StartImage (Child, NULL, NULL);
  EFI_STATUS Cleanup = Bs->InstallConfigurationTable (&mProgressId, NULL);
  if (mProgress.child == Child && mProgress.summary.magic == VPM_TAG &&
      mProgress.summary.bytes == sizeof (mProgress.summary) && !mProgress.summary.reserved) {
    CopyMem (R->Text, &mProgress.summary, sizeof (mProgress.summary));
    R->TextBytes = sizeof (mProgress.summary);
  }
  ZeroMem (&mProgress, sizeof (mProgress));
  if (EFI_ERROR (Cleanup)) { Status = Cleanup; }
  R->Stage = 5;
Done:
  R->BootStatus = Status;
  VeniceDispatchReturn (Fdt, Status);
  return EFI_ABORTED;
}
