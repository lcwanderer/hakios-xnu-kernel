/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Wi-Fi join-window BLE scan pause/resume state machine for bt_host_v15.
 * Pure inline helpers: <stdbool.h>, <stdint.h>, <string.h> only.
 * Zero MMIO, zero locks, zero heap allocation, zero float/SIMD.
 */
#ifndef VENICE_BT_WIFI_COEX_H
#define VENICE_BT_WIFI_COEX_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define VENICE_BT_WCOEX_NONE        0u
#define VENICE_BT_WCOEX_WAIT_PAUSE  1u
#define VENICE_BT_WCOEX_WAIT_RPAR   2u
#define VENICE_BT_WCOEX_WAIT_RESUME 3u

#define VENICE_BT_WCOEX_MAX_HOLD_NS (15000ULL * 1000000ULL)
#define VENICE_BT_WCOEX_CMD_TMO_NS  (2000ULL * 1000000ULL)

#define VENICE_BT_WCOEX_RX_PASS      0
#define VENICE_BT_WCOEX_RX_ABSORB    1
#define VENICE_BT_WCOEX_RX_SEND_NEXT 2

struct venice_bt_wifi_coex {
	bool paused;
	bool saved_want_enable;
	bool saved_params_dirty;
	uint8_t pending;
	uint8_t saved_params_cmd[24];
	unsigned saved_params_len;
	uint8_t saved_enable_cmd[10];
	unsigned saved_enable_len;
	uint64_t cmd_started_ns;
	uint32_t pause_cnt;
	uint32_t resume_cnt;
	uint32_t defer_fe3a_cnt;
};

static inline void
venice_bt_wcoex_save_scan(struct venice_bt_wifi_coex *wc,
    const uint8_t *params_cmd, unsigned params_len,
    const uint8_t *enable_cmd, unsigned enable_len,
    bool want_enable)
{
	if (!wc) {
		return;
	}
	if (!want_enable) {
		wc->saved_want_enable = false;
		wc->saved_params_dirty = false;
		if (enable_cmd && enable_len > 0u && enable_len <= sizeof(wc->saved_enable_cmd)) {
			memcpy(wc->saved_enable_cmd, enable_cmd, enable_len);
			wc->saved_enable_len = enable_len;
		} else {
			wc->saved_enable_len = 0u;
		}
		return;
	}
	if (params_cmd && params_len > 0u && params_len <= sizeof(wc->saved_params_cmd)) {
		memcpy(wc->saved_params_cmd, params_cmd, params_len);
		wc->saved_params_len = params_len;
		if (wc->paused) {
			wc->saved_params_dirty = true;
		}
	}
	if (enable_cmd && enable_len > 0u && enable_len <= sizeof(wc->saved_enable_cmd)) {
		memcpy(wc->saved_enable_cmd, enable_cmd, enable_len);
		wc->saved_enable_len = enable_len;
		wc->saved_want_enable = true;
	}
}

static inline bool
venice_bt_wcoex_want_pause(bool req_active, uint64_t req_started_ns, uint64_t now_ns)
{
	if (!req_active) {
		return false;
	}
	if (now_ns < req_started_ns) {
		return false;
	}
	return (now_ns - req_started_ns) < VENICE_BT_WCOEX_MAX_HOLD_NS;
}

static inline unsigned
venice_bt_wcoex_next_tx(struct venice_bt_wifi_coex *wc, bool want_pause,
    bool le_scan_enabled, uint8_t *out_cmd, unsigned out_cap)
{
	if (!wc || !out_cmd || wc->pending != VENICE_BT_WCOEX_NONE) {
		return 0u;
	}
	if (want_pause && !wc->paused && le_scan_enabled) {
		if (out_cap < 10u) {
			return 0u;
		}
		memset(out_cmd, 0, 10u);
		out_cmd[0] = 0x01u; /* BT_H4_COMMAND */
		out_cmd[1] = 0x42u; /* 0x2042 LE Set Extended Scan Enable */
		out_cmd[2] = 0x20u;
		out_cmd[3] = 6u;
		wc->pending = VENICE_BT_WCOEX_WAIT_PAUSE;
		return 10u;
	}
	if (!want_pause && wc->paused) {
		if (!wc->saved_want_enable || wc->saved_enable_len == 0u) {
			wc->paused = false;
			wc->saved_params_dirty = false;
			return 0u;
		}
		if (wc->saved_params_dirty && wc->saved_params_len > 0u) {
			if (out_cap < wc->saved_params_len) {
				return 0u;
			}
			memcpy(out_cmd, wc->saved_params_cmd, wc->saved_params_len);
			wc->pending = VENICE_BT_WCOEX_WAIT_RPAR;
			return wc->saved_params_len;
		}
		if (out_cap < wc->saved_enable_len) {
			return 0u;
		}
		memcpy(out_cmd, wc->saved_enable_cmd, wc->saved_enable_len);
		wc->pending = VENICE_BT_WCOEX_WAIT_RESUME;
		return wc->saved_enable_len;
	}
	return 0u;
}

