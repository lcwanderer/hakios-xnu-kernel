/* Write one root property on a private, bounded copy. All old strings, reserve
 * entries, nodes, property values, and their relative ordering stay intact.
 * Accept only the standard v17 layout measured on the target. */
#include <stdint.h>
#include <stddef.h>

#define COPY_AT 0x40000u
#define TAIL 32816u
#define ENTRY_NAME "unixnu,venice-stage"
#define PREFIX 0x200000u
#define CAPACITY (PREFIX - COPY_AT)
#define MAGIC 0x56454e4943453031ULL
static const char name[] = ENTRY_NAME;
static uint32_t get32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24) | ((uint32_t)p[1]<<16) | ((uint32_t)p[2]<<8) | p[3];
}
static void set32(uint8_t *p, uint32_t v) {
    p[0] = v>>24; p[1] = v>>16; p[2] = v>>8; p[3] = v;
}
static void copy(uint8_t *dst, const uint8_t *src, size_t n) {
    for (size_t i=0; i<n; ++i) dst[i]=src[i];
}

const uint8_t *venice_stamp(const uint8_t *f, uint8_t *base, uint64_t el,
                            uint64_t hz, uint64_t mpidr, uint64_t ctl, uint64_t daif) {
    uintptr_t a=(uintptr_t)f, b=(uintptr_t)base;
    if (!a || (a&7) || b > UINTPTR_MAX-IMAGE_BYTES || a > UINTPTR_MAX-PREFIX ||
        (a < b+IMAGE_BYTES && b < a+PREFIX) || get32(f)!=0xd00dfeed) return f;
    uint32_t total=get32(f+4), st=get32(f+8), ss=get32(f+12);
    uint32_t ns=get32(f+32), nt=get32(f+36);
#ifndef GKI_AT
#define GKI_AT PREFIX
#endif
    const uint64_t words[]={MAGIC,b,IMAGE_BYTES,b+GKI_AT,a,total,el,hz,mpidr,ctl,daif};
    const uint32_t delta=12+sizeof(words)+TAIL;
    if (total<76 || total>CAPACITY-delta-sizeof(name) || st!=56 ||
        get32(f+16)!=40 || get32(f+20)!=17 || get32(f+24)!=16 ||
        ss>total || ss<st || nt!=ss-st || (nt&3) || nt<16 ||
        !ns || ns>total-ss || f[ss+ns-1]!=0 ||
        get32(f+40) || get32(f+44) || get32(f+48) || get32(f+52) ||
        get32(f+st)!=1 || get32(f+st+4) || get32(f+ss-4)!=9) return f;
    uint8_t *out=base+COPY_AT;
    uint32_t pos=st+8;
    copy(out,f,pos);
    set32(out+pos,3);
    set32(out+pos+4,sizeof(words)+TAIL);
    set32(out+pos+8,ns);
    for (size_t i=0; i<sizeof(words)/sizeof(words[0]); ++i) {
        set32(out+pos+12+8*i,words[i]>>32);
        set32(out+pos+16+8*i,words[i]);
    }
    /* 32 KiB of native DXE output, then 6 little-endian u64 status words.
     * Never export the saved stack or CPU state from the private control area. */
    copy(out+pos+12+sizeof(words),base+0x10000,TAIL);
    copy(out+pos+delta,f+pos,ss+ns-pos);
    copy(out+ss+delta+ns,(const uint8_t *)name,sizeof(name));
    set32(out+4,ss+ns+delta+sizeof(name));
    set32(out+12,ss+delta);
    set32(out+32,ns+sizeof(name));
    set32(out+36,nt+delta);
    return out;
}
