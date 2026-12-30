/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Production-shared Fig v2 (WCN8841) STA bridge uniting:
 *   - venice_fig_ap_table (scan/heard)
 *   - venice_fig_sta_ctx  (vdev_start -> auth -> assoc -> peer_assoc -> vdev_up)
 *   - venice_wpa2_ctx     (WPA2-PSK PBKDF2/PRF-384/AES-KW 4-way handshake)
 *   - venice_fig_dp_tx_ring / RX delivery (ordinary IPv4/ARP/IPv6/DHCP/DNS)
 *
 * Strictly zero fake association: if radio_ready is false -> ENXIO (-6);
 * if target AP is not heard in ap_tbl -> ENOENT (-2); if security unsupported
 * (e.g. WPA3-SAE without SAE hook or 802.1X) -> EOPNOTSUPP (-95).
 *
 * Compiled identically in wifi.c (kernel) and test_p188.c (host -O2 + ASan/UBSan).
 */
#ifndef VENICE_FIG_STA_BRIDGE_H
#define VENICE_FIG_STA_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wshadow"
#endif
#include "venice_fig_connect.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#include "venice_fig_dp.h"
#include "venice_fig_scan.h"
#include "venice_fig_wpa2.h"

#define VENICE_SB_EPERM         1
#define VENICE_SB_ENOENT        2
#define VENICE_SB_ENXIO         6
#define VENICE_SB_EINVAL        22
#define VENICE_SB_ECONNRESET    54
#define VENICE_SB_ENETDOWN      50
#define VENICE_SB_EOPNOTSUPP    45

#define VENICE_SB_SEC_OPEN      0
#define VENICE_SB_SEC_WPA2_PSK  1

/* Fig STA: never authorize a protected peer in the association command.
 * Only the normal post-handshake key installation path may authorize it.
 * Join validation rejects all other security types before this point. */
static inline uint32_t
venice_p215_assoc_flags(int security)
{
    if (security == VENICE_SB_SEC_OPEN)
        return VENICE_WMI_PEER_FLAG_QOS | VENICE_WMI_PEER_FLAG_AUTH;
    if (security == VENICE_SB_SEC_WPA2_PSK)
        return VENICE_WMI_PEER_FLAG_QOS | VENICE_WMI_PEER_FLAG_NEED_PTK_4W;
    return 0u;
}

#define VENICE_SB_PHASE_OFF      0
#define VENICE_SB_PHASE_IDLE     1
#define VENICE_SB_PHASE_SCANNING 2
#define VENICE_SB_PHASE_JOINING  3
#define VENICE_SB_PHASE_JOINED   4

struct venice_sta_bridge_ops {
	void *ctx;
	int  (*trigger_scan)(void *ctx, bool passive);
	int  (*vdev_start)(void *ctx, uint32_t vdev_id, uint32_t freq_mhz, uint16_t bcn_int);
	int  (*vdev_up)(void *ctx, uint32_t vdev_id, uint16_t aid, const uint8_t bssid[6]);
	int  (*vdev_stop)(void *ctx, uint32_t vdev_id);
	int  (*peer_assoc)(void *ctx, uint32_t vdev_id, const uint8_t bssid[6], uint32_t flags);
	int  (*tx_mgmt)(void *ctx, uint32_t freq_mhz, const uint8_t *frame, uint16_t len);
	int  (*install_key)(void *ctx, const uint8_t bssid[6], const uint8_t tk[16],
	    const uint8_t gtk[16], uint8_t gtk_id, bool have_gtk);
	int  (*tx_eth)(void *ctx, const uint8_t *eth, size_t len);
	void (*rx_net_input)(void *ctx, const uint8_t *eth, size_t len);
	void (*link_state)(void *ctx, bool up);
	uint64_t (*now_ms)(void *ctx);
};

