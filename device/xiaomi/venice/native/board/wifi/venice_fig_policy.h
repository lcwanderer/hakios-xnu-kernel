/* Private copy from venice-fig-cpr/fig_cpr.h */
/* SPDX-License-Identifier: BSD-2-Clause
 * Pure Fig policy dependency classification. No raw CPR data, actuation,
 * provider registration, boot arguments, global state or permission token.
 */
#ifndef VENICE_FIG_CPR_H
#define VENICE_FIG_CPR_H

#include <stdint.h>

enum { VFC_LABELS = 10, VFC_FIELDS = 5, VFC_NAME_BYTES = 32 };

/* The label indices follow qcom,pmu_vreg_map, the rail indices follow
 * qcom,vreg_pdc_map. Neither follows the order of the firmware's rows. */
enum vfc_label {
    VFC_AON, VFC_RFA09, VFC_RFA19, VFC_RFA13, VFC_WLMX,
    VFC_WLCX, VFC_BTCX, VFC_BTCMX, VFC_PCIE09, VFC_PCIE12
};
enum vfc_rail { VFC_S3C0, VFC_S1J1, VFC_S7G0, VFC_S4C0, VFC_RAILS };
enum vfc_domain { VFC_BB = 1, VFC_RF = 2 };
enum vfc_requirement {
    VFC_SHARED_OWNERSHIP = 1u << 0, /* shared board and Bluetooth resources */
    VFC_THERMAL_POLICY   = 1u << 1, /* runtime_review only, after FW_INIT_DONE */
    VFC_COMPLETION       = 1u << 2, /* service outcome, beyond transport */
    VFC_RELEASE          = 1u << 3,
    VFC_CX_CORNERS       = 1u << 4,
    VFC_WAKE_ADJUST      = 1u << 5,
    VFC_SLEEP_ADJUST     = 1u << 6,
    VFC_PMIC_HEADROOM    = 1u << 7,
    VFC_PDC_VREG         = 1u << 8,
    VFC_WLMX_POLICY      = 1u << 9
};
enum vfc_status {
    VFC_CLASSIFIED = 0, /* classification only */
    VFC_ARGUMENT, VFC_IDENTITY, VFC_UNMATCHED, VFC_CAP_SHAPE,
    VFC_NAME, VFC_DUPLICATE, VFC_COVERAGE, VFC_FIELDS_CHANGED,
    VFC_NO_PROVIDER
};

struct vfc_name { uint8_t bytes[VFC_NAME_BYTES]; };

/* Construct only from a completed, checked 0x24 reply in one live session.
 * Caller establishes board identity and QMI provenance outside this layer.
 * Metadata from v63's cap_wire is copied without any firmware values. */
struct vfc_input {
    uint32_t pci_id, soc_id, types, widths, repeats, unknown;
    uint16_t labels, active_labels, repeated_labels, nonzero[VFC_FIELDS];
    uint16_t cpr_bytes;
    uint8_t venice_sm8950, matched_success, cx_request, cx_reply;
    uint8_t aux_support, cpr_count, active_rows;
    uint8_t duplicate_names, unknown_labels, invalid_labels;
};

struct vfc_group {
    uint16_t labels;
    uint16_t sources[VFC_FIELDS]; /* FDT label bits per nonzero field */
    uint16_t requires_policy;
    uint8_t domain;
    uint8_t input_fields;         /* zero-based field bits, no magnitudes */
    uint8_t service_fields;       /* possible consumers in the stock dispatch */
    uint8_t input_only_fields;    /* no consumer demonstrated for this rail */
};

struct vfc_report {
    struct vfc_group group[VFC_RAILS];
    uint16_t requires_policy;
    uint16_t missing_policy;
    /* Separate host-driver follow-up. Never part of a file download or
     * calibration admission decision. No thermal control is applied here. */
    uint16_t runtime_review;
};

