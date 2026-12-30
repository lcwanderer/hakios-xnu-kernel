// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "observer.h"

static int same(const uint8_t *p, size_t n, const char *key, size_t len)
{
    if (len != n) return 0;
    for (size_t i=0;i<n;++i) if (p[i] != (uint8_t)key[i]) return 0;
    return 1;
}
#define EQ(p,n,s) same((p),(n),(s),sizeof(s)-1)
#define BEG(p,n,s) ((n)>=sizeof(s)-1 && EQ((p),sizeof(s)-1,(s)))
static int digit(uint8_t c) { return c>='0' && c<='9'; }

/* The XNU message buffer may prepend "[%5lu.%06u]: ". No arbitrary
 * decorations are accepted and no timestamp is retained. */
static size_t prefix(const uint8_t *p, size_t n)
{
    if (n<16 || *p!='[') return 0;
    size_t i=1;
    while (i<n && p[i]==' ' && i<5) ++i;
    size_t first=i;
    while (i<n && digit(p[i])) ++i;
    if (first==i || i<6 || i>21 || (first>1 && i!=6) ||
        (i-first>1 && p[first]=='0') || n-i<10 || p[i++]!='.') return 0;
    for (size_t k=0;k<6;++k) if (!digit(p[i++])) return 0;
    return EQ(p+i,3,"]: ") ? i+3 : 0;
}

static int consume(const uint8_t *p, size_t n, struct hbo_result *r)
{
    size_t off=prefix(p,n);
    p+=off;
    n-=off;
    if (!BEG(p,n,"VENICE:BOOT:")) return HBO_OK;
    if (EQ(p,n,"VENICE:BOOT:1:0ff")) {
        if (r->observed_lines) return HBO_BAD_ORDER;
        r->mask=0xff; r->observed_lines=1;
    } else if (EQ(p,n,"VENICE:BOOT:1:7ff")) {
        if (r->observed_lines & 2u) return HBO_BAD_ORDER;
        r->mask=0x7ff; r->observed_lines|=2;
    } else {
        return HBO_BAD_RECORD;
    }
    return HBO_OK;
}

int hbo_decode(const void *data, size_t size, enum hbo_mode mode, struct hbo_result *out)
{
    if (!data || !size || size>HBO_MAX_INPUT || !out) return HBO_BAD_INPUT;
    const uint8_t *p=data;
    struct hbo_result r={1,0,0,0};
    if (mode==HBO_EXPORTED_WORD) {
        if (size!=4) return HBO_BAD_INPUT;
        r.mask=(uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
        if (r.mask>0x7ff || (r.mask & (r.mask+1u))) return HBO_BAD_RECORD;
    } else if (mode==HBO_MESSAGES || mode==HBO_RETURN_LOG) {
        /* With the outer log envelope, only inspect the kernel message
         * buffer section. Never collect loader prose, kept lines or panic text. */
        enum { OUTER, KERNEL, MESSAGES, AFTER_MESSAGES, COMPLETE } state=OUTER;
        if (mode==HBO_MESSAGES) {
            state=MESSAGES;
            if (p[size-1]==0) --size; /* libproc output may have a final NUL */
        } else {
            while (size && !p[size-1]) --size; /* padding after END OF LOG */
        }
        for (size_t start=0;start<size;) {
            size_t end=start;
            while (end<size && p[end]!='\n') {
                if (p[end]==0) return HBO_BAD_FRAME;
                ++end;
            }
            if (end==size) return HBO_BAD_FRAME;
            const uint8_t *line=p+start;
            size_t n=end-start;
            if (n && line[n-1]=='\r') --n;
            start=end+1;
            if (EQ(line,n,"== KERNEL LOG ==")) {
                if (mode!=HBO_RETURN_LOG || state!=OUTER) return HBO_BAD_FRAME;
                state=KERNEL;
            } else if (EQ(line,n,"--- kernel message buffer ---")) {
                if (mode!=HBO_RETURN_LOG || state!=KERNEL) return HBO_BAD_FRAME;
                state=MESSAGES;
            } else if (EQ(line,n,"--- panic buffer ---")) {
                if (mode!=HBO_RETURN_LOG || state!=MESSAGES) return HBO_BAD_FRAME;
                state=AFTER_MESSAGES;
            } else if (EQ(line,n,"== END OF LOG ==")) {
                if (mode!=HBO_RETURN_LOG || (state!=MESSAGES && state!=AFTER_MESSAGES) ||
                    start!=size) return HBO_BAD_FRAME;
                state=COMPLETE;
            } else if (state==MESSAGES) {
                int status=consume(line,n,&r);
                if (status!=HBO_OK) return status;
            }
        }
        if (mode==HBO_RETURN_LOG && state!=COMPLETE) return HBO_BAD_FRAME;
    } else return HBO_BAD_INPUT;
    if (!r.mask) return HBO_NO_RECORD;
    for (uint32_t m=r.mask;m;m>>=1) ++r.steps;
    *out=r;
    return HBO_OK;
}
