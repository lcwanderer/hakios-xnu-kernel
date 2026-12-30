/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) Type-C (pmic_glink/ucsi_glink/dwc3/fsa4480)
 * and ST21NFC (standard NCI 2.0) freestanding kernel module.
 *
 * Strictly offline-verified, zero startup/init/sysctl sections, zero FP/SIMD, zero dc zva.
 * Hardware safety invariant: when usb_cons=1 debug console is active, Type-C role machine
 * stays hard-locked in Device mode and refuses any Host mode or VBUS-sourcing transition.
 */
#include "typec_nfc_venice.h"

static struct typec_role_ctx g_typec_ctx;
static struct st21nfc_ctx    g_nfc_ctx;
static bool                  g_initialized;
static bool                  g_usb_net_active;

static inline void
copy_bytes(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0; i < n; i++) {
		d[i] = s[i];
	}
}

void
hakios_typec_nfc_init(bool usb_cons_enabled)
{
	g_usb_net_active = false;
	typec_role_init(&g_typec_ctx, usb_cons_enabled);
	st21nfc_init_ctx(&g_nfc_ctx);
	g_initialized = true;
}

void
hakios_typec_set_usb_net_active(bool active)
{
	if (!g_initialized) {
		hakios_typec_nfc_init(true);
	}
	g_usb_net_active = active;
	if (active) {
		/* Hard Device-role lock whenever usb_net is active (never sever live NCM). */
		g_typec_ctx.usb_cons_locked = true;
		typec_quiesce(&g_typec_ctx);
	}
}

bool
hakios_typec_is_host_allowed(void)
{
	if (!g_initialized) {
		return false;
	}
	return !g_typec_ctx.usb_cons_locked && !g_usb_net_active && !g_typec_ctx.ocp_fault;
}

int
hakios_typec_get_iokit_usb_match(bool is_usb3, struct hakios_typec_iokit_desc *out)
{
	if (out == NULL) {
		return TYPEC_ERR_NULL;
	}
	if (!g_initialized) {
		hakios_typec_nfc_init(true);
	}
	out->data_role = (g_typec_ctx.data_role == TYPEC_ROLE_DEVICE) ? 1u : 2u;
	out->transport_type = is_usb3 ? 3u : 2u; /* matches 24C69 lockdownd IOPortTransportState */
	out->active = (g_typec_ctx.connected || g_typec_ctx.usb_cons_locked || g_usb_net_active) ? 1u : 0u;
	out->usb_cons_locked = (g_typec_ctx.usb_cons_locked || g_usb_net_active) ? 1u : 0u;
	out->vbus_source = g_typec_ctx.last_plan.vbus_source_enable ? 1u : 0u;
	out->reserved[0] = 0u;
	out->reserved[1] = 0u;
	out->reserved[2] = 0u;
	return TYPEC_OK;
}

int
hakios_typec_handle_glink_rx(const uint8_t *buf, size_t len, enum typec_orientation orient)
{
	if (!g_initialized) {
		typec_role_init(&g_typec_ctx, true); /* fail-safe: default Device-locked */
		g_initialized = true;
	}
	struct pmic_glink_decoded dec;
	int rc = pglink_decode_msg(buf, len, &dec);
	if (rc != PGLINK_OK) {
		return rc;
	}
	if (dec.kind == PGLINK_MSG_UCSI_READ_RSP) {
		uint32_t cci = pglink_get_le32(dec.ucsi_data + UCSI_OFF_CCI);
		uint32_t msg_in_len = UCSI_CCI_LENGTH(cci);
		if ((cci & UCSI_CCI_COMMAND_COMPLETE) != 0u &&
		    msg_in_len > (UCSI_OFF_MESSAGE_OUT - UCSI_OFF_MESSAGE_IN)) {
			return PGLINK_ERR_LEN;
		}
		if ((cci & UCSI_CCI_COMMAND_COMPLETE) != 0u && msg_in_len >= 9u) {
			struct ucsi_connector_status st;
			rc = ucsi_parse_connector_status(dec.ucsi_data + UCSI_OFF_MESSAGE_IN,
			    msg_in_len, &st);
			if (rc != PGLINK_OK) {
				return rc;
			}
			return typec_apply_connector_status(&g_typec_ctx, &st, orient);
		}
		return TYPEC_OK;
	}
	if (dec.kind == PGLINK_MSG_ALTMODE_NOTIFY) {
		return typec_apply_altmode_event(&g_typec_ctx, &dec.altmode);
	}
	return TYPEC_OK;
}

