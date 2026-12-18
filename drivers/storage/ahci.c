/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "ahci.h"

#include "ahci_pci.h"
#include "ahci_prdt.h"
#include "ahci_fis.h"
#include "block_device.h"
#include "dma.h"
#include "mmio.h"
#include "pci.h"
#include "serial.h"
#include "spinlock.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AHCI_PCI_CLASS       0x01U
#define AHCI_PCI_SUBCLASS    0x06U
#define AHCI_PCI_PROG_IF     0x01U

#define AHCI_REG_CAP         0x00U
#define AHCI_REG_GHC         0x04U
#define AHCI_REG_IS          0x08U
#define AHCI_REG_PI          0x0CU
#define AHCI_REG_VS          0x10U
#define AHCI_REG_CAP2        0x24U
#define AHCI_REG_BOHC        0x28U

#define AHCI_GHC_HR          (1U << 0)
#define AHCI_GHC_IE          (1U << 1)
#define AHCI_GHC_AE          (1U << 31)
#define AHCI_CAP_SSS         (1U << 27)
#define AHCI_CAP2_BOH        (1U << 0)
#define AHCI_BOHC_BOS        (1U << 0)
#define AHCI_BOHC_OOS        (1U << 1)
#define AHCI_BOHC_BB         (1U << 4)

#define AHCI_PORT_BASE       0x100U
#define AHCI_PORT_SIZE       0x80U
#define AHCI_PORT_CLB        0x00U
#define AHCI_PORT_CLBU       0x04U
#define AHCI_PORT_FB         0x08U
#define AHCI_PORT_FBU        0x0CU
#define AHCI_PORT_IS         0x10U
#define AHCI_PORT_IE         0x14U
#define AHCI_PORT_CMD        0x18U
#define AHCI_PORT_TFD        0x20U
#define AHCI_PORT_SIG        0x24U
#define AHCI_PORT_SSTS       0x28U
#define AHCI_PORT_SCTL       0x2CU
#define AHCI_PORT_SERR       0x30U
#define AHCI_PORT_SACT       0x34U
#define AHCI_PORT_CI         0x38U

#define AHCI_PCMD_ST         (1U << 0)
#define AHCI_PCMD_SUD        (1U << 1)
#define AHCI_PCMD_POD        (1U << 2)
#define AHCI_PCMD_FRE        (1U << 4)
#define AHCI_PCMD_FR         (1U << 14)
#define AHCI_PCMD_CR         (1U << 15)
#define AHCI_PCMD_CLO        (1U << 3)

#define AHCI_PIS_TFES        (1U << 30)
#define AHCI_TFD_ERR         (1U << 0)
#define AHCI_TFD_DF          (1U << 5)
#define AHCI_TFD_DRQ         (1U << 3)
#define AHCI_TFD_BSY         (1U << 7)
#define AHCI_SSTS_DET_MASK   0x0FU
#define AHCI_SSTS_IPM_MASK   0x0F00U
#define AHCI_SSTS_IPM_ACTIVE 0x0100U
#define AHCI_SIG_ATA         0x00000101U

#define AHCI_FIS_REG_H2D     0x27U
#define AHCI_FIS_COMMAND     0x80U
#define ATA_CMD_IDENTIFY     0xECU
#define ATA_CMD_READ_DMA_EXT 0x25U
#define ATA_CMD_WRITE_DMA_EXT 0x35U
#define ATA_CMD_FLUSH         0xE7U
#define ATA_CMD_FLUSH_EXT    0xEAU

#define AHCI_SECTOR_SIZE     512U
#define AHCI_COMMAND_TIMEOUT_MS 30000U
#define AHCI_WAIT_FALLBACK_SPINS 100000000U
#define AHCI_MAX_PORTS       32U
#define AHCI_MAX_COMMAND_SLOTS 32U
#define AHCI_COMMAND_SLOT   0U
#define AHCI_DMA_MASK       0xFFFFFFFFULL

typedef struct
{
    uint8_t fis_type;
    uint8_t flags;
    uint8_t command;
    uint8_t feature_low;
    uint8_t lba0;
    uint8_t lba1;
    uint8_t lba2;
    uint8_t device;
    uint8_t lba3;
    uint8_t lba4;
    uint8_t lba5;
    uint8_t feature_high;
    uint8_t count_low;
    uint8_t count_high;
    uint8_t icc;
    uint8_t control;
    uint8_t reserved[4];
} ahci_fis_h2d_t;

typedef struct
{
    uint16_t flags;
    uint16_t prdt_length;
    volatile uint32_t transferred_bytes;
    uint32_t table_base_low;
    uint32_t table_base_high;
    uint32_t reserved2[4];
} ahci_command_header_t;

typedef struct
{
    uint32_t data_base_low;
    uint32_t data_base_high;
    uint32_t reserved;
    uint32_t byte_count_and_interrupt;
} ahci_prdt_hw_t;

typedef struct
{
    ahci_fis_h2d_t command_fis;
    uint8_t fis_reserved[44];
    uint8_t atapi_command[16];
    uint8_t reserved[48];
    ahci_prdt_hw_t prdt[1];
} ahci_command_table_t;

typedef struct
{
    const struct pci_device* pci;
    volatile uint8_t* registers;
    uint32_t port_number;
    uint32_t command_slots;
    uint64_t sector_count;
    uint8_t supports_flush_ext;
    uint8_t supports_flush;
    uint8_t online;
    uint8_t failed;
    spinlock_t io_lock;
    dma_page_t command_list;
    dma_page_t received_fis;
    dma_page_t command_table;
    dma_page_t data;
    block_device_t block;
} ahci_port_t;

_Static_assert(sizeof(ahci_fis_h2d_t) == 20U, "AHCI Register H2D FIS layout");
_Static_assert(sizeof(ahci_command_header_t) == 32U, "AHCI command header layout");
_Static_assert(offsetof(ahci_command_table_t, prdt) == 128U,
               "AHCI PRDT must begin at command-table offset 0x80");

typedef struct
{
    const struct pci_device* pci;
    volatile uint8_t* registers;
    uint32_t cap;
    uint32_t cap2;
    uint32_t implemented_ports;
    uint32_t port_count;
    uint8_t initialized;
    uint8_t bus_master_enabled;
    ahci_port_t ports[AHCI_MAX_PORTS];
} ahci_controller_t;

static ahci_controller_t controllers[8];
static uint32_t controller_count;
static int initialized;

static const dma_device_t ahci_dma_device = {
    .dma_mask = AHCI_DMA_MASK,
    .address_bits = 32U,
    .alignment = 4096U,
    .boundary = 4096U
};

