//! PS5 port: leaving nested compiled code at once. The frames of compiled code hold nothing (all state is in `Cpu`), so instead of
//! unwinding them one by one, which on the console searches a table for every frame (seconds for the thousands a menu can nest),
//! the stack pointer goes straight back to the run loop. Only when no host call is in between: those may hold things to drop, so
//! they still unwind. SPDX-License-Identifier: GPL-3.0-or-later
use crate::cpu::Cpu;
use std::cell::Cell;

core::arch::global_asm!(
    ".globl ee_catch", ".hidden ee_catch", ".type ee_catch,@function", ".p2align 4",
    "ee_catch:", ".cfi_startproc",
    "push rbp", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset rbp, 0",
    "push rbx", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset rbx, 0",
    "push r12", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset r12, 0",
    "push r13", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset r13, 0",
    "push r14", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset r14, 0",
    "push r15", ".cfi_adjust_cfa_offset 8", ".cfi_rel_offset r15, 0",
    "sub rsp, 8", ".cfi_adjust_cfa_offset 8",
    "mov [rdx], rsp",
    "mov rax, rdi", "mov rdi, rsi", "call rax",
    "xor eax, eax",
    "77:",
    "add rsp, 8", ".cfi_adjust_cfa_offset -8",
    "pop r15", ".cfi_adjust_cfa_offset -8", "pop r14", ".cfi_adjust_cfa_offset -8",
    "pop r13", ".cfi_adjust_cfa_offset -8", "pop r12", ".cfi_adjust_cfa_offset -8",
    "pop rbx", ".cfi_adjust_cfa_offset -8", "pop rbp", ".cfi_adjust_cfa_offset -8",
    "ret", ".cfi_endproc", ".size ee_catch, . - ee_catch",
    ".globl ee_leave", ".hidden ee_leave", ".type ee_leave,@function", ".p2align 4",
    "ee_leave:", "mov rsp, [rdi]", "mov eax, 1", "jmp 77b", ".size ee_leave, . - ee_leave",
);
extern "C-unwind" {
    fn ee_catch(f: extern "C-unwind" fn(*mut u8), arg: *mut u8, sp: *mut u64) -> u32;
    fn ee_leave(sp: *const u64) -> !;
}

thread_local!(static AT: Cell<(*const u64, u32)> = const { Cell::new((std::ptr::null(), 0)) });

/// Runs `f`; true when it was left through `leave`.
pub fn catch<F: FnMut()>(c: *mut Cpu, mut f: F) -> bool {
    extern "C-unwind" fn go<F: FnMut()>(p: *mut u8) {
        unsafe { (*(p as *mut F))() }
    }
    let mut sp = 0u64;
    // SAFETY: the caller owns the Cpu; only the marks are read here.
    let depth = unsafe { &*c }.mark.depth();
    let old = AT.replace((&raw const sp, depth));
    // SAFETY: `f` outlives the call; a jump back lands here with the callee-saved registers as `ee_catch` stored them.
    let left = unsafe { ee_catch(go::<F>, &raw mut f as *mut u8, &raw mut sp) } != 0;
    AT.set(old);
    if left {
        unsafe { &*c }.mark.reset(depth);
    }
    left
}

/// Out of all nested runs, back to the run loop, which goes on from the state in `c`.
pub fn leave(c: &Cpu) -> ! {
    let (sp, depth) = AT.get();
    if !sp.is_null() && c.mark.depth() == depth {
        // SAFETY: `catch` is on this thread's stack below us; the frames in between are compiled code and its helpers.
        unsafe { ee_leave(sp) }
    }
    std::panic::resume_unwind(Box::new(crate::RecRebuilt))
}
