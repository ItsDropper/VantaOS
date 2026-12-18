/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "ahci_fis.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(ahci_fis_device_register(0xECU) == 0U); /* IDENTIFY DEVICE */
    assert(ahci_fis_device_register(0xE7U) == 0U); /* FLUSH CACHE */
    assert(ahci_fis_device_register(0xEAU) == 0U); /* FLUSH CACHE EXT */
    assert(ahci_fis_device_register(AHCI_ATA_CMD_READ_DMA_EXT) == 0x40U);
    assert(ahci_fis_device_register(AHCI_ATA_CMD_WRITE_DMA_EXT) == 0x40U);
    puts("VANTAOS_AHCI_FIS_DEVICE_REGISTER_OK");
    return 0;
}
