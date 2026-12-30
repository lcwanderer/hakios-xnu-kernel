/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) USB Type-C role, orientation, DP Alt-Mode,
 * FSA4480 analog audio/AUX switch, and DWC3 Host/Device role-switch state machine.
 *
 * CRITICAL SAFETY INVARIANT:
 *   When usb_cons=1 (debug serial console active), the state machine is HARD-LOCKED
 *   in DEVICE mode. ANY UCSI/PD/user request to enter HOST mode or source VBUS is
 *   strictly denied so the USB CDC-ACM debug console can NEVER be severed.
 *
 * Follows mainline Linux:
 *   - drivers/usb/typec/ucsi/ucsi.c + ucsi_glink.c
 *   - drivers/usb/typec/mux/fsa4480.c (i2c13@1980000, addr 0x42, qupv3_id_3)
 *   - drivers/usb/dwc3/drd.c (a600000.dwc3, PRTCAPDIR Device=2 / Host=1)
 */
#ifndef HAKIOS_TYPEC_ROLE_FSA_CORE_H
#define HAKIOS_TYPEC_ROLE_FSA_CORE_H

#include "typec_pmic_glink_core.h"

/* ---- DT-verified hardware constants (vendor_boot-0-merged.dts) ---- */
#define VENICE_FSA4480_I2C_BUS_BASE      UINT64_C(0x01980000) /* i2c13 / qupv3_id_3 */
#define VENICE_FSA4480_I2C_ADDR          0x42u
#define VENICE_FSA4480_BUS_HZ            400000u              /* clock-frequency = <0x61a80> */
#define VENICE_FSA4480_GIC_ESPI          437u                 /* 0x1b5 */

#define VENICE_DWC3_BASE_PHYS            UINT64_C(0x0a600000)
#define VENICE_DWC3_GCTL                 UINT32_C(0xc110)
#define VENICE_DWC3_GCTL_PRTCAP_MASK     UINT32_C(0x00003000)
#define VENICE_DWC3_GCTL_PRTCAP_HOST     UINT32_C(0x00001000)
#define VENICE_DWC3_GCTL_PRTCAP_DEVICE   UINT32_C(0x00002000)
#define VENICE_EUSB2_REP_PPID            0x07fdu              /* spmi1 sid=7 periph=0xfd */
#define VENICE_EUSB2_REP_MODE_DEVICE     0x40u                /* 0xfde8 / 0xfded */
#define VENICE_EUSB2_REP_MODE_HOST       0x00u
#define VENICE_OTG_OCP_GPIO              177u                 /* mca_otg_mon tlmm 0xb1 active-low */

/* ---- FSA4480 register map (mainline drivers/usb/typec/mux/fsa4480.c) ---- */
#define FSA4480_DEVICE_ID                0x00u
#define FSA4480_SWITCH_ENABLE            0x04u
#define FSA4480_SWITCH_SELECT            0x05u
#define FSA4480_SWITCH_STATUS0           0x06u
#define FSA4480_SWITCH_STATUS1           0x07u
#define FSA4480_SLOW_L                   0x08u
#define FSA4480_SLOW_R                   0x09u
#define FSA4480_SLOW_MIC                 0x0au
#define FSA4480_SLOW_SENSE               0x0bu
#define FSA4480_SLOW_GND                 0x0cu
#define FSA4480_DELAY_L_R                0x0du
#define FSA4480_DELAY_L_MIC              0x0eu
#define FSA4480_DELAY_L_SENSE            0x0fu
#define FSA4480_DELAY_L_AGND             0x10u
#define FSA4480_RESET                    0x12u
#define FSA4480_ENABLE                   0x1eu

/* FSA4480 SWITCH_ENABLE (0x04) & SWITCH_SELECT (0x05) bits */
#define FSA4480_EN_DEVICE                0x80u
#define FSA4480_EN_DN_DP                 0x18u
#define FSA4480_EN_AUDIO_L_R             0x06u
#define FSA4480_EN_GSBU_MIC_AGND         0x01u
#define FSA4480_EN_ALL_USB               (FSA4480_EN_DEVICE | FSA4480_EN_DN_DP) /* 0x98 */
#define FSA4480_EN_ALL_AUDIO             (FSA4480_EN_DEVICE | 0x1fu)            /* 0x9f */
#define FSA4480_EN_ALL_DP_AUX            (FSA4480_EN_DEVICE | 0x60u)            /* 0xe0 */

