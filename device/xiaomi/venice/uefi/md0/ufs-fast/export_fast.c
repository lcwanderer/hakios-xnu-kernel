// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single-core, bounded FDT index. The audited property selection, output
// encoding and second resource match below remain the original source.
#include "catalog.h"
#include <libfdt.h>

#define VF_NODES 6144u
#define VF_LEVELS 48u
#define VF_PATHS 1024u
#define VF_KEYS 4096u
#define VF_PROBES 128u
struct vf_row {
    int offset;
    uint32_t key;
    uint16_t parent, next;
};
static struct {
    const void *tree;
    struct vf_row rows[VF_NODES+1];
    uint16_t names[VF_PATHS],keys[VF_KEYS];
    unsigned count;
} vf;

// Hash the base component so the standard libfdt shorthand with no @
// can still resolve. A matching local name is always compared in full.
static unsigned bucket(unsigned parent,const char *s,unsigned len)
{
    uint32_t value=2166136261u^parent;
    for(unsigned i=0;i<len&&s[i]!='@';i++)value=(value^(uint8_t)s[i])*16777619u;
    return value&(VF_PATHS-1u);
}
static unsigned hash_key(uint32_t key)
{
    return (key*UINT32_C(2654435761))>>20;
}
static int insert(unsigned index,uint32_t key)
{
    if(!key||key==UINT32_MAX)return 0;
    if(vf.rows[index].key)return vf.rows[index].key==key;
    unsigned slot=hash_key(key);
    for(unsigned probe=0;probe<VF_PROBES;probe++,slot=(slot+1)&(VF_KEYS-1)){
        unsigned other=vf.keys[slot];
        if(!other){
            vf.rows[index].key=key;
            vf.keys[slot]=(uint16_t)index;
            return 1;
        }
        if(vf.rows[other].key==key)return 0;
    }
    return 0;
}

