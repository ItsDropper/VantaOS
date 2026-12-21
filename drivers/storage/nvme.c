/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "nvme.h"
#include "apic.h"
#include "device_irq.h"
#include "block_device.h"
#include "heap.h"
#include "dma.h"
#include "mmio.h"
#include "pci.h"
#include "paging.h"
#include "serial.h"
#include "spinlock.h"
#include "storage_driver.h"
#include "timer.h"
#include "nvme_timeout.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define NVME_CLASS 0x01U
#define NVME_SUBCLASS 0x08U
#define NVME_PROGIF 0x02U
#define NVME_MAX_CONTROLLERS 4U
#define NVME_MAX_NAMESPACES 16U
#define NVME_QUEUE_DEPTH 64U
#define NVME_PAGE_SIZE 4096U
#define NVME_REGISTERS_SIZE 4096U
#define NVME_WAIT_LIMIT 10000000U
#define NVME_COMMAND_TIMEOUT_MS 30000U
#define NVME_CSTS_RDY 0x01U
#define NVME_CSTS_CFS 0x02U
#define NVME_CC_EN 0x01U
#define NVME_ADMIN_IDENTIFY 0x06U
#define NVME_ADMIN_CREATE_IO_CQ 0x05U
#define NVME_ADMIN_CREATE_IO_SQ 0x01U
#define NVME_IO_FLUSH 0x00U
#define NVME_IO_WRITE 0x01U
#define NVME_IO_READ 0x02U
#define NVME_CNS_NAMESPACE 0U
#define NVME_CNS_CONTROLLER 1U
#define NVME_CNS_ACTIVE_NAMESPACES 2U

typedef struct __attribute__((packed)) {
    uint8_t opcode;
    uint8_t flags;
    uint16_t command_id;
    uint32_t namespace_id;
    uint64_t reserved2;
    uint64_t metadata_pointer;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t command_dword10;
    uint32_t command_dword11;
    uint32_t command_dword12;
    uint32_t command_dword13;
    uint32_t command_dword14;
    uint32_t command_dword15;
} nvme_command_t;

typedef struct __attribute__((packed)) {
    uint32_t result;
    uint32_t reserved;
    uint16_t submission_head;
    uint16_t submission_id;
    uint16_t command_id;
    uint16_t status_phase;
} nvme_completion_t;
typedef char nvme_command_must_be_64_bytes[(sizeof(nvme_command_t) == 64U) ? 1 : -1];
typedef char nvme_completion_must_be_16_bytes[(sizeof(nvme_completion_t) == 16U) ? 1 : -1];

#define NVME_IO_SLOTS 8U
#define NVME_MAX_TRANSFER_PAGES 16U

typedef struct {
    dma_page_t pages[NVME_MAX_TRANSFER_PAGES];
    dma_page_t prp_list;
    uint64_t lba;
    uint32_t sector_count;
    size_t byte_offset;
    uint16_t command_id;
    uint8_t page_count;
    uint8_t direct;
    uint8_t active;
    uint8_t completed;
    uint8_t success;
} nvme_io_slot_t;

typedef struct {
    dma_page_t admin_submission;
    dma_page_t admin_completion;
    dma_page_t io_submission;
    dma_page_t io_completion;
    dma_page_t identify;
    nvme_io_slot_t io_slots[NVME_IO_SLOTS];
    volatile uint8_t* registers;
    const struct pci_device* pci_device;
    volatile uint32_t* admin_submission_doorbell;
    volatile uint32_t* admin_completion_doorbell;
    volatile uint32_t* io_submission_doorbell;
    volatile uint32_t* io_completion_doorbell;
    uint64_t capacity_sectors;
    uint64_t doorbell_stride;
    uint32_t namespace_count;
    uint32_t controller_index;
    uint32_t max_transfer_pages;
    uint32_t timeout_ms;
    uint16_t queue_depth;
    uint64_t direct_dma_commands;
    uint64_t bounce_dma_commands;
    uint16_t admin_tail;
    uint16_t admin_head;
    uint16_t io_tail;
    uint16_t io_head;
    uint16_t next_command_id;
    uint8_t admin_phase;
    uint8_t io_phase;
    uint8_t initialized;
    uint8_t failed;
    uint8_t io_queue_ready;
    uint8_t irq_vector;
    uint8_t irq_registered;
    uint8_t msi_enabled;
    uint8_t io_transfer_busy; /* single-flight gate; never acquired by the ISR */
    uint8_t sync_waiter_active;
    uint8_t sync_waiter_completed;
    uint8_t sync_waiter_success;
    uint16_t sync_waiter_command_id;
    uint32_t sync_waiter_result;
    uint64_t io_irq_count;
    uint64_t io_irq_completion_count;
    uint64_t io_completion_count;
#ifdef VANTAOS_SELF_TEST
    uint8_t selftest_force_io_timeout;
#endif
    spinlock_t io_lock;
} nvme_controller_t;

typedef struct {
    block_device_t block;
    nvme_controller_t* controller;
    uint32_t namespace_id;
    uint64_t sector_count;
    uint32_t sector_size;
    uint8_t used;
} nvme_namespace_t;

static nvme_controller_t controllers[NVME_MAX_CONTROLLERS];
static nvme_namespace_t namespaces[NVME_MAX_NAMESPACES];
static uint32_t controller_count;
static uint32_t namespace_count;
static uint8_t driver_registered;

/* Current x86 DMA backend is identity-mapped and capped below 4 GiB. */
static const dma_device_t nvme_dma_device = {
    .dma_mask = 0xFFFFFFFFULL,
    .address_bits = 32U,
    .alignment = NVME_PAGE_SIZE,
    .boundary = 0U
};

static void nvme_restore_pci_command(const struct pci_device* pci,
                                        uint16_t saved_command)
{
    if (pci_read_config16(pci, 0x04U) == saved_command)
        return;
    if (!pci_write_config16(pci, 0x04U, saved_command) ||
        pci_read_config16(pci, 0x04U) != saved_command)
        serial_write("VANTAOS_NVME_PCI_COMMAND_RESTORE_FAIL\n");
}

static inline uint32_t mmio_read32(volatile uint8_t* base, uint32_t offset)
{
    return *(volatile uint32_t*)(base + offset);
}

static inline uint64_t mmio_read64(volatile uint8_t* base, uint32_t offset)
{
    return *(volatile uint64_t*)(base + offset);
}

static inline void mmio_write32(volatile uint8_t* base, uint32_t offset,
                                uint32_t value)
{
    *(volatile uint32_t*)(base + offset) = value;
    __asm__ volatile ("" ::: "memory");
}

static inline void mmio_write64(volatile uint8_t* base, uint32_t offset,
                                uint64_t value)
{
    *(volatile uint64_t*)(base + offset) = value;
    __asm__ volatile ("" ::: "memory");
}

static int nvme_wait_deadline_expired(uint64_t start_ms,
                                        uint32_t timeout_ms,
                                        uint64_t* last_ms,
                                        uint32_t* stalled_spins);

static int wait_ready(nvme_controller_t* c, int ready)
{
    const uint64_t start_ms = timer_get_monotonic_ms();
    uint64_t last_ms = start_ms;
    uint32_t stalled_spins = 0U;
    const uint32_t timeout_ms = c->timeout_ms ? c->timeout_ms :
                               NVME_TIMEOUT_DEFAULT_MS;

    for (;;) {
        uint32_t status = mmio_read32(c->registers, 0x1CU);
        int is_ready = (status & NVME_CSTS_RDY) != 0U;

        /*
         * A fatal-status controller can still complete shutdown. Ignore CFS
         * while waiting for RDY=0, but never accept RDY=1 with CFS asserted.
         */
        if (is_ready == (ready != 0)) {
            if (!ready || !(status & NVME_CSTS_CFS))
                return 1;
        }
        if (ready && (status & NVME_CSTS_CFS))
            return 0;
        if (nvme_wait_deadline_expired(start_ms, timeout_ms,
                                       &last_ms, &stalled_spins))
            break;
        __asm__ volatile ("pause");
    }
    return 0;
}

