/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Same definitions in the AArch64 DXE and the RAM entry. Native little endian.
 * DXE owns the lower 32 KiB of a 64 KiB state page, Linux gets a private copy.
 */
#ifndef VENICE_RECEIPT_H
#define VENICE_RECEIPT_H
#define VENICE_LOG_PA 0xC7810000ULL
#define VENICE_LOG_BYTES 0x8000U
#define VENICE_LOG_MAGIC 0x56454E4458453031ULL
#define VENICE_MAP_BYTES (VENICE_LOG_BYTES - 512U)
typedef struct {
  UINT64 Magic, Stage, Fdt, SystemTable, BootServices;
  UINT64 MapStatus, MapBytes, DescriptorSize, DescriptorVersion, MapKey;
  UINT64 LoadStatus, StartStatus, LocateStatus, LoaderRevision, VolumeStatus;
  UINT64 BootStatus, KernelBytesRead, AdtOpenCount, TextBytes, DxeImage;
  UINT64 Reserved[12];
  CHAR8 Text[256];
  UINT8 Map[VENICE_MAP_BYTES];
} VENICE_RECEIPT;
#endif
