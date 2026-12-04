/* SPDX-License-Identifier: MIT */
#ifndef TEGRA210_I2C_STATS_H
#define TEGRA210_I2C_STATS_H
#include <stdint.h>
/* CTL_CODE(FILE_DEVICE_CONTROLLER,0x810,METHOD_BUFFERED,FILE_READ_ACCESS).
 * Issue on an existing Resource Hub target. Counters cover this controller. */
#define IOCTL_TEGRA_I2C_GET_STATS 0x00046040u
typedef struct {
    uint32_t Version, Size, ControllerBase, Reserved;
    uint64_t Requests, Packets, ReadBytes, WriteBytes;
} TEGRA_I2C_STATS;
#endif