static uint32_t ahci_read32(volatile uint8_t* base, uint32_t offset)
{
    return *(volatile uint32_t*)(base + offset);
}

static void ahci_write32(volatile uint8_t* base, uint32_t offset,
                         uint32_t value)
{
    *(volatile uint32_t*)(base + offset) = value;
    __asm__ volatile ("" ::: "memory");
}

static void ahci_log_hex32(const char* label, uint32_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[11] = "0x00000000";
    for (uint32_t i = 0U; i < 8U; ++i)
        text[2U + i] = digits[(value >> ((7U - i) * 4U)) & 0x0FU];
    serial_write(label);
    serial_write(text);
    serial_write("\n");
}

static uint32_t ahci_port_read(ahci_port_t* port, uint32_t offset)
{
    return ahci_read32(port->registers, AHCI_PORT_BASE +
                       port->port_number * AHCI_PORT_SIZE + offset);
}

static void ahci_port_write(ahci_port_t* port, uint32_t offset,
                            uint32_t value)
{
    ahci_write32(port->registers, AHCI_PORT_BASE +
                 port->port_number * AHCI_PORT_SIZE + offset, value);
}

static int ahci_wait_register(volatile uint8_t* base, uint32_t offset,
                              uint32_t mask, uint32_t expected,
                              uint32_t timeout_ms)
{
    uint64_t start = timer_get_monotonic_ms();
    uint64_t last = start;
    uint32_t stalled = 0U;

    for (;;)
    {
        if ((ahci_read32(base, offset) & mask) == expected)
            return 1;

        uint64_t now = timer_get_monotonic_ms();
        if (now - start >= timeout_ms)
            return 0;
        if (now == last)
        {
            if (++stalled >= AHCI_WAIT_FALLBACK_SPINS)
                return 0;
        }
        else
        {
            last = now;
            stalled = 0U;
        }
        __asm__ volatile ("pause" ::: "memory");
    }
}

static int ahci_wait_port(ahci_port_t* port, uint32_t offset,
                          uint32_t mask, uint32_t expected,
                          uint32_t timeout_ms)
{
    uint64_t start = timer_get_monotonic_ms();
    uint64_t last = start;
    uint32_t stalled = 0U;

    for (;;)
    {
        if ((ahci_port_read(port, offset) & mask) == expected)
            return 1;
        uint64_t now = timer_get_monotonic_ms();
        if (now - start >= timeout_ms)
            return 0;
        if (now == last)
        {
            if (++stalled >= AHCI_WAIT_FALLBACK_SPINS)
                return 0;
        }
        else
        {
            last = now;
            stalled = 0U;
        }
        __asm__ volatile ("pause" ::: "memory");
    }
}

static int ahci_stop_port(ahci_port_t* port)
{
    uint32_t command = ahci_port_read(port, AHCI_PORT_CMD);
    if (command == UINT32_MAX)
        return 0;
    command &= ~AHCI_PCMD_ST;
    ahci_port_write(port, AHCI_PORT_CMD, command);
    if (!ahci_wait_port(port, AHCI_PORT_CMD, AHCI_PCMD_CR, 0U, 5000U))
        return 0;

    /*
     * CR clear stops command-list fetches; also require every issued and
     * NCQ-active command bit to be gone before the caller can release DMA.
     */
    if (!ahci_wait_port(port, AHCI_PORT_CI, UINT32_MAX, 0U, 5000U) ||
        !ahci_wait_port(port, AHCI_PORT_SACT, UINT32_MAX, 0U, 5000U))
        return 0;

    command = ahci_port_read(port, AHCI_PORT_CMD);
    if (command == UINT32_MAX)
        return 0;
    command &= ~AHCI_PCMD_FRE;
    ahci_port_write(port, AHCI_PORT_CMD, command);
    return ahci_wait_port(port, AHCI_PORT_CMD, AHCI_PCMD_FR, 0U, 5000U);
}

static int ahci_firmware_handoff(ahci_controller_t* controller)
{
    if (!(controller->cap2 & AHCI_CAP2_BOH))
        return 1;

    uint32_t bohc = ahci_read32(controller->registers, AHCI_REG_BOHC);
    if (bohc == UINT32_MAX)
        return 0;
    ahci_write32(controller->registers, AHCI_REG_BOHC,
                 (bohc & (1U << 2)) | AHCI_BOHC_OOS);

    uint64_t start = timer_get_monotonic_ms();
    uint64_t last = start;
    uint32_t stalled = 0U;
    for (;;)
    {
        bohc = ahci_read32(controller->registers, AHCI_REG_BOHC);
        if (!(bohc & (AHCI_BOHC_BOS | AHCI_BOHC_BB)))
            return 1;

        uint64_t now = timer_get_monotonic_ms();
        if (now - start >= 2500U)
            return 0;
        if (now == last)
        {
            if (++stalled >= AHCI_WAIT_FALLBACK_SPINS)
                return 0;
        }
        else
        {
            last = now;
            stalled = 0U;
        }
        __asm__ volatile ("pause" ::: "memory");
    }
}

static int ahci_stop_all_ports(ahci_controller_t* controller)
{
    for (uint32_t i = 0U; i < controller->port_count; ++i)
    {
        if (!(controller->implemented_ports & (1U << i)))
            continue;
        ahci_port_t temporary = {
            .registers = controller->registers,
            .port_number = i
        };
        if (!ahci_stop_port(&temporary))
            return 0;
    }
    return 1;
}

static int ahci_reset_controller(ahci_controller_t* controller)
{
    uint32_t ghc = ahci_read32(controller->registers, AHCI_REG_GHC);
    if (ghc == UINT32_MAX)
        return 0;
    ahci_write32(controller->registers, AHCI_REG_GHC,
                 (ghc | AHCI_GHC_HR) & ~AHCI_GHC_IE);
    if (!ahci_wait_register(controller->registers, AHCI_REG_GHC,
                            AHCI_GHC_HR, 0U, 1000U))
        return 0;

    ghc = ahci_read32(controller->registers, AHCI_REG_GHC);
    if (ghc == UINT32_MAX)
        return 0;
    ahci_write32(controller->registers, AHCI_REG_GHC,
                 (ghc | AHCI_GHC_AE) & ~AHCI_GHC_IE);
    return (ahci_read32(controller->registers, AHCI_REG_GHC) &
            AHCI_GHC_AE) != 0U;
}

static int ahci_allocate_port_dma(ahci_port_t* port)
{
    if (!dma_alloc_page_for_device(&ahci_dma_device, &port->command_list))
        return 0;
    if (!dma_alloc_page_for_device(&ahci_dma_device, &port->received_fis))
        return 0;
    if (!dma_alloc_page_for_device(&ahci_dma_device, &port->command_table))
        return 0;
    if (!dma_alloc_page_for_device(&ahci_dma_device, &port->data))
        return 0;
    return 1;
}

