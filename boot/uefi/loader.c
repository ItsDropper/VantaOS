/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include <efi.h>
#include <efilib.h>
#include <elf.h>
#include <stdint.h>
#include <stddef.h>

#include "vanta_boot_info.h"
#include "vanta_uefi_options.h"
#include "graphics_framebuffer.h"

#define UEFI_KERNEL_PATH L"\\EFI\\VANTA\\KERNEL.ELF"
#define UEFI_MAX_KERNEL_SIZE (64U * 1024U * 1024U)
#define UEFI_INITIAL_MEMORY_MAP_SIZE (256U * 1024U)
#define UEFI_MAX_MEMORY_MAP_SIZE (16U * 1024U * 1024U)
#define UEFI_MEMORY_DESCRIPTOR_VERSION 1U
#define UEFI_MAX_PHYSICAL_ADDRESS 0x100000000ULL
/* The permanent kernel page tables identity-map only the first 1 GiB. */
#define UEFI_MAX_KERNEL_PHYSICAL_ADDRESS 0x40000000ULL
#define UEFI_MAX_FRAMEBUFFER_SPAN (128ULL * 1024ULL * 1024ULL)
#define UEFI_MAX_FRAMEBUFFER_PAGES 32768U

static void port_out8(UINT16 port, UINT8 value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static UINT8 port_in8(UINT16 port)
{
    UINT8 value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void serial_initialize(void)
{
    port_out8(0x3F9, 0x00);
    port_out8(0x3FB, 0x80);
    port_out8(0x3F8, 0x01);
    port_out8(0x3F9, 0x00);
    port_out8(0x3FB, 0x03);
    port_out8(0x3FA, 0xC7);
    port_out8(0x3FC, 0x0B);
}

static void serial_write(const char* text)
{
    if (!text)
        return;
    while (*text)
    {
        UINT8 value = (UINT8)*text++;
#ifdef VANTAOS_DEBUG_PORT
        /* Debugcon is independent of UART readiness in QEMU and CI. */
        port_out8(0x00E9, value);
#endif
        UINTN spin;
        for (spin = 0; spin < 4096U; ++spin)
            if (port_in8(0x3FD) & 0x20U)
                break;
        if (spin != 4096U)
            port_out8(0x3F8, value);
    }
}

static void serial_write_hex64(UINT64 value)
{
    static const char digits[] = "0123456789ABCDEF";
    for (int shift = 60; shift >= 0; shift -= 4)
        serial_write((char[2]){ digits[(value >> shift) & 0x0FU], '\0' });
}

static UINT64 read_cr3(void)
{
    UINT64 value;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(value));
    return value;
}

static UINT64 read_cr4(void)
{
    UINT64 value;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(value));
    return value;
}

static UINT64 read_efer(void)
{
    UINT32 low, high;
    __asm__ volatile (
        "rdmsr"
        : "=a"(low), "=d"(high)
        : "c"(0xC0000080U)
    );
    return ((UINT64)high << 32) | low;
}

static void serial_write_hex8(UINT8 value)
{
    static const char digits[] = "0123456789ABCDEF";
    char output[3] = {
        digits[value >> 4],
        digits[value & 0x0FU],
        '\0'
    };
    serial_write(output);
}

/* Inspect the active firmware translation for the kernel entry before handoff. */
static void diagnose_kernel_entry_mapping(UINT64 address)
{
    const UINT64 address_mask = 0x000FFFFFFFFFF000ULL;
    UINT64 cr3 = read_cr3();
    UINT64 cr4 = read_cr4();
    UINT64 efer = read_efer();
    UINT64 table = cr3 & address_mask;
    UINT64 effective_nx = 0;
    int levels = (cr4 & (1ULL << 12)) ? 5 : 4;
    int mapped = 1;

    serial_write("VANTAOS_UEFI_HANDOFF_CR3=");
    serial_write_hex64(cr3);
    serial_write("\nVANTAOS_UEFI_HANDOFF_CR4=");
    serial_write_hex64(cr4);
    serial_write("\nVANTAOS_UEFI_HANDOFF_EFER=");
    serial_write_hex64(efer);
    serial_write("\nVANTAOS_UEFI_HANDOFF_PAGING_LEVELS=");
    serial_write(levels == 5 ? "5\n" : "4\n");

    for (int level = levels; level >= 1; --level)
    {
        UINTN shift = 12U + 9U * (UINTN)(level - 1);
        UINTN index = (UINTN)((address >> shift) & 0x1FFU);
        volatile UINT64* entries = (volatile UINT64*)(UINTN)table;
        UINT64 entry = entries[index];

        serial_write("VANTAOS_UEFI_HANDOFF_L");
        serial_write(level == 5 ? "5" : level == 4 ? "4" :
                     level == 3 ? "3" : level == 2 ? "2" : "1");
        serial_write("E=");
        serial_write_hex64(entry);
        serial_write("\n");

        if (!(entry & 1ULL))
        {
            mapped = 0;
            break;
        }

        effective_nx |= entry & (1ULL << 63);
        if ((level == 3 || level == 2) && (entry & (1ULL << 7)))
            break;

        table = entry & address_mask;
    }

    if (!mapped)
        serial_write("VANTAOS_UEFI_ENTRY_PAGE_NOT_PRESENT\n");
    else if ((efer & (1ULL << 11)) && effective_nx)
        serial_write("VANTAOS_UEFI_ENTRY_PAGE_NX\n");
    else
    {
        serial_write("VANTAOS_UEFI_ENTRY_PAGE_EXECUTABLE\n");
        serial_write("VANTAOS_UEFI_ENTRY_BYTES=");
        const volatile UINT8* bytes = (const volatile UINT8*)(UINTN)address;
        for (UINTN i = 0; i < 8U; ++i)
        {
            serial_write_hex8(bytes[i]);
            serial_write(i == 7U ? "\n" : " ");
        }
    }
}

static void zero_bytes(void* destination, UINTN length)
{
    UINT8* bytes = (UINT8*)destination;
    for (UINTN i = 0; i < length; i++)
        bytes[i] = 0;
}