struct venice_sta_bridge {
	bool powered;
	bool radio_ready;
	bool link_up;
	bool keys_installed;
	uint8_t self_mac[6];
	uint8_t target_ssid[32];
	uint8_t target_ssid_len;
	int security;
	int last_error;
	int16_t noise_dbm;
	int16_t rssi_dbm;
	uint16_t seq_hdr;
	uint64_t radio_epoch;
	uint64_t tx_ok;
	uint64_t rx_ok;
	uint64_t rx_dropped_closed;
	uint64_t eapol_rx;
	uint64_t eapol_tx;
	struct venice_fig_sta_ctx sta;
	struct venice_wpa2_ctx wpa2;
	struct venice_fig_dp_tx_ring tx_ring;
	struct venice_fig_ap_table *ap_tbl;
	struct venice_sta_bridge_ops ops;
};

static inline void
venice_sb_init(struct venice_sta_bridge *sb, struct venice_fig_ap_table *ap_tbl,
    const uint8_t self_mac[6], const struct venice_sta_bridge_ops *ops)
{
	if (!sb) return;
	memset(sb, 0, sizeof(*sb));
	sb->ap_tbl = ap_tbl;
	sb->noise_dbm = -95;
	sb->radio_epoch = 1ULL;
	if (self_mac) memcpy(sb->self_mac, self_mac, 6u);
	if (ops) sb->ops = *ops;
	venice_fig_sta_init(&sb->sta, sb->radio_epoch, 0u, sb->self_mac);
	venice_fig_dp_tx_ring_init(&sb->tx_ring, VENICE_FIG_DP_IOVA, sb->radio_epoch, 0ULL);
}

static inline void
venice_sb_set_radio_ready(struct venice_sta_bridge *sb, bool ready)
{
	if (!sb) return;
	sb->radio_ready = ready;
	sb->sta.hif_live = ready;
	sb->sta.tx_ce = ready;
	sb->sta.rx_ce = ready;
	sb->sta.htt_tx = ready;
	sb->sta.htt_rx = ready;
	sb->sta.rx_worker = ready;
}

static inline int
venice_sb_leave(struct venice_sta_bridge *sb)
{
	if (!sb) return VENICE_SB_EINVAL;
	bool was_up = sb->link_up;
	bool need_stop = (sb->sta.state != VENICE_FIG_STA_IDLE &&
	    sb->sta.state != VENICE_FIG_STA_STOPPING);
	sb->link_up = false;
	sb->keys_installed = false;
	venice_wpa2_zero(&sb->wpa2);
	venice_fig_sta_begin_stop(&sb->sta);
	if (was_up && sb->ops.link_state) {
		sb->ops.link_state(sb->ops.ctx, false);
	}
	if (need_stop && sb->ops.vdev_stop) {
		(void)sb->ops.vdev_stop(sb->ops.ctx, sb->sta.vdev_id);
	}
	sb->sta.state = VENICE_FIG_STA_IDLE;
	sb->sta.bssid[0] = sb->sta.bssid[1] = sb->sta.bssid[2] = 0u;
	sb->sta.bssid[3] = sb->sta.bssid[4] = sb->sta.bssid[5] = 0u;
	sb->sta.freq_mhz = 0u;
	sb->target_ssid_len = 0u;
	sb->last_error = 0;
	venice_fig_dp_tx_ring_init(&sb->tx_ring, VENICE_FIG_DP_IOVA, sb->radio_epoch, sb->sta.peer_epoch + 1ULL);
	return 0;
}

static inline int
venice_sb_power(struct venice_sta_bridge *sb, bool on)
{
	if (!sb) return VENICE_SB_EINVAL;
	if (!on) {
		(void)venice_sb_leave(sb);
		sb->powered = false;
		return 0;
	}
	sb->powered = true;
	return 0;
}