static void ahci_release_port_dma(ahci_port_t* port)
{
    dma_free_page(&port->data);
    dma_free_page(&port->command_table);
    dma_free_page(&port->received_fis);
    dma_free_page(&port->command_list);
}

static int ahci_port_link_ready(ahci_controller_t* controller,
                                  uint32_t number)
{
    uint32_t base = AHCI_PORT_BASE + number * AHCI_PORT_SIZE;
    uint32_t command = ahci_read32(controller->registers,
                                   base + AHCI_PORT_CMD);
    uint32_t status;
    if (command == UINT32_MAX)
        return 0;

    if (controller->cap & AHCI_CAP_SSS)
    {
        command |= AHCI_PCMD_SUD;
        ahci_write32(controller->registers, base + AHCI_PORT_CMD, command);
    }

    status = ahci_read32(controller->registers, base + AHCI_PORT_SSTS);
    if (status == UINT32_MAX)
        return 0;

    /*
     * A running PHY with a valid PxSIG has already completed device
     * signature discovery. Preserve that state: an unnecessary COMRESET
     * can strand firmware/emulator links whose signature was already valid.
     */
    if ((status & AHCI_SSTS_DET_MASK) == 3U &&
        (status & AHCI_SSTS_IPM_MASK) == AHCI_SSTS_IPM_ACTIVE &&
        ahci_read32(controller->registers, base + AHCI_PORT_SIG) != UINT32_MAX)
        return 1;

    /*
     * A reset is needed only when the link is present but its signature FIS
     * has not arrived. Wait for both PHY readiness and a valid PxSIG below.
     */
    if ((status & AHCI_SSTS_DET_MASK) == 1U ||
        (status & AHCI_SSTS_DET_MASK) == 3U)
    {
        uint32_t control = ahci_read32(controller->registers,
                                       base + AHCI_PORT_SCTL);
        if (control == UINT32_MAX)
            return 0;
        ahci_write32(controller->registers, base + AHCI_PORT_SCTL,
                     (control & ~0x0FU) | 1U);

        uint64_t start = timer_get_monotonic_ms();
        uint64_t last = start;
        uint32_t stalled = 0U;
        while (timer_get_monotonic_ms() - start < 1U)
        {
            uint64_t now = timer_get_monotonic_ms();
            if (now == last)
            {
                if (++stalled >= AHCI_WAIT_FALLBACK_SPINS)
                    break;
            }
            else
            {
                last = now;
                stalled = 0U;
            }
            __asm__ volatile ("pause" ::: "memory");
        }

        ahci_write32(controller->registers, base + AHCI_PORT_SCTL,
                     control & ~0x0FU);
        if (number == 0U)
            serial_write("VANTAOS_AHCI_PORT0_COMRESET_ISSUED\n");
        start = timer_get_monotonic_ms();
        last = start;
        stalled = 0U;
        for (;;)
        {
            status = ahci_read32(controller->registers,
                                 base + AHCI_PORT_SSTS);
            /*
             * DET/IPM only prove that the PHY link is active. PxSIG is
             * populated after the device's signature FIS has been received;
             * do not let an already-active/stale SSTS value race that FIS.
             * HBA reset can leave PxSIG at all ones until the post-COMRESET
             * signature arrives.
             */
            if ((status & AHCI_SSTS_DET_MASK) == 3U &&
                (status & AHCI_SSTS_IPM_MASK) == AHCI_SSTS_IPM_ACTIVE)
            {
                uint32_t signature = ahci_read32(
                    controller->registers, base + AHCI_PORT_SIG);
                if (signature != UINT32_MAX)
                    return 1;
            }

            uint64_t now = timer_get_monotonic_ms();
            if (now - start >= 5000U)
            {
                if (number == 0U)
                {
                    ahci_log_hex32("VANTAOS_AHCI_PORT0_LINK_TIMEOUT_SSTS=",
                                   status);
                    ahci_log_hex32("VANTAOS_AHCI_PORT0_LINK_TIMEOUT_SIG=",
                        ahci_read32(controller->registers,
                                    base + AHCI_PORT_SIG));
                }
                return 0;
            }
            if (now == last)
            {
                if (++stalled >= AHCI_WAIT_FALLBACK_SPINS)
                    return 0;
            }
            else
            {
                last = now;
                stalled = 0U;
            }
            __asm__ volatile ("pause" ::: "memory");
        }
    }

    return (status & AHCI_SSTS_DET_MASK) == 3U &&
           (status & AHCI_SSTS_IPM_MASK) == AHCI_SSTS_IPM_ACTIVE;
}

static int ahci_start_port(ahci_controller_t* controller, uint32_t number,
                           ahci_port_t* port)
{
    uint32_t base = AHCI_PORT_BASE + number * AHCI_PORT_SIZE;
    uint32_t status = ahci_read32(controller->registers, base + AHCI_PORT_SSTS);
    uint32_t signature = ahci_read32(controller->registers, base + AHCI_PORT_SIG);
    uint32_t command = ahci_read32(controller->registers, base + AHCI_PORT_CMD);

    if (status == UINT32_MAX || signature == UINT32_MAX ||
        command == UINT32_MAX ||
        (status & AHCI_SSTS_DET_MASK) != 3U ||
        (status & AHCI_SSTS_IPM_MASK) != AHCI_SSTS_IPM_ACTIVE ||
        signature != AHCI_SIG_ATA)
        return 0;

    *port = (ahci_port_t){0};
    port->pci = controller->pci;
    port->registers = controller->registers;
    port->port_number = number;
    port->command_slots = ((controller->cap >> 8) & 0x1FU) + 1U;
    if (port->command_slots > AHCI_MAX_COMMAND_SLOTS)
        port->command_slots = AHCI_MAX_COMMAND_SLOTS;
    port->io_lock = (spinlock_t)SPINLOCK_INITIALIZER;

    if (!ahci_allocate_port_dma(port))
    {
        ahci_release_port_dma(port);
        return 0;
    }

    /* All DMA objects are validated and zeroed before bus mastering starts. */
    ahci_port_write(port, AHCI_PORT_CLB,
                    (uint32_t)port->command_list.physical_address);
    ahci_port_write(port, AHCI_PORT_CLBU,
                    (uint32_t)(port->command_list.physical_address >> 32));
    ahci_port_write(port, AHCI_PORT_FB,
                    (uint32_t)port->received_fis.physical_address);
    ahci_port_write(port, AHCI_PORT_FBU,
                    (uint32_t)(port->received_fis.physical_address >> 32));
    ahci_port_write(port, AHCI_PORT_IS, UINT32_MAX);
    ahci_port_write(port, AHCI_PORT_SERR, UINT32_MAX);
    ahci_port_write(port, AHCI_PORT_IE, 0U);

    /* Defer both engines until PCI bus mastering is enabled. */
    return 1;
}