/*
 * These helpers use the compiler's SysV ABI. Do not call gnu-efi's
 * SetMem/CopyMem entry points here: those library routines use EFIAPI
 * (Microsoft x64 ABI), while this loader's internal helpers do not.
 */
static void copy_bytes(void* destination, const void* source, UINTN length)
{
    UINT8* output = (UINT8*)destination;
    const UINT8* input = (const UINT8*)source;
    for (UINTN i = 0; i < length; ++i)
        output[i] = input[i];
}

static int guid_equal(const EFI_GUID* a, const EFI_GUID* b)
{
    if (!a || !b || a->Data1 != b->Data1 ||
        a->Data2 != b->Data2 || a->Data3 != b->Data3)
        return 0;

    for (UINTN i = 0; i < sizeof(a->Data4); i++)
        if (a->Data4[i] != b->Data4[i])
            return 0;

    return 1;
}

static UINT64 align_down_page(UINT64 address)
{
    return address & ~(EFI_PAGE_SIZE - 1ULL);
}

static int align_up_page(UINT64 address, UINT64* result)
{
    if (!result || address > UINT64_MAX - (EFI_PAGE_SIZE - 1ULL))
        return 0;
    *result = (address + EFI_PAGE_SIZE - 1ULL) & ~(EFI_PAGE_SIZE - 1ULL);
    return 1;
}

static UINT32 normalize_efi_memory_type(UINT32 type)
{
    switch (type)
    {
        case EfiConventionalMemory:
            return VANTA_MEMORY_USABLE;
        case EfiACPIReclaimMemory:
            return VANTA_MEMORY_ACPI_RECLAIMABLE;
        case EfiACPIMemoryNVS:
            return VANTA_MEMORY_ACPI_NVS;
        case EfiUnusableMemory:
            return VANTA_MEMORY_BAD;
        default:
            /* Conservative: firmware, loader, MMIO, and unknown memory stay reserved. */
            return VANTA_MEMORY_RESERVED;
    }
}

static int installed_storage_writes_allowed(EFI_FILE_PROTOCOL* root)
{
    static const char expected[] = "VANTAOS_INSTALLED_SYSTEM=1\n";
    EFI_FILE_PROTOCOL* marker = NULL;
    UINT8 contents[sizeof(expected) - 1U];
    UINT8 trailing = 0U;
    UINTN bytes_read = sizeof(contents);
    UINTN trailing_read = 1U;

    if (!root || EFI_ERROR(uefi_call_wrapper(
            root->Open, 5, root, &marker,
            L"\\EFI\\VANTA\\WRITABLE.CFG", EFI_FILE_MODE_READ, 0U)) ||
        !marker)
        return 0;

    EFI_STATUS status = uefi_call_wrapper(
        marker->Read, 3, marker, &bytes_read, contents);
    int valid = !EFI_ERROR(status) && bytes_read == sizeof(contents);
    for (UINTN i = 0U; valid && i < sizeof(contents); ++i)
        if (contents[i] != (UINT8)expected[i])
            valid = 0;

    if (valid) {
        status = uefi_call_wrapper(
            marker->Read, 3, marker, &trailing_read, &trailing);
        valid = !EFI_ERROR(status) && trailing_read == 0U;
    }

    uefi_call_wrapper(marker->Close, 1, marker);
    return valid;
}

static EFI_STATUS open_kernel_file(
    EFI_HANDLE image_handle,
    EFI_FILE_PROTOCOL** out_file,
    UINT8** out_contents,
    UINTN* out_size,
    int* out_allow_storage_writes,
    int* out_recovery_requested
)
{
    EFI_STATUS status;
    EFI_LOADED_IMAGE* loaded_image = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* filesystem = NULL;
    EFI_FILE_PROTOCOL* root = NULL;
    EFI_FILE_PROTOCOL* file = NULL;
    EFI_FILE_INFO* file_info = NULL;
    UINT8* contents = NULL;
    UINTN info_size = 0;

    status = uefi_call_wrapper(
        BS->HandleProtocol, 3, image_handle, &LoadedImageProtocol,
        (void**)&loaded_image
    );
    if (EFI_ERROR(status) || !loaded_image)
        return EFI_LOAD_ERROR;

    if (!out_recovery_requested)
        return EFI_INVALID_PARAMETER;
    *out_recovery_requested = vanta_uefi_recovery_requested(
        (const uint16_t*)loaded_image->LoadOptions,
        (uint32_t)loaded_image->LoadOptionsSize
    );

    status = uefi_call_wrapper(
        BS->HandleProtocol, 3, loaded_image->DeviceHandle,
        &FileSystemProtocol, (void**)&filesystem
    );
    if (EFI_ERROR(status) || !filesystem)
        return EFI_LOAD_ERROR;

    status = uefi_call_wrapper(filesystem->OpenVolume, 2, filesystem, &root);
    if (EFI_ERROR(status) || !root)
        return EFI_LOAD_ERROR;

    if (!out_allow_storage_writes)
    {
        uefi_call_wrapper(root->Close, 1, root);
        return EFI_INVALID_PARAMETER;
    }
    *out_allow_storage_writes = installed_storage_writes_allowed(root);

    status = uefi_call_wrapper(
        root->Open, 5, root, &file, UEFI_KERNEL_PATH,
        EFI_FILE_MODE_READ, 0
    );
    uefi_call_wrapper(root->Close, 1, root);
    if (EFI_ERROR(status) || !file)
        return EFI_NOT_FOUND;

    status = uefi_call_wrapper(
        file->GetInfo, 4, file, &gEfiFileInfoGuid, &info_size, NULL
    );
    if (status != EFI_BUFFER_TOO_SMALL || info_size < sizeof(EFI_FILE_INFO))
    {
        uefi_call_wrapper(file->Close, 1, file);
        return EFI_LOAD_ERROR;
    }

    status = uefi_call_wrapper(BS->AllocatePool, 3, EfiLoaderData,
                               info_size, (void**)&file_info);
    if (EFI_ERROR(status) || !file_info)
    {
        uefi_call_wrapper(file->Close, 1, file);
        return EFI_OUT_OF_RESOURCES;
    }

    status = uefi_call_wrapper(
        file->GetInfo, 4, file, &gEfiFileInfoGuid, &info_size, file_info
    );
    if (EFI_ERROR(status) || file_info->FileSize == 0 ||
        file_info->FileSize > UEFI_MAX_KERNEL_SIZE ||
        file_info->FileSize > (UINT64)(~(UINTN)0))
    {
        uefi_call_wrapper(BS->FreePool, 1, file_info);
        uefi_call_wrapper(file->Close, 1, file);
        return EFI_LOAD_ERROR;
    }

    UINTN file_size = (UINTN)file_info->FileSize;
    uefi_call_wrapper(BS->FreePool, 1, file_info);

    status = uefi_call_wrapper(
        BS->AllocatePool, 3, EfiLoaderData, file_size, (void**)&contents
    );
    if (EFI_ERROR(status) || !contents)
    {
        uefi_call_wrapper(file->Close, 1, file);
        return EFI_OUT_OF_RESOURCES;
    }

    UINTN bytes_read = file_size;
    status = uefi_call_wrapper(file->Read, 3, file, &bytes_read, contents);
    uefi_call_wrapper(file->Close, 1, file);
    if (EFI_ERROR(status) || bytes_read != file_size)
    {
        uefi_call_wrapper(BS->FreePool, 1, contents);
        return EFI_LOAD_ERROR;
    }

    *out_file = NULL;
    *out_contents = contents;
    *out_size = file_size;
    return EFI_SUCCESS;
}