static inline int
venice_sb_scan(struct venice_sta_bridge *sb, bool passive)
{
	if (!sb || !sb->powered || !sb->radio_ready) {
		return VENICE_SB_ENXIO;
	}
	if (!sb->ops.trigger_scan) {
		return 0;
	}
	return sb->ops.trigger_scan(sb->ops.ctx, passive);
}

static inline int
venice_sb_find_ap(const struct venice_sta_bridge *sb, const uint8_t *ssid,
    uint8_t ssid_len, const uint8_t bssid_opt[6])
{
	if (!sb || !sb->ap_tbl) return -1;
	bool want_bssid = bssid_opt &&
	    (bssid_opt[0] | bssid_opt[1] | bssid_opt[2] |
	     bssid_opt[3] | bssid_opt[4] | bssid_opt[5]) != 0u;
	int best = -1;
	int32_t best_rssi = -1000;
	for (uint32_t i = 0u; i < VENICE_FIG_AP_TABLE_CAP; i++) {
		const struct venice_fig_ap_entry *e = &sb->ap_tbl->entries[i];
		if (!e->used) continue;
		if (e->ssid_len != ssid_len || memcmp(e->ssid_raw, ssid, ssid_len) != 0) continue;
		if (want_bssid && memcmp(e->bssid, bssid_opt, 6u) != 0) continue;
		if (e->rssi_dbm > best_rssi) {
			best_rssi = e->rssi_dbm;
			best = (int)i;
		}
	}
	return best;
}

static inline int
venice_sb_join(struct venice_sta_bridge *sb, const uint8_t *ssid, uint8_t ssid_len,
    const uint8_t bssid_opt[6], int security, const uint8_t pmk[32],
    const uint8_t *pass, uint8_t pass_len, const uint8_t snonce[32])
{
	if (!sb || !ssid || ssid_len == 0u || ssid_len > 32u) {
		return VENICE_SB_EINVAL;
	}
	if (security != VENICE_SB_SEC_OPEN && security != VENICE_SB_SEC_WPA2_PSK) {
		sb->last_error = VENICE_SB_EOPNOTSUPP;
		return VENICE_SB_EOPNOTSUPP;
	}
	if (!sb->powered || !sb->radio_ready || !sb->ap_tbl) {
		sb->last_error = VENICE_SB_ENXIO;
		return VENICE_SB_ENXIO;
	}
	int idx = venice_sb_find_ap(sb, ssid, ssid_len, bssid_opt);
	if (idx < 0) {
		sb->last_error = VENICE_SB_ENOENT;
		return VENICE_SB_ENOENT;
	}
	const struct venice_fig_ap_entry *ap = &sb->ap_tbl->entries[idx];
	/* Reject mismatched security honestly. */
	bool ap_wpa2 = (ap->sec_flags & (VENICE_SEC_WPA2_PSK | VENICE_SEC_WPA2_PSK_SHA256)) != 0u;
	bool ap_priv = (ap->sec_flags & VENICE_SEC_PRIVACY) != 0u;
	if (security == VENICE_SB_SEC_OPEN && ap_priv) {
		sb->last_error = VENICE_SB_EPERM;
		return VENICE_SB_EPERM;
	}
	if (security == VENICE_SB_SEC_WPA2_PSK && !ap_wpa2) {
		sb->last_error = VENICE_SB_EOPNOTSUPP;
		return VENICE_SB_EOPNOTSUPP;
	}
	(void)venice_sb_leave(sb);
	if (security == VENICE_SB_SEC_WPA2_PSK) {
		if (!snonce) {
			sb->last_error = VENICE_SB_EINVAL;
			return VENICE_SB_EINVAL;
		}
		int wrc;
		if (pass && pass_len > 0u) {
			wrc = venice_wpa2_init_psk(&sb->wpa2, ap->bssid, sb->self_mac,
			    ssid, ssid_len, pass, pass_len, snonce);
		} else if (pmk) {
			bool nz = false;
			for (unsigned k = 0u; k < 32u; k++) nz |= (pmk[k] != 0u);
			if (!nz) {
				sb->last_error = VENICE_SB_EINVAL;
				return VENICE_SB_EINVAL;
			}
			wrc = venice_wpa2_init_pmk(&sb->wpa2, ap->bssid, sb->self_mac, pmk, snonce);
		} else {
			sb->last_error = VENICE_SB_EINVAL;
			return VENICE_SB_EINVAL;
		}
		if (wrc != VENICE_WPA2_OK) {
			sb->last_error = VENICE_SB_EINVAL;
			return VENICE_SB_EINVAL;
		}
	}
	memcpy(sb->target_ssid, ssid, ssid_len);
	sb->target_ssid_len = ssid_len;
	sb->security = security;
	sb->rssi_dbm = (int16_t)ap->rssi_dbm;
	sb->sta.state = VENICE_FIG_STA_IDLE;
	sb->sta.auth_mode = (security == VENICE_SB_SEC_WPA2_PSK)
	    ? VENICE_FIG_AUTH_WPA2_PSK : VENICE_FIG_AUTH_OPEN;
	if (venice_fig_sta_on_vdev_started(&sb->sta, ap->bssid, ap->freq_mhz,
	    ap->beacon_interval != 0u ? ap->beacon_interval : 100u, 1u) != 0) {
		venice_wpa2_zero(&sb->wpa2);
		sb->last_error = VENICE_SB_EINVAL;
		return VENICE_SB_EINVAL;
	}
	if (sb->ops.vdev_start) {
		int rc = sb->ops.vdev_start(sb->ops.ctx, sb->sta.vdev_id, ap->freq_mhz, ap->beacon_interval);
		if (rc != 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = rc;
			return rc;
		}
	}
	uint8_t auth_f[64];
	uint16_t alen = venice_dot11_build_auth_req(auth_f, sizeof(auth_f),
	    ap->bssid, sb->self_mac, ++sb->seq_hdr);
	if (alen == 0u || venice_fig_sta_on_auth_sent(&sb->sta) != 0) {
		(void)venice_sb_leave(sb);
		sb->last_error = VENICE_SB_EINVAL;
		return VENICE_SB_EINVAL;
	}
	if (sb->ops.tx_mgmt) {
		int rc = sb->ops.tx_mgmt(sb->ops.ctx, ap->freq_mhz, auth_f, alen);
		if (rc != 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = rc;
			return rc;
		}
	}
	sb->last_error = 0;
	return 0;
}

