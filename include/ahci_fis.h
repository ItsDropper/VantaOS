/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VANTAOS_AHCI_FIS_H
#define VANTAOS_AHCI_FIS_H

#include <stdint.h>

#define AHCI_ATA_CMD_READ_DMA_EXT  0x25U
#define AHCI_ATA_CMD_WRITE_DMA_EXT 0x35U

/*
 * Device/Head bit 6 selects LBA addressing for LBA data commands. IDENTIFY
 * DEVICE and non-data commands must not inherit that bit from a generic
 * command-FIS initializer.
 */
static inline uint8_t ahci_fis_device_register(uint8_t command)
{
    return (command == AHCI_ATA_CMD_READ_DMA_EXT ||
            command == AHCI_ATA_CMD_WRITE_DMA_EXT) ? 0x40U : 0U;
}

#endif
