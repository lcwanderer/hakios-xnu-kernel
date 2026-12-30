// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_UFS_CATALOG_H
#define VENICE_UFS_CATALOG_H
#include <stddef.h>
#include <stdint.h>
#define VLU_KEY "venice,ufs-catalog"
#define VLU_LIMIT 12288u
// Called synchronously during immutable FDT selection, before publishing ADT.
// Copy only the facts read by the pinned resource matcher. No pointer escapes.
size_t vlu_export(const void *input,size_t bytes,void *output,size_t capacity);
#endif
