/* SPDX-License-Identifier: APSL-2.0 */
/* Probe in the former EDL build-info slot. Never used by bt_host.
 * Invalid or ambiguous transactions close this setup, without retry,
 * any later EDL exchange, or the ordinary reset fallback. The existing
 * async completion and quiesce still own hardware cleanup. */
static bool
vbt_board_exclusive(void)
{
	return __atomic_load_n(&venice_bt.async_running, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_bt.async_done, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE) &&
	    __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE) == VBT_CHECK_OFF &&
	    __atomic_load_n(&vbt_vote_state, __ATOMIC_ACQUIRE) == VBT_VOTES_OFF &&
	    !venice_bt.started_host && venice_bt.active && venice_bt.ctx_valid &&
	    venice_bt.async_mode == 3 && vbt_power_receipt && ml_get_interrupts_enabled();
}

static bool
vbt_read_board_once(uint64_t end, bool confirmed)
{
	/* FormRegularPaths and DownloadTlvFile select filenames separately.
	 * This command is only the stock GetBoardIdReq, never a tag write. */
	static const uint8_t request[] = { 0x01u, 0x00u, 0xfcu, 0x01u, 0x23u };
	uint8_t rx[128];
	uint16_t code = 0u;
	uint64_t start = now_us();
	uint64_t limit = end > start && end - start > 100000u ? start + 100000u : end;
	unsigned state = 1u;
	unsigned received = 0u;
	if (!confirmed || !vbt_board_exclusive() || limit <= start) goto failed;
	state = 2u;
	if (!vbt_btspi_wait_hbuf_ready(20u) || !vbt_board_exclusive() || now_us() >= limit) goto failed;
	state = 3u;
	if (venice_btspi_send_common(request, sizeof(request), false) != 0) goto failed;
	state = 4u;
	for (unsigned i = 0u; i < 160u && now_us() < limit; ++i) {
		if (!vbt_board_exclusive()) {
			state = 5u;
			goto failed;
		}
		int n = vbt_btspi_try_read_packet_opt(rx, sizeof(rx), true);
		if (n < 0) {
			state = 6u;
			goto failed;
		}
		if (n == 0) {
			if (now_us() < limit) vbt_delay_us(1000u);
			continue;
		}
		received = (unsigned)n;
		if (!vbt_board_exclusive() || now_us() >= limit) {
			state = 7u;
			goto failed;
		}
		/* last_clen is assigned by this same worker during the preceding
		 * mailbox read. The check excludes extra bytes beyond H4 length. */
		if (!vbt_board_reply(rx, received, venice_bt.last_clen, &code)) {
			state = 8u;
			goto failed;
		}
		hakios_say("VENICE-BTSPI-BID: ok=1 cc=1 len=11 id=0x%04x digits=%u\n",
		    (unsigned)code, code < 0x100u ? 2u : 4u);
		(void)hakios_usb_console_poll();
		return true;
	}
failed:
	hakios_say("VENICE-BTSPI-BID: ok=0 stage=%u len=%u\n", state, received);
	return false;
}
