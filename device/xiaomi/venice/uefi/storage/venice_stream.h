// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_VENICE_STREAM_H
#define HAKIOS_VENICE_STREAM_H
#include <stddef.h>
#include <stdint.h>

// FDT-only census. No controller state or authorization is inferred.
// Input: exactly one accessible, immutable, 8-byte aligned DTB for Venice.
// Output: bounded, caller-owned, disjoint memory. No addresses of queues,
// context banks, buffers, CPU pages or active DMA mappings are consumed.
struct hkv_stream_info {
    uint32_t version,bytes,controller,smmu;
    uint32_t sid,mask,linux_coherent,fastmap;
    uint32_t zero_iova_reservation,msi_hint,handoff_id,handoff_mask;
    uint32_t matches_handoff,queue_granted,domain_granted,dma_allowed;
};
int hkv_stream_inspect(const void *tree,size_t bytes,struct hkv_stream_info *info);
#endif
