; Copyright (c) 2026 ItsDropper
;
; This file is part of VantaOS and is licensed under the MIT License.
; See the LICENSE file in the project root for the full license text.

; Position-dependent AP startup trampoline copied to physical 0x8000.
; Mailbox at 0x7000: CR3, entry, stack top (qwords), LA57 flag (dword).
bits 16
org 0x8000

ap_trampoline_start:
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0xFFF0

    lgdt [ap_gdt_pointer]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 0x08:ap_protected_entry

bits 32
ap_protected_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov eax, cr4
    or eax, (1 << 5)
    cmp dword [0x7018], 0
    je .paging_levels_ready
    ; LA57 must be enabled before loading the five-level CR3 and setting CR0.PG.
    or eax, (1 << 12)
.paging_levels_ready:
    mov cr4, eax

    mov eax, [0x7000]
    mov cr3, eax

    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 8)
    wrmsr

    ; Enable EFER.NXE on APs before they can enter an address space with
    ; non-executable user pages. Older CPUs without NX keep the fallback.
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .nx_done
    mov eax, 0x80000001
    cpuid
    bt edx, 20
    jnc .nx_done
    mov ecx, 0xC0000080
    rdmsr
    or eax, (1 << 11)
    wrmsr
.nx_done:
    mov eax, cr0
    or eax, (1 << 31)
    mov cr0, eax
    jmp 0x18:ap_long_entry

bits 64
ap_long_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax

    mov rsp, [abs 0x7010]
    and rsp, -16
    xor rbp, rbp
    push qword 0

    ; Prefer architectural topology leaves, which return the full
    ; x2APIC ID in EDX. Leaf 1's EBX[31:24] is only the legacy 8-bit ID.
    xor eax, eax
    cpuid
    mov esi, eax
    cmp esi, 0x1F
    jb .try_topology_v1
    mov eax, 0x1F
    xor ecx, ecx
    cpuid
    test ebx, ebx
    jnz .topology_id_ready

.try_topology_v1:
    cmp esi, 0x0B
    jb .legacy_apic_id
    mov eax, 0x0B
    xor ecx, ecx
    cpuid
    test ebx, ebx
    jnz .topology_id_ready

.legacy_apic_id:
    mov eax, 1
    cpuid
    shr ebx, 24
    mov edi, ebx
    jmp .apic_id_ready

.topology_id_ready:
    mov edi, edx

.apic_id_ready:
    mov rax, [abs 0x7008]
    jmp rax

align 8
ap_gdt:
    dq 0x0000000000000000
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
    dq 0x00AF9A000000FFFF
ap_gdt_end:

ap_gdt_pointer:
    dw ap_gdt_end - ap_gdt - 1
    dd ap_gdt

ap_trampoline_end:
