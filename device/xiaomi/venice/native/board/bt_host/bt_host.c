/*
 * Bluetooth: the side bluetoothd talks to, for a controller a driver of ours has brought up (include/board/bt.h).
 *
 * What bluetoothd opens, without BT_HCI_TRANSPORT in its environment (Darwin 27's as 16.7's):
 *   - the IORegistry service "bluetooth" (iokit/Kernel/BoardBluetooth.cpp): the address, and transport-encoding 3,
 *     "H4BC";
 *   - for H4BC, the kernel control com.apple.uart.sk.bluetooth (PF_SYSTEM, SOCK_STREAM). On it: getsockopt
 *     0x40105412 gives the UUID of a Skywalk channel, which it opens (os_channel_create) and through which the
 *     packets go, whole H4 packets a slot each; then the UART's settings on the same socket, as if it were one
 *     (TIOCGETA, cfmakeraw, a speed, TIOCSETA: kept and given back);
 *   - /dev/btwake, /dev/btreset and /dev/btpoweroff, which it opens and writes to (nothing is behind them here).
 * A thread of ours carries the packets: what bluetoothd writes, a whole H4 packet at a time, to the controller --
 * or answered here instead (board/bt_hci.h: what a controller that is not Broadcom's or Apple's does not answer as
 * bluetoothd wants) -- and what the controller says, as bluetoothd is to see it, into the channel.
 *
 * After HakiOS's MediaTek port (hakios-mt6768: redwood_btsk.c, redwood_mtkbt_skel.c) and the OnePlus Nord 2 port of
 * iOS built on it (frxncyyy/ios-denniz, piece 0721), both Apple Public Source License 2.0, as is this file.
 *
 * bt_quirks=BITS: what is answered or changed (board/bt_hci.h, default BT_Q_DEFAULT).
 *
 * The thread waits in the controller's receive -- on its UART's interrupt -- for as long as nothing comes from either
 * side, and is woken (the controller's kick) when bluetoothd writes: no polling while Bluetooth is idle.
 *
 * A controller without kick (board/bt_uart.c) is looked at every 5 ms, as before.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/queue.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/ttycom.h>
#include <sys/uio.h>
#include <sys/board/bt.h>
#include <skywalk/os_skywalk_private.h>

#include "bt_cache.h"
#include "bt_session.h"
#include "bt_audio_bridge.h"
#include "log.h"

HAKIOS_DEFINE_SAY(ml_get_interrupts_enabled())

static const struct board_bt_controller *controller;
static uint32_t quirks = BT_Q_DEFAULT;
static uint32_t trace;          /* bt_trace=N: the first N packets each way said in the log (their heads) */
static uint32_t said;           /* (how many have been) */
static uint32_t inq_diag;       /* bt_inq_diag=1: bounded (<=32 lines) Classic inquiry cmd/ev trace */
static uint32_t inq_diag_said;
static uint32_t btaudio_mode;   /* bt_a2dp_bridge=0/1/2: off(default)/observe/inject */
static bool live_flush_req;

_Static_assert(BTAUDIO_EPERM == EPERM, "BTAUDIO_EPERM mismatch");
_Static_assert(BTAUDIO_EBUSY == EBUSY, "BTAUDIO_EBUSY mismatch");
_Static_assert(BTAUDIO_ENODEV == ENODEV, "BTAUDIO_ENODEV mismatch");
_Static_assert(BTAUDIO_EINVAL == EINVAL, "BTAUDIO_EINVAL mismatch");
_Static_assert(BTAUDIO_EAGAIN == EAGAIN, "BTAUDIO_EAGAIN mismatch");
_Static_assert(BTAUDIO_EALREADY == EALREADY, "BTAUDIO_EALREADY mismatch");
_Static_assert(BTAUDIO_EMSGSIZE == EMSGSIZE, "BTAUDIO_EMSGSIZE mismatch");
_Static_assert(BTAUDIO_EPROTONOSUPPORT == EPROTONOSUPPORT, "BTAUDIO_EPROTONOSUPPORT mismatch");
_Static_assert(BTAUDIO_ENOTCONN == ENOTCONN, "BTAUDIO_ENOTCONN mismatch");

/* Dynamic sysctl backing values (atomic, updated by carry(); zero __init_entry_set growth). */
static int g_bt_ctl_bridge_mode;
static int g_bt_ctl_link_state;
static int g_bt_ctl_a2dp_codec;
static int g_bt_ctl_sco_state;
static int g_bt_ctl_aacp_frames;
static int g_bt_ctl_a2dp_frames;

/* Lock-free audio-v10 BT route handoff state (zero lock inversion with audio.c). */
static uint32_t g_bt_audio_caps;
static uint32_t g_bt_a2dp_rate;
static uint32_t g_bt_hfp_rate;
static uint32_t g_bt_active_route_mask;
static uint16_t btaudio_avdtp_tx_mtu;
static bool btaudio_bt_ops_registered;
static int g_bt_pm_stream_desired;
static int g_bt_pm_stream_reported;

static uint32_t bt_wifi_coex_req;
static uint64_t bt_wifi_coex_req_ns;
static void (*bt_wifi_coex_kick_fn)(void);

void venice_bt_wifi_join_coex(bool active);
void
venice_bt_wifi_join_coex(bool active)
{
	uint64_t now = 0u;
	if (active) {
		absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	}
	__atomic_store_n(&bt_wifi_coex_req_ns, now, __ATOMIC_RELEASE);
	__atomic_store_n(&bt_wifi_coex_req, active ? 1u : 0u, __ATOMIC_RELEASE);
	void (*kfn)(void) = __atomic_load_n(&bt_wifi_coex_kick_fn, __ATOMIC_ACQUIRE);
	if (kfn != NULL) {
		kfn();
	}
}

static void
btaudio_sync_pm_stream(void)
{
	int want = __atomic_load_n(&g_bt_pm_stream_desired, __ATOMIC_ACQUIRE);
	int prev = __atomic_load_n(&g_bt_pm_stream_reported, __ATOMIC_ACQUIRE);
	if (want != prev &&
	    __atomic_compare_exchange_n(&g_bt_pm_stream_reported, &prev, want,
	        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		hakios_audio_bt_note_active(want);
	}
}

static uint32_t
btaudio_bt_get_caps(void)
{
	return __atomic_load_n(&g_bt_audio_caps, __ATOMIC_ACQUIRE);
}

static uint32_t
btaudio_bt_get_sample_rate(uint32_t route)
{
	if (route == HAKIOS_AUDIO_ROUTE_BT_A2DP) {
		return __atomic_load_n(&g_bt_a2dp_rate, __ATOMIC_ACQUIRE);
	}
	if (route == HAKIOS_AUDIO_ROUTE_BT_HFP) {
		return __atomic_load_n(&g_bt_hfp_rate, __ATOMIC_ACQUIRE);
	}
	return 0u;
}

static int
btaudio_bt_activate(uint32_t route)
{
	uint32_t need;
	uint32_t caps;

	if (route == HAKIOS_AUDIO_ROUTE_BT_A2DP) {
		need = HAKIOS_AUDIO_BT_CAP_A2DP;
	} else if (route == HAKIOS_AUDIO_ROUTE_BT_HFP) {
		need = HAKIOS_AUDIO_BT_CAP_HFP;
	} else {
		return EINVAL;
	}
	caps = __atomic_load_n(&g_bt_audio_caps, __ATOMIC_ACQUIRE);
	if ((caps & need) == 0u) {
		return ENOTCONN;
	}
	(void)__atomic_fetch_or(&g_bt_active_route_mask, need, __ATOMIC_ACQ_REL);
	return 0;
}

static int
btaudio_bt_deactivate(uint32_t route)
{
	uint32_t bit = 0u;

	if (route == HAKIOS_AUDIO_ROUTE_BT_A2DP) {
		bit = HAKIOS_AUDIO_BT_CAP_A2DP;
	} else if (route == HAKIOS_AUDIO_ROUTE_BT_HFP) {
		bit = HAKIOS_AUDIO_BT_CAP_HFP;
	}
	if (bit != 0u) {
		(void)__atomic_fetch_and(&g_bt_active_route_mask, ~bit, __ATOMIC_ACQ_REL);
	}
	return 0;
}

static const struct hakios_audio_bt_ops btaudio_bt_ops = {
	.version = HAKIOS_AUDIO_BT_OPS_VERSION,
	.struct_size = HAKIOS_AUDIO_BT_OPS_SIZE,
	.get_caps = btaudio_bt_get_caps,
	.get_sample_rate = btaudio_bt_get_sample_rate,
	.activate = btaudio_bt_activate,
	.deactivate = btaudio_bt_deactivate,
};

static void
btaudio_try_register_audio_ops(void)
{
	if (!__atomic_load_n(&btaudio_bt_ops_registered, __ATOMIC_ACQUIRE) &&
	    hakios_audio_register_bt_ops(&btaudio_bt_ops) == 0) {
		__atomic_store_n(&btaudio_bt_ops_registered, true, __ATOMIC_RELEASE);
	}
}

SYSCTL_DECL(_kern);
static struct sysctl_oid btaudio_oid_bridge_mode = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_bridge_mode, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_bridge_mode, 0, sysctl_handle_int, "I",
    "Bluetooth A2DP/SCO bridge mode (0=off, 1=observe, 2=inject)");
static struct sysctl_oid btaudio_oid_link_state = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_link_state, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_link_state, 0, sysctl_handle_int, "I",
    "Bluetooth AirPods link state (0=idle..6=streaming)");
static struct sysctl_oid btaudio_oid_a2dp_codec = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_a2dp_codec, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_a2dp_codec, 0, sysctl_handle_int, "I",
    "Bluetooth AVDTP codec (0=none, 1=SBC, 2=AAC-LC, 255=vendor)");
static struct sysctl_oid btaudio_oid_sco_state = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_sco_state, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_sco_state, 0, sysctl_handle_int, "I",
    "Bluetooth HFP SCO state (0=idle, 1=pending, 2=connected, 3=disconnecting)");
static struct sysctl_oid btaudio_oid_aacp_frames = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_aacp_frames, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_aacp_frames, 0, sysctl_handle_int, "I",
    "Bluetooth validated AACP PSM 0x1001 frame count");
static struct sysctl_oid btaudio_oid_a2dp_frames = SYSCTL_STRUCT_INIT(_kern, OID_AUTO,
    hakios_bt_a2dp_frames, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_ctl_a2dp_frames, 0, sysctl_handle_int, "I",
    "Bluetooth observed/bridged A2DP media frame count");

/*
 * sysctl kern.hakios.bt_trace=N: the next N packets said, from now -- what happens as a device is paired, without a
 * boot's worth of packets before it. Advertising reports (LE Advertising Report, LE Extended Advertising Report) are
 * left out of those: in a busy place they are most of what the controller says. Read: how many are still to be said.
 */
static uint32_t trace_some;

static int
trace_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2, oidp)
	uint32_t left = trace > said ? trace - said : 0;
	int error = sysctl_handle_int(oidp, &left, 0, req);

	if (error == 0 && req->newptr != USER_ADDR_NULL) {
		trace_some = 1;
		said = 0;
		trace = left;
	}
	return error;
}
SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, bt_trace, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, trace_sysctl, "I",
    "Bluetooth: the next N packets between bluetoothd and the controller said in the log (advertising reports left out)");

/* a packet's head in the log, while bt_trace lasts: > to the controller, < from it, = answered here, ~ sent in its place */
static void
trace_packet(char way, const uint8_t *p, unsigned n)
{
	char line[3 * 24 + 1];
	unsigned at = 0;

	if (said >= trace) {
		return;
	}
	if (trace_some && n >= 4 && p[0] == BT_H4_EVENT && p[1] == 0x3e && (p[3] == 0x02 || p[3] == 0x0d)) {
		return;
	}
	said++;
	for (unsigned i = 0; i < n && i < 24; i++) {
		at += (unsigned)snprintf(line + at, sizeof(line) - at, "%02x ", p[i]);
	}
	say("bt: %c#%u %u bytes: %s%s\n", way, said, n, line, n > 24 ? "..." : "");
}

