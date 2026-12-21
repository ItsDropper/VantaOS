#define _GNU_SOURCE
#include "acpi.h"
#include "vanta_boot_info.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
const vanta_boot_info_t* kernel_get_boot_info(void) { return NULL; }
/* Host model of the kernel's on-demand 1-3 GiB firmware-table window. */
static int firmware_window_enabled = 1;
static unsigned firmware_window_requests;
int paging_map_firmware_range(uint64_t address, uint64_t length)
{
    if (length == 0U || address == 0U ||
        length > UINT64_MAX - address) return 0;
    uint64_t end = address + length;
    if (end <= 0x40000000ULL) return 1;
    if (address < 0xC0000000ULL && end > 0xC0000000ULL) return 0;
    if (address >= 0xC0000000ULL && end > 0x100000000ULL) return 0;
    if (end > 0x100000000ULL) return 0;
    ++firmware_window_requests;
    return firmware_window_enabled;
}
uintptr_t paging_firmware_virtual_address(uint64_t address, uint64_t length)
{
    if (!paging_map_firmware_range(address, length)) return 0U;
    if (address >= 0xC0000000ULL && address < 0x100000000ULL)
        return (uintptr_t)(0x100000000ULL + address - 0xC0000000ULL);
    if (address >= 0x100000000ULL) return 0U;
    return (uintptr_t)address;
}
void serial_write(const char* s) { (void)s; }
void serial_write_bytes(const char* s, size_t n) { (void)s; (void)n; }
static void checksum(uint8_t* p, size_t n, size_t at)
{
    p[at] = 0U; uint8_t sum = 0U;
    for (size_t i = 0U; i < n; ++i) sum = (uint8_t)(sum + p[i]);
    p[at] = (uint8_t)(0U - sum);
}
static void table(uint8_t* p, const char* sig, uint32_t n)
{
    memset(p, 0, n); memcpy(p, sig, 4U); *(uint32_t*)(p + 4U) = n;
}
int main(void)
{
    uint8_t* mem = mmap((void*)0xE0000U, 0x80000U,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS |
        MAP_FIXED_NOREPLACE, -1, 0);
    if (mem == MAP_FAILED) { perror("ACPI mmap"); return 1; }
    memset(mem, 0, 0x80000U);
    uint8_t* rsdp=mem, *rsdt=(uint8_t*)0x101000U;
    uint8_t* fadt=(uint8_t*)0x102000U, *dsdt=(uint8_t*)0x103000U;
    uint8_t* xsdt=(uint8_t*)0x106000U;
    uint8_t* ssdt=(uint8_t*)0x104000U;
    uint8_t* madt=(uint8_t*)0x105000U;
    table(rsdt,"RSDT",48U); *(uint32_t*)(rsdt+36U)=0x102000U;
    *(uint32_t*)(rsdt+40U)=0x104000U;
    *(uint32_t*)(rsdt+44U)=0x105000U; checksum(rsdt,48U,9U);
    table(fadt,"FACP",148U); fadt[8U]=6U; *(uint32_t*)(fadt+40U)=0x103000U;
    *(uint16_t*)(fadt+46U)=9U; *(uint64_t*)(fadt+140U)=0x103000U;
    checksum(fadt,148U,9U);
    table(dsdt,"DSDT",40U); checksum(dsdt,40U,9U);
    table(ssdt,"SSDT",40U); checksum(ssdt,40U,9U);
    memcpy(rsdp,"RSD PTR ",8U); rsdp[15U]=1U;
    *(uint32_t*)(rsdp+16U)=0x101000U; checksum(rsdp,20U,8U);

    acpi_table_inventory_t info;
    assert(acpi_discover_tables(&info));
    assert(info.dsdt_address==0x103000U && info.dsdt_length==40U);
    assert(info.sci_interrupt==9U && info.fadt_revision==6U);
    assert(info.ssdt_count==1U && info.ssdt_total==1U);
    assert(info.ssdt_addresses[0]==0x104000U && info.ssdt_lengths[0]==40U);

    /*
     * ACPI 2.0+ prefers a valid XSDT, but a damaged extension must not make
     * an otherwise valid legacy RSDT unusable. Exercise both root formats
     * and malformed extension/root fallback through the real discovery path.
     */
    table(xsdt, "XSDT", 60U);
    *(uint64_t*)(xsdt + 36U) = 0x102000U;
    *(uint64_t*)(xsdt + 44U) = 0x104000U;
    *(uint64_t*)(xsdt + 52U) = 0x105000U;
    checksum(xsdt, 60U, 9U);
    rsdp[15U] = 2U;
    *(uint32_t*)(rsdp + 20U) = 36U;
    *(uint64_t*)(rsdp + 24U) = 0x106000U;
    checksum(rsdp, 20U, 8U);
    checksum(rsdp, 36U, 32U);

    /* Extended RSDP data beyond the fixed v2 prefix remains checksum-covered. */
    *(uint32_t*)(rsdp + 20U) = 40U;
    checksum(rsdp, 40U, 32U);
    assert(acpi_discover_tables(&info));
    *(uint32_t*)(rsdp + 20U) = 36U;
    checksum(rsdp, 36U, 32U);

    /* A valid XSDT remains preferred even when the legacy root is damaged. */
    rsdt[9U] ^= 1U;
    assert(acpi_discover_tables(&info));
    assert(info.dsdt_address == 0x103000U);
    rsdt[9U] ^= 1U;

    /* An invalid XSDT checksum falls back to the valid RSDT. */
    xsdt[9U] ^= 1U;
    assert(acpi_discover_tables(&info));
    xsdt[9U] ^= 1U;

    /* A valid legacy checksum with a corrupt extended checksum is recoverable. */
    rsdp[32U] ^= 1U;
    assert(acpi_discover_tables(&info));
    rsdp[32U] ^= 1U;

    /* Invalid extension lengths and an unmappable XSDT pointer also fall back. */
    *(uint32_t*)(rsdp + 20U) = 20U;
    assert(acpi_discover_tables(&info));
    *(uint32_t*)(rsdp + 20U) = 4097U;
    assert(acpi_discover_tables(&info));
    *(uint32_t*)(rsdp + 20U) = 36U;
    *(uint64_t*)(rsdp + 24U) = 0xFFFFFFFFFFFFF000ULL;
    checksum(rsdp, 36U, 32U);
    assert(acpi_discover_tables(&info));

    /* A bad XSDT signature is rejected without discarding the RSDT. */
    *(uint64_t*)(rsdp + 24U) = 0x106000U;
    xsdt[0] = 'B';
    checksum(xsdt, 60U, 9U);
    checksum(rsdp, 36U, 32U);
    assert(acpi_discover_tables(&info));
    memcpy(xsdt, "XSDT", 4U);
    checksum(xsdt, 60U, 9U);

    /* A checksummed XSDT with a partial 64-bit entry is rejected. */
    *(uint32_t*)(xsdt + 4U) = 59U;
    checksum(xsdt, 59U, 9U);
    assert(acpi_discover_tables(&info));
    *(uint32_t*)(xsdt + 4U) = 60U;
    checksum(xsdt, 60U, 9U);

    /* Neither root being valid must fail closed instead of returning partial data. */
    rsdt[9U] ^= 1U;
    xsdt[9U] ^= 1U;
    assert(!acpi_discover_tables(&info));
    rsdt[9U] ^= 1U;
    xsdt[9U] ^= 1U;

    /* Restore the original RSDP v1 fixture for the remaining RSDT tests. */
    rsdp[15U] = 1U;
    checksum(rsdp, 20U, 8U);

    /*
     * A valid MADT may relocate the local APIC with its 64-bit type-5
     * address-override record. Keep the table itself below 3 GiB while
     * exercising a controller MMIO base above 4 GiB.
     */
    table(madt,"APIC",76U);
    *(uint32_t*)(madt+36U)=0xFEE00000U;
    madt[44U]=0U; madt[45U]=8U; madt[46U]=0U; madt[47U]=0U;
    *(uint32_t*)(madt+48U)=1U;
    madt[52U]=1U; madt[53U]=12U; madt[54U]=1U;
    *(uint32_t*)(madt+56U)=0xFEC00000U;
    *(uint32_t*)(madt+60U)=0U;
    madt[64U]=5U; madt[65U]=12U;
    *(uint64_t*)(madt+68U)=0x1FEE00000ULL;
    checksum(madt,76U,9U);
    acpi_platform_info_t platform;
    assert(acpi_discover_platform(&platform));
    assert(platform.local_apic_address==0x1FEE00000ULL);
    assert(platform.io_apic_address==0xFEC00000U);
    assert(platform.cpu_count==1U);

    /*
     * Exercise the topology records used by SMP and interrupt routing:
     * an ISA IRQ override and an x2APIC CPU whose ID cannot fit in the
     * legacy eight-bit Local APIC record.
     */
    uint8_t valid_madt[102U];
    memcpy(valid_madt, madt, 76U);
    madt[76U] = 2U; madt[77U] = 10U;
    madt[78U] = 0U; madt[79U] = 9U;
    *(uint32_t*)(madt + 80U) = 20U;
    *(uint16_t*)(madt + 84U) = 0x000FU;
    madt[86U] = 9U; madt[87U] = 16U;
    *(uint32_t*)(madt + 90U) = 0x1234U;
    *(uint32_t*)(madt + 94U) = 1U;
    *(uint32_t*)(madt + 98U) = 7U;
    *(uint32_t*)(madt + 4U) = 102U;
    checksum(madt, 102U, 9U);
    memcpy(valid_madt, madt, sizeof(valid_madt));
    assert(acpi_discover_platform(&platform));
    assert(platform.cpu_count == 2U);
    assert(platform.cpu_apic_ids[1] == 0x1234U);
    assert(platform.override_count == 1U);
    assert(platform.overrides[0].source_irq == 9U);
    assert(platform.overrides[0].gsi == 20U);
    assert(platform.overrides[0].flags == 0x000FU);

    /* Known records with truncated payloads must invalidate the whole MADT. */
    madt[87U] = 12U;
    checksum(madt, 102U, 9U);
    assert(!acpi_discover_platform(&platform));
    memcpy(madt, valid_madt, sizeof(valid_madt));
    madt[77U] = 8U;
    checksum(madt, 102U, 9U);
    assert(!acpi_discover_platform(&platform));
    memcpy(madt, valid_madt, sizeof(valid_madt));

    /* A valid prefix plus an orphan byte is a truncated MADT, not success. */
    madt[102U] = 0U;
    *(uint32_t*)(madt + 4U) = 103U;
    checksum(madt, 103U, 9U);
    assert(!acpi_discover_platform(&platform));
    memcpy(madt, valid_madt, sizeof(valid_madt));

    /* A zero-length subtable is rejected without advancing the parser. */
    madt[77U] = 0U;
    checksum(madt, 102U, 9U);
    assert(!acpi_discover_platform(&platform));
    memcpy(madt, valid_madt, sizeof(valid_madt));
    *(uint32_t*)(madt + 4U) = 76U;
    checksum(madt, 76U, 9U);

    /* An invalid extended pointer must fall back to the legacy DSDT. */
    *(uint64_t*)(fadt+140U)=0x105000U; checksum(fadt,148U,9U);
    assert(acpi_discover_tables(&info) && info.dsdt_address==0x103000U);
    dsdt[9U]^=0x80U; assert(!acpi_discover_tables(&info)); dsdt[9U]^=0x80U;
    rsdt[9U]^=1U; assert(!acpi_discover_tables(&info));
    rsdt[9U]^=1U;
    /* Oversized firmware lengths are rejected before checksum traversal. */
    *(uint32_t*)(rsdt+4U)=16U*1024U*1024U+1U;
    assert(!acpi_discover_tables(&info));
    assert(!acpi_discover_tables(NULL));

    /* Tables above the permanent 1 GiB identity map need the firmware window. */
    uint8_t* high = mmap((void*)0x70000000U, 0x10000U,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS |
        MAP_FIXED_NOREPLACE, -1, 0);
    if (high == MAP_FAILED) { perror("ACPI high mmap"); return 1; }
    memset(high, 0, 0x10000U);
    uint8_t* hrsdt=high+0x1000U, *hfadt=high+0x2000U, *hdsdt=high+0x3000U;
    table(hrsdt,"RSDT",40U); *(uint32_t*)(hrsdt+36U)=0x70002000U;
    checksum(hrsdt,40U,9U);
    table(hfadt,"FACP",148U); hfadt[8U]=6U; *(uint32_t*)(hfadt+40U)=0x70003000U;
    *(uint16_t*)(hfadt+46U)=9U; checksum(hfadt,148U,9U);
    table(hdsdt,"DSDT",40U); checksum(hdsdt,40U,9U);
    *(uint32_t*)(rsdp+16U)=0x70001000U; checksum(rsdp,20U,8U);
    firmware_window_requests = 0U;
    assert(acpi_discover_tables(&info));
    assert(info.dsdt_address==0x70003000U && info.sci_interrupt==9U);
    assert(firmware_window_requests > 0U);

    /*
     * ACPI roots and child tables may be allocated in the 3-4 GiB physical
     * range. The kernel exposes that range at the 4-5 GiB virtual alias so
     * it cannot overwrite the heap or MMIO windows.
     */
    uint8_t* high_alias = mmap((void*)0x110000000ULL, 0x10000U,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS |
        MAP_FIXED_NOREPLACE, -1, 0);
    if (high_alias == MAP_FAILED) { perror("ACPI 3-4 GiB alias mmap"); return 1; }
    assert(paging_firmware_virtual_address(0xBFFFFFF0ULL, 0x100U) == 0U);
    assert(paging_firmware_virtual_address(0xFFFFFFF0ULL, 0x100U) == 0U);
    memset(high_alias, 0, 0x10000U);
    uint8_t* alias_rsdt = high_alias + 0x1000U;
    uint8_t* alias_fadt = high_alias + 0x2000U;
    uint8_t* alias_dsdt = high_alias + 0x3000U;
    uint8_t* alias_madt = high_alias + 0x4000U;
    table(alias_rsdt, "RSDT", 44U);
    *(uint32_t*)(alias_rsdt + 36U) = 0xD0002000U;
    *(uint32_t*)(alias_rsdt + 40U) = 0xD0004000U;
    checksum(alias_rsdt, 44U, 9U);
    table(alias_fadt, "FACP", 148U);
    alias_fadt[8U] = 6U;
    *(uint32_t*)(alias_fadt + 40U) = 0xD0003000U;
    *(uint16_t*)(alias_fadt + 46U) = 9U;
    checksum(alias_fadt, 148U, 9U);
    table(alias_dsdt, "DSDT", 40U);
    checksum(alias_dsdt, 40U, 9U);
    table(alias_madt, "APIC", 76U);
    *(uint32_t*)(alias_madt + 36U) = 0xFEE00000U;
    alias_madt[44U] = 0U; alias_madt[45U] = 8U;
    alias_madt[46U] = 0U; alias_madt[47U] = 0U;
    *(uint32_t*)(alias_madt + 48U) = 1U;
    alias_madt[52U] = 1U; alias_madt[53U] = 12U;
    alias_madt[54U] = 1U;
    *(uint32_t*)(alias_madt + 56U) = 0xFEC00000U;
    *(uint32_t*)(alias_madt + 60U) = 0U;
    alias_madt[64U] = 5U; alias_madt[65U] = 12U;
    *(uint64_t*)(alias_madt + 68U) = 0x1FEE00000ULL;
    checksum(alias_madt, 76U, 9U);
    *(uint32_t*)(rsdp + 16U) = 0xD0001000U;
    checksum(rsdp, 20U, 8U);
    firmware_window_requests = 0U;
    assert(acpi_discover_tables(&info));
    assert(info.dsdt_address == 0xD0003000U && info.sci_interrupt == 9U);
    assert(firmware_window_requests > 0U);
    acpi_platform_info_t alias_platform;
    assert(acpi_discover_platform(&alias_platform));
    assert(alias_platform.local_apic_address == 0x1FEE00000ULL);
    assert(alias_platform.io_apic_address == 0xFEC00000U);
    assert(alias_platform.cpu_count == 1U);

    /* If the alias cannot be mapped, discovery fails closed. */
    firmware_window_enabled = 0;
    assert(!acpi_discover_tables(&info));
    firmware_window_enabled = 1;
    *(uint32_t*)(rsdp + 16U) = 0x70001000U;
    checksum(rsdp, 20U, 8U);
    assert(munmap(high_alias,0x10000U)==0);
    assert(munmap(high,0x10000U)==0);
    assert(munmap(mem,0x80000U)==0);
    puts("ACPI table discovery tests passed");
    return 0;
}