static int vf_check(const void *tree,size_t size)
{
    int checked=fdt_check_full(tree,size);
    if(checked)return checked;
    // vpr_match invokes this once on the full source and once on the small
    // output. No offsets carry over from one domain to the next.
    vf.tree=NULL;vf.count=0;
    memset(vf.names,0,sizeof vf.names);memset(vf.keys,0,sizeof vf.keys);
    uint16_t stack[VF_LEVELS];unsigned depth=0;
    int off=0;
    for(;;){
        int next=-1;
        uint32_t tag=fdt_next_tag(tree,off,&next);
        if(next<=off)return -FDT_ERR_TRUNCATED;
        if(tag==FDT_BEGIN_NODE){
            if(vf.count>=VF_NODES||depth>=VF_LEVELS||(!depth&&vf.count))return -FDT_ERR_NOSPACE;
            int n=0;const char *name=fdt_get_name(tree,off,&n);
            if(!name||n<0||(!depth&&(n||off)))return -FDT_ERR_BADSTRUCTURE;
            unsigned parent=depth?stack[depth-1]:0u,slot=bucket(parent,name,(unsigned)n);
            unsigned id=++vf.count;
            vf.rows[id]=(struct vf_row){off,0,(uint16_t)parent,vf.names[slot]};
            vf.names[slot]=(uint16_t)id;
            stack[depth++]=(uint16_t)id;
        }else if(tag==FDT_END_NODE){
            if(!depth)return -FDT_ERR_BADSTRUCTURE;
            depth--;
        }else if(tag==FDT_PROP){
            if(!depth)return -FDT_ERR_BADSTRUCTURE;
            int n=0;const char *key=NULL;
            const void *value=fdt_getprop_by_offset(tree,off,&key,&n);
            if(!value||!key||n<0)return -FDT_ERR_BADSTRUCTURE;
            if((strlen(key)==7&&!memcmp(key,"phandle",7))||
               (strlen(key)==13&&!memcmp(key,"linux,phandle",13))){
                if(n!=4||!insert(stack[depth-1],fdt32_ld((const fdt32_t*)value)))return -FDT_ERR_BADPHANDLE;
            }
        }else if(tag==FDT_END){
            if(depth||!vf.count)return -FDT_ERR_BADSTRUCTURE;
            vf.tree=tree;
            return 0;
        }else if(tag!=FDT_NOP)return -FDT_ERR_BADSTRUCTURE;
        off=next;
    }
}
static int vf_phandle(const void *tree,uint32_t key)
{
    if(tree!=vf.tree||!key||key==UINT32_MAX)return -FDT_ERR_BADPHANDLE;
    unsigned slot=hash_key(key);
    for(unsigned probe=0;probe<VF_PROBES;probe++,slot=(slot+1)&(VF_KEYS-1)){
        unsigned i=vf.keys[slot];
        if(!i)break;
        if(vf.rows[i].key==key)return vf.rows[i].offset;
    }
    return -FDT_ERR_NOTFOUND;
}
static int vf_path(const void *tree,const char *path)
{
    if(tree!=vf.tree||!path||*path!='/')return -FDT_ERR_BADPATH;
    unsigned id=1;
    while(*path){
        if(*path++!='/')return -FDT_ERR_BADPATH;
        if(!*path)break;
        unsigned len=0;
        while(path[len]&&path[len]!='/')len++;
        if(!len)return -FDT_ERR_BADPATH;
        unsigned slot=bucket(id,path,len),target=0;
        for(unsigned i=vf.names[slot];i;i=vf.rows[i].next){
            if(vf.rows[i].parent!=id)continue;
            int actual=0;const char *name=fdt_get_name(tree,vf.rows[i].offset,&actual);
            if(!name||actual<0)return -FDT_ERR_BADSTRUCTURE;
            if((unsigned)actual<len||memcmp(name,path,len))continue;
            if((unsigned)actual!=len&&(name[len]!='@'||memchr(path,'@',len)))continue;
            if(target)return -FDT_ERR_BADPATH;
            target=i;
        }
        if(!target)return -FDT_ERR_NOTFOUND;
        id=target;path+=len;
    }
    return vf.rows[id].offset;
}
static unsigned by_offset(int node)
{
    unsigned lo=1,hi=vf.count;
    while(lo<=hi){
        unsigned mid=lo+(hi-lo)/2;
        if(vf.rows[mid].offset==node)return mid;
        if(vf.rows[mid].offset<node)lo=mid+1;
        else hi=mid-1;
    }
    return 0;
}
static int vf_parent(const void *tree,int node)
{
    unsigned id=by_offset(node);
    if(tree!=vf.tree||!id)return -FDT_ERR_BADOFFSET;
    unsigned parent=vf.rows[id].parent;
    return parent?vf.rows[parent].offset:-FDT_ERR_NOTFOUND;
}
static int vf_depth(const void *tree,int node)
{
    unsigned id=by_offset(node);
    if(tree!=vf.tree||!id)return -FDT_ERR_BADOFFSET;
    int level=0;
    while(vf.rows[id].parent){level++;id=vf.rows[id].parent;}
    return level;
}

// All five substitutions are confined to the original exporter's internal
// resource queries. The unmodified matcher still validates BOTH FDTs.
static size_t vf_project(const void *,size_t,void *,size_t);
#define vlu_export vf_project
#define fdt_check_full vf_check
#define fdt_path_offset vf_path
#define fdt_node_offset_by_phandle vf_phandle
#define fdt_parent_offset vf_parent
#define fdt_node_depth vf_depth
#include "../ufs-linked/provider/export.c"
#undef fdt_node_depth
#undef fdt_parent_offset
#undef fdt_node_offset_by_phandle
#undef fdt_path_offset
#undef fdt_check_full
#undef vlu_export

size_t vlu_export(const void *input,size_t bytes,void *output,size_t capacity)
{
    if(selection.tree)return 0;
    size_t n=vf_project(input,bytes,output,capacity);
    memset(&vf,0,sizeof vf);
    return n;
}
