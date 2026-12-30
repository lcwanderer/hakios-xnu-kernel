// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_MENU_CORE_V1_H
#define VENICE_MENU_CORE_V1_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* All times are monotonic nanoseconds. No boot, reset, bus or display I/O here. */
#define VMC_MS UINT64_C(1000000)
#define VMC_CAP 64u
#define VMC_W 1120u
#define VMC_H 2436u
#define VMC_STRIDE (VMC_W * 4u)
#define VMC_BYTES (VMC_H * VMC_STRIDE)

enum vmc_source { VMC_PON=1, VMC_GPIO=2, VMC_BOTH=3 };
enum vmc_key { VMC_POWER=1, VMC_UP=2, VMC_DOWN=4 };
enum vmc_page { VMC_HYPEROS, VMC_IOS, VMC_REVIEW, VMC_RELEASE, VMC_FINAL_IOS };
enum vmc_action { VMC_WAIT, VMC_DRAW, VMC_REQUEST_RETURN, VMC_IOS_CHOICE };
enum vmc_reason {
    VMC_NONE, VMC_DEFAULT, VMC_CANCEL, VMC_TIMEOUT, VMC_HARD_STOP, VMC_EXTERNAL_STOP,
    VMC_BAD_INPUT, VMC_INPUT_LOST, VMC_OVERFLOW, VMC_CLOCK, VMC_BAD_DISPLAY,
    VMC_FRAME_TIMEOUT, VMC_CHORD, VMC_NO_SAMPLE, VMC_CONFIRMED
};
struct vmc_event { uint64_t at; unsigned keys; };
struct vmc_frame { uint64_t epoch; uint32_t serial; enum vmc_page page; unsigned seconds; };
struct vmc_queue {
    struct vmc_event events[VMC_CAP];
    uint32_t head,tail,lost;       /* accessed with acquire/release atomics */
    uint64_t last;
    unsigned levels;
    bool primed;
};
struct vmc_session {
    struct vmc_queue queue;
    uint64_t epoch,origin,now,idle_from,submitted,visible_at,pressed_at,neutral_at;
    unsigned held;
    bool initialized,eligible,in_flight,visible;
    enum vmc_page page;
    enum vmc_reason reason;
    struct vmc_frame frame;
};

/* Start/reset only while the single producer and single consumer are stopped.
 * Each session needs a new nonzero epoch. Capture it before sampling a key. */
bool vmc_open(struct vmc_session *s,uint64_t epoch,uint64_t ns);
/* Single producer after the existing IRQ worker reads status. First report
 * needs both valid groups. Present bits denote known, fresh group values.
 * Signal I/O failures, missed edges or teardown explicitly using vmc_lost. */
bool vmc_observe(struct vmc_session *s,uint64_t epoch,uint64_t ns,
                 unsigned present,uint8_t pon_rt,uint8_t gpio_rt);
void vmc_lost(struct vmc_session *s,uint64_t epoch);
/* Single consumer. A draw must be acknowledged with that exact frame's
 * epoch/serial after the matching display completion. No action executes
 * a launch or proves an operating system boot. Terminal choices are latched. */
enum vmc_action vmc_step(struct vmc_session *s,uint64_t ns,bool stop,struct vmc_frame *out);
enum vmc_action vmc_ack(struct vmc_session *s,uint64_t ns,bool stop,
                        uint64_t epoch,uint32_t serial,bool ok);
/* Two caller-owned non-overlapping ordinary RAM buffers. Zero-init cache once.
 * Invalidate the cache when either buffer or its contents is replaced. */
struct vmc_raster {
    struct vmc_frame previous;
    uintptr_t work_address,output_address;
};
bool vmc_render(struct vmc_raster *cache,const struct vmc_frame *frame,
                uint32_t *work,size_t work_bytes,uint32_t *output,size_t output_bytes,
                unsigned width,unsigned height,unsigned stride,size_t *bytes_copied);
#endif