static int nvme_wait_deadline_expired(uint64_t start_ms,
                                        uint32_t timeout_ms,
                                        uint64_t* last_ms,
                                        uint32_t* stalled_spins)
{
    uint64_t now_ms = timer_get_monotonic_ms();
    if (nvme_timeout_expired(start_ms, now_ms, timeout_ms))
        return 1;

    /*
     * A timer source may stop after initialization. Keep a bounded fallback
     * so a dead monotonic clock cannot turn a controller wait into an infinite
     * loop. The fallback is only used while the reported clock is unchanged.
     */
    if (now_ms == *last_ms) {
        if (++(*stalled_spins) >= NVME_WAIT_LIMIT)
            return 1;
    } else {
        *last_ms = now_ms;
        *stalled_spins = 0U;
    }
    return 0;
}

static int allocate_controller_memory(nvme_controller_t* c)
{
    if (!dma_alloc_page_for_device(&nvme_dma_device, &c->admin_submission)) return 0;
    if (!dma_alloc_page_for_device(&nvme_dma_device, &c->admin_completion)) return 0;
    if (!dma_alloc_page_for_device(&nvme_dma_device, &c->io_submission)) return 0;
    if (!dma_alloc_page_for_device(&nvme_dma_device, &c->io_completion)) return 0;
    if (!dma_alloc_page_for_device(&nvme_dma_device, &c->identify)) return 0;
    for (uint32_t slot = 0; slot < NVME_IO_SLOTS; ++slot) {
        nvme_io_slot_t* io = &c->io_slots[slot];
        if (!dma_alloc_page_for_device(&nvme_dma_device, &io->prp_list)) return 0;
        for (uint32_t page = 0; page < NVME_MAX_TRANSFER_PAGES; ++page)
            if (!dma_alloc_page_for_device(&nvme_dma_device, &io->pages[page])) return 0;
    }
    c->max_transfer_pages = NVME_MAX_TRANSFER_PAGES;
    return 1;
}

static void free_controller_memory(nvme_controller_t* c)
{
    for (uint32_t slot = 0; slot < NVME_IO_SLOTS; ++slot) {
        nvme_io_slot_t* io = &c->io_slots[slot];
        for (uint32_t page = 0; page < NVME_MAX_TRANSFER_PAGES; ++page)
            dma_free_page(&io->pages[page]);
        dma_free_page(&io->prp_list);
    }
    dma_free_page(&c->identify);
    dma_free_page(&c->io_completion);
    dma_free_page(&c->io_submission);
    dma_free_page(&c->admin_completion);
    dma_free_page(&c->admin_submission);
}

static int wait_completion(nvme_controller_t* c, int admin,
                           uint16_t command_id, uint32_t* result)
{
    volatile nvme_completion_t* queue = (volatile nvme_completion_t*)
        (admin ? c->admin_completion.virtual_address :
                 c->io_completion.virtual_address);
    uint16_t* head = admin ? &c->admin_head : &c->io_head;
    uint8_t* phase = admin ? &c->admin_phase : &c->io_phase;
    volatile uint32_t* doorbell = admin ? c->admin_completion_doorbell :
                                          c->io_completion_doorbell;

    const uint64_t start_ms = timer_get_monotonic_ms();
    uint64_t last_ms = start_ms;
    uint32_t stalled_spins = 0U;
    const uint32_t timeout_ms = NVME_COMMAND_TIMEOUT_MS;
    for (;;) {
        if (nvme_wait_deadline_expired(start_ms, timeout_ms,
                                       &last_ms, &stalled_spins))
            break;

        nvme_completion_t completion;
        uint16_t status_phase = queue[*head].status_phase;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((status_phase & 1U) == *phase) {
            completion.result = queue[*head].result;
            completion.reserved = queue[*head].reserved;
            completion.submission_head = queue[*head].submission_head;
            completion.submission_id = queue[*head].submission_id;
            completion.command_id = queue[*head].command_id;
            completion.status_phase = status_phase;
            if (completion.command_id != command_id) {
                c->failed = 1U;
                return 0;
            }
            if (result)
                *result = completion.result;
            uint16_t status = completion.status_phase >> 1U;
            *head = (uint16_t)((*head + 1U) % c->queue_depth);
            if (*head == 0U)
                *phase ^= 1U;
            *doorbell = *head;
            __asm__ volatile ("" ::: "memory");
            if (status != 0U) {
                serial_write("VANTAOS_NVME_COMMAND_STATUS_ERROR\n");
                return 0;
            }
            return 1;
        }
        if (c->failed || (mmio_read32(c->registers, 0x1CU) & NVME_CSTS_CFS)) {
            c->failed = 1U;
            return 0;
        }
        __asm__ volatile ("pause");
    }
    c->failed = 1U;
    serial_write(admin ? "VANTAOS_NVME_ADMIN_TIMEOUT\n" :
                         "VANTAOS_NVME_IO_TIMEOUT\n");
    return 0;
}


/*
 * Drain the shared I/O completion queue. The caller holds io_lock; this routine
 * is used by both the hard-IRQ path and the bounded polling fallback.
 */
