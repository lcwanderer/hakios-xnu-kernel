/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C USB CDC-NCM 1.0 (NTB-16) framing + built-in L2/L3 diagnostic responder:
 *   - ARP Request -> Reply
 *   - IPv4 ICMP Echo Request -> Echo Reply
 *   - DHCPv4 DISCOVER -> OFFER, REQUEST -> ACK (NO Option 3 Router / NO Option 6 DNS)
 *   - IPv6 NDP Neighbor Solicitation -> Neighbor Advertisement (fe80::24b1:1901 & EUI-64)
 *   - IPv6 ICMPv6 Echo Request -> Echo Reply
 *
 *   - Shared by kernel driver (src/usb_venice.c) and host unit tests (test/).
 *   - Zero XNU-only headers, zero floating-point, zero dynamic allocations,
 *     zero dc zva / FP-SIMD patterns.
 */
#ifndef _VENICE_USB_NCM_CORE_H
#define _VENICE_USB_NCM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VNCM_NTH16_SIG                  UINT32_C(0x484d434e) /* "NCMH" */
#define VNCM_NDP16_SIG                  UINT32_C(0x304d434e) /* "NCM0" */
#define VNCM_NTH16_LEN                  12u
#define VNCM_NDP16_MIN_LEN              16u
#define VNCM_NTB_MAX_SIZE               4096u
#define VNCM_MAX_TX_DGRAMS              16u
#define VNCM_ETH_MIN_LEN                14u
#define VNCM_ETH_MAX_LEN                1514u
#define VNCM_DEFAULT_IP_BE              UINT32_C(0x0a4d1801) /* 10.77.24.1 */
#define VNCM_DEFAULT_CLIENT_IP_BE       UINT32_C(0x0a4d1802) /* 10.77.24.2 */
#define VNCM_DEFAULT_SUBNET_BE          UINT32_C(0xffffff00) /* 255.255.255.0 */
#define VNCM_DHCP_LEASE_SECONDS         UINT32_C(3600)
#define VNCM_DHCP_MAGIC_COOKIE          UINT32_C(0x63825363)

/* CDC-NCM 1.0 Class-Specific Request Codes */
#define VNCM_REQ_SET_ETH_PKT_FILTER     0x43u
#define VNCM_REQ_GET_NTB_PARAMETERS     0x80u
#define VNCM_REQ_GET_NET_ADDRESS        0x81u
#define VNCM_REQ_GET_NTB_FORMAT         0x83u
#define VNCM_REQ_SET_NTB_FORMAT         0x84u
#define VNCM_REQ_GET_NTB_INPUT_SIZE     0x85u
#define VNCM_REQ_SET_NTB_INPUT_SIZE     0x86u
#define VNCM_REQ_GET_MAX_DATAGRAM_SIZE  0x87u
#define VNCM_REQ_SET_MAX_DATAGRAM_SIZE  0x88u

enum vncm_diag_kind {
	VNCM_DIAG_NONE  = 0,
	VNCM_DIAG_ARP   = 1,
	VNCM_DIAG_ICMP4 = 2,
	VNCM_DIAG_DHCP  = 3,
	VNCM_DIAG_NDP   = 4,
	VNCM_DIAG_ICMP6 = 5,
};

/* Device-side locally-administered unicast MAC: [link-layer address] ("VENI\x01") */
static inline void
vncm_default_mac(uint8_t mac[6])
{
	mac[0] = 0x02u;
	mac[1] = 0x56u;
	mac[2] = 0x45u;
	mac[3] = 0x4eu;
	mac[4] = 0x49u;
	mac[5] = 0x01u;
}

/* Host-side locally-administered unicast MAC (iMACAddress): [link-layer address] */
static inline void
vncm_default_host_mac(uint8_t mac[6])
{
	mac[0] = 0x02u;
	mac[1] = 0x56u;
	mac[2] = 0x45u;
	mac[3] = 0x4eu;
	mac[4] = 0x49u;
	mac[5] = 0x02u;
}

static inline uint32_t
vncm_client_ip_for_server(uint32_t server_ip_be)
{
	if (server_ip_be == VNCM_DEFAULT_IP_BE) {
		return VNCM_DEFAULT_CLIENT_IP_BE;
	}
	uint32_t host_octet = server_ip_be & 0xffu;
	uint32_t client_octet = (host_octet == 2u) ? 3u : 2u;
	return (server_ip_be & 0xffffff00u) | client_octet;
}

static inline uint16_t
vncm_rd16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
vncm_rd32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
vncm_wr16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)(v >> 8);
}

