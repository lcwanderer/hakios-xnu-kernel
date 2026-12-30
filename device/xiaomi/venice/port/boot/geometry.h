// SPDX-License-Identifier: MIT
/* Original integer primitives for the menu. All pixels live in caller memory.
 * The letter paths below were drawn for this renderer on a six by eight grid. */
#ifndef VENICE_MENU_GEOMETRY_H
#define VENICE_MENU_GEOMETRY_H
#include "menu.h"

enum { HM_WIDTH = VMC_W, HM_HEIGHT = VMC_H, LEFT = 60, RIGHT = 1060 };
enum {
    DARK = 0x0a121d, EDGE = 0x405466, CARD = 0x152535, SUB = 0xb4c6d2,
    TEXT = 0xf0f6fa, MINT = 0x66e2c0, TEAL = 0x043e3c, BLUE = 0x98bfff
};
typedef struct { uint32_t *pixels; } screen;

static void point(const screen *s, int x, int y, uint32_t color)
{
    if ((unsigned)x < VMC_W && (unsigned)y < VMC_H)
        s->pixels[(unsigned)y * VMC_W + (unsigned)x] = UINT32_C(0xff000000) | color;
}

static void dot(const screen *s, int cx, int cy, int radius, uint32_t color)
{
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx)
            if (dx * dx + dy * dy <= radius * radius)
                point(s, cx + dx, cy + dy, color);
}

static void line(const screen *s, int x, int y, int x1, int y1,
                 int radius, uint32_t color)
{
    const int sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1;
    const int dx = (x1 - x) * sx, dy = (y - y1) * sy;
    int err = dx + dy;
    for (;;) {
        dot(s, x, y, radius, color);
        if (x == x1 && y == y1) break;
        int twice = 2 * err;
        if (twice >= dy) { err += dy; x += sx; }
        if (twice <= dx) { err += dx; y += sy; }
    }
}

static void rect(const screen *s, int x, int y, int w, int h, int radius,
                 uint32_t color)
{
    if (w <= 0 || h <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    for (int row = 0; row < h; ++row) {
        int v = row < h / 2 ? row : h - 1 - row;
        int dy = v < radius ? radius - v : 0;
        for (int col = 0; col < w; ++col) {
            int u = col < w / 2 ? col : w - 1 - col;
            int dx = u < radius ? radius - u : 0;
            if (dx * dx + dy * dy <= radius * radius)
                point(s, x + col, y + row, color);
        }
    }
}

/* A pair of digits is a point on the grid. A space lifts the pen. */
static const char *path_for(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    switch (c) {
        case 'A': return "0820304068 1555";
        case 'B': return "08005061635404 5465675808";
        case 'C': return "6150200206285867";
        case 'D': return "08004062664808";
        case 'E': return "60000868 0454";
        case 'F': return "080060 0454";
        case 'G': return "61502002062858676434";
        case 'H': return "0008 6068 0464";
        case 'I': return "1050 3038 1858";
        case 'J': return "106066482806";
        case 'K': return "0008 0660 2468";
        case 'L': return "000868";
        case 'M': return "0800346068";
        case 'N': return "08006860";
        case 'O': return "204062664828060220";
        case 'P': return "08005061635404";
        case 'Q': return "204062664828060220 4568";
        case 'R': return "08005061635404 3468";
        case 'S': return "615010010314546567581807";
        case 'T': return "0060 3038";
        case 'U': return "000628486660";
        case 'V': return "003860";
        case 'W': return "0018345860";
        case 'X': return "0068 0860";
        case 'Y': return "003460 3438";
        case 'Z': return "00600868";
        case '0': return "204062664828060220 1662";
        case '1': return "123038 1050 1858";
        case '2': return "0210506163070868";
        case '3': return "0060345465675808";
        case '4': return "58500565";
        case '5': return "6000045465675808";
        case '6': return "5040110307284866655404";
        case '7': return "006028";
        case '8': return "105061635414030110 1405071858676554";
        case '9': return "146463615010010314 64663818";
        case '.': return "38";
        default: return "";
    }
}

static void text(const screen *s, int x, int cy, const char *label,
                 int height, int max_width, int align, uint32_t color)
{
    int count = 0;
    while (label[count]) ++count;
    if (!count) return;
    int step = (height * 9 + 5) / 10;
    if (step * count > max_width) {
        step = max_width / count;
        height = step * 10 / 9;
    }
    if (align == 2) x -= step * count;
    if (align == 1) x -= step * count / 2;
    int radius = (height + 10) / 18;
    for (int i = 0; i < count; ++i, x += step) {
        const char *path = label[i] == 'i' && label[i+1] == 'O' && label[i+2] == 'S'
                         ? "30 3338" : path_for(label[i]);
        int previous = 0, ax = 0, ay = 0;
        while (*path) {
            if (*path == ' ') { previous = 0; ++path; continue; }
            int px = x + step / 2 + ((path[0] - '0' - 3) * step) / 9;
            int py = cy + ((path[1] - '0' - 4) * height) / 8;
            if (previous) line(s, ax, ay, px, py, radius, color);
            else dot(s, px, py, radius, color);
            ax = px; ay = py;
            previous = 1;
            path += 2;
        }
    }
}

static void symbol(const screen *s, int index, int x, int y)
{
    uint32_t color = index ? BLUE : MINT;
    rect(s, x - 59, y - 59, 118, 118, 30, color);
    if (index) {
        /* Two offset window panes. */
        rect(s, x - 29, y - 30, 46, 46, 8, DARK);
        rect(s, x - 18, y - 19, 49, 50, 8, BLUE);
        rect(s, x - 11, y - 12, 42, 43, 7, DARK);
    } else {
        /* A small three-bar horizon. */
        for (int i = 0; i < 3; ++i)
            rect(s, x - 32, y - 26 + 21 * i, 64 - 11 * i, 11, 5, DARK);
    }
}

static void banner(const screen *s)
{
    for (size_t i = 0; i < VMC_W * VMC_H; ++i)
        s->pixels[i] = UINT32_C(0xff000000) | DARK;

    /* An abstract two-branch diagram. No platform emblems or external assets. */
    dot(s, 560, 416, 234, CARD);
    dot(s, 560, 416, 230, DARK);
    dot(s, 560, 416, 191, CARD);
    line(s, 560, 530, 560, 445, 13, TEXT);
    line(s, 560, 445, 469, 354, 13, MINT);
    line(s, 560, 445, 651, 354, 13, BLUE);
    dot(s, 469, 354, 31, MINT);
    dot(s, 651, 354, 31, BLUE);
    dot(s, 560, 530, 19, TEXT);
    text(s, 560, 713, "HakiOS", 36, 380, 1, MINT);
}
#endif