#define FSA4480_SEL_USB                  0x18u /* DN1/DP1 connected to common */
#define FSA4480_SEL_AUDIO_CC1            0x00u /* L/R + MIC=SBU1, AGND=SBU2 */
#define FSA4480_SEL_AUDIO_CC2            0x07u /* L/R + MIC=SBU2, AGND=SBU1 */
#define FSA4480_SEL_AUX_NORMAL           0x20u /* SBU1=AUX_P, SBU2=AUX_N */
#define FSA4480_SEL_AUX_REVERSE          0x40u /* SBU1=AUX_N, SBU2=AUX_P */

/* ---- Error codes ---- */
#define TYPEC_OK                         0
#define TYPEC_ERR_NULL                   (-1)
#define TYPEC_ERR_ARG                    (-2)
#define TYPEC_ERR_CONSOLE_LOCKED         (-3) /* usb_cons=1 hard Device lock rejected Host switch */
#define TYPEC_ERR_OCP_FAULT              (-4) /* mca_otg_mon overcurrent protection tripped */
#define TYPEC_ERR_IO                     (-5)

enum typec_orientation {
	TYPEC_ORIENT_NONE = 0,
	TYPEC_ORIENT_NORMAL = 1,   /* CC1 */
	TYPEC_ORIENT_REVERSE = 2,  /* CC2 */
};

enum typec_data_role {
	TYPEC_ROLE_NONE = 0,
	TYPEC_ROLE_DEVICE = 1,     /* UFP (default / locked when usb_cons=1) */
	TYPEC_ROLE_HOST = 2,       /* DFP (xHCI Host for OTG flash drives) */
};

enum typec_power_role {
	TYPEC_PWR_SINK = 0,
	TYPEC_PWR_SOURCE = 1,
};

enum typec_mode {
	TYPEC_MODE_DISCONNECTED = 0,
	TYPEC_MODE_USB_DEVICE,
	TYPEC_MODE_USB_HOST,
	TYPEC_MODE_AUDIO_ACCESSORY,
	TYPEC_MODE_DEBUG_ACCESSORY,
	TYPEC_MODE_DP_ALT,
};

enum fsa4480_route {
	FSA4480_ROUTE_OPEN = 0,
	FSA4480_ROUTE_USB,
	FSA4480_ROUTE_AUDIO_CC1,
	FSA4480_ROUTE_AUDIO_CC2,
	FSA4480_ROUTE_DP_AUX_NORMAL,
	FSA4480_ROUTE_DP_AUX_REVERSE,
};

/* DWC3 role-switch transition plan (executed by platform glue or standalone xHCI bring-up) */
struct dwc3_role_plan {
	bool     requires_quiesce_gadget;
	bool     requires_stop_xhci;
	bool     vbus_source_enable;
	uint32_t gctl_prtcap_target;       /* PRTCAP_DEVICE or PRTCAP_HOST */
	uint8_t  repeater_mode_target;     /* 0x40 (Device) or 0x00 (Host) */
	bool     enable_usb3_phy_dp_mux;
	uint8_t  dp_lane_count;            /* 0, 2, or 4 */
	uint8_t  storage_stack_ready;      /* 1 = xHCI -> FSKit exfat/msdos -> Files.app path */
};

/* Abstract I2C write callback for FSA4480 register programming */
struct fsa4480_reg_op {
	uint8_t reg;
	uint8_t val;
};

struct fsa4480_state {
	enum fsa4480_route route;
	uint8_t            reg_enable;
	uint8_t            reg_select;
	bool               initialized;
	uint32_t           transitions;
};