static inline int
venice_sb_rx_mgmt(struct venice_sta_bridge *sb, const uint8_t *frame, uint16_t len)
{
	if (!sb || !frame || len < 24u) return VENICE_SB_EINVAL;
	if (frame[0] == VENICE_DOT11_FC_DEAUTH) {
		if (sb->sta.state != VENICE_FIG_STA_IDLE && memcmp(frame + 16u, sb->sta.bssid, 6u) == 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = VENICE_SB_ECONNRESET;
			return 0;
		}
		return 0;
	}
	uint16_t status = 0u, aid = 0u;
	if (sb->sta.state == VENICE_FIG_STA_AUTH_SENT &&
	    venice_dot11_parse_auth_resp(frame, len, &status)) {
		if (venice_fig_sta_on_auth_resp(&sb->sta, status) != 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = VENICE_SB_EPERM;
			return VENICE_SB_EPERM;
		}
		static const uint8_t rates[4] = { 0x82u, 0x84u, 0x8bu, 0x96u };
		uint8_t af[160];
		uint16_t afl;
		if (sb->security == VENICE_SB_SEC_WPA2_PSK) {
			afl = venice_dot11_build_assoc_req_rsn(af, sizeof(af), sb->sta.bssid,
			    sb->self_mac, ++sb->seq_hdr, (const char *)sb->target_ssid,
			    sb->target_ssid_len, rates, 4u, false, false, false);
		} else {
			afl = venice_dot11_build_assoc_req(af, sizeof(af), sb->sta.bssid,
			    sb->self_mac, ++sb->seq_hdr, (const char *)sb->target_ssid,
			    sb->target_ssid_len, rates, 4u);
		}
		if (afl == 0u || venice_fig_sta_on_assoc_sent(&sb->sta) != 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = VENICE_SB_EINVAL;
			return VENICE_SB_EINVAL;
		}
		if (sb->ops.tx_mgmt) {
			int rc = sb->ops.tx_mgmt(sb->ops.ctx, sb->sta.freq_mhz, af, afl);
			if (rc != 0) {
				(void)venice_sb_leave(sb);
				sb->last_error = rc;
				return rc;
			}
		}
		return 0;
	}
	if (sb->sta.state == VENICE_FIG_STA_ASSOC_SENT &&
	    venice_dot11_parse_assoc_resp(frame, len, &status, &aid)) {
		if (venice_fig_sta_on_assoc_resp(&sb->sta, status, aid) != 0) {
			(void)venice_sb_leave(sb);
			sb->last_error = VENICE_SB_EPERM;
			return VENICE_SB_EPERM;
		}
		if (sb->ops.peer_assoc) {
			uint32_t pf = venice_p215_assoc_flags(sb->security);
			int rc = sb->ops.peer_assoc(sb->ops.ctx, sb->sta.vdev_id, sb->sta.bssid, pf);
			if (rc != 0) {
				(void)venice_sb_leave(sb);
				sb->last_error = rc;
				return rc;
			}
		}
		if (sb->ops.vdev_up) {
			int rc = sb->ops.vdev_up(sb->ops.ctx, sb->sta.vdev_id, aid, sb->sta.bssid);
			if (rc != 0) {
				(void)venice_sb_leave(sb);
				sb->last_error = rc;
				return rc;
			}
		}
		venice_fig_dp_tx_ring_init(&sb->tx_ring, VENICE_FIG_DP_IOVA,
		    sb->radio_epoch, sb->sta.peer_epoch);
		if (sb->security == VENICE_SB_SEC_OPEN) {
			(void)venice_fig_sta_set_port_open(&sb->sta, true);
			sb->link_up = true;
			if (sb->ops.link_state) sb->ops.link_state(sb->ops.ctx, true);
		} else {
			sb->sta.state = VENICE_FIG_STA_EAPOL_4WAY;
		}
		return 0;
	}
	return VENICE_SB_EINVAL;
}