static LCK_GRP_DECLARE(bt_host_lck_grp, "board-bt");
static LCK_MTX_DECLARE(bt_host_lock, &bt_host_lck_grp);

/* what bluetoothd wrote, not sent yet (a line: whole packets, perhaps the start of one more), and the whole packets for
 * bluetoothd not in the channel yet (a ring): board/bt_queue.h, under bt_host_lock */
static uint8_t tx_bytes[16384], rx_bytes[32768];
static struct bt_line tx_line = { tx_bytes, sizeof(tx_bytes), 0 };
static struct bt_ring rx_ring_queue = { rx_bytes, sizeof(rx_bytes), 0, 0 };
static uint32_t tx_dropped, rx_dropped, answered_here, sent, received;

/* ---- the Skywalk pipe -------------------------------------------------------------------------------------- */

static nexus_controller_t pipe_controller;
static uuid_t pipe_domain, pipe_provider, pipe_instance;
static bool pipe_ready;
static uintptr_t pipe_context;
static kern_channel_ring_t tx_ring, rx_ring;
static kern_pbufpool_t tx_pool, rx_pool;
static uint32_t channel_generation;
static uint32_t rx_deferred;
static uint32_t rx_retries;
static bool rx_retry_needed;                    /* pipe_sync_rx deferred on alloc/attach; retry notify from carry() */
static bool channel_open;                       /* bluetoothd has the channel: what the controller says is queued for it */
static bool tx_waiting;                         /* a packet of bluetoothd's is left in the TX ring for want of room */

static errno_t pipe_domain_init(__unused kern_nexus_domain_provider_t d) { return 0; }
static void pipe_domain_fini(__unused kern_nexus_domain_provider_t d) { }

static errno_t
pipe_pre_connect(__unused kern_nexus_provider_t p, proc_t who, kern_nexus_t nexus, __unused nexus_port_t port, kern_channel_t channel,
    void **context)
{
	errno_t error = kern_nexus_get_pbufpool(nexus, &tx_pool, &rx_pool);

	*context = channel;
	say("bt: the channel opened by pid %d (%d)\n", proc_pid(who), error);
	/* (without its pools a TX packet could not be given back, nor an RX one made: the channel is refused) */
	return error != 0 ? error : (tx_pool == NULL || rx_pool == NULL) ? ENOMEM : 0;
}

/* a channel opened: a session of bluetoothd's begins, with nothing of the last one's (what the controller said for it, the
 * start of a packet it did not finish) */
static errno_t
pipe_connected(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c)
{
	lck_mtx_lock(&bt_host_lock);
	rx_ring_queue.head = rx_ring_queue.count = 0;
	tx_line.count = 0;
	tx_waiting = false;
	rx_retry_needed = false;
	channel_generation++;
	channel_open = true;
	lck_mtx_unlock(&bt_host_lock);
	return 0;
}
static void pipe_pre_disconnect(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c) { }

static void
pipe_disconnected(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c)
{
	uint32_t had_active;

	lck_mtx_lock(&bt_host_lock);
	channel_open = false;
	tx_waiting = false;
	rx_retry_needed = false;
	tx_line.count = 0;
	__atomic_store_n(&g_bt_audio_caps, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_a2dp_rate, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_hfp_rate, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_pm_stream_desired, 0, __ATOMIC_RELEASE);
	had_active = __atomic_exchange_n(&g_bt_active_route_mask, 0u, __ATOMIC_ACQ_REL);
	lck_mtx_unlock(&bt_host_lock);
	btaudio_sync_pm_stream();
	if (had_active != 0u) {
		(void)hakios_audio_bt_disconnect(ENOTCONN);
	}
	say("bt: the channel closed\n");
}

static errno_t
pipe_ring_init(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_t c, kern_channel_ring_t ring,
    boolean_t is_tx, void **context)
{
	lck_mtx_lock(&bt_host_lock);
	if (is_tx) {
		tx_ring = ring;
	} else {
		rx_ring = ring;
	}
	lck_mtx_unlock(&bt_host_lock);
	*context = ring;
	return 0;
}

static void
pipe_ring_fini(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring)
{
	lck_mtx_lock(&bt_host_lock);
	if (ring == tx_ring) {
		tx_ring = NULL;
	} else if (ring == rx_ring) {
		rx_ring = NULL;
	}
	lck_mtx_unlock(&bt_host_lock);
}

static errno_t
pipe_slot_init(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_ring_t r, channel_slot_t slot,
    __unused uint32_t index, struct kern_slot_prop **properties, void **context)
{
	*properties = NULL;
	*context = slot;
	return 0;
}

static void pipe_slot_fini(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, __unused kern_channel_ring_t r,
    __unused channel_slot_t s, __unused uint32_t index) { }

/* bytes bluetoothd wrote into the line for the controller; false when there is no room for them (they are dropped) */
static bool
tx_put_locked(const uint8_t *bytes, size_t length)
{
	if (length > tx_line.size || !bt_line_put(&tx_line, bytes, (unsigned)length)) {
		tx_dropped += (uint32_t)length;
		return false;
	}
	return true;
}

/*
 * What bluetoothd put into the channel's TX ring: into the line, its slots given back -- as far as the line has room. A
 * packet it has no room for yet is left in its slot, and those after it, in their order: the channel is told once the
 * line has drained (carry), and bluetoothd's next sync takes them. (One longer than the whole line could never go: it is
 * dropped.) A command or an ACL packet thrown away instead would leave bluetoothd waiting for an answer, or for the
 * credit of a packet, that never comes.
 */
static errno_t
pipe_sync_tx(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_channel_slot_t slot = kern_channel_get_next_slot(ring, NULL, NULL), last = NULL;

	while (slot != NULL) {
		kern_packet_t packet = kern_channel_slot_get_packet(ring, slot);

		if (packet != 0) {
			kern_buflet_t buflet = kern_packet_get_next_buflet(packet, NULL);
			uint8_t *base = buflet != NULL ? kern_buflet_get_data_address(buflet) : NULL;
			uint32_t length = base != NULL ? kern_buflet_get_data_length(buflet) : 0;
			bool room = true;

			if (length > 0) {
				lck_mtx_lock(&bt_host_lock);
				if (length <= tx_line.size && length > tx_line.size - tx_line.count) {
					room = false;
					tx_waiting = true;
				} else {
					(void)tx_put_locked(base + kern_buflet_get_data_offset(buflet), length);
				}
				lck_mtx_unlock(&bt_host_lock);
			}
			if (!room) {
				break;
			}
			(void)kern_channel_slot_detach_packet(ring, slot, packet);
			if (tx_pool != NULL) {
				kern_pbufpool_free(tx_pool, packet);
			}
		}
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	(void)kern_channel_reclaim(ring);
	if (last != NULL && controller != NULL && controller->kick != NULL) {
		controller->kick();     /* (the thread, waiting for the controller, takes what came) */
	}
	return 0;
}

/* the packets for bluetoothd into the RX ring's free slots, a packet a slot */
static errno_t
pipe_sync_rx(__unused kern_nexus_provider_t p, __unused kern_nexus_t n, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_channel_slot_t slot, last = NULL;

	(void)kern_channel_reclaim(ring);
	slot = kern_channel_get_next_slot(ring, NULL, NULL);
	lck_mtx_lock(&bt_host_lock);
	while (slot != NULL && rx_ring_queue.count > 0 && rx_pool != NULL) {
		kern_packet_t packet = 0;
		kern_buflet_t buflet;
		uint8_t *base;
		unsigned length = bt_ring_next(&rx_ring_queue);

		if (length == 0 || length > rx_ring_queue.count) {
			(void)bt_ring_take(&rx_ring_queue, NULL);      /* (cannot be: only whole packets are queued) */
			break;
		}
		if (kern_pbufpool_alloc_nosleep(rx_pool, 1, &packet) != 0 || packet == 0) {
			rx_deferred++;
			rx_retry_needed = true;
			break;
		}
		buflet = kern_packet_get_next_buflet(packet, NULL);
		base = buflet != NULL ? kern_buflet_get_data_address(buflet) : NULL;
		if (base == NULL || kern_buflet_get_data_limit(buflet) < length) {
			kern_pbufpool_free(rx_pool, packet);
			(void)bt_ring_take(&rx_ring_queue, NULL);      /* (one that does not fit a slot: dropped) */
			rx_dropped++;
			continue;
		}
		struct bt_ring next;
		if (!venice_bt_stage_rx(&rx_ring_queue, &next, base, length) ||
		    kern_buflet_set_data_offset(buflet, 0) ||
		    kern_buflet_set_data_length(buflet, (uint16_t)length) ||
		    kern_packet_finalize(packet) ||
		    kern_channel_slot_attach_packet(ring, slot, packet) != 0) {
			rx_deferred++;
			rx_retry_needed = true;
			kern_pbufpool_free(rx_pool, packet);
			break;
		}
		rx_ring_queue = next;
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	if (rx_ring_queue.count == 0) {
		rx_retry_needed = false;
	}
	lck_mtx_unlock(&bt_host_lock);
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	return 0;
}

/*
 * A whole packet for bluetoothd: queued while it has the channel (else dropped: a session that has not begun is not to
 * get it), and the channel told. Told under the lock: pipe_ring_fini takes it before the ring goes away, so the ring is
 * not one a closing channel has freed; and telling only wakes whoever waits on the channel (na_notify), never coming
 * back into pipe_sync_rx.
 */
static bool
deliver(const uint8_t *packet, unsigned length, uint32_t generation)
{
	bool enqueued = false;

	lck_mtx_lock(&bt_host_lock);
	if (!channel_open || generation != channel_generation || !bt_ring_put(&rx_ring_queue, packet, length)) {
		rx_dropped++;
	} else {
		enqueued = true;
		if (rx_ring != NULL) {
			(void)kern_channel_notify(rx_ring, 0);
		}
	}
	lck_mtx_unlock(&bt_host_lock);
	return enqueued;
}

/* what pipe_make made, taken away again, the last first (what it did not get to is null) */
static void
pipe_unmake(void)
{
	lck_mtx_lock(&bt_host_lock);
	pipe_ready = false;
	lck_mtx_unlock(&bt_host_lock);
	if (pipe_controller != NULL) {
		if (!uuid_is_null(pipe_instance)) {
			(void)kern_nexus_controller_free_provider_instance(pipe_controller, pipe_instance);
			uuid_clear(pipe_instance);
		}
		if (!uuid_is_null(pipe_provider)) {
			(void)kern_nexus_controller_deregister_provider(pipe_controller, pipe_provider);
			uuid_clear(pipe_provider);
		}
		kern_nexus_controller_destroy(pipe_controller);
		pipe_controller = NULL;
	}
	if (!uuid_is_null(pipe_domain)) {
		(void)kern_nexus_deregister_domain_provider(pipe_domain);
		uuid_clear(pipe_domain);
	}
}

static int
pipe_make(void)
{
	nexus_attr_t attributes = NULL;
	errno_t error;
	struct kern_nexus_domain_provider_init domain = {
		.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION, .nxdpi_flags = 0,
		.nxdpi_init = pipe_domain_init, .nxdpi_fini = pipe_domain_fini,
	};
	struct kern_nexus_provider_init provider = {
		.nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION, .nxpi_flags = NXPIF_VIRTUAL_DEVICE,
		.nxpi_pre_connect = pipe_pre_connect, .nxpi_connected = pipe_connected, .nxpi_pre_disconnect = pipe_pre_disconnect,
		.nxpi_disconnected = pipe_disconnected, .nxpi_ring_init = pipe_ring_init, .nxpi_ring_fini = pipe_ring_fini,
		.nxpi_slot_init = pipe_slot_init, .nxpi_slot_fini = pipe_slot_fini, .nxpi_sync_tx = pipe_sync_tx,
		.nxpi_sync_rx = pipe_sync_rx, .nxpi_tx_doorbell = NULL,
	};
	struct kern_nexus_init instance = { .nxi_version = KERN_NEXUS_CURRENT_VERSION, .nxi_flags = 0 };

	read_random(&pipe_context, sizeof(pipe_context));
	if ((error = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE, (const uint8_t *)"board_bt", &domain, sizeof(domain),
	    &pipe_domain)) != 0 || (error = kern_nexus_controller_create(&pipe_controller)) != 0 ||
	    (error = kern_nexus_attr_create(&attributes)) != 0) {
		say("bt: the Skywalk pipe cannot be made (%d)\n", error);
		pipe_unmake();
		return error;
	}
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_ANONYMOUS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_TX_RINGS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_RX_RINGS, 1);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_TX_SLOTS, 64);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_RX_SLOTS, 128);
	(void)kern_nexus_attr_set(attributes, NEXUS_ATTR_SLOT_BUF_SIZE, 2048);
	error = kern_nexus_controller_register_provider(pipe_controller, pipe_domain, (const uint8_t *)"com.apple.nexus.board_bt",
	    &provider, sizeof(provider), attributes, &pipe_provider);
	kern_nexus_attr_destroy(attributes);
	if (error == 0) {
		error = kern_nexus_controller_alloc_provider_instance(pipe_controller, pipe_provider, (const void *)pipe_context, NULL,
		    &pipe_instance, &instance);
	}
	if (error != 0) {
		say("bt: the Skywalk pipe cannot be made (%d)\n", error);
		pipe_unmake();
		return error;
	}
	lck_mtx_lock(&bt_host_lock);
	pipe_ready = true;
	lck_mtx_unlock(&bt_host_lock);
	return 0;
}