struct typec_role_ctx {
	bool                   usb_cons_locked;     /* TRUE when usb_cons=1: HARD DEVICE LOCK */
	bool                   connected;
	bool                   ocp_fault;
	bool                   pd_contract;
	bool                   dp_hpd;
	uint8_t                dp_pin_assign;
	uint32_t               rdo;
	enum typec_orientation orientation;
	enum typec_data_role   data_role;
	enum typec_power_role  power_role;
	enum typec_mode        mode;
	struct fsa4480_state   fsa;
	struct dwc3_role_plan  last_plan;
	uint32_t               blocked_host_switches;
	uint32_t               role_switches;
	uint32_t               ocp_cutoffs;
	uint32_t               altmode_events;
};

static inline void
fsa4480_init_state(struct fsa4480_state *fsa)
{
	fsa->route = FSA4480_ROUTE_USB;
	fsa->reg_enable = FSA4480_EN_ALL_USB;
	fsa->reg_select = FSA4480_SEL_USB;
	fsa->initialized = true;
	fsa->transitions = 0u;
}

static inline int
fsa4480_compute_route(struct fsa4480_state *fsa, enum fsa4480_route route,
    struct fsa4480_reg_op *ops, size_t max_ops, size_t *out_ops)
{
	if (fsa == NULL || ops == NULL || out_ops == NULL) {
		return TYPEC_ERR_NULL;
	}
	if (max_ops < 2u) {
		return TYPEC_ERR_ARG;
	}

	uint8_t sel = FSA4480_SEL_USB;
	uint8_t en = FSA4480_EN_ALL_USB;

	switch (route) {
	case FSA4480_ROUTE_OPEN:
		sel = 0x00u;
		en = 0x00u;
		break;
	case FSA4480_ROUTE_USB:
		sel = FSA4480_SEL_USB;
		en = FSA4480_EN_ALL_USB;
		break;
	case FSA4480_ROUTE_AUDIO_CC1:
		sel = FSA4480_SEL_AUDIO_CC1;
		en = FSA4480_EN_ALL_AUDIO;
		break;
	case FSA4480_ROUTE_AUDIO_CC2:
		sel = FSA4480_SEL_AUDIO_CC2;
		en = FSA4480_EN_ALL_AUDIO;
		break;
	case FSA4480_ROUTE_DP_AUX_NORMAL:
		sel = FSA4480_SEL_USB | FSA4480_SEL_AUX_NORMAL;
		en = FSA4480_EN_ALL_USB | FSA4480_EN_ALL_DP_AUX;
		break;
	case FSA4480_ROUTE_DP_AUX_REVERSE:
		sel = FSA4480_SEL_USB | FSA4480_SEL_AUX_REVERSE;
		en = FSA4480_EN_ALL_USB | FSA4480_EN_ALL_DP_AUX;
		break;
	default:
		return TYPEC_ERR_ARG;
	}

	/* Safe break-before-make order: disable/select then enable */
	ops[0].reg = FSA4480_SWITCH_SELECT;
	ops[0].val = sel;
	ops[1].reg = FSA4480_SWITCH_ENABLE;
	ops[1].val = en;
	*out_ops = 2u;

	if (fsa->route != route) {
		fsa->transitions++;
	}
	fsa->route = route;
	fsa->reg_select = sel;
	fsa->reg_enable = en;
	fsa->initialized = true;
	return TYPEC_OK;
}

static inline void
typec_role_init(struct typec_role_ctx *ctx, bool usb_cons_enabled)
{
	uint8_t *p = (uint8_t *)ctx;
	for (size_t i = 0; i < sizeof(*ctx); i++) {
		p[i] = 0u;
	}
	ctx->usb_cons_locked = usb_cons_enabled;
	ctx->orientation = TYPEC_ORIENT_NONE;
	/* When usb_cons=1, boot immediately locked in Device mode; otherwise default Device safe. */
	ctx->data_role = TYPEC_ROLE_DEVICE;
	ctx->power_role = TYPEC_PWR_SINK;
	ctx->mode = usb_cons_enabled ? TYPEC_MODE_USB_DEVICE : TYPEC_MODE_DISCONNECTED;
	fsa4480_init_state(&ctx->fsa);
	ctx->last_plan.gctl_prtcap_target = VENICE_DWC3_GCTL_PRTCAP_DEVICE;
	ctx->last_plan.repeater_mode_target = VENICE_EUSB2_REP_MODE_DEVICE;
	ctx->last_plan.vbus_source_enable = false;
	ctx->last_plan.storage_stack_ready = 0u;
}