static __attribute__((unused)) int venice_fig_cpr_label_index(const struct vfc_name *);
static __attribute__((unused)) int venice_fig_cpr_rail_index(unsigned int);
static __attribute__((unused)) const char *venice_fig_cpr_rail_name(unsigned int);
static __attribute__((unused)) enum vfc_status venice_fig_cpr_classify(const struct vfc_input *, struct vfc_report *);
static __attribute__((unused)) enum vfc_status venice_fig_cpr_handoff(const struct vfc_input *, struct vfc_report *);

#endif

/* Private copy from venice-fig-cpr/fig_cpr.c */
/* SPDX-License-Identifier: BSD-2-Clause */

struct vfc_binding {
    struct vfc_name name;
    uint8_t rail;
};
static const struct vfc_binding labels[VFC_LABELS] = {
    [VFC_AON]    = {{"VDDD_AON_0P9"}, VFC_S1J1},
    [VFC_RFA09]  = {{"VDDA_RFA_0P9"}, VFC_S1J1},
    [VFC_RFA19]  = {{"VDDA_RFA_1P9"}, VFC_S4C0},
    [VFC_RFA13]  = {{"VDDA_RFA_1P3"}, VFC_S7G0},
    [VFC_WLMX]   = {{"VDDD_WLMX_0P9"}, VFC_S1J1},
    [VFC_WLCX]   = {{"VDDD_WLCX_0P9"}, VFC_S3C0},
    [VFC_BTCX]   = {{"VDDD_BTCX_0P9"}, VFC_S1J1},
    [VFC_BTCMX]  = {{"VDDD_BTCMX_0P9"}, VFC_S1J1},
    [VFC_PCIE09] = {{"VDDA_PCIE_0P9"}, VFC_S7G0},
    [VFC_PCIE12] = {{"VDDA_PCIE_1P2"}, VFC_S7G0},
};
static const char rails[VFC_RAILS][5] = {"S3C0", "S1J1", "S7G0", "S4C0"};
static const uint16_t r721_fields[VFC_FIELDS] = {0x3ff,0xf1,0x30,0,0x30};

static __attribute__((unused)) int
venice_fig_cpr_label_index(const struct vfc_name *name)
{
    if (!name) return -1;
    for (unsigned int i = 0; i < VFC_LABELS; ++i) {
        /* Match a bounded, nonempty NUL-terminated label exactly, like v63.
         * Bytes beyond the first NUL are not part of the name. */
        for (unsigned int j = 0; j < VFC_NAME_BYTES; ++j) {
            if (name->bytes[j] != labels[i].name.bytes[j]) break;
            if (name->bytes[j] == 0) return (int)i;
        }
    }
    return -1;
}

static __attribute__((unused)) int
venice_fig_cpr_rail_index(unsigned int label)
{
    return label < VFC_LABELS ? (int)labels[label].rail : -1;
}

static __attribute__((unused)) const char *
venice_fig_cpr_rail_name(unsigned int rail)
{
    return rail < VFC_RAILS ? rails[rail] : 0;
}

static enum vfc_status
validate_summary(const struct vfc_input *in)
{
    if (in->venice_sm8950 != 1 || in->pci_id != 0x111117cbu || in->soc_id != 0x402b0200u)
        return VFC_IDENTITY;
    if (in->matched_success != 1 || in->cx_request != 2 || in->cx_reply != 2 ||
        in->aux_support != 1) return VFC_UNMATCHED;
    /* Exact R721 shape. The board TLV was absent. Do not synthesize one. */
    if (in->types != 0x0700d4bdu || in->widths != in->types ||
        in->repeats || in->unknown || in->cpr_count != VFC_LABELS ||
        in->cpr_bytes != 1u + 57u * in->cpr_count) return VFC_CAP_SHAPE;
    if (in->unknown_labels || in->invalid_labels) return VFC_NAME;
    if (in->duplicate_names || in->repeated_labels) return VFC_DUPLICATE;
    const uint16_t expected = (1u << VFC_LABELS) - 1u;
    if (in->labels != expected || in->active_labels != expected ||
        in->active_rows != VFC_LABELS) return VFC_COVERAGE;
    for (unsigned int k = 0; k < VFC_FIELDS; ++k) {
        if (in->nonzero[k] != r721_fields[k]) return VFC_FIELDS_CHANGED;
    }
    return VFC_CLASSIFIED;
}