/* ---- the kernel control ------------------------------------------------------------------------------------ */

/* struct termios of an arm64 program: its flags and speeds 64 bits each, 20 control characters */
struct program_termios {
	uint64_t c_iflag, c_oflag, c_cflag, c_lflag;
	uint8_t c_cc[20];
	uint8_t padding[4];
	uint64_t c_ispeed, c_ospeed;
};
_Static_assert(sizeof(struct program_termios) == 72, "an arm64 program's termios");

#define OPTION_CHANNEL_UUID     0x40105412u     /* getsockopt: the Skywalk channel's UUID */
#define OPTION_TIOCGETA         0x40487413u
#define OPTION_TIOCSETA         0x80487414u
#define OPTION_TIOCSETAW        0x80487415u
#define OPTION_TIOCSETAF        0x80487416u

static struct program_termios termios = { .c_cflag = CS8 | CREAD | CLOCAL, .c_ispeed = 3000000, .c_ospeed = 3000000 };
static kern_ctl_ref control;

/*
 * One socket at a time, the unit of the one connected (under bt_host_lock): there is one line, one UART's settings, and a
 * second socket's connect would have emptied the line under the first one's half-written packet, its writes run into
 * the first one's, its settings taken for the UART's. Another is refused while one is connected (EBUSY), and what is
 * not the connected one's is refused too.
 */
static bool client_connected;
static u_int32_t client_unit;

/* (under bt_host_lock) */
static bool
is_client_locked(u_int32_t unit)
{
	return client_connected && client_unit == unit;
}

static errno_t
control_connect(__unused kern_ctl_ref r, struct sockaddr_ctl *address, __unused void **context)
{
	char name[32] = "";
	u_int32_t had = 0;
	bool busy;

	lck_mtx_lock(&bt_host_lock);
	if (!(busy = client_connected)) {
		client_connected = true;
		client_unit = address->sc_unit;
		tx_line.count = 0;              /* (nothing of a socket before this one's) */
	} else {
		had = client_unit;
	}
	lck_mtx_unlock(&bt_host_lock);
	proc_selfname(name, sizeof(name));
	if (busy) {
		say("bt: com.apple.uart.sk.bluetooth: %s (pid %d, unit %u) refused: unit %u has it\n", name, proc_selfpid(),
		    address->sc_unit, had);
		return EBUSY;
	}
	say("bt: com.apple.uart.sk.bluetooth connected by %s (pid %d, unit %u)\n", name, proc_selfpid(), address->sc_unit);
	return 0;
}

/* (also called for a socket whose connect was refused, with its own unit: the connected one is let go only by its own) */
static errno_t
control_disconnect(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context)
{
	bool was;

	lck_mtx_lock(&bt_host_lock);
	if ((was = is_client_locked(unit))) {
		client_connected = false;
		live_flush_req = true;
	}
	lck_mtx_unlock(&bt_host_lock);
	if (was) {
		say("bt: com.apple.uart.sk.bluetooth unit %u disconnected (%u sent, %u received, %u answered here)\n", unit, sent,
		    received, answered_here);
	}
	return 0;
}

/* (written to the socket itself: the same as into the channel) -- all of a write or none of it: the start of a packet
 * left in the line would have the next one's bytes taken for the rest of it */
static errno_t
control_send(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, mbuf_t m, __unused int flags)
{
	errno_t error = 0;
	size_t tx_length = 0;

	for (mbuf_t part = m; part != NULL; part = mbuf_next(part)) {
		tx_length += mbuf_len(part);
	}
	lck_mtx_lock(&bt_host_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
	} else if (tx_length > tx_line.size - tx_line.count) {
		tx_dropped += (uint32_t)tx_length;
		error = ENOBUFS;
	} else {
		for (mbuf_t part = m; part != NULL; part = mbuf_next(part)) {
			(void)bt_line_put(&tx_line, mbuf_data(part), (unsigned)mbuf_len(part));
		}
	}
	lck_mtx_unlock(&bt_host_lock);
	mbuf_freem(m);
	if (error == 0 && controller != NULL && controller->kick != NULL) {
		controller->kick();
	}
	return error;
}

static errno_t
control_setopt(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, int option, void *data, size_t length)
{
	uint32_t o = (uint32_t)option;
	errno_t error = 0;

	lck_mtx_lock(&bt_host_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
	} else if ((o == OPTION_TIOCSETA || o == OPTION_TIOCSETAW || o == OPTION_TIOCSETAF) && data != NULL &&
	    length == sizeof(termios)) {
		memcpy(&termios, data, sizeof(termios));        /* (kept, and given back by TIOCGETA) */
	}
	lck_mtx_unlock(&bt_host_lock);
	return error;
}

static errno_t
control_getopt(__unused kern_ctl_ref r, u_int32_t unit, __unused void *context, int option, void *data, size_t *length)
{
	uint32_t o = (uint32_t)option;
	errno_t error = 0;

	lck_mtx_lock(&bt_host_lock);
	if (!is_client_locked(unit)) {
		error = ENOTCONN;
		*length = 0;
	} else if (o == OPTION_CHANNEL_UUID && data != NULL && *length >= sizeof(uuid_t) && pipe_ready) {
		memcpy(data, pipe_instance, sizeof(uuid_t));
		*length = sizeof(uuid_t);
	} else if (o == OPTION_TIOCGETA && data != NULL && *length >= sizeof(termios)) {
		memcpy(data, &termios, sizeof(termios));
		*length = sizeof(termios);
	} else {
		*length = 0;
	}
	lck_mtx_unlock(&bt_host_lock);
	return error;
}

static int
control_register(void)
{
	struct kern_ctl_reg reg;
	errno_t error;

	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
	reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_sendsize = 65536;
	reg.ctl_recvsize = 65536;
	reg.ctl_connect = control_connect;
	reg.ctl_disconnect = control_disconnect;
	reg.ctl_send = control_send;
	reg.ctl_setopt = control_setopt;
	reg.ctl_getopt = control_getopt;
	if ((error = ctl_register(&reg, &control)) != 0) {
		say("bt: the kernel control com.apple.uart.sk.bluetooth cannot be registered (%d)\n", error);
		control = NULL;
	}
	return error;
}

/* ---- /dev/btwake, /dev/btreset, /dev/btpoweroff: opened and written to by bluetoothd; nothing behind them --------- */

static int node_open(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p) { return 0; }
static int node_close(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p) { return 0; }
static int node_read(__unused dev_t d, __unused struct uio *u, __unused int f) { return 0; }
static const char *const node_names[] = { "btwake", "btreset", "btpoweroff" };

/* what bluetoothd writes is taken, and nothing done with it -- but said, the first times: what it asks of these nodes is
 * for a phone's log to show (a reset, the power, the wake line), before anything is put behind them */
static int
node_write(dev_t dev, struct uio *uio, __unused int f)
{
	static unsigned node_messages;
	uint8_t bytes[8];
	user_ssize_t length = uio_resid(uio);
	int error = 0;

	if (length > 0 && node_messages < 40) {
		size_t n = length < (user_ssize_t)sizeof(bytes) ? (size_t)length : sizeof(bytes);

		if ((error = uiomove((caddr_t)bytes, (int)n, uio)) == 0) {
			node_messages++;
			say("bt: bluetoothd wrote %lld bytes to /dev/%s, the first %02x (nothing is behind it)\n", (long long)length,
			    minor(dev) < 3 ? node_names[minor(dev)] : "?", bytes[0]);
		}
	}
	uio_setresid(uio, 0);
	return error;
}
static int node_select(__unused dev_t d, __unused int w, __unused void *wql, __unused struct proc *p) { return 1; }

