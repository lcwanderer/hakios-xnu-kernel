/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 target_if_peer_set_default_routing + send_peer_param_cmd_tlv.
 * 0x13 only selects the receive destination. The desktop has one ready
 * REO2SW1 ring with its hash destination map already pinned to SW1. */
#define VENICE_JRTE_PARAM 0x13u
#define VENICE_JRTE_VALUE ((VENICE_P202_REO_DST0_RING_ID << 1) | 1u)
_Static_assert(VENICE_JRTE_VALUE == 3u && VENICE_P202_REO_MAP_ALL_SW1 == 0x11111111u,
               "require REO2SW1 and all hash buckets mapped to it");
static inline uint16_t
venice_jrte_pack(uint8_t *out, uint16_t cap, uint8_t ep, uint32_t vid, const uint8_t *peer)
{
    if (!out || cap < 36u || !peer || (peer[0] & 1u) != 0u ||
        !(peer[0]|peer[1]|peer[2]|peer[3]|peer[4]|peer[5]) ||
        !ep || ep >= 9u || vid != 0u) return 0u;
    venice_p201_zero(out, 36u);
    uint8_t *fp = out + 12u;
    venice_p201_wmi_tlv_hdr(fp, VENICE_P201_WMI_TAG_PEER_SET_PARAM_FP, 0x14u);
    venice_p201_w32_le(fp + 4u, vid);
    venice_p201_w32_le(fp + 8u, venice_p201_r32_le(peer));
    venice_p201_w32_le(fp + 12u, (uint32_t)venice_p201_r16_le(peer + 4u));
    venice_p201_w32_le(fp + 16u, VENICE_JRTE_PARAM);
    venice_p201_w32_le(fp + 20u, VENICE_JRTE_VALUE);
    return venice_p201_wmi_wrap_htc(out, ep, VENICE_P201_WMI_CMD_PEER_SET_PARAM, 24u);
}

/* Called under the resident lock after a matching successful BSS peer
 * confirmation. No waits or retries. Keep a credit for the next command. */
static int
venice_jrte_send_locked(uint32_t vid, const uint8_t *peer)
{
    uint8_t ep = venice_fig_resident.wmi_ep;
    if (!venice_fig_resident_is_active() || !venice_fig_res_hw_alive_locked() ||
        !venice_fig_resident.ap_peer_live || venice_fig_resident.ap_peer_uncertain ||
        venice_fig_resident.create_vdev != vid ||
        !venice_p205_mac_eq(venice_fig_resident.ap_bssid, peer) ||
        !__atomic_load_n(&venice_fig_reorx.ready, __ATOMIC_ACQUIRE) ||
        !venice_fig_dp.ready || !ep || ep >= sizeof(venice_fig_resident.ep_credits))
        return ENXIO;
    if (venice_fig_resident.ep_credits[ep] < 2u) return EBUSY;
    uint16_t n = venice_jrte_pack(venice_fig_wmi_txbuf, (uint16_t)sizeof(venice_fig_wmi_txbuf),
                                  ep, vid, peer);
    if (n != 36u) return EINVAL;
    struct venice_fig_ce_ops ce_ops;
    venice_fig_res_ce_ops_init(&ce_ops, venice_fig_resident.saved);
    venice_fig_res_ensure_win_locked(venice_fig_resident.saved);
    return venice_fig_wmi_send(&ce_ops, ep, n, true,
        venice_fig_resident.ep_credits, &venice_fig_resident.wmi_tx);
}