static int ahci_start_port_engine(ahci_controller_t* controller,
                                  ahci_port_t* port)
{
    uint32_t command = ahci_port_read(port, AHCI_PORT_CMD);
    if (command == UINT32_MAX || port->failed ||
        !port->command_list.virtual_address ||
        !port->received_fis.virtual_address ||
        !port->command_table.virtual_address ||
        !port->data.virtual_address)
        return 0;

    command |= AHCI_PCMD_FRE;
    if (controller->cap & AHCI_CAP_SSS)
        command |= AHCI_PCMD_SUD;
    ahci_port_write(port, AHCI_PORT_CMD, command);
    if (!ahci_wait_port(port, AHCI_PORT_CMD, AHCI_PCMD_FR,
                        AHCI_PCMD_FR, 1000U))
        goto fail;

    command = ahci_port_read(port, AHCI_PORT_CMD);
    if (command == UINT32_MAX)
        goto fail;
    ahci_port_write(port, AHCI_PORT_CMD, command | AHCI_PCMD_ST);
    if (ahci_wait_port(port, AHCI_PORT_CMD, AHCI_PCMD_CR,
                       AHCI_PCMD_CR, 1000U))
        return 1;

fail:
    port->failed = 1U;
    if (ahci_stop_port(port))
    {
        ahci_release_port_dma(port);
        return 0;
    }
    serial_write("VANTAOS_AHCI_DMA_RETAINED_PORT_START_FAIL\n");
    return -1;
}

static int ahci_issue_command(ahci_port_t* port, uint8_t command,
                              uint64_t lba, uint16_t sector_count,
                              int write, uint32_t data_bytes)
{
    ahci_command_header_t* headers =
        (ahci_command_header_t*)port->command_list.virtual_address;
    ahci_command_table_t* table =
        (ahci_command_table_t*)port->command_table.virtual_address;
    uint32_t bit = 1U << AHCI_COMMAND_SLOT;

    if (!port->online || port->failed ||
        data_bytes > port->data.size ||
        (data_bytes != 0U && !dma_page_is_valid_for_device(
            &ahci_dma_device, &port->data)))
        return 0;
    if (!ahci_wait_port(port, AHCI_PORT_CI, bit, 0U, 1000U))
    {
        ahci_log_hex32("VANTAOS_AHCI_PRECOMMAND_CI_BUSY=",
                       ahci_port_read(port, AHCI_PORT_CI));
        return 0;
    }
    if (!ahci_wait_port(port, AHCI_PORT_TFD,
                        AHCI_TFD_BSY | AHCI_TFD_DRQ, 0U, 1000U))
    {
        ahci_log_hex32("VANTAOS_AHCI_PRECOMMAND_TFD_BUSY=",
                       ahci_port_read(port, AHCI_PORT_TFD));
        return 0;
    }
#ifdef AHCI_VERBOSE_DIAGNOSTICS
    serial_write("VANTAOS_AHCI_COMMAND_PRECOMMAND_READY\n");
#endif

    memset(&headers[AHCI_COMMAND_SLOT], 0, sizeof(headers[0]));
    memset(table, 0, sizeof(*table));
#ifdef AHCI_VERBOSE_DIAGNOSTICS
    serial_write("VANTAOS_AHCI_COMMAND_MEMORY_CLEARED\n");
#endif
    headers[AHCI_COMMAND_SLOT].flags = (uint16_t)(5U | (write ? (1U << 6) : 0U));
    headers[AHCI_COMMAND_SLOT].prdt_length = data_bytes ? 1U : 0U;
    headers[AHCI_COMMAND_SLOT].table_base_low =
        (uint32_t)port->command_table.physical_address;
    headers[AHCI_COMMAND_SLOT].table_base_high =
        (uint32_t)(port->command_table.physical_address >> 32);

    table->command_fis.fis_type = AHCI_FIS_REG_H2D;
    table->command_fis.flags = AHCI_FIS_COMMAND;
    table->command_fis.command = command;
    /* IDENTIFY DEVICE requires Device/Head = 0; LBA is for data commands. */
    table->command_fis.device = ahci_fis_device_register(command);
    table->command_fis.lba0 = (uint8_t)lba;
    table->command_fis.lba1 = (uint8_t)(lba >> 8);
    table->command_fis.lba2 = (uint8_t)(lba >> 16);
    table->command_fis.lba3 = (uint8_t)(lba >> 24);
    table->command_fis.lba4 = (uint8_t)(lba >> 32);
    table->command_fis.lba5 = (uint8_t)(lba >> 40);
    table->command_fis.count_low = (uint8_t)sector_count;
    table->command_fis.count_high = (uint8_t)(sector_count >> 8);

    if (data_bytes != 0U)
    {
        table->prdt[0].data_base_low =
            (uint32_t)port->data.physical_address;
        table->prdt[0].data_base_high =
            (uint32_t)(port->data.physical_address >> 32);
        table->prdt[0].reserved = 0U;
        table->prdt[0].byte_count_and_interrupt =
            ((data_bytes - 1U) & AHCI_PRDT_DBC_MASK) | AHCI_PRDT_IOC;
    }

    ahci_port_write(port, AHCI_PORT_IS, UINT32_MAX);
    ahci_port_write(port, AHCI_PORT_SERR, UINT32_MAX);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    ahci_port_write(port, AHCI_PORT_CI, bit);
#ifdef AHCI_VERBOSE_DIAGNOSTICS
    serial_write("VANTAOS_AHCI_COMMAND_DOORBELL_WRITTEN\n");
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_CI_AFTER_DOORBELL=",
                   ahci_port_read(port, AHCI_PORT_CI));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_PORT_CMD=",
                   ahci_port_read(port, AHCI_PORT_CMD));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_PORT_TFD=",
                   ahci_port_read(port, AHCI_PORT_TFD));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_PORT_IS=",
                   ahci_port_read(port, AHCI_PORT_IS));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_PORT_SERR=",
                   ahci_port_read(port, AHCI_PORT_SERR));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_CLB=",
                   ahci_port_read(port, AHCI_PORT_CLB));
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_CTBA=",
                   headers[AHCI_COMMAND_SLOT].table_base_low);
    ahci_log_hex32("VANTAOS_AHCI_COMMAND_DATA=",
                   (uint32_t)port->data.physical_address);
