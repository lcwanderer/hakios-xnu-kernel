/* SPDX-License-Identifier: MIT
 * GT9926N differential matrix only. No change to QUP, SPI or interrupt state.
 * Transmission costs include the 8-byte read header but exclude the separate
 * frame handshake and any independent weak-peak confirmation reads. */
enum vt_scan_kind { VT_FULL, VT_ROI, VT_SPARSE };

static int32_t
vt_eff_sample(const uint8_t *data, uint32_t row, uint32_t col)
{
	int32_t v = (int16_t)gt9926_rd_le16(data + 2u * (row * 35u + col));
	return g_vt.thp_pol_override == 2u ? -v : v;
}

static int
vt_read_span(uint32_t addr, uint32_t row, uint32_t lo, uint32_t hi)
{
	if (row >= 16u || hi >= 35u || lo > hi) return VENICE_TOUCH_ERR_INVAL;
	uint32_t off = 2u * (row * 35u + lo);
	uint32_t len = (hi - lo + 1u) * 2u;
	if (addr > UINT32_MAX - (off + len - 1u)) return VENICE_TOUCH_ERR_INVAL;
	g_vt.scan_bytes += GT9926_SPI_READ_HDR_LEN + len;
	return vt_gt9926_read_bulk_mode(&g_vt.cfg, addr + off, g_vt.thp_frame_buf + off,
	                                len, g_vt.thp_bb_mode);
}

/* The tracker requires a peak AND a cell >= threshold/3 in an adjacent
 * drive line, at most one column apart. Consequently either the peak or a
 * supporting neighbour is on our sampled parity. Cover two columns in each
 * direction on both adjacent rows to recover the entire 3x3 centroid even
 * when the first hit is a diagonal neighbour. Never reuse an older row. */
static int
vt_sparse_scan(uint32_t addr, int32_t threshold)
{
	uint8_t *buf = g_vt.thp_frame_buf;
	vt_zero(buf, 16u * 35u * 2u);
	uint32_t parity = g_vt.scan_parity;
	g_vt.scan_parity ^= 1u;
	uint16_t rmask = 0u;
	uint32_t lo[16], hi[16];
	for (uint32_t r = 0u; r < 16u; r++) {
		lo[r] = 35u;
		hi[r] = 0u;
	}
	for (uint32_t r = parity; r < 16u; r += 2u) {
		rmask |= (uint16_t)(1u << r);
		int err = vt_read_span(addr, r, 0u, 34u);
		if (err != VENICE_TOUCH_OK) return err;
		for (uint32_t c = 0u; c < 35u; c++) {
			if (vt_eff_sample(buf, r, c) < threshold / 3) continue;
			uint32_t first = c < 2u ? 0u : c - 2u;
			uint32_t last = c > 32u ? 34u : c + 2u;
			for (int32_t k = (int32_t)r - 1; k <= (int32_t)r + 1; k += 2) {
				if (k < 0 || k >= 16) continue;
				if (lo[k] > first) lo[k] = first;
				if (hi[k] < last) hi[k] = last;
			}
		}
	}
	for (uint32_t r = parity ^ 1u; r < 16u; r += 2u) {
		if (lo[r] > hi[r]) continue;
		rmask |= (uint16_t)(1u << r);
		int err = vt_read_span(addr, r, lo[r], hi[r]);
		if (err != VENICE_TOUCH_OK) return err;
	}
	g_vt.v39_scan_row_mask = rmask;
	return VENICE_TOUCH_OK;
}

/* R642's first swipe moved at most four sensor columns in one frame.
 * Read a five-row by fifteen-column box around (center_r, center_c). On a
 * clipped or missing peak, re-acquire over the entire screen immediately. */
static int
vt_track_box_at(uint32_t addr, uint32_t center_r, uint32_t center_c,
                int32_t threshold, bool *valid, bool *clipped)
{
	uint32_t r0 = center_r > 2u ? center_r - 2u : 0u;
	uint32_t c0 = center_c > 7u ? center_c - 7u : 0u;
	if (r0 > 11u) r0 = 11u;
	if (c0 > 20u) c0 = 20u;
	uint32_t r1 = r0 + 4u, c1 = c0 + 14u;
	uint8_t *buf = g_vt.thp_frame_buf;
	vt_zero(buf, 16u * 35u * 2u);
	uint16_t rmask = 0u;
	*valid = false;
	*clipped = false;
	for (uint32_t r = r0; r <= r1; r++) {
		rmask |= (uint16_t)(1u << r);
		int err = vt_read_span(addr, r, c0, c1);
		if (err != VENICE_TOUCH_OK) return err;
	}
	g_vt.v39_scan_row_mask = rmask;
	int32_t best = threshold - 1;
	for (uint32_t r = r0; r <= r1; r++) {
		for (uint32_t c = c0; c <= c1; c++) {
			int32_t v = vt_eff_sample(buf, r, c);
			if (v <= best) continue;
			bool neighbour = false;
			for (int32_t rr = (int32_t)r - 1; rr <= (int32_t)r + 1; rr += 2) {
				if (rr < (int32_t)r0 || rr > (int32_t)r1) continue;
				for (int32_t cc = (int32_t)c - 1; cc <= (int32_t)c + 1; cc++) {
					if (cc < (int32_t)c0 || cc > (int32_t)c1) continue;
					if (vt_eff_sample(buf, (uint32_t)rr, (uint32_t)cc) >= threshold / 3)
						neighbour = true;
				}
			}
			if (!neighbour && (r == 0u || r == 15u)) {
				if (c > c0 && vt_eff_sample(buf, r, c - 1u) >= threshold / 3)
					neighbour = true;
				if (c < c1 && vt_eff_sample(buf, r, c + 1u) >= threshold / 3)
					neighbour = true;
			}
			if (!neighbour) continue;
			best = v;
			bool on_inner_edge = ((r == r0 && r0 != 0u) || (r == r1 && r1 != 15u) ||
			                      (c == c0 && c0 != 0u) || (c == c1 && c1 != 34u));
			*valid = !on_inner_edge;
			*clipped = on_inner_edge;
		}
	}
	return VENICE_TOUCH_OK;
}

