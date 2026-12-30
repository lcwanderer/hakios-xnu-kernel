/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef VENICE_FIG_P212_H
#define VENICE_FIG_P212_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Fig v2, 5-vdev desktop profile only. The offset in cfg_meta is
 * relative to values (+0x1c), not the start of cfg_store. The default
 * at +0x32a4 is 10, below either HW ceiling. Keep both offload counts,
 * MSDU descriptors, host features, OCB, fragmentation and QMI intact. */
#define V212_BUDGET 10u
#define V212_PEER_CONF_WIRE 234u
#define V212_RSRC 44u
#define V212_RLEN 0x15cu

static inline uint32_t
v212_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static inline bool
v212_init(uint8_t *buf, size_t len)
{
    if (!buf || len != 400u || v212_u32(buf+8)!=1u ||
        v212_u32(buf+12)!=0x004a001cu || v212_u32(buf+40)!=0u ||
        v212_u32(buf+V212_RSRC)!=((0x4bu<<16)|V212_RLEN))
        return false;
    uint8_t *p=buf+V212_RSRC;
    uint32_t vd=v212_u32(p+4);
    if (vd!=5u || v212_u32(p+8)!=8u || v212_u32(p+24)!=16u ||
        v212_u32(p+0x74)!=1056u || v212_u32(p+0x78)!=2u)
        return false;
    /* All original and new values fit the low byte, upper bytes already zero. */
    p[8]=(uint8_t)(vd+V212_BUDGET+2u);
    p[24]=(uint8_t)(2u*(vd+V212_BUDGET)+4u);
    return true;
}

static inline bool
v212_match(bool pending, uint32_t expected_vdev, const uint8_t *expected,
           uint32_t received_vdev, const uint8_t *received)
{
    if (!pending || !expected || !received || expected_vdev!=received_vdev)
        return false;
    uint8_t bits=0;
    for (size_t i=0;i<6;i++) {
        if (expected[i]!=received[i]) return false;
        bits |= expected[i];
    }
    return bits && !(expected[0]&1u);
}

/* Firmware diagnostics: classify only known numeric failure sites. No raw
 * message, register, context, frame or peer bytes are written to the log. */
static inline unsigned
v212_assert_site(const uint8_t *p,size_t n)
{
    static const uint8_t prefix[]={'l','i','n','e','#'};
    if (!p || n<8u) return 0;
    if (n>160u) n=160u;
    for (size_t i=0;i<=n-8u && p[i];i++) {
        unsigned j=0;
        for (;j<sizeof(prefix) && p[i+j]==prefix[j];j++) {}
        if (j!=sizeof(prefix)) continue;
        size_t k=i+j;
        unsigned v=0;
        while (k<n && p[k]>='0' && p[k]<='9') {
            if (v>999u) return 0;
            v=v*10u+(unsigned)(p[k++]-'0');
        }
        return (v==3828u || v==614u || v==3262u)?v:0u;
    }
    return 0;
}
/* Drop private payload excerpts before either console, including panic drain. */
static inline bool v212_public_line(const char *s)
{
    static const char *const deny[]={
        "hex=", "hex:", "hdr=", "asc=", "text=", "mac=", "bssid=",
        "ssid=", "passphrase=", "password=", "pmk=", "ptk=", "gtk=",
        "FWLOG-RING", "RDDM-CTX:", "RDDM-STR:", "RDDM-REG:"
    };
    if (!s) return false;
    for (; *s; ++s) {
        if (*s==' ' || *s=='\n') continue;
        for (unsigned i=0;i<sizeof(deny)/sizeof(deny[0]);++i) {
            const char *a=s, *b=deny[i];
            while (*b && *a==*b) { ++a; ++b; }
            if (!*b) return false;
        }
    }
    return true;
}
#endif
