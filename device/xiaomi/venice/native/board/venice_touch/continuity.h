/* SPDX-License-Identifier: APSL-2.0 */
/* Keep one rapidly moving finger in its slot. Coordinates are already
 * normalized. Only admit a modest overrun of the normal match radius, in
 * the previous direction, close to a one-sample linear prediction. */
static bool
vt_swipe_continues(int32_t vx, int32_t vy, int32_t dx, int32_t dy, uint64_t gap)
{
	if (gap == 0u || gap > 65000u) return false;
	uint32_t speed = (uint32_t)(vx < 0 ? -vx : vx) + (uint32_t)(vy < 0 ? -vy : vy);
	uint32_t dist = (uint32_t)(dx < 0 ? -dx : dx) + (uint32_t)(dy < 0 ? -dy : dy);
	if (speed < 6000u || dist <= GT9926_THP_MATCH_RADIUS || dist > 24576u) return false;
	if ((int64_t)vx * dx + (int64_t)vy * dy <= 0) return false;
	int32_t ex = dx - vx, ey = dy - vy;
	return (ex < 0 ? -ex : ex) + (ey < 0 ? -ey : ey) <= 12000;
}