static inline void
vncm_wr32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint16_t
vncm_rd16_be(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t
vncm_rd32_be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void
vncm_wr16_be(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline void
vncm_wr32_be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static inline void
vncm_build_ntb_params(uint8_t out[28], uint32_t ntb_max_size)
{
	uint32_t sz = (ntb_max_size >= 2048u) ? ntb_max_size : VNCM_NTB_MAX_SIZE;
	vncm_wr16_le(out + 0, 28u);           /* wLength */
	vncm_wr16_le(out + 2, 0x0001u);       /* bmNtbFormatsSupported: NTB-16 */
	vncm_wr32_le(out + 4, sz);            /* dwNtbInMaxSize */
	vncm_wr16_le(out + 8, 4u);            /* wNdpInDivisor */
	vncm_wr16_le(out + 10, 0u);           /* wNdpInPayloadRemainder */
	vncm_wr16_le(out + 12, 4u);           /* wNdpInAlignment */
	vncm_wr16_le(out + 14, 0u);           /* wReserved */
	vncm_wr32_le(out + 16, sz);           /* dwNtbOutMaxSize */
	vncm_wr16_le(out + 20, 4u);           /* wNdpOutDivisor */
	vncm_wr16_le(out + 22, 0u);           /* wNdpOutPayloadRemainder */
	vncm_wr16_le(out + 24, 4u);           /* wNdpOutAlignment */
	vncm_wr16_le(out + 26, 0u);           /* wNtbOutMaxDatagrams (0 = unlimited within dwNtbOutMaxSize) */
}

static inline void
vncm_build_notif_conn(uint8_t out[8], uint16_t iface, bool connected)
{
	out[0] = 0xa1u;
	out[1] = 0x00u; /* NETWORK_CONNECTION */
	vncm_wr16_le(out + 2, connected ? 1u : 0u);
	vncm_wr16_le(out + 4, iface);
	vncm_wr16_le(out + 6, 0u);
}

static inline void
vncm_build_notif_speed(uint8_t out[16], uint16_t iface, uint32_t bps)
{
	out[0] = 0xa1u;
	out[1] = 0x2au; /* CONNECTION_SPEED_CHANGE */
	vncm_wr16_le(out + 2, 0u);
	vncm_wr16_le(out + 4, iface);
	vncm_wr16_le(out + 6, 8u);
	vncm_wr32_le(out + 8, bps);  /* DLBitRate */
	vncm_wr32_le(out + 12, bps); /* ULBitRate */
}

/*
 * Pack a single Ethernet frame into an NTB-16 block:
 *   [0..11]   NTH16 ("NCMH", wHeaderLength=12, wSequence=seq, wBlockLength=28+frame_len, wNdpIndex=12)
 *   [12..27]  NDP16 ("NCM0", wLength=16, wNextNdpIndex=0, dgram0={28, frame_len}, term={0,0})
 *   [28..]    Ethernet frame
 */
static inline uint32_t
vncm_pack_ntb16(uint8_t *dst, uint32_t dst_cap, uint16_t seq, const uint8_t *frame, uint32_t frame_len)
{
	if (dst == NULL || frame == NULL || frame_len < VNCM_ETH_MIN_LEN || frame_len > VNCM_ETH_MAX_LEN) {
		return 0u;
	}
	uint32_t ntb_total = VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN + frame_len;
	if (ntb_total > dst_cap || ntb_total > 0xffffu) {
		return 0u;
	}
	vncm_wr32_le(dst + 0, VNCM_NTH16_SIG);
	vncm_wr16_le(dst + 4, VNCM_NTH16_LEN);
	vncm_wr16_le(dst + 6, seq);
	vncm_wr16_le(dst + 8, (uint16_t)ntb_total);
	vncm_wr16_le(dst + 10, VNCM_NTH16_LEN); /* wNdpIndex = 12 (4-byte aligned) */

	vncm_wr32_le(dst + 12, VNCM_NDP16_SIG);
	vncm_wr16_le(dst + 16, VNCM_NDP16_MIN_LEN);
	vncm_wr16_le(dst + 18, 0u); /* wNextNdpIndex */
	vncm_wr16_le(dst + 20, (uint16_t)(VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN)); /* wDatagramIndex = 28 */
	vncm_wr16_le(dst + 22, (uint16_t)frame_len);
	vncm_wr16_le(dst + 24, 0u); /* terminator index */
	vncm_wr16_le(dst + 26, 0u); /* terminator length */

	for (uint32_t i = 0u; i < frame_len; i++) {
		dst[28u + i] = frame[i];
	}
	return ntb_total;
}

/*
 * Pack 1..max_frames Ethernet frames from a circular TX queue into a single NTB-16 block:
 *   - Strictly obeys CDC-NCM 1.0 4-byte alignment (wNdpInDivisor=4, wNdpInPayloadRemainder=0,
 *     wNdpInAlignment=4) and zero-pads inter-datagram gaps (zero kernel memory disclosure).
 *   - When 1 frame is available, produces the exact 28 + frame_len layout of vncm_pack_ntb16().
 *   - Advances *tail_inout by the number of frames packed and writes *frames_packed_out.
 */
static inline uint32_t
vncm_pack_ntb16_multi(uint8_t *dst, uint32_t dst_cap, uint16_t seq,
    const uint8_t (*q_bufs)[1536], const uint16_t *q_lens,
    uint32_t q_slots_mask, uint32_t head, uint32_t *tail_inout,
    uint32_t *frames_packed_out)
{
	if (frames_packed_out != NULL) {
		*frames_packed_out = 0u;
	}
	if (dst == NULL || q_bufs == NULL || q_lens == NULL || tail_inout == NULL) {
		return 0u;
	}
	uint32_t cap = (dst_cap > 0xffffu) ? 0xffffu : dst_cap;
	uint32_t tail = *tail_inout;
	uint32_t chosen_idx[VNCM_MAX_TX_DGRAMS];
	uint16_t chosen_len[VNCM_MAX_TX_DGRAMS];
	uint32_t count = 0u;
	uint32_t scan = tail;

	/* Pass 1: determine how many valid queued frames fit in [NTH16 + NDP16 + aligned payloads <= cap] */
	while (scan != head && count < VNCM_MAX_TX_DGRAMS) {
		uint32_t slot = scan & q_slots_mask;
		uint16_t flen = q_lens[slot];
		scan = (scan + 1u) & q_slots_mask;
		if (flen < VNCM_ETH_MIN_LEN || flen > VNCM_ETH_MAX_LEN) {
			/* Drop malformed entry if only at head of batch */
			if (count == 0u) {
				tail = scan;
			}
			continue;
		}
		uint32_t next_count = count + 1u;
		uint32_t ndp_len = 8u + 4u * (next_count + 1u);
		uint32_t off = VNCM_NTH16_LEN + ndp_len; /* Always 4-byte aligned (12 + 8 + 4*k) */
		for (uint32_t i = 0u; i < count; i++) {
			off = (off + 3u) & ~3u;
			off += (uint32_t)chosen_len[i];
		}
		off = (off + 3u) & ~3u;
		off += (uint32_t)flen;
		if (off > cap) {
			break;
		}
		chosen_idx[count] = slot;
		chosen_len[count] = flen;
		count = next_count;
		tail = scan;
	}

	*tail_inout = tail;
	if (count == 0u) {
		return 0u;
	}

	/* Pass 2: emit NTH16 + NDP16 + 4-byte aligned Ethernet frames */
	uint32_t ndp_len = 8u + 4u * (count + 1u);
	uint32_t pay_off = VNCM_NTH16_LEN + ndp_len;

	vncm_wr32_le(dst + 12u, VNCM_NDP16_SIG);
	vncm_wr16_le(dst + 16u, (uint16_t)ndp_len);
	vncm_wr16_le(dst + 18u, 0u); /* wNextNdpIndex */

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t aligned = (pay_off + 3u) & ~3u;
		while (pay_off < aligned) {
			dst[pay_off++] = 0u;
		}
		uint16_t flen = chosen_len[i];
		const uint8_t *src = q_bufs[chosen_idx[i]];
		vncm_wr16_le(dst + 20u + 4u * i, (uint16_t)pay_off);
		vncm_wr16_le(dst + 22u + 4u * i, flen);
		for (uint32_t b = 0u; b < (uint32_t)flen; b++) {
			dst[pay_off + b] = src[b];
		}
		pay_off += (uint32_t)flen;
	}
	/* Terminating NDP16 datagram pointer pair {0, 0} */
	vncm_wr16_le(dst + 20u + 4u * count, 0u);
	vncm_wr16_le(dst + 22u + 4u * count, 0u);

	vncm_wr32_le(dst + 0u, VNCM_NTH16_SIG);
	vncm_wr16_le(dst + 4u, VNCM_NTH16_LEN);
	vncm_wr16_le(dst + 6u, seq);
	vncm_wr16_le(dst + 8u, (uint16_t)pay_off);
	vncm_wr16_le(dst + 10u, VNCM_NTH16_LEN);

	if (frames_packed_out != NULL) {
		*frames_packed_out = count;
	}
	return pay_off;
}

typedef void (*vncm_frame_cb_t)(void *ctx, const uint8_t *frame, uint32_t frame_len);

/*
 * Unpack all Ethernet frames from an NTB-16 block (strictly bounds-checked).
 * Returns number of valid Ethernet frames delivered.
 */
static inline uint32_t
vncm_unpack_ntb16(const uint8_t *ntb, uint32_t ntb_len, vncm_frame_cb_t cb, void *ctx)
{
	if (ntb == NULL || ntb_len < (VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN)) {
		return 0u;
	}
	if (vncm_rd32_le(ntb + 0) != VNCM_NTH16_SIG) {
		return 0u;
	}
	uint16_t hdr_len = vncm_rd16_le(ntb + 4);
	uint16_t blk_len = vncm_rd16_le(ntb + 8);
	uint16_t ndp_idx = vncm_rd16_le(ntb + 10);
	if (hdr_len != VNCM_NTH16_LEN || blk_len == 0u) {
		return 0u;
	}
	uint32_t eff_len = (blk_len < ntb_len) ? (uint32_t)blk_len : ntb_len;
	uint32_t delivered = 0u;

	for (uint32_t ndp_hops = 0u; ndp_hops < 8u && ndp_idx != 0u; ndp_hops++) {
		if ((uint32_t)ndp_idx + VNCM_NDP16_MIN_LEN > eff_len) {
			break;
		}
		const uint8_t *ndp = ntb + ndp_idx;
		if (vncm_rd32_le(ndp + 0) != VNCM_NDP16_SIG) {
			break;
		}
		uint16_t ndp_len = vncm_rd16_le(ndp + 4);
		uint16_t next_ndp = vncm_rd16_le(ndp + 6);
		if (ndp_len < VNCM_NDP16_MIN_LEN || (uint32_t)ndp_idx + (uint32_t)ndp_len > eff_len) {
			break;
		}
		for (uint32_t off = 8u; off + 4u <= (uint32_t)ndp_len; off += 4u) {
			uint16_t dg_idx = vncm_rd16_le(ndp + off);
			uint16_t dg_len = vncm_rd16_le(ndp + off + 2u);
			if (dg_idx == 0u && dg_len == 0u) {
				break;
			}
			if (dg_len < VNCM_ETH_MIN_LEN || dg_len > VNCM_ETH_MAX_LEN) {
				continue;
			}
			if ((uint32_t)dg_idx + (uint32_t)dg_len > eff_len) {
				continue;
			}
			if (cb != NULL) {
				cb(ctx, ntb + dg_idx, (uint32_t)dg_len);
			}
			delivered++;
		}
		ndp_idx = next_ndp;
	}
	return delivered;
}

static inline uint32_t
vncm_csum_add(uint32_t sum, const uint8_t *data, uint32_t len)
{
	uint32_t i = 0u;
	while (i + 1u < len) {
		sum += ((uint32_t)data[i] << 8) | (uint32_t)data[i + 1u];
		i += 2u;
	}
	if (i < len) {
		sum += (uint32_t)data[i] << 8;
	}
	return sum;
}

static inline uint16_t
vncm_csum_finish(uint32_t sum)
{
	while ((sum >> 16) != 0u) {
		sum = (sum & 0xffffu) + (sum >> 16);
	}
	return (uint16_t)(~sum & 0xffffu);
}

static inline uint16_t
vncm_inet_csum(const uint8_t *data, uint32_t len)
{
	return vncm_csum_finish(vncm_csum_add(0u, data, len));
}

static inline uint16_t
vncm_ipv4_udp_csum(uint32_t src_ip_be, uint32_t dst_ip_be, const uint8_t *udp, uint32_t udp_len)
{
	uint32_t sum = 0u;
	sum += (src_ip_be >> 16) & 0xffffu;
	sum += src_ip_be & 0xffffu;
	sum += (dst_ip_be >> 16) & 0xffffu;
	sum += dst_ip_be & 0xffffu;
	sum += 17u; /* IPPROTO_UDP */
	sum += udp_len & 0xffffu;
	sum = vncm_csum_add(sum, udp, udp_len);
	uint16_t res = vncm_csum_finish(sum);
	return (res == 0u) ? 0xffffu : res;
}

static inline uint16_t
vncm_ipv6_icmp_csum(const uint8_t src6[16], const uint8_t dst6[16], const uint8_t *icmp6, uint32_t icmp6_len)
{
	uint32_t sum = 0u;
	sum = vncm_csum_add(sum, src6, 16u);
	sum = vncm_csum_add(sum, dst6, 16u);
	sum += (icmp6_len >> 16) & 0xffffu;
	sum += icmp6_len & 0xffffu;
	sum += 58u; /* IPPROTO_ICMPV6 */
	sum = vncm_csum_add(sum, icmp6, icmp6_len);
	return vncm_csum_finish(sum);
}

static inline bool
vncm_ipv6_eq(const uint8_t a[16], const uint8_t b[16])
{
	for (uint32_t i = 0u; i < 16u; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

static inline bool
vncm_ipv6_is_zero(const uint8_t a[16])
{
	for (uint32_t i = 0u; i < 16u; i++) {
		if (a[i] != 0u) {
			return false;
		}
	}
	return true;
}

static inline void
vncm_ipv6_build_ll_fixed(uint8_t out[16])
{
	/* fe80::24b1:1901 */
	for (uint32_t i = 0u; i < 16u; i++) out[i] = 0u;
	out[0] = 0xfeu;
	out[1] = 0x80u;
	out[12] = 0x24u;
	out[13] = 0xb1u;
	out[14] = 0x19u;
	out[15] = 0x01u;
}

static inline void
vncm_ipv6_build_ll_eui64(const uint8_t mac[6], uint8_t out[16])
{
	/* fe80::(mac[0]^2)mac[1]:mac[2]ff:femac[3]:mac[4]mac[5] */
	for (uint32_t i = 0u; i < 16u; i++) out[i] = 0u;
	out[0] = 0xfeu;
	out[1] = 0x80u;
	out[8] = (uint8_t)(mac[0] ^ 0x02u);
	out[9] = mac[1];
	out[10] = mac[2];
	out[11] = 0xffu;
	out[12] = 0xfeu;
	out[13] = mac[3];
	out[14] = mac[4];
	out[15] = mac[5];
}

static inline bool
vncm_ipv6_is_our_ll(const uint8_t our_mac[6], const uint8_t addr[16])
{
	uint8_t fixed[16];
	uint8_t eui64[16];
	vncm_ipv6_build_ll_fixed(fixed);
	vncm_ipv6_build_ll_eui64(our_mac, eui64);
	return vncm_ipv6_eq(addr, fixed) || vncm_ipv6_eq(addr, eui64);
}

/*
 * Built-in minimal DHCPv4 responder (DISCOVER -> OFFER, REQUEST -> ACK):
 *   - Leases client_ip (10.77.24.2), server_id = our_ip_be (10.77.24.1), mask /24, lease 3600s.
 *   - Explicitly OMITS Option 3 (Router) and Option 6 (DNS) so macOS never hijacks default route!
 */
static inline bool
vncm_diag_handle_dhcpv4(const uint8_t our_mac[6], uint32_t our_ip_be,
    const uint8_t *rx, uint32_t rx_len, const uint8_t *ip, uint32_t ihl, uint16_t tot_len,
    uint8_t *tx, uint32_t tx_cap, uint32_t *tx_len_out)
{
	if ((uint32_t)tot_len < ihl + 8u + 240u || 14u + (uint32_t)tot_len > rx_len) {
		return false;
	}
	const uint8_t *udp = ip + ihl;
	uint16_t sport = vncm_rd16_be(udp + 0);
	uint16_t dport = vncm_rd16_be(udp + 2);
	uint16_t ulen = vncm_rd16_be(udp + 4);
	if (sport != 68u || dport != 67u || ulen < 8u + 240u || ihl + (uint32_t)ulen > (uint32_t)tot_len) {
		return false;
	}
	const uint8_t *bootp = udp + 8;
	uint32_t bootp_len = (uint32_t)ulen - 8u;
	if (bootp[0] != 1u || bootp[1] != 1u || bootp[2] != 6u) { /* BOOTREQUEST, Ethernet, hlen=6 */
		return false;
	}
	if (vncm_rd32_be(bootp + 236) != VNCM_DHCP_MAGIC_COOKIE) {
		return false;
	}

	/* Parse DHCP options for Option 53 (Message Type) */
	uint8_t msg_type = 0u;
	for (uint32_t off = 240u; off < bootp_len; ) {
		uint8_t opt = bootp[off++];
		if (opt == 0u) {
			continue; /* PAD */
		}
		if (opt == 255u) {
			break; /* END */
		}
		if (off >= bootp_len) {
			break;
		}
		uint8_t olen = bootp[off++];
		if (off + (uint32_t)olen > bootp_len) {
			break;
		}
		if (opt == 53u && olen == 1u) {
			msg_type = bootp[off];
		}
		off += (uint32_t)olen;
	}

	uint8_t reply_type = 0u;
	if (msg_type == 1u) {
		reply_type = 2u; /* DISCOVER -> OFFER */
	} else if (msg_type == 3u) {
		reply_type = 5u; /* REQUEST -> ACK */
	} else {
		return false;
	}

	/* Reply BOOTP (240 B) + DHCP options (22 B) = 262 B -> padded to 300 B */
	const uint32_t reply_bootp_len = 300u;
	const uint32_t reply_udp_len = 8u + reply_bootp_len;
	const uint32_t reply_ip_len = 20u + reply_udp_len;
	const uint32_t out_len = 14u + reply_ip_len;
	if (out_len > tx_cap) {
		return false;
	}

	for (uint32_t i = 0u; i < out_len; i++) {
		tx[i] = 0u;
	}

	uint16_t bflags = vncm_rd16_be(bootp + 10);
	bool bcast = ((bflags & 0x8000u) != 0u);
	uint32_t client_ip_be = vncm_client_ip_for_server(our_ip_be);
	uint32_t dst_ip_be = bcast ? UINT32_C(0xffffffff) : client_ip_be;

	/* Ethernet header */
	for (uint32_t i = 0u; i < 6u; i++) {
		tx[i] = bcast ? 0xffu : bootp[28u + i];
		tx[6u + i] = our_mac[i];
	}
	if (!bcast && tx[0] == 0u && tx[1] == 0u && tx[2] == 0u &&
	    tx[3] == 0u && tx[4] == 0u && tx[5] == 0u) {
		for (uint32_t i = 0u; i < 6u; i++) {
			tx[i] = rx[6u + i];
		}
	}
	vncm_wr16_be(tx + 12, 0x0800u);

	/* IPv4 header */
	uint8_t *rip = tx + 14;
	rip[0] = 0x45u;
	rip[1] = 0x00u;
	vncm_wr16_be(rip + 2, (uint16_t)reply_ip_len);
	vncm_wr16_be(rip + 4, 0x24b1u);
	vncm_wr16_be(rip + 6, 0x0000u);
	rip[8] = 64u;
	rip[9] = 17u; /* UDP */
	vncm_wr32_be(rip + 12, our_ip_be);
	vncm_wr32_be(rip + 16, dst_ip_be);
	vncm_wr16_be(rip + 10, vncm_inet_csum(rip, 20u));

	/* UDP header */
	uint8_t *rudp = rip + 20;
	vncm_wr16_be(rudp + 0, 67u);
	vncm_wr16_be(rudp + 2, 68u);
	vncm_wr16_be(rudp + 4, (uint16_t)reply_udp_len);
	vncm_wr16_be(rudp + 6, 0u);

	/* BOOTP + DHCP payload */
	uint8_t *rb = rudp + 8;
	rb[0] = 2u; /* BOOTREPLY */
	rb[1] = 1u; /* Ethernet */
	rb[2] = 6u; /* hlen */
	rb[3] = 0u; /* hops */
	for (uint32_t i = 0u; i < 4u; i++) {
		rb[4u + i] = bootp[4u + i]; /* xid */
	}
	vncm_wr16_be(rb + 10, bflags);
	vncm_wr32_be(rb + 16, client_ip_be); /* yiaddr */
	vncm_wr32_be(rb + 20, our_ip_be);    /* siaddr */
	for (uint32_t i = 0u; i < 16u; i++) {
		rb[28u + i] = bootp[28u + i]; /* chaddr */
	}
	vncm_wr32_be(rb + 236, VNCM_DHCP_MAGIC_COOKIE);

	/* Options: 53 (Type), 54 (Server ID), 51 (Lease), 1 (Subnet Mask), 255 (End).
	 * STRICTLY NO Option 3 (Router) and NO Option 6 (DNS)! */
	uint32_t o = 240u;
	rb[o++] = 53u; rb[o++] = 1u; rb[o++] = reply_type;
	rb[o++] = 54u; rb[o++] = 4u; vncm_wr32_be(rb + o, our_ip_be); o += 4u;
	rb[o++] = 51u; rb[o++] = 4u; vncm_wr32_be(rb + o, VNCM_DHCP_LEASE_SECONDS); o += 4u;
	rb[o++] = 1u;  rb[o++] = 4u; vncm_wr32_be(rb + o, VNCM_DEFAULT_SUBNET_BE); o += 4u;
	rb[o++] = 255u;

	vncm_wr16_be(rudp + 6, vncm_ipv4_udp_csum(our_ip_be, dst_ip_be, rudp, reply_udp_len));
	*tx_len_out = out_len;
	return true;
}

/*
 * Built-in diagnostic L2/L3 responder (usb_net_ping=1):
 *   - ARP Request (0x0806, oper=1) targeting our_ip_be -> ARP Reply (oper=2)
 *   - IPv4 ICMP Echo Request (0x0800, proto=1, type=8) targeting our_ip_be -> Echo Reply (type=0)
 *   - IPv4 DHCPv4 (0x0800, proto=17, 68->67) DISCOVER/REQUEST -> OFFER/ACK (no Router/DNS)
 *   - IPv6 NDP NS (0x86DD, nh=58, type=135) targeting fe80::24b1:1901 / EUI-64 -> NA (type=136)
 *   - IPv6 ICMPv6 Echo Request (0x86DD, nh=58, type=128) -> Echo Reply (type=129)
 */
static inline bool
vncm_diag_handle_frame_ex(const uint8_t our_mac[6], uint32_t our_ip_be,
    const uint8_t *rx, uint32_t rx_len, uint8_t *tx, uint32_t tx_cap,
    uint32_t *tx_len_out, enum vncm_diag_kind *kind_out)
{
	if (kind_out != NULL) {
		*kind_out = VNCM_DIAG_NONE;
	}
	if (our_mac == NULL || rx == NULL || tx == NULL || tx_len_out == NULL || rx_len < VNCM_ETH_MIN_LEN) {
		return false;
	}
	uint16_t eth_type = vncm_rd16_be(rx + 12);

	/* 1. ARP Request (EtherType 0x0806) */
	if (eth_type == 0x0806u && rx_len >= 42u && tx_cap >= 42u) {
		const uint8_t *arp = rx + 14;
		uint16_t htype = vncm_rd16_be(arp + 0);
		uint16_t ptype = vncm_rd16_be(arp + 2);
		uint16_t oper = vncm_rd16_be(arp + 6);
		uint32_t tpa = vncm_rd32_be(arp + 24);
		if (htype == 1u && ptype == 0x0800u && arp[4] == 6u && arp[5] == 4u &&
		    oper == 1u && tpa == our_ip_be) {
			for (uint32_t i = 0u; i < 6u; i++) {
				tx[i] = arp[8u + i];
				tx[6u + i] = our_mac[i];
			}
			vncm_wr16_be(tx + 12, 0x0806u);
			uint8_t *rarp = tx + 14;
			vncm_wr16_be(rarp + 0, 1u);
			vncm_wr16_be(rarp + 2, 0x0800u);
			rarp[4] = 6u;
			rarp[5] = 4u;
			vncm_wr16_be(rarp + 6, 2u); /* ARP Reply */
			for (uint32_t i = 0u; i < 6u; i++) {
				rarp[8u + i] = our_mac[i];
				rarp[18u + i] = arp[8u + i];
			}
			vncm_wr32_be(rarp + 14, our_ip_be);
			for (uint32_t i = 0u; i < 4u; i++) {
				rarp[24u + i] = arp[14u + i];
			}
			*tx_len_out = 42u;
			if (kind_out != NULL) *kind_out = VNCM_DIAG_ARP;
			return true;
		}
		return false;
	}

	/* 2. IPv4: DHCPv4 (UDP 68->67) or ICMPv4 Echo Request (proto=1, type=8) */
	if (eth_type == 0x0800u && rx_len >= 34u) {
		const uint8_t *ip = rx + 14;
		uint8_t ver = (uint8_t)(ip[0] >> 4);
		uint32_t ihl = (uint32_t)(ip[0] & 0x0fu) * 4u;
		uint16_t tot_len = vncm_rd16_be(ip + 2);
		uint8_t proto = ip[9];
		if (ver != 4u || ihl < 20u || tot_len < ihl || 14u + (uint32_t)tot_len > rx_len) {
			return false;
		}
		if (proto == 17u) {
			if (vncm_diag_handle_dhcpv4(our_mac, our_ip_be, rx, rx_len, ip, ihl, tot_len,
			    tx, tx_cap, tx_len_out)) {
				if (kind_out != NULL) *kind_out = VNCM_DIAG_DHCP;
				return true;
			}
			return false;
		}
		uint32_t dst_ip = vncm_rd32_be(ip + 16);
		if (proto != 1u || dst_ip != our_ip_be) {
			return false;
		}
		if (tot_len < ihl + 8u || 14u + (uint32_t)tot_len > tx_cap) {
			return false;
		}
		const uint8_t *icmp = ip + ihl;
		if (icmp[0] != 8u || icmp[1] != 0u) {
			return false;
		}
		uint32_t out_len = 14u + (uint32_t)tot_len;
		for (uint32_t i = 0u; i < 6u; i++) {
			tx[i] = rx[6u + i];
			tx[6u + i] = our_mac[i];
		}
		vncm_wr16_be(tx + 12, 0x0800u);
		for (uint32_t i = 0u; i < (uint32_t)tot_len; i++) {
			tx[14u + i] = ip[i];
		}
		uint8_t *rip = tx + 14;
		for (uint32_t i = 0u; i < 4u; i++) {
			rip[12u + i] = ip[16u + i];
			rip[16u + i] = ip[12u + i];
		}
		rip[8] = 64u;
		rip[10] = 0u;
		rip[11] = 0u;
		vncm_wr16_be(rip + 10, vncm_inet_csum(rip, ihl));

		uint8_t *ricmp = rip + ihl;
		uint32_t icmp_len = (uint32_t)tot_len - ihl;
		ricmp[0] = 0u; /* Echo Reply */
		ricmp[1] = 0u;
		ricmp[2] = 0u;
		ricmp[3] = 0u;
		vncm_wr16_be(ricmp + 2, vncm_inet_csum(ricmp, icmp_len));

		*tx_len_out = out_len;
		if (kind_out != NULL) *kind_out = VNCM_DIAG_ICMP4;
		return true;
	}

	/* 3. IPv6: NDP Neighbor Solicitation (135->136) or ICMPv6 Echo Request (128->129) */
	if (eth_type == 0x86ddu && rx_len >= 14u + 40u + 8u) {
		const uint8_t *ip6 = rx + 14;
		if ((ip6[0] >> 4) != 6u || ip6[6] != 58u) { /* version 6, Next Header = ICMPv6 */
			return false;
		}
		uint16_t plen = vncm_rd16_be(ip6 + 4);
		if (plen < 8u || 14u + 40u + (uint32_t)plen > rx_len) {
			return false;
		}
		const uint8_t *src6 = ip6 + 8;
		const uint8_t *dst6 = ip6 + 24;
		const uint8_t *icmp6 = ip6 + 40;

		/* 3a. ICMPv6 Neighbor Solicitation (type 135, code 0) */
		if (icmp6[0] == 135u && icmp6[1] == 0u && plen >= 24u) {
			const uint8_t *target6 = icmp6 + 8;
			if (!vncm_ipv6_is_our_ll(our_mac, target6)) {
				return false;
			}
			const uint32_t na_len = 32u; /* 24 B NA + 8 B Target Link-Layer Address opt */
			const uint32_t out_len = 14u + 40u + na_len;
			if (out_len > tx_cap) {
				return false;
			}
			bool src_unspec = vncm_ipv6_is_zero(src6);
			if (src_unspec) {
				/* All-nodes multicast [link-layer address] */
				tx[0] = 0x33u; tx[1] = 0x33u; tx[2] = 0x00u;
				tx[3] = 0x00u; tx[4] = 0x00u; tx[5] = 0x01u;
			} else {
				for (uint32_t i = 0u; i < 6u; i++) tx[i] = rx[6u + i];
			}
			for (uint32_t i = 0u; i < 6u; i++) tx[6u + i] = our_mac[i];
			vncm_wr16_be(tx + 12, 0x86ddu);

			uint8_t *rip6 = tx + 14;
			rip6[0] = 0x60u; rip6[1] = 0u; rip6[2] = 0u; rip6[3] = 0u;
			vncm_wr16_be(rip6 + 4, (uint16_t)na_len);
			rip6[6] = 58u;  /* ICMPv6 */
			rip6[7] = 255u; /* RFC 4861 mandatory Hop Limit 255 */
			for (uint32_t i = 0u; i < 16u; i++) {
				rip6[8u + i] = target6[i];
			}
			if (src_unspec) {
				for (uint32_t i = 0u; i < 16u; i++) rip6[24u + i] = 0u;
				rip6[24] = 0xffu; rip6[25] = 0x02u; rip6[39] = 0x01u; /* ff02::1 */
			} else {
				for (uint32_t i = 0u; i < 16u; i++) rip6[24u + i] = src6[i];
			}

			uint8_t *rna = rip6 + 40;
			rna[0] = 136u; /* Neighbor Advertisement */
			rna[1] = 0u;
			rna[2] = 0u; rna[3] = 0u;
			/* Flags: Override (0x20) | Solicited (0x40 if unicast src) */
			vncm_wr32_be(rna + 4, src_unspec ? UINT32_C(0x20000000) : UINT32_C(0x60000000));
			for (uint32_t i = 0u; i < 16u; i++) {
				rna[8u + i] = target6[i];
			}
			/* Option 2: Target Link-Layer Address (length = 1 unit = 8 bytes) */
			rna[24] = 2u;
			rna[25] = 1u;
			for (uint32_t i = 0u; i < 6u; i++) {
				rna[26u + i] = our_mac[i];
			}
			vncm_wr16_be(rna + 2, vncm_ipv6_icmp_csum(rip6 + 8, rip6 + 24, rna, na_len));
			*tx_len_out = out_len;
			if (kind_out != NULL) *kind_out = VNCM_DIAG_NDP;
			return true;
		}

		/* 3b. ICMPv6 Echo Request (type 128, code 0) */
		if (icmp6[0] == 128u && icmp6[1] == 0u && vncm_ipv6_is_our_ll(our_mac, dst6)) {
			uint32_t out_len = 14u + 40u + (uint32_t)plen;
			if (out_len > tx_cap) {
				return false;
			}
			for (uint32_t i = 0u; i < 6u; i++) {
				tx[i] = rx[6u + i];
				tx[6u + i] = our_mac[i];
			}
			vncm_wr16_be(tx + 12, 0x86ddu);

			uint8_t *rip6 = tx + 14;
			rip6[0] = 0x60u; rip6[1] = 0u; rip6[2] = 0u; rip6[3] = 0u;
			vncm_wr16_be(rip6 + 4, plen);
			rip6[6] = 58u;
			rip6[7] = 64u;
			for (uint32_t i = 0u; i < 16u; i++) {
				rip6[8u + i] = dst6[i];
				rip6[24u + i] = src6[i];
			}
			uint8_t *recho = rip6 + 40;
			for (uint32_t i = 0u; i < (uint32_t)plen; i++) {
				recho[i] = icmp6[i];
			}
			recho[0] = 129u; /* Echo Reply */
			recho[1] = 0u;
			recho[2] = 0u;
			recho[3] = 0u;
			vncm_wr16_be(recho + 2, vncm_ipv6_icmp_csum(rip6 + 8, rip6 + 24, recho, (uint32_t)plen));
			*tx_len_out = out_len;
			if (kind_out != NULL) *kind_out = VNCM_DIAG_ICMP6;
			return true;
		}
	}
	return false;
}

static inline bool
vncm_diag_handle_dhcpv4_only(const uint8_t our_mac[6], uint32_t our_ip_be,
    const uint8_t *rx, uint32_t rx_len, uint8_t *tx, uint32_t tx_cap, uint32_t *tx_len_out)
{
	if (our_mac == NULL || rx == NULL || tx == NULL || tx_len_out == NULL || rx_len < 14u + 20u + 8u + 240u) {
		return false;
	}
	if (vncm_rd16_be(rx + 12) != 0x0800u) {
		return false;
	}
	const uint8_t *ip = rx + 14;
	uint8_t ver = (uint8_t)(ip[0] >> 4);
	uint32_t ihl = (uint32_t)(ip[0] & 0x0fu) * 4u;
	uint16_t tot_len = vncm_rd16_be(ip + 2);
	if (ver != 4u || ihl < 20u || ip[9] != 17u || tot_len < ihl || 14u + (uint32_t)tot_len > rx_len) {
		return false;
	}
	return vncm_diag_handle_dhcpv4(our_mac, our_ip_be, rx, rx_len, ip, ihl, tot_len, tx, tx_cap, tx_len_out);
}

static inline bool
vncm_diag_handle_frame(const uint8_t our_mac[6], uint32_t our_ip_be,
    const uint8_t *rx, uint32_t rx_len, uint8_t *tx, uint32_t tx_cap, uint32_t *tx_len_out)
{
	return vncm_diag_handle_frame_ex(our_mac, our_ip_be, rx, rx_len, tx, tx_cap, tx_len_out, NULL);
}

#endif /* _VENICE_USB_NCM_CORE_H */