#endif

    uint64_t start = timer_get_monotonic_ms();
    uint64_t last = start;
    uint32_t stalled = 0U;
    for (;;)
    {
        uint32_t interrupt_status = ahci_port_read(port, AHCI_PORT_IS);
        uint32_t task_file = ahci_port_read(port, AHCI_PORT_TFD);
        uint32_t active = ahci_port_read(port, AHCI_PORT_CI);
        if (interrupt_status & AHCI_PIS_TFES)
        {
            port->failed = 1U;
            serial_write("VANTAOS_AHCI_COMMAND_TASKFILE_ERROR\n");
            return 0;
        }
        if (!(active & bit))
        {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (task_file & (AHCI_TFD_BSY | AHCI_TFD_DRQ |
                             AHCI_TFD_ERR | AHCI_TFD_DF))
            {
                port->failed = 1U;
                serial_write("VANTAOS_AHCI_COMMAND_TASKFILE_ERROR\n");
                return 0;
            }
            if (data_bytes != 0U &&
                headers[AHCI_COMMAND_SLOT].transferred_bytes != data_bytes)
            {
                port->failed = 1U;
                serial_write("VANTAOS_AHCI_COMMAND_SHORT_TRANSFER\n");
                return 0;
            }
            return 1;
        }

        uint64_t now = timer_get_monotonic_ms();
        if (now - start >= AHCI_COMMAND_TIMEOUT_MS)
            break;
        if (now == last)
        {
            /*
             * If the platform clock is not advancing (e.g. IRQs are masked
             * during early boot), retain a finite emergency bound. This is
             * only a fallback; a working monotonic clock still gets the
             * full AHCI_COMMAND_TIMEOUT_MS deadline.
             */
            if (++stalled >= 10000000U)
                break;
        }
        else
        {
            last = now;
            stalled = 0U;
        }
        __asm__ volatile ("pause" ::: "memory");
    }

    /*
     * Do not reuse or free command/data memory while the HBA may still DMA.
     * Stop the engine and prove CR/FR clear. A failed stop quarantines every
     * DMA allocation for this port and makes the block device unavailable.
     */
    port->failed = 1U;
    serial_write("VANTAOS_AHCI_COMMAND_TIMEOUT\n");
    if (ahci_stop_port(port))
    {
        port->online = 0U;
        ahci_port_write(port, AHCI_PORT_CLB, 0U);
        ahci_port_write(port, AHCI_PORT_CLBU, 0U);
        ahci_port_write(port, AHCI_PORT_FB, 0U);
        ahci_port_write(port, AHCI_PORT_FBU, 0U);
        ahci_release_port_dma(port);
    }
    else
    {
        serial_write("VANTAOS_AHCI_DMA_RETAINED_AFTER_TIMEOUT\n");
    }
    return 0;
}

static int ahci_identify(ahci_port_t* port)
{
    uint16_t* identify = (uint16_t*)port->data.virtual_address;
    if (!ahci_issue_command(port, ATA_CMD_IDENTIFY, 0U, 0U, 0,
                            AHCI_SECTOR_SIZE))
        return 0;

    uint64_t sectors = (uint64_t)identify[100] |
                       ((uint64_t)identify[101] << 16) |
                       ((uint64_t)identify[102] << 32) |
                       ((uint64_t)identify[103] << 48);
    uint16_t command_set_82 = identify[82];
    uint16_t command_set_83 = identify[83];
    uint16_t sector_info = identify[106];

    /* Require LBA48 and the ATA-defined valid word marker. */
    if ((command_set_83 & 0xC000U) != 0x4000U ||
        !(command_set_83 & (1U << 10)) ||
        sectors == 0U || sectors > (UINT64_MAX / AHCI_SECTOR_SIZE))
        return 0;

    /* Only expose the 512-byte logical-sector format implemented here. */
    if ((sector_info & 0xC000U) == 0x4000U &&
        (sector_info & (1U << 12)))
        return 0; /* This implementation only exposes 512-byte logical sectors. */

    port->sector_count = sectors;
    port->supports_flush_ext =
        (command_set_83 & (1U << 13)) != 0U;
    port->supports_flush = port->supports_flush_ext ||
                           (command_set_82 & (1U << 12)) != 0U;
    return 1;
}

static block_status_t ahci_block_read(block_device_t* device, uint64_t lba,
                                      uint32_t count, void* buffer)
{
    ahci_port_t* port = (ahci_port_t*)device->driver_data;
    if (!port || !buffer || count == 0U)
        return BLOCK_STATUS_INVALID;
    if (!port->online || port->failed)
        return BLOCK_STATUS_NOT_READY;
    if (lba >= port->sector_count ||
        (uint64_t)count > port->sector_count - lba)
        return BLOCK_STATUS_OUT_OF_RANGE;

    uint64_t flags = spinlock_lock_irqsave(&port->io_lock);
    uint8_t* output = (uint8_t*)buffer;
    uint32_t max_sectors = (uint32_t)(port->data.size / AHCI_SECTOR_SIZE);
    if (max_sectors == 0U)
    {
        spinlock_unlock_irqrestore(&port->io_lock, flags);
        return BLOCK_STATUS_IO_ERROR;
    }

    /* Use the complete page-sized DMA buffer per command where possible. */
    uint32_t completed = 0U;
    while (completed < count)
    {
        uint32_t batch = count - completed;
        if (batch > max_sectors)
            batch = max_sectors;
        uint32_t bytes = batch * AHCI_SECTOR_SIZE;
        if (!ahci_issue_command(port, ATA_CMD_READ_DMA_EXT,
                                lba + completed, (uint16_t)batch,
                                0, bytes))
        {
            spinlock_unlock_irqrestore(&port->io_lock, flags);
            return port->failed ? BLOCK_STATUS_IO_ERROR : BLOCK_STATUS_TIMEOUT;
        }
        memcpy(output + (size_t)completed * AHCI_SECTOR_SIZE,
               port->data.virtual_address, bytes);
        completed += batch;
    }
    spinlock_unlock_irqrestore(&port->io_lock, flags);
    return BLOCK_STATUS_OK;
}

