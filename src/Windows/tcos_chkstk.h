/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
/* The compiler's stack probe for the DLLs and programs of src/Windows (they are linked with -nostdlib, so libgcc's is not there). Include it in one source file of
 * each module.
 *
 * Before a function takes a frame of a page or more, mingw's GCC calls ___chkstk_ms with the frame's size in EAX / RAX. A thread's stack is committed only near its
 * top, with a guard page (PAGE_GUARD) below, and it grows by a page each time that guard page is touched (Process/WindowsMemory.cpp, guard_fault): a frame that
 * skipped over the guard page would land in reserved memory and the thread would die. So the probe touches every page between the stack pointer of the caller and
 * the bottom of the new frame, from the top down, the way Windows' __chkstk does. It changes no register but the flags, and leaves the stack pointer as it was.
 *
 * (an "or $0" probes for writing without changing the data: a write is what commits the page.) */
#ifndef TCOS_CHKSTK_H
#define TCOS_CHKSTK_H

#if defined(__x86_64__)
/* RCX walks down from the caller's RSP (above the return address and the two saved registers) a page at a time while more than a page is left, then to the end.
 * The unwind information says what the two pushes did, so a stack overflow raised in here unwinds to the caller. */
__asm__(".text\n"
        ".globl ___chkstk_ms\n"
        ".def ___chkstk_ms; .scl 2; .type 32; .endef\n"
        ".seh_proc ___chkstk_ms\n"
        "___chkstk_ms:\n"
        "  pushq %rcx\n"
        "  .seh_pushreg %rcx\n"
        "  pushq %rax\n"
        "  .seh_pushreg %rax\n"
        "  .seh_endprologue\n"
        "  leaq 24(%rsp), %rcx\n"
        "1:\n"
        "  cmpq $0x1000, %rax\n"
        "  jb 2f\n"
        "  subq $0x1000, %rcx\n"
        "  orq $0, (%rcx)\n"
        "  subq $0x1000, %rax\n"
        "  jmp 1b\n"
        "2:\n"
        "  subq %rax, %rcx\n"
        "  orq $0, (%rcx)\n"
        "  popq %rax\n"
        "  popq %rcx\n"
        "  ret\n"
        ".seh_endproc\n");
#elif defined(__i386__)
/* The same with ECX from the caller's ESP (above the return address and the two saved registers). (A 32-bit exception is found through the SEH chain on the stack,
 * not unwind tables: nothing more is needed.) */
__asm__(".text\n"
        ".globl ___chkstk_ms\n"
        ".def ___chkstk_ms; .scl 2; .type 32; .endef\n"
        "___chkstk_ms:\n"
        "  pushl %ecx\n"
        "  pushl %eax\n"
        "  leal 12(%esp), %ecx\n"
        "1:\n"
        "  cmpl $0x1000, %eax\n"
        "  jb 2f\n"
        "  subl $0x1000, %ecx\n"
        "  orl $0, (%ecx)\n"
        "  subl $0x1000, %eax\n"
        "  jmp 1b\n"
        "2:\n"
        "  subl %eax, %ecx\n"
        "  orl $0, (%ecx)\n"
        "  popl %eax\n"
        "  popl %ecx\n"
        "  ret\n");
#else
#error "tcos_chkstk.h: no stack probe for this architecture"
#endif

#endif