static inline void
typec_build_device_plan(struct dwc3_role_plan *plan, bool stop_xhci)
{
	plan->requires_quiesce_gadget = false;
	plan->requires_stop_xhci = stop_xhci;
	plan->vbus_source_enable = false;
	plan->gctl_prtcap_target = VENICE_DWC3_GCTL_PRTCAP_DEVICE;
	plan->repeater_mode_target = VENICE_EUSB2_REP_MODE_DEVICE;
	plan->enable_usb3_phy_dp_mux = false;
	plan->dp_lane_count = 0u;
	plan->storage_stack_ready = 0u;
}

static inline void
typec_build_host_plan(struct dwc3_role_plan *plan, bool quiesce_gadget)
{
	plan->requires_quiesce_gadget = quiesce_gadget;
	plan->requires_stop_xhci = false;
	plan->vbus_source_enable = true;
	plan->gctl_prtcap_target = VENICE_DWC3_GCTL_PRTCAP_HOST;
	plan->repeater_mode_target = VENICE_EUSB2_REP_MODE_HOST;
	plan->enable_usb3_phy_dp_mux = false;
	plan->dp_lane_count = 0u;
	/* Plan target: standalone xHCI Host -> FSKit exfat/msdos -> Files.app */
	plan->storage_stack_ready = 1u;
}

static inline int
typec_apply_connector_status(struct typec_role_ctx *ctx,
    const struct ucsi_connector_status *st,
    enum typec_orientation orient)
{
	if (ctx == NULL || st == NULL) {
		return TYPEC_ERR_NULL;
	}
	if (orient > TYPEC_ORIENT_REVERSE) {
		return TYPEC_ERR_ARG;
	}

	struct fsa4480_reg_op ops[2];
	size_t nops = 0u;
	bool was_host = (ctx->data_role == TYPEC_ROLE_HOST);
	bool was_device = (ctx->data_role == TYPEC_ROLE_DEVICE);

	ctx->connected = st->connected;
	ctx->pd_contract = (st->pwr_opmode == UCSI_PWR_OPMODE_PD);
	ctx->rdo = st->rdo;
	if (st->connected && orient != TYPEC_ORIENT_NONE) {
		ctx->orientation = orient;
	} else if (!st->connected) {
		ctx->orientation = TYPEC_ORIENT_NONE;
	}