static inline int
venice_bt_wcoex_on_rx(struct venice_bt_wifi_coex *wc, const uint8_t *rx,
    unsigned rx_len, bool *le_scan_enabled_io, uint8_t *next_cmd,
    unsigned next_cap, unsigned *next_len_out, uint8_t *log_act_out,
    uint8_t *log_st_out)
{
	uint16_t op;
	uint8_t st;

	if (next_len_out) {
		*next_len_out = 0u;
	}
	if (log_act_out) {
		*log_act_out = 0u;
	}
	if (log_st_out) {
		*log_st_out = 0u;
	}
	if (!wc || !rx || wc->pending == VENICE_BT_WCOEX_NONE ||
	    rx_len < 7u || rx[0] != 0x04u) {
		return VENICE_BT_WCOEX_RX_PASS;
	}
	if (rx[1] == 0x0eu) {
		op = (uint16_t)(rx[4] | ((unsigned)rx[5] << 8));
		st = rx[6];
	} else if (rx[1] == 0x0fu) {
		op = (uint16_t)(rx[5] | ((unsigned)rx[6] << 8));
		st = rx[3];
	} else {
		return VENICE_BT_WCOEX_RX_PASS;
	}

	switch (wc->pending) {
	case VENICE_BT_WCOEX_WAIT_PAUSE:
		if (op != 0x2042u) {
			return VENICE_BT_WCOEX_RX_PASS;
		}
		if (le_scan_enabled_io) {
			*le_scan_enabled_io = false;
		}
		wc->paused = true;
		wc->pending = VENICE_BT_WCOEX_NONE;
		wc->cmd_started_ns = 0u;
		wc->pause_cnt++;
		if (log_act_out) {
			*log_act_out = 1u;
		}
		if (log_st_out) {
			*log_st_out = st;
		}
		return VENICE_BT_WCOEX_RX_ABSORB;

	case VENICE_BT_WCOEX_WAIT_RPAR:
		if (op != 0x2041u) {
			return VENICE_BT_WCOEX_RX_PASS;
		}
		wc->saved_params_dirty = false;
		if (st == 0x00u && wc->saved_enable_len > 0u &&
		    next_cmd && next_cap >= wc->saved_enable_len) {
			memcpy(next_cmd, wc->saved_enable_cmd, wc->saved_enable_len);
			if (next_len_out) {
				*next_len_out = wc->saved_enable_len;
			}
			wc->pending = VENICE_BT_WCOEX_WAIT_RESUME;
			return VENICE_BT_WCOEX_RX_SEND_NEXT;
		}
		wc->paused = false;
		wc->pending = VENICE_BT_WCOEX_NONE;
		wc->cmd_started_ns = 0u;
		if (log_act_out) {
			*log_act_out = 2u;
		}
		if (log_st_out) {
			*log_st_out = st;
		}
		return VENICE_BT_WCOEX_RX_ABSORB;

	case VENICE_BT_WCOEX_WAIT_RESUME:
		if (op != 0x2042u) {
			return VENICE_BT_WCOEX_RX_PASS;
		}
		if ((st == 0x00u || st == 0x0cu) && le_scan_enabled_io) {
			*le_scan_enabled_io = true;
		}
		wc->paused = false;
		wc->pending = VENICE_BT_WCOEX_NONE;
		wc->cmd_started_ns = 0u;
		wc->resume_cnt++;
		if (log_act_out) {
			*log_act_out = 2u;
		}
		if (log_st_out) {
			*log_st_out = st;
		}
		return VENICE_BT_WCOEX_RX_ABSORB;

	default:
		wc->pending = VENICE_BT_WCOEX_NONE;
		wc->cmd_started_ns = 0u;
		return VENICE_BT_WCOEX_RX_PASS;
	}
}

static inline void
venice_bt_wcoex_expire(struct venice_bt_wifi_coex *wc, uint64_t now_ns)
{
	if (!wc || wc->pending == VENICE_BT_WCOEX_NONE || wc->cmd_started_ns == 0u) {
		return;
	}
	if (now_ns < wc->cmd_started_ns ||
	    (now_ns - wc->cmd_started_ns) >= VENICE_BT_WCOEX_CMD_TMO_NS) {
		wc->pending = VENICE_BT_WCOEX_NONE;
		wc->cmd_started_ns = 0u;
	}
}

#endif /* VENICE_BT_WIFI_COEX_H */