static block_status_t ahci_block_write(block_device_t* device, uint64_t lba,
                                       uint32_t count, const void* buffer)
{
    ahci_port_t* port = (ahci_port_t*)device->driver_data;
    if (!port || !buffer || count == 0U)
        return BLOCK_STATUS_INVALID;
    if (!port->online || port->failed)
        return BLOCK_STATUS_NOT_READY;
    if (lba >= port->sector_count ||
        (uint64_t)count > port->sector_count - lba)
        return BLOCK_STATUS_OUT_OF_RANGE;

    uint64_t flags = spinlock_lock_irqsave(&port->io_lock);
    const uint8_t* input = (const uint8_t*)buffer;
    uint32_t max_sectors = (uint32_t)(port->data.size / AHCI_SECTOR_SIZE);
    if (max_sectors == 0U)
    {
        spinlock_unlock_irqrestore(&port->io_lock, flags);
        return BLOCK_STATUS_IO_ERROR;
    }

    uint32_t completed = 0U;
    while (completed < count)
    {
        uint32_t batch = count - completed;
        if (batch > max_sectors)
            batch = max_sectors;
        uint32_t bytes = batch * AHCI_SECTOR_SIZE;
        memcpy(port->data.virtual_address,
               input + (size_t)completed * AHCI_SECTOR_SIZE, bytes);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (!ahci_issue_command(port, ATA_CMD_WRITE_DMA_EXT,
                                lba + completed, (uint16_t)batch,
                                1, bytes))
        {
            spinlock_unlock_irqrestore(&port->io_lock, flags);
            return port->failed ? BLOCK_STATUS_IO_ERROR : BLOCK_STATUS_TIMEOUT;
        }
        completed += batch;
    }
    spinlock_unlock_irqrestore(&port->io_lock, flags);
    return BLOCK_STATUS_OK;
}

static block_status_t ahci_block_flush(block_device_t* device)
{
    ahci_port_t* port = (ahci_port_t*)device->driver_data;
    if (!port || !port->online || port->failed)
        return BLOCK_STATUS_NOT_READY;
    if (!port->supports_flush)
        return BLOCK_STATUS_UNSUPPORTED;

    uint64_t flags = spinlock_lock_irqsave(&port->io_lock);
    uint8_t flush_command = port->supports_flush_ext ?
                            ATA_CMD_FLUSH_EXT : ATA_CMD_FLUSH;
    int ok = ahci_issue_command(port, flush_command, 0U, 0U, 0, 0U);
    spinlock_unlock_irqrestore(&port->io_lock, flags);
    return ok ? BLOCK_STATUS_OK : BLOCK_STATUS_IO_ERROR;
}

static const block_device_ops_t ahci_block_ops = {
    .read = ahci_block_read,
    .write = ahci_block_write,
    .flush = ahci_block_flush
};

static int ahci_measure_bar_when_quiescent(const struct pci_device* pci,
                                                uint16_t command,
                                                uint64_t* size_out)
{
    if (!pci || !size_out || (command & 0x0004U))
        return 0;

    if (ahci_pci_bar_sizing_allowed(command))
        return pci_get_bar_size(pci, 5U, size_out);

    /*
     * A function with bus mastering disabled cannot issue new DMA. Temporarily
     * disable all PCI decode bits so BAR sizing is legal, then restore and
     * verify the exact command word before touching the HBA.
     */
    uint16_t disabled = (uint16_t)(command & ~0x0007U);
    if (!pci_write_config16(pci, 0x04U, disabled) ||
        pci_read_config16(pci, 0x04U) != disabled)
    {
        pci_write_config16(pci, 0x04U, command);
        return 0;
    }

    int sized = pci_get_bar_size(pci, 5U, size_out);
    int restored = pci_write_config16(pci, 0x04U, command) &&
                   pci_read_config16(pci, 0x04U) == command;
    return sized && restored;
}