static __attribute__((unused)) enum vfc_status
venice_fig_cpr_classify(const struct vfc_input *in, struct vfc_report *out)
{
    if (!out) return VFC_ARGUMENT;
    *out = (struct vfc_report){0};
    if (!in) return VFC_ARGUMENT;
    enum vfc_status status = validate_summary(in);
    if (status != VFC_CLASSIFIED) return status;

    /* Only aggregate presence and original contributors. Taking maxima or
     * applying board compensation requires a separate policy provider. */
    for (unsigned int i = 0; i < VFC_LABELS; ++i) {
        struct vfc_group *g = &out->group[labels[i].rail];
        const uint16_t bit = (uint16_t)(1u << i);
        g->labels |= bit;
        for (unsigned int k = 0; k < VFC_FIELDS; ++k) {
            if (in->nonzero[k] & bit) {
                g->sources[k] |= bit;
                g->input_fields |= (uint8_t)(1u << k);
            }
        }
    }
    for (unsigned int r = 0; r < VFC_RAILS; ++r) {
        struct vfc_group *g = &out->group[r];
        g->requires_policy = VFC_SHARED_OWNERSHIP | VFC_COMPLETION | VFC_RELEASE;
        if (r == VFC_S3C0) {
            g->domain = VFC_BB;
            g->service_fields = g->input_fields & 0x17u;
            g->requires_policy |= VFC_CX_CORNERS;
            if (g->input_fields & 0x15u) g->requires_policy |= VFC_WAKE_ADJUST;
            if (g->input_fields & 0x02u) g->requires_policy |= VFC_SLEEP_ADJUST;
        } else {
            g->domain = VFC_RF;
            g->service_fields = g->input_fields & 0x03u;
            g->requires_policy |= VFC_PDC_VREG | VFC_PMIC_HEADROOM;
            /* WLMX is matched via its physical rail, not by row position. */
            if (r == labels[VFC_WLMX].rail && (g->input_fields & 0x02u))
                g->requires_policy |= VFC_WLMX_POLICY;
        }
        g->input_only_fields = (uint8_t)(g->input_fields & ~g->service_fields);
        out->requires_policy |= g->requires_policy;
    }
    /* The current kernel offers transport primitives but no verified Fig
     * policy service. No caller-supplied readiness mask can change this. */
    out->missing_policy = out->requires_policy;
    /* Fig HDD thermal management belongs to the later host driver. The
     * board ADC and the presence of a cooling API do not establish a
     * temperature check in the CNSS file download path. */
    out->runtime_review = VFC_THERMAL_POLICY;
    return VFC_CLASSIFIED;
}

static __attribute__((unused)) enum vfc_status
venice_fig_cpr_handoff(const struct vfc_input *in, struct vfc_report *out)
{
    enum vfc_status status = venice_fig_cpr_classify(in, out);
    return status == VFC_CLASSIFIED ? VFC_NO_PROVIDER : status;
}

/* Private copy from venice-fig-completion/completion.h */
/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef VENICE_FIG_COMPLETION_H
#define VENICE_FIG_COMPLETION_H

/* Driver-internal, serialized for one WLFW session. No resource requests,
 * firmware values, caller-defined readiness mask or power controls. */