static uint32_t nvme_drain_io_completions_locked(nvme_controller_t* c)
{
    volatile nvme_completion_t* queue;
    uint32_t processed=0U;
    if(!c||!c->io_queue_ready||!c->io_completion.virtual_address)
        return 0U;
    queue=(volatile nvme_completion_t*)c->io_completion.virtual_address;
    for(;;) {
        nvme_completion_t completion;
        uint16_t status_phase=queue[c->io_head].status_phase;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if((status_phase&1U)!=c->io_phase)
            break;
        completion.result=queue[c->io_head].result;
        completion.reserved=queue[c->io_head].reserved;
        completion.submission_head=queue[c->io_head].submission_head;
        completion.submission_id=queue[c->io_head].submission_id;
        completion.command_id=queue[c->io_head].command_id;
        completion.status_phase=status_phase;

        nvme_io_slot_t* found=0;
        for(uint32_t i=0U;i<NVME_IO_SLOTS;i++) {
            nvme_io_slot_t* candidate=&c->io_slots[i];
            if(candidate->active&&
               !__atomic_load_n(&candidate->completed,__ATOMIC_ACQUIRE)&&
               candidate->command_id==completion.command_id) {
                found=candidate;
                break;
            }
        }
        const uint16_t status=(uint16_t)(completion.status_phase>>1U);
        if(found) {
            __atomic_store_n(&found->success,(uint8_t)(status==0U),
                             __ATOMIC_RELAXED);
            __atomic_store_n(&found->completed,1U,__ATOMIC_RELEASE);
        } else if(c->sync_waiter_active&&
                  c->sync_waiter_command_id==completion.command_id) {
            __atomic_store_n(&c->sync_waiter_result,completion.result,
                             __ATOMIC_RELAXED);
            __atomic_store_n(&c->sync_waiter_success,
                             (uint8_t)(status==0U),__ATOMIC_RELAXED);
            __atomic_store_n(&c->sync_waiter_completed,1U,__ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
            break;
        }

        c->io_head=(uint16_t)((c->io_head+1U)%c->queue_depth);
        if(c->io_head==0U)c->io_phase^=1U;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *c->io_completion_doorbell=c->io_head;
        ++processed;
    }
    if(processed)
        __atomic_add_fetch(&c->io_completion_count,processed,__ATOMIC_RELAXED);
    return processed;
}

static uint32_t nvme_drain_io_completions(nvme_controller_t* c)
{
    uint64_t flags;
    uint32_t processed;
    if(!c)return 0U;
    flags=spinlock_lock_irqsave(&c->io_lock);
    processed=nvme_drain_io_completions_locked(c);
    spinlock_unlock_irqrestore(&c->io_lock,flags);
    return processed;
}

static void nvme_irq_handler(uint8_t vector,void* context)
{
    nvme_controller_t* c=(nvme_controller_t*)context;
    uint64_t flags;
    (void)vector;
    if(!c||!c->initialized||!c->io_queue_ready||!c->msi_enabled)
        return;
    __atomic_add_fetch(&c->io_irq_count,1U,__ATOMIC_RELAXED);
    /*
     * Never spin in hard-IRQ context. If submission/recovery briefly owns the
     * queue lock, the process-side timeout/timer path drains the same CQ later.
     */
    if(!spinlock_try_lock_irqsave(&c->io_lock,&flags))
        return;
    uint32_t processed=nvme_drain_io_completions_locked(c);
    if(processed)
        __atomic_add_fetch(&c->io_irq_completion_count,processed,
                           __ATOMIC_RELAXED);
    spinlock_unlock_irqrestore(&c->io_lock,flags);
}

static int nvme_configure_irq(nvme_controller_t* c)
{
    uint8_t vector=0U;
    if(!c||!c->pci_device)
        return 0;
    if(!c->irq_registered) {
        if(!device_irq_vector_claim(&vector))
            return 0;
        if(!device_irq_vector_register(vector,nvme_irq_handler,c)) {
            (void)device_irq_vector_release(vector);
            return 0;
        }
        c->irq_vector=vector;
        c->irq_registered=1U;
    }
    if(!pci_enable_msi(c->pci_device,c->irq_vector,apic_get_bsp_id())) {
        c->msi_enabled=0U;
        if(device_irq_vector_release(c->irq_vector))
            c->irq_registered=0U;
        return 0;
    }
    c->msi_enabled=1U;
    serial_write("VANTAOS_NVME_MSI_ENABLED\n");
    return 1;
}

static int nvme_disable_irq(nvme_controller_t* c)
{
    if(!c)return 0;
    if(c->msi_enabled) {
        if(!pci_disable_msi(c->pci_device))
            return 0;
        c->msi_enabled=0U;
    }
    return 1;
}

/* Call only after CSTS.RDY=0 proves the controller can no longer DMA or IRQ. */
static int nvme_release_irq(nvme_controller_t* c)
{
    if(!c||!nvme_disable_irq(c))
        return 0;
    if(c->irq_registered) {
        if(!device_irq_vector_release(c->irq_vector))
            return 0;
        c->irq_registered=0U;
    }
    return 1;
}

static void nvme_transfer_lock(nvme_controller_t* c)
{
    for(;;) {
        if(!__atomic_exchange_n(&c->io_transfer_busy,(uint8_t)1U,__ATOMIC_ACQUIRE))
            return;
        uint64_t flags;
        __asm__ volatile("pushfq; popq %0":"=r"(flags)::"memory","cc");
        if(flags&(1ULL<<9U))
            __asm__ volatile("sti; hlt":::"memory");
        else
            __asm__ volatile("pause":::"memory");
    }
}

static void nvme_transfer_unlock(nvme_controller_t* c)
{
    __atomic_store_n(&c->io_transfer_busy,(uint8_t)0U,__ATOMIC_RELEASE);
}

static int submit_command(nvme_controller_t* c, int admin,
                          nvme_command_t* command, uint32_t* result)
{
    if (!c || !command || !c->initialized || c->failed) return 0;
    volatile nvme_command_t* queue = (volatile nvme_command_t*)
        (admin ? c->admin_submission.virtual_address :
                 c->io_submission.virtual_address);
    uint16_t* tail = admin ? &c->admin_tail : &c->io_tail;
    volatile uint32_t* doorbell = admin ? c->admin_submission_doorbell :
                                          c->io_submission_doorbell;
    uint16_t id = ++c->next_command_id;
    if (id == 0) id = ++c->next_command_id;
    command->command_id = id;
    queue[*tail] = *command;
    *tail = (uint16_t)((*tail + 1U) % c->queue_depth);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *doorbell = *tail;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return wait_completion(c, admin, id, result);
}

/*
 * Recover a failed controller only after CC.EN is cleared and CSTS.RDY reaches
 * zero. RDY=0 is the DMA-quiescence boundary: until then every queue and PRP
 * page remains allocated and untouched. Namespace objects remain registered;
 * the same queue IDs are recreated before the controller is made available.
 */

static int nvme_recover_controller(nvme_controller_t* c)
{
    if(!c||!c->registers||c->queue_depth<2U||
       !c->admin_submission.virtual_address||
       !c->admin_completion.virtual_address||
       !c->io_submission.virtual_address||
       !c->io_completion.virtual_address)
        return 0;

    __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
    c->initialized=0U;
    c->io_queue_ready=0U;
    if(!nvme_disable_irq(c)) {
        serial_write("VANTAOS_NVME_RECOVERY_MSI_DISABLE_FAIL\n");
        return 0;
    }
    uint32_t cc=mmio_read32(c->registers,0x14U);
    if(cc&NVME_CC_EN)
        mmio_write32(c->registers,0x14U,cc&~NVME_CC_EN);
    if(!wait_ready(c,0)) {
        serial_write("VANTAOS_NVME_RECOVERY_QUIESCE_TIMEOUT\n");
        return 0;
    }

    memset(c->admin_submission.virtual_address,0,NVME_PAGE_SIZE);
    memset(c->admin_completion.virtual_address,0,NVME_PAGE_SIZE);
    memset(c->io_submission.virtual_address,0,NVME_PAGE_SIZE);
    memset(c->io_completion.virtual_address,0,NVME_PAGE_SIZE);
    c->admin_tail=0U;
    c->admin_head=0U;
    c->admin_phase=1U;
    c->io_tail=0U;
    c->io_head=0U;
    c->io_phase=1U;
    c->next_command_id=0U;
    c->sync_waiter_active=0U;
    c->sync_waiter_completed=0U;
    c->sync_waiter_success=0U;
    c->sync_waiter_command_id=0U;
    c->sync_waiter_result=0U;
    for(uint32_t i=0U;i<NVME_IO_SLOTS;i++) {
        c->io_slots[i].active=0U;
        c->io_slots[i].completed=0U;
        c->io_slots[i].success=0U;
        c->io_slots[i].direct=0U;
        c->io_slots[i].page_count=0U;
    }

    mmio_write32(c->registers,0x24U,
        ((uint32_t)(c->queue_depth-1U)<<16)|
        (uint32_t)(c->queue_depth-1U));
    mmio_write64(c->registers,0x28U,c->admin_submission.physical_address);
    mmio_write64(c->registers,0x30U,c->admin_completion.physical_address);
    *c->admin_submission_doorbell=0U;
    *c->admin_completion_doorbell=0U;
    *c->io_submission_doorbell=0U;
    *c->io_completion_doorbell=0U;

    c->initialized=1U;
    mmio_write32(c->registers,0x14U,
                 NVME_CC_EN|(6U<<16)|(4U<<20));
    if(!wait_ready(c,1))
        goto failed;
    __atomic_store_n(&c->failed,0U,__ATOMIC_RELEASE);

    /* Handler/vector is ready before the CQ advertises interrupt delivery. */
    (void)nvme_configure_irq(c);
    nvme_command_t create_cq={0};
    create_cq.opcode=NVME_ADMIN_CREATE_IO_CQ;
    create_cq.prp1=c->io_completion.physical_address;
    create_cq.command_dword10=
        1U|((uint32_t)(c->queue_depth-1U)<<16);
    create_cq.command_dword11=1U;
    if(c->msi_enabled)
        create_cq.command_dword11|=(1U<<1)|((uint32_t)c->irq_vector<<16);
    if(!submit_command(c,1,&create_cq,0))
        goto failed;

    nvme_command_t create_sq={0};
    create_sq.opcode=NVME_ADMIN_CREATE_IO_SQ;
    create_sq.prp1=c->io_submission.physical_address;
    create_sq.command_dword10=
        1U|((uint32_t)(c->queue_depth-1U)<<16);
    create_sq.command_dword11=1U|(1U<<16);
    if(!submit_command(c,1,&create_sq,0))
        goto failed;

    c->io_queue_ready=1U;
    __atomic_store_n(&c->failed,0U,__ATOMIC_RELEASE);
    serial_write("VANTAOS_NVME_QUEUE_RECOVERY_OK\n");
    return 1;

failed:
    __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
    c->initialized=0U;
    c->io_queue_ready=0U;
    (void)nvme_disable_irq(c);
    mmio_write32(c->registers,0x14U,0U);
    if(!wait_ready(c,0)) {
        serial_write("VANTAOS_NVME_RECOVERY_DMA_RETAINED\n");
    } else {
        if(!nvme_release_irq(c))
            serial_write("VANTAOS_NVME_IRQ_RELEASE_FAIL\n");
        serial_write("VANTAOS_NVME_RECOVERY_RESTART_FAIL\n");
    }
    return 0;
}

static int identify(nvme_controller_t* c, uint32_t namespace_id,
                    uint32_t cns)
{
    nvme_command_t command = {0};
    command.opcode = NVME_ADMIN_IDENTIFY;
    command.namespace_id = namespace_id;
    command.prp1 = c->identify.physical_address;
    command.command_dword10 = cns;
    return submit_command(c, 1, &command, 0);
}

static void copy_bytes(void* destination, const void* source, size_t length)
{
    uint8_t* dst = (uint8_t*)destination;
    const uint8_t* src = (const uint8_t*)source;
    for (size_t i = 0; i < length; ++i) dst[i] = src[i];
}

static uint16_t next_io_command_id(nvme_controller_t* c)
{
    uint16_t id = ++c->next_command_id;
    if (id == 0U) id = ++c->next_command_id;
    return id;
}

static int try_direct_dma(nvme_controller_t* c, nvme_io_slot_t* io,
                           uintptr_t virtual_start, size_t bytes, int write,
                           uint64_t* prp1, uint64_t* prp2,
                           uint32_t* page_count_out)
{
    const uint64_t dma_limit = 0x100000000ULL;
    const uintptr_t offset = virtual_start & (NVME_PAGE_SIZE - 1U);
    if (bytes > SIZE_MAX - offset ||
        bytes + offset > SIZE_MAX - (NVME_PAGE_SIZE - 1U))
        return 0;
    uint32_t page_count = (uint32_t)((offset + bytes + NVME_PAGE_SIZE - 1U) /
                                     NVME_PAGE_SIZE);
    if (!page_count || page_count > c->max_transfer_pages ||
        page_count > NVME_MAX_TRANSFER_PAGES)
        return 0;

    uint64_t first = paging_get_physical(virtual_start);
    if (!first || first >= dma_limit || bytes > dma_limit - first ||
        (first & (NVME_PAGE_SIZE - 1U)) != offset)
        return 0;
    uintptr_t first_virtual_page = virtual_start & ~(uintptr_t)(NVME_PAGE_SIZE - 1U);
    uint64_t* list = (uint64_t*)io->prp_list.virtual_address;
    for (uint32_t page = 0; page < NVME_MAX_TRANSFER_PAGES; ++page)
        list[page] = 0U;
    for (uint32_t page = 0; page < page_count; ++page) {
        uintptr_t virtual_page = first_virtual_page +
                                 (uintptr_t)page * NVME_PAGE_SIZE;
        uint64_t page_flags = paging_get_page_flags(virtual_page);
        if (!(page_flags & PAGE_PRESENT) || (!write && !(page_flags & PAGE_WRITE)))
            return 0;
        if (page == 0U) continue;
        uint64_t physical_page = paging_get_physical(virtual_page);
        if (!physical_page || physical_page >= dma_limit ||
            (physical_page & (NVME_PAGE_SIZE - 1U)))
            return 0;
        list[page - 1U] = physical_page;
    }
    *prp1 = first;
    *prp2 = page_count == 2U ? list[0] :
            page_count > 2U ? io->prp_list.physical_address : 0U;
    *page_count_out = page_count;
    return 1;
}

static int prepare_io_command(nvme_controller_t* c, nvme_namespace_t* ns,
                               nvme_io_slot_t* io, uint64_t lba,
                               uint32_t sectors, size_t byte_offset,
                               void* user_buffer, int write)
{
    const size_t bytes = (size_t)sectors * ns->sector_size;
    const uintptr_t virtual_start = (uintptr_t)user_buffer + byte_offset;
    uint64_t prp1 = 0U, prp2 = 0U;
    uint32_t page_count = 0U;
    uint64_t* list = (uint64_t*)io->prp_list.virtual_address;
    for (uint32_t i = 0; i < NVME_MAX_TRANSFER_PAGES; ++i) list[i] = 0U;

    io->direct = (uint8_t)try_direct_dma(c, io, virtual_start, bytes, write,
                                         &prp1, &prp2, &page_count);
    if (io->direct)
        ++c->direct_dma_commands;
    else
        ++c->bounce_dma_commands;
    if (!io->direct) {
        page_count = (uint32_t)((bytes + NVME_PAGE_SIZE - 1U) / NVME_PAGE_SIZE);
        if (!page_count || page_count > NVME_MAX_TRANSFER_PAGES)
            return 0;
        for (uint32_t i = 0; i < NVME_MAX_TRANSFER_PAGES; ++i) list[i] = 0U;
        uint8_t* user = (uint8_t*)user_buffer + byte_offset;
        size_t remaining = bytes;
        for (uint32_t page = 0; page < page_count; ++page) {
            size_t page_bytes = remaining < NVME_PAGE_SIZE ? remaining : NVME_PAGE_SIZE;
            if (write)
                copy_bytes(io->pages[page].virtual_address, user, page_bytes);
            if (page > 0U) list[page - 1U] = io->pages[page].physical_address;
            user += page_bytes;
            remaining -= page_bytes;
        }
        prp1 = io->pages[0].physical_address;
        prp2 = page_count == 2U ? list[0] :
               page_count > 2U ? io->prp_list.physical_address : 0U;
    }

    io->lba = lba;
    io->sector_count = sectors;
    io->byte_offset = byte_offset;
    io->page_count = (uint8_t)page_count;
    io->command_id = next_io_command_id(c);
    io->active = 1U;
    io->completed = 0U;
    io->success = 0U;

    nvme_command_t command = {0};
    command.opcode = write ? NVME_IO_WRITE : NVME_IO_READ;
    command.command_id = io->command_id;
    command.namespace_id = ns->namespace_id;
    command.prp1 = prp1;
    command.prp2 = prp2;
    command.command_dword10 = (uint32_t)lba;
    command.command_dword11 = (uint32_t)(lba >> 32);
    command.command_dword12 = sectors - 1U; /* NLB is zero-based. */

    volatile nvme_command_t* queue =
        (volatile nvme_command_t*)c->io_submission.virtual_address;
    queue[c->io_tail] = command;
    c->io_tail = (uint16_t)((c->io_tail + 1U) % c->queue_depth);
    return 1;
}

static int nvme_io_batch_complete(nvme_controller_t* c,uint32_t pending)
{
    for(uint32_t i=0U;i<pending;i++)
        if(!__atomic_load_n(&c->io_slots[i].completed,__ATOMIC_ACQUIRE))
            return 0;
    return 1;
}

static int nvme_wait_io_batch(nvme_controller_t* c,uint32_t pending,
                              int allow_halt)
{
    const uint64_t start_ms=timer_get_monotonic_ms();
    uint64_t last_ms=start_ms;
    uint32_t stalled_spins=0U;
    if(!c||pending>NVME_IO_SLOTS)
        return 0;
#ifdef VANTAOS_SELF_TEST
    /*
     * Inject a failure after the submission doorbell has been rung. The
     * caller must reset/quiesce before reusing queue or PRP memory.
     */
    if(c->selftest_force_io_timeout) {
        c->selftest_force_io_timeout=0U;
        __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
        serial_write("VANTAOS_NVME_SELFTEST_TIMEOUT_INJECTED\n");
        return 0;
    }
#endif
    while(!nvme_io_batch_complete(c,pending)) {
        if(__atomic_load_n(&c->failed,__ATOMIC_ACQUIRE)||
           (mmio_read32(c->registers,0x1CU)&NVME_CSTS_CFS)) {
            __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
            return 0;
        }
        if(nvme_wait_deadline_expired(start_ms,NVME_COMMAND_TIMEOUT_MS,
                                      &last_ms,&stalled_spins))
            break;
        if(c->msi_enabled&&allow_halt)
            __asm__ volatile("sti; hlt":::"memory");
        else
            __asm__ volatile("pause":::"memory");
        /* Timer wakeups also recover completions if an MSI was coalesced/lost. */
        (void)nvme_drain_io_completions(c);
    }
    if(!nvme_io_batch_complete(c,pending)) {
        __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
        serial_write("VANTAOS_NVME_IO_BATCH_TIMEOUT\n");
        return 0;
    }
    return 1;
}

static int nvme_wait_sync_completion(nvme_controller_t* c,int allow_halt,
                                     uint32_t* result)
{
    const uint64_t start_ms=timer_get_monotonic_ms();
    uint64_t last_ms=start_ms;
    uint32_t stalled_spins=0U;
    while(!__atomic_load_n(&c->sync_waiter_completed,__ATOMIC_ACQUIRE)) {
        if(__atomic_load_n(&c->failed,__ATOMIC_ACQUIRE)||
           (mmio_read32(c->registers,0x1CU)&NVME_CSTS_CFS)) {
            __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
            return 0;
        }
        if(nvme_wait_deadline_expired(start_ms,NVME_COMMAND_TIMEOUT_MS,
                                      &last_ms,&stalled_spins))
            break;
        if(c->msi_enabled&&allow_halt)
            __asm__ volatile("sti; hlt":::"memory");
        else
            __asm__ volatile("pause":::"memory");
        (void)nvme_drain_io_completions(c);
    }
    if(!__atomic_load_n(&c->sync_waiter_completed,__ATOMIC_ACQUIRE)) {
        __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
        serial_write("VANTAOS_NVME_IO_SYNC_TIMEOUT\n");
        return 0;
    }
    if(result)
        *result=__atomic_load_n(&c->sync_waiter_result,__ATOMIC_RELAXED);
    return __atomic_load_n(&c->sync_waiter_success,__ATOMIC_RELAXED)!=0U;
}

static int nvme_submit_io_sync(nvme_controller_t* c,nvme_command_t* command,
                               uint32_t* result)
{
    uint64_t flags;
    volatile nvme_command_t* queue;
    uint16_t id;
    int allow_halt;
    if(!c||!command)
        return 0;
    flags=spinlock_lock_irqsave(&c->io_lock);
    if(!c->initialized||c->failed||!c->io_queue_ready||
       c->sync_waiter_active) {
        spinlock_unlock_irqrestore(&c->io_lock,flags);
        return 0;
    }
    id=next_io_command_id(c);
    command->command_id=id;
    c->sync_waiter_command_id=id;
    c->sync_waiter_result=0U;
    c->sync_waiter_success=0U;
    c->sync_waiter_completed=0U;
    c->sync_waiter_active=1U;
    queue=(volatile nvme_command_t*)c->io_submission.virtual_address;
    queue[c->io_tail]=*command;
    c->io_tail=(uint16_t)((c->io_tail+1U)%c->queue_depth);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *c->io_submission_doorbell=c->io_tail;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    allow_halt=(flags&(1ULL<<9U))!=0U;
    spinlock_unlock_irqrestore(&c->io_lock,flags);

    int completed=nvme_wait_sync_completion(c,allow_halt,result);
    flags=spinlock_lock_irqsave(&c->io_lock);
    c->sync_waiter_active=0U;
    c->sync_waiter_command_id=0U;
    c->sync_waiter_completed=0U;
    c->sync_waiter_success=0U;
    spinlock_unlock_irqrestore(&c->io_lock,flags);
    return completed;
}


static block_status_t namespace_transfer(nvme_namespace_t* ns,uint64_t lba,
                                         uint32_t count,void* buffer,int write)
{
    if(!ns||!ns->used||!buffer||count==0U)
        return BLOCK_STATUS_INVALID;
    nvme_controller_t* c=ns->controller;
    if(!c||!c->initialized)
        return BLOCK_STATUS_NOT_READY;
    if(lba>=ns->sector_count||(uint64_t)count>ns->sector_count-lba)
        return BLOCK_STATUS_OUT_OF_RANGE;
    if((uint64_t)count>UINT32_MAX/ns->sector_size)
        return BLOCK_STATUS_INVALID;
    size_t total_bytes=(size_t)count*ns->sector_size;
    if((uintptr_t)buffer>UINTPTR_MAX-total_bytes)
        return BLOCK_STATUS_INVALID;

    /*
     * Serialize transfers without holding io_lock across device latency.
     * The ISR never takes this gate; it only takes the short queue lock.
     */
    nvme_transfer_lock(c);
    uint64_t flags=spinlock_lock_irqsave(&c->io_lock);
    if(c->failed) {
        int recovered=nvme_recover_controller(c);
        spinlock_unlock_irqrestore(&c->io_lock,flags);
        if(!recovered) {
            nvme_transfer_unlock(c);
            return BLOCK_STATUS_IO_ERROR;
        }
    } else {
        spinlock_unlock_irqrestore(&c->io_lock,flags);
    }

    block_status_t status=BLOCK_STATUS_OK;
    uint32_t transferred=0U;
    uint8_t* user_buffer=(uint8_t*)buffer;
    const uint32_t sectors_per_page=NVME_PAGE_SIZE/ns->sector_size;
    uint32_t fallback_sectors_per_command=c->max_transfer_pages*sectors_per_page;
    if(!fallback_sectors_per_command) {
        nvme_transfer_unlock(c);
        return BLOCK_STATUS_IO_ERROR;
    }

    while(transferred<count) {
        uint32_t pending=0U;
        uint16_t original_tail;
        int allow_halt;
        flags=spinlock_lock_irqsave(&c->io_lock);
        if(c->failed) {
            int recovered=nvme_recover_controller(c);
            spinlock_unlock_irqrestore(&c->io_lock,flags);
            if(!recovered) {
                status=BLOCK_STATUS_IO_ERROR;
                break;
            }
            flags=spinlock_lock_irqsave(&c->io_lock);
        }
        original_tail=c->io_tail;
        for(uint32_t i=0U;i<NVME_IO_SLOTS&&
            i<(uint32_t)(c->queue_depth-1U)&&transferred<count;i++) {
            uint32_t sectors=count-transferred;
            uintptr_t slot_start=(uintptr_t)user_buffer+
                (size_t)transferred*ns->sector_size;
            size_t first_page_offset=slot_start&(NVME_PAGE_SIZE-1U);
            size_t direct_capacity=
                (size_t)c->max_transfer_pages*NVME_PAGE_SIZE-first_page_offset;
            uint32_t direct_sectors=(uint32_t)(direct_capacity/ns->sector_size);
            uint32_t max_sectors=direct_sectors?direct_sectors:
                fallback_sectors_per_command;
            if(max_sectors>fallback_sectors_per_command)
                max_sectors=fallback_sectors_per_command;
            if(sectors>max_sectors)
                sectors=max_sectors;
            if(!prepare_io_command(c,ns,&c->io_slots[i],lba+transferred,
                sectors,(size_t)transferred*ns->sector_size,user_buffer,write)) {
                for(uint32_t j=0U;j<pending;j++) {
                    c->io_slots[j].active=0U;
                    c->io_slots[j].completed=0U;
                    c->io_slots[j].success=0U;
                    c->io_slots[j].direct=0U;
                    c->io_slots[j].page_count=0U;
                }
                c->io_tail=original_tail;
                status=BLOCK_STATUS_IO_ERROR;
                break;
            }
            transferred+=sectors;
            ++pending;
        }
        if(status!=BLOCK_STATUS_OK||pending==0U) {
            spinlock_unlock_irqrestore(&c->io_lock,flags);
            if(status==BLOCK_STATUS_OK)status=BLOCK_STATUS_IO_ERROR;
            break;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *c->io_submission_doorbell=c->io_tail;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        allow_halt=(flags&(1ULL<<9U))!=0U;
        spinlock_unlock_irqrestore(&c->io_lock,flags);

        if(!nvme_wait_io_batch(c,pending,allow_halt)) {
            flags=spinlock_lock_irqsave(&c->io_lock);
            if(c->failed)
                (void)nvme_recover_controller(c);
            spinlock_unlock_irqrestore(&c->io_lock,flags);
            status=BLOCK_STATUS_IO_ERROR;
            break;
        }

        flags=spinlock_lock_irqsave(&c->io_lock);
        for(uint32_t i=0U;i<pending;i++) {
            nvme_io_slot_t* io=&c->io_slots[i];
            if(!__atomic_load_n(&io->success,__ATOMIC_ACQUIRE)) {
                status=BLOCK_STATUS_IO_ERROR;
            } else if(!write&&!io->direct) {
                size_t bytes=(size_t)io->sector_count*ns->sector_size;
                size_t copied=0U;
                uint8_t* destination=user_buffer+io->byte_offset;
                for(uint32_t page=0U;page<io->page_count;page++) {
                    size_t amount=bytes-copied;
                    if(amount>NVME_PAGE_SIZE)amount=NVME_PAGE_SIZE;
                    copy_bytes(destination+copied,io->pages[page].virtual_address,
                               amount);
                    copied+=amount;
                }
            }
            io->active=0U;
            io->completed=0U;
            io->success=0U;
            io->direct=0U;
            io->page_count=0U;
        }
        spinlock_unlock_irqrestore(&c->io_lock,flags);
        if(status!=BLOCK_STATUS_OK)
            break;
    }
    nvme_transfer_unlock(c);
    return status;
}

static size_t append_decimal(char* output, size_t offset, uint32_t value)
{
    char digits[10];
    size_t count = 0;
    do { digits[count++] = (char)('0' + (value % 10U)); value /= 10U; } while (value && count < sizeof(digits));
    while (count) output[offset++] = digits[--count];
    return offset;
}

static block_status_t namespace_read(block_device_t* block, uint64_t lba,
                                     uint32_t count, void* output)
{
    nvme_namespace_t* ns = (nvme_namespace_t*)block->driver_data;
    return namespace_transfer(ns, lba, count, output, 0);
}

static block_status_t namespace_write(block_device_t* block, uint64_t lba,
                                      uint32_t count, const void* input)
{
    nvme_namespace_t* ns = (nvme_namespace_t*)block->driver_data;
    return namespace_transfer(ns, lba, count, (void*)input, 1);
}


static block_status_t namespace_flush(block_device_t* block)
{
    nvme_namespace_t* ns=(nvme_namespace_t*)block->driver_data;
    if(!ns||!ns->controller||!ns->controller->initialized)
        return BLOCK_STATUS_NOT_READY;
    nvme_controller_t* c=ns->controller;
    nvme_transfer_lock(c);
    uint64_t flags=spinlock_lock_irqsave(&c->io_lock);
    if(c->failed) {
        int recovered=nvme_recover_controller(c);
        spinlock_unlock_irqrestore(&c->io_lock,flags);
        if(!recovered) {
            nvme_transfer_unlock(c);
            return BLOCK_STATUS_IO_ERROR;
        }
    } else {
        spinlock_unlock_irqrestore(&c->io_lock,flags);
    }
    nvme_command_t command={0};
    command.opcode=NVME_IO_FLUSH;
    command.namespace_id=ns->namespace_id;
    int ok=nvme_submit_io_sync(c,&command,0);
    if(!ok&&__atomic_load_n(&c->failed,__ATOMIC_ACQUIRE)) {
        flags=spinlock_lock_irqsave(&c->io_lock);
        (void)nvme_recover_controller(c);
        spinlock_unlock_irqrestore(&c->io_lock,flags);
    }
    nvme_transfer_unlock(c);
    return ok?BLOCK_STATUS_OK:BLOCK_STATUS_IO_ERROR;
}

static const block_device_ops_t namespace_ops = {
    namespace_read, namespace_write, namespace_flush
};

static int register_namespace(nvme_controller_t* c, uint32_t nsid)
{
    if (namespace_count >= NVME_MAX_NAMESPACES) return 0;
    if (!identify(c, nsid, NVME_CNS_NAMESPACE)) return 0;
    const uint8_t* id = (const uint8_t*)c->identify.virtual_address;
    uint64_t size = *(const uint64_t*)(id + 0U);
    uint8_t format_count = id[25];
    uint8_t active_format = id[26] & 0x0FU;
    if (!size || active_format > format_count || active_format > 15U) return 0;
    const uint8_t* format = id + 128U + (size_t)active_format * 4U;
    uint16_t metadata_size = *(const uint16_t*)format;
    uint8_t lba_shift = format[2];
    if (metadata_size != 0U || lba_shift < 9U || lba_shift > 12U)
        return 0;
    uint32_t sector_size = 1U << lba_shift;
    nvme_namespace_t* ns = &namespaces[namespace_count];
    ns->controller = c;
    ns->namespace_id = nsid;
    ns->sector_count = size;
    ns->sector_size = sector_size;
    ns->used = 1U;
    ns->block.name[0] = 'n'; ns->block.name[1] = 'v'; ns->block.name[2] = 'm'; ns->block.name[3] = 'e';
    size_t name_length = append_decimal(ns->block.name, 4U, c->controller_index);
    ns->block.name[name_length++] = 'n';
    name_length = append_decimal(ns->block.name, name_length, nsid);
    ns->block.name[name_length] = '\0';
    ns->block.sector_count = size;
    ns->block.sector_size = sector_size;
    ns->block.flags = BLOCK_DEVICE_TRANSPORT_NVME;
    ns->block.ops = &namespace_ops;
    ns->block.driver_data = ns;
    ns->block.parent_device = c->pci_device ?
        (device_t*)&c->pci_device->core : NULL;
    if (block_device_register_disk(&ns->block) != BLOCK_STATUS_OK) {
        ns->used = 0U;
        return 0;
    }
    ++namespace_count;
    serial_write("VANTAOS_NVME_NAMESPACE_OK\n");
    return 1;
}

static storage_probe_result_t nvme_probe(const struct pci_device* pci)
{
    if (!pci || pci->class_code != NVME_CLASS ||
        pci->subclass != NVME_SUBCLASS || pci->prog_if != NVME_PROGIF)
        return STORAGE_PROBE_NO_MATCH;
    if (controller_count >= NVME_MAX_CONTROLLERS)
        return STORAGE_PROBE_FAILED;

    uint64_t bar = 0;
    uint64_t bar_size = 0;
    int is_io = 0, is_64 = 0;
    uint16_t saved_command = pci_read_config16(pci, 0x04U);
    /* BAR sizing is destructive; disable decode and bus mastering first. */
    if ((saved_command & 0x0007U) != 0U) {
        uint16_t disabled_command = (uint16_t)(saved_command & ~0x0007U);
        if (!pci_write_config16(pci, 0x04U, disabled_command) ||
            (pci_read_config16(pci, 0x04U) & 0x0007U) != 0U) {
            nvme_restore_pci_command(pci, saved_command);
            return STORAGE_PROBE_FAILED;
        }
    }
    if (!pci_get_bar_size(pci, 0U, &bar_size) ||
        bar_size < NVME_REGISTERS_SIZE ||
        !pci_get_bar(pci, 0U, &bar, &is_io, &is_64) || is_io || !bar) {
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }
    if (!pci_enable_memory_space(pci)) {
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }

    nvme_controller_t* c = &controllers[controller_count];
    *c = (nvme_controller_t){0};
    c->controller_index = controller_count;
    c->pci_device = pci;
    spinlock_init(&c->io_lock);
    if (!allocate_controller_memory(c)) {
        free_controller_memory(c);
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }

    /* Read CAP through a single-page mapping, then map only required doorbells. */
    c->registers = (volatile uint8_t*)mmio_map_region(bar, NVME_REGISTERS_SIZE);
    if (!c->registers) {
        free_controller_memory(c);
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }
    uint64_t cap = mmio_read64(c->registers, 0x00U);
    uint32_t max_entries = (uint32_t)(cap & 0xFFFFU) + 1U;
    uint32_t timeout_units = (uint32_t)((cap >> 24) & 0xFFU);
    c->timeout_ms = nvme_timeout_ms_from_cap(cap);
    uint32_t stride_shift = (uint32_t)((cap >> 32) & 0x0FU);
    uint32_t minimum_page_shift = (uint32_t)((cap >> 48) & 0x0FU);
    uint32_t command_sets = (uint32_t)((cap >> 37) & 0xFFU);
    if (max_entries < 2U || stride_shift > 15U ||
        minimum_page_shift != 0U || (command_sets & 1U) == 0U) {
        (void)mmio_unmap_region((void*)c->registers, NVME_REGISTERS_SIZE);
        c->registers = 0;
        free_controller_memory(c);
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }
    c->queue_depth = (uint16_t)(max_entries < NVME_QUEUE_DEPTH ?
                                  max_entries : NVME_QUEUE_DEPTH);
    c->doorbell_stride = 4ULL << stride_shift;
    uint64_t required_length = 0x1000ULL + 3ULL * c->doorbell_stride + sizeof(uint32_t);
    int probe_mapping_released =
        mmio_unmap_region((void*)c->registers, NVME_REGISTERS_SIZE);
    c->registers = 0;
    if (required_length > PAGING_MMIO_SIZE || required_length > bar_size ||
        !probe_mapping_released) {
        free_controller_memory(c);
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }
    c->registers = (volatile uint8_t*)mmio_map_region(bar, (size_t)required_length);
    if (!c->registers) {
        free_controller_memory(c);
        nvme_restore_pci_command(pci, saved_command);
        return STORAGE_PROBE_FAILED;
    }
    c->admin_submission_doorbell = (volatile uint32_t*)
        (c->registers + 0x1000U);
    c->admin_completion_doorbell = (volatile uint32_t*)
        (c->registers + 0x1000U + c->doorbell_stride);
    c->io_submission_doorbell = (volatile uint32_t*)
        (c->registers + 0x1000U + 2ULL * c->doorbell_stride);
    c->io_completion_doorbell = (volatile uint32_t*)
        (c->registers + 0x1000U + 3ULL * c->doorbell_stride);

    /* Disable first, then wait for the controller to report not-ready. */
    uint32_t cc = mmio_read32(c->registers, 0x14U);
    if (cc & NVME_CC_EN) {
        mmio_write32(c->registers, 0x14U, cc & ~NVME_CC_EN);
        if (!wait_ready(c, 0)) goto fail;
    } else if (!wait_ready(c, 0)) {
        goto fail;
    }

    c->admin_tail = c->admin_head = 0U;
    c->admin_phase = 1U;
    c->next_command_id = 0U;
    mmio_write32(c->registers, 0x24U,
                 ((uint32_t)(c->queue_depth - 1U) << 16) | (uint32_t)(c->queue_depth - 1U));
    mmio_write64(c->registers, 0x28U, c->admin_submission.physical_address);
    mmio_write64(c->registers, 0x30U, c->admin_completion.physical_address);
    /* DMA is prepared; enable bus mastering before enabling the controller. */
    if (!pci_enable_bus_mastering(pci)) goto fail;
    /* IOSQES=64-byte command, IOCQES=16-byte completion, MPS=4 KiB. */
    mmio_write32(c->registers, 0x14U, NVME_CC_EN | (6U << 16) | (4U << 20));
    if (!wait_ready(c, 1)) goto fail;

    c->initialized = 1U;
    c->io_tail = c->io_head = 0U;
    c->io_phase = 1U;
    if (!identify(c, 0U, NVME_CNS_CONTROLLER)) goto fail;
    const uint8_t* controller_id = (const uint8_t*)c->identify.virtual_address;
    uint32_t namespace_total = *(const uint32_t*)(controller_id + 516U);
    if (!namespace_total) goto fail;
    uint32_t mdts = controller_id[77U];
    c->max_transfer_pages = mdts == 0U || mdts >= 4U ?
        NVME_MAX_TRANSFER_PAGES : (1U << mdts);
    if (!c->max_transfer_pages) c->max_transfer_pages = 1U;

    /* Register the handler and program PCI MSI before enabling CQ interrupts. */
    (void)nvme_configure_irq(c);
    nvme_command_t create_cq = {0};
    create_cq.opcode = NVME_ADMIN_CREATE_IO_CQ;
    create_cq.prp1 = c->io_completion.physical_address;
    create_cq.command_dword10 = 1U | ((uint32_t)(c->queue_depth - 1U) << 16);
    create_cq.command_dword11 = 1U; /* physically contiguous */
    if (c->msi_enabled)
        create_cq.command_dword11 |= (1U << 1) | ((uint32_t)c->irq_vector << 16);
    if (!submit_command(c, 1, &create_cq, 0)) goto fail;

    nvme_command_t create_sq = {0};
    create_sq.opcode = NVME_ADMIN_CREATE_IO_SQ;
    create_sq.prp1 = c->io_submission.physical_address;
    create_sq.command_dword10 = 1U | ((uint32_t)(c->queue_depth - 1U) << 16);
    create_sq.command_dword11 = 1U | (1U << 16); /* CQID=1 */
    if (!submit_command(c, 1, &create_sq, 0)) goto fail;
    c->io_queue_ready = 1U;
    if (c->msi_enabled)
        serial_write("VANTAOS_NVME_MSI_IO_CQ_READY\n");

    /* A single page holds up to 1024 active namespace IDs. */
    if (!identify(c, 0U, NVME_CNS_ACTIVE_NAMESPACES)) goto fail;
    const uint32_t* active = (const uint32_t*)c->identify.virtual_address;
    uint32_t found = 0U;
    for (uint32_t i = 0; i < NVME_PAGE_SIZE / sizeof(uint32_t) &&
         found < namespace_total && namespace_count < NVME_MAX_NAMESPACES; ++i) {
        uint32_t nsid = active[i];
        if (!nsid) break;
        if (register_namespace(c, nsid)) ++found;
    }
    if (!found) goto fail;
    c->capacity_sectors = namespace_count;
    ++controller_count;
    serial_write("VANTAOS_NVME_CONTROLLER_OK\n");
    (void)timeout_units;
    (void)is_64;
    return STORAGE_PROBE_BOUND;

fail:
    __atomic_store_n(&c->failed,1U,__ATOMIC_RELEASE);
    c->initialized=0U;
    c->io_queue_ready=0U;
    (void)nvme_disable_irq(c);
    mmio_write32(c->registers,0x14U,0U);
    /* Never release DMA memory unless the controller is confirmed stopped. */
    if(wait_ready(c,0)) {
        int irq_released=nvme_release_irq(c);
        uint64_t mapped_length=0x1000ULL+3ULL*c->doorbell_stride+sizeof(uint32_t);
        (void)mmio_unmap_region((void*)c->registers,(size_t)mapped_length);
        c->registers=0;
        free_controller_memory(c);
        if(irq_released)
            nvme_restore_pci_command(pci,saved_command);
        else {
            /* Keep this controller slot bound to the still-registered IRQ. */
            ++controller_count;
            serial_write("VANTAOS_NVME_IRQ_RELEASE_FAIL\n");
        }
    } else {
        /* Device may still DMA or interrupt; retain its queues and handler. */
        ++controller_count;
        serial_write("VANTAOS_NVME_DMA_RETAINED_AFTER_RESET_TIMEOUT\n");
    }
    serial_write("VANTAOS_NVME_CONTROLLER_FAIL\n");
    return STORAGE_PROBE_FAILED;
}

#ifdef VANTAOS_SELF_TEST
static int nvme_run_io_selftest(void)
{
    block_device_t* device = 0;
    uint32_t count = block_device_count();
    for (uint32_t i = 0; i < count; ++i) {
        block_device_t* candidate = block_device_get(i);
        nvme_namespace_t* ns = candidate ?
            (nvme_namespace_t*)candidate->driver_data : 0;
        if (ns && ns->used && ns->controller &&
            ns->controller->initialized && !ns->controller->failed) {
            device = candidate;
            break;
        }
    }
    if (!device) {
        serial_write("VANTAOS_NVME_IO_SELFTEST_SKIPPED\n");
        return 1;
    }
    if (device->sector_size > NVME_PAGE_SIZE) {
        serial_write("VANTAOS_NVME_IO_SELFTEST_FAIL\n");
        return 0;
    }
    /* Eight outstanding commands, each covering up to sixteen DMA pages. */
    const size_t test_capacity =
        (size_t)NVME_IO_SLOTS * NVME_MAX_TRANSFER_PAGES * NVME_PAGE_SIZE;
    uint8_t* test_memory = (uint8_t*)kmalloc(test_capacity * 3U);
    if (!test_memory) {
        serial_write("VANTAOS_NVME_IO_SELFTEST_FAIL\n");
        return 0;
    }
    uint8_t* before = test_memory;
    uint8_t* expected = test_memory + test_capacity;
    uint8_t* actual = test_memory + 2U * test_capacity;
    const uint32_t test_sectors = NVME_IO_SLOTS * NVME_MAX_TRANSFER_PAGES *
                                  (NVME_PAGE_SIZE / device->sector_size);
    const uint64_t test_lba = 8U;
    const size_t test_bytes = (size_t)test_sectors * device->sector_size;
    nvme_namespace_t* test_namespace = (nvme_namespace_t*)device->driver_data;
    nvme_controller_t* test_controller =
        test_namespace ? test_namespace->controller : 0;
    uint64_t direct_before = test_controller ?
        test_controller->direct_dma_commands : 0U;
    uint64_t irq_before = test_controller ? test_controller->io_irq_count : 0U;
    uint64_t irq_completion_before = test_controller ?
        test_controller->io_irq_completion_count : 0U;
    int msi_expected = test_controller && test_controller->msi_enabled;
    if (device->sector_count <= test_lba + test_sectors) {
        kfree(test_memory);
        serial_write("VANTAOS_NVME_IO_SELFTEST_FAIL\n");
        return 0;
    }
    for (size_t i = 0; i < test_bytes; ++i)
        expected[i] = (uint8_t)((i * 37U) ^ (i >> 7) ^ 0xA5U);
    if (block_device_read(device, test_lba, test_sectors, before) != BLOCK_STATUS_OK) {
        kfree(test_memory);
        serial_write("VANTAOS_NVME_IO_SELFTEST_FAIL\n");
        return 0;
    }
    int ok = block_device_write(device, test_lba, test_sectors, expected) == BLOCK_STATUS_OK;
    ok = ok && block_device_flush(device) == BLOCK_STATUS_OK;
    ok = ok && block_device_read(device, test_lba, test_sectors, actual) == BLOCK_STATUS_OK;
    for (size_t i = 0; i < test_bytes; ++i)
        ok = ok && actual[i] == expected[i];
    ok = ok && block_device_read(device, device->sector_count, 1U, actual) ==
               BLOCK_STATUS_OUT_OF_RANGE;
    /* Restore the complete scratch range even if verification fails. */
    if (block_device_write(device, test_lba, test_sectors, before) != BLOCK_STATUS_OK)
        ok = 0;
    if (block_device_flush(device) != BLOCK_STATUS_OK)
        ok = 0;
    int direct_dma_used = test_controller &&
        test_controller->direct_dma_commands > direct_before;
    if (!direct_dma_used)
        ok = 0;

    /*
     * Inject a failure after an I/O batch is submitted. The first read must
     * report an I/O error, while a second read must succeed after the driver
     * has disabled the controller, waited for RDY=0, and recreated both queues.
     */
    int recovery_test_ok = test_controller != 0;
    if (recovery_test_ok) {
        test_controller->selftest_force_io_timeout = 1U;
        block_status_t injected_status =
            block_device_read(device, test_lba, test_sectors, actual);
        recovery_test_ok = injected_status == BLOCK_STATUS_IO_ERROR &&
            test_controller->initialized && !test_controller->failed;
    }
    if (recovery_test_ok) {
        recovery_test_ok =
            block_device_read(device, test_lba, test_sectors, actual) ==
            BLOCK_STATUS_OK;
        for (size_t i = 0U; i < test_bytes; ++i)
            recovery_test_ok = recovery_test_ok && actual[i] == before[i];
    }
    if (recovery_test_ok)
        serial_write("VANTAOS_NVME_QUEUE_RECOVERY_SELFTEST_OK\n");
    else {
        serial_write("VANTAOS_NVME_QUEUE_RECOVERY_SELFTEST_FAIL\n");
        ok = 0;
    }

    if(msi_expected) {
        if(!test_controller->msi_enabled||
           test_controller->io_irq_count<=irq_before||
           test_controller->io_irq_completion_count<=irq_completion_before) {
            serial_write("VANTAOS_NVME_MSI_COMPLETION_FAIL\n");
            ok=0;
        } else {
            serial_write("VANTAOS_NVME_MSI_COMPLETION_OK\n");
        }
    } else {
        serial_write("VANTAOS_NVME_MSI_POLL_FALLBACK\n");
    }

    kfree(test_memory);
    if (direct_dma_used)
        serial_write("VANTAOS_NVME_DIRECT_DMA_OK\n");
    serial_write(ok ? "VANTAOS_NVME_IO_SELFTEST_OK\n" :
                      "VANTAOS_NVME_IO_SELFTEST_FAIL\n");
    return ok;
}
#endif

static const storage_pci_id_t nvme_ids[] = {
    {0xFFFFU, 0xFFFFU, NVME_CLASS, NVME_SUBCLASS, NVME_PROGIF}
};
static const storage_driver_t nvme_driver = {
    "NVMe", nvme_ids, sizeof(nvme_ids) / sizeof(nvme_ids[0]), nvme_probe
};

void nvme_initialize(void)
{
    if (!driver_registered) {
        if (!storage_driver_register(&nvme_driver)) {
            serial_write("VANTAOS_NVME_DRIVER_REGISTER_FAIL\n");
            return;
        }
        driver_registered = 1U;
    }
    uint32_t bound = storage_probe_pci_devices();
    if (!bound)
        serial_write("VANTAOS_NVME_NO_CONTROLLER_BOUND\n");
#ifdef VANTAOS_SELF_TEST
    (void)nvme_run_io_selftest();
#endif
}
