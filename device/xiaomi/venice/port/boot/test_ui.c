// SPDX-License-Identifier: MIT
/* In-memory display and input fixtures, with no live input source. */
#include "menu_keys.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MS(v) ((uint64_t)(v) * VMC_MS)
#define WORDS (VMC_BYTES / sizeof(uint32_t))
#define GUARD UINT32_C(0xace19742)

static uint32_t a[WORDS+2], b[WORDS+2], c[WORDS+2], d[WORDS+2];
static struct vmc_session s;
static struct vmc_input input;

static struct vmc_sample sample(unsigned n, unsigned time, unsigned groups,
                                unsigned pon, unsigned gpio)
{
    return (struct vmc_sample){
        .epoch = s.epoch, .ns = MS(time), .ordinal = n, .pending = groups,
        .valid = groups, .pon_rt = (uint8_t)pon, .gpio_rt = (uint8_t)gpio
    };
}

static void begin(void)
{
    static unsigned generation;
    input = (struct vmc_input){0};
    assert(vmc_open(&s, ++generation, MS(0)));
    struct vmc_sample initial = sample(1, 0, VMC_BOTH, 0, 1);
    assert(vmc_keys(&s, &input, &initial));
}

static void group(unsigned ms, unsigned src, unsigned pon, unsigned gpio)
{
    struct vmc_sample e = sample(input.last_input+1, ms, src, pon, gpio);
    assert(vmc_keys(&s, &input, &e));
}

static enum vmc_action show(unsigned ms, enum vmc_page page)
{
    struct vmc_frame frame;
    assert(vmc_step(&s, MS(ms), false, &frame) == VMC_DRAW);
    assert(frame.page == page);
    return vmc_ack(&s, MS(ms+1), false, frame.epoch, frame.serial, true);
}

static void choosing(void)
{
    begin();
    assert(show(0, VMC_HYPEROS) == VMC_WAIT);
    group(80, VMC_PON, 0x40, 0);
    group(140, VMC_PON, 0, 0);
    assert(show(140, VMC_IOS) == VMC_WAIT);
}

static void keys(void)
{
    choosing();
    group(200, VMC_PON, 0x80, 0);
    group(260, VMC_PON, 0, 0);
    assert(show(260, VMC_REVIEW) == VMC_WAIT);
    group(400, VMC_PON, 0x80, 0);
    assert(show(400, VMC_RELEASE) == VMC_WAIT);
    group(500, VMC_PON, 0, 0);
    assert(show(500, VMC_FINAL_IOS) == VMC_IOS_CHOICE);

    struct vmc_frame frame;
    choosing();
    group(220, VMC_GPIO, 0xff, 0);
    group(300, VMC_GPIO, 0xff, 1);
    assert(vmc_step(&s, MS(300), false, &frame) == VMC_REQUEST_RETURN);
    assert(s.reason == VMC_CANCEL);

    for (unsigned i = 0; i < 8; i++) {
        begin();
        struct vmc_sample e = sample(2, 100, VMC_PON, 0x80, 0);
        switch (i) {
            case 0: e.ordinal = 0; break;
            case 1: e.ordinal = 3; break;
            case 2: e.merged = true; break;
            case 3: e.stopping = true; break;
            case 4: e.valid = VMC_GPIO; break;
            case 5: e.pon_rt = 0; break;
            case 6: e.pending = e.valid = VMC_GPIO; e.gpio_rt = 1; break;
            case 7: e.pending = e.valid = 0; break;
        }
        assert(!vmc_keys(&s, &input, &e));
        assert(vmc_step(&s, MS(100), false, &frame) == VMC_REQUEST_RETURN);
        assert(s.reason == VMC_INPUT_LOST);
    }
    begin();
    struct vmc_sample stale = sample(2, 140, VMC_GPIO, 0, 0);
    begin();
    assert(!vmc_keys(&s, &input, &stale));
    assert(show(0, VMC_HYPEROS) == VMC_WAIT);
    assert(input.last_input == 1);
    input = (struct vmc_input){0};
    assert(vmc_open(&s, s.epoch+1, 0));
    struct vmc_sample partial = sample(1, 0, VMC_PON, 0, 0);
    assert(!vmc_keys(&s, &input, &partial));
    assert(vmc_step(&s, 0, false, &frame) == VMC_REQUEST_RETURN);
    assert(s.reason == VMC_INPUT_LOST);
}

