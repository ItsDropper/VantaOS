/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef AHCI_H
#define AHCI_H

/* Transfer AHCI ownership safely, initialize supported SATA ports, and register LBA48 block devices. */
void ahci_initialize(void);

#endif