static inline int
venice_sb_rx_eth(struct venice_sta_bridge *sb, const uint8_t *eth, size_t len)
{
	if (!sb || !eth || len < VENICE_FIG_DP_ETH_MIN || len > VENICE_FIG_DP_ETH_MAX) {
		return VENICE_SB_EINVAL;
	}
	uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	if (et == VENICE_ETHERTYPE_EAPOL) {
		if (sb->security != VENICE_SB_SEC_WPA2_PSK ||
		    (sb->sta.state != VENICE_FIG_STA_ASSOC_OK &&
		     sb->sta.state != VENICE_FIG_STA_EAPOL_4WAY &&
		     sb->sta.state != VENICE_FIG_STA_PORT_OPEN)) {
			return VENICE_SB_EINVAL;
		}
		sb->eapol_rx++;
		uint8_t reply[256], tk[16], gtk[16];
		uint8_t gid = 0u;
		uint16_t rlen = 0u;
		bool ready = false;
		memset(tk, 0, sizeof(tk));
		memset(gtk, 0, sizeof(gtk));
		int rc = venice_wpa2_handle_eapol(&sb->wpa2, eth, len,
		    reply, sizeof(reply), &rlen, tk, gtk, &gid, &ready);
		if (rc != VENICE_WPA2_OK) {
			venice_wpa2_wipe(tk, sizeof(tk));
			venice_wpa2_wipe(gtk, sizeof(gtk));
			sb->last_error = VENICE_SB_EPERM;
			return rc;
		}
		if (ready) {
			if (sb->ops.install_key) {
				int krc = sb->ops.install_key(sb->ops.ctx, sb->sta.bssid,
				    tk, gtk, gid, sb->wpa2.have_gtk);
				if (krc != 0) {
					venice_wpa2_wipe(tk, sizeof(tk));
					venice_wpa2_wipe(gtk, sizeof(gtk));
					sb->last_error = krc;
					return krc;
				}
			}
			sb->keys_installed = true;
		}
		venice_wpa2_wipe(tk, sizeof(tk));
		venice_wpa2_wipe(gtk, sizeof(gtk));
		if (rlen > 0u && sb->ops.tx_eth) {
			int trc = sb->ops.tx_eth(sb->ops.ctx, reply, rlen);
			if (trc != 0) return trc;
			sb->eapol_tx++;
		}
		if (ready) {
			sb->sta.state = VENICE_FIG_STA_PORT_OPEN;
			sb->link_up = true;
			sb->last_error = 0;
			if (sb->ops.link_state) sb->ops.link_state(sb->ops.ctx, true);
		}
		return 0;
	}
	if (!sb->link_up || sb->sta.state != VENICE_FIG_STA_PORT_OPEN) {
		sb->rx_dropped_closed++;
		return VENICE_SB_ENETDOWN;
	}
	if (!venice_fig_ifnet_eth_allowed(eth, len)) {
		return VENICE_SB_EINVAL;
	}
	sb->rx_ok++;
	if (sb->ops.rx_net_input) {
		sb->ops.rx_net_input(sb->ops.ctx, eth, len);
	}
	return 0;
}

