//! The few x86-64 instructions the compiler writes. SPDX-License-Identifier: GPL-3.0-or-later
pub const AE: u8 = 3;
pub const AX: u8 = 0;
pub const CX: u8 = 1;
pub const DX: u8 = 2;
pub const BX: u8 = 3;
pub const BP: u8 = 5;
pub const SI: u8 = 6;
pub const DI: u8 = 7;
pub const R8: u8 = 8;
pub const R9: u8 = 9;
pub const R10: u8 = 10;
pub const R11: u8 = 11;
pub const R12: u8 = 12;
pub const R13: u8 = 13;
pub const R14: u8 = 14;

/// Condition codes.
pub const B: u8 = 2;
pub const E: u8 = 4;
pub const NE: u8 = 5;
pub const A: u8 = 7;
pub const S: u8 = 8;
pub const NS: u8 = 9;
pub const L: u8 = 12;
pub const LE: u8 = 14;
pub const G: u8 = 15;

/// A place code can jump to: known, or the 32-bit distances that wait for it.
#[derive(Default, Clone)]
pub struct Label {
    at: Option<usize>,
    wait: Vec<usize>,
}

#[derive(Default)]
pub struct Asm {
    pub b: Vec<u8>,
}

impl Asm {
    pub fn u8(&mut self, v: u8) {
        self.b.push(v);
    }
    pub fn u32(&mut self, v: u32) {
        self.b.extend_from_slice(&v.to_le_bytes());
    }
    pub fn u64(&mut self, v: u64) {
        self.b.extend_from_slice(&v.to_le_bytes());
    }
    fn rex(&mut self, w: bool, r: u8, x: u8, b: u8, byte: bool) {
        let v = 0x40 | (w as u8) << 3 | (r >> 3) << 2 | (x >> 3) << 1 | b >> 3;
        if v != 0x40 || byte {
            self.u8(v);
        }
    }
    /// ModRM for `reg, [base + disp]`; base is not SP / R12.
    pub fn mem(&mut self, r: u8, base: u8, d: i32) {
        debug_assert!(base & 7 != 4);
        if (-128..128).contains(&d) {
            self.u8(0x40 | (r & 7) << 3 | base & 7);
            self.u8(d as u8);
        } else {
            self.u8(0x80 | (r & 7) << 3 | base & 7);
            self.u32(d as u32);
        }
    }
    /// ModRM for `reg, [base + index]`.
    fn sib(&mut self, r: u8, base: u8, idx: u8) {
        self.u8(0x44 | (r & 7) << 3);
        self.u8((idx & 7) << 3 | base & 7);
        self.u8(0);
    }
    /// `op reg, [base + d]` for a one-byte opcode.
    pub fn rm(&mut self, w: bool, op: u8, r: u8, base: u8, d: i32) {
        self.rex(w, r, 0, base, false);
        self.u8(op);
        self.mem(r, base, d);
    }
    pub fn ld64(&mut self, r: u8, base: u8, d: i32) {
        self.rm(true, 0x8b, r, base, d);
    }
    pub fn ld32(&mut self, r: u8, base: u8, d: i32) {
        self.rm(false, 0x8b, r, base, d);
    }
    pub fn st64(&mut self, r: u8, base: u8, d: i32) {
        self.rm(true, 0x89, r, base, d);
    }
    pub fn st32(&mut self, r: u8, base: u8, d: i32) {
        self.rm(false, 0x89, r, base, d);
    }
    pub fn ldsx32(&mut self, r: u8, base: u8, d: i32) {
        self.rm(true, 0x63, r, base, d);
    }
    /// Prefixed two-byte opcode with a memory operand (SSE moves).
    pub fn sse_m(&mut self, pre: u8, op: u8, r: u8, base: u8, d: i32) {
        if pre != 0 {
            self.u8(pre);
        }
        self.rex(false, r, 0, base, false);
        self.u8(0x0f);
        self.u8(op);
        self.mem(r, base, d);
    }
    /// Prefixed two-byte opcode between vector registers.
    pub fn sse_r(&mut self, pre: u8, op: u8, r: u8, s: u8) {
        if pre != 0 {
            self.u8(pre);
        }
        self.rex(false, r, 0, s, false);
        self.u8(0x0f);
        self.u8(op);
        self.u8(0xc0 | (r & 7) << 3 | s & 7);
    }
    /// The same with an immediate byte (pshufd).
    pub fn sse_ri(&mut self, pre: u8, op: u8, r: u8, s: u8, i: u8) {
        self.sse_r(pre, op, r, s);
        self.u8(i);
    }
    /// SSE4.1: 66 0F `page` op, between registers.
    pub fn sse4_r(&mut self, page: u8, op: u8, r: u8, s: u8) {
        self.u8(0x66);
        self.rex(false, r, 0, s, false);
        self.u8(0x0f);
        self.u8(page);
        self.u8(op);
        self.u8(0xc0 | (r & 7) << 3 | s & 7);
    }
    pub fn sse_x(&mut self, pre: u8, op: u8, r: u8, base: u8, idx: u8) {
        if pre != 0 {
            self.u8(pre);
        }
        self.rex(false, r, idx, base, false);
        self.u8(0x0f);
        self.u8(op);
        self.sib(r, base, idx);
    }
    /// `op reg, [base + idx]`; `two`: the 0F page.
    pub fn rx(&mut self, w: bool, two: bool, op: u8, r: u8, base: u8, idx: u8) {
        self.rex(w, r, idx, base, false);
        if two {
            self.u8(0x0f);
        }
        self.u8(op);
        self.sib(r, base, idx);
    }
    pub fn st8x(&mut self, r: u8, base: u8, idx: u8) {
        self.rex(false, r, idx, base, true);
        self.u8(0x88);
        self.sib(r, base, idx);
    }
    pub fn st16x(&mut self, r: u8, base: u8, idx: u8) {
        self.u8(0x66);
        self.rx(false, false, 0x89, r, base, idx);
    }
    /// `op rm, reg` between registers (add 01, or 09, and 21, sub 29, xor 31, cmp 39, test 85, mov 89).
    pub fn rr(&mut self, w: bool, op: u8, rm: u8, r: u8) {
        self.rex(w, r, 0, rm, false);
        self.u8(op);
        self.u8(0xc0 | (r & 7) << 3 | rm & 7);
    }
    /// Group 1 with a 32-bit immediate (sign-extended): ext 0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp.
    pub fn ri(&mut self, w: bool, ext: u8, rm: u8, i: i32) {
        self.rex(w, 0, 0, rm, false);
        if (-128..128).contains(&i) {
            self.u8(0x83);
            self.u8(0xc0 | ext << 3 | rm & 7);
            self.u8(i as u8);
        } else {
            self.u8(0x81);
            self.u8(0xc0 | ext << 3 | rm & 7);
            self.u32(i as u32);
        }
    }
    pub fn mov_i(&mut self, r: u8, v: u64) {
        if v == 0 {
            self.rr(false, 0x31, r, r);
        } else if v <= u32::MAX as u64 {
            self.rex(false, 0, 0, r, false);
            self.u8(0xb8 | r & 7);
            self.u32(v as u32);
        } else if v as i64 == v as i32 as i64 {
            self.rex(true, 0, 0, r, false);
            self.u8(0xc7);
            self.u8(0xc0 | r & 7);
            self.u32(v as u32);
        } else {
            self.rex(true, 0, 0, r, false);
            self.u8(0xb8 | r & 7);
            self.u64(v);
        }
    }
    /// `mov dword [base + d], imm32`
    pub fn st32_i(&mut self, base: u8, d: i32, v: u32) {
        self.rex(false, 0, 0, base, false);
        self.u8(0xc7);
        self.mem(0, base, d);
        self.u32(v);
    }
    /// Shift by an immediate: ext 4 shl, 5 shr, 7 sar.
    pub fn sh(&mut self, w: bool, ext: u8, r: u8, n: u8) {
        if n != 0 {
            self.rex(w, 0, 0, r, false);
            self.u8(0xc1);
            self.u8(0xc0 | ext << 3 | r & 7);
            self.u8(n);
        }
    }
    /// Shift by CL.
    pub fn sh_cl(&mut self, w: bool, ext: u8, r: u8) {
        self.rex(w, 0, 0, r, false);
        self.u8(0xd3);
        self.u8(0xc0 | ext << 3 | r & 7);
    }
    pub fn not(&mut self, r: u8) {
        self.rex(true, 0, 0, r, false);
        self.u8(0xf7);
        self.u8(0xd0 | r & 7);
    }
    /// movsxd r64, r32
    pub fn sx(&mut self, r: u8, s: u8) {
        self.rr(true, 0x63, s, r);
    }
    pub fn imul(&mut self, r: u8, s: u8) {
        self.rex(true, r, 0, s, false);
        self.u8(0x0f);
        self.u8(0xaf);
        self.u8(0xc0 | (r & 7) << 3 | s & 7);
    }
    /// setcc al ; movzx eax, al
    pub fn setcc_ax(&mut self, cc: u8) {
        self.b.extend_from_slice(&[0x0f, 0x90 | cc, 0xc0, 0x0f, 0xb6, 0xc0]);
    }
    pub fn cmov32(&mut self, cc: u8, r: u8, s: u8) {
        self.rex(false, r, 0, s, false);
        self.u8(0x0f);
        self.u8(0x40 | cc);
        self.u8(0xc0 | (r & 7) << 3 | s & 7);
    }
    pub fn lea64(&mut self, r: u8, base: u8, d: i32) {
        self.rex(true, r, 0, base, false);
        self.u8(0x8d);
        if base & 7 == 4 {
            self.u8(0x80 | (r & 7) << 3 | 4);
            self.u8(0x24);
            self.u32(d as u32);
        } else {
            self.mem(r, base, d);
        }
    }
    pub fn call_r(&mut self, r: u8) {
        self.rex(false, 0, 0, r, false);
        self.u8(0xff);
        self.u8(0xd0 | r & 7);
    }
    pub fn jmp_r(&mut self, r: u8) {
        self.rex(false, 0, 0, r, false);
        self.u8(0xff);
        self.u8(0xe0 | r & 7);
    }
    pub fn at(&self) -> usize {
        self.b.len()
    }
    pub fn dist(&mut self, l: &mut Label) {
        let p = self.at();
        match l.at {
            Some(t) => self.u32((t as i64 - (p as i64 + 4)) as u32),
            None => {
                l.wait.push(p);
                self.u32(0);
            }
        }
    }
    pub fn jcc(&mut self, cc: u8, l: &mut Label) {
        self.u8(0x0f);
        self.u8(0x80 | cc);
        self.dist(l);
    }
    pub fn jmp(&mut self, l: &mut Label) {
        self.u8(0xe9);
        self.dist(l);
    }
    pub fn call(&mut self, l: &mut Label) {
        self.u8(0xe8);
        self.dist(l);
    }
    /// lea r, [rip + l]
    pub fn lea_l(&mut self, r: u8, l: &mut Label) {
        self.rex(true, r, 0, 0, false);
        self.u8(0x8d);
        self.u8(0x05 | (r & 7) << 3);
        self.dist(l);
    }
    pub fn here(&mut self, l: &mut Label) {
        let t = self.at();
        l.at = Some(t);
        for p in l.wait.drain(..) {
            self.b[p..p + 4].copy_from_slice(&((t as i64 - (p as i64 + 4)) as i32).to_le_bytes());
        }
    }
}

impl Label {
    pub fn waits(&self) -> bool {
        !self.wait.is_empty()
    }
    pub fn pos(&self) -> Option<usize> {
        self.at
    }
}
