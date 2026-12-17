/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "ata_status.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(ata_status_command_complete(0x00U));
    assert(!ata_status_command_complete(ATA_STATUS_BSY));
    assert(!ata_status_command_complete(ATA_STATUS_DRQ));
    assert(!ata_status_command_complete(ATA_STATUS_BSY | ATA_STATUS_DRQ));
    assert(!ata_status_command_complete(ATA_STATUS_ERR));
    assert(!ata_status_command_complete(ATA_STATUS_DF));
    assert(!ata_status_command_complete(ATA_STATUS_BSY | ATA_STATUS_ERR));
    puts("VANTAOS_ATA_COMMAND_COMPLETION_STATUS_OK");
    return 0;
}