static inline int
venice_sb_tx_eth(struct venice_sta_bridge *sb, const uint8_t *eth, size_t len)
{
	if (!sb || !eth) return VENICE_SB_EINVAL;
	int gate = venice_fig_ifnet_tx_gate(&sb->sta, sb->radio_epoch, sb->sta.peer_epoch, eth, len);
	if (gate != 0) return gate;
	if (!sb->link_up) return -100;
	/* The synchronous bridge backend copies the packet into its own
	 * hardware queue under the resident lock. A second unserviced
	 * shadow queue here runs out after 32 sends. Keep both epoch
	 * checks, ordinary-frame validation and real transport errors. */
	if (!venice_fig_dp_eth_type_ok(eth, len, false)) return -22;
	if (sb->tx_ring.radio_epoch != sb->radio_epoch ||
	    sb->tx_ring.peer_epoch != sb->sta.peer_epoch) return -116;
	if (!sb->ops.tx_eth) return VENICE_SB_EOPNOTSUPP;
	int trc = sb->ops.tx_eth(sb->ops.ctx, eth, len);
	if (trc != 0) return trc;
	sb->tx_ok++;
	return 0;
}

static inline int
venice_sb_phase(const struct venice_sta_bridge *sb)
{
	if (!sb || !sb->powered || !sb->radio_ready) return VENICE_SB_PHASE_OFF;
	if (sb->link_up && sb->sta.state == VENICE_FIG_STA_PORT_OPEN) return VENICE_SB_PHASE_JOINED;
	if (sb->sta.state == VENICE_FIG_STA_VDEV_STARTED ||
	    sb->sta.state == VENICE_FIG_STA_AUTH_SENT ||
	    sb->sta.state == VENICE_FIG_STA_AUTH_OK ||
	    sb->sta.state == VENICE_FIG_STA_ASSOC_SENT ||
	    sb->sta.state == VENICE_FIG_STA_ASSOC_OK ||
	    sb->sta.state == VENICE_FIG_STA_EAPOL_4WAY) {
		return VENICE_SB_PHASE_JOINING;
	}
	return VENICE_SB_PHASE_IDLE;
}

#endif /* VENICE_FIG_STA_BRIDGE_H */
