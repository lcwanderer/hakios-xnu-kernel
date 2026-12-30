/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "menu_keys.h"

bool vmc_keys(struct vmc_session *s, struct vmc_input *f, const struct vmc_sample *e) {
    if (!s || !f || !e || !s->epoch || e->epoch!=s->epoch ||
        (f->epoch && f->epoch!=s->epoch)) return false;
    bool first=f->last_input==0u;
    unsigned levels=f->source_levels;
    if(e->pending&VMC_PON) levels=(levels&1u)|(e->pon_rt&0xc0u);
    if(e->pending&VMC_GPIO) levels=(levels&0xc0u)|(e->gpio_rt&1u);
    /* A repeated interrupt with no detectable edge might hide an entire
     * press. Never deduce two transitions from one final level. */
    if(e->merged || e->stopping || !e->ordinal || e->ordinal!=f->last_input+1u ||
        e->pending!=e->valid || !(e->pending&VMC_BOTH) || e->pending>VMC_BOTH ||
        (first&&e->pending!=VMC_BOTH) ||
        (!first&&((e->pending&VMC_PON)&&!((levels^f->source_levels)&0xc0u))) ||
        (!first&&((e->pending&VMC_GPIO)&&!((levels^f->source_levels)&1u)))) {
        vmc_lost(s,e->epoch);
        return false;
    }
    if(!vmc_observe(s,e->epoch,e->ns,e->pending,e->pon_rt,e->gpio_rt)) return false;
    f->epoch=e->epoch;
    f->source_levels=levels;
    f->last_input=e->ordinal;
    return true;
}
