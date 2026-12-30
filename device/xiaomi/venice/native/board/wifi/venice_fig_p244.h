/* SPDX-License-Identifier: APSL-2.0 */
/* Report categories only in a confirmed, bounded exception record. */
#ifndef VENICE_FIG_P244_H
#define VENICE_FIG_P244_H
#include "venice_fig_p243.h"
struct fig244_summary {unsigned form,radix,small,value;};
static inline bool fig244_sep(uint8_t c) {
    return c==' ' || c==',' || c=='\t' || c==';' || c=='(' || c==')' || c==':';
}
static inline bool fig244_lex(const uint8_t *p,size_t n,size_t *j,size_t *begin)
{
    size_t i=*j;
    while(i<n && (p[i]==' ' || p[i]=='\t')) ++i;
    if(i<n && (p[i]==':'||p[i]=='=')) ++i;
    else if(i==*j) return false;
    while(i<n && (p[i]==' ' || p[i]=='\t')) ++i;
    *begin=i;
    if (!fig243_skip(p,n,&i) || (i<n && !fig244_sep(p[i]) && p[i]!='.')) return false;
    *j=i;
    return true;
}
static inline struct fig244_summary fig244_classify(const uint8_t *p,size_t cap,unsigned kind)
{
    struct fig244_summary s={0};
    if (!p||cap<80u||kind!=FIG242_EXCEPTION) return s;
    size_t n=0;while(n<80 && p[n] && p[n]!='\n' && p[n]!='\r')n++;
    const char *const names[]={"exception","tid","inst","cause"};
    const uint8_t len[]={9,3,4,5};
    unsigned mask=0;
    size_t cause=0,limit=0;
    for(size_t i=0;i<n;i++){
        if (i && !fig244_sep(p[i-1]))continue;
        for(unsigned j=0;j<4;j++){
            if(!fig242_at(p,n,i,names[j]))continue;
            if(mask & (1u<<j))return s;
            if(j==0){mask|=1u;continue;}
            size_t a=i+len[j],b=0;
            if(!fig244_lex(p,n,&a,&b))return s;
            if(j==3){cause=b;limit=a;}
            mask|=1u<<j;
        }
    }
    if(mask!=15u || !cause || !limit || (limit==80u && n==80u))return s;
    s.form=1;
    size_t k=cause;
    bool hex=fig242_at(p,n,k,"0x");
    if(hex)k+=2;
    unsigned d=0,v=0;
    for(;k<limit;k++){
        unsigned x=p[k];
        if(x>'9')hex=true;
        v=(v<<4)|(x<='9'?x-'0':(x|32u)-'a'+10u);
        d=d*10u+(x-'0');
    }
    /* 1 is explicitly hex or requires it, 2 is digits only. Do not
     * assign ISA meanings to either. Never expose a long numeric field. */
    s.radix=hex?1u:2u;
    v=hex?v:d;
    if(v<=255u){s.small=1;s.value=v;}
    return s;
}
static inline unsigned fig244_pending(uint32_t hp,uint32_t tp)
{
    return hp>=2048u||tp>=2048u||((hp|tp)&3u)?512u:((hp-tp)&2047u)/4u;
}
#endif
