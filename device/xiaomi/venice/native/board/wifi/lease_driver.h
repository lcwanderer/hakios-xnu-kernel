/* SPDX-License-Identifier: APSL-2.0 */
/* All state below belongs to the local Fig station. The existing bridge lock
 * guards updates. Observe only accepted TX and local, port-open, permitted RX.
 * No extra Rx queues, interrupts, subscriptions, packet writes or callbacks. */
#ifndef VENICE_WLAN_LEASE_DRIVER_H
#define VENICE_WLAN_LEASE_DRIVER_H
#include "lease.h"
static struct wl_lease wl_current;
static uint32_t wl_due;
static uint64_t wl_next;
static unsigned wl_serial;
static bool wl_status_emitted,wl_seen_lease;

static inline bool wl_is_en1(void)
{
    return __atomic_load_n(&venice_sta_bridge_active,__ATOMIC_ACQUIRE) &&
        venice_net_bridge_attached && venice_sta_bridge_attached &&
        venice_opt_wifi_net_unit==1 && venice_fig_net_link.unit==1 &&
        venice_sta_bridge_ctx.link_up && venice_sta_bridge_ctx.sta.state==VENICE_FIG_STA_PORT_OPEN;
}
static inline void wl_reset(void)
{
    wl_current=(struct wl_lease){0};
    wl_serial++;
    wl_seen_lease=false;
    wl_status_emitted=false;
    wl_next=0;
    __atomic_store_n(&wl_due,0,__ATOMIC_RELEASE);
}
static void __attribute__((noinline))
wl_on_local(const uint8_t *eth,size_t n,bool tx)
{
    if (!wl_is_en1()) return;
    struct wl_meta m;
    if (!wl_decode(eth,n,venice_sta_bridge_mac,tx,&m)) return;
    const struct venice_sta_bridge *sb=&venice_sta_bridge_ctx;
    if (!wl_observe(&wl_current,&m,tx,now_us(),sb->radio_epoch,sb->sta.peer_epoch,
            venice_fig_p201_ctx.join_epoch)) return;
    wl_serial++;
    wl_status_emitted=wl_seen_lease=false;
    wl_next=0;
    __atomic_store_n(&wl_due,1,__ATOMIC_RELEASE);
}
static bool wl_link_matches(uint64_t now)
{
    const struct venice_sta_bridge *sb=&venice_sta_bridge_ctx;
    return wl_is_en1() && wl_matches(&wl_current,now,sb->radio_epoch,sb->sta.peer_epoch,
                                      venice_fig_p201_ctx.join_epoch);
}
/* Only the existing worker calls this, never while holding the bridge,
 * resident or net output locks. No waiting for a new memory allocation. */
static bool __attribute__((noinline))
wl_en1_applied(uint32_t expected)
{
    ifnet_t ifp=NULL;
    if (ifnet_find_by_name("en1",&ifp) || !ifp) return false;
    ifaddr_t *list=NULL;
    uint16_t count=0;
    bool found=false;
    if (ifnet_subfamily(ifp)==IFNET_SUBFAMILY_WIFI &&
        !ifnet_get_address_list_family_internal(ifp,&list,&count,AF_INET,0,Z_NOWAIT,0) && list) {
        for (uint16_t i=0;i<count && list[i];i++) {
            struct sockaddr_in sin={0};
            if (!ifaddr_address(list[i],(struct sockaddr *)&sin,sizeof(sin)) &&
                sin.sin_family==AF_INET && sin.sin_len==sizeof(sin) &&
                wl_u32((const uint8_t *)&sin.sin_addr.s_addr)==expected) {found=true;break;}
        }
        ifnet_address_list_free_counted_by_internal(list,count);
    }
    (void)ifnet_release(ifp);
    return found;
}
static void __attribute__((noinline))
wl_lease_poll(void)
{
    /* Only one resident poller. No work before the first relevant event. */
    static uint64_t next_poll;
    uint64_t now=now_us();
    if (now<next_poll) return;
    next_poll=now+250000u;
    if (!lck_mtx_try_lock(&venice_sta_bridge_lock)) return;
    bool nak=wl_current.deadline==0;
    if (nak || !wl_link_matches(now)) {
        wl_reset();
        lck_mtx_unlock(&venice_sta_bridge_lock);
        tell("VENICE-WIFI6-LEASE: request=0 ack=0 applied=0\n");
        return;
    }
    if (now<wl_next) {lck_mtx_unlock(&venice_sta_bridge_lock);return;}
    unsigned generation=wl_serial;
    uint32_t expected=wl_current.local;
    bool ack=wl_current.ack;
    wl_next=now+(wl_seen_lease?1000000u:250000u);
    lck_mtx_unlock(&venice_sta_bridge_lock);
    bool applied=ack && wl_en1_applied(expected);
    if (!lck_mtx_try_lock(&venice_sta_bridge_lock)) return;
    bool publish=generation==wl_serial && wl_link_matches(now_us()) &&
        (!wl_status_emitted || applied!=wl_seen_lease);
    if (publish) {wl_seen_lease=applied;wl_status_emitted=true;}
    lck_mtx_unlock(&venice_sta_bridge_lock);
    if (publish) tell("VENICE-WIFI6-LEASE: request=1 ack=%u applied=%u\n",
                      (unsigned)ack,(unsigned)applied);
}
#endif