static int ahci_prepare_controller(const struct pci_device* pci,
                                  ahci_controller_t* controller)
{
    uint16_t command;
    uint64_t bar = 0U;
    uint64_t bar_size = 0U;
    int is_io = 0;
    int is_64bit = 0;
    int sized = 0;
    volatile uint8_t* global = 0;
 #ifndef AHCI_TEST_DISCOVERY_ONLY
    volatile uint8_t* full = 0;
#endif
    uint32_t cap;
    uint32_t cap2;
    uint32_t ghc;
    uint32_t ports;
    uint32_t version;
    uint32_t port_count;
    uint64_t required_span;

    if (!pci || !controller)
        return 0;
    command = pci_read_config16(pci, 0x04U);
    if (!pci_get_bar(pci, 5U, &bar, &is_io, &is_64bit) ||
        bar == 0U || is_io || (is_64bit != 0 && is_64bit != 1) ||
        (bar & (AHCI_ABAR_ALIGNMENT - 1U)) != 0U ||
        (is_64bit == 0 && bar > UINT32_MAX - AHCI_ABAR_PORT_BASE))
    {
        serial_write("VANTAOS_AHCI_REJECT_BAR\n");
        return 0;
    }

    if (!(command & 0x0004U))
    {
        if (!ahci_measure_bar_when_quiescent(pci, command, &bar_size) ||
            !ahci_pci_abar_valid(bar, bar_size, is_io, is_64bit))
        {
            serial_write("VANTAOS_AHCI_REJECT_BAR_SIZE\n");
            return 0;
        }
        sized = 1;
    }
    else if (!(command & 0x0002U))
    {
        /* Bus mastering without MMIO decode cannot be handed off safely. */
        serial_write("VANTAOS_AHCI_REJECT_BUSMASTER_WITHOUT_MMIO\n");
        return 0;
    }

    if (!(command & 0x0002U) && !pci_enable_memory_space(pci))
    {
        serial_write("VANTAOS_AHCI_REJECT_MEMORY_DECODE\n");
        return 0;
    }

    global = (volatile uint8_t*)mmio_map_region(
        bar, (size_t)AHCI_ABAR_PROBE_SIZE);
    if (!global)
    {
        serial_write("VANTAOS_AHCI_REJECT_GLOBAL_MMIO\n");
        goto fail_restore;
    }

    cap = ahci_read32(global, AHCI_REG_CAP);
    cap2 = ahci_read32(global, AHCI_REG_CAP2);
    ghc = ahci_read32(global, AHCI_REG_GHC);
    ports = ahci_read32(global, AHCI_REG_PI);
    version = ahci_read32(global, AHCI_REG_VS);
    port_count = (cap & 0x1FU) + 1U;
    required_span = AHCI_PORT_BASE +
                    (uint64_t)port_count * AHCI_PORT_SIZE;

    if (cap == 0U || cap == UINT32_MAX || cap2 == UINT32_MAX ||
        ghc == UINT32_MAX || ports == UINT32_MAX || version == 0U || version == UINT32_MAX ||
        port_count == 0U || port_count > AHCI_MAX_PORTS ||
        (ports & (port_count == 32U ? 0U : ~((1U << port_count) - 1U))) ||
        required_span > SIZE_MAX ||
        required_span - 1U > UINT64_MAX - bar ||
        (is_64bit == 0 && required_span - 1U > UINT32_MAX - bar) ||
        (sized && bar_size < required_span))
    {
        serial_write("VANTAOS_AHCI_REJECT_CAPABILITY\n");
        goto fail_unmap_global;
    }

    if (!mmio_unmap_region((void*)global, (size_t)AHCI_ABAR_PROBE_SIZE))
    {
        serial_write("VANTAOS_AHCI_REJECT_GLOBAL_UNMAP\n");
        if (!(command & 0x0002U))
            pci_write_config16(pci, 0x04U, command);
        return 0;
    }
    global = 0;

#ifdef AHCI_TEST_DISCOVERY_ONLY
    if (!(command & 0x0002U) &&
        (!pci_write_config16(pci, 0x04U, command) ||
         pci_read_config16(pci, 0x04U) != command))
        return 0;
    return 2;

fail_unmap_global:
    mmio_unmap_region((void*)global, (size_t)AHCI_ABAR_PROBE_SIZE);
    global = 0;
fail_restore:
    if (!(command & 0x0002U))
        pci_write_config16(pci, 0x04U, command);
    return 0;
#else
    full = (volatile uint8_t*)mmio_map_region(bar, (size_t)required_span);
    if (!full)
    {
        serial_write("VANTAOS_AHCI_REJECT_FULL_MMIO\n");
        goto fail_restore;
    }

    *controller = (ahci_controller_t){0};
    controller->pci = pci;
    controller->registers = full;
    controller->cap = cap;
    controller->cap2 = cap2;
    controller->implemented_ports = ports;
    controller->port_count = port_count;

    if (!ahci_firmware_handoff(controller))
    {
        serial_write("VANTAOS_AHCI_REJECT_FIRMWARE_HANDOFF\n");
        goto fail_unmap_full;
    }

    /*
     * Without BOHC, an already-enabled bus master has no safe ownership
     * transfer mechanism. Refuse rather than reset or steal a live HBA.
     */
    if (!(cap2 & AHCI_CAP2_BOH) && (command & 0x0004U))
        serial_write("VANTAOS_AHCI_HANDOFF_NO_BOH_REQUIRES_ENGINE_QUIESCE\n");

    ghc = ahci_read32(full, AHCI_REG_GHC);
    if (ghc == UINT32_MAX)
    {
        serial_write("VANTAOS_AHCI_REJECT_GHC_READ\n");
        goto fail_unmap_full;
    }
    ahci_write32(full, AHCI_REG_GHC,
                 (ghc | AHCI_GHC_AE) & ~AHCI_GHC_IE);
    if (!(ahci_read32(full, AHCI_REG_GHC) & AHCI_GHC_AE))
    {
        serial_write("VANTAOS_AHCI_REJECT_ENABLE\n");
        goto fail_unmap_full;
    }
    if (!ahci_stop_all_ports(controller))
    {
        if ((pci_read_config16(pci, 0x04U) & 0x0004U) &&
            !pci_disable_bus_mastering(pci))
        {
            serial_write("VANTAOS_AHCI_DMA_RETAINED_HANDOFF_FAIL\n");
            return -1;
        }
        serial_write("VANTAOS_AHCI_REJECT_PORT_QUIESCE\n");
        goto fail_unmap_full;
    }

    if ((pci_read_config16(pci, 0x04U) & 0x0004U) &&
        !pci_disable_bus_mastering(pci))
    {
        serial_write("VANTAOS_AHCI_REJECT_BUSMASTER_DISABLE\n");
        goto fail_unmap_full;
    }

    /*
     * With BOH, firmware ownership was explicitly transferred and a clean
     * HBA reset is appropriate. Without BOH, we cannot negotiate ownership;
     * after proving every port engine quiescent and disabling PCI bus
     * mastering, preserve the controller's live PHY state instead of
     * resetting it underneath attached devices.
     */
    if (cap2 & AHCI_CAP2_BOH)
    {
        if (!ahci_reset_controller(controller))
        {
            serial_write("VANTAOS_AHCI_REJECT_HBA_RESET\n");
            goto fail_unmap_full;
        }
    }
    else
    {
        serial_write("VANTAOS_AHCI_HBA_RESET_SKIPPED_NO_BOH_QUIESCED\n");
    }

    return 1;

fail_unmap_global:
    mmio_unmap_region((void*)global, (size_t)AHCI_ABAR_PROBE_SIZE);
    global = 0;
fail_restore:
    if (!(command & 0x0002U))
        pci_write_config16(pci, 0x04U, command);
    return 0;
fail_unmap_full:
    if (full)
        mmio_unmap_region((void*)full, (size_t)required_span);
    if (!(command & 0x0002U))
        pci_write_config16(pci, 0x04U, command);
    return 0;
#endif
}

