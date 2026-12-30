// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "catalog.h"
#include "provider_path.h"
#include <libfdt.h>

// Loader is single-threaded and performs one bounded selection. Track only
// the *successful* public property reads, and retain no pointer after export.
struct selected_property { int node,length; const char *name; const void *value; };
static struct {
    const void *tree;
    struct selected_property items[192];
    int nodes[64];
    unsigned count,used,failed;
} selection;

static int add(int node)
{
    unsigned i=0;
    while(i<selection.used && selection.nodes[i]<node)i++;
    if(i<selection.used&&selection.nodes[i]==node)return 1;
    if(node<0||selection.used>=64)return 0;
    for(unsigned j=selection.used;j>i;j--)selection.nodes[j]=selection.nodes[j-1];
    selection.nodes[i]=node;selection.used++;
    return 1;
}
static const void *remember(const void *tree,int node,const char *key,int *length)
{
    const void *data=fdt_getprop(tree,node,key,length);
    if(!data)return NULL;
    if(tree!=selection.tree||*length<0||*length>256||strlen(key)>63)goto bad;
    for(unsigned i=0;i<selection.count;i++){
        struct selected_property *p=&selection.items[i];
        if(p->node==node&&strlen(p->name)==strlen(key)&&!memcmp(p->name,key,strlen(key))){
            if(data!=p->value||*length!=p->length)goto bad;
            return data;
        }
    }
    if(selection.count>=192||!add(node))goto bad;
    selection.items[selection.count++]=(struct selected_property){node,*length,key,data};
    return data;
bad:
    selection.failed=1;return NULL;
}
static int expand_parents(void)
{
    const void *tree=selection.tree;
    unsigned n=selection.used;
    int original[64];
    for(unsigned i=0;i<n;i++)original[i]=selection.nodes[i];
    for(unsigned i=0;i<n;i++){
        int at=original[i];
        for(unsigned depth=0;at!=0;depth++){
            if(depth>=12)return 0;
            at=fdt_parent_offset(tree,at);
            if(!add(at))return 0;
        }
    }
    return selection.used&&selection.nodes[0]==0;
}
static size_t serialize(void *out,size_t capacity)
{
    if(!expand_parents()||fdt_create(out,(int)capacity)||fdt_finish_reservemap(out))return 0;
    int depth=0;
    for(unsigned i=0;i<selection.used;i++){
        int node=selection.nodes[i];
        int level=fdt_node_depth(selection.tree,node),len=0;
        const char *name=fdt_get_name(selection.tree,node,&len);
        if(!name||len<0||len>80||level<0||level>depth)return 0;
        while(depth>level){if(fdt_end_node(out))return 0;depth--;}
        if(fdt_begin_node(out,name))return 0;
        depth++;
        for(unsigned j=0;j<selection.count;j++){
            const struct selected_property *p=&selection.items[j];
            if(p->node==node&&fdt_property(out,p->name,p->value,p->length))return 0;
        }
    }
    while(depth>0){if(fdt_end_node(out))return 0;depth--;}
    if(fdt_finish(out))return 0;
    size_t n=fdt_totalsize(out);
    return n<=capacity?n:0;
}

size_t vlu_export(const void *input,size_t bytes,void *output,size_t capacity)
{
    uintptr_t a=(uintptr_t)input,b=(uintptr_t)output;
    if(!input||!output||((a|b)&7u)||capacity<56||capacity>VLU_LIMIT||a>UINTPTR_MAX-bytes||
       b>UINTPTR_MAX-capacity||(a<b+capacity&&b<a+bytes)||selection.tree)return 0;
    const struct vpr_fdt watched={fdt_check_full,fdt_path_offset,remember,fdt_node_offset_by_phandle};
    const struct vpr_fdt regular={fdt_check_full,fdt_path_offset,fdt_getprop,fdt_node_offset_by_phandle};
    struct vpr_resources initial,again;
    memset(output,0,capacity);
    selection.tree=input;
    size_t n=0;
    if(!vpr_match(&watched,input,bytes,&initial)&&!selection.failed)n=serialize(output,capacity);
    if(!n||vpr_match(&regular,output,n,&again)||memcmp(&initial,&again,sizeof initial)){
        memset(output,0,capacity);n=0;
    }else memset((uint8_t*)output+n,0,capacity-n);
    memset(&selection,0,sizeof selection);
    return n;
}
