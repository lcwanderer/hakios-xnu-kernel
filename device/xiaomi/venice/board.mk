# SPDX-License-Identifier: MIT
# Standalone board metadata. No generic payload placement or graphics preset.
TARGET_ARCH := arm64
TARGET_IS_64_BIT := true
TARGET_BOARD_PLATFORM := pebble
TARGET_BOOTLOADER_BOARD_NAME := venice
TARGET_SOC := sm8950
TARGET_DEVICE_DIR := device/xiaomi/venice
TARGET_DEFAULT_DEFCONFIG := venice_first
BOARD_DEFAULT_DEFCONFIG := venice_first
BOARD_BOOTIMG_HEADER_VERSION := 4
BOARD_KERNEL_PAGESIZE := 4096
BOARD_USES_OPENDUET := false
BOARD_USES_ARCTURUS_ENGINE := false
