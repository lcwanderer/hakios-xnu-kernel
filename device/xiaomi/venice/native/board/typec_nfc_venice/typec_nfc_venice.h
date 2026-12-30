/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Public freestanding kernel entry points for SM8950 ("venice") Type-C/UCSI/FSA4480 & ST21NFC.
 *
 * Pure opt-in glue module: zero startup/init/sysctl sections, zero float/SIMD, zero dc zva.
 * Default boot (no boot-args): 100% no-op (zero MMIO/I2C/GLINK side effects).
 */
#ifndef HAKIOS_TYPEC_NFC_VENICE_H
#define HAKIOS_TYPEC_NFC_VENICE_H

#include "typec_role_fsa_core.h"
#include "st21nfc_nci_core.h"

struct hakios_typec_iokit_desc {
	uint8_t data_role;         /* 1 = Device (matching lockdownd IOPortTransportState) */
	uint8_t transport_type;    /* 2 = USB2, 3 = USB3 */
	uint8_t active;            /* 1 = connected */
	uint8_t usb_cons_locked;   /* 1 = hard Device lock active */
	uint8_t vbus_source;       /* 0 = Sink only while locked */
	uint8_t reserved[3];
};

struct hakios_nfc_cap_summary {
	uint32_t state;
	uint8_t  nci_version;      /* 0x20 for NCI 2.0 */
	uint8_t  ro_probe_only;    /* 1 = offline/safe mode */
	uint8_t  nfcd_conclave_gated; /* 1 = 24C69 nfcd excluded (_Conclave/MobileGestalt) */
	uint8_t  reserved;
};

extern void hakios_typec_nfc_init(bool usb_cons_enabled);
extern void hakios_typec_set_usb_net_active(bool active);
extern bool hakios_typec_is_host_allowed(void);
extern int  hakios_typec_get_iokit_usb_match(bool is_usb3, struct hakios_typec_iokit_desc *out);
extern int  hakios_typec_handle_glink_rx(const uint8_t *buf, size_t len, enum typec_orientation orient);
extern int  hakios_typec_request_host_role(void);
extern int  hakios_typec_set_ocp_fault(bool active);
extern void hakios_typec_get_state(struct typec_role_ctx *out);

extern int  hakios_nfc_build_next_init_cmd(uint8_t *out, size_t cap, size_t *out_len);
extern int  hakios_nfc_build_rf_deact(uint8_t deact_type, uint8_t *out, size_t cap, size_t *out_len);
extern int  hakios_nfc_handle_i2c_rx(const uint8_t *buf, size_t len);
extern void hakios_nfc_get_state(struct st21nfc_ctx *out);
extern void hakios_nfc_get_capability_summary(struct hakios_nfc_cap_summary *out);

extern void hakios_typec_nfc_quiesce(void);

#endif /* HAKIOS_TYPEC_NFC_VENICE_H */
