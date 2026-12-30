/* SPDX-License-Identifier: MIT
 * Pure-integer THP signal-processing pipeline for venice_touch_v33.
 * Zero floating-point / SIMD / libc dependencies (-mno-implicit-float safe).
 */
#ifndef VENICE_TOUCH_THP_V33_H
#define VENICE_TOUCH_THP_V33_H

#define THP_V33_MAX_LABELS      16u
#define THP_V33_MAX_CONTACTS    10u
#define THP_V33_MAX_REREADS     16u
#define THP_V33_BURST_CELLS     90u
#define THP_V33_PALM_AREA       40u
#define THP_V33_MIN_ENERGY      110
#define THP_V33_EDGE_ENERGY     130
#define THP_V33_FIRM_ENERGY     600
#define THP_V33_FIRM_AREA       4u

struct thp_v33_drop_stats {
	uint32_t row;
	uint32_t spk;
	uint32_t ene;
	uint32_t palm;
	uint32_t edge;
	uint32_t burst;
	uint32_t tear_fix;
};

struct thp_v33_blob {
	uint16_t area;
	uint8_t  min_r, max_r;
	uint8_t  min_c, max_c;
	uint8_t  peak_r, peak_c;
	int32_t  peak;
	int32_t  second_peak;
	int32_t  energy;
	int64_t  sum_w;
	int64_t  sum_r_q8;
	int64_t  sum_c_q8;
	int32_t  cent_r_q8;
	int32_t  cent_c_q8;
	bool     border;
	bool     firm;
};

struct thp_v33_euro_state {
	bool    init;
	int32_t x_q16;
	int32_t dx_q16;
};

/* Stock goodix_core_9926.ko:0x21d44 checksum_cmp:
 *   mode 0 = U8_LE 16-bit sum (frame header)
 *   mode 1 = U16_LE 32-bit sum (frame body) */
static inline bool
thp_v33_checksum_u8_ok(const uint8_t *buf, size_t len)
{
	if (!buf || len < 3u) return false;
	uint32_t sum = 0u;
	for (size_t i = 0u; i < len - 2u; i++) {
		sum += buf[i];
	}
	uint16_t want = (uint16_t)((uint16_t)buf[len - 2u] | ((uint16_t)buf[len - 1u] << 8));
	return (uint16_t)(sum & 0xffffu) == want;
}

static inline bool
thp_v33_checksum_u16_ok(const uint8_t *buf, size_t len)
{
	if (!buf || len < 6u || (len & 1u) != 0u) return false;
	uint32_t sum = 0u;
	for (size_t i = 0u; i < len - 4u; i += 2u) {
		sum += (uint32_t)buf[i] | ((uint32_t)buf[i + 1u] << 8);
	}
	uint32_t want = (uint32_t)buf[len - 4u] |
	                ((uint32_t)buf[len - 3u] << 8) |
	                ((uint32_t)buf[len - 2u] << 16) |
	                ((uint32_t)buf[len - 1u] << 24);
	return sum == want;
}

/* Exact brld_get_framedata (goodix_core_9926.ko:0xad40..0xad94) matrix offset:
 *   hdr_len = ic[0xc3], sub1 = ic[0xc5], sub2 = ic[0xc7]; mat_off = hdr_len + sub1 + sub2 + 8. */
static inline bool
thp_v33_parse_ic_mat_off(const uint8_t *ic, size_t ic_len, uint16_t *out_hdr, uint16_t *out_off)
{
	if (!ic || ic_len < 0xc9u) return false;
	uint32_t hdr = (uint32_t)ic[0xc3u];
	uint32_t sub1 = (uint32_t)ic[0xc5u];
	uint32_t sub2 = (uint32_t)ic[0xc7u];
	uint32_t off = hdr + sub1 + sub2 + 8u;
	if (hdr < 8u || hdr > 64u || off > 2048u) return false;
	if (out_hdr) *out_hdr = (uint16_t)hdr;
	if (out_off) *out_off = (uint16_t)off;
	return true;
}

