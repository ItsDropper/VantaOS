/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "paging_internal.h"
#include "paging.h"
#include "heap.h"
#include "panic.h"
#include "pmm.h"
#include "cpu_local.h"
#include "apic.h"
#include "serial.h"
#include "spinlock.h"

#include <stddef.h>
#include <stdint.h>

#define ADDRESS_SPACE_MAX PAGING_ADDRESS_SPACE_MAX
#define PAGE_2M 0x200000ULL
#define HEAP_PT_COUNT ((HEAP_MAX_SIZE + PAGE_2M - 1ULL) / PAGE_2M)
#define PAGE_LARGE 0x080ULL
#define PAGING_DIRECT_MAP_SIZE 0x1000000000ULL /* 64 GiB */
#define PAGING_DIRECT_MAP_FIRST_GIB 1U
#define PAGING_DIRECT_MAP_PD_COUNT 64U
#define PAGING_DIRECT_MAP_BASE 0xFFFF800000000000ULL

static uint64_t kernel_pml4[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
/* LA57 roots wrap the existing PML4 trees without changing their walkers. */
static uint64_t kernel_pml5[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t kernel_pdpt[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t kernel_pd[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
/* Sparse 2 MiB direct map for usable and ACPI-reclaimable RAM above 1 GiB. */
static uint64_t direct_map_pdpt[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t direct_map_pd[PAGING_DIRECT_MAP_PD_COUNT][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
static uint64_t heap_pd[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t high_pd[PAGING_TABLE_ENTRIES] __attribute__((aligned(4096)));
/* Identity windows for firmware tables between 1 GiB and 3 GiB (PDPT 1 and 2). */
static uint64_t firmware_pd[2][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
/* Alias window at VA 4-5 GiB for physical firmware tables at PA 3-4 GiB. */
static uint64_t firmware_high_pd[PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
static uint64_t heap_pt[HEAP_PT_COUNT][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
/* 128 page tables cover separate 128 MiB scanout and backbuffer windows. */
#define GRAPHICS_PT_COUNT (PAGING_GRAPHICS_SIZE / PAGE_2M)
static uint64_t graphics_pt[GRAPHICS_PT_COUNT][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
#define MMIO_PT_COUNT (PAGING_MMIO_SIZE / PAGE_2M)
static uint64_t mmio_pt[MMIO_PT_COUNT][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));

static uint64_t address_space_pml4[ADDRESS_SPACE_MAX][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
static uint64_t address_space_pml5[ADDRESS_SPACE_MAX][PAGING_TABLE_ENTRIES]
    __attribute__((aligned(4096)));
static uint32_t paging_la57_enabled;

static paging_address_space_t address_spaces[ADDRESS_SPACE_MAX];
static paging_address_space_t kernel_address_space;
static paging_address_space_t* fallback_current_address_space;
static volatile uint32_t nx_enabled;
static uint64_t physical_address_limit=0x1000000000ULL;

static spinlock_t paging_mutation_lock = SPINLOCK_INITIALIZER;

int paging_space_lock_acquire(paging_address_space_t* space,
                              uint64_t* saved_flags)
{
    if (!space || !saved_flags)
        return 0;

    uint64_t lifecycle_flags = paging_lock_acquire();
    if (!paging_owns_address_space(space) ||
        __atomic_load_n(&space->active_operations, __ATOMIC_RELAXED) ==
            UINT32_MAX)
    {
        paging_lock_release(lifecycle_flags);
        return 0;
    }

    __atomic_add_fetch(&space->active_operations, 1U, __ATOMIC_ACQ_REL);
    paging_lock_release(lifecycle_flags);

    *saved_flags = spinlock_lock_irqsave(&space->page_table_lock);
    return 1;
}

void paging_space_lock_release(paging_address_space_t* space,
                               uint64_t saved_flags)
{
    spinlock_unlock_irqrestore(&space->page_table_lock, saved_flags);

    /* The pin remains held until after the per-space lock is released. */
    uint64_t lifecycle_flags = paging_lock_acquire();
    uint32_t active = __atomic_load_n(&space->active_operations,
                                      __ATOMIC_RELAXED);
    if (active == 0U)
        paging_tlb_failure();
    __atomic_sub_fetch(&space->active_operations, 1U, __ATOMIC_RELEASE);
    paging_lock_release(lifecycle_flags);
}


static void paging_switch_address_space_locked(
    paging_address_space_t* address_space);

uint64_t paging_lock_acquire(void)
{
    return spinlock_lock_irqsave(&paging_mutation_lock);
}

void paging_lock_release(uint64_t saved_flags)
{
    spinlock_unlock_irqrestore(&paging_mutation_lock, saved_flags);
}

_Noreturn void paging_tlb_failure(void)
{
    serial_write("VANTAOS_TLB_SHOOTDOWN_FAIL\n");
    kernel_panic_halt_all();
}

static paging_address_space_t** paging_current_slot(void)
{
    cpu_local_t* local = cpu_local_current();
    if (local && local->self == local && local->online != 0U)
        return &local->current_address_space;
    return &fallback_current_address_space;
}

static paging_address_space_t* paging_current(void)
{
    return __atomic_load_n(paging_current_slot(), __ATOMIC_ACQUIRE);
}

static inline void load_page_table(uintptr_t physical_address)
{
    __asm__ volatile ("mov %0, %%cr3" : : "r"(physical_address) : "memory");
}


static uint64_t* table_for(uintptr_t virtual_address)
{
    uint64_t pdpt_index = (virtual_address >> 30) & 0x1FFU;
    uint64_t pd_index = (virtual_address >> 21) & 0x1FFU;

    if (pdpt_index != 3)
        return NULL;

    uintptr_t heap_end =
        (uintptr_t)HEAP_VIRTUAL_BASE + (uintptr_t)HEAP_MAX_SIZE;
    if (virtual_address >= (uintptr_t)HEAP_VIRTUAL_BASE &&
        virtual_address < heap_end)
    {
        uint32_t heap_table = (uint32_t)(
            (virtual_address - (uintptr_t)HEAP_VIRTUAL_BASE) / PAGE_2M);
        if (heap_table < HEAP_PT_COUNT)
            return heap_pt[heap_table];
        return NULL;
    }

    {
        uint64_t first = (PAGING_GRAPHICS_BASE >> 21) & 0x1FFU;
        if (pd_index >= first && pd_index < first + GRAPHICS_PT_COUNT)
            return graphics_pt[pd_index - first];
    }

    {
        uint64_t first = (PAGING_MMIO_BASE >> 21) & 0x1FFU;
        if (pd_index >= first && pd_index < first + MMIO_PT_COUNT)
            return mmio_pt[pd_index - first];
    }

    return NULL;
}


int paging_owns_address_space(const paging_address_space_t* space)
{
    if (!space || space == &kernel_address_space)
        return 0;

    uintptr_t candidate = (uintptr_t)space;
    uintptr_t first = (uintptr_t)&address_spaces[0];
    uintptr_t end = (uintptr_t)&address_spaces[ADDRESS_SPACE_MAX];

    if (candidate < first || candidate >= end ||
        ((candidate - first) % sizeof(address_spaces[0])) != 0)
        return 0;

    return space->used != 0;
}

static void map_high_region(uint64_t* pd, uint64_t* pt, uint64_t virtual_base)
{
    uint32_t pd_index = (uint32_t)((virtual_base >> 21) & 0x1FFU);
    pd[pd_index] = ((uint64_t)(uintptr_t)pt) |
                   PAGE_PRESENT | PAGE_WRITE;

    for (uint32_t i = 0; i < PAGING_TABLE_ENTRIES; i++)
        pt[i] = 0;
}

static uint64_t paging_detect_physical_address_limit(void)
{
    uint32_t eax=0x80000000U,ebx=0U,ecx=0U,edx=0U;
    __asm__ volatile("cpuid":"+a"(eax),"=b"(ebx),"=c"(ecx),"=d"(edx));
    (void)ebx;(void)ecx;(void)edx;
    if(eax<0x80000008U) return 1ULL<<36U;

    eax=0x80000008U;
    __asm__ volatile("cpuid":"+a"(eax),"=b"(ebx),"=c"(ecx),"=d"(edx));
    (void)ebx;(void)ecx;(void)edx;
    uint32_t bits=eax&0xFFU;
    if(bits<36U||bits>52U) return 1ULL<<36U;
    return 1ULL<<bits;
}

uint64_t paging_physical_address_limit(void)
{
    return __atomic_load_n(&physical_address_limit,__ATOMIC_ACQUIRE);
}

/*
 * Build a cacheable direct map only for complete 2 MiB chunks explicitly
 * described as usable, bootloader-reclaimable, or ACPI-reclaimable RAM.
 * Reserved/MMIO holes stay absent because mapping them WB would be unsafe.
 * The first GiB keeps its existing identity map for early boot compatibility.
 */
static void paging_build_direct_map(const vanta_boot_info_t* boot_info)
{
    if (!boot_info ||
        boot_info->magic != VANTA_BOOT_INFO_MAGIC ||
        boot_info->version != VANTA_BOOT_INFO_VERSION ||
        boot_info->struct_size < sizeof(*boot_info) ||
        boot_info->memory_region_count == 0U ||
        boot_info->memory_region_count > VANTA_BOOT_INFO_MAX_MEMORY_REGIONS ||
        (boot_info->flags & VANTA_BOOT_FLAG_MEMORY_MAP_VALID) == 0U)
        return;

    uint64_t limit = paging_physical_address_limit();
    if (limit > PAGING_DIRECT_MAP_SIZE)
        limit = PAGING_DIRECT_MAP_SIZE;
    if (limit <= (1ULL << 30U))
        return;

    for (uint32_t gib = PAGING_DIRECT_MAP_FIRST_GIB;
         gib < PAGING_DIRECT_MAP_PD_COUNT && ((uint64_t)gib << 30U) < limit;
         gib++)
    {
        direct_map_pdpt[gib] =
            (uint64_t)(uintptr_t)direct_map_pd[gib] |
            PAGE_PRESENT | PAGE_WRITE;
    }

    for (uint32_t i = 0U; i < boot_info->memory_region_count; i++)
    {
        const vanta_memory_region_t* region = &boot_info->memory_regions[i];
        if ((region->type != VANTA_MEMORY_USABLE &&
             region->type != VANTA_MEMORY_BOOTLOADER_RECLAIMABLE &&
             region->type != VANTA_MEMORY_ACPI_RECLAIMABLE) ||
            region->length == 0U ||
            region->length > UINT64_MAX - region->base)
            continue;

        uint64_t start = region->base;
        uint64_t end = region->base + region->length;
        if (start < (1ULL << 30U))
            start = 1ULL << 30U;
        if (end > limit)
            end = limit;
        if (start > UINT64_MAX - (PAGE_2M - 1ULL))
            continue;
        start = (start + PAGE_2M - 1ULL) & ~(PAGE_2M - 1ULL);
        end &= ~(PAGE_2M - 1ULL);

        for (uint64_t physical = start; physical < end;
             physical += PAGE_2M)
        {
            uint32_t gib = (uint32_t)(physical >> 30U);
            uint32_t pd_index = (uint32_t)((physical >> 21U) & 0x1FFU);
            if (gib >= PAGING_DIRECT_MAP_PD_COUNT)
                break;

            uint64_t flags = PAGE_PRESENT | PAGE_WRITE | PAGE_LARGE;
            if (paging_nx_available())
                flags |= PAGE_NX;
            direct_map_pd[gib][pd_index] = physical | flags;
        }
    }

    kernel_pml4[256] =
        (uint64_t)(uintptr_t)direct_map_pdpt |
        PAGE_PRESENT | PAGE_WRITE;
}

/* True only when every byte in the range has a valid direct/identity mapping. */
int paging_direct_map_covers_range(uint64_t physical_address, uint64_t length)
{
    if (length == 0U || length > UINT64_MAX - physical_address)
        return 0;
    uint64_t end = physical_address + length;
    if (end <= (1ULL << 30U))
        return 1;
    /* Identity and direct-map windows are not virtually contiguous. */
    if (physical_address < (1ULL << 30U))
        return 0;
    if (physical_address >= paging_physical_address_limit() ||
        end > paging_physical_address_limit() ||
        end > PAGING_DIRECT_MAP_SIZE)
        return 0;

    uint64_t chunk = physical_address & ~(PAGE_2M - 1ULL);
    while (chunk < end)
    {
        uint32_t gib = (uint32_t)(chunk >> 30U);
        uint32_t pd_index = (uint32_t)((chunk >> 21U) & 0x1FFU);
        if (gib >= PAGING_DIRECT_MAP_PD_COUNT)
            return 0;
        uint64_t entry = direct_map_pd[gib][pd_index];
        if ((entry & (PAGE_PRESENT | PAGE_LARGE)) !=
                (PAGE_PRESENT | PAGE_LARGE) ||
            (entry & 0x000FFFFFFFE00000ULL) != chunk)
            return 0;
        if (chunk > UINT64_MAX - PAGE_2M)
            return 0;
        chunk += PAGE_2M;
    }
    return 1;
}

uintptr_t paging_physical_to_virtual(uint64_t physical_address,
                                     uint64_t length)
{
    if (!paging_direct_map_covers_range(physical_address, length))
        return 0U;
    if (physical_address < (1ULL << 30U))
        return (uintptr_t)physical_address;
    return (uintptr_t)(PAGING_DIRECT_MAP_BASE + physical_address);
}

uint64_t paging_virtual_to_physical(uintptr_t virtual_address,
                                    uint64_t length)
{
    if (virtual_address < (uintptr_t)(1ULL << 30U))
        return paging_direct_map_covers_range((uint64_t)virtual_address,
                                              length) ?
               (uint64_t)virtual_address : UINT64_MAX;

    if ((uint64_t)virtual_address < PAGING_DIRECT_MAP_BASE ||
        (uint64_t)virtual_address >=
            PAGING_DIRECT_MAP_BASE + PAGING_DIRECT_MAP_SIZE)
        return UINT64_MAX;

    uint64_t physical = (uint64_t)virtual_address - PAGING_DIRECT_MAP_BASE;
    return paging_direct_map_covers_range(physical, length) ?
           physical : UINT64_MAX;
}

static int paging_enable_nx(void)
{
    uint32_t eax = 0x80000000U, ebx, ecx, edx;
    __asm__ volatile ("cpuid"
                      : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (eax < 0x80000001U)
        return 0;

    eax = 0x80000001U;
    __asm__ volatile ("cpuid"
                      : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((edx & (1U << 20)) == 0U)
        return 0;

    uint32_t low, high;
    ecx = 0xC0000080U;
    __asm__ volatile ("rdmsr" : "=a"(low), "=d"(high) : "c"(ecx));
    low |= (1U << 11);
    __asm__ volatile ("wrmsr" : : "a"(low), "d"(high), "c"(ecx));
    return 1;
}

int paging_nx_available(void)
{
    return __atomic_load_n(&nx_enabled, __ATOMIC_ACQUIRE) != 0U;
}

void paging_initialize(const vanta_boot_info_t* boot_info)
{
    uint64_t cr4 = 0U;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    paging_la57_enabled = (cr4 & (1ULL << 12U)) != 0U;
    serial_write(paging_la57_enabled ?
        "VANTAOS_PAGING_LA57_ENABLED\n" :
        "VANTAOS_PAGING_4LEVEL_ENABLED\n");
    __atomic_store_n(&physical_address_limit,
                     paging_detect_physical_address_limit(),__ATOMIC_RELEASE);
    __atomic_store_n(&nx_enabled, paging_enable_nx() ? 1U : 0U,
                     __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < PAGING_TABLE_ENTRIES; i++)
    {
        kernel_pml4[i] = 0;
        kernel_pml5[i] = 0;
        for (uint32_t space = 0U; space < ADDRESS_SPACE_MAX; space++)
            address_space_pml5[space][i] = 0U;
        kernel_pdpt[i] = 0;
        kernel_pd[i] = 0;
        direct_map_pdpt[i] = 0;
        if (i < PAGING_DIRECT_MAP_PD_COUNT)
            for (uint32_t d = 0U; d < PAGING_TABLE_ENTRIES; d++)
                direct_map_pd[i][d] = 0;
        heap_pd[i] = 0;
        high_pd[i] = 0;
        firmware_pd[0][i] = 0;
        firmware_pd[1][i] = 0;
        firmware_high_pd[i] = 0;
        for (uint32_t t = 0U; t < HEAP_PT_COUNT; ++t)
            heap_pt[t][i] = 0;
        for (uint32_t t = 0; t < GRAPHICS_PT_COUNT; t++)
            graphics_pt[t][i] = 0;
        for (uint32_t t = 0; t < MMIO_PT_COUNT; t++)
            mmio_pt[t][i] = 0;
    }

    /* Identity-map the first 1 GiB with 2 MiB pages. */
    kernel_pdpt[0] =
        (uint64_t)(uintptr_t)kernel_pd |
        PAGE_PRESENT | PAGE_WRITE;

    for (uint32_t i = 0; i < PAGING_TABLE_ENTRIES; i++)
        kernel_pd[i] =
            ((uint64_t)i * PAGE_2M) |
            PAGE_PRESENT | PAGE_WRITE | 0x080U;

    /*
     * Keep the existing high virtual windows used by the heap and
     * framebuffer. Both are backed by ordinary 4 KiB page tables.
     */
    kernel_pml4[0] =
        (uint64_t)(uintptr_t)kernel_pdpt |
        PAGE_PRESENT | PAGE_WRITE;

    paging_build_direct_map(boot_info);

    kernel_pdpt[3] =
        (uint64_t)(uintptr_t)high_pd |
        PAGE_PRESENT | PAGE_WRITE;

    for (uint32_t t = 0U; t < HEAP_PT_COUNT; ++t)
        map_high_region(high_pd, heap_pt[t],
                        (uint64_t)HEAP_VIRTUAL_BASE + (uint64_t)t * PAGE_2M);
    for (uint32_t t = 0; t < GRAPHICS_PT_COUNT; t++)
        map_high_region(high_pd, graphics_pt[t],
                        PAGING_GRAPHICS_BASE + (uint64_t)t * PAGE_2M);
    for (uint32_t t = 0; t < MMIO_PT_COUNT; t++)
        map_high_region(high_pd, mmio_pt[t],
                        PAGING_MMIO_BASE + (uint64_t)t * PAGE_2M);

    if (paging_la57_enabled)
    {
        uint64_t root_entry = (uint64_t)(uintptr_t)kernel_pml4 |
                              PAGE_PRESENT | PAGE_WRITE;
        /* Low identity/user region and high canonical kernel region. */
        kernel_pml5[0] = root_entry;
        kernel_pml5[511] = root_entry;
    }

    kernel_address_space.directory = kernel_pml4;
    kernel_address_space.directory_physical = paging_la57_enabled ?
        (uintptr_t)kernel_pml5 : (uintptr_t)kernel_pml4;
    kernel_address_space.used = 1;
    kernel_address_space.active_cpu_mask = 0;
    kernel_address_space.pending_shootdowns = 0;

    for (uint32_t i = 0; i < ADDRESS_SPACE_MAX; i++)
    {
        address_spaces[i].directory = address_space_pml4[i];
        address_spaces[i].directory_physical = paging_la57_enabled ?
            (uintptr_t)address_space_pml5[i] :
            (uintptr_t)address_space_pml4[i];
        address_spaces[i].used = 0;
        address_spaces[i].active_cpu_mask = 0;
        address_spaces[i].pending_shootdowns = 0;
        address_spaces[i].active_operations = 0U;
        spinlock_init(&address_spaces[i].page_table_lock);
    }

    fallback_current_address_space = &kernel_address_space;

    load_page_table(kernel_address_space.directory_physical);
}

int paging_map_page(uintptr_t virtual_address, uintptr_t physical_address)
{
    uint64_t saved_flags = paging_lock_acquire();
    if ((virtual_address % PAGE_SIZE) != 0 ||
        (physical_address % PAGE_SIZE) != 0)
    {
#ifdef VANTAOS_SELF_TEST
        serial_write("VANTAOS_PAGING_MAP_FAIL_ALIGNMENT\n");
#endif
        paging_lock_release(saved_flags);
        return 0;
    }
    if (paging_current() != &kernel_address_space)
    {
#ifdef VANTAOS_SELF_TEST
        serial_write("VANTAOS_PAGING_MAP_FAIL_NONKERNEL_CURRENT\n");
#endif
        paging_lock_release(saved_flags);
        return 0;
    }

    uint64_t* table = table_for(virtual_address);
    if (!table)
    {
#ifdef VANTAOS_SELF_TEST
        serial_write("VANTAOS_PAGING_MAP_FAIL_NO_TABLE\n");
#endif
        paging_lock_release(saved_flags);
        return 0;
    }

    uint32_t table_index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
    if ((table[table_index] & PAGE_PRESENT) != 0U)
    {
        /* Never silently replace a live mapping and orphan its old frame. */
#ifdef VANTAOS_SELF_TEST
        serial_write("VANTAOS_PAGING_MAP_FAIL_ALREADY_PRESENT\n");
#endif
        paging_lock_release(saved_flags);
        return 0;
    }
    table[table_index] = ((uint64_t)physical_address) |
                         PAGE_PRESENT | PAGE_WRITE;
    paging_lock_release(saved_flags);

    if (!paging_tlb_shootdown(&kernel_address_space, virtual_address))
        paging_tlb_failure();
    return 1;
}

uint64_t paging_get_page_flags(uintptr_t virtual_address)
{
    uint64_t flags = 0;
    if (virtual_address >= PAGING_USER_BASE &&
        virtual_address <= PAGING_USER_END)
    {
        paging_address_space_t* space = paging_current();
        uint64_t saved_flags;
        if (!paging_space_lock_acquire(space, &saved_flags))
            return 0;
        uint64_t* entry = paging_user_leaf_entry(space, virtual_address, 0);
        flags = entry ? (*entry & (0xFFFU | PAGE_NX)) : 0;
        paging_space_lock_release(space, saved_flags);
        return flags;
    }

    uint64_t saved_flags = paging_lock_acquire();
    uint64_t* table = table_for(virtual_address);
    if (table)
    {
        uint32_t index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
        flags = table[index] & (0xFFFU | PAGE_NX);
    }
    paging_lock_release(saved_flags);
    return flags;
}

int paging_map_mmio_page(uintptr_t virtual_address, uintptr_t physical_address)
{
    uint64_t saved_flags = paging_lock_acquire();
    if ((virtual_address & (PAGE_SIZE - 1U)) != 0 ||
        (physical_address & (PAGE_SIZE - 1U)) != 0 ||
        (physical_address > paging_physical_address_limit()-PAGE_SIZE) ||
        !((virtual_address >= PAGING_MMIO_BASE &&
           virtual_address < PAGING_MMIO_BASE+PAGING_MMIO_SIZE) ||
          (virtual_address >= PAGING_GRAPHICS_BASE &&
           virtual_address < PAGING_GRAPHICS_BASE+PAGING_GRAPHICS_SCANOUT_SIZE)) ||
        paging_current() != &kernel_address_space)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    uint64_t* table = table_for(virtual_address);
    if (!table)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    uint32_t index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
    if ((table[index] & PAGE_PRESENT) != 0U)
    {
        /* MMIO callers must explicitly unmap before reusing a VA. */
        paging_lock_release(saved_flags);
        return 0;
    }
    table[index] = ((uint64_t)physical_address & 0x000FFFFFFFFFF000ULL) |
                   PAGE_PRESENT | PAGE_WRITE | 0x018U; /* PWT + PCD */
    paging_lock_release(saved_flags);

    if (!paging_tlb_shootdown(&kernel_address_space, virtual_address))
        paging_tlb_failure();
    return 1;
}

/*
 * Firmware tables commonly occupy 1-3 GiB, so those pages are mapped
 * identity at their physical address. The 3-4 GiB physical range overlaps
 * VantaOS's heap and device windows; map that range through a separate,
 * shared 4-5 GiB virtual alias instead of clobbering live kernel mappings.
 *
 * Both windows use uncached 2 MiB pages and are visible in every address
 * space through the shared kernel PML4. A single firmware table must fit
 * wholly within one mapping window.
 */
int paging_map_firmware_range(uint64_t physical_address, uint64_t length)
{
    const uint64_t one_gib = 0x40000000ULL;
    const uint64_t three_gib = 0xC0000000ULL;
    const uint64_t four_gib = 0x100000000ULL;

    if (length == 0U || physical_address == 0U ||
        length > UINT64_MAX - physical_address)
        return 0;
    uint64_t end = physical_address + length;
    if (end <= one_gib)
        return 1; /* Already covered by the permanent identity map. */
    if (end > paging_physical_address_limit())
        return 0;

    /* High ACPI reclaimable RAM is exposed by the sparse direct map. */
    if (physical_address >= four_gib)
        return paging_direct_map_covers_range(physical_address, length);

    int alias_window = physical_address >= three_gib;
    if ((!alias_window &&
         (physical_address >= three_gib || end > three_gib)) ||
        (alias_window && end > four_gib))
        return 0;

    uint64_t chunk = physical_address < one_gib ? one_gib :
                     (physical_address & ~(PAGE_2M - 1ULL));
    uint64_t limit = (end + PAGE_2M - 1ULL) & ~(PAGE_2M - 1ULL);
    uint64_t saved_flags = paging_lock_acquire();
    if (kernel_pml4[0] == 0U)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    uint64_t nx = __atomic_load_n(&nx_enabled, __ATOMIC_ACQUIRE) ?
                  PAGE_NX : 0U;
    int mapping_changed = 0;
    if (alias_window)
    {
        if ((kernel_pdpt[4] & PAGE_PRESENT) == 0U)
        {
            kernel_pdpt[4] = (uint64_t)(uintptr_t)firmware_high_pd |
                             PAGE_PRESENT | PAGE_WRITE;
            mapping_changed = 1;
        }
        for (; chunk < limit; chunk += PAGE_2M)
        {
            uint32_t index = (uint32_t)((chunk - three_gib) >> 21U);
            uint64_t entry = chunk | PAGE_PRESENT | PAGE_WRITE |
                             0x080U /* PS */ | 0x018U /* PWT + PCD */ | nx;
            if ((firmware_high_pd[index] & PAGE_PRESENT) == 0U)
            {
                firmware_high_pd[index] = entry;
                mapping_changed = 1;
                uintptr_t alias = (uintptr_t)(0x100000000ULL +
                                               chunk - three_gib);
                __asm__ volatile ("invlpg (%0)" : : "r"(alias) : "memory");
            }
        }
    }
    else
    {
        for (; chunk < limit; chunk += PAGE_2M)
        {
            uint32_t gib = (uint32_t)(chunk >> 30U); /* 1 or 2 */
            uint32_t index = (uint32_t)((chunk >> 21U) & 0x1FFU);
            uint64_t* pd = firmware_pd[gib - 1U];
            if ((kernel_pdpt[gib] & PAGE_PRESENT) == 0U)
            {
                kernel_pdpt[gib] = (uint64_t)(uintptr_t)pd |
                                   PAGE_PRESENT | PAGE_WRITE;
                mapping_changed = 1;
            }
            if ((pd[index] & PAGE_PRESENT) == 0U)
            {
                pd[index] = chunk | PAGE_PRESENT | PAGE_WRITE |
                            0x080U /* PS */ | 0x018U /* PWT + PCD */ | nx;
                mapping_changed = 1;
                __asm__ volatile ("invlpg (%0)" : : "r"((uintptr_t)chunk) :
                                  "memory");
            }
        }
    }
    paging_lock_release(saved_flags);

    /*
     * These kernel mappings are shared by every address space. Invalidate
     * the newly installed 2 MiB translations on every online CPU, not just
     * the BSP executing this firmware-table walk.
     */
    if (!mapping_changed)
        return 1;

    for (chunk = physical_address < one_gib ? one_gib :
                (physical_address & ~(PAGE_2M - 1ULL));
         chunk < limit; chunk += PAGE_2M)
    {
        uintptr_t virtual_chunk = alias_window ?
            (uintptr_t)(0x100000000ULL + chunk - three_gib) :
            (uintptr_t)chunk;
        if (!paging_tlb_shootdown(&kernel_address_space, virtual_chunk))
            return 0;
    }
    return 1;
}

uintptr_t paging_firmware_virtual_address(uint64_t physical_address,
                                          uint64_t length)
{
    const uint64_t three_gib = 0xC0000000ULL;
    const uint64_t four_gib = 0x100000000ULL;
    if (!paging_map_firmware_range(physical_address, length))
        return 0U;
    if (physical_address < three_gib)
        return (uintptr_t)physical_address;
    if (physical_address < four_gib)
        return (uintptr_t)(four_gib + physical_address - three_gib);
    return (uintptr_t)(PAGING_DIRECT_MAP_BASE + physical_address);
}

/*
 * Kernel heap page tables are shared by every address space. Unlike the
 * general kernel mapping API, heap growth is allowed while kernel code is
 * servicing a process with that process's CR3 active. The global shootdown
 * invalidates the translation on every online CPU.
 */
int paging_map_fresh_kernel_heap_page(uintptr_t virtual_address,
                                      uintptr_t physical_address)
{
    uintptr_t heap_end =
        (uintptr_t)HEAP_VIRTUAL_BASE + (uintptr_t)HEAP_MAX_SIZE;
    if (virtual_address < (uintptr_t)HEAP_VIRTUAL_BASE ||
        virtual_address >= heap_end)
        return 0;

    uint64_t saved_flags = paging_lock_acquire();
    if ((virtual_address & (PAGE_SIZE - 1U)) != 0U ||
        (physical_address & (PAGE_SIZE - 1U)) != 0U)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    uint64_t* table = table_for(virtual_address);
    if (!table)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    uint32_t table_index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
    if ((table[table_index] & PAGE_PRESENT) != 0U)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    table[table_index] = ((uint64_t)physical_address) |
                         PAGE_PRESENT | PAGE_WRITE;
    /*
     * This API only installs a never-before-present heap slot. x86 does not
     * cache not-present translations, so no CPU can retain an old leaf
     * translation and a remote IPI would be both unnecessary and unsafe for
     * callers holding IRQ-save allocator locks. Unmapping still shoots down.
     */
    paging_lock_release(saved_flags);
    return 1;
}

void paging_unmap_page(uintptr_t virtual_address)
{
    uint64_t saved_flags = paging_lock_acquire();
    if ((virtual_address % PAGE_SIZE) != 0 ||
        paging_current() != &kernel_address_space)
    {
        paging_lock_release(saved_flags);
        return;
    }

    uint64_t* table = table_for(virtual_address);
    if (!table)
    {
        paging_lock_release(saved_flags);
        return;
    }

    uint32_t index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
    table[index] = 0;
    paging_lock_release(saved_flags);

    if (!paging_tlb_shootdown(&kernel_address_space, virtual_address))
        paging_tlb_failure();
}

uintptr_t paging_get_physical(uintptr_t virtual_address)
{
    uintptr_t physical = 0;
    if (virtual_address >= PAGING_USER_BASE &&
        virtual_address <= PAGING_USER_END)
    {
        paging_address_space_t* space = paging_current();
        uint64_t saved_flags;
        if (!paging_space_lock_acquire(space, &saved_flags))
            return 0;
        uint64_t* entry = paging_user_leaf_entry(space, virtual_address, 0);
        if (entry && (*entry & PAGE_PRESENT))
            physical = (uintptr_t)(*entry & PAGE_ADDRESS_MASK) |
                       (virtual_address & (PAGE_SIZE - 1U));
        paging_space_lock_release(space, saved_flags);
        return physical;
    }

    uint64_t saved_flags = paging_lock_acquire();
    uint64_t* table = table_for(virtual_address);
    if (table)
    {
        uint32_t index = (uint32_t)((virtual_address >> 12) & 0x1FFU);
        if (table[index] & PAGE_PRESENT)
            physical = (uintptr_t)(table[index] & PAGE_ADDRESS_MASK) |
                       (virtual_address & (PAGE_SIZE - 1U));
    }
    else if (virtual_address < 0x40000000ULL)
    {
        physical = virtual_address;
    }
    else if (virtual_address < 0xC0000000ULL)
    {
        uint32_t gib = (uint32_t)(virtual_address >> 30);
        uint32_t index = (uint32_t)((virtual_address >> 21) & 0x1FFU);
        if ((kernel_pdpt[gib] & PAGE_PRESENT) &&
            (firmware_pd[gib - 1U][index] & PAGE_PRESENT))
            physical = virtual_address;
    }

    paging_lock_release(saved_flags);
    return physical;
}

paging_address_space_t* paging_create_address_space(void)
{
    uint64_t saved_flags = paging_lock_acquire();

    /*
     * Every address space shares the supervisor-only kernel mapping in PML4
     * slot 0. Kernel code may therefore construct a new, inactive user space
     * even while servicing an interrupt from a user process.
     */
    for (uint32_t i = 0; i < ADDRESS_SPACE_MAX; i++)
    {
        if (address_spaces[i].used)
            continue;

        uint64_t* pml4 = address_spaces[i].directory;
        for (uint32_t entry = 0; entry < PAGING_TABLE_ENTRIES; entry++)
            pml4[entry] = 0;

        /* Kernel mappings must survive while a syscall runs under this CR3. */
        pml4[0] = kernel_pml4[0];
        pml4[256] = kernel_pml4[256];
        if (paging_la57_enabled)
        {
            uint64_t root_entry = (uint64_t)(uintptr_t)pml4 |
                                  PAGE_PRESENT | PAGE_WRITE;
            /* User VA lives under PML5[0]; propagate U/S at every level. */
            address_space_pml5[i][0] = root_entry | PAGE_USER;
            /* The upper canonical PML5 slot remains supervisor-only. */
            address_space_pml5[i][511] = root_entry;
            address_spaces[i].directory_physical =
                (uintptr_t)address_space_pml5[i];
        }
        else
        {
            address_spaces[i].directory_physical = (uintptr_t)pml4;
        }
        address_spaces[i].active_cpu_mask = 0;
        address_spaces[i].pending_shootdowns = 0;
        vm_space_init(&address_spaces[i].vm);
        __atomic_store_n(&address_spaces[i].used, 1, __ATOMIC_RELEASE);
        paging_lock_release(saved_flags);
        return &address_spaces[i];
    }

    paging_lock_release(saved_flags);
    return NULL;
}

int paging_destroy_address_space(paging_address_space_t* address_space)
{
    return paging_destroy_address_space_counted(address_space, NULL);
}

int paging_destroy_address_space_counted(
    paging_address_space_t* address_space, uint32_t* demand_frames_out)
{
    if (demand_frames_out)
        *demand_frames_out = 0U;
    uint64_t saved_flags = paging_lock_acquire();
    if (!paging_owns_address_space(address_space) ||
        __atomic_load_n(&address_space->pending_shootdowns,
                        __ATOMIC_ACQUIRE) != 0U ||
        __atomic_load_n(&address_space->active_operations,
                        __ATOMIC_ACQUIRE) != 0U)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    if (paging_current() == address_space)
        paging_switch_address_space_locked(&kernel_address_space);

    /*
     * The same lock serializes address-space activation and destruction, so
     * no CPU can begin using this directory between this check and teardown.
     */
    if (__atomic_load_n(&address_space->active_cpu_mask,
                        __ATOMIC_ACQUIRE) != 0U ||
        __atomic_load_n(&address_space->pending_shootdowns,
                        __ATOMIC_ACQUIRE) != 0U ||
        __atomic_load_n(&address_space->active_operations,
                        __ATOMIC_ACQUIRE) != 0U)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    /*
     * Detach the user table tree while serialized, then free it (and every
     * demand-allocated leaf frame) after dropping the global paging lock: the
     * tree is unreachable from any CPU here, and a large address space must
     * not stall unrelated map/unmap/activation work while it is walked.
     */
    uint64_t detached = paging_detach_user_page_tables(address_space);
    for (uint32_t i = 0; i < PAGING_TABLE_ENTRIES; i++)
        address_space->directory[i] = 0;

    vm_space_clear(&address_space->vm);
    address_space->active_cpu_mask = 0;
    __atomic_store_n(&address_space->used, 0, __ATOMIC_RELEASE);
    paging_lock_release(saved_flags);

    uint32_t freed = paging_free_detached_user_tables(detached);
    if (demand_frames_out)
        *demand_frames_out = freed;
    return 1;
}

#ifdef VANTAOS_SELF_TEST
/*
 * Exercise the address-space pool at its real capacity and prove that an
 * in-flight page-table operation pins the object against teardown.
 *
 * This lives in the paging subsystem so the test uses the same private
 * lifetime/locking contract as production mapping operations.
 */
int paging_selftest_address_space_lifecycle(void)
{
    paging_address_space_t* spaces[PAGING_ADDRESS_SPACE_MAX] = {0};
    uint32_t created = 0U;
    int ok = 1;

    for (; created < PAGING_ADDRESS_SPACE_MAX; created++)
    {
        spaces[created] = paging_create_address_space();
        if (!spaces[created])
        {
            ok = 0;
            break;
        }
    }

    paging_address_space_t* overflow = paging_create_address_space();
    if (created != PAGING_ADDRESS_SPACE_MAX || overflow != NULL)
        ok = 0;

    if (created != 0U)
    {
        uint64_t saved_flags = 0U;
        if (!paging_space_lock_acquire(spaces[0], &saved_flags))
            ok = 0;
        else
        {
            if (paging_destroy_address_space(spaces[0]) ||
                __atomic_load_n(&spaces[0]->active_operations,
                                __ATOMIC_ACQUIRE) != 1U)
                ok = 0;
            paging_space_lock_release(spaces[0], saved_flags);
            if (__atomic_load_n(&spaces[0]->active_operations,
                                __ATOMIC_ACQUIRE) != 0U)
                ok = 0;
        }
    }

    if (overflow && !paging_destroy_address_space(overflow))
        ok = 0;

    for (uint32_t i = 0U; i < created; i++)
    {
        if (!paging_destroy_address_space(spaces[i]))
        {
            ok = 0;
            continue;
        }
        if (__atomic_load_n(&spaces[i]->used, __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&spaces[i]->active_cpu_mask,
                            __ATOMIC_ACQUIRE) != 0U ||
            __atomic_load_n(&spaces[i]->active_operations,
                            __ATOMIC_ACQUIRE) != 0U ||
            __atomic_load_n(&spaces[i]->pending_shootdowns,
                            __ATOMIC_ACQUIRE) != 0U)
            ok = 0;
    }

    /* The first released slot must be reusable with clean lifecycle state. */
    paging_address_space_t* reused = paging_create_address_space();
    if (!reused)
        ok = 0;
    else
    {
        if (reused->active_cpu_mask != 0U ||
            reused->active_operations != 0U ||
            reused->pending_shootdowns != 0U ||
            !paging_destroy_address_space(reused))
            ok = 0;
    }

    return ok;
}
#endif

static void paging_switch_address_space_locked(
    paging_address_space_t* address_space)
{
    if (!address_space || !address_space->used)
        return;

    cpu_local_t* local = cpu_local_current();
    if (local && local->self == local && local->online != 0U)
    {
        paging_address_space_t* old_space = __atomic_load_n(
            &local->current_address_space, __ATOMIC_ACQUIRE);
        if (old_space == address_space)
            return;

        uint32_t bit = 1U << local->logical_id;
        if (old_space)
            __atomic_fetch_and(&old_space->active_cpu_mask, ~bit,
                               __ATOMIC_RELEASE);
        __atomic_fetch_or(&address_space->active_cpu_mask, bit,
                          __ATOMIC_RELEASE);

        /*
         * Publish the target before loading CR3. If a concurrent shootdown
         * sees this CPU as active, its IPI is handled after this switch and
         * invalidates the target address space; otherwise the CR3 reload
         * itself flushes stale non-global translations.
         */
        __atomic_store_n(&local->current_address_space, address_space,
                         __ATOMIC_RELEASE);
    }
    else
    {
        if (fallback_current_address_space == address_space)
            return;
        fallback_current_address_space = address_space;
    }

    load_page_table(address_space->directory_physical);
}

void paging_switch_address_space(paging_address_space_t* address_space)
{
    uint64_t saved_flags = paging_lock_acquire();
    if (!address_space || !address_space->used)
    {
        paging_lock_release(saved_flags);
        return;
    }

    paging_switch_address_space_locked(address_space);
    paging_lock_release(saved_flags);
}

int paging_register_cpu(uint32_t logical_id,
                        paging_address_space_t* address_space)
{
    if (logical_id >= CPU_LOCAL_MAX || !address_space ||
        !address_space->used)
        return 0;

    uint64_t saved_flags = paging_lock_acquire();
    cpu_local_t* local = cpu_local_current();
    if (!local || local->self != local || local->logical_id != logical_id ||
        local->current_address_space != address_space)
    {
        paging_lock_release(saved_flags);
        return 0;
    }

    __atomic_fetch_or(&address_space->active_cpu_mask, 1U << logical_id,
                      __ATOMIC_RELEASE);
    paging_lock_release(saved_flags);
    return 1;
}

paging_address_space_t* paging_get_kernel_address_space(void)
{
    return &kernel_address_space;
}

paging_address_space_t* paging_get_current_address_space(void)
{
    return paging_current();
}