struct fig_progress {
    uint64_t generation;
    uint32_t issued, completed, expected;
    int32_t first_error;
    uint8_t failure_group, failure_field;
};
enum fig_receipt {
    FIG_QUEUED, FIG_DRAINED, FIG_REFUSED, FIG_UNCERTAIN
};
enum fig_result {
    FIG_COLLECTING = 0, FIG_DRAINED_ALL, FIG_STOPPED, FIG_STALE, FIG_INVALID
};
/* Start from zeroed new storage for each generation. */
static __attribute__((unused)) enum fig_result fig_progress_begin(struct fig_progress *,uint64_t,const struct vfc_input *);
static __attribute__((unused)) enum fig_result fig_progress_record(struct fig_progress *,uint64_t,unsigned,unsigned,
                                    enum fig_receipt,int32_t);
static __attribute__((unused)) enum fig_result fig_progress_check(const struct fig_progress *,uint64_t);
#endif

/* Private copy from venice-fig-completion/completion.c */
/* SPDX-License-Identifier: BSD-2-Clause */

_Static_assert(VFC_RAILS*VFC_FIELDS<=32,"receipt mask overflow");

static enum fig_result
fig_progress_fail(struct fig_progress *p,unsigned group,unsigned field,int32_t error)
{
    if (!p->first_error) {
        p->first_error=error<0 ? error : -1;
        p->failure_group=group<VFC_RAILS ? (uint8_t)group : UINT8_MAX;
        p->failure_field=field<VFC_FIELDS ? (uint8_t)field : UINT8_MAX;
    }
    return FIG_STOPPED;
}

static __attribute__((unused)) enum fig_result
fig_progress_begin(struct fig_progress *p,uint64_t gen,const struct vfc_input *in)
{
    if (!p || !gen || p->generation || p->first_error || p->issued || p->completed ||
        p->expected) return FIG_INVALID;
    p->generation=gen;
    struct vfc_report report;
    if (venice_fig_cpr_classify(in,&report)!=VFC_CLASSIFIED)
        return fig_progress_fail(p,VFC_RAILS,VFC_FIELDS,-1);
    for (unsigned i=0;i<VFC_RAILS;++i) {
        if (!report.group[i].service_fields || report.group[i].service_fields>>VFC_FIELDS)
            return fig_progress_fail(p,i,VFC_FIELDS,-1);
        p->expected|=(uint32_t)report.group[i].service_fields<<(i*VFC_FIELDS);
    }
    return FIG_COLLECTING;
}

static __attribute__((unused)) enum fig_result
fig_progress_check(const struct fig_progress *p,uint64_t gen)
{
    if (!p || !gen || !p->generation) return FIG_INVALID;
    if (p->generation!=gen) return FIG_STALE;
    if (p->first_error) return FIG_STOPPED;
    if (!p->expected || (p->completed&~p->issued) || (p->issued&~p->expected))
        return FIG_INVALID;
    return p->completed==p->expected ? FIG_DRAINED_ALL : FIG_COLLECTING;
}

static __attribute__((unused)) enum fig_result
fig_progress_record(struct fig_progress *p,uint64_t gen,unsigned group,unsigned field,
                    enum fig_receipt state,int32_t error)
{
    enum fig_result current=fig_progress_check(p,gen);
    if (current==FIG_INVALID || current==FIG_STALE || current==FIG_STOPPED)
        return current;
    if (group>=VFC_RAILS || field>=VFC_FIELDS || error ||
        (state!=FIG_QUEUED && state!=FIG_DRAINED))
        return fig_progress_fail(p,group,field,error);
    uint32_t bit=1u<<(group*VFC_FIELDS+field);
    if (!(p->expected&bit) || (p->completed&bit))
        return fig_progress_fail(p,group,field,-1);
    if (state==FIG_QUEUED) {
        /* One shared mailbox. Do not pipeline commands or reuse a slot. */
        if (p->issued!=p->completed) return fig_progress_fail(p,group,field,-1);
        p->issued|=bit;
    } else {
        if (!(p->issued&bit)) return fig_progress_fail(p,group,field,-1);
        p->completed|=bit;
    }
    return fig_progress_check(p,gen);
}