/* Strict byte-tear bands (+/-224..270 and +/-480..520) that must NOT serve as
 * strong birth evidence without a non-tear neighbor (exact v32/R847 invariant). */
static inline bool
thp_v33_in_strict_tear_band(int32_t v)
{
	int32_t av = v < 0 ? -v : v;
	return (av >= 224 && av <= 270) || (av >= 480 && av <= 520);
}

/* Tear-band check covering +/-200..268 and +/-480..520 byte-boundary spikes. */
static inline bool
thp_v33_in_tear_band(int32_t v)
{
	int32_t av = v < 0 ? -v : v;
	return (av >= 200 && av <= 268) || (av >= 480 && av <= 520);
}

static inline int32_t
thp_v33_abs32(int32_t v)
{
	return v < 0 ? -v : v;
}

/* Pure-integer floor(sqrt(x)) (zero FP/SIMD/libc). */
static inline uint32_t
thp_v33_isqrt32(uint32_t x)
{
	uint32_t res = 0u;
	uint32_t bit = 1u << 30;
	while (bit > x) {
		bit >>= 2;
	}
	while (bit != 0u) {
		if (x >= res + bit) {
			x -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return res;
}

/* Super-linear w^1.5 pure-integer centroid weight (reduces 16x35 S-curve wave). */
static inline int64_t
thp_v33_cent_weight(int32_t w)
{
	if (w < 1) w = 1;
	return (int64_t)w * (int64_t)thp_v33_isqrt32((uint32_t)w);
}

static inline int32_t
thp_v33_isort_median(int32_t *arr, uint32_t n)
{
	if (n == 0u) return 0;
	for (uint32_t i = 1u; i < n; i++) {
		int32_t key = arr[i];
		uint32_t j = i;
		while (j > 0u && arr[j - 1u] > key) {
			arr[j] = arr[j - 1u];
			j--;
		}
		arr[j] = key;
	}
	return arr[n / 2u];
}

/* 3x3 neighbourhood median at (r, c) over int32 matrix (excluding center cell itself
 * so an edge/corner spike cannot bias its own median upward). */
static inline int32_t
thp_v33_med3x3(const int32_t *mat, uint32_t drv, uint32_t sen, uint32_t r, uint32_t c)
{
	int32_t tmp[8];
	uint32_t n = 0u;
	uint32_t r0 = r > 0u ? r - 1u : 0u;
	uint32_t r1 = (r + 1u < drv) ? r + 1u : drv - 1u;
	uint32_t c0 = c > 0u ? c - 1u : 0u;
	uint32_t c1 = (c + 1u < sen) ? c + 1u : sen - 1u;
	for (uint32_t rr = r0; rr <= r1; rr++) {
		for (uint32_t cc = c0; cc <= c1; cc++) {
			if (rr == r && cc == c) continue;
			tmp[n++] = mat[rr * sen + cc];
		}
	}
	return thp_v33_isort_median(tmp, n);
}

/* Pure-integer 2-pass conditional 3x3 spike clamp:
 *   1. Isolated impulses: |v| >= 140 && |v - med| >= 140 && same_sign_support == 0.
 *   2. Bipolar dipoles (r1017 top-edge (2,0) ghost touch): |v| >= 90 && |v - med| >= 90
 *      && same_sign_support == 0 && any 8-neighbor has opposite sign with |nb| >= 90.
 * Two-pass so clamping one half of a dipole never hides the opposite-sign evidence from
 * its partner. Zero smearing of real unipolar finger blobs. */
static inline uint32_t
thp_v33_spike_clamp(int32_t *mat, uint32_t drv, uint32_t sen)
{
	uint32_t clamped = 0u;
	if (!mat || drv == 0u || sen == 0u) return 0u;
	uint32_t cells = drv * sen;
	if (cells > 768u) return 0u;
	uint8_t mark[768];
	int32_t med_vals[768];
	for (uint32_t i = 0u; i < cells; i++) {
		mark[i] = 0u;
		med_vals[i] = 0;
	}
	for (uint32_t r = 0u; r < drv; r++) {
		for (uint32_t c = 0u; c < sen; c++) {
			uint32_t idx = r * sen + c;
			int32_t v = mat[idx];
			int32_t av = thp_v33_abs32(v);
			if (av < 90) continue;
			int32_t med = thp_v33_med3x3(mat, drv, sen, r, c);
			int32_t diff = thp_v33_abs32(v - med);
			if (diff < 90) continue;
			uint32_t r0 = r > 0u ? r - 1u : 0u;
			uint32_t r1 = (r + 1u < drv) ? r + 1u : drv - 1u;
			uint32_t c0 = c > 0u ? c - 1u : 0u;
			uint32_t c1 = (c + 1u < sen) ? c + 1u : sen - 1u;
			uint32_t support = 0u;
			bool has_opp_dipole = false;
			int32_t nb_min = av / 4;
			if (nb_min < 35) nb_min = 35;
			for (uint32_t rr = r0; rr <= r1; rr++) {
				for (uint32_t cc = c0; cc <= c1; cc++) {
					if (rr == r && cc == c) continue;
					int32_t nb = mat[rr * sen + cc];
					if ((v > 0 && nb >= nb_min) || (v < 0 && nb <= -nb_min)) {
						support++;
					} else if ((v > 0 && nb <= -90) || (v < 0 && nb >= 90)) {
						has_opp_dipole = true;
					}
				}
			}
			if (support == 0u && ((av >= 140 && diff >= 140) || has_opp_dipole)) {
				mark[idx] = 1u;
				med_vals[idx] = med;
			}
		}
	}
	for (uint32_t i = 0u; i < cells; i++) {
		if (mark[i]) {
			mat[i] = med_vals[i];
			clamped++;
		}
	}
	return clamped;
}

/* Trimmed row median: sort row, drop extreme quartiles if wide enough, average middle.
 * Returns 0 if |shift| <= 15 so clean DSP frames stay untouched. */
static inline int32_t
thp_v33_trimmed_row_shift(const int32_t *row, uint32_t sen, int32_t *scratch)
{
	if (sen == 0u) return 0;
	for (uint32_t c = 0u; c < sen; c++) {
		scratch[c] = row[c];
	}
	int32_t med = thp_v33_isort_median(scratch, sen);
	if (thp_v33_abs32(med) <= 15) return 0;
	if (sen >= 16u) {
		uint32_t trim = sen / 4u;
		int64_t sum = 0;
		uint32_t cnt = 0u;
		for (uint32_t c = trim; c < sen - trim; c++) {
			sum += scratch[c];
			cnt++;
		}
		if (cnt > 0u) med = (int32_t)(sum / (int64_t)cnt);
	}
	return thp_v33_abs32(med) > 15 ? med : 0;
}

/* Compute integer MAD noise floor clamped to [10, 45].
 * Uses every 2nd cell stride if large to stay cheap, skipping spike cells (> 120). */
static inline int32_t
thp_v33_compute_mad_nf(const int32_t *delta, uint32_t cells, int32_t *scratch)
{
	uint32_t n = 0u;
	uint32_t step = cells > 280u ? 2u : 1u;
	for (uint32_t i = 0u; i < cells && n < 560u; i += step) {
		int32_t ad = thp_v33_abs32(delta[i]);
		if (ad <= 120) {
			scratch[n++] = ad;
		}
	}
	if (n < 16u) return 12;
	int32_t mad = thp_v33_isort_median(scratch, n);
	/* 1.4826 ~= 1518 / 1024 */
	int32_t nf = (mad * 1518) >> 10;
	if (nf < 10) nf = 10;
	if (nf > 45) nf = 45;
	return nf;
}

static inline uint8_t
thp_v33_uf_find(uint8_t *parent, uint8_t x)
{
	while (parent[x] != x) {
		parent[x] = parent[parent[x]];
		x = parent[x];
	}
	return x;
}

/* Two-pass 8-connected CCL over cells with eff >= th_dn.
 * Populates gated blobs (up to max_blobs) and drop counters.
 * labels[] must hold drv * sen bytes.
 * When ck_ok is true (hardware frame checksum verified), localized interior
 * single-row fingertip taps (h==1 && w>=2 && w<4, high SNR, non-tear-band)
 * are preserved instead of unconditionally dropped as horizontal tears. */
static inline uint32_t
thp_v33_extract_blobs_ex(const int32_t *delta, uint32_t drv, uint32_t sen,
                         uint8_t pol, int32_t nf_mad, int32_t th_up, int32_t th_dn,
                         bool brand_new, bool ck_ok, uint8_t *labels,
                         struct thp_v33_blob *out_blobs, uint32_t max_blobs,
                         struct thp_v33_drop_stats *drops)
{
	uint32_t cells = drv * sen;
	if (!delta || !labels || !out_blobs || cells == 0u || max_blobs == 0u) return 0u;

	uint32_t active_cells = 0u;
	for (uint32_t i = 0u; i < cells; i++) {
		labels[i] = 0u;
		int32_t eff = (pol == 2u) ? -delta[i] : delta[i];
		if (eff >= th_dn) active_cells++;
	}
	if (active_cells > THP_V33_BURST_CELLS) {
		if (drops) drops->burst++;
		return 0u;
	}
	if (active_cells == 0u) return 0u;

	uint8_t parent[THP_V33_MAX_LABELS + 1u];
	for (uint32_t i = 0u; i <= THP_V33_MAX_LABELS; i++) parent[i] = (uint8_t)i;
	uint8_t next_lbl = 1u;

	/* Pass 1: 8-connected provisional labels */
	for (uint32_t r = 0u; r < drv; r++) {
		for (uint32_t c = 0u; c < sen; c++) {
			uint32_t idx = r * sen + c;
			int32_t eff = (pol == 2u) ? -delta[idx] : delta[idx];
			if (eff < th_dn) continue;
			uint8_t best = 0u;
			uint8_t nbs[4] = { 0u, 0u, 0u, 0u };
			uint32_t nn = 0u;
			if (r > 0u) {
				if (c > 0u && labels[(r - 1u) * sen + (c - 1u)]) nbs[nn++] = labels[(r - 1u) * sen + (c - 1u)];
				if (labels[(r - 1u) * sen + c]) nbs[nn++] = labels[(r - 1u) * sen + c];
				if (c + 1u < sen && labels[(r - 1u) * sen + (c + 1u)]) nbs[nn++] = labels[(r - 1u) * sen + (c + 1u)];
			}
			if (c > 0u && labels[r * sen + (c - 1u)]) nbs[nn++] = labels[r * sen + (c - 1u)];
			if (nn == 0u) {
				if (next_lbl <= THP_V33_MAX_LABELS) {
					labels[idx] = next_lbl++;
				} else {
					/* Saturated labels: keep closest existing or drop */
					labels[idx] = THP_V33_MAX_LABELS;
				}
			} else {
				best = thp_v33_uf_find(parent, nbs[0]);
				for (uint32_t k = 1u; k < nn; k++) {
					uint8_t rk = thp_v33_uf_find(parent, nbs[k]);
					if (rk < best) best = rk;
				}
				labels[idx] = best;
				for (uint32_t k = 0u; k < nn; k++) {
					uint8_t rk = thp_v33_uf_find(parent, nbs[k]);
					if (rk != best) parent[rk] = best;
				}
			}
		}
	}

	/* Pass 2: accumulate per-root blob stats + centroid */
	struct thp_v33_blob accum[THP_V33_MAX_LABELS + 1u];
	for (uint32_t i = 0u; i <= THP_V33_MAX_LABELS; i++) {
		accum[i].area = 0u;
		accum[i].min_r = 255u; accum[i].max_r = 0u;
		accum[i].min_c = 255u; accum[i].max_c = 0u;
		accum[i].peak_r = 0u; accum[i].peak_c = 0u;
		accum[i].peak = 0; accum[i].second_peak = 0;
		accum[i].energy = 0;
		accum[i].sum_w = 0; accum[i].sum_r_q8 = 0; accum[i].sum_c_q8 = 0;
		accum[i].cent_r_q8 = 0; accum[i].cent_c_q8 = 0;
		accum[i].border = false; accum[i].firm = false;
	}

	for (uint32_t r = 0u; r < drv; r++) {
		for (uint32_t c = 0u; c < sen; c++) {
			uint32_t idx = r * sen + c;
			uint8_t lbl = labels[idx];
			if (lbl == 0u) continue;
			uint8_t root = thp_v33_uf_find(parent, lbl);
			labels[idx] = root;
			int32_t eff = (pol == 2u) ? -delta[idx] : delta[idx];
			struct thp_v33_blob *b = &accum[root];
			b->area++;
			if ((uint8_t)r < b->min_r) b->min_r = (uint8_t)r;
			if ((uint8_t)r > b->max_r) b->max_r = (uint8_t)r;
			if ((uint8_t)c < b->min_c) b->min_c = (uint8_t)c;
			if ((uint8_t)c > b->max_c) b->max_c = (uint8_t)c;
			if (eff > b->peak) {
				b->second_peak = b->peak;
				b->peak = eff;
				b->peak_r = (uint8_t)r;
				b->peak_c = (uint8_t)c;
			} else if (eff > b->second_peak) {
				b->second_peak = eff;
			}
			b->energy += eff;
			int64_t w = thp_v33_cent_weight(eff - nf_mad);
			b->sum_w += w;
			b->sum_r_q8 += w * ((int64_t)r << 8);
			b->sum_c_q8 += w * ((int64_t)c << 8);
		}
	}

	/* Fold in sub-threshold pedestal-removed fringe neighbors (|dr|<=1,|dc|<=1)
	 * ONLY for centroid & second_peak/energy precision of valid multi-cell blobs. */
	for (uint32_t i = 1u; i < next_lbl; i++) {
		if (accum[i].area == 0u) continue;
		struct thp_v33_blob *b = &accum[i];
		uint32_t r0 = b->min_r > 0u ? (uint32_t)b->min_r - 1u : 0u;
		uint32_t r1 = (uint32_t)b->max_r + 1u < drv ? (uint32_t)b->max_r + 1u : drv - 1u;
		uint32_t c0 = b->min_c > 0u ? (uint32_t)b->min_c - 1u : 0u;
		uint32_t c1 = (uint32_t)b->max_c + 1u < sen ? (uint32_t)b->max_c + 1u : sen - 1u;
		int32_t sub_nb = 0;
		for (uint32_t r = r0; r <= r1; r++) {
			for (uint32_t c = c0; c <= c1; c++) {
				uint32_t idx = r * sen + c;
				if (labels[idx] != 0u) continue;
				int32_t eff = (pol == 2u) ? -delta[idx] : delta[idx];
				if (eff <= nf_mad) continue;
				/* Check 8-adjacent to this root */
				bool adj = false;
				uint32_t rr0 = r > 0u ? r - 1u : 0u;
				uint32_t rr1 = (r + 1u < drv) ? r + 1u : drv - 1u;
				uint32_t cc0 = c > 0u ? c - 1u : 0u;
				uint32_t cc1 = (c + 1u < sen) ? c + 1u : sen - 1u;
				for (uint32_t rr = rr0; rr <= rr1 && !adj; rr++) {
					for (uint32_t cc = cc0; cc <= cc1; cc++) {
						if (labels[rr * sen + cc] == i) { adj = true; break; }
					}
				}
				if (!adj) continue;
				if (eff > sub_nb) sub_nb = eff;
				/* Fold Gaussian fringe (> nf_mad) into centroid & total energy;
				 * only strong fringe (>= max(24, th_dn/2)) expands second_peak/bbox/area. */
				int32_t w_lin = eff - nf_mad;
				if (w_lin > 0) {
					int64_t w = thp_v33_cent_weight(w_lin);
					b->sum_w += w;
					b->sum_r_q8 += w * ((int64_t)r << 8);
					b->sum_c_q8 += w * ((int64_t)c << 8);
				}
				b->energy += eff;
				int32_t strong_fringe = th_dn / 2;
				if (strong_fringe < 18) strong_fringe = 18;
				if (eff >= strong_fringe) {
					if (eff > b->second_peak) b->second_peak = eff;
					if ((uint8_t)r < b->min_r) b->min_r = (uint8_t)r;
					if ((uint8_t)r > b->max_r) b->max_r = (uint8_t)r;
					if ((uint8_t)c < b->min_c) b->min_c = (uint8_t)c;
					if ((uint8_t)c > b->max_c) b->max_c = (uint8_t)c;
					b->area++;
				}
			}
		}
		(void)sub_nb;
	}

	/* Physical contact gating & descending-peak output */
	uint32_t out_n = 0u;
	int32_t spk_req = th_dn / 2;
	if (spk_req < 18) spk_req = 18;

	for (uint32_t i = 1u; i < next_lbl; i++) {
		if (accum[i].area == 0u) continue;
		struct thp_v33_blob *b = &accum[i];
		uint32_t h = (uint32_t)(b->max_r - b->min_r) + 1u;
		uint32_t w = (uint32_t)(b->max_c - b->min_c) + 1u;
		bool on_edge = (b->min_r == 0u || b->max_r == drv - 1u ||
		                b->min_c == 0u || b->max_c == sen - 1u);

		/* Birth threshold requires peak >= th_up (sustain uses th_dn). */
		if (brand_new && b->peak < th_up) {
			if (drops) drops->ene++;
			continue;
		}
		/* Palm guard: area >= 40 or large flat >= 6x6 box */
		if (b->area >= THP_V33_PALM_AREA || (h >= 6u && w >= 6u)) {
			if (drops) drops->palm++;
			continue;
		}
		/* Single-row / horizontal-tear guard:
		 * - Border/home-bar edge: allow 2-cell+ edge contacts unless wide 1-row tear (h==1 && w>=4).
		 * - Interior: when hardware checksum ck_ok==1 and outside strict byte-tear bands,
		 *   allow localized high-SNR fingertip taps (h==1 && w>=2 && w<4), still rejecting
		 *   wide tear bars (h==1 && w>=4) and single-cell spikes (w==1). */
		int32_t sr_second_req = (th_dn * 3) / 4;
		if (sr_second_req < 36) sr_second_req = 36;
		bool single_row_tip = (ck_ok && !on_edge && h == 1u && w >= 2u && w < 4u &&
		                       b->area >= 2u &&
		                       !thp_v33_in_strict_tear_band(b->peak) &&
		                       !thp_v33_in_strict_tear_band(b->second_peak) &&
		                       b->peak >= (th_up * 5) / 4 &&
		                       b->second_peak >= sr_second_req &&
		                       b->energy >= 130);
		if (on_edge) {
			if (b->area < 2u || (w < 2u && h < 2u) || (h == 1u && w >= 4u)) {
				if (drops) drops->row++;
				continue;
			}
		} else if ((h < 2u && !single_row_tip) || (w >= 4u && h == 1u)) {
			if (drops) drops->row++;
			continue;
		}
		/* Single-cell spike guard: second_peak >= max(18, th_dn/2) */
		if (b->second_peak < spk_req) {
			if (drops) drops->spk++;
			continue;
		}
		/* Energy/area gate (birth requires >= 110; already-active sustain uses >= 75 hysteresis) */
		int32_t min_ene = brand_new ? THP_V33_MIN_ENERGY : 75;
		uint32_t min_area = (on_edge || single_row_tip) ? 2u : 3u;
		if (b->area < min_area || b->energy < min_ene) {
			if (drops) drops->ene++;
			continue;
		}
		if (b->sum_w <= 0) continue;
		b->cent_r_q8 = (int32_t)(b->sum_r_q8 / b->sum_w);
		b->cent_c_q8 = (int32_t)(b->sum_c_q8 / b->sum_w);
		int32_t max_rq8 = (int32_t)((drv - 1u) << 8);
		int32_t max_cq8 = (int32_t)((sen - 1u) << 8);
		b->border = (b->cent_r_q8 <= 128 || b->cent_r_q8 >= max_rq8 - 128 ||
		             b->cent_c_q8 <= 128 || b->cent_c_q8 >= max_cq8 - 128);
		if (b->border && (b->area < 2u || (!on_edge && h < 2u) || b->energy < THP_V33_EDGE_ENERGY)) {
			if (drops) drops->edge++;
			continue;
		}
		/* v34/R850 anti-phantom gate: on a brand-new contact, a peak inside the
		 * +/-224..270 or +/-480..520 byte-tear band requires at least one NON-tear
		 * 3x3 neighbor >= max(28, th_dn*3/5). Blocks R850 f=52/f=399 tear bursts. */
		if (brand_new && thp_v33_in_strict_tear_band(b->peak)) {
			int32_t nb_req = (th_dn * 3) / 5;
			if (nb_req < 28) nb_req = 28;
			bool has_nontear_nb = false;
			uint32_t nr0 = b->peak_r > 0u ? (uint32_t)b->peak_r - 1u : 0u;
			uint32_t nr1 = (uint32_t)b->peak_r + 1u < drv ? (uint32_t)b->peak_r + 1u : drv - 1u;
			uint32_t nc0 = b->peak_c > 0u ? (uint32_t)b->peak_c - 1u : 0u;
			uint32_t nc1 = (uint32_t)b->peak_c + 1u < sen ? (uint32_t)b->peak_c + 1u : sen - 1u;
			for (uint32_t rr = nr0; rr <= nr1 && !has_nontear_nb; rr++) {
				for (uint32_t cc = nc0; cc <= nc1; cc++) {
					if (rr == (uint32_t)b->peak_r && cc == (uint32_t)b->peak_c) continue;
					int32_t eff = (pol == 2u) ? -delta[rr * sen + cc] : delta[rr * sen + cc];
					if (eff >= nb_req && !thp_v33_in_strict_tear_band(eff)) {
						has_nontear_nb = true;
						break;
					}
				}
			}
			if (!has_nontear_nb) {
				if (drops) drops->spk++;
				continue;
			}
		}
		b->firm = (!b->border && b->energy >= THP_V33_FIRM_ENERGY &&
		           b->area >= THP_V33_FIRM_AREA && h >= 2u);
		if (out_n < max_blobs) {
			/* Insertion-sort descending by peak */
			uint32_t pos = out_n++;
			while (pos > 0u && out_blobs[pos - 1u].peak < b->peak) {
				out_blobs[pos] = out_blobs[pos - 1u];
				pos--;
			}
			out_blobs[pos] = *b;
		}
	}
	/* Merge weaker thumb shoulders within ~3.16 cells (dr^2 + dc^2 <= 10) into
	 * a stronger primary contact, preserving close equal-strength two-finger pinches. */
	uint32_t keep_n = 0u;
	for (uint32_t i = 0u; i < out_n; i++) {
		bool merged = false;
		for (uint32_t k = 0u; k < keep_n; k++) {
			int32_t dr = (int32_t)out_blobs[i].peak_r - (int32_t)out_blobs[k].peak_r;
			int32_t dc = (int32_t)out_blobs[i].peak_c - (int32_t)out_blobs[k].peak_c;
			if ((dr * dr + dc * dc) <= 10 &&
			    out_blobs[i].peak * 4 < out_blobs[k].peak * 3) {
				merged = true;
				break;
			}
		}
		if (!merged) {
			out_blobs[keep_n++] = out_blobs[i];
		}
	}
	return keep_n;
}

static inline uint32_t
thp_v33_extract_blobs(const int32_t *delta, uint32_t drv, uint32_t sen,
                      uint8_t pol, int32_t nf_mad, int32_t th_up, int32_t th_dn,
                      bool brand_new, uint8_t *labels,
                      struct thp_v33_blob *out_blobs, uint32_t max_blobs,
                      struct thp_v33_drop_stats *drops)
{
	return thp_v33_extract_blobs_ex(delta, drv, sen, pol, nf_mad, th_up, th_dn,
	                                brand_new, false, labels, out_blobs, max_blobs, drops);
}

/* Integer Q16 1-Euro filter (Casiez et al. 2012), tuned in v55 for crisp 120 Hz drag:
 *   min_cutoff = 4.0 Hz (tau ~= 39.8 ms), beta = 0.06 (px-equiv), d_cutoff = 1.0 Hz.
 *   alpha(dt_us, tau_us) = (dt_us << 16) / (dt_us + tau_us)
 */
static inline int32_t
thp_v33_one_euro_step(struct thp_v33_euro_state *st, int32_t raw_norm, uint64_t dt_us)
{
	if (!st) return raw_norm;
	if (!st->init || dt_us == 0u || dt_us > 250000u) {
		st->init = true;
		st->x_q16 = raw_norm;
		st->dx_q16 = 0;
		return raw_norm;
	}
	/* Derivative in norm-units per second */
	int64_t dx_s = ((int64_t)(raw_norm - st->x_q16) * 1000000LL) / (int64_t)dt_us;
	if (dx_s > 2000000LL) dx_s = 2000000LL;
	if (dx_s < -2000000LL) dx_s = -2000000LL;
	/* d_cutoff = 1.0 Hz -> tau_d = 159155 us */
	int64_t ad = ((int64_t)dt_us << 16) / ((int64_t)dt_us + 159155LL);
	int64_t dx_hat = st->dx_q16 + ((ad * (dx_s - st->dx_q16)) >> 16);
	st->dx_q16 = (int32_t)dx_hat;

	/* Convert |dx_hat| from [0..65535] normalized to ~1600 px equivalent, then beta=0.06 */
	int64_t abs_dx = dx_hat < 0 ? -dx_hat : dx_hat;
	int64_t abs_px_s = (abs_dx * 1600LL) / 65535LL;
	int64_t cutoff_mhz = 4000LL + (abs_px_s * 60LL);
	if (cutoff_mhz > 90000LL) cutoff_mhz = 90000LL;
	/* tau_us = 1e9 / (2 * pi * cutoff_mhz) ~= 159154943 / cutoff_mhz */
	int64_t tau_us = 159154943LL / cutoff_mhz;
	if (tau_us < 1000LL) tau_us = 1000LL;
	int64_t ax = ((int64_t)dt_us << 16) / ((int64_t)dt_us + tau_us);
	int64_t x_hat = st->x_q16 + ((ax * ((int64_t)raw_norm - st->x_q16)) >> 16);
	if (x_hat < 0) x_hat = 0;
	if (x_hat > 65535) x_hat = 65535;
	st->x_q16 = (int32_t)x_hat;
	return st->x_q16;
}

#endif /* VENICE_TOUCH_THP_V33_H */
