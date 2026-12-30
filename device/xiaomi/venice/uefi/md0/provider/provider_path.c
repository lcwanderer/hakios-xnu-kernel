// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "provider_path.h"

#define SOC "/soc/"
#define HC SOC "ufshc@1d84000"
#define PHY SOC "ufsphy_mem@1d80000"
#define OPP SOC "ufshc-opp-table"
#define GCC SOC "clock-controller@100000"
#define PM SOC "rsc@18900000/drv@2/"
#define RPM PM "clock-controller"
#define GIC SOC "interrupt-controller@17000000"
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
struct reader { const struct vpr_fdt *ops; const void *data; };

static uint32_t be(const uint8_t *p)
{
    return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}
static const uint8_t *prop(struct reader r,int node,const char *key,int size)
{
    int len=0;
    const uint8_t *p=node<0?NULL:r.ops->getprop(r.data,node,key,&len);
    return p&&len==size?p:NULL;
}
static int string(struct reader r,int node,const char *key,const char *expect,int n)
{
    const uint8_t *p=prop(r,node,key,n);
    if(!p)return 0;
    for(int i=0;i<n;i++)if(p[i]!=(uint8_t)expect[i])return 0;
    return 1;
}
#define IS(r,n,k,t) string(r,n,k,t,sizeof(t))
static int cells(struct reader r,int node,const char *key,const uint32_t *a,unsigned n)
{
    const uint8_t *p=prop(r,node,key,(int)n*4);
    if(!p)return 0;
    for(unsigned i=0;i<n;i++)if(be(p+4*i)!=a[i])return 0;
    return 1;
}
#define EQ(r,n,k,...) cells(r,n,k,(const uint32_t[]){__VA_ARGS__},sizeof((uint32_t[]){__VA_ARGS__})/4)
static int present(struct reader r,int n)
{
    if(n<0)return 0;
    int len=0;
    if(!r.ops->getprop(r.data,n,"status",&len))return len==-1; // -FDT_ERR_NOTFOUND
    return IS(r,n,"status","ok")||IS(r,n,"status","okay");
}
static int get(struct reader r,const char *path){return r.ops->path_offset(r.data,path);}
static int resolve(struct reader r,uint32_t ref)
{
    if(!ref||ref==UINT32_MAX)return -1;
    int n=r.ops->node_offset_by_phandle(r.data,ref);
    return present(r,n)&&EQ(r,n,"phandle",ref)?n:-1;
}
static uint32_t key(struct reader r,int n)
{
    const uint8_t *p=prop(r,n,"phandle",4);
    return p&&n>=0&&resolve(r,be(p))==n?be(p):0;
}
static int clocks(struct reader r,int n,unsigned phy,struct vpr_spec out[9])
{
    static const unsigned ids[2][9]={{174,8,173,186,176,4,184,180,182},
                                     {0,178,2,181,183,185,0,0,0}};
    static const char *const paths[2][9]={
        {GCC,GCC,GCC,GCC,GCC,RPM,GCC,GCC,GCC},
        {RPM,GCC,SOC "clock-controller@3b13040",GCC,GCC,GCC,
         SOC "clocks/ufs_phy_rx_symbol_0_clk",SOC "clocks/ufs_phy_rx_symbol_1_clk",
         SOC "clocks/ufs_phy_tx_symbol_0_clk"}};
    const uint8_t *p=prop(r,n,"clocks",phy?60:72);
    if(!p)return 0;
    for(unsigned i=0;i<9;i++){
        int node=resolve(r,be(p));
        unsigned nargs=phy&&i>=6?0u:1u;
        if(node<0||node!=get(r,paths[phy][i])||!EQ(r,node,"#clock-cells",nargs)||
           (nargs&&be(p+4)!=ids[phy][i]))return 0;
        out[i]=(struct vpr_spec){be(p),ids[phy][i]};
        p+=4+4*nargs;
    }
    return 1;
}
static int supply(struct reader r,int hc,int phy,struct vpr_resources *out)
{
    static const char *const names[]={"vcc-supply","vccq-supply","qcom,vccq-proxy-vote-supply",
        "qcom,vddp-ref-clk-supply","qcom,vccq-parent-supply","vdda-phy-supply","vdda-pll-supply",
        "vdda-qref-supply"};
    static const char *const regulators[]={
        PM "rpmh-regulator-l17b-e0/regulator-pmh0101-l17",
        PM "rpmh-regulator-l1g-e0/regulator-pmh0110-g-l1",
        PM "rpmh-regulator-l1g-e0/regulator-pmh0110-g-l1",
        PM "rpmh-regulator-l3f-e0/regulator-pmh0110-f-l3",
        PM "rpmh-regulator-s7g-e0/regulator-pmh0110-g-s7",
        PM "rpmh-regulator-l4i-e0/regulator-pmh0110-i-l4",
        PM "rpmh-regulator-l3g-e0/regulator-pmh0110-g-l3",
        PM "rpmh-regulator-l3i-e0/regulator-pmh0110-i-l3"};
    for(unsigned i=0;i<ARRAY_SIZE(names);i++){
        const uint8_t *p=prop(r,i<5?hc:phy,names[i],4);
        if(!p||resolve(r,be(p))<0||resolve(r,be(p))!=get(r,regulators[i]))return 0;
        out->rails[i]=be(p);
    }
    // The VCCQ proxy is a vote on VCCQ, not an eighth distinct regulator.
    for(unsigned i=0;i<8;i++)for(unsigned j=0;j<i;j++)
        if((out->rails[i]==out->rails[j])!=(i==2&&j==1))return 0;
    return 1;
}
static int paths(struct reader r,int hc,struct vpr_resources *out)
{
    static const char *const names[]={SOC "interconnect@f00000",SOC "interconnect@1",
                                     SOC "interconnect@31100000",SOC "interconnect@313C0000"};
    static const uint32_t ids[]={68,514,3,546};
    const uint8_t *p=prop(r,hc,"interconnects",32);
    if(!p||!IS(r,hc,"interconnect-names","ufs-ddr\0cpu-ufs"))return 0;
    for(unsigned i=0;i<4;i++,p+=8){
        int n=resolve(r,be(p));
        if(n<0||n!=get(r,names[i])||!EQ(r,n,"#interconnect-cells",1)||be(p+4)!=ids[i])return 0;
        out->paths[i]=(struct vpr_spec){be(p),ids[i]};
    }
    int parent=get(r,GIC),iommu=get(r,SOC "apps-smmu@2e00000"),its=get(r,GIC "/msi-controller@17040000");
    uint32_t g=key(r,parent),s=key(r,iommu),m=key(r,its);
    int len=0;
    if(r.ops->getprop(r.data,hc,"interrupt-parent",&len)||len!=-1)return 0;
    if(!g||!m||!s||!IS(r,parent,"compatible","arm,gic-v3")||!EQ(r,parent,"#interrupt-cells",3)||
       !EQ(r,get(r,"/soc"),"interrupt-parent",g)||!EQ(r,hc,"interrupts",2,329,4)||
       !IS(r,iommu,"compatible","qcom,qsmmu-v500")||!EQ(r,iommu,"#iommu-cells",2)||
       !EQ(r,hc,"iommus",s,96,0)||!EQ(r,hc,"depends-on-supply",s)||
       !IS(r,its,"compatible","arm,gic-v3-its")||!EQ(r,its,"#msi-cells",1)||!EQ(r,hc,"msi-parent",m,96))return 0;
    out->stream=(struct vpr_spec){s,96};out->msi=(struct vpr_spec){m,96};out->intid=4096+329;
    return 1;
}
static int rates(struct reader r,int hc,struct vpr_resources *out)
{
    int opp=get(r,OPP);
    uint32_t handle=key(r,opp);
    if(!handle||!EQ(r,hc,"operating-points-v2",handle)||!IS(r,opp,"compatible","operating-points-v2"))return 0;
    for(unsigned i=0;i<2;i++){
        int n=get(r,i?OPP "/opp-450000000":OPP "/opp-100000000");
        const uint8_t *p=prop(r,n,"opp-hz",72);
        out->level[i]=i?6:2;
        if(!present(r,n)||!p||!EQ(r,n,"opp-level",out->level[i]))return 0;
        for(unsigned j=0;j<9;j++){
            unsigned expected=j==0?(i?450000000u:100000000u):
                (j==3||j==4)?(i?403000000u:100000000u):0u;
            if(be(p+8*j)||be(p+8*j+4)!=expected)return 0;
            out->hz[i][j]=be(p+8*j+4);
        }
    }
    return 1;
}
static int collect(struct reader r,struct vpr_resources *out)
{
    int h=get(r,HC),p=get(r,PHY),g=get(r,GCC);
    int gpio=get(r,SOC "pinctrl@f000000");
    uint32_t gcc=key(r,g),tlmm=key(r,gpio);
    out->host=key(r,h);out->phy=key(r,p);
    if(!IS(r,0,"model","Qualcomm Technologies, Inc. Venice based on SM8950")||
       !EQ(r,0,"qcom,board-id",0x10008,0)||!out->host||!out->phy||
       !IS(r,h,"compatible","qcom,ufshc")||!IS(r,p,"compatible","qcom,ufs-phy-qmp-v5-art")||
       !IS(r,h,"reg-names","ufs_mem\0mcq\0ice")||!IS(r,p,"reg-names","phy_mem")||
       !EQ(r,h,"reg",0,0x1d84000,0,0x3000,0,0x1da0000,0,0x15000,0,0x1d88000,0,0x18000)||
       !EQ(r,p,"reg",0,0x1d80000,0,0x4000)||!EQ(r,h,"lanes-per-direction",2)||
       !EQ(r,p,"lanes-per-direction",2))return VPR_BOARD;
    if(!tlmm||!IS(r,gpio,"compatible","qcom,pebble-tlmm")||!EQ(r,gpio,"#gpio-cells",2)||
       !EQ(r,h,"reset-gpios",tlmm,226,1)||!gcc||!IS(r,g,"compatible","qcom,pebble-gcc\0syscon")||!EQ(r,g,"#reset-cells",1)||
       !IS(r,h,"reset-names","rst")||!EQ(r,h,"resets",gcc,29)||!EQ(r,h,"#reset-cells",1)||
       !IS(r,h,"phy-names","ufsphy")||!EQ(r,h,"phys",out->phy)||!EQ(r,p,"#phy-cells",0)||
       !EQ(r,p,"resets",out->host,0))return VPR_DEPENDENCY;
    out->device_reset_gpio=(struct vpr_spec){tlmm,226};
    out->host_reset=(struct vpr_spec){gcc,29};out->phy_reset=(struct vpr_spec){out->host,0};
    if(!IS(r,h,"clock-names","core_clk\0bus_aggr_clk\0iface_clk\0core_clk_unipro\0core_clk_ice\0ref_clk\0tx_lane0_sync_clk\0rx_lane0_sync_clk\0rx_lane1_sync_clk")||
       !IS(r,p,"clock-names","ref_clk_src\0ref_aux_clk\0qref_clk\0rx_sym0_mux_clk\0rx_sym1_mux_clk\0tx_sym0_mux_clk\0rx_sym0_phy_clk\0rx_sym1_phy_clk\0tx_sym0_phy_clk")||
       !clocks(r,h,0,out->clocks[0])||!clocks(r,p,1,out->clocks[1]))return VPR_CLOCK;
    if(!EQ(r,g,"#power-domain-cells",1)||!EQ(r,h,"power-domains",gcc,5)||
       !EQ(r,p,"power-domains",gcc,4)||!supply(r,h,p,out))return VPR_POWER;
    out->domains[0]=(struct vpr_spec){gcc,5};out->domains[1]=(struct vpr_spec){gcc,4};
    if(!paths(r,h,out))return VPR_PATH;
    return rates(r,h,out)?VPR_MATCH:VPR_OPP;
}
int vpr_match(const struct vpr_fdt *ops,const void *fdt,size_t bytes,struct vpr_resources *out)
{
    uintptr_t x=(uintptr_t)fdt,y=(uintptr_t)out,z=(uintptr_t)ops;
    if(!ops||!fdt||!out||(x&7)||(y&3)||bytes<56||bytes>(2u<<20)||
       x>UINTPTR_MAX-bytes||z>UINTPTR_MAX-sizeof *ops||y>UINTPTR_MAX-sizeof *out||
       (x<y+sizeof *out&&y<x+bytes)||(z<y+sizeof *out&&y<z+sizeof *ops))return VPR_INPUT;
    for(size_t i=0;i<sizeof *out;i++)((uint8_t*)out)[i]=0;
    if(!ops->check_full||!ops->path_offset||!ops->getprop||!ops->node_offset_by_phandle||
       be((const uint8_t*)fdt+4)!=bytes||ops->check_full(fdt,bytes))return VPR_INPUT;
    struct vpr_resources data={0};
    int rc=collect((struct reader){ops,fdt},&data);
    if(rc==VPR_MATCH)*out=data;
    return rc;
}
