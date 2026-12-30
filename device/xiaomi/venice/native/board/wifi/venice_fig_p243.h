/* SPDX-License-Identifier: APSL-2.0 */
/* Metadata-only Fig exception reason. Only examine a previously checked
 * firmware reason, never the following SRAM. Only literal labels and an
 * explicitly delimited small cause enum leave the classifier. */
#ifndef VENICE_FIG_P243_H
#define VENICE_FIG_P243_H
#include "venice_fig_p242.h"
struct fig243_event {
    unsigned syntax, labels, has_cause, cause;
};
static inline bool
fig243_character(unsigned c)
{
    return (c>='0'&&c<='9')||((c|32u)>='a'&&(c|32u)<='f');
}
static inline bool
fig243_skip(const uint8_t *p,size_t n,size_t *at)
{
    size_t i=*at;
    if (fig242_at(p,n,i,"0x")) i+=2u;
    size_t start=i;
    while (i<n && fig243_character(p[i])) ++i;
    *at=i;
    return i>start && i-start<=8u;
}
static inline void
fig243_enum(struct fig243_event *r,const uint8_t *p,size_t n,size_t a)
{
    if (fig242_at(p,n,a,"0x")) a+=2u;
    unsigned v=0u;
    size_t i=a;
    for (;i<n && fig243_character(p[i]);i++) {
        unsigned x=p[i];
        if (i-a>=8u) return;
        v=(v<<4)|((x<='9')?x-'0':(x|32u)-'a'+10u);
    }
    if (i==a || v>255u || (i==n && n==80u) ||
        (i<n && p[i]!=' ' && p[i]!=',' && p[i]!='.' && p[i]!=')')) return;
    r->has_cause=1;r->cause=v;
}
static inline struct fig243_event
fig243_reason(const uint8_t *p,size_t cap,unsigned kind)
{
    struct fig243_event r={0};
    if (kind!=FIG242_EXCEPTION || !p || cap<80u) return r;
    size_t n=0;
    while(n<80u && p[n] && p[n]!='\r' && p[n]!='\n') n++;
    static const char *const names[]={
        "exipc","exception","cause","type","pc=","pc:","elr","epc",
        "ssr","irq","tid","inst","task","thread","badva","fault",
        "qurt","trap","fatal","kernel","hardware","software","q6","hexagon",
        "vector","address","alignment","misalign","tcm","tlb","bus","timeout"
    };
    size_t cause_at=0,labels=0;
    for(size_t i=0;i<n;i++) {
        if (i>0u && (((p[i-1]|32u)>='a' && (p[i-1]|32u)<='z') ||
            (p[i-1]>='0' && p[i-1]<='9'))) continue;
        for(unsigned j=0;j<sizeof(names)/sizeof(names[0]);j++)
            if (fig242_at(p,n,i,names[j])) r.labels|=(1u<<j);
        if ((i==0||p[i-1]==' '||p[i-1]==',') && fig242_at(p,n,i,"cause") &&
            i+5<n && (p[i+5]==':'||p[i+5]=='=')){
            cause_at=i+6;labels++;
        }
    }
    /* Literal spelling in the Fig v2 ELF. Do not evaluate the two opaque fields. */
    static const char fmt[]="exipc: exception recieved tid=";
    if (fig242_at(p,n,0,fmt)) {
        size_t pos=sizeof(fmt)-1u;
        if (!fig243_skip(p,n,&pos)||!fig242_at(p,n,pos," inst="))return r;
        pos+=6u;
        if (!fig243_skip(p,n,&pos)||!fig242_at(p,n,pos," cause="))return r;
        pos+=7u;
        size_t finish=pos;
        if (!fig243_skip(p,n,&finish)||finish!=n||n==80u)return r;
        r.syntax=1;
        fig243_enum(&r,p,n,pos);
    } else if (labels==1u && (r.labels&2u)) {
        while(cause_at<n && p[cause_at]==' ')cause_at++;
        /* Do not assume the radix of a different, unlabelled number. */
        if (fig242_at(p,n,cause_at,"0x")) {
            r.syntax=2;fig243_enum(&r,p,n,cause_at);
        }
    }
    return r;
}
#endif
