/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef ATA_STATUS_H
#define ATA_STATUS_H

#include <stdint.h>

#define ATA_STATUS_BSY 0x80U
#define ATA_STATUS_DRQ 0x08U
#define ATA_STATUS_ERR 0x01U
#define ATA_STATUS_DF  0x20U

/* A command is complete only when no data request or error remains. */
static inline int ata_status_command_complete(uint8_t status)
{
    return (status & (ATA_STATUS_BSY | ATA_STATUS_DRQ |
                      ATA_STATUS_ERR | ATA_STATUS_DF)) == 0U;
}

#endif