static int ahci_initialize_controller(ahci_controller_t* controller)
{
    uint32_t found = 0U;
    int unsafe_port = 0;
    ahci_log_hex32("VANTAOS_AHCI_CAP=", controller->cap);
    ahci_log_hex32("VANTAOS_AHCI_PI=", controller->implemented_ports);
    for (uint32_t i = 0U; i < controller->port_count; ++i)
    {
        if (!(controller->implemented_ports & (1U << i)))
            continue;
        uint32_t port_base = AHCI_PORT_BASE + i * AHCI_PORT_SIZE;
        uint32_t initial_status = ahci_read32(controller->registers,
                                               port_base + AHCI_PORT_SSTS);
        uint32_t initial_command = ahci_read32(controller->registers,
                                               port_base + AHCI_PORT_CMD);
        uint32_t initial_signature = ahci_read32(controller->registers,
                                                  port_base + AHCI_PORT_SIG);
        if (i == 0U)
        {
            ahci_log_hex32("VANTAOS_AHCI_PORT0_SSTS_BEFORE=", initial_status);
            ahci_log_hex32("VANTAOS_AHCI_PORT0_CMD_BEFORE=", initial_command);
            ahci_log_hex32("VANTAOS_AHCI_PORT0_SIG_BEFORE=", initial_signature);
        }
        if (!ahci_port_link_ready(controller, i))
        {
            if (i == 0U)
                ahci_log_hex32("VANTAOS_AHCI_PORT0_SSTS_AFTER_LINK=",
                    ahci_read32(controller->registers,
                                port_base + AHCI_PORT_SSTS));
            continue;
        }
        uint32_t signature = ahci_read32(controller->registers,
            port_base + AHCI_PORT_SIG);
        if (signature != AHCI_SIG_ATA)
        {
            if (i == 0U)
                ahci_log_hex32("VANTAOS_AHCI_PORT0_SIGNATURE_REJECTED=", signature);
            continue;
        }
        if (found >= AHCI_MAX_PORTS)
            break;
        int started = ahci_start_port(controller, i, &controller->ports[i]);
        if (started < 0)
        {
            if (i == 0U)
                serial_write("VANTAOS_AHCI_PORT0_START_QUARANTINED\n");
            unsafe_port = 1;
            break;
        }
        if (started > 0)
        {
            if (i == 0U)
                serial_write("VANTAOS_AHCI_PORT0_DMA_PREPARED\n");
            ++found;
        }
        else if (i == 0U)
            serial_write("VANTAOS_AHCI_PORT0_START_REJECTED\n");
    }

    if (unsafe_port)
    {
        /* PCI bus mastering is still disabled. Retain uncertain DMA pages. */
        for (uint32_t i = 0U; i < controller->port_count; ++i)
        {
            ahci_port_t* port = &controller->ports[i];
            if (port->command_list.virtual_address && !port->failed)
            {
                if (ahci_stop_port(port))
                    ahci_release_port_dma(port);
                else
                    port->failed = 1U;
            }
        }
        return -1;
    }

    if (found == 0U)
        return 1;

    /* All per-port DMA allocations and engine programming precede PCI BM. */
    serial_write("VANTAOS_AHCI_BUSMASTER_ENABLE_BEGIN\n");
    if (!pci_enable_bus_mastering(controller->pci))
    {
        int bus_master_cleared = pci_disable_bus_mastering(controller->pci);
        int all_stopped = 1;
        for (uint32_t i = 0U; i < controller->port_count; ++i)
        {
            ahci_port_t* port = &controller->ports[i];
            if (port->command_list.virtual_address && !port->failed)
            {
                if (ahci_stop_port(port))
                    ahci_release_port_dma(port);
                else
                    all_stopped = 0;
            }
        }
        if (!bus_master_cleared || !all_stopped)
        {
            serial_write("VANTAOS_AHCI_DMA_RETAINED_BM_FAIL\n");
            return -1;
        }
        return 0;
    }
    controller->bus_master_enabled = 1U;
    serial_write("VANTAOS_AHCI_BUSMASTER_ENABLED\n");

    /*
     * Do not start PxCMD.FRE/ST while PCI command.BME is clear. Some HBAs
     * attempt their first DMA fetch immediately when the engine starts and
     * do not retry it merely because bus mastering is enabled afterwards.
     */
    for (uint32_t i = 0U; i < controller->port_count; ++i)
    {
        ahci_port_t* port = &controller->ports[i];
        if (!port->command_list.virtual_address || port->failed)
            continue;
        int started = ahci_start_port_engine(controller, port);
        if (started < 0)
        {
            serial_write("VANTAOS_AHCI_DMA_RETAINED_ENGINE_START_FAIL\n");
            return -1;
        }
        if (started > 0 && i == 0U)
            serial_write("VANTAOS_AHCI_PORT0_ENGINE_STARTED\n");
    }

    for (uint32_t i = 0U; i < controller->port_count; ++i)
    {
        ahci_port_t* port = &controller->ports[i];
        if (!port->command_list.virtual_address || port->failed)
            continue;
        port->online = 1U;
        if (i == 0U)
            serial_write("VANTAOS_AHCI_IDENTIFY_BEGIN\n");
        if (!ahci_identify(port))
        {
            port->online = 0U;
            port->failed = 1U;
            if (ahci_stop_port(port))
                ahci_release_port_dma(port);
            else
                serial_write("VANTAOS_AHCI_DMA_RETAINED_IDENTIFY_FAIL\n");
            serial_write("VANTAOS_AHCI_IDENTIFY_REJECTED\n");
            continue;
        }

        serial_write("VANTAOS_AHCI_IDENTIFY_OK\n");
        port->block.sector_count = port->sector_count;
        port->block.sector_size = AHCI_SECTOR_SIZE;
        port->block.flags = BLOCK_DEVICE_TRANSPORT_AHCI |
            (port->supports_flush ? 0U : BLOCK_DEVICE_READ_ONLY);
        port->block.ops = &ahci_block_ops;
        port->block.driver_data = port;
        port->block.parent_device = (device_t*)&controller->pci->core;
        if (block_device_register_disk(&port->block) != BLOCK_STATUS_OK)
        {
            port->online = 0U;
            port->failed = 1U;
            if (ahci_stop_port(port))
                ahci_release_port_dma(port);
            else
                serial_write("VANTAOS_AHCI_DMA_RETAINED_REGISTER_FAIL\n");
            serial_write("VANTAOS_AHCI_BLOCK_REGISTER_FAIL\n");
            continue;
        }
        serial_write("VANTAOS_AHCI_PORT_ONLINE\n");
    }
    controller->initialized = 1U;
    return 1;
}

void ahci_initialize(void)
{
    if (initialized)
        return;
    initialized = 1;

    int index = -1;
    while ((index = pci_find_class(AHCI_PCI_CLASS, AHCI_PCI_SUBCLASS,
                                   AHCI_PCI_PROG_IF, index + 1)) >= 0)
    {
        const struct pci_device* pci = pci_get_device(index);
        if (!pci || controller_count >=
            sizeof(controllers) / sizeof(controllers[0]))
            continue;

        ahci_controller_t* controller = &controllers[controller_count];
        int prepared = ahci_prepare_controller(pci, controller);
#ifdef AHCI_TEST_DISCOVERY_ONLY
        if (prepared == 2)
            serial_write("VANTAOS_AHCI_CONTROLLER_DISCOVERED_READ_ONLY\n");
        else
            serial_write("VANTAOS_AHCI_CONTROLLER_PROBE_REJECTED\n");
#else
        if (prepared < 0)
        {
            /* Keep the MMIO mapping and all uncertain DMA allocations pinned. */
            ++controller_count;
            serial_write("VANTAOS_AHCI_CONTROLLER_QUARANTINED\n");
            continue;
        }
        if (!prepared)
        {
            serial_write("VANTAOS_AHCI_CONTROLLER_REJECTED\n");
            continue;
        }
        int initialized_controller = ahci_initialize_controller(controller);
        if (initialized_controller < 0)
        {
            ++controller_count;
            serial_write("VANTAOS_AHCI_CONTROLLER_QUARANTINED\n");
            continue;
        }
        if (!initialized_controller)
        {
            serial_write("VANTAOS_AHCI_CONTROLLER_INIT_FAIL\n");
            mmio_unmap_region((void*)controller->registers,
                (size_t)(AHCI_PORT_BASE +
                         controller->port_count * AHCI_PORT_SIZE));
            continue;
        }
        ++controller_count;
        serial_write("VANTAOS_AHCI_CONTROLLER_READY\n");
#endif
    }
}