static int
vt_scan_matrix(uint32_t addr, uint32_t drv, uint32_t sen, enum vt_scan_kind *kind)
{
	uint32_t bytes = 2u * drv * sen;
	*kind = VT_FULL;
	g_vt.scan_bytes = 0u;
	g_vt.v39_scan_row_mask = 0xffffu;
	/* Only use the measured row layout and calibrated fast transfer mode.
	 * v55: When GPI DMA (or venice_touch_full_scan) is active, always perform
	 * clean full 16x35 frame reads to eliminate ROI<->SPARSE 20 Hz switching. */
	if (g_vt.gpi_dma_active || g_vt.v55_full_scan || g_vt.no_sparse || g_vt.v21_no_roi ||
	    drv != 16u || sen != 35u || g_vt.thp_layout != 0u ||
	    !g_vt.info.use_bitbang || g_vt.thp_bb_mode != 0u) {
		bool part = false;
		if (g_vt.gpi_dma_active || g_vt.v55_full_scan) {
			g_vt.v21_run = 0u;
		}
		int err = vt_read_differential(addr, drv, sen, &part);
		*kind = part ? VT_ROI : VT_FULL;
		g_vt.scan_bytes = (part ? 490u : bytes) + GT9926_SPI_READ_HDR_LEN;
		return err;
	}
	if (addr > UINT32_MAX - (bytes - 1u)) return VENICE_TOUCH_ERR_INVAL;
	uint32_t active = g_vt.stats.active_mask;
	int32_t th = g_vt.thp_thresh_override ? g_vt.thp_thresh_override : 55; /* v38/v39: match th_up=55 -> th/3=18 */
	if (th < 40) th = 40;
	if (th > 2000) th = 2000;
	if (active) th = th * 6 / 10;
	/* v39: Fast ~6 ms pending-confirmation ROI (atomic < 8.3 ms active frame period). */
	if (active == 0u && !g_vt.v22_hold && g_vt.v32_pending_n == 1u && g_vt.v32_pending[0].valid) {
		bool valid = false;
		bool clipped = false;
		int err = vt_track_box_at(addr, g_vt.v32_pending[0].br, g_vt.v32_pending[0].bc,
		                          th, &valid, &clipped);
		if (err != VENICE_TOUCH_OK) return err;
		if (!clipped) {
			g_vt.v21_run = 0u;
			*kind = VT_ROI;
			return VENICE_TOUCH_OK;
		}
		g_vt.v21_expand++;
		g_vt.v21_run = 0u;
		*kind = VT_SPARSE;
		return vt_sparse_scan(addr, th);
	}
	if (g_vt.v22_hold || g_vt.v32_pending_n > 1u || (active & (active - 1u)) ||
	    (active == 0u && g_vt.v32_pending_n == 0u && (g_vt.thp_frames_ok % 64u) == 0u)) {
		g_vt.v21_run = 0u;
		g_vt.v39_scan_row_mask = 0xffffu;
		g_vt.scan_bytes = bytes + GT9926_SPI_READ_HDR_LEN;
		return vt_gt9926_read_bulk_mode(&g_vt.cfg, addr, g_vt.thp_frame_buf, bytes, 0u);
	}
	if (active && g_vt.v21_track && g_vt.v21_run < 5u) {
		bool valid = false;
		bool clipped = false;
		int err = vt_track_box_at(addr, g_vt.v21_row, g_vt.v22_col, th, &valid, &clipped);
		if (err != VENICE_TOUCH_OK) return err;
		if (valid) {
			g_vt.v21_run++;
			*kind = VT_ROI;
			return VENICE_TOUCH_OK;
		}
		g_vt.v21_expand++;
	}
	g_vt.v21_run = 0u;
	*kind = VT_SPARSE;
	return vt_sparse_scan(addr, th);
}
