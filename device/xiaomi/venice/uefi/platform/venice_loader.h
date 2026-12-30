/* HakiOS Venice, first-core preconditions. No I/O, PSCI calls or board selection. */
#ifndef HAKIOS_VENICE_LOADER_H
#define HAKIOS_VENICE_LOADER_H
#include <stddef.h>
#include <stdint.h>

static inline int
venice_cpu_ok(uint64_t el, uint64_t mpidr, uint64_t hz, const struct platform *p)
{
    if (!p || !p->name || !str_eq(p->name, "venice")) return 0;
    return el == 1 && mpidr == 0x80000300ULL && hz == 19200000 &&
        p->cores == 8 && p->core_shift == 8 && p->small_cores == 0xfc && !p->psci_hvc &&
        p->gic_dist == 0x17000000 && p->gic_redist == 0x17080000 &&
        p->gic_redist_size == 0x200000 && !p->gic_redist_stride &&
        p->io_base <= p->gic_dist && p->io_size <= UINT64_MAX - p->io_base &&
        p->io_base + p->io_size >= p->gic_redist + p->gic_redist_size;
}

static inline int
venice_prefix(const char *s, size_t n, const char *prefix)
{
    while (*prefix) {
        if (!n-- || *s++ != *prefix++) return 0;
    }
    return 1;
}

/* -1 rejects a migration/SMP request. 0 needs the loader's default cpus=1.
 * 1 means cpus=1 already occurs exactly once. Neither accepted case probes PSCI. */
static inline int
venice_single_cpu_args(const char *s, size_t capacity)
{
    if (!s || !capacity) return -1;
    int explicit_one = 0;
    size_t i = 0;
    while (i < capacity) {
        if (!s[i]) return explicit_one;
        if (s[i] == ' ') { ++i; continue; }
        size_t start = i;
        while (i < capacity && s[i] && s[i] != ' ') {
            if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e) return -1;
            i++;
        }
        if (i == capacity) return -1;
        size_t n = i - start;
        if (venice_prefix(s + start, n, "cpus=")) {
            if (n != 6 || s[start + 5] != '1' || explicit_one) return -1;
            explicit_one = 1;
        } else if (venice_prefix(s + start, n, "bootcpu=") ||
                   venice_prefix(s + start, n, "cpumask=")) {
            return -1;
        }
    }
    return -1;
}
#endif
