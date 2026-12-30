// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Account for the first occurrence of each physical group in the current
 * response. Only small FDT ordinals survive. No regulator data is retained. */
static bool
venice_fig_order(const uint8_t row[VFC_LABELS], char label_order[VFC_LABELS+1u],
    char groups[VFC_RAILS+1u])
{
	uint32_t seen = 0, rail_mask = 0;
	unsigned used = 0;
	for (unsigned j=0; j<VFC_LABELS; j++) {
		unsigned k = row[j];
		if (k >= VFC_LABELS || (seen & (1u<<k))) return false;
		seen |= 1u<<k;
		label_order[j] = (char)('0'+k);
		int r = venice_fig_cpr_rail_index(k);
		if (r < 0 || r >= VFC_RAILS) return false;
		if (!(rail_mask & (1u<<r))) {
			rail_mask |= 1u<<r;
			groups[used++] = (char)('0'+r);
		}
	}
	label_order[VFC_LABELS]=groups[used]=0;
	return used==VFC_RAILS && seen==((1u<<VFC_LABELS)-1u);
}