	if (!st->connected) {
		ctx->dp_hpd = false;
		ctx->dp_pin_assign = 0u;
		ctx->ocp_fault = false;
		ctx->power_role = TYPEC_PWR_SINK;
		/* Always return controller safely to Device mode on detach. */
		ctx->data_role = TYPEC_ROLE_DEVICE;
		ctx->mode = ctx->usb_cons_locked ? TYPEC_MODE_USB_DEVICE : TYPEC_MODE_DISCONNECTED;
		typec_build_device_plan(&ctx->last_plan, was_host);
		(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
		if (was_host) {
			ctx->role_switches++;
		}
		return TYPEC_OK;
	}

	if (st->partner_type == UCSI_PARTNER_AUDIO_ACCESSORY) {
		if (ctx->usb_cons_locked) {
			/* Keep USB data path wired if usb_cons=1 debug console is active. */
			ctx->blocked_host_switches++;
			ctx->data_role = TYPEC_ROLE_DEVICE;
			ctx->power_role = TYPEC_PWR_SINK;
			ctx->mode = TYPEC_MODE_USB_DEVICE;
			typec_build_device_plan(&ctx->last_plan, false);
			(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
			return TYPEC_ERR_CONSOLE_LOCKED;
		}
		enum fsa4480_route r = (ctx->orientation == TYPEC_ORIENT_REVERSE) ?
		    FSA4480_ROUTE_AUDIO_CC2 : FSA4480_ROUTE_AUDIO_CC1;
		ctx->power_role = TYPEC_PWR_SINK;
		ctx->data_role = TYPEC_ROLE_NONE;
		ctx->mode = TYPEC_MODE_AUDIO_ACCESSORY;
		typec_build_device_plan(&ctx->last_plan, was_host);
		(void)fsa4480_compute_route(&ctx->fsa, r, ops, 2u, &nops);
		return TYPEC_OK;
	}

	if (st->partner_type == UCSI_PARTNER_DEBUG_ACCESSORY) {
		ctx->data_role = TYPEC_ROLE_DEVICE;
		ctx->power_role = TYPEC_PWR_SINK;
		ctx->mode = TYPEC_MODE_DEBUG_ACCESSORY;
		typec_build_device_plan(&ctx->last_plan, was_host);
		(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
		return TYPEC_OK;
	}

	/* Partner is UFP (e.g., USB flash drive / hub / keyboard) -> Host mode requested. */
	if (st->partner_type == UCSI_PARTNER_UFP || st->partner_type == UCSI_PARTNER_CABLE_UFP) {
		if (ctx->usb_cons_locked) {
			/* HARD DEVICE LOCK: NEVER switch to Host mode when usb_cons=1! */
			ctx->blocked_host_switches++;
			ctx->data_role = TYPEC_ROLE_DEVICE;
			ctx->power_role = TYPEC_PWR_SINK;
			ctx->mode = TYPEC_MODE_USB_DEVICE;
			typec_build_device_plan(&ctx->last_plan, false);
			(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
			return TYPEC_ERR_CONSOLE_LOCKED;
		}
		if (ctx->ocp_fault) {
			ctx->data_role = TYPEC_ROLE_DEVICE;
			ctx->power_role = TYPEC_PWR_SINK;
			ctx->mode = TYPEC_MODE_DISCONNECTED;
			typec_build_device_plan(&ctx->last_plan, was_host);
			(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_OPEN, ops, 2u, &nops);
			return TYPEC_ERR_OCP_FAULT;
		}
		ctx->data_role = TYPEC_ROLE_HOST;
		ctx->power_role = st->pwr_dir_source ? TYPEC_PWR_SOURCE : TYPEC_PWR_SINK;
		ctx->mode = TYPEC_MODE_USB_HOST;
		typec_build_host_plan(&ctx->last_plan, was_device);
		(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
		if (!was_host) {
			ctx->role_switches++;
		}
		return TYPEC_OK;
	}

	/* Default: Partner is DFP (PC / charger) or unspecified -> Device mode (UFP). */
	ctx->data_role = TYPEC_ROLE_DEVICE;
	ctx->power_role = TYPEC_PWR_SINK;
	ctx->mode = TYPEC_MODE_USB_DEVICE;
	typec_build_device_plan(&ctx->last_plan, was_host);
	(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
	if (was_host) {
		ctx->role_switches++;
	}
	return TYPEC_OK;
}

static inline int
typec_apply_altmode_event(struct typec_role_ctx *ctx, const struct altmode_glink_event *ev)
{
	if (ctx == NULL || ev == NULL) {
		return TYPEC_ERR_NULL;
	}
	if (ev->port_index != 0u || ev->orientation > 2u) {
		return TYPEC_ERR_ARG;
	}
	ctx->altmode_events++;

	struct fsa4480_reg_op ops[2];
	size_t nops = 0u;

	if (ev->svid != USB_TYPEC_DP_SID) {
		return TYPEC_OK;
	}
	if (ev->mode == 0u) {
		/* Exit DP Alt-Mode */
		ctx->dp_hpd = false;
		ctx->dp_pin_assign = 0u;
		ctx->last_plan.enable_usb3_phy_dp_mux = false;
		ctx->last_plan.dp_lane_count = 0u;
		if (ctx->mode == TYPEC_MODE_DP_ALT) {
			ctx->mode = (ctx->data_role == TYPEC_ROLE_HOST) ?
			    TYPEC_MODE_USB_HOST : TYPEC_MODE_USB_DEVICE;
		}
		(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
		return TYPEC_OK;
	}

	if (ctx->usb_cons_locked) {
		/* Keep USB2/console lock untouched; allow telemetry record only. */
		ctx->blocked_host_switches++;
		return TYPEC_ERR_CONSOLE_LOCKED;
	}

	ctx->orientation = (enum typec_orientation)ev->orientation;
	ctx->dp_pin_assign = ev->pin_assign;
	ctx->dp_hpd = ev->hpd_state;
	ctx->mode = TYPEC_MODE_DP_ALT;
	ctx->last_plan.enable_usb3_phy_dp_mux = true;
	/* Pin C/E = 4-lane DP, Pin D = 2-lane DP + USB3 */
	ctx->last_plan.dp_lane_count = (ev->pin_assign == 'D' || ev->pin_assign == 0x08u) ? 2u : 4u;

	enum fsa4480_route r = (ev->orientation == TYPEC_ORIENT_REVERSE) ?
	    FSA4480_ROUTE_DP_AUX_REVERSE : FSA4480_ROUTE_DP_AUX_NORMAL;
	(void)fsa4480_compute_route(&ctx->fsa, r, ops, 2u, &nops);
	return TYPEC_OK;
}

static inline int
typec_handle_ocp_fault(struct typec_role_ctx *ctx, bool active)
{
	if (ctx == NULL) {
		return TYPEC_ERR_NULL;
	}
	ctx->ocp_fault = active;
	if (active) {
		ctx->ocp_cutoffs++;
		/* Cut VBUS immediately and revert to safe Device/Open state. */
		struct fsa4480_reg_op ops[2];
		size_t nops = 0u;
		bool was_host = (ctx->data_role == TYPEC_ROLE_HOST);
		ctx->power_role = TYPEC_PWR_SINK;
		ctx->data_role = TYPEC_ROLE_DEVICE;
		typec_build_device_plan(&ctx->last_plan, was_host);
		if (!ctx->usb_cons_locked) {
			ctx->mode = TYPEC_MODE_DISCONNECTED;
			(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_OPEN, ops, 2u, &nops);
		}
		return TYPEC_ERR_OCP_FAULT;
	}
	return TYPEC_OK;
}

static inline int
typec_request_host_role(struct typec_role_ctx *ctx)
{
	if (ctx == NULL) {
		return TYPEC_ERR_NULL;
	}
	if (ctx->usb_cons_locked) {
		ctx->blocked_host_switches++;
		return TYPEC_ERR_CONSOLE_LOCKED;
	}
	if (ctx->ocp_fault) {
		return TYPEC_ERR_OCP_FAULT;
	}
	bool was_device = (ctx->data_role == TYPEC_ROLE_DEVICE);
	ctx->data_role = TYPEC_ROLE_HOST;
	ctx->power_role = TYPEC_PWR_SOURCE;
	ctx->mode = TYPEC_MODE_USB_HOST;
	typec_build_host_plan(&ctx->last_plan, was_device);
	if (was_device) {
		ctx->role_switches++;
	}
	return TYPEC_OK;
}

static inline void
typec_quiesce(struct typec_role_ctx *ctx)
{
	if (ctx == NULL) {
		return;
	}
	struct fsa4480_reg_op ops[2];
	size_t nops = 0u;
	bool was_host = (ctx->data_role == TYPEC_ROLE_HOST);
	ctx->data_role = TYPEC_ROLE_DEVICE;
	ctx->power_role = TYPEC_PWR_SINK;
	ctx->dp_hpd = false;
	ctx->dp_pin_assign = 0u;
	typec_build_device_plan(&ctx->last_plan, was_host);
	(void)fsa4480_compute_route(&ctx->fsa, FSA4480_ROUTE_USB, ops, 2u, &nops);
}

#endif /* HAKIOS_TYPEC_ROLE_FSA_CORE_H */
