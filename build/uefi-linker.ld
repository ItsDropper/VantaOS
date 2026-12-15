/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

/*
 * Static position-independent UEFI kernel.
 *
 * All addresses in PT_LOAD are image-relative. The UEFI loader chooses the
 * physical base, copies the segments, and applies R_X86_64_RELATIVE entries.
 * Keep text/rodata and writable data in distinct load segments.
 */
ENTRY(uefi_kernel_entry)

PHDRS
{
    text PT_LOAD FILEHDR PHDRS FLAGS(5);
    data PT_LOAD FLAGS(6);
    dynamic PT_DYNAMIC FLAGS(6);
}

SECTIONS
{
    . = SIZEOF_HEADERS;

    .text :
    {
        KEEP(*(.text.start))
        _kernel_text_start = .;
        *(.text)
        *(.text.*)
        _kernel_text_end = .;
    } :text

    .rodata ALIGN(4K) :
    {
        *(.rodata)
        *(.rodata.*)
    } :text

    . = ALIGN(4K);
    .data :
    {
        *(.data)
        *(.data.*)
        *(.data.rel.ro)
        *(.data.rel.ro.*)
    } :data

    .dynsym : { *(.dynsym) } :data
    .dynstr : { *(.dynstr) } :data
    .hash : { *(.hash) } :data
    .gnu.hash : { *(.gnu.hash) } :data

    .dynamic :
    {
        *(.dynamic)
    } :data :dynamic

    .rela.dyn :
    {
        *(.rela.dyn)
    } :data

    .got :
    {
        *(.got)
        *(.got.*)
        *(.got.plt)
    } :data

    .init_array :
    {
        *(.init_array)
        *(.init_array.*)
    } :data

    .fini_array :
    {
        *(.fini_array)
        *(.fini_array.*)
    } :data

    .bss ALIGN(4K) (NOLOAD) :
    {
        *(COMMON)
        *(.bss)
        *(.bss.*)
    } :data

    _end = .;
    end = .;

    /* Preserve common kernel diagnostics and stack-bound checks on UEFI. */
    _start = uefi_kernel_entry;
    stack_bottom = uefi_stack_bottom;
    stack_top = uefi_stack_top;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame)
        *(.eh_frame_hdr)
    }
}