static EFI_STATUS load_elf64(
    const UINT8* file,
    UINTN file_size,
    UINT64* out_image_start,
    UINT64* out_image_end,
    UINT64* out_entry
)
{
    if (!file || !out_image_start || !out_image_end || !out_entry ||
        file_size < sizeof(Elf64_Ehdr))
    {
        serial_write("VANTAOS_UEFI_ELF_HEADER_SIZE_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    const Elf64_Ehdr* header = (const Elf64_Ehdr*)file;
    if (header->e_ident[EI_MAG0] != ELFMAG0 ||
        header->e_ident[EI_MAG1] != ELFMAG1 ||
        header->e_ident[EI_MAG2] != ELFMAG2 ||
        header->e_ident[EI_MAG3] != ELFMAG3 ||
        header->e_ident[EI_CLASS] != ELFCLASS64 ||
        header->e_ident[EI_DATA] != ELFDATA2LSB ||
        header->e_version != EV_CURRENT ||
        header->e_type != ET_DYN ||
        header->e_machine != EM_X86_64 ||
        header->e_ehsize != sizeof(Elf64_Ehdr) ||
        header->e_phentsize != sizeof(Elf64_Phdr) ||
        header->e_phnum == 0U || header->e_phnum > 128U)
    {
        serial_write("VANTAOS_UEFI_ELF_HEADER_INVALID_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    if (header->e_phoff > file_size ||
        (UINT64)header->e_phnum >
            (UINT64)(file_size - (UINTN)header->e_phoff) /
                sizeof(Elf64_Phdr))
    {
        serial_write("VANTAOS_UEFI_ELF_PROGRAM_TABLE_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    const Elf64_Phdr* phdrs =
        (const Elf64_Phdr*)(file + (UINTN)header->e_phoff);
    UINT64 image_start = UINT64_MAX;
    UINT64 image_end = 0U;
    int entry_is_executable = 0;
    const Elf64_Phdr* dynamic_phdr = NULL;
    UINTN load_segment_count = 0U;

    for (UINTN i = 0U; i < header->e_phnum; i++)
    {
        const Elf64_Phdr* ph = &phdrs[i];
        if (ph->p_type == PT_DYNAMIC)
        {
            if (dynamic_phdr || ph->p_filesz == 0U ||
                ph->p_filesz > ph->p_memsz ||
                ph->p_offset > file_size ||
                ph->p_filesz > file_size - (UINTN)ph->p_offset ||
                (ph->p_filesz % sizeof(Elf64_Dyn)) != 0U)
            {
                serial_write("VANTAOS_UEFI_ELF_DYNAMIC_SEGMENT_FAIL\n");
                return EFI_LOAD_ERROR;
            }
            dynamic_phdr = ph;
            continue;
        }
        if (ph->p_type != PT_LOAD)
            continue;

        load_segment_count++;
        if (ph->p_memsz == 0U || ph->p_filesz > ph->p_memsz ||
            ph->p_offset > file_size ||
            ph->p_filesz > file_size - (UINTN)ph->p_offset ||
            ph->p_vaddr > UINT64_MAX - ph->p_memsz)
        {
            serial_write("VANTAOS_UEFI_ELF_SEGMENT_INVALID_FAIL\n");
            return EFI_LOAD_ERROR;
        }

        UINT64 segment_end = ph->p_vaddr + ph->p_memsz;
        if (segment_end > UEFI_MAX_KERNEL_PHYSICAL_ADDRESS)
        {
            serial_write("VANTAOS_UEFI_ELF_SEGMENT_ABOVE_LIMIT_FAIL\n");
            return EFI_UNSUPPORTED;
        }

        for (UINTN previous = 0U; previous < i; previous++)
        {
            const Elf64_Phdr* other = &phdrs[previous];
            if (other->p_type != PT_LOAD || other->p_memsz == 0U)
                continue;
            UINT64 other_end = other->p_vaddr + other->p_memsz;
            if (ph->p_vaddr < other_end && other->p_vaddr < segment_end)
            {
                serial_write("VANTAOS_UEFI_ELF_SEGMENT_OVERLAP_FAIL\n");
                return EFI_LOAD_ERROR;
            }
        }

        if (ph->p_align > 1U &&
            ((ph->p_align & (ph->p_align - 1U)) != 0U ||
             (ph->p_vaddr % ph->p_align) != (ph->p_offset % ph->p_align)))
        {
            serial_write("VANTAOS_UEFI_ELF_ALIGNMENT_FAIL\n");
            return EFI_LOAD_ERROR;
        }

        UINT64 segment_page_start = align_down_page(ph->p_vaddr);
        UINT64 segment_page_end = 0U;
        if (!align_up_page(segment_end, &segment_page_end))
        {
            serial_write("VANTAOS_UEFI_ELF_SEGMENT_ALIGN_OVERFLOW_FAIL\n");
            return EFI_LOAD_ERROR;
        }
        if (segment_page_start < image_start)
            image_start = segment_page_start;
        if (segment_page_end > image_end)
            image_end = segment_page_end;

        if ((ph->p_flags & PF_X) != 0U &&
            header->e_entry >= ph->p_vaddr &&
            header->e_entry < segment_end)
            entry_is_executable = 1;
    }

    if (load_segment_count == 0U || !dynamic_phdr ||
        image_start == UINT64_MAX || image_end <= image_start ||
        image_end - image_start > UEFI_MAX_KERNEL_PHYSICAL_ADDRESS ||
        !entry_is_executable)
    {
        serial_write("VANTAOS_UEFI_ELF_IMAGE_RANGE_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    /*
     * This is a static PIE, not a general-purpose dynamic executable. Accept
     * only RELA relative relocations and reject dependencies/PLT relocations.
     */
    UINT64 rela_vaddr = 0U;
    UINT64 rela_size = 0U;
    UINT64 rela_entry_size = 0U;
    int have_rela = 0;
    int have_rela_size = 0;
    int have_rela_entry_size = 0;
    int dynamic_terminated = 0;
    const Elf64_Dyn* dynamic_entries =
        (const Elf64_Dyn*)(file + (UINTN)dynamic_phdr->p_offset);
    UINTN dynamic_count =
        (UINTN)(dynamic_phdr->p_filesz / sizeof(Elf64_Dyn));

    for (UINTN i = 0U; i < dynamic_count; i++)
    {
        const Elf64_Dyn* item = &dynamic_entries[i];
        if (item->d_tag == DT_NULL)
        {
            dynamic_terminated = 1;
            break;
        }
        switch (item->d_tag)
        {
            case DT_RELA:
                if (have_rela)
                    return EFI_LOAD_ERROR;
                rela_vaddr = item->d_un.d_ptr;
                have_rela = 1;
                break;
            case DT_RELASZ:
                if (have_rela_size)
                    return EFI_LOAD_ERROR;
                rela_size = item->d_un.d_val;
                have_rela_size = 1;
                break;
            case DT_RELAENT:
                if (have_rela_entry_size)
                    return EFI_LOAD_ERROR;
                rela_entry_size = item->d_un.d_val;
                have_rela_entry_size = 1;
                break;
            case DT_NEEDED:
            case DT_REL:
            case DT_RELSZ:
            case DT_RELENT:
            case DT_JMPREL:
            case DT_TEXTREL:
                serial_write("VANTAOS_UEFI_ELF_UNSUPPORTED_DYNAMIC_TAG_FAIL\n");
                return EFI_UNSUPPORTED;
            default:
                break;
        }
    }

    if (!dynamic_terminated ||
        !have_rela || !have_rela_size || !have_rela_entry_size ||
        rela_entry_size != sizeof(Elf64_Rela) ||
        rela_size == 0U || (rela_size % sizeof(Elf64_Rela)) != 0U)
    {
        serial_write("VANTAOS_UEFI_ELF_RELA_METADATA_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    UINT64 rela_file_offset = 0U;
    int rela_table_is_file_backed = 0;
    if (rela_vaddr > UINT64_MAX - rela_size)
        return EFI_LOAD_ERROR;
    UINT64 rela_end = rela_vaddr + rela_size;
    for (UINTN i = 0U; i < header->e_phnum; i++)
    {
        const Elf64_Phdr* ph = &phdrs[i];
        if (ph->p_type != PT_LOAD || rela_vaddr < ph->p_vaddr ||
            rela_end < rela_vaddr)
            continue;
        UINT64 offset_in_segment = rela_vaddr - ph->p_vaddr;
        if (offset_in_segment <= ph->p_filesz &&
            rela_size <= ph->p_filesz - offset_in_segment &&
            ph->p_offset <= UINT64_MAX - offset_in_segment)
        {
            rela_file_offset = ph->p_offset + offset_in_segment;
            rela_table_is_file_backed = 1;
            break;
        }
    }
    if (!rela_table_is_file_backed ||
        rela_file_offset > file_size ||
        rela_size > file_size - (UINTN)rela_file_offset)
    {
        serial_write("VANTAOS_UEFI_ELF_RELA_RANGE_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    const Elf64_Rela* relocations =
        (const Elf64_Rela*)(file + (UINTN)rela_file_offset);
    UINTN relocation_count = (UINTN)(rela_size / sizeof(Elf64_Rela));
    for (UINTN i = 0U; i < relocation_count; i++)
    {
        const Elf64_Rela* relocation = &relocations[i];
        if (ELF64_R_TYPE(relocation->r_info) != R_X86_64_RELATIVE ||
            ELF64_R_SYM(relocation->r_info) != 0U ||
            relocation->r_addend < 0)
        {
            serial_write("VANTAOS_UEFI_ELF_RELOCATION_TYPE_FAIL\n");
            return EFI_UNSUPPORTED;
        }

        /*
         * Relative relocations may initialize function-pointer tables in
         * read-only PT_LOAD sections. Apply them before kernel page protection.
         */
        int target_is_loaded = 0;
        if (relocation->r_offset <= UINT64_MAX - sizeof(UINT64))
        {
            UINT64 target_end = relocation->r_offset + sizeof(UINT64);
            for (UINTN segment = 0U; segment < header->e_phnum; segment++)
            {
                const Elf64_Phdr* ph = &phdrs[segment];
                if (ph->p_type == PT_LOAD &&
                    relocation->r_offset >= ph->p_vaddr &&
                    target_end <= ph->p_vaddr + ph->p_memsz)
                {
                    target_is_loaded = 1;
                    break;
                }
            }
        }
        if (!target_is_loaded)
        {
            serial_write("VANTAOS_UEFI_ELF_RELOCATION_TARGET_FAIL\n");
            return EFI_LOAD_ERROR;
        }
    }

    UINT64 image_bytes = image_end - image_start;
    UINTN pages = (UINTN)(image_bytes / EFI_PAGE_SIZE);
    if (pages == 0U || (UINT64)pages != image_bytes / EFI_PAGE_SIZE)
        return EFI_OUT_OF_RESOURCES;

    /*
     * Allocate below 1 GiB because the permanent kernel page tables retain
     * identity mappings only for the first 1 GiB. AllocateMaxAddress lets
     * firmware choose a free range instead of requiring a fixed link address.
     */
    EFI_PHYSICAL_ADDRESS allocation = UEFI_MAX_KERNEL_PHYSICAL_ADDRESS - 1U;
    EFI_STATUS status = uefi_call_wrapper(
        BS->AllocatePages, 4, AllocateMaxAddress, EfiLoaderCode, pages,
        &allocation
    );
    if (EFI_ERROR(status))
    {
        serial_write("VANTAOS_UEFI_ELF_PAGE_ALLOCATION_FAIL\n");
        serial_write("VANTAOS_UEFI_ELF_ALLOC_STATUS=");
        serial_write_hex64((UINT64)status);
        serial_write("\n");
        return EFI_OUT_OF_RESOURCES;
    }

    if (allocation < image_start ||
        allocation > UEFI_MAX_KERNEL_PHYSICAL_ADDRESS - image_bytes)
    {
        uefi_call_wrapper(BS->FreePages, 2, allocation, pages);
        serial_write("VANTAOS_UEFI_ELF_LOAD_BIAS_RANGE_FAIL\n");
        return EFI_LOAD_ERROR;
    }
    UINT64 load_bias = allocation - image_start;

    zero_bytes((void*)(UINTN)allocation, (UINTN)image_bytes);
    for (UINTN i = 0U; i < header->e_phnum; i++)
    {
        const Elf64_Phdr* ph = &phdrs[i];
        if (ph->p_type != PT_LOAD || ph->p_filesz == 0U)
            continue;
        UINT64 destination = load_bias + ph->p_vaddr;
        copy_bytes(
            (void*)(UINTN)destination,
            (const void*)(file + (UINTN)ph->p_offset),
            (UINTN)ph->p_filesz
        );
    }

    for (UINTN i = 0U; i < relocation_count; i++)
    {
        const Elf64_Rela* relocation = &relocations[i];
        UINT64 addend = (UINT64)relocation->r_addend;
        if (addend > UINT64_MAX - load_bias ||
            relocation->r_offset > UINT64_MAX - load_bias)
        {
            uefi_call_wrapper(BS->FreePages, 2, allocation, pages);
            serial_write("VANTAOS_UEFI_ELF_RELOCATION_OVERFLOW_FAIL\n");
            return EFI_LOAD_ERROR;
        }
        UINT64* target =
            (UINT64*)(UINTN)(load_bias + relocation->r_offset);
        *target = load_bias + addend;
    }

    *out_image_start = allocation;
    *out_image_end = allocation + image_bytes;
    *out_entry = load_bias + header->e_entry;

    serial_write("VANTAOS_UEFI_ELF_LOAD_BASE=");
    serial_write_hex64(allocation);
    serial_write("\nVANTAOS_UEFI_ELF_RELOCATIONS_APPLIED=");
    serial_write_hex64((UINT64)relocation_count);
    serial_write("\n");
    return EFI_SUCCESS;
}

static int pixel_mask_layout(UINT32 mask, UINT8* position, UINT8* size)
{
    if (mask == 0U || !position || !size)
        return 0;

    UINT8 shift = 0U;
    while (shift < 32U && ((mask >> shift) & 1U) == 0U)
        shift++;
    if (shift >= 32U)
        return 0;

    UINT32 remaining = mask >> shift;
    UINT8 bits = 0U;
    while ((remaining & 1U) != 0U)
    {
        bits++;
        remaining >>= 1U;
    }
    if (remaining != 0U || bits == 0U || bits > 8U ||
        (UINT32)shift + bits > 32U)
        return 0;

    *position = shift;
    *size = bits;
    return 1;
}

static EFI_STATUS collect_graphics(
    vanta_boot_info_t* boot_info,
    UINT64* framebuffer_size
)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = NULL;
    EFI_STATUS status = uefi_call_wrapper(
        BS->LocateProtocol, 3, &GraphicsOutputProtocol, NULL, (void**)&gop
    );
    if (EFI_ERROR(status) || !gop || !gop->Mode || !gop->Mode->Info)
        return EFI_UNSUPPORTED;

    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* info = gop->Mode->Info;
    if (gop->Mode->FrameBufferBase == 0 ||
        info->HorizontalResolution == 0 ||
        info->VerticalResolution == 0 ||
        info->PixelsPerScanLine < info->HorizontalResolution)
        return EFI_UNSUPPORTED;

    UINT8 red_position = 0U, green_position = 0U, blue_position = 0U;
    UINT8 red_size = 0U, green_size = 0U, blue_size = 0U;
    if (info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor)
    {
        red_position = 0U; green_position = 8U; blue_position = 16U;
        red_size = 8U; green_size = 8U; blue_size = 8U;
    }
    else if (info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor)
    {
        blue_position = 0U; green_position = 8U; red_position = 16U;
        red_size = 8U; green_size = 8U; blue_size = 8U;
    }
    else if (info->PixelFormat == PixelBitMask)
    {
        UINT32 red = info->PixelInformation.RedMask;
        UINT32 green = info->PixelInformation.GreenMask;
        UINT32 blue = info->PixelInformation.BlueMask;
        UINT32 reserved = info->PixelInformation.ReservedMask;
        if ((red & green) != 0U || (red & blue) != 0U ||
            (green & blue) != 0U || ((red | green | blue) & reserved) != 0U ||
            !pixel_mask_layout(red, &red_position, &red_size) ||
            !pixel_mask_layout(green, &green_position, &green_size) ||
            !pixel_mask_layout(blue, &blue_position, &blue_size))
            return EFI_UNSUPPORTED;
    }
    else
    {
        /* PixelBltOnly has no directly addressable scanout buffer. */
        return EFI_UNSUPPORTED;
    }

    UINT64 pitch = (UINT64)info->PixelsPerScanLine * 4ULL;
    graphics_framebuffer_layout_t layout;
    if (pitch > UINT32_MAX ||
        !graphics_framebuffer_layout_compute(
            gop->Mode->FrameBufferBase,(UINT32)pitch,
            info->HorizontalResolution,info->VerticalResolution,
            32U,1U,UEFI_MAX_FRAMEBUFFER_SPAN,
            UEFI_MAX_FRAMEBUFFER_PAGES,&layout) ||
        layout.byte_length > gop->Mode->FrameBufferSize)
        return EFI_UNSUPPORTED;
    UINT64 bytes=layout.byte_length;

    boot_info->framebuffer.address = gop->Mode->FrameBufferBase;
    boot_info->framebuffer.pitch = (UINT32)pitch;
    boot_info->framebuffer.width = info->HorizontalResolution;
    boot_info->framebuffer.height = info->VerticalResolution;
    boot_info->framebuffer.bits_per_pixel = 32U;
    boot_info->framebuffer.type = 1U;

    boot_info->framebuffer.red_position = red_position;
    boot_info->framebuffer.green_position = green_position;
    boot_info->framebuffer.blue_position = blue_position;
    boot_info->framebuffer.red_mask_size = red_size;
    boot_info->framebuffer.green_mask_size = green_size;
    boot_info->framebuffer.blue_mask_size = blue_size;
    boot_info->flags |= VANTA_BOOT_FLAG_FRAMEBUFFER_VALID;
    *framebuffer_size = bytes;
    return EFI_SUCCESS;
}

static void collect_acpi(vanta_boot_info_t* boot_info)
{
    EFI_GUID acpi20_guid = {
        0x8868E871U, 0xE4F1U, 0x11D3U,
        {0xBCU, 0x22U, 0x00U, 0x80U, 0xC7U, 0x3CU, 0x88U, 0x81U}
    };
    EFI_GUID acpi10_guid = {
        0xEB9D2D30U, 0x2D88U, 0x11D3U,
        {0x9AU, 0x16U, 0x00U, 0x90U, 0x27U, 0x3FU, 0xC1U, 0x4DU}
    };

    for (UINTN i = 0; i < ST->NumberOfTableEntries; i++)
    {
        EFI_CONFIGURATION_TABLE* table = &ST->ConfigurationTable[i];
        if (guid_equal(&table->VendorGuid, &acpi20_guid) ||
            guid_equal(&table->VendorGuid, &acpi10_guid))
        {
            boot_info->acpi_rsdp_address =
                (UINT64)(UINTN)table->VendorTable;
            boot_info->flags |= VANTA_BOOT_FLAG_ACPI_RSDP_VALID;
            if (guid_equal(&table->VendorGuid, &acpi20_guid))
                return;
        }
    }
}

static EFI_STATUS refresh_memory_map(
    vanta_boot_info_t* boot_info,
    void* map_buffer,
    UINTN* map_size,
    UINTN map_capacity,
    UINTN* map_key
)
{
    *map_size = map_capacity;
    UINTN descriptor_size = 0;
    UINT32 descriptor_version = 0;
    EFI_STATUS status = uefi_call_wrapper(
        BS->GetMemoryMap, 5, map_size, map_buffer, map_key,
        &descriptor_size, &descriptor_version
    );
    if (status == EFI_BUFFER_TOO_SMALL)
        return status;
    if (EFI_ERROR(status) ||
        descriptor_version != UEFI_MEMORY_DESCRIPTOR_VERSION ||
        descriptor_size < sizeof(EFI_MEMORY_DESCRIPTOR) ||
        descriptor_size % sizeof(UINT64) != 0U ||
        *map_size > map_capacity || *map_size % descriptor_size != 0U)
    {
        serial_write("VANTAOS_UEFI_MEMORY_MAP_GET_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    boot_info->memory_region_count = 0;
    boot_info->flags &= ~(VANTA_BOOT_FLAG_MEMORY_MAP_VALID |
                          VANTA_BOOT_FLAG_MEMORY_MAP_TRUNCATED);
    int saw_usable_memory_above_4g = 0;

    for (UINTN offset = 0; offset < *map_size; offset += descriptor_size)
    {
        if (offset > *map_size ||
            descriptor_size > *map_size - offset)
        {
            serial_write("VANTAOS_UEFI_MEMORY_MAP_MALFORMED_FAIL\n");
            return EFI_LOAD_ERROR;
        }

        EFI_MEMORY_DESCRIPTOR* descriptor =
            (EFI_MEMORY_DESCRIPTOR*)((UINT8*)map_buffer + offset);
        if (descriptor->NumberOfPages == 0)
            continue;
        if ((descriptor->PhysicalStart & (EFI_PAGE_SIZE - 1U)) != 0U)
        {
            serial_write("VANTAOS_UEFI_MEMORY_MAP_ALIGNMENT_FAIL\n");
            return EFI_LOAD_ERROR;
        }
        if (descriptor->NumberOfPages > UINT64_MAX / EFI_PAGE_SIZE)
        {
            serial_write("VANTAOS_UEFI_MEMORY_MAP_OVERFLOW_FAIL\n");
            return EFI_LOAD_ERROR;
        }

        UINT64 length = descriptor->NumberOfPages * EFI_PAGE_SIZE;
        if (length > UINT64_MAX - descriptor->PhysicalStart)
        {
            serial_write("VANTAOS_UEFI_MEMORY_MAP_RANGE_FAIL\n");
            return EFI_LOAD_ERROR;
        }

        if (descriptor->Type == EfiConventionalMemory &&
            (descriptor->PhysicalStart >= UEFI_MAX_PHYSICAL_ADDRESS ||
             length > UEFI_MAX_PHYSICAL_ADDRESS - descriptor->PhysicalStart))
            saw_usable_memory_above_4g = 1;

        if (!vanta_boot_info_append_memory_region(
                boot_info, descriptor->PhysicalStart, length,
                normalize_efi_memory_type(descriptor->Type)))
        {
            serial_write("VANTAOS_UEFI_MEMORY_MAP_CAPACITY_FAIL\n");
            return EFI_UNSUPPORTED;
        }
    }

    if (boot_info->memory_region_count == 0)
    {
        serial_write("VANTAOS_UEFI_MEMORY_MAP_EMPTY_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    if (saw_usable_memory_above_4g)
        serial_write("VANTAOS_UEFI_USABLE_MEMORY_ABOVE_4G\n");

    boot_info->flags |= VANTA_BOOT_FLAG_MEMORY_MAP_VALID;
    return EFI_SUCCESS;
}


/*
 * Capture the hard-drive node that identifies the filesystem from which the
 * EFI application was loaded. The node's signature is a GPT unique partition
 * GUID or an MBR disk signature; partition start/size disambiguate MBR entries.
 */
static uint32_t uefi_read_u32(const UINT8 *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8U) |
           ((uint32_t)bytes[2] << 16U) |
           ((uint32_t)bytes[3] << 24U);
}

static uint64_t uefi_read_u64(const UINT8 *bytes)
{
    return (uint64_t)uefi_read_u32(bytes) |
           ((uint64_t)uefi_read_u32(bytes + 4U) << 32U);
}

static int uefi_bytes_zero(const UINT8 *bytes, UINTN length)
{
    for (UINTN i = 0U; i < length; ++i)
        if (bytes[i] != 0U)
            return 0;
    return 1;
}

static void collect_boot_device_identity(
    EFI_HANDLE image_handle, vanta_boot_info_t *boot_info)
{
    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_STATUS status = uefi_call_wrapper(
        BS->HandleProtocol, 3, image_handle, &LoadedImageProtocol,
        (void **)&loaded_image);
    if (EFI_ERROR(status) || !loaded_image || !loaded_image->DeviceHandle)
        return;

    EFI_DEVICE_PATH_PROTOCOL *node =
        DevicePathFromHandle(loaded_image->DeviceHandle);
    while (node && !IsDevicePathEnd(node))
    {
        if (DevicePathType(node) == MEDIA_DEVICE_PATH &&
            DevicePathSubType(node) == MEDIA_HARDDRIVE_DP)
        {
            /* EFI Hard Drive Media Device Path is exactly 42 bytes. */
            if (DevicePathNodeLength(node) < 42U)
                return;
            const UINT8 *bytes = (const UINT8 *)node;
            const UINT8 *signature = bytes + 24U;
            UINT8 signature_type = bytes[41U];
            uint32_t scheme = VANTA_BOOT_DEVICE_IDENTITY_NONE;
            UINTN signature_length = 0U;

            if (signature_type == 2U && !uefi_bytes_zero(signature, 16U))
            {
                scheme = VANTA_BOOT_DEVICE_IDENTITY_GPT;
                signature_length = 16U;
            }
            else if (signature_type == 1U &&
                     !uefi_bytes_zero(signature, 4U))
            {
                scheme = VANTA_BOOT_DEVICE_IDENTITY_MBR;
                signature_length = 4U;
            }
            else
            {
                return;
            }

            uint32_t partition_number = uefi_read_u32(bytes + 4U);
            uint64_t partition_start = uefi_read_u64(bytes + 8U);
            uint64_t partition_size = uefi_read_u64(bytes + 16U);
            if (partition_number == 0U || partition_size == 0U ||
                partition_start > UINT64_MAX - partition_size)
                return;

            boot_info->boot_device_identity_scheme = scheme;
            boot_info->boot_device_partition_number = partition_number;
            boot_info->boot_device_partition_start_lba = partition_start;
            boot_info->boot_device_partition_size_lba = partition_size;
            for (UINTN i = 0U; i < signature_length; ++i)
                boot_info->boot_device_signature[i] = signature[i];
            boot_info->flags |= VANTA_BOOT_FLAG_DEVICE_IDENTITY_VALID;
            serial_write("VANTAOS_UEFI_BOOT_DEVICE_IDENTITY_READY\n");
            return;
        }
        node = NextDevicePathNode(node);
    }
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE* system_table)
{
    InitializeLib(image_handle, system_table);
    serial_initialize();
    serial_write("VANTAOS_UEFI_LOADER_START\n");

    EFI_STATUS status;
    EFI_FILE_PROTOCOL* unused_file = NULL;
    UINT8* kernel_file = NULL;
    UINTN kernel_file_size = 0;
    int allow_storage_writes = 0;
    int recovery_requested = 0;
    status = open_kernel_file(
        image_handle, &unused_file, &kernel_file, &kernel_file_size,
        &allow_storage_writes, &recovery_requested
    );
    if (EFI_ERROR(status))
    {
        serial_write("VANTAOS_UEFI_KERNEL_FILE_OPEN_FAIL\n");
        serial_write("VANTAOS_UEFI_LOADER_FAIL\n");
        return status;
    }

    EFI_PHYSICAL_ADDRESS boot_info_address = 0xFFFFFFFFULL;
    UINTN boot_info_pages =
        (sizeof(vanta_boot_info_t) + (UINTN)EFI_PAGE_SIZE - 1U) /
        (UINTN)EFI_PAGE_SIZE;
    status = uefi_call_wrapper(
        BS->AllocatePages, 4, AllocateMaxAddress, EfiLoaderData,
        boot_info_pages, &boot_info_address
    );
    if (EFI_ERROR(status) || boot_info_address >= UEFI_MAX_PHYSICAL_ADDRESS)
    {
        uefi_call_wrapper(BS->FreePool, 1, kernel_file);
        serial_write("VANTAOS_UEFI_BOOT_INFO_ALLOC_FAIL\n");
        serial_write("VANTAOS_UEFI_LOADER_FAIL\n");
        return EFI_OUT_OF_RESOURCES;
    }

    vanta_boot_info_t* boot_info =
        (vanta_boot_info_t*)(UINTN)boot_info_address;
    zero_bytes(boot_info, sizeof(*boot_info));
    boot_info->magic = VANTA_BOOT_INFO_MAGIC;
    boot_info->struct_size = sizeof(*boot_info);
    boot_info->version = VANTA_BOOT_INFO_VERSION;
    boot_info->source = VANTA_BOOT_SOURCE_UEFI;
    collect_boot_device_identity(image_handle, boot_info);
    if (allow_storage_writes)
        serial_write("VANTAOS_UEFI_STORAGE_POLICY_WRITABLE\n");
    else {
        boot_info->flags |= VANTA_BOOT_FLAG_STORAGE_READ_ONLY;
        serial_write("VANTAOS_UEFI_STORAGE_POLICY_READ_ONLY\n");
    }
    if (recovery_requested) {
        boot_info->flags |= VANTA_BOOT_FLAG_RECOVERY_REQUESTED;
        serial_write("VANTAOS_UEFI_RECOVERY_REQUESTED\n");
    }

    UINT64 framebuffer_size = 0;
    status = collect_graphics(boot_info, &framebuffer_size);
    if (EFI_ERROR(status))
    {
        /* A missing direct GOP framebuffer must not prevent a headless boot. */
        serial_write("VANTAOS_UEFI_GRAPHICS_UNAVAILABLE_OPTIONAL\n");
    }
    else
    {
        serial_write("VANTAOS_UEFI_GRAPHICS_READY\n");
    }
    collect_acpi(boot_info);

    UINT64 image_start = 0, image_end = 0, entry_address = 0;
    status = load_elf64(
        kernel_file, kernel_file_size,
        &image_start, &image_end, &entry_address
    );
    uefi_call_wrapper(BS->FreePool, 1, kernel_file);
    if (EFI_ERROR(status))
    {
        serial_write("VANTAOS_UEFI_ELF_LOAD_FAIL\n");
        serial_write("VANTAOS_UEFI_LOADER_FAIL\n");
        return status;
    }

    boot_info->kernel_image_start = image_start;
    boot_info->kernel_image_end = image_end;
    serial_write("VANTAOS_UEFI_ELF_LOADED\n");

    void* map_buffer = NULL;
    UINTN map_capacity = UEFI_INITIAL_MEMORY_MAP_SIZE;
    status = uefi_call_wrapper(
        BS->AllocatePool, 3, EfiLoaderData, map_capacity, &map_buffer
    );
    if (EFI_ERROR(status) || !map_buffer)
    {
        serial_write("VANTAOS_UEFI_MEMORY_MAP_ALLOC_FAIL\n");
        serial_write("VANTAOS_UEFI_LOADER_FAIL\n");
        return EFI_OUT_OF_RESOURCES;
    }

    /*
     * Firmware can expose unusually fragmented maps. Grow the scratch buffer
     * before ExitBootServices; after a successful map read, no allocations
     * occur between GetMemoryMap and ExitBootServices.
     */
    int exited = 0;
    for (UINTN attempt = 0; attempt < 6U; attempt++)
    {
        UINTN map_size = 0;
        UINTN map_key = 0;
        status = refresh_memory_map(
            boot_info, map_buffer, &map_size, map_capacity, &map_key
        );
        if (status == EFI_BUFFER_TOO_SMALL)
        {
            if (map_size > UEFI_MAX_MEMORY_MAP_SIZE - UEFI_INITIAL_MEMORY_MAP_SIZE)
            {
                serial_write("VANTAOS_UEFI_MEMORY_MAP_CAPACITY_FAIL\n");
                break;
            }
            UINTN new_capacity = map_size + UEFI_INITIAL_MEMORY_MAP_SIZE;
            void* new_buffer = NULL;
            status = uefi_call_wrapper(
                BS->AllocatePool, 3, EfiLoaderData, new_capacity, &new_buffer
            );
            if (EFI_ERROR(status) || !new_buffer)
            {
                serial_write("VANTAOS_UEFI_MEMORY_MAP_RESIZE_ALLOC_FAIL\n");
                break;
            }
            uefi_call_wrapper(BS->FreePool, 1, map_buffer);
            map_buffer = new_buffer;
            map_capacity = new_capacity;
            continue;
        }
        if (EFI_ERROR(status))
            break;

        status = uefi_call_wrapper(
            BS->ExitBootServices, 2, image_handle, map_key
        );
        if (!EFI_ERROR(status))
        {
            exited = 1;
            break;
        }

        if (status != EFI_INVALID_PARAMETER)
        {
            serial_write("VANTAOS_UEFI_EXIT_BOOT_SERVICES_FAIL\n");
            break;
        }
    }

    if (!exited)
    {
        /* Boot services may still be active if ExitBootServices never succeeded. */
        serial_write("VANTAOS_UEFI_LOADER_FAIL\n");
        return EFI_LOAD_ERROR;
    }

    __asm__ volatile ("cli");
    serial_write("VANTAOS_UEFI_EXIT_BOOT_SERVICES_OK\n");
    serial_write("VANTAOS_UEFI_KERNEL_ENTRY_ADDRESS=");
    serial_write_hex64(entry_address);
    serial_write("\n");
    serial_write("VANTAOS_UEFI_KERNEL_HANDOFF\n");
    diagnose_kernel_entry_mapping(entry_address);

    /*
     * Transfer control with a tail jump, not a C indirect call. The kernel
     * owns the machine from this point and never returns to the UEFI loader.
     * Pin the SysV first argument in RDI and the target in RAX explicitly;
     * do not depend on a compiler-generated call/return sequence or retain
     * a firmware stack frame across the handoff.
     */
    __asm__ volatile (
        "jmp *%%rax"
        :
        : "D"(boot_info), "a"(entry_address)
        : "memory"
    );
    __builtin_unreachable();
}