static void equal_frame(struct vmc_raster *cache, struct vmc_frame *f)
{
    struct vmc_raster fresh = {0};
    size_t size, full;
    assert(vmc_render(cache, f, a+1, VMC_BYTES, b+1, VMC_BYTES,
                      VMC_W, VMC_H, VMC_STRIDE, &size));
    assert(vmc_render(&fresh, f, c+1, VMC_BYTES, d+1, VMC_BYTES,
                      VMC_W, VMC_H, VMC_STRIDE, &full));
    assert(full == VMC_BYTES);
    if (f->serial == 1) assert(size == VMC_BYTES);
    else assert(size > 0 && size <= 1331072u);
    assert(memcmp(a, b, sizeof a) == 0 && memcmp(b, d, sizeof b) == 0);
    for (size_t i = 0; i < 4; ++i) {
        uint32_t *buf = ((uint32_t *[]){a, b, c, d})[i];
        assert(buf[0] == GUARD && buf[WORDS+1] == GUARD);
    }
    /* Check that the active selection is drawn on only one of the cards. */
    const uint32_t top = b[1 + 1186*VMC_W + 922];
    const uint32_t bottom = b[1 + 1482*VMC_W + 922];
    const uint32_t card = b[1 + 1186*VMC_W + 820];
    assert((top == card) == (f->page != VMC_HYPEROS));
    assert((bottom == card) == (f->page == VMC_HYPEROS));
    assert((top >> 24) == 255 && (bottom >> 24) == 255);
}

static void sweep(void)
{
    a[0] = b[0] = c[0] = d[0] = GUARD;
    a[WORDS+1] = b[WORDS+1] = c[WORDS+1] = d[WORDS+1] = GUARD;
    struct vmc_raster cache = {0};
    struct vmc_frame f = {.epoch = 7};
    for (int page = 0; page <= VMC_RELEASE; ++page) {
        f.page = (enum vmc_page)page;
        for (unsigned seconds = 8; seconds; --seconds) {
            f.seconds = seconds;
            ++f.serial;
            equal_frame(&cache, &f);
        }
    }
    f.page = VMC_FINAL_IOS;
    f.seconds = 0;
    ++f.serial;
    equal_frame(&cache, &f);
    assert(f.serial == 33);
    /* Renderer regression: a preview can revisit the iOS page after the
     * final state. The state machine itself latches a terminal choice. */
    f.page = VMC_IOS;
    f.seconds = 8;
    ++f.serial;
    equal_frame(&cache, &f);

    size_t n;
    ++f.serial;
    assert(vmc_render(&cache, &f, a+1, VMC_BYTES, b+1, VMC_BYTES,
                      VMC_W, VMC_H, VMC_STRIDE, &n) && n == 0);
    assert(!vmc_render(&cache, &f, a+1, VMC_BYTES, b+1, VMC_BYTES,
                       VMC_W, VMC_H, VMC_STRIDE, &n));
    ++f.serial;
    assert(!vmc_render(&cache, &f, c+1, VMC_BYTES, b+1, VMC_BYTES,
                       VMC_W, VMC_H, VMC_STRIDE, &n));
    assert(!vmc_render(&cache, &f, a+1, VMC_BYTES, b+1, VMC_BYTES,
                       VMC_W, VMC_H, VMC_STRIDE+4, &n));
    ++f.epoch;
    assert(!vmc_render(&cache, &f, a+1, VMC_BYTES, b+1, VMC_BYTES,
                       VMC_W, VMC_H, VMC_STRIDE, &n));
}

int main(void)
{
    keys();
    sweep();
    puts("Validated ordered input, rejected missing edges and matched all 33 raster states.");
    return 0;
}
