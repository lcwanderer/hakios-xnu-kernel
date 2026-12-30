// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "inner.h"

/* The producer reserves 1536 KiB including its history and optional trailer. */
#define INNER_LIMIT (1536u * 1024u)
static int begins(const uint8_t *p, size_t n, const char *s, size_t len)
{
    if (n < len) return 0;
    for (size_t i=0;i<len;++i) if (p[i] != (uint8_t)s[i]) return 0;
    return 1;
}
#define STARTS(p,n,key) begins((p),(n),(key),sizeof(key)-1)
#define IS(p,n,key) ((n)==sizeof(key)-1 && STARTS((p),(n),(key)))

int hbo_returned(const void *bytes, size_t n, struct hbo_result *out)
{
    if (!bytes || !out || !n || n>INNER_LIMIT) return HBO_BAD_INPUT;
    const uintptr_t a=(uintptr_t)bytes, b=(uintptr_t)out;
    if (b>=a ? b-a<n : a-b<sizeof(*out)) return HBO_BAD_INPUT;
    const uint8_t *data=bytes;
    size_t begin=0, end=n;
    enum { BEFORE, BODY, TRAILER } state=BEFORE;
    for (size_t pos=0;pos<n;) {
        const size_t start=pos;
        while (pos<n && data[pos]!='\n') {
            if (!data[pos]) return HBO_BAD_FRAME;
            ++pos;
        }
        if (pos==n) return HBO_BAD_FRAME;
        const uint8_t *line=data+start;
        size_t len=pos-start;
        if (len && line[len-1]=='\r') --len;
        ++pos;
        if (STARTS(line,len,"== KERNEL LOG ==") || STARTS(line,len,"== END OF LOG =="))
            return HBO_BAD_FRAME;
        if (STARTS(line,len,"--- kernel message buffer")) {
            if (state!=BEFORE || !IS(line,len,"--- kernel message buffer ---")) return HBO_BAD_FRAME;
            begin=pos;
            state=BODY;
        } else if (STARTS(line,len,"--- panic buffer")) {
            if (state!=BODY || !IS(line,len,"--- panic buffer ---")) return HBO_BAD_FRAME;
            end=start;
            state=TRAILER;
        } else if (state==BODY) {
            if (STARTS(line,len,"--- kept lines")) return HBO_BAD_FRAME;
            /* Reject a marker embedded in prose or a malformed time prefix,
             * even if other lines in this section would have matched. */
            for (size_t i=0;i<len;++i) {
                if (line[i]=='V' && STARTS(line+i,len-i,"VENICE:BOOT:")) {
                    struct hbo_result lone;
                    if (hbo_decode(line,pos-start,HBO_MESSAGES,&lone)!=HBO_OK)
                        return HBO_BAD_RECORD;
                    break;
                }
            }
        }
    }
    if (state==BEFORE) return HBO_BAD_FRAME;
    if (begin>=end) return HBO_NO_RECORD;
    return hbo_decode(data+begin,end-begin,HBO_MESSAGES,out);
}
