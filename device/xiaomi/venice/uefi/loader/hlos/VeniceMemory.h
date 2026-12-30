// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_MEMORY_ASSESS_H
#define VENICE_MEMORY_ASSESS_H

#ifdef VENICE_MEMORY_HOST
#include <stddef.h>
#include <stdint.h>
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef int32_t INT32;
typedef char CHAR8;
typedef void VOID;
#else
#include <Base.h>
#endif

/* One reviewed subrange of the high HLOS DRAM bank. Endpoints are exclusive.
 * These constants are a screening policy, never an authorization to map RAM. */
#define VENICE_REVIEW_BASE  0x900000000ULL
#define VENICE_REVIEW_BYTES 0x10200000ULL
#define VENICE_REVIEW_END   (VENICE_REVIEW_BASE + VENICE_REVIEW_BYTES)

typedef struct {
  UINT64 Base;
  UINT64 Bytes;
} VENICE_MEMORY_RANGE;

typedef struct {
  VENICE_MEMORY_RANGE Candidate;
  UINT32 FixedRanges;
  UINT32 DynamicRequests;
  UINT32 WideRequests;
  UINT32 MmioRanges;
} VENICE_MEMORY_RESULT;

enum {
  VENICE_MEM_CANDIDATE = 0,
  VENICE_MEM_BAD_INPUT = 1,
  VENICE_MEM_BAD_TREE = 2,
  VENICE_MEM_WRONG_BOARD = 3,
  VENICE_MEM_NO_SINGLE_BANK = 4,
  VENICE_MEM_RESERVED = 5,
  VENICE_MEM_UNRESOLVED = 6,
  VENICE_MEM_OVERLAP = 7,
  VENICE_MEM_MMIO = 8
};

/* Only the validated input FDT bytes, caller-owned exclusion list and result
 * are accessed. Extra must include every live firmware/loader span not within
 * the supplied Image range. No probing, HOB creation, MMU changes or transfer.
 * Caller supplies the accessible FDT buffer capacity, not a guessed RAM size. */
INT32 VeniceMemoryAssess(const VOID *Tree, UINTN Capacity, UINT64 FdtPhysical,
                         UINT64 ImageBase, UINT64 ImageBytes,
                         const VENICE_MEMORY_RANGE *Extra, UINTN ExtraCount,
                         VENICE_MEMORY_RESULT *Result);
#endif
