// SPDX-License-Identifier: MIT
// Immutable /chosen/bootargs fields only. These are historical annotations,
// never key levels, user intent, a reset request, or authorization to boot.
#ifndef HAKIOS_VENICE_BOOT_REASON_H
#define HAKIOS_VENICE_BOOT_REASON_H
#include <stdint.h>
#include <stddef.h>
#include <libfdt.h>
struct hv_boot_reason {
    uint64_t present, pureason, pdreason, mode;
};
_Static_assert(sizeof(struct hv_boot_reason)==32,"boot reason receipt ABI");
enum {
    HV_BOOT_HAVE_UP=1, HV_BOOT_HAVE_DOWN=2, HV_BOOT_HAVE_MODE=4,
    HV_BOOT_MODE_UNKNOWN=0, HV_BOOT_MODE_NORMAL=1, HV_BOOT_MODE_RECOVERY=2,
    HV_BOOT_MODE_FASTBOOT=3, HV_BOOT_MODE_CHARGER=4, HV_BOOT_MODE_OTHER=255
};
static inline int hv_br_eq(const char *s,size_t n,const char *literal) {
    size_t i=0;
    while(i<n&&literal[i]){if(s[i]!=literal[i])return 0;i++;}
    return i==n&&!literal[i];
}
static inline int hv_br_integer(const char *s,size_t n,uint64_t *value) {
    size_t i=0;uint64_t v=0,base=10;
    if(n>=2&&s[0]=='0'&&(s[1]=='x'||s[1]=='X')){base=16;i=2;}
    if(i==n||n-i>(base==16?16U:20U))return 0;
    for(;i<n;i++){
        unsigned digit;
        if(s[i]>='0'&&s[i]<='9')digit=(unsigned)(s[i]-'0');
        else if(s[i]>='a'&&s[i]<='f')digit=(unsigned)(s[i]-'a')+10U;
        else if(s[i]>='A'&&s[i]<='F')digit=(unsigned)(s[i]-'A')+10U;
        else return 0;
        if(digit>=base||v>(UINT64_MAX-digit)/base)return 0;
        v=v*base+digit;
    }
    *value=v;return 1;
}
static inline int hv_br_space(unsigned char v) {
    return v==' '||v=='\t'||v=='\r'||v=='\n';
}
static inline int hv_boot_reason_args(const char *s,size_t len,struct hv_boot_reason *out) {
    if(!out)return -1;
    out->present=out->pureason=out->pdreason=out->mode=0;
    if(!s||!len||len>65536||s[len-1]!=0)return -2;
    uint64_t flags=0,up=0,down=0,mode=0;
    size_t n=len-1,pos=0;
    while(pos<n) {
        while(pos<n&&hv_br_space((unsigned char)s[pos]))pos++;
        if(pos==n)break;
        size_t first=pos,eq=n;
        int quoted=0;
        while(pos<n){
            unsigned char ch=(unsigned char)s[pos];
            if(!ch)return -2;
            if(!quoted&&hv_br_space(ch))break;
            if(ch=='"')quoted=!quoted;
            if(ch=='='&&!quoted&&eq==n)eq=pos;
            pos++;
        }
        if(quoted)return -2;
        size_t end=pos,key_end=eq<end?eq:end;
        if(hv_br_eq(s+first,end-first,"--"))break;
        uint64_t bit=hv_br_eq(s+first,key_end-first,"bootinfo.pureason")?HV_BOOT_HAVE_UP:
                     hv_br_eq(s+first,key_end-first,"bootinfo.pdreason")?HV_BOOT_HAVE_DOWN:
                     hv_br_eq(s+first,key_end-first,"mi_mtdoops.bootmode")?HV_BOOT_HAVE_MODE:0;
        if(!bit)continue;
        if((flags&bit)||eq>=end||eq+1>=end)return -3;
        size_t at=eq+1;
        if(s[at]=='"'){
            if(end-at<3||s[end-1]!='"')return -3;
            at++;end--;
        }
        if(bit==HV_BOOT_HAVE_MODE){
            if(end-at>32)return -3;
            for(size_t i=at;i<end;i++){
                unsigned char c=(unsigned char)s[i];
                if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                     c=='-'||c=='_'||c=='.'))return -3;
            }
            mode=hv_br_eq(s+at,end-at,"normal")?HV_BOOT_MODE_NORMAL:
                 hv_br_eq(s+at,end-at,"recovery")?HV_BOOT_MODE_RECOVERY:
                 hv_br_eq(s+at,end-at,"fastboot")?HV_BOOT_MODE_FASTBOOT:
                 hv_br_eq(s+at,end-at,"charger")?HV_BOOT_MODE_CHARGER:HV_BOOT_MODE_OTHER;
        } else if(!hv_br_integer(s+at,end-at,bit==HV_BOOT_HAVE_UP?&up:&down))return -3;
        flags|=bit;
    }
    out->present=flags;out->pureason=up;out->pdreason=down;out->mode=mode;
    return 0;
}
// Preconditions: an immutable FDT from the already verified Venice handoff,
// held in the caller's bounded input region. Never obtain a pointer from DT.
static inline int hv_boot_reason_fdt(const void *tree,size_t length,struct hv_boot_reason *out) {
    if(!out)return -1;
    out->present=out->pureason=out->pdreason=out->mode=0;
    if(!tree||length<sizeof(struct fdt_header)||((uintptr_t)tree&7u))return -1;
    if(fdt_check_header(tree)||fdt_totalsize(tree)>length||fdt_totalsize(tree)>0x200000U)return -2;
    int node=fdt_path_offset(tree,"/chosen");
    if(node==-FDT_ERR_NOTFOUND)return 0;
    if(node<0)return -2;
    int bytes=0;
    const char *p=(const char *)fdt_getprop(tree,node,"bootargs",&bytes);
    if(!p&&bytes==-FDT_ERR_NOTFOUND)return 0;
    if(!p||bytes<1)return -2;
    return hv_boot_reason_args(p,(size_t)bytes,out);
}
#endif
