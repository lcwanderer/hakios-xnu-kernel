/* SPDX-License-Identifier: MIT */
/* Hardware only. No write grant or guess at a framebuffer address. */
static const struct platform platform_venice = {
    .name = "venice",
    .io_base = 0x00100000, .io_size = 0x17180000,
    .gic_dist = 0x17000000, .gic_redist = 0x17080000,
    .gic_redist_size = 0x00200000,
    .ufs = 0x01d84000, .psci_hvc = 0, .log_other_cpu = 0, .uefi_charger = 0,
    .cores = 8, .core_shift = 8, .timeout_scale = 0, .small_cores = 0xfc, .fb_base = 0,
};