int
hakios_typec_request_host_role(void)
{
	if (!g_initialized) {
		typec_role_init(&g_typec_ctx, true);
		g_initialized = true;
	}
	if (g_usb_net_active) {
		g_typec_ctx.usb_cons_locked = true;
		g_typec_ctx.blocked_host_switches++;
		return TYPEC_ERR_CONSOLE_LOCKED;
	}
	return typec_request_host_role(&g_typec_ctx);
}

int
hakios_typec_set_ocp_fault(bool active)
{
	if (!g_initialized) {
		typec_role_init(&g_typec_ctx, true);
		g_initialized = true;
	}
	return typec_handle_ocp_fault(&g_typec_ctx, active);
}

void
hakios_typec_get_state(struct typec_role_ctx *out)
{
	if (out == NULL) {
		return;
	}
	copy_bytes(out, &g_typec_ctx, sizeof(*out));
}

int
hakios_nfc_build_next_init_cmd(uint8_t *out, size_t cap, size_t *out_len)
{
	if (!g_initialized) {
		hakios_typec_nfc_init(true);
	}
	switch (g_nfc_ctx.state) {
	case ST21NFC_STATE_OFF:
	case ST21NFC_STATE_STANDBY:
		return st21nfc_build_core_reset(&g_nfc_ctx, true, out, cap, out_len);
	case ST21NFC_STATE_INIT_READY:
		return st21nfc_build_core_init_v2(&g_nfc_ctx, out, cap, out_len);
	case ST21NFC_STATE_DISCOVER_MAP_READY:
		return st21nfc_build_discover_map(&g_nfc_ctx, out, cap, out_len);
	case ST21NFC_STATE_DISCOVER_READY:
		return st21nfc_build_discover(&g_nfc_ctx, out, cap, out_len);
	default:
		return NCI_ERR_STATE;
	}
}

int
hakios_nfc_build_rf_deact(uint8_t deact_type, uint8_t *out, size_t cap, size_t *out_len)
{
	if (out == NULL || out_len == NULL) {
		return NCI_ERR_NULL;
	}
	if (cap < 4u) {
		return NCI_ERR_OVERFLOW;
	}
	if (deact_type > 3u) {
		return NCI_ERR_LEN;
	}
	/* NCI 2.0 RF_DEACTIVATE_CMD: GID=0x01 (RF), OID=0x06, len=1, type */
	out[0] = 0x21u;
	out[1] = 0x06u;
	out[2] = 0x01u;
	out[3] = deact_type;
	*out_len = 4u;
	return NCI_OK;
}

void
hakios_nfc_get_capability_summary(struct hakios_nfc_cap_summary *out)
{
	if (out == NULL) {
		return;
	}
	out->state = (uint32_t)g_nfc_ctx.state;
	out->nci_version = 0x20u;
	out->ro_probe_only = 1u;
	/* In iOS 24C69, com.apple.nfcd is excluded by _Conclave/MobileGestalt nfc=false. */
	out->nfcd_conclave_gated = 1u;
	out->reserved = 0u;
}

int
hakios_nfc_handle_i2c_rx(const uint8_t *buf, size_t len)
{
	if (!g_initialized) {
		hakios_typec_nfc_init(true);
	}
	return st21nfc_handle_rx(&g_nfc_ctx, buf, len);
}

void
hakios_nfc_get_state(struct st21nfc_ctx *out)
{
	if (out == NULL) {
		return;
	}
	copy_bytes(out, &g_nfc_ctx, sizeof(*out));
}

void
hakios_typec_nfc_quiesce(void)
{
	if (!g_initialized) {
		return;
	}
	typec_quiesce(&g_typec_ctx);
	st21nfc_quiesce(&g_nfc_ctx);
}