static int
node_ioctl(__unused dev_t dev, u_long command, caddr_t data, __unused int flag, __unused struct proc *p)
{
	switch (command) {
	case TIOCGETA: {
		struct termios *t = (struct termios *)(void *)data;

		bzero(t, sizeof(*t));
		t->c_cflag = CS8 | CREAD | CLOCAL | HUPCL;
		t->c_ispeed = t->c_ospeed = 3000000;
		return 0;
	}
	case TIOCSETA: case TIOCSETAW: case TIOCSETAF: case TIOCEXCL: case TIOCNXCL: case TIOCSDTR: case TIOCCDTR:
	case TIOCMBIS: case TIOCMBIC: case TIOCMSET: case TIOCFLUSH: case TIOCSBRK: case TIOCCBRK: case TIOCDRAIN:
	case FIONBIO: case FIOASYNC:
		return 0;
	case TIOCMGET:
		*(int *)(void *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR;
		return 0;
	case FIONREAD:
		*(int *)(void *)data = 0;
		return 0;
	default:
		return ENOTTY;
	}
}

static const struct cdevsw node_cdevsw = {
	.d_open = node_open, .d_close = node_close, .d_read = node_read, .d_write = node_write, .d_ioctl = node_ioctl,
	.d_stop = eno_stop, .d_reset = eno_reset, .d_select = node_select, .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static int node_major = -1;
static void *node_handles[3];

static void
nodes_remove(void)
{
	for (unsigned i = 0; i < 3; i++) {
		if (node_handles[i] != NULL) {
			devfs_remove(node_handles[i]);
			node_handles[i] = NULL;
		}
	}
	if (node_major >= 0) {
		(void)cdevsw_remove(node_major, &node_cdevsw);
		node_major = -1;
	}
}

/* ---- /dev/hakios-btaudio: A2DP encoded frame rings + HFP SCO control (gated by bt_a2dp_bridge) ---- */

static lck_mtx_t btaudio_io_lock; /* initialized via lck_mtx_init() in board_bt_start() */
static bool btaudio_io_lock_inited;
static struct btaudio_ring btaudio_rx_ring;
static struct btaudio_ring btaudio_tx_ring;
static struct btaudio_status btaudio_snap;
static uint8_t btaudio_tx_stage[BTAUDIO_FRAME_MAX_PAYLOAD];
static uint8_t btaudio_rx_stage[sizeof(struct btaudio_frame_hdr) + BTAUDIO_FRAME_MAX_PAYLOAD];
static uint8_t btaudio_tx_acl_buf[5u + 4u + 12u + 1u + BTAUDIO_FRAME_MAX_PAYLOAD];
static uint8_t btaudio_sco_pend_cmd[64];
static unsigned btaudio_sco_pend_len;
static bool btaudio_gain_pend;
static uint8_t btaudio_gain_mute, btaudio_gain_mic, btaudio_gain_spk;
static uint16_t btaudio_tx_seq;
static uint32_t btaudio_tx_ts;
static uint32_t btaudio_sco_errors;
static uint32_t btaudio_tx_gen;
static uint32_t btaudio_last_gen;
static int btaudio_major = -1;
static void *btaudio_node;
static bool btaudio_sysctls_registered;

static bool
btaudio_publish_snap_locked(uint32_t generation, const struct bt_airpods_state *ap)
{
	uint32_t a2dp_rate = 0u, hfp_rate = 0u;
	uint16_t tx_mtu = 0u;
	uint32_t prev_caps = __atomic_load_n(&g_bt_audio_caps, __ATOMIC_RELAXED);
	uint32_t new_caps = bt_ap_audio_route_caps(ap, &a2dp_rate, &hfp_rate, &tx_mtu);
	uint32_t lost_caps = prev_caps & ~new_caps;
	uint32_t active_mask = __atomic_load_n(&g_bt_active_route_mask, __ATOMIC_ACQUIRE);
	bool notify_disc = false;

	btaudio_avdtp_tx_mtu = tx_mtu;
	__atomic_store_n(&g_bt_a2dp_rate, a2dp_rate, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_hfp_rate, hfp_rate, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_audio_caps, new_caps, __ATOMIC_RELEASE);
	if ((lost_caps & active_mask) != 0u) {
		(void)__atomic_fetch_and(&g_bt_active_route_mask, ~lost_caps, __ATOMIC_ACQ_REL);
		notify_disc = true;
	}

	btaudio_fill_status(&btaudio_snap, btaudio_mode, generation, ap,
	    &btaudio_rx_ring, &btaudio_tx_ring);
	__atomic_store_n(&g_bt_ctl_bridge_mode, (int)btaudio_mode, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_ctl_link_state, (int)btaudio_snap.link_state, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_ctl_a2dp_codec, (int)btaudio_snap.avdtp_codec, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_ctl_sco_state, (int)btaudio_snap.sco_state, __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_ctl_aacp_frames,
	    (int)((btaudio_snap.aacp_tx_frames + btaudio_snap.aacp_rx_frames) & 0x7fffffffu),
	    __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_ctl_a2dp_frames,
	    (int)((btaudio_snap.media_tx_pkts + btaudio_snap.media_rx_pkts) & 0x7fffffffu),
	    __ATOMIC_RELEASE);
	__atomic_store_n(&g_bt_pm_stream_desired,
	    (ap != NULL && (ap->avdtp.state == BT_AVDTP_ST_STREAMING ||
	     ap->sco.state == BT_SCO_ST_CONNECTED)) ? 1 : 0,
	    __ATOMIC_RELEASE);
	return notify_disc;
}

static int
btaudio_open(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p)
{
	return (btaudio_mode == BTAUDIO_MODE_OFF) ? ENODEV : 0;
}

static int
btaudio_close(__unused dev_t d, __unused int f, __unused int t, __unused struct proc *p)
{
	return 0;
}

static int
btaudio_read(__unused dev_t d, struct uio *uio, __unused int f)
{
	const struct btaudio_slot *sl;
	size_t frame_bytes = 0u;
	user_ssize_t resid;
	int err = 0;

	if (btaudio_mode == BTAUDIO_MODE_OFF) {
		return ENODEV;
	}
	resid = uio_resid(uio);
	if (resid < (user_ssize_t)sizeof(struct btaudio_frame_hdr)) {
		return EINVAL;
	}
	lck_mtx_lock(&btaudio_io_lock);
	lck_mtx_lock(&bt_host_lock);
	sl = btaudio_ring_peek(&btaudio_rx_ring);
	if (sl == NULL) {
		err = EAGAIN;
	} else {
		frame_bytes = sizeof(struct btaudio_frame_hdr) + sl->hdr.payload_len;
		if ((size_t)resid < frame_bytes) {
			err = EMSGSIZE;
		} else {
			memcpy(btaudio_rx_stage, &sl->hdr, sizeof(struct btaudio_frame_hdr));
			if (sl->hdr.payload_len > 0u) {
				memcpy(btaudio_rx_stage + sizeof(struct btaudio_frame_hdr),
				    sl->data, sl->hdr.payload_len);
			}
			btaudio_ring_consume(&btaudio_rx_ring);
			btaudio_snap.rx_ring_frames = btaudio_rx_ring.count;
		}
	}
	lck_mtx_unlock(&bt_host_lock);
	if (err == 0) {
		err = uiomove((caddr_t)btaudio_rx_stage, (int)frame_bytes, uio);
	}
	lck_mtx_unlock(&btaudio_io_lock);
	return err;
}

static int
btaudio_write(__unused dev_t d, struct uio *uio, __unused int f)
{
	struct btaudio_frame_hdr hdr;
	user_ssize_t resid;
	int err = 0;

	memset(&hdr, 0, sizeof(hdr));

	if (btaudio_mode == BTAUDIO_MODE_OFF) {
		return ENODEV;
	}
	if (btaudio_mode < BTAUDIO_MODE_INJECT) {
		return EPERM;
	}
	resid = uio_resid(uio);
	if (resid < (user_ssize_t)sizeof(hdr)) {
		return EINVAL;
	}
	lck_mtx_lock(&btaudio_io_lock);
	err = uiomove((caddr_t)&hdr, (int)sizeof(hdr), uio);
	if (err != 0) {
		lck_mtx_unlock(&btaudio_io_lock);
		return err;
	}
	if (hdr.magic != BTAUDIO_FRAME_MAGIC || hdr.version != BTAUDIO_ABI_VERSION ||
	    hdr.dir != BTAUDIO_DIR_TX || hdr.payload_len == 0u ||
	    hdr.payload_len > BTAUDIO_FRAME_MAX_PAYLOAD ||
	    uio_resid(uio) != (user_ssize_t)hdr.payload_len) {
		lck_mtx_unlock(&btaudio_io_lock);
		return EINVAL;
	}
	if (hdr.codec == BTAUDIO_CODEC_PCM_S16LE) {
		lck_mtx_unlock(&btaudio_io_lock);
		return EPROTONOSUPPORT;
	}
	err = uiomove((caddr_t)btaudio_tx_stage, (int)hdr.payload_len, uio);
	if (err == 0) {
		unsigned l2_overhead = 12u + ((hdr.codec == BTAUDIO_CODEC_SBC) ? 1u : 0u);
		lck_mtx_lock(&bt_host_lock);
		if (btaudio_snap.avdtp_state != BT_AVDTP_ST_STREAMING ||
		    btaudio_snap.avdtp_media_cid == 0u) {
			btaudio_tx_ring.rejected++;
			btaudio_snap.tx_ring_rejected = btaudio_tx_ring.rejected;
			err = ENOTCONN;
		} else if (hdr.codec != btaudio_snap.avdtp_codec ||
		    (hdr.codec == BTAUDIO_CODEC_SBC &&
		    (hdr.payload_len < 4u || btaudio_tx_stage[0] != 0x9cu))) {
			btaudio_tx_ring.rejected++;
			btaudio_snap.tx_ring_rejected = btaudio_tx_ring.rejected;
			err = EINVAL;
		} else if (btaudio_avdtp_tx_mtu >= BT_AP_MIN_L2_MTU &&
		    l2_overhead + hdr.payload_len > btaudio_avdtp_tx_mtu) {
			btaudio_tx_ring.rejected++;
			btaudio_snap.tx_ring_rejected = btaudio_tx_ring.rejected;
			err = EMSGSIZE;
		} else if (!btaudio_ring_push(&btaudio_tx_ring, &hdr, btaudio_tx_stage)) {
			btaudio_snap.tx_ring_dropped = btaudio_tx_ring.dropped;
			btaudio_snap.tx_ring_rejected = btaudio_tx_ring.rejected;
			err = EAGAIN;
		} else {
			btaudio_snap.tx_ring_frames = btaudio_tx_ring.count;
		}
		lck_mtx_unlock(&bt_host_lock);
	}
	lck_mtx_unlock(&btaudio_io_lock);
	if (err == 0 && controller != NULL && controller->kick != NULL) {
		controller->kick();
	}
	return err;
}

static int
btaudio_ioctl(__unused dev_t d, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
{
	if (btaudio_mode == BTAUDIO_MODE_OFF) {
		return ENODEV;
	}
	switch (cmd) {
	case BTAUDIO_IOC_GET_STATUS:
		if (data == NULL) {
			return EINVAL;
		}
		lck_mtx_lock(&bt_host_lock);
		memcpy(data, &btaudio_snap, sizeof(btaudio_snap));
		lck_mtx_unlock(&bt_host_lock);
		return 0;
	case BTAUDIO_IOC_FLUSH_RINGS:
		lck_mtx_lock(&bt_host_lock);
		btaudio_ring_flush(&btaudio_rx_ring);
		btaudio_ring_flush(&btaudio_tx_ring);
		btaudio_tx_gen++;
		btaudio_snap.rx_ring_frames = 0u;
		btaudio_snap.tx_ring_frames = 0u;
		lck_mtx_unlock(&bt_host_lock);
		return 0;
	case BTAUDIO_IOC_SCO_CTL: {
		const struct btaudio_sco_ctl *ctl = (const struct btaudio_sco_ctl *)(const void *)data;
		int err = 0;

		if (btaudio_mode < BTAUDIO_MODE_INJECT) {
			return EPERM;
		}
		if (ctl == NULL || ctl->magic != BTAUDIO_SCO_MAGIC ||
		    ctl->version != BTAUDIO_ABI_VERSION) {
			return EINVAL;
		}
		lck_mtx_lock(&bt_host_lock);
		if (btaudio_snap.br_handle == 0xffffu) {
			err = ENOTCONN;
		} else if (ctl->cmd == BTAUDIO_SCO_CMD_SETUP) {
			uint16_t target = (ctl->acl_handle == 0u) ? btaudio_snap.br_handle : ctl->acl_handle;
			unsigned n;

			if (btaudio_sco_pend_len != 0u) {
				err = EBUSY;
			} else if (btaudio_snap.sco_state != BT_SCO_ST_IDLE) {
				err = EALREADY;
			} else if (target != btaudio_snap.br_handle) {
				err = ENOTCONN;
			} else if ((n = bt_ap_build_sco_setup_cmd(target, ctl->codec,
			    btaudio_sco_pend_cmd, sizeof(btaudio_sco_pend_cmd))) == 0u) {
				err = EINVAL;
			} else {
				btaudio_sco_pend_len = n;
			}
		} else if (ctl->cmd == BTAUDIO_SCO_CMD_DISCONNECT) {
			unsigned n;

			if (btaudio_sco_pend_len != 0u) {
				err = EBUSY;
			} else if (btaudio_snap.sco_state != BT_SCO_ST_CONNECTED) {
				err = ENOTCONN;
			} else if ((n = bt_ap_build_sco_disc_cmd(btaudio_snap.sco_handle, 0x13u,
			    btaudio_sco_pend_cmd, sizeof(btaudio_sco_pend_cmd))) == 0u) {
				err = EINVAL;
			} else {
				btaudio_sco_pend_len = n;
			}
		} else if (ctl->cmd == BTAUDIO_SCO_CMD_GAIN_MUTE) {
			if (ctl->mute > 1u || ctl->mic_gain > 15u || ctl->spk_gain > 15u) {
				err = EINVAL;
			} else {
				btaudio_gain_mute = ctl->mute;
				btaudio_gain_mic = ctl->mic_gain;
				btaudio_gain_spk = ctl->spk_gain;
				btaudio_gain_pend = true;
			}
		} else {
			err = EINVAL;
		}
		lck_mtx_unlock(&bt_host_lock);
		if (err == 0 && controller != NULL && controller->kick != NULL) {
			controller->kick();
		}
		return err;
	}
	default:
		return ENOTTY;
	}
}

static int
btaudio_select(__unused dev_t d, int which, __unused void *wql, __unused struct proc *p)
{
	int ready = 0;

	if (btaudio_mode == BTAUDIO_MODE_OFF) {
		return 0;
	}
	lck_mtx_lock(&bt_host_lock);
	if (which == FREAD) {
		ready = (btaudio_rx_ring.count > 0u) ? 1 : 0;
	} else if (which == FWRITE) {
		ready = (btaudio_mode >= BTAUDIO_MODE_INJECT &&
		    btaudio_tx_ring.count < BTAUDIO_RING_SLOTS) ? 1 : 0;
	}
	lck_mtx_unlock(&bt_host_lock);
	return ready;
}

static const struct cdevsw btaudio_cdevsw = {
	.d_open = btaudio_open, .d_close = btaudio_close, .d_read = btaudio_read,
	.d_write = btaudio_write, .d_ioctl = btaudio_ioctl,
	.d_stop = eno_stop, .d_reset = eno_reset, .d_select = btaudio_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
btaudio_remove(void)
{
	if (btaudio_node != NULL) {
		devfs_remove(btaudio_node);
		btaudio_node = NULL;
	}
	if (btaudio_major >= 0) {
		(void)cdevsw_remove(btaudio_major, &btaudio_cdevsw);
		btaudio_major = -1;
	}
}

static int
btaudio_make(void)
{
	if (!btaudio_io_lock_inited) {
		lck_mtx_init(&btaudio_io_lock, &bt_host_lck_grp, LCK_ATTR_NULL);
		btaudio_io_lock_inited = true;
	}
	btaudio_ring_init(&btaudio_rx_ring);
	btaudio_ring_init(&btaudio_tx_ring);
	btaudio_sco_pend_len = 0u;
	btaudio_gain_pend = false;
	btaudio_tx_seq = 0u;
	btaudio_tx_ts = 0u;
	(void)btaudio_publish_snap_locked(0u, NULL);
	if ((btaudio_major = cdevsw_add(-1, &btaudio_cdevsw)) < 0) {
		say("bt: /dev/hakios-btaudio cdevsw_add failed\n");
		return ENXIO;
	}
	btaudio_node = devfs_make_node(makedev(btaudio_major, 0), DEVFS_CHAR,
	    UID_ROOT, GID_WHEEL, 0666, "hakios-btaudio");
	if (btaudio_node == NULL) {
		say("bt: /dev/hakios-btaudio devfs_make_node failed\n");
		btaudio_remove();
		return ENXIO;
	}
	return 0;
}

static void
btaudio_register_sysctls_once(void)
{
	struct sysctl_oid *kern_first;

	if (btaudio_sysctls_registered) {
		return;
	}
	kern_first = SLIST_FIRST(&sysctl__kern_children);
	if (kern_first != NULL && kern_first->oid_number == OID_MUTABLE_ANCHOR) {
		sysctl_register_oid(&btaudio_oid_bridge_mode);
		sysctl_register_oid(&btaudio_oid_link_state);
		sysctl_register_oid(&btaudio_oid_a2dp_codec);
		sysctl_register_oid(&btaudio_oid_sco_state);
		sysctl_register_oid(&btaudio_oid_aacp_frames);
		sysctl_register_oid(&btaudio_oid_a2dp_frames);
		btaudio_sysctls_registered = true;
	} else {
		say("bt: kern sysctl not extensible, skipping bt_host_v13 sysctls\n");
	}
}

static int
nodes_make(void)
{
	if ((node_major = cdevsw_add(-1, &node_cdevsw)) < 0) {
		say("bt: /dev/btwake and its fellows cannot be made\n");
		return ENXIO;
	}
	for (unsigned i = 0; i < 3; i++) {
		node_handles[i] = devfs_make_node(makedev(node_major, i), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "%s", node_names[i]);
		if (node_handles[i] == NULL) {
			say("bt: /dev/%s cannot be made\n", node_names[i]);
			nodes_remove();
			return ENXIO;
		}
	}
	return 0;
}

/* ---- the thread that carries the packets --------------------------------------------------------------------- */

static uint8_t to_controller[BT_H4_MOST], from_controller[BT_H4_MOST], answer[300], translated[300];
static uint8_t tx_retry_buf[BT_H4_MOST];
_Static_assert(VENICE_BT_EBUSY == EBUSY, "VENICE_BT_EBUSY must match XNU EBUSY");

static uint32_t translations;
static uint8_t adv_command[16];
static struct bt_atomic_scan atomic_scan;
static uint8_t scan_command[24];
static struct venice_bt_session session;

static void
maybe_log_inq_tx(const uint8_t *cmd, unsigned n)
{
	uint16_t op;

	if (inq_diag == 0u || inq_diag_said >= 32u || n < 4u || cmd[0] != BT_H4_COMMAND || n != 4u + (unsigned)cmd[3]) {
		return;
	}
	op = bt_opcode(cmd, n);
	if (op == 0x0401u && n == 9u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: tx=0x0401 lap=%02x%02x%02x len=%u nresp=%u\n",
		    cmd[6], cmd[5], cmd[4], cmd[7], cmd[8]);
	} else if (op == 0x0402u && n == 4u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: tx=0x0402\n");
	} else if (op == 0x0c1au && n == 5u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: tx=0x0c1a scan_en=0x%02x\n", cmd[4]);
	} else if (op == 0x0c45u && n == 5u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: tx=0x0c45 inq_mode=%u\n", cmd[4]);
	} else if (op == 0x0c52u && n == 245u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: tx=0x0c52 fec=%u d0=0x%02x\n", cmd[4], cmd[5]);
	}
}

static void
maybe_log_inq_rx(const uint8_t *ev, unsigned n)
{
	if (inq_diag == 0u || inq_diag_said >= 32u || n < 3u || ev[0] != BT_H4_EVENT || n != 3u + (unsigned)ev[2]) {
		return;
	}
	if (ev[1] == 0x01u && n >= 4u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: rx=0x01 st=0x%02x\n", ev[3]);
	} else if ((ev[1] == 0x02u || ev[1] == 0x22u || ev[1] == 0x2fu) && n >= 4u) {
		inq_diag_said++;
		say("VENICE-BT-INQ: rx=0x%02x nresp=%u\n", ev[1], ev[3]);
	} else if (ev[1] == 0x0fu && n >= 7u) {
		uint16_t op = (uint16_t)(ev[5] | ((unsigned)ev[6] << 8));
		if (op == 0x0401u || op == 0x0403u) {
			inq_diag_said++;
			say("VENICE-BT-INQ: rx=0x0f op=0x%04x st=0x%02x\n", op, ev[3]);
		}
	}
}

static void
maybe_log_scan_live(uint64_t now_ns, struct bt_scan_live_stats *said_live,
    uint64_t *said_live_ns, uint32_t *said_defer, uint32_t *said_retry, uint32_t *said_gen,
    bool force_flush)
{
	uint32_t cur_defer, cur_retry;
	bool ch_open, eq_scan, eq_inq;

	if (*said_gen != session.generation) {
		memset(said_live, 0, sizeof(*said_live));
		*said_gen = session.generation;
	}
	lck_mtx_lock(&bt_host_lock);
	cur_defer = rx_deferred;
	cur_retry = rx_retries;
	ch_open = channel_open;
	lck_mtx_unlock(&bt_host_lock);

	eq_scan = bt_scan_live_eq(&session.scan_live, said_live);
	eq_inq = bt_scan_live_inq_eq(&session.scan_live, said_live);
	if (force_flush || bt_scan_live_should_log(&session.scan_live, said_live, now_ns, *said_live_ns,
	    cur_defer, *said_defer, cur_retry, *said_retry)) {
		bool log_scan = force_flush || !eq_scan || cur_defer != *said_defer || cur_retry != *said_retry;
		bool log_inq = force_flush || !eq_inq;
		*said_live = session.scan_live;
		*said_live_ns = now_ns;
		*said_defer = cur_defer;
		*said_retry = cur_retry;
		if (log_scan) {
			say("VENICE-BT-SCAN-LIVE: inq0401=%u inq_ev=(rx=%u,enq=%u,drop=%u) le3e_adv=(rx=%u,enq=%u,drop=%u) "
			    "le3e_ext=(rx=%u,enq=%u,drop=%u) rpts=%u defer=%u retry=%u ch=%s\n",
			    said_live->inq_cmd,
			    said_live->inq_rx, said_live->inq_enq, said_live->inq_drop,
			    said_live->adv_rx, said_live->adv_enq, said_live->adv_drop,
			    said_live->ext_rx, said_live->ext_enq, said_live->ext_drop,
			    said_live->adv_rpts, cur_defer, cur_retry, ch_open ? "open" : "closed");
		}
		if (log_inq) {
			say("VENICE-BT-INQ-LIVE: cmd=%u can=%u c=%u(0x%02x) err=%u(0x%02x) cfg=(%u,%u,%u) fe3a=%u/%u\n",
			    said_live->inq_cmd, said_live->inq_cancel,
			    said_live->inq_comp, said_live->inq_comp_st,
			    said_live->inq_cmd_err, said_live->inq_last_st,
			    said_live->wr_scan_en, said_live->wr_inq_mode, said_live->wr_eir,
			    said_live->fe3a_xlated, said_live->fe3a_local);
		}
	}
}

static void
maybe_log_audio(uint64_t now, bool force)
{
	struct bt_audio_watch *a = &session.audio;
	if (!session.generation || !bt_audio_log_due(a, now, force)) return;
	say("VENICE-BT-AUDIO: g=%u br=%u/%u down=%u acl=%u/%u sco=%u/%u st=0x%02x\n",
	    session.generation, a->connected, a->failed, a->closed, a->acl_tx, a->acl_rx,
	    a->sco_tx, a->sco_rx, (unsigned)a->status);
	say("VENICE-BT-AUD-L2: g=%u avdtp=%u/%u pkt=%u/%u avctp=%u rfcomm=%u refused=%u\n",
	    session.generation, a->avdtp_req, a->avdtp_ok, a->avdtp_tx, a->avdtp_rx,
	    a->avctp_ok, a->rfcomm_ok, a->refused);
	say("VENICE-BT-AUD-SYNC: g=%u setup=%u ok=%u err=%u path=%u/%u/%u partial=%u full=%u\n",
	    session.generation, a->sync_setup, a->sync_ok, a->sync_fail, a->has_path ? 1u : 0u,
	    (unsigned)a->path_in, (unsigned)a->path_out, a->partial, a->full);
}

static void
log_cd_line(const char *line, unsigned len)
{
	if (len > 0u) {
		say("%s\n", line);
	}
}

static void
log_cd_tx(struct venice_bt_session *s, const uint8_t *pkt, unsigned len)
{
	char line[BT_CD_LINE_MAX];
	char ap_line[BT_AP_LINE_MAX];
	char l2_lines[4][BT_CD_LINE_MAX];
	unsigned n;

	n = bt_cd_on_acl(&s->cd, true, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_lnk_tx(&s->cd, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_auth_tx(&s->cd, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_l2cap(&s->cd, true, pkt, len, l2_lines, 4u);
	for (unsigned i = 0u; i < n; i++) {
		say("%s\n", l2_lines[i]);
	}
	n = bt_ap_observe_cmd(&s->ap, pkt, len, ap_line, sizeof(ap_line));
	log_cd_line(ap_line, n);
	n = bt_ap_observe_acl(&s->ap, true, pkt, len, NULL, ap_line, sizeof(ap_line));
	log_cd_line(ap_line, n);
	bt_ap_observe_sco(&s->ap, true, pkt, len);
	{
		bool notify_disc;
		lck_mtx_lock(&bt_host_lock);
		notify_disc = btaudio_publish_snap_locked(s->generation, &s->ap);
		lck_mtx_unlock(&bt_host_lock);
		btaudio_sync_pm_stream();
		if (notify_disc) {
			(void)hakios_audio_bt_disconnect(ENOTCONN);
		}
	}
}

static void
log_cd_rx(struct venice_bt_session *s, const uint8_t *pkt, unsigned len)
{
	char line[BT_CD_LINE_MAX];
	char ap_line[BT_AP_LINE_MAX];
	char l2_lines[4][BT_CD_LINE_MAX];
	struct bt_ap_media_frame mf = { 0 };
	bool notify_disc;
	unsigned n;

	bt_cd_on_conn_complete(&s->cd, pkt, len);
	bt_cd_on_nocp(&s->cd, pkt, len);
	n = bt_ap_observe_evt(&s->ap, pkt, len, ap_line, sizeof(ap_line));
	log_cd_line(ap_line, n);
	n = bt_ap_observe_acl(&s->ap, false, pkt, len, &mf, ap_line, sizeof(ap_line));
	log_cd_line(ap_line, n);
	bt_ap_observe_sco(&s->ap, false, pkt, len);
	if (btaudio_mode >= BTAUDIO_MODE_OBSERVE && mf.valid && mf.payload != NULL &&
	    mf.payload_len <= BTAUDIO_FRAME_MAX_PAYLOAD) {
		struct btaudio_frame_hdr hdr;
		hdr.magic = BTAUDIO_FRAME_MAGIC;
		hdr.version = BTAUDIO_ABI_VERSION;
		hdr.codec = mf.codec;
		hdr.dir = BTAUDIO_DIR_RX;
		hdr.sample_rate = mf.sample_rate;
		hdr.channels = mf.channels;
		hdr.rtp_seq = mf.rtp_seq;
		hdr.rtp_ts = mf.rtp_ts;
		hdr.flags = mf.flags;
		hdr.payload_len = mf.payload_len;
		hdr.reserved = 0u;
		lck_mtx_lock(&bt_host_lock);
		(void)btaudio_ring_push(&btaudio_rx_ring, &hdr, mf.payload);
		lck_mtx_unlock(&bt_host_lock);
	}
	lck_mtx_lock(&bt_host_lock);
	notify_disc = btaudio_publish_snap_locked(s->generation, &s->ap);
	lck_mtx_unlock(&bt_host_lock);
	btaudio_sync_pm_stream();
	if (notify_disc) {
		(void)hakios_audio_bt_disconnect(ENOTCONN);
	}
	n = bt_cd_on_disconnect(&s->cd, pkt, len, s->audio.acl_tx, s->audio.acl_rx, line, sizeof(line));
	if (n > 0u) {
		say("%s\n", line);
		return;
	}
	n = bt_cd_on_acl(&s->cd, false, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_evt(&s->cd, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_cmd_ev(&s->cd, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_auth_rx(&s->cd, pkt, len, line, sizeof(line));
	log_cd_line(line, n);
	n = bt_cd_on_l2cap(&s->cd, false, pkt, len, l2_lines, 4u);
	for (unsigned i = 0u; i < n; i++) {
		say("%s\n", l2_lines[i]);
	}
}

static void __attribute__((noreturn))
carry(__unused void *parameter, __unused wait_result_t result)
{
	uint64_t said_at = 0;
	uint64_t said_scan_live_ns = 0;
	uint32_t said_sent = 0, said_received = 0, said_local = 0;
	uint32_t said_defer = 0, said_retry = 0, said_gen = 0;
	struct bt_cle_stats said_cle;
	struct bt_scan_live_stats said_scan_live;

	memset(&said_cle, 0, sizeof(said_cle));
	memset(&said_scan_live, 0, sizeof(said_scan_live));

	for (;;) {
		int length;
		uint64_t now = mach_absolute_time(), now_ns = 0, ns;
		bool flush_live = false;

		btaudio_try_register_audio_ops();
		lck_mtx_lock(&bt_host_lock);
		if (live_flush_req) {
			flush_live = true;
			live_flush_req = false;
		}
		lck_mtx_unlock(&bt_host_lock);
		absolutetime_to_nanoseconds(now, &now_ns);
		maybe_log_audio(now_ns, flush_live);
		maybe_log_scan_live(now_ns, &said_scan_live, &said_scan_live_ns, &said_defer, &said_retry, &said_gen, flush_live);
		venice_bt_wcoex_expire(&session.wifi_coex, now_ns);
		bool wcoex_want = venice_bt_wcoex_want_pause(
		    __atomic_load_n(&bt_wifi_coex_req, __ATOMIC_ACQUIRE) != 0u,
		    __atomic_load_n(&bt_wifi_coex_req_ns, __ATOMIC_ACQUIRE), now_ns);
		/* Bound any stalled 0xfe3a multi-step scan so 0x0401/0x0419/0x0405/pairing never starve.
		 * Skip while tx_retry holds a scan step so we emit exactly one 0x1f completion. */
		if (session.tx_retry.len == 0u || session.tx_retry.kind != VENICE_BT_TX_KIND_SCAN) {
			unsigned elen = venice_bt_scan_expire(&session, now_ns, answer, sizeof(answer));

			if (elen > 0u) {
				say("bt: 0xfe3a scan sequence timed out; unblocking TX queue\n");
				answered_here++;
				trace_packet('=', answer, elen);
				deliver(answer, elen, session.generation);
			}
		}

		/* what has gone each way, now and then while it moves (every 10 s at most) */
		absolutetime_to_nanoseconds(now - said_at, &ns);
		if (ns >= 10 * NSEC_PER_SEC && (sent != said_sent || received != said_received || answered_here != said_local ||
		    !bt_cle_stats_eq(&session.cle, &said_cle))) {
			say("bt: %u packets to the controller, %u from it, %u answered here; dropped %u bytes to it, %u packets from it; "
			    "channel %s\n", sent, received, answered_here, tx_dropped, rx_dropped, channel_open ? "open" : "closed");
			said_at = now;
			said_sent = sent;
			said_received = received;
			said_local = answered_here;
			say("VENICE-BT-SESSION: id=%u last=0x%04x sub=0x%02x deferred=%u\n",
			    session.generation, session.last_opcode, session.vendor_sub, rx_deferred);
			if (!bt_cle_stats_eq(&session.cle, &said_cle)) {
				bool new_mal = session.cle.malformed != said_cle.malformed;
				said_cle = session.cle;
				say("VENICE-BT-CLE: inq=%u/%u/%u rnr=%u/%u cc=%u le_cc=%u pair=%u/%u mal=%u\n",
				    said_cle.inq_start, said_cle.inq_results, said_cle.inq_complete,
				    said_cle.rnr_req, said_cle.rnr_complete, said_cle.classic_cc,
				    said_cle.le_cc, said_cle.classic_pair, said_cle.le_pair, said_cle.malformed);
				if (new_mal) {
					say("VENICE-BT-CLE-MAL: dir=%s op=0x%04x len=%u plen=%u\n",
					    said_cle.last_mal_is_rx ? "rx" : "tx",
					    said_cle.last_mal_op, said_cle.last_mal_len, said_cle.last_mal_plen);
				}
			}
		}

		/* what bluetoothd wrote: whole packets, to the controller or answered here */
		for (;;) {
			unsigned have;
			uint8_t first;
			int n;

			bool reset_notify_disc = false;

			lck_mtx_lock(&bt_host_lock);
			uint32_t generation = channel_generation;
			venice_bt_reset_session(&session, generation);
			if (btaudio_last_gen != session.generation) {
				btaudio_last_gen = session.generation;
				btaudio_ring_flush(&btaudio_rx_ring);
				btaudio_ring_flush(&btaudio_tx_ring);
				btaudio_tx_gen++;
				btaudio_sco_pend_len = 0u;
				btaudio_gain_pend = false;
				reset_notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
			}
			lck_mtx_unlock(&bt_host_lock);
			btaudio_sync_pm_stream();
			if (reset_notify_disc) {
				(void)hakios_audio_bt_disconnect(ENOTCONN);
			}

			/* Retry any delayed 0x2035 (BT_ADV_HOLD) first; on drop/timeout deliver held 0x2036 CC. */
			if (session.adv_retry.len > 0u) {
				unsigned alen = session.adv_retry.len;
				int arc = controller->send(session.adv_retry.cmd, alen);
				int aact = venice_bt_adv_retry_complete(&session.adv_retry, arc, now_ns);

				if (aact == VENICE_BT_TX_RETRY_SENT) {
					sent++;
					continue;
				}
				if (aact == VENICE_BT_TX_RETRY_WAIT) {
					break;
				}
				say("bt: adv_hold retry dropped (rc=%d, len=%u); releasing held CC\n", arc, alen);
				session.adv.giving = false;
				if (session.held_length != 0u) {
					deliver(session.held, session.held_length, session.generation);
					session.held_length = 0u;
				}
				continue;
			}

			/* Retry any deferred passthrough, 0xfe3a scan step, or 0xfe37/0xfe29 translation
			 * BEFORE pausing on session.scan.state != IDLE so scan-step retries never deadlock. */
			if (session.tx_retry.len > 0u) {
				unsigned rlen = session.tx_retry.len;
				uint8_t rkind = session.tx_retry.kind;
				uint8_t rslot = session.tx_retry.xlat_slot;
				uint16_t rasked = session.tx_retry.xlat_asked;
				uint16_t rsent = session.tx_retry.xlat_sent;
				uint32_t rtries = session.tx_retry.tries;
				int rc = controller->send(tx_retry_buf, rlen);
				int act = venice_bt_tx_retry_complete(&session.tx_retry, rc, now_ns);

				if (act == VENICE_BT_TX_RETRY_SENT) {
					sent++;
					if (rkind == VENICE_BT_TX_KIND_SCAN) {
						session.scan_started_ns = now_ns;
						break;
					}
					if (rkind == VENICE_BT_TX_KIND_XLAT) {
						venice_bt_track_scan_tx(&session, tx_retry_buf, rlen);
						continue;
					}
					bt_audio_observe(&session.audio, true, tx_retry_buf, rlen);
					log_cd_tx(&session, tx_retry_buf, rlen);
					bt_cle_track_tx(&session.cle, tx_retry_buf, rlen);
					bt_scan_live_track_tx(&session.scan_live, tx_retry_buf, rlen);
					maybe_log_inq_tx(tx_retry_buf, rlen);
					venice_bt_track_scan_tx(&session, tx_retry_buf, rlen);
					if (quirks & BT_Q_ADV_ADDRESS) {
						bt_adv_sent(&session.adv, tx_retry_buf, rlen);
					}
					continue;
				}
				if (act == VENICE_BT_TX_RETRY_WAIT) {
					break;  /* drain RX with short wait before retrying TX */
				}
				say("bt: tx retry dropped (kind=%u rc=%d, len=%u, tries=%u)\n",
				    (unsigned)rkind, rc, rlen, rtries);
				lck_mtx_lock(&bt_host_lock);
				tx_dropped += rlen;
				lck_mtx_unlock(&bt_host_lock);
				if (rkind == VENICE_BT_TX_KIND_SCAN) {
					uint16_t orig = session.scan.original;
					unsigned elen = bt_command_complete_status(answer, sizeof(answer), orig, 0x1f);
					session.scan.state = VENICE_BT_SCAN_IDLE;
					session.scan_started_ns = 0u;
					if (elen > 0u) {
						answered_here++;
						trace_packet('=', answer, elen);
						deliver(answer, elen, session.generation);
					}
				} else if (rkind == VENICE_BT_TX_KIND_XLAT) {
					if (rslot < VENICE_BT_PENDING && session.pending[rslot].sent == rsent) {
						session.pending[rslot].sent = 0u;
					}
					{
						unsigned elen = bt_command_complete_status(answer, sizeof(answer), rasked, 0x1f);
						if (elen > 0u) {
							answered_here++;
							trace_packet('=', answer, elen);
							deliver(answer, elen, session.generation);
						}
					}
				}
				continue;
			}

			if (session.scan.state != VENICE_BT_SCAN_IDLE) {
				break;
			}
			if (session.wifi_coex.pending != VENICE_BT_WCOEX_NONE) {
				break;
			}
			{
				unsigned wlen = venice_bt_wcoex_next_tx(&session.wifi_coex, wcoex_want,
				    session.le_scan_enabled, scan_command, sizeof(scan_command));
				if (wlen > 0u) {
					int wrc;
					trace_packet('~', scan_command, wlen);
					wrc = controller->send(scan_command, wlen);
					if (wrc == 0) {
						session.wifi_coex.cmd_started_ns = now_ns;
						sent++;
					} else {
						session.wifi_coex.pending = VENICE_BT_WCOEX_NONE;
						session.wifi_coex.cmd_started_ns = 0u;
					}
					break;
				}
			}

			/* Opt-in bt_a2dp_bridge=2: apply pending SCO gain/mute, SCO setup/disc, and A2DP TX frames. */
			if (btaudio_mode == BTAUDIO_MODE_INJECT) {
				uint8_t scmd[64];
				unsigned slen = 0u;
				bool have_gain = false;
				bool tx_busy = false;
				uint8_t gm = 0u, gmic = 0u, gspk = 0u;

				lck_mtx_lock(&bt_host_lock);
				if (btaudio_gain_pend) {
					have_gain = true;
					gm = btaudio_gain_mute;
					gmic = btaudio_gain_mic;
					gspk = btaudio_gain_spk;
					btaudio_gain_pend = false;
				}
				if (btaudio_sco_pend_len > 0u) {
					slen = btaudio_sco_pend_len;
					memcpy(scmd, btaudio_sco_pend_cmd, slen);
				}
				lck_mtx_unlock(&bt_host_lock);
				if (have_gain) {
					bool notify_disc;
					session.ap.sco.mute_mic = gm;
					session.ap.sco.mic_gain = gmic;
					session.ap.sco.spk_gain = gspk;
					lck_mtx_lock(&bt_host_lock);
					notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
					lck_mtx_unlock(&bt_host_lock);
					btaudio_sync_pm_stream();
					if (notify_disc) {
						(void)hakios_audio_bt_disconnect(ENOTCONN);
					}
				}
				if (slen > 0u) {
					int src = controller->send(scmd, slen);
					if (src == 0) {
						sent++;
						lck_mtx_lock(&bt_host_lock);
						btaudio_sco_pend_len = 0u;
						lck_mtx_unlock(&bt_host_lock);
						bt_audio_observe(&session.audio, true, scmd, slen);
						log_cd_tx(&session, scmd, slen);
					} else if (src == EBUSY) {
						break;
					} else {
						btaudio_sco_errors++;
						lck_mtx_lock(&bt_host_lock);
						btaudio_sco_pend_len = 0u;
						lck_mtx_unlock(&bt_host_lock);
					}
					continue;
				}
				for (unsigned tf = 0u; tf < 2u; tf++) {
					struct btaudio_frame_hdr fhdr;
					uint16_t mh = 0u, mcid = 0u;
					uint8_t mcodec = 0u;
					uint32_t saved_gen = 0u;
					unsigned plen_acl = 0u;
					bool have_f = false;

					bool bad_notify_disc = false;

					lck_mtx_lock(&bt_host_lock);
					const struct btaudio_slot *sl = btaudio_ring_peek(&btaudio_tx_ring);
					if (sl != NULL) {
						fhdr = sl->hdr;
						saved_gen = btaudio_tx_gen;
						if (btaudio_validate_tx_frame(btaudio_mode, &session.ap, &fhdr, sl->data) != 0) {
							btaudio_tx_ring.rejected++;
							btaudio_ring_consume(&btaudio_tx_ring);
							bad_notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
						} else if (bt_ap_active_avdtp_media(&session.ap, &mh, &mcid, &mcodec, NULL, NULL)) {
							if (mcodec == BTAUDIO_CODEC_SBC) {
								plen_acl = bt_ap_build_acl_rtp_sbc(mh, mcid, btaudio_tx_seq,
								    btaudio_tx_ts, 0x48414b49u, 1u, sl->data, fhdr.payload_len,
								    btaudio_tx_acl_buf, sizeof(btaudio_tx_acl_buf));
							} else if (mcodec == BTAUDIO_CODEC_AAC_LC) {
								plen_acl = bt_ap_build_acl_rtp_aac(mh, mcid, btaudio_tx_seq,
								    btaudio_tx_ts, 0x48414b49u, (fhdr.flags & 1u) != 0u,
								    sl->data, fhdr.payload_len,
								    btaudio_tx_acl_buf, sizeof(btaudio_tx_acl_buf));
							}
							if (plen_acl == 0u) {
								btaudio_tx_ring.rejected++;
								btaudio_ring_consume(&btaudio_tx_ring);
								bad_notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
							} else {
								have_f = true;
							}
						}
					}
					lck_mtx_unlock(&bt_host_lock);
					btaudio_sync_pm_stream();
					if (bad_notify_disc) {
						(void)hakios_audio_bt_disconnect(ENOTCONN);
					}
					if (!have_f) {
						break;
					}
					{
						int frc = controller->send(btaudio_tx_acl_buf, plen_acl);
						if (frc == 0) {
							bool notify_disc;
							sent++;
							btaudio_tx_seq++;
							btaudio_tx_ts += (mcodec == BTAUDIO_CODEC_AAC_LC) ? 1024u : 128u;
							lck_mtx_lock(&bt_host_lock);
							if (btaudio_tx_gen == saved_gen) {
								btaudio_ring_consume(&btaudio_tx_ring);
							}
							notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
							lck_mtx_unlock(&bt_host_lock);
							btaudio_sync_pm_stream();
							if (notify_disc) {
								(void)hakios_audio_bt_disconnect(ENOTCONN);
							}
							bt_audio_observe(&session.audio, true, btaudio_tx_acl_buf, plen_acl);
							log_cd_tx(&session, btaudio_tx_acl_buf, plen_acl);
						} else if (frc == EBUSY) {
							tx_busy = true;
							break;
						} else {
							bool notify_disc;
							lck_mtx_lock(&bt_host_lock);
							btaudio_tx_ring.dropped++;
							if (btaudio_tx_gen == saved_gen) {
								btaudio_ring_consume(&btaudio_tx_ring);
							}
							notify_disc = btaudio_publish_snap_locked(session.generation, &session.ap);
							lck_mtx_unlock(&bt_host_lock);
							btaudio_sync_pm_stream();
							if (notify_disc) {
								(void)hakios_audio_bt_disconnect(ENOTCONN);
							}
						}
					}
				}
				if (tx_busy) {
					break;
				}
			}

			lck_mtx_lock(&bt_host_lock);
			have = tx_line.count;
			first = tx_bytes[0];
			n = bt_line_take(&tx_line, to_controller, sizeof(to_controller), &tx_dropped);
			if (n != 0 && tx_waiting && tx_ring != NULL) {
				tx_waiting = false;             /* room again: bluetoothd is told, and its next sync takes what waits */
				(void)kern_channel_notify(tx_ring, 0);
			}
			lck_mtx_unlock(&bt_host_lock);
			if (n < 0) {
				say("bt: %u bytes from bluetoothd that begin with %#x, no H4 packet a host sends: dropped\n", have, first);
			}
			if (n <= 0) {
				break;
			}
			venice_bt_begin_command(&session, generation, to_controller, (unsigned)n);
			trace_packet('>', to_controller, (unsigned)n);
			if (bt_translate_atomic_scan(to_controller, (unsigned)n, quirks, &atomic_scan)) {
				venice_bt_wcoex_save_scan(&session.wifi_coex,
				    atomic_scan.has_params ? atomic_scan.params_cmd : NULL,
				    atomic_scan.has_params ? atomic_scan.params_len : 0u,
				    atomic_scan.enable_cmd, atomic_scan.enable_len,
				    atomic_scan.has_params);
				if (wcoex_want) {
					session.scan_live.fe3a_xlated++;
					if (atomic_scan.has_params) {
						char sp_line[BT_CD_LINE_MAX];
						unsigned sp_n = bt_cd_on_scan_par(&session.cd,
						    atomic_scan.params_cmd, atomic_scan.params_len,
						    sp_line, sizeof(sp_line));
						log_cd_line(sp_line, sp_n);
						session.wifi_coex.paused = true;
						session.wifi_coex.saved_params_dirty = true;
						session.wifi_coex.defer_fe3a_cnt++;
						unsigned elen = bt_command_complete_status(answer, sizeof(answer),
						    atomic_scan.original, 0x00);
						if (elen > 0u) {
							answered_here++;
							trace_packet('=', answer, elen);
							deliver(answer, elen, session.generation);
						}
						continue;
					} else if (!session.le_scan_enabled) {
						session.wifi_coex.saved_want_enable = false;
						session.wifi_coex.paused = false;
						unsigned elen = bt_command_complete_status(answer, sizeof(answer),
						    atomic_scan.original, 0x00);
						if (elen > 0u) {
							answered_here++;
							trace_packet('=', answer, elen);
							deliver(answer, elen, session.generation);
						}
						continue;
					}
				}
				unsigned slen = venice_bt_scan_start(&session, &atomic_scan, scan_command, sizeof(scan_command));

				if (slen > 0u) {
					char sp_line[BT_CD_LINE_MAX];
					unsigned sp_n = 0u;
					int src;

					session.scan_live.fe3a_xlated++;
					if (atomic_scan.has_params) {
						sp_n = bt_cd_on_scan_par(&session.cd, atomic_scan.params_cmd,
						    atomic_scan.params_len, sp_line, sizeof(sp_line));
						log_cd_line(sp_line, sp_n);
					}
					if (translations++ < 4) {
						say("bt: bluetoothd's 0x%04x carried out as HCI's %s\n", atomic_scan.original,
						    atomic_scan.has_params ? "0x2041+0x2042" : "0x2042 (stop)");
					}
					trace_packet('~', scan_command, slen);
					src = controller->send(scan_command, slen);
					if (src == 0) {
						session.scan_started_ns = now_ns;
						sent++;
						break;  /* pause TX until the 1..3-step scan sequence completes */
					}
					if (src == EBUSY && venice_bt_tx_retry_stash_kind(&session.tx_retry,
					    tx_retry_buf, sizeof(tx_retry_buf), scan_command, slen, now_ns,
					    VENICE_BT_TX_KIND_SCAN, 0u, atomic_scan.original, 0u)) {
						session.scan_started_ns = now_ns;
						break;
					}
					session.scan.state = VENICE_BT_SCAN_IDLE;
					session.scan_started_ns = 0u;
					lck_mtx_lock(&bt_host_lock);
					tx_dropped += slen;
					lck_mtx_unlock(&bt_host_lock);
					{
						unsigned elen = bt_command_complete_status(answer, sizeof(answer), atomic_scan.original, 0x1f);

						if (elen > 0u) {
							answered_here++;
							trace_packet('=', answer, elen);
							deliver(answer, elen, session.generation);
						}
					}
					continue;
				}
			}
			{
				uint16_t asked = 0;
				unsigned t = bt_translate(to_controller, (unsigned)n, quirks, translated, sizeof(translated), &asked);

				if (t > 0) {
					unsigned slot = 0;
					uint16_t sent_op;
					int trc;

					while (slot < VENICE_BT_PENDING && session.pending[slot].sent != 0) {
						slot++;
					}
					if (slot == VENICE_BT_PENDING) {
						slot = translations % VENICE_BT_PENDING;  /* (an answer never came: the oldest given up) */
					}
					sent_op = (uint16_t)(translated[1] | translated[2] << 8);
					session.pending[slot].sent = sent_op;
					session.pending[slot].asked = asked;
					if (translations++ < 4) {
						say("bt: bluetoothd's 0x%04x carried out as HCI's 0x%04x\n", asked, sent_op);
					}
					trace_packet('~', translated, t);
					trc = controller->send(translated, t);
					if (trc == 0) {
						sent++;
						venice_bt_track_scan_tx(&session, translated, t);
						if (bt_opcode(translated, t) == 0x2042u && t >= 5u && (translated[4] & 1u) != 0u) {
							venice_bt_wcoex_save_scan(&session.wifi_coex, NULL, 0u,
							    translated, t, true);
						}
					} else if (trc == EBUSY && venice_bt_tx_retry_stash_kind(&session.tx_retry,
					    tx_retry_buf, sizeof(tx_retry_buf), translated, t, now_ns,
					    VENICE_BT_TX_KIND_XLAT, (uint8_t)slot, asked, sent_op)) {
						break;
					} else {
						session.pending[slot].sent = 0;
						lck_mtx_lock(&bt_host_lock);
						tx_dropped += t;
						lck_mtx_unlock(&bt_host_lock);
						{
							unsigned elen = bt_command_complete_status(answer, sizeof(answer), asked, 0x1f);
							if (elen > 0u) {
								answered_here++;
								trace_packet('=', answer, elen);
								deliver(answer, elen, session.generation);
							}
						}
					}
					continue;
				}
			}
			if ((length = (int)venice_bt_local_answer(to_controller, (unsigned)n, quirks, answer, sizeof(answer))) > 0) {
				char vsc_line[BT_CD_LINE_MAX];
				unsigned vsc_n;

				if (bt_opcode(to_controller, (unsigned)n) == 0xfe3au) {
					session.scan_live.fe3a_local++;
				}
				vsc_n = bt_cd_on_local_vsc(&session.cd, to_controller, (unsigned)n,
				    answer, (unsigned)length, vsc_line, sizeof(vsc_line));
				log_cd_line(vsc_line, vsc_n);
				answered_here++;
				trace_packet('=', answer, (unsigned)length);
				deliver(answer, (unsigned)length, session.generation);
			} else {
				int rc = controller->send(to_controller, (unsigned)n);

				if (rc == 0) {
					sent++;
					bt_audio_observe(&session.audio, true, to_controller, (unsigned)n);
					log_cd_tx(&session, to_controller, (unsigned)n);
					bt_cle_track_tx(&session.cle, to_controller, (unsigned)n);
					bt_scan_live_track_tx(&session.scan_live, to_controller, (unsigned)n);
					maybe_log_inq_tx(to_controller, (unsigned)n);
					venice_bt_track_scan_tx(&session, to_controller, (unsigned)n);
					if (bt_opcode(to_controller, (unsigned)n) == 0x2042u && (unsigned)n >= 5u &&
					    (to_controller[4] & 1u) != 0u) {
						venice_bt_wcoex_save_scan(&session.wifi_coex, NULL, 0u,
						    to_controller, (unsigned)n, true);
					}
					if (quirks & BT_Q_ADV_ADDRESS) {
						bt_adv_sent(&session.adv, to_controller, (unsigned)n);
					}
				} else if (rc == EBUSY &&
				    venice_bt_tx_retry_stash(&session.tx_retry, tx_retry_buf, sizeof(tx_retry_buf),
				    to_controller, (unsigned)n, now_ns)) {
					break;  /* drain RX with short wait before retrying TX */
				} else {
					lck_mtx_lock(&bt_host_lock);
					tx_dropped += (unsigned)n;
					lck_mtx_unlock(&bt_host_lock);
				}
			}
		}
		/* Retry any RX packet deferred by pipe_sync_rx() (e.g. momentary pbufpool exhaustion) without busy-spinning */
		bool retry_wait = (session.tx_retry.len > 0u || session.adv_retry.len > 0u ||
		    session.wifi_coex.pending != VENICE_BT_WCOEX_NONE ||
		    (wcoex_want && !session.wifi_coex.paused && session.le_scan_enabled) ||
		    (!wcoex_want && session.wifi_coex.paused));
		uint32_t rx_before = received;

		lck_mtx_lock(&bt_host_lock);
		if (rx_retry_needed && channel_open && rx_ring_queue.count > 0 && rx_ring != NULL) {
			rx_retry_needed = false;
			rx_retries++;
			retry_wait = true;
			(void)kern_channel_notify(rx_ring, 0);
		}
		lck_mtx_unlock(&bt_host_lock);

		/* what the controller says, a few packets at most, so that bluetoothd's packets are not kept waiting: an LE scan
		 * in a busy place has the controller send reports back to back, and a command to stop it would wait behind them.
		 * The first is waited for up to a second -- the UART's interrupt, or bluetoothd's write (kick), ends the wait --
		 * the rest not at all; 5 ms each with a controller that cannot be kicked (its receive is a poll) or when
		 * retrying a deferred RX notify */
		for (unsigned k = 0; k < 8 && (length = controller->receive(from_controller, sizeof(from_controller),
		    controller->kick == NULL ? 5 : k == 0 ? (retry_wait ? 5 : 1000) : 0)) > 0;
		    k++) {
			enum bt_scan_live_kind scan_kind;

			received++;
			trace_packet('<', from_controller, (unsigned)length);
			if (session.wifi_coex.pending != VENICE_BT_WCOEX_NONE) {
				unsigned wnext_len = 0u;
				uint8_t wlog_act = 0u, wlog_st = 0u;
				int wact = venice_bt_wcoex_on_rx(&session.wifi_coex, from_controller,
				    (unsigned)length, &session.le_scan_enabled,
				    scan_command, sizeof(scan_command), &wnext_len,
				    &wlog_act, &wlog_st);
				if (wact == VENICE_BT_WCOEX_RX_SEND_NEXT) {
					int wsrc;
					trace_packet('~', scan_command, wnext_len);
					wsrc = controller->send(scan_command, wnext_len);
					if (wsrc == 0) {
						session.wifi_coex.cmd_started_ns = now_ns;
						sent++;
					} else {
						session.wifi_coex.pending = VENICE_BT_WCOEX_NONE;
						session.wifi_coex.cmd_started_ns = 0u;
						session.wifi_coex.paused = true;
					}
					continue;
				}
				if (wact == VENICE_BT_WCOEX_RX_ABSORB) {
					say("VENICE-BT-WIFI-COEX: act=%s st=0x%02x en=%u p=%u r=%u def=%u\n",
					    wlog_act == 1u ? "pause" : "resume", wlog_st,
					    (unsigned)session.le_scan_enabled,
					    session.wifi_coex.pause_cnt, session.wifi_coex.resume_cnt,
					    session.wifi_coex.defer_fe3a_cnt);
					continue;
				}
			}
			if (session.scan.state != VENICE_BT_SCAN_IDLE) {
				unsigned next_len = 0;
				int act = venice_bt_scan_on_rx(&session, from_controller, (unsigned)length,
				    scan_command, sizeof(scan_command), &next_len);

				if (act == VENICE_BT_SCAN_RX_SEND_NEXT) {
					int src;
					trace_packet('~', scan_command, next_len);
					src = controller->send(scan_command, next_len);
					if (src == 0) {
						session.scan_started_ns = now_ns;
						sent++;
						continue;
					}
					if (src == EBUSY && session.tx_retry.len == 0u &&
					    venice_bt_tx_retry_stash_kind(&session.tx_retry, tx_retry_buf,
					    sizeof(tx_retry_buf), scan_command, next_len, now_ns,
					    VENICE_BT_TX_KIND_SCAN, 0u, session.scan.original, 0u)) {
						session.scan_started_ns = now_ns;
						break;
					}
					{
						uint16_t orig = session.scan.original;
						unsigned elen = bt_command_complete_status(answer, sizeof(answer), orig, 0x1f);

						session.scan.state = VENICE_BT_SCAN_IDLE;
						session.scan_started_ns = 0u;
						lck_mtx_lock(&bt_host_lock);
						tx_dropped += next_len;
						lck_mtx_unlock(&bt_host_lock);
						if (elen > 0u) {
							answered_here++;
							trace_packet('=', answer, elen);
							deliver(answer, elen, session.generation);
						}
					}
					break;
				}
				if (act == VENICE_BT_SCAN_RX_DELIVER) {
					session.scan_started_ns = 0u;
					if ((length = (int)bt_rewrite(from_controller, (unsigned)length, quirks)) > 0) {
						bt_cle_track_rx(&session.cle, from_controller, (unsigned)length);
						log_cd_rx(&session, from_controller, (unsigned)length);
						(void)deliver(from_controller, (unsigned)length, session.generation);
					}
					break;
				}
			}
			bt_cle_track_rx(&session.cle, from_controller, (unsigned)length);
			scan_kind = bt_scan_live_track_rx(&session.scan_live, from_controller, (unsigned)length);
			maybe_log_inq_rx(from_controller, (unsigned)length);
			venice_bt_track_scan_rx(&session, from_controller, (unsigned)length);
			for (unsigned slot = 0; slot < VENICE_BT_PENDING; slot++) {
				if (session.pending[slot].sent != 0 && bt_untranslate(from_controller, (unsigned)length, session.pending[slot].sent,
				    session.pending[slot].asked)) {
					session.pending[slot].sent = 0;
					break;
				}
			}
			if (quirks & BT_Q_ADV_ADDRESS) {
				unsigned c = 0;
				int what = bt_adv_answer(&session.adv, from_controller, (unsigned)length, adv_command, sizeof(adv_command), &c);

				if (what == BT_ADV_HOLD && (unsigned)length <= sizeof(session.held)) {
					int arc;
					memcpy(session.held, from_controller, (unsigned)length);
					session.held_length = (unsigned)length;
					if (session.adv.given <= 8) {
						say("bt: advertising set %u made: given the random address bluetoothd asked for before\n",
						    adv_command[4]);
					}
					trace_packet('~', adv_command, c);
					arc = controller->send(adv_command, c);
					if (arc == 0) {
						sent++;
						continue;
					}
					if (arc == EBUSY && venice_bt_adv_retry_stash(&session.adv_retry, adv_command, c, now_ns)) {
						break;
					}
					session.adv.giving = false;     /* (not sent: release held CC now so bluetoothd never stalls) */
					if (session.held_length != 0u) {
						deliver(session.held, session.held_length, session.generation);
						session.held_length = 0u;
					}
					continue;
				} else if (what == BT_ADV_HOLD) {
					session.adv.giving = false;
				} else if (what == BT_ADV_RELEASE) {
					if (from_controller[6] != 0) {
						say("bt: advertising set %u refused its address: status %#x\n", adv_command[4],
						    from_controller[6]);
					}
					if (session.held_length != 0) {
						deliver(session.held, session.held_length, session.generation);
						session.held_length = 0;
					}
					continue;
				}
			}
			{
				bool enq_ok = false;

				if ((length = (int)bt_rewrite(from_controller, (unsigned)length, quirks)) > 0) {
					log_cd_rx(&session, from_controller, (unsigned)length);
					enq_ok = deliver(from_controller, (unsigned)length, session.generation);
					if (enq_ok) bt_audio_observe(&session.audio, false, from_controller, (unsigned)length);
				}
				bt_scan_live_track_enqueue(&session.scan_live, scan_kind, enq_ok);
			}
		}
		if (received != rx_before) {
			uint64_t post_ns = 0;

			absolutetime_to_nanoseconds(mach_absolute_time(), &post_ns);
			maybe_log_scan_live(post_ns, &said_scan_live, &said_scan_live_ns, &said_defer, &said_retry, &said_gen, false);
		}
	}
}

/*
 * The Darwin side, made in the order bluetoothd comes to it backwards -- the nodes, the pipe, the kernel control, and
 * the service it looks for last -- and, should a step fail, what the steps before it made taken away again: the
 * controller's driver powers the controller down then, and bluetoothd is not to find a service with nothing behind it.
 * (A second start, or one after a failed start, is refused or tried afresh.)
 */
int
board_bt_start(const struct board_bt_controller *given)
{
	thread_t thread;
	int error;

	if (controller != NULL) {
		return EBUSY;
	}
	quirks = venice_desktop_u32("bt_quirks", 1023u);
	PE_parse_boot_argn("bt_trace", &trace, sizeof(trace));
	PE_parse_boot_argn("bt_inq_diag", &inq_diag, sizeof(inq_diag));
	PE_parse_boot_argn("bt_a2dp_bridge", &btaudio_mode, sizeof(btaudio_mode));
	if (btaudio_mode > BTAUDIO_MODE_INJECT) {
		btaudio_mode = BTAUDIO_MODE_INJECT;
	}
	if ((error = nodes_make()) != 0) {
		return error;
	}
	if ((error = btaudio_make()) != 0) {
		nodes_remove();
		return error;
	}
	if ((error = pipe_make()) != 0) {
		btaudio_remove();
		nodes_remove();
		return error;
	}
	if ((error = control_register()) != 0) {
		pipe_unmake();
		btaudio_remove();
		nodes_remove();
		return error;
	}
	if ((error = board_bt_publish()) != 0) {
		(void)ctl_deregister(control);
		control = NULL;
		pipe_unmake();
		btaudio_remove();
		nodes_remove();
		return error;
	}
	controller = given;
	__atomic_store_n(&bt_wifi_coex_kick_fn, given->kick, __ATOMIC_RELEASE);
	if (kernel_thread_start(carry, NULL, &thread) != KERN_SUCCESS) {
		__atomic_store_n(&bt_wifi_coex_kick_fn, NULL, __ATOMIC_RELEASE);
		controller = NULL;
		board_bt_unpublish();
		(void)ctl_deregister(control);
		control = NULL;
		pipe_unmake();
		btaudio_remove();
		nodes_remove();
		return ENOMEM;
	}
	thread_deallocate(thread);
	btaudio_register_sysctls_once();
	btaudio_try_register_audio_ops();
	say("bt: %s is Darwin's: service \"bluetooth\", /dev/btwake, /dev/hakios-btaudio (mode=%u), "
	    "the Skywalk pipe and com.apple.uart.sk.bluetooth made (bt_quirks=%#x)\n",
	    controller->name, btaudio_mode, quirks);
	return 0;
}
