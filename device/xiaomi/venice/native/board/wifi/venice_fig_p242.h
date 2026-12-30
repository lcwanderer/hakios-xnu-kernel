/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 fatal reason classifier. Input is the fixed 80-byte reason field
 * only. Never search the SRAM that immediately follows it. No buffers,
 * dynamic format strings, copy-out, I/O or calls into the data path. */
#ifndef VENICE_FIG_P242_H
#define VENICE_FIG_P242_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

enum fig242_kind {
    FIG242_NO_HEADER, FIG242_EMPTY, FIG242_UNRECOGNIZED, FIG242_WDOG,
    FIG242_TIMEOUT, FIG242_FATAL, FIG242_ASSERT, FIG242_SITE, FIG242_EXCEPTION
};
struct fig242_fault {
    unsigned kind, domain, line, site, caller;
};
static inline bool
fig242_at(const uint8_t *s, size_t n, size_t pos, const char *word)
{
    while (*word) {
        if (pos>=n) return false;
        unsigned ch=s[pos++];
        if (ch>='A' && ch<='Z') ch+='a'-'A';
        if (ch!=(unsigned)*word++) return false;
    }
    return true;
}
/* Only recognized firmware text locations, expressed as segment numbers and
 * 4-byte instruction indices. The 6 PT_LOAD ranges are build-verified against
 * the fixed Fig firmware. No sampled register or fault/data address is used. */
static inline unsigned
fig242_code(unsigned a)
{
    if (a&3u) return 0;
    static const uint32_t ranges[][2]={
        {0x0141c000u,0x0142c010u},{0x014df000u,0x01501000u},
        {0x017f4000u,0x01b33000u},{0x01fe0100u,0x01fe1000u},
        {0x01fe1100u,0x01fe2000u},{0x01fe2000u,0x01fff000u},
        {0x02000000u,0x02100000u} /* Fig boot ROM */
    };
    for (unsigned i=0; i<sizeof(ranges)/sizeof(ranges[0]);i++)
        if (a>=ranges[i][0] && a<ranges[i][1])
            return (i+1u)*1048576u+((a-ranges[i][0])>>2);
    return 0;
}
static inline unsigned
fig242_loc(const uint8_t *p, size_t n, size_t *pos)
{
    size_t i=*pos;
    if (!fig242_at(p,n,i,"0x")) return 0;
    i+=2;
    unsigned a=0, digits=0;
    while (i<n && digits<8) {
        unsigned x=p[i];
        if (x>='0' && x<='9') x-='0';
        else if ((x|32u)>='a' && (x|32u)<='f') x=(x|32u)-'a'+10;
        else break;
        a=(a<<4)|x;
        ++i; ++digits;
    }
    *pos=i;
    return digits==7u || digits==8u ? fig242_code(a):0;
}
static inline struct fig242_fault
fig242_classify(const uint8_t *p,size_t capacity)
{
    struct fig242_fault r={0};
    if (!p || capacity<80u) return r;
    size_t n=0;
    while (n<80u && p[n] && p[n]!='\r' && p[n]!='\n') n++;
    if (!n) { r.kind=FIG242_EMPTY; return r; }
    r.kind=FIG242_UNRECOGNIZED;
    static const char *const subs[]={"tqm","wbm","tcl","htt","mhi","pcie","wal_",
        "rxdma","smmu","ce_","reo_","htc_","wmi_","tx_","rx_","bus error","ucode"};
    for (size_t i=0;i<n;i++) {
        if (fig242_at(p,n,i,"watchdog") || fig242_at(p,n,i,"wdog") ||
            fig242_at(p,n,i,"watch dog") || fig242_at(p,n,i,"dog bite"))
            r.kind=FIG242_WDOG;
        else if (r.kind==FIG242_UNRECOGNIZED) {
            if (fig242_at(p,n,i,"timeout")) r.kind=FIG242_TIMEOUT;
            else if (fig242_at(p,n,i,"fatal")) r.kind=FIG242_FATAL;
            else if (fig242_at(p,n,i,"assert")) r.kind=FIG242_ASSERT;
            else if (fig242_at(p,n,i,"exception")) r.kind=FIG242_EXCEPTION;
        }
        if (!r.domain)
            for (unsigned j=0;j<sizeof(subs)/sizeof(subs[0]);j++)
                if (fig242_at(p,n,i,subs[j])) {r.domain=j+1u;break;}
    }
    /* Exact Fig fatal-record grammar. Anything else emits categories only. */
    static const char start[]="cmnos_assert_patched.c:470:0x8asserted in:";
    if (!fig242_at(p,n,0,start)) return r;
    size_t j=sizeof(start)-1u;
    unsigned a=fig242_loc(p,n,&j);
    if (!a || j>=n || p[j++]!=':') return r;
    unsigned b=fig242_loc(p,n,&j);
    if (!b || !fig242_at(p,n,j,", line#")) return r;
    j+=7;
    unsigned line=0;
    while (j<n && p[j]>='0' && p[j]<='9') {
        if (line>9999u) return r;
        line=line*10u+(p[j++]-'0');
    }
    if (!line || line>65535u || (j==n && n==80u) ||
        (j<n && p[j]!=' ' && p[j]!='.')) return r;
    r.kind=FIG242_SITE;r.site=a;r.caller=b;r.line=line;
    return r;
}
static inline struct fig242_fault
fig242_report(const uint8_t *dump,size_t size,unsigned state)
{
    /* Only the completed Fig v2 image with a recognized directory. */
    if (!dump || size<0x358u || state!=2u ||
        dump[4]!=8u || dump[5]!=3u || dump[6] || dump[7] ||
        dump[26] || dump[27]) return (struct fig242_fault){0};
    size_t at=dump[24]+256u*dump[25];
    if (at<32u || at>0x308u-64u ||
        !fig242_at(dump,0x308u,at+16u,"q6-sram") || dump[at+23u])
        return (struct fig242_fault){0};
    return fig242_classify(dump+0x308u,80u);
}
#endif
