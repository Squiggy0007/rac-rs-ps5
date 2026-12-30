//! VU0 microprograms to x86-64, built when a program is first run. The timing model is the interpreter's (ee-oracle vu.rs): which
//! results have landed when is the same on every pass through the same state, so it is worked out here, and only the values are
//! computed at run time. One piece of code per (address, timing state). SPDX-License-Identifier: GPL-3.0-or-later
use crate::asm::*;
use crate::mem::{Code, epilogue, prologue};
use ee_core::cpu::Cpu as Core;
use ee_core::vu::{ACC, NONE};
use ee_oracle::cpu::Cpu;
use std::collections::{HashMap, VecDeque};
use std::mem::offset_of;

const BIAS: i32 = 128;
macro_rules! at {
    ($($f:tt)+) => { offset_of!(Core, $($f)+) as i32 - BIAS };
}
fn vf(r: usize) -> i32 {
    if r == ACC { at!(vacc) } else { at!(vf) + 16 * r as i32 }
}
fn vi(r: usize) -> i32 {
    at!(vi) + 4 * r as i32
}

/// Values on their way (rbx points here), constants, and how the run ended.
#[repr(C, align(64))]
struct Scratch {
    up: [u32; 4],
    max: [u32; 4],
    sign: [u32; 4],
    abs: [u32; 4],
    scales: [[f32; 4]; 8],
    exp: [u32; 4],
    big: [u32; 4],
    ones: [u32; 4],
    flight: [u32; 8],
    q: u32,
    clip: u32,
    clip_new: u32,
    cond: u32,
    /// where a computed jump goes
    jump: u32,
    end: u32,
    left: u64,
    status: [u32; 256],
}
macro_rules! sc {
    ($($f:tt)+) => { offset_of!(Scratch, $($f)+) as i32 };
}

mod help {
    use super::*;
    pub extern "C-unwind" fn lower(c: &mut Core, s: &mut Scratch, op: u32) {
        let mut q = None;
        // an unknown op never gets here: the program is not built then
        let _ = Cpu::full(c).vu0_lower_one(op, 0, &mut q);
        if let Some((_, v)) = q {
            s.q = v;
        }
    }
    pub extern "C-unwind" fn clip(c: &mut Core, s: &mut Scratch, op: u32) {
        let (ft, fs) = ((op >> 16 & 31) as usize, (op >> 11 & 31) as usize);
        s.clip_new = ((s.clip << 6) & 0xff_ffff) | ee_core::fpu::vclip_bits(c.vf[fs], c.vf[ft][3]);
    }
}

#[derive(Clone, PartialEq, Eq, Hash)]
struct State {
    pc: u16,
    /// cycles until each VF lane (and ACC) can be read
    ready: [[u8; 4]; 33],
    q: Option<u8>,
    /// (cycles, clip?, slot), oldest first
    fl: Vec<(u8, bool, u8)>,
    taken: Option<u16>,
    end: bool,
    /// registers whose value is known to need no clamping (bit 32: ACC)
    clean: u64,
}
impl State {
    fn new(pc: usize) -> State {
        State { pc: pc as u16, ready: [[0; 4]; 33], q: None, fl: Vec::new(), taken: None, end: false, clean: 0 }
    }
}

const FMAX: usize = 4000;
/// `State::taken` of a computed jump: the place is in `Scratch::jump`.
const DYN: u16 = 0xffff;

struct Gen<'a> {
    a: Asm,
    c: &'a Cpu,
    m: &'a [u8],
    nodes: HashMap<State, usize>,
    labels: Vec<Label>,
    todo: VecDeque<State>,
    out: Label,
    vec: i32,
    /// The states behind computed jumps (their `pc` is 0), of all programs, and which micro memory each belongs to.
    exits: &'a mut Vec<Exit>,
    set: usize,
}

impl Gen<'_> {
    fn node(&mut self, s: State) -> usize {
        if let Some(&n) = self.nodes.get(&s) {
            return n;
        }
        let n = self.labels.len();
        self.labels.push(Label::default());
        self.nodes.insert(s.clone(), n);
        self.todo.push_back(s);
        n
    }
    fn jump(&mut self, cc: Option<u8>, n: usize) {
        match cc {
            Some(c) => self.a.jcc(c, &mut self.labels[n]),
            None => self.a.jmp(&mut self.labels[n]),
        }
    }
    fn ld(&mut self, x: u8, r: usize) {
        self.a.sse_m(0, 0x10, x, BP, vf(r));
    }
    fn mov(&mut self, x: u8, y: u8) {
        self.a.sse_r(0, 0x28, x, y);
    }
    fn consts(&mut self) {
        for (x, o) in [(12, sc!(max)), (13, sc!(sign)), (14, sc!(abs))] {
            self.a.sse_m(0, 0x28, x, BX, o);
        }
    }
    /// Exponent 255 to the largest number, sign kept (`fpu::fin`); `t` is lost.
    fn clamp(&mut self, x: u8, t: u8) {
        self.mov(t, x);
        self.a.sse_r(0, 0x54, x, 13);
        self.a.sse_r(0, 0x54, t, 14);
        self.a.sse4_r(0x38, 0x39, t, 12);
        self.a.sse_r(0, 0x56, x, t);
    }
    /// The lanes of `mask` of x to a register (or ACC).
    fn store(&mut self, x: u8, r: usize, mask: u32) {
        let m = mask & 15;
        if r == 0 || m == 0 {
            return;
        }
        if m == 15 {
            self.a.sse_m(0, 0x11, x, BP, vf(r));
            return;
        }
        let lanes = (m >> 3 & 1 | m >> 1 & 2 | m << 1 & 4 | m << 3 & 8) as u8;
        self.ld(5, r);
        self.a.sse4_r(0x3a, 0x0c, 5, x);
        self.a.u8(lanes);
        self.a.sse_m(0, 0x11, 5, BP, vf(r));
    }
    fn set_vi(&mut self, r: usize, s: u8) {
        if r != 0 {
            if r < 16 {
                self.a.ri(false, 4, s, 0xffff);
            }
            self.a.st32(s, BP, vi(r));
        }
    }
    /// A flag result reaches its register.
    fn land(&mut self, clip: bool, slot: u8, last: bool) {
        self.a.ld32(AX, BX, sc!(flight) + 4 * slot as i32);
        if clip {
            self.a.st32(AX, BP, vi(18));
            return;
        }
        if last {
            self.a.st32(AX, BP, vi(17));
        }
        // status: the low bits from this result, the sticky ones added
        self.a.ld32(CX, BP, vi(16));
        self.a.ri(false, 4, CX, !15);
        // or ecx, [rbx + rax * 4 + status]
        self.a.b.extend_from_slice(&[0x0b, 0x8c, 0x83]);
        self.a.u32(sc!(status) as u32);
        self.a.st32(CX, BP, vi(16));
    }

    /// The upper op's value into xmm0. Whether the result needs no clamping when it is read.
    fn upper(&mut self, op: u32, clean: u64) -> bool {
        let (ft, fs) = ((op >> 16 & 31) as usize, (op >> 11 & 31) as usize);
        let f = op & 63;
        let ok = |r: usize| clean >> r & 1 != 0;
        // kinds: 0 add 1 sub 2 madd 3 msub 4 max 5 min 6 mul
        const BC: [u8; 7] = [0, 1, 2, 3, 4, 5, 6];
        const QI: [(u8, bool); 12] = [(6, false), (4, true), (6, true), (5, true), (0, false), (2, false), (0, true), (2, true), (1, false), (3, false), (1, true), (3, true)];
        const FULL: [u8; 8] = [0, 2, 6, 4, 1, 3, 255, 5];
        enum T {
            Lane(u32),
            Q,
            I,
            Full,
        }
        let x = op & 3 | op >> 4 & 0x7c;
        let (k, t) = match (f, x) {
            (0..=27, _) => (BC[f as usize >> 2], T::Lane(op & 3)),
            (28..=39, _) => {
                let (k, i) = QI[f as usize - 28];
                (k, if i { T::I } else { T::Q })
            }
            // x means something only where f is 60 to 63 (MUL to vf11 has x 46 too)
            (46, _) | (60..=63, 46) => {
                // outer product: s.yzx * t.zxy, w = 0
                for (r, y, sh) in [(fs, 0u8, 0b11_00_10_01u8), (ft, 1, 0b11_01_00_10)] {
                    self.ld(y, r);
                    self.a.sse_ri(0x66, 0x70, y, y, sh);
                    if !ok(r) {
                        self.clamp(y, 3);
                    }
                }
                self.a.sse_r(0, 0x59, 0, 1);
                // w = 0 * 0
                self.a.sse_r(0, 0x57, 4, 4);
                self.a.sse4_r(0x3a, 0x0c, 0, 4);
                self.a.u8(8);
                if f == 46 {
                    self.ld(2, ACC);
                    if !ok(ACC) {
                        self.clamp(2, 3);
                    }
                    self.a.sse_r(0, 0x5c, 2, 0);
                    self.mov(0, 2);
                }
                return true;
            }
            (40..=47, _) => (FULL[f as usize - 40], T::Full),
            (_, 0..=15 | 24..=27) => (BC[x as usize >> 2], T::Lane(op & 3)),
            (_, 16..=19) => {
                self.ld(0, fs);
                self.a.sse_r(0, 0x5b, 0, 0); // cvtdq2ps
                self.a.sse_m(0, 0x59, 0, BX, sc!(scales) + 16 * (x as i32 - 16));
                return true;
            }
            (_, 20..=23) => {
                self.ld(0, fs);
                if !ok(fs) {
                    self.clamp(0, 3);
                }
                self.a.sse_m(0, 0x59, 0, BX, sc!(scales) + 16 * (x as i32 - 16));
                self.a.sse_r(0xf3, 0x5b, 1, 0); // cvttps2dq
                // too big and positive: 0x7fffffff
                self.mov(2, 0);
                self.a.sse_m(0, 0x54, 2, BX, sc!(exp));
                self.a.sse_m(0x66, 0x66, 2, BX, sc!(big));
                self.a.sse_m(0x66, 0x66, 0, BX, sc!(ones));
                self.a.sse_r(0, 0x54, 0, 2);
                self.a.sse_r(0, 0x57, 0, 1);
                return false;
            }
            (_, 29) => {
                self.ld(0, fs);
                self.a.sse_r(0, 0x54, 0, 14);
                return ok(fs);
            }
            (_, 28 | 30 | 32..=39) => {
                let (k, i) = QI[x as usize - 28];
                (k, if i { T::I } else { T::Q })
            }
            _ => (FULL[x as usize - 40], T::Full),
        };
        // xmm0 = s, xmm1 = t
        self.ld(0, fs);
        let t_ok = match t {
            T::Lane(l) => {
                self.ld(1, ft);
                self.a.sse_ri(0x66, 0x70, 1, 1, l as u8 * 0x55);
                ok(ft)
            }
            T::Full => {
                self.ld(1, ft);
                ok(ft)
            }
            T::Q | T::I => {
                self.a.sse_m(0xf3, 0x10, 1, BP, vi(if matches!(t, T::Q) { 22 } else { 21 }));
                self.a.sse_ri(0x66, 0x70, 1, 1, 0);
                false
            }
        };
        if k == 4 || k == 5 {
            // the raw operand that wins the comparison
            self.mov(2, 0);
            self.mov(4, 1);
            if !ok(fs) {
                self.clamp(2, 3);
            }
            if !t_ok {
                self.clamp(4, 3);
            }
            // mask: take s
            if k == 4 {
                self.a.sse_r(0, 0xc2, 4, 2); // t < s
                self.a.u8(1);
                self.mov(2, 4);
            } else {
                self.a.sse_r(0, 0xc2, 2, 4); // s < t
                self.a.u8(1);
            }
            self.a.sse_r(0, 0x54, 0, 2);
            self.a.sse_r(0, 0x55, 2, 1);
            self.a.sse_r(0, 0x56, 0, 2);
            return ok(fs) && t_ok;
        }
        if !ok(fs) {
            self.clamp(0, 3);
        }
        if !t_ok {
            self.clamp(1, 3);
        }
        match k {
            0 => self.a.sse_r(0, 0x58, 0, 1),
            1 => self.a.sse_r(0, 0x5c, 0, 1),
            6 => self.a.sse_r(0, 0x59, 0, 1),
            _ => {
                self.a.sse_r(0, 0x59, 0, 1);
                self.ld(2, ACC);
                if !ok(ACC) {
                    self.clamp(2, 3);
                }
                self.a.sse_r(0, if k == 2 { 0x58 } else { 0x5c }, 2, 0);
                self.mov(0, 2);
            }
        }
        true
    }

    /// The MAC flags of xmm0 under `dest` to a slot.
    fn mac(&mut self, dest: u32, slot: u8) {
        self.a.sse_ri(0x66, 0x70, 1, 0, 0x1b);
        self.a.sse_r(0, 0x50, CX, 1);
        self.a.sse_r(0, 0x54, 1, 14);
        self.a.sse_r(0, 0x57, 2, 2);
        self.a.sse_r(0x66, 0x76, 1, 2);
        self.a.sse_r(0, 0x50, AX, 1);
        if dest & 15 != 15 {
            self.a.ri(false, 4, CX, (dest & 15) as i32);
            self.a.ri(false, 4, AX, (dest & 15) as i32);
        }
        self.a.sh(false, 4, CX, 4);
        self.a.rr(false, 0x09, AX, CX);
        self.a.st32(AX, BX, sc!(flight) + 4 * slot as i32);
    }

    /// `((vi[r] + off) & 0xff) * 16` to eax.
    fn qaddr(&mut self, r: usize, off: u32) {
        self.a.ld32(AX, BP, vi(r));
        if off != 0 {
            self.a.ri(false, 0, AX, off as i32);
        }
        self.a.ri(false, 4, AX, 0xff);
        self.a.sh(false, 4, AX, 4);
    }

    /// xmm6's lanes of `dest` to VU memory at eax.
    fn part(&mut self, dest: u32) {
        if dest == 0 {
            return;
        }
        self.a.sse_x(0, 0x10, 5, R12, AX);
        self.a.sse4_r(0x3a, 0x0c, 5, 6);
        self.a.u8((dest >> 3 & 1 | dest >> 1 & 2 | dest << 1 & 4 | dest << 3 & 8) as u8);
        self.a.sse_x(0, 0x11, 5, R12, AX);
    }
    /// A 16-bit value from VU memory at eax, from the first lane of `dest`.
    fn int(&mut self, it: usize, dest: u32) {
        let l = (0..4).find(|l| dest & (8 >> l) != 0).unwrap_or(0);
        if l != 0 {
            self.a.ri(false, 0, AX, 4 * l);
        }
        self.a.rx(false, true, 0xb7, AX, R12, AX);
        self.set_vi(it, AX);
    }
    /// VI `it` to VU memory at eax, to every lane of `dest`.
    fn int_out(&mut self, it: usize, dest: u32) {
        self.a.ld32(CX, BP, vi(it));
        self.a.ri(false, 4, CX, 0xffff);
        for l in 0..4 {
            if dest & (8 >> l) != 0 {
                self.a.rx(false, false, 0x89, CX, R12, AX);
            }
            if l < 3 {
                self.a.ri(false, 0, AX, 4);
            }
        }
    }

    /// A lower op that is not a branch. xmm0 is kept.
    fn lower(&mut self, op: u32) {
        let dest = op >> 21 & 15;
        let (it, is, id) = ((op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as usize);
        let imm11 = ((op & 0x7ff) as i32) << 21 >> 21;
        let x = op & 3 | op >> 4 & 0x7c;
        let step = |g: &mut Self, r: usize, by: i32| {
            g.a.ld32(AX, BP, vi(r));
            g.a.ri(false, 0, AX, by);
            g.set_vi(r, AX);
        };
        match (op >> 25, op & 63) {
            (0x00, _) => {
                self.qaddr(is, imm11 as u32);
                self.a.sse_x(0, 0x10, 6, R12, AX);
                self.store(6, it, dest);
            }
            (0x01, _) if dest == 15 => {
                self.qaddr(it, imm11 as u32);
                self.ld(6, is);
                self.a.sse_x(0, 0x11, 6, R12, AX);
            }
            (0x01, _) => {
                self.qaddr(it, imm11 as u32);
                self.ld(6, is);
                self.part(dest);
            }
            (0x04, _) => {
                self.qaddr(is, imm11 as u32);
                self.int(it, dest);
            }
            (0x05, _) => {
                self.qaddr(is, imm11 as u32);
                self.int_out(it, dest);
            }
            (o @ 0x10..=0x13, _) => {
                let im = (op & 0xff_ffff) as i32;
                if o == 0x11 {
                    self.a.st32_i(BP, vi(18), im as u32);
                    return;
                }
                self.a.ld32(AX, BP, vi(18));
                match o {
                    0x12 => self.a.ri(false, 4, AX, im),
                    0x13 => {
                        self.a.ri(false, 1, AX, im);
                        self.a.ri(false, 4, AX, 0xff_ffff);
                        self.a.ri(false, 7, AX, 0xff_ffff);
                    }
                    _ => {
                        self.a.ri(false, 4, AX, 0xff_ffff);
                        self.a.ri(false, 7, AX, im);
                    }
                }
                self.a.setcc_ax(if o == 0x12 { NE } else { E });
                self.a.st32(AX, BP, vi(1));
            }
            (o @ 0x14..=0x17, _) => {
                let im = (op >> 10 & 0x800 | op & 0x7ff) as i32;
                self.a.ld32(AX, BP, vi(16));
                if o == 0x15 {
                    self.a.ri(false, 4, AX, 0x3f);
                    self.a.ri(false, 1, AX, im & 0xfc0);
                    self.a.st32(AX, BP, vi(16));
                    return;
                }
                if o == 0x17 {
                    self.a.ri(false, 1, AX, im);
                }
                self.a.ri(false, 4, AX, if o == 0x16 { im } else { 0xfff });
                if o != 0x16 {
                    self.a.ri(false, 7, AX, if o == 0x14 { im } else { 0xfff });
                    self.a.setcc_ax(E);
                }
                self.set_vi(it, AX);
            }
            (o @ (0x18 | 0x1a | 0x1b), _) => {
                self.a.ld32(AX, BP, vi(is));
                self.a.ri(false, 4, AX, 0xffff);
                self.a.ld32(CX, BP, vi(17));
                match o {
                    0x18 => {
                        self.a.ri(false, 4, CX, 0xffff);
                        self.a.rr(false, 0x39, AX, CX);
                        self.a.setcc_ax(E);
                    }
                    0x1a => self.a.rr(false, 0x21, AX, CX),
                    _ => self.a.rr(false, 0x09, AX, CX),
                }
                self.set_vi(it, AX);
            }
            (0x1c, _) => {
                self.a.ld32(AX, BP, vi(18));
                self.a.ri(false, 4, AX, 0xfff);
                self.set_vi(it, AX);
            }
            (o @ (8 | 9), _) => {
                let im = (op >> 10 & 0x7800 | op & 0x7ff) as i32;
                self.a.ld32(AX, BP, vi(is));
                self.a.ri(false, if o == 8 { 0 } else { 5 }, AX, im);
                self.set_vi(it, AX);
            }
            (0x40, f @ (0x30 | 0x31 | 0x34 | 0x35)) => {
                self.a.ld32(AX, BP, vi(is));
                self.a.rm(false, [0x03, 0x2b, 0, 0, 0x23, 0x0b][f as usize - 0x30], AX, BP, vi(it));
                self.set_vi(id, AX);
            }
            (0x40, 0x32) => {
                self.a.ld32(AX, BP, vi(is));
                self.a.ri(false, 0, AX, ((op >> 6 & 31) as i32) << 27 >> 27);
                self.set_vi(it, AX);
            }
            (0x40, 0x3c..=0x3f) if matches!(x, 0x30 | 0x31 | 0x34..=0x37 | 0x3b..=0x3f) => match x {
                0x30 | 0x31 => {
                    self.ld(6, is);
                    if x == 0x31 {
                        self.a.sse_ri(0x66, 0x70, 6, 6, 0x39);
                    }
                    self.store(6, it, dest);
                }
                0x34 | 0x36 => {
                    if x == 0x36 {
                        step(self, is, -1);
                    }
                    self.qaddr(is, 0);
                    self.a.sse_x(0, 0x10, 6, R12, AX);
                    self.store(6, it, dest);
                    if x == 0x34 {
                        step(self, is, 1);
                    }
                }
                0x35 | 0x37 => {
                    // the register is read before the address register changes; both are separate files
                    self.ld(6, is);
                    if x == 0x37 {
                        step(self, it, -1);
                    }
                    self.qaddr(it, 0);
                    if dest == 15 {
                        self.a.sse_x(0, 0x11, 6, R12, AX);
                    } else {
                        self.part(dest);
                    }
                    if x == 0x35 {
                        step(self, it, 1);
                    }
                }
                0x3c => {
                    self.a.ld32(AX, BP, vf(is) + 4 * (op >> 21 & 3) as i32);
                    self.a.ri(false, 4, AX, 0xffff);
                    self.set_vi(it, AX);
                }
                0x3d => {
                    self.a.b.extend_from_slice(&[0x0f, 0xbf, 0x85]); // movsx eax, word [rbp + d32]
                    self.a.u32(vi(is) as u32);
                    self.a.sse_r(0x66, 0x6e, 6, AX);
                    self.a.sse_ri(0x66, 0x70, 6, 6, 0);
                    self.store(6, it, dest);
                }
                0x3e => {
                    self.qaddr(is, 0);
                    self.int(it, dest);
                }
                0x3f => {
                    self.qaddr(is, 0);
                    self.int_out(it, dest);
                }
                _ => {}
            },
            (0x40, 0x3c..=0x3f) if matches!(x, 0x38..=0x3a) => {
                // DIV, SQRT, RSQRT to `q`, by the VU's rounding (as vec.rs)
                let (a, b) = (vf(is) + 4 * (op >> 21 & 3) as i32, vf(it) + 4 * (op >> 23 & 3) as i32);
                self.a.sse_m(0xf3, 0x10, 2, BP, b);
                if x != 0x38 {
                    self.a.sse_r(0, 0x54, 2, 14);
                    self.clamp(2, 3);
                    self.a.sse_r(0xf3, 0x51, 2, 2);
                }
                if x == 0x39 {
                    self.a.sse_m(0xf3, 0x11, 2, BX, sc!(q));
                    return;
                }
                self.a.sse_m(0xf3, 0x10, 1, BP, a);
                // x4: the largest number with the quotient's sign; x5: divided by nothing
                self.mov(4, 1);
                self.a.sse_r(0, 0x57, 4, 2);
                self.a.sse_r(0, 0x54, 4, 13);
                self.a.sse_r(0, 0x56, 4, 12);
                self.mov(5, 2);
                self.a.sse_m(0, 0x54, 5, BX, sc!(exp));
                self.a.sse_r(0, 0x57, 3, 3);
                self.a.sse_r(0x66, 0x76, 5, 3);
                self.clamp(1, 3);
                self.clamp(2, 3);
                self.a.sse_r(0xf3, 0x5e, 1, 2);
                self.a.sse_r(0, 0x54, 4, 5);
                self.a.sse_r(0, 0x55, 5, 1);
                self.a.sse_r(0, 0x56, 5, 4);
                self.a.sse_m(0xf3, 0x11, 5, BX, sc!(q));
            }
            _ => {
                self.a.sse_m(0, 0x29, 0, BX, sc!(up));
                self.helper(help::lower as *const () as u64, op);
                self.a.sse_m(0, 0x28, 0, BX, sc!(up));
            }
        }
    }
    fn helper(&mut self, f: u64, op: u32) {
        self.a.lea64(DI, BP, -BIAS);
        self.a.rr(true, 0x89, SI, BX);
        self.a.mov_i(DX, op as u64);
        self.a.mov_i(AX, f);
        self.a.call_r(AX);
        self.consts();
    }

    /// Everything on its way arrives; the program ends, or waits at `park`.
    fn finish(&mut self, q: bool, fl: &[(u8, bool, u8)], park: Option<u16>) {
        if q {
            self.land_q();
        }
        self.land_all(fl);
        self.a.st32_i(BX, sc!(end), park.map_or(1, |p| 2 | (p as u32) << 16));
        let mut l = std::mem::take(&mut self.out);
        self.a.jmp(&mut l);
        self.out = l;
    }
    /// Behind a computed jump: `run` goes on where it leads.
    fn leave(&mut self, mut s: State) -> Result<(), String> {
        s.pc = 0;
        let id = match self.exits.iter().position(|e| e.set == self.set && e.state == s) {
            Some(i) => i,
            None => {
                self.exits.push(Exit { set: self.set, state: s, starts: Box::new([const { None }; 512]) });
                self.exits.len() - 1
            }
        };
        if id > 0xffff {
            return Err("too many computed jumps".into());
        }
        self.a.st32_i(BX, sc!(end), 3 | (id as u32) << 16);
        let mut l = std::mem::take(&mut self.out);
        self.a.jmp(&mut l);
        self.out = l;
        Ok(())
    }
    fn land_q(&mut self) {
        self.a.ld32(AX, BX, sc!(q));
        self.a.st32(AX, BP, vi(22));
    }
    fn land_all(&mut self, fl: &[(u8, bool, u8)]) {
        for (i, f) in fl.iter().enumerate() {
            let last = !fl[i + 1..].iter().any(|g| !g.1);
            if !f.1 || !fl[i + 1..].iter().any(|g| g.1) {
                self.land(f.1, f.2, last);
            }
        }
    }

    fn build(&mut self, mut s: State) -> Result<(), String> {
        let n = self.nodes[&s];
        let mut l = std::mem::take(&mut self.labels[n]);
        self.a.here(&mut l);
        self.labels[n] = l;
        let rd = |m: &[u8], a: usize| u32::from_le_bytes(m[a..a + 4].try_into().unwrap());
        let pc = s.pc as usize;
        let (lo, hi) = (rd(self.m, pc), rd(self.m, pc + 4));
        let ibit = hi >> 31 != 0;
        // The op itself computed once, only for what it reads and writes.
        let op = hi & 0x07ff_ffff;
        let up = self.c.vu_upper_g::<true>(op, 0)?;
        let (lr, waitq, div) = if ibit { ([(NONE, 0); 2], false, false) } else { Cpu::vu0_lower_reads(lo) };
        // stalls
        let mut need = 0u8;
        for &(r, m) in up.reads.iter().chain(&lr) {
            if r != NONE {
                for i in 0..4 {
                    if m & (8 >> i) != 0 {
                        need = need.max(s.ready[r][i]);
                    }
                }
            }
        }
        if waitq || div {
            need = need.max(s.q.unwrap_or(0));
        }
        let pass = |s: &mut State, by: u8| {
            for r in &mut s.ready {
                for v in r {
                    *v = v.saturating_sub(by);
                }
            }
            s.q = s.q.map(|q| q.saturating_sub(by));
            for f in &mut s.fl {
                f.0 = f.0.saturating_sub(by);
            }
        };
        pass(&mut s, need);
        if s.q == Some(0) {
            self.land_q();
            s.q = None;
        }
        let k = s.fl.iter().take_while(|f| f.0 == 0).count();
        let now: Vec<_> = s.fl.drain(..k).collect();
        self.land_all(&now);
        // values
        let mut clean = false;
        if up.dst != NONE {
            clean = self.upper(op, s.clean);
        } else if up.clip.is_some() {
            self.helper(help::clip as *const () as u64, op);
        }
        // the lower op, from the state before the pair
        let mut branch: Option<(u16, bool)> = None; // target, conditional
        if !ibit && lo != 0x8000_033c {
            let o = lo >> 25;
            let (it, is) = ((lo >> 16 & 31) as usize, (lo >> 11 & 31) as usize);
            let t = ((pc as i64 + 8 + ((((lo & 0x7ff) as i32) << 21 >> 21) as i64) * 8) as usize & 0xff8) as u16;
            match o {
                0x20 => branch = Some((t, false)),
                0x21 => {
                    self.a.mov_i(AX, ((pc + 16) / 8) as u64);
                    self.set_vi(it, AX);
                    branch = Some((t, false));
                }
                0x24 | 0x25 => {
                    if s.taken == Some(DYN) {
                        return Err("computed jump behind a computed jump".into());
                    }
                    self.a.ld32(AX, BP, vi(is));
                    self.a.ri(false, 4, AX, 0x1ff);
                    self.a.sh(false, 4, AX, 3);
                    self.a.st32(AX, BX, sc!(jump));
                    if o == 0x25 {
                        self.a.mov_i(AX, ((pc + 16) / 8) as u64);
                        self.set_vi(it, AX);
                    }
                    branch = Some((DYN, false));
                }
                0x28 | 0x29 | 0x2c..=0x2f => {
                    // cmp of the low halves, signed
                    self.a.b.extend_from_slice(&[0x0f, 0xbf]);
                    self.a.b.push(0x85); // movsx eax, word [rbp + d32]
                    self.a.u32(vi(is) as u32);
                    let cc = if o < 0x2c {
                        self.a.b.extend_from_slice(&[0x0f, 0xbf, 0x8d]);
                        self.a.u32(vi(it) as u32);
                        self.a.rr(false, 0x39, AX, CX);
                        if o == 0x28 { E } else { NE }
                    } else {
                        self.a.rr(false, 0x85, AX, AX);
                        [S, G, LE, NS][o as usize - 0x2c]
                    };
                    self.a.setcc_ax(cc);
                    self.a.st32(AX, BX, sc!(cond));
                    branch = Some((t, true));
                }
                _ => {
                    // Known ops only (the interpreter stops at others).
                    let known = matches!(o, 0 | 1 | 4 | 5 | 8 | 9 | 0x10..=0x18 | 0x1a..=0x1c)
                        || o == 0x40 && (matches!(lo & 63, 0x30 | 0x31 | 0x32 | 0x34 | 0x35) || lo & 63 >= 0x3c && matches!(lo & 3 | lo >> 4 & 0x7c, 0x30 | 0x31 | 0x34..=0x43));
                    if !known {
                        return Err(format!("unknown lower op {lo:08x}"));
                    }
                    self.lower(lo);
                    let dest = lo >> 21 & 15;
                    let x = lo & 3 | lo >> 4 & 0x7c;
                    if (o == 0 || o == 0x40 && lo & 63 >= 0x3c && matches!(x, 0x30 | 0x31 | 0x34 | 0x36 | 0x3d | 0x40 | 0x41)) && it != 0 {
                        for i in 0..4 {
                            if dest & (8 >> i) != 0 {
                                s.ready[it][i] = 4;
                            }
                        }
                        let same = matches!((o, x), (0x40, 0x30 | 0x31)) && s.clean >> is & 1 != 0;
                        if !(same && (dest == 15 || s.clean >> it & 1 != 0)) {
                            s.clean &= !(1 << it);
                        }
                    }
                    if div {
                        s.q = Some(if x == 0x3a { 13 } else { 7 });
                    }
                }
            }
        }
        // A backward branch over a pure wait loop, taken: only the EE can end it.
        if let Some((t, cond)) = branch && t as usize <= pc && s.taken.is_none() && !s.end && self.c.vu0_is_spin(t as usize, pc) {
            let mut go = Label::default();
            if cond {
                self.a.ld32(AX, BX, sc!(cond));
                self.a.rr(false, 0x85, AX, AX);
                self.a.jcc(E, &mut go);
            }
            let fl = s.fl.clone();
            self.finish(s.q.is_some(), &fl, Some(t));
            if !cond {
                return Ok(());
            }
            self.a.here(&mut go);
            branch = None;
        }
        // the upper result
        if up.dst != NONE {
            if up.dst != 0 {
                self.store(0, up.dst, up.mask);
                for i in 0..4 {
                    if up.mask & (8 >> i) != 0 {
                        s.ready[up.dst][i] = 4;
                    }
                }
                let bit = 1u64 << up.dst;
                if up.mask & 15 == 15 && clean {
                    s.clean |= bit;
                } else if !clean {
                    s.clean &= !bit;
                }
            }
        }
        if up.mac.is_some() || up.clip.is_some() {
            if s.fl.len() == 8 {
                let f = s.fl.remove(0);
                self.land_all(&[f]);
            }
            let slot = (0..8).find(|k| !s.fl.iter().any(|f| f.2 == *k)).unwrap();
            if up.clip.is_some() {
                self.a.ld32(AX, BX, sc!(clip_new));
                self.a.st32(AX, BX, sc!(clip));
                self.a.st32(AX, BX, sc!(flight) + 4 * slot as i32);
            } else {
                self.mac(up.mask, slot);
            }
            s.fl.push((4, up.clip.is_some(), slot));
        }
        if ibit {
            self.a.st32_i(BP, vi(21), lo);
        }
        pass(&mut s, 1);
        if s.end {
            let fl = s.fl.clone();
            self.finish(s.q.is_some(), &fl, None);
            return Ok(());
        }
        s.end = hi & 0x4000_0000 != 0;
        let next = s.taken.take().unwrap_or((pc as u16 + 8) & 0xff8);
        if next == DYN && branch.is_some() {
            return Err("branch behind a computed jump".into());
        }
        let next = if next == DYN { DYN } else { next & 0xff8 };
        if next == DYN || (next as usize) <= pc {
            // a loop: never for ever
            // dec qword [rbx + left]
            self.a.b.extend_from_slice(&[0x48, 0xff, 0x8b]);
            self.a.u32(sc!(left) as u32);
            let mut l = std::mem::take(&mut self.out);
            self.a.jcc(E, &mut l);
            self.out = l;
        }
        if next == DYN {
            return self.leave(s);
        }
        s.pc = next;
        if let Some((t, cond)) = branch {
            let mut b = s.clone();
            b.taken = Some(t);
            let b = self.node(b);
            if !cond {
                self.jump(None, b);
                return Ok(());
            }
            self.a.ld32(AX, BX, sc!(cond));
            self.a.rr(false, 0x85, AX, AX);
            self.jump(Some(NE), b);
        }
        let known = self.nodes.contains_key(&s);
        let n = self.node(s);
        if known {
            self.jump(None, n);
        } else {
            // straight on: written next
            let s = self.todo.pop_back().unwrap();
            self.todo.push_front(s);
        }
        Ok(())
    }
}

/// The code from one state on (at the start of a run: `State::new`); `m`: micro memory.
fn build(c: &Cpu, from: State, set: usize, exits: &mut Vec<Exit>, scratch: *const Scratch) -> Result<fn(&mut Core), String> {
    let mut g = Gen {
        a: Asm::default(),
        c,
        m: &c.mem.vu0m,
        nodes: HashMap::new(),
        labels: Vec::new(),
        todo: VecDeque::new(),
        out: Label::default(),
        vec: crate::translate::vec_ptr(),
        exits,
        set,
    };
    prologue(&mut g.a);
    g.a.lea64(BP, DI, BIAS);
    g.a.mov_i(BX, scratch as u64);
    g.a.ld64(R12, BP, at!(mem) + offset_of!(ee_core::mem::Mem, vu0d) as i32 + g.vec);
    g.consts();
    g.node(from);
    while let Some(s) = g.todo.pop_front() {
        g.build(s)?;
        if g.labels.len() > FMAX {
            return Err("too many timing states".into());
        }
    }
    let mut l = std::mem::take(&mut g.out);
    g.a.here(&mut l);
    epilogue(&mut g.a);
    let code = Code::new(&g.a.b, |_| ())?;
    // SAFETY: built code takes the state's address in rdi, as Rust passes a single reference.
    Ok(unsafe { std::mem::transmute::<*mut u8, fn(&mut Core)>(code.at) })
}

/// The wait loop at `pc` that a program is parked at, `head: IBEQ / IBNE is, it, out; NOP; B head; NOP` or a lone IBEQ / IBNE to
/// itself: the registers, and whether it goes on waiting while they are equal.
fn waits(c: &Cpu, pc: usize) -> Option<(u8, u8, bool)> {
    let rd = |a: usize| u32::from_le_bytes(c.mem.vu0m[a & 0xff8..][..4].try_into().unwrap());
    let op = rd(pc);
    let to = |a: usize, op: u32| (a as i64 + 8 + ((((op & 0x7ff) as i32) << 21 >> 21) as i64) * 8) as usize & 0xff8;
    let eq = match op >> 25 {
        0x28 => true,
        0x29 => false,
        _ => return None,
    };
    if pc + 32 > c.mem.vu0m.len() || rd(pc + 8) != 0x8000_033c {
        return None;
    }
    let r = ((op >> 11 & 31) as u8, (op >> 16 & 31) as u8);
    if to(pc, op) == pc {
        return c.vu0_is_spin(pc, pc).then_some((r.0, r.1, eq));
    }
    let b = rd(pc + 16);
    (b >> 25 == 0x20 && to(pc + 16, b) == pc && c.vu0_is_spin(pc, pc + 16)).then_some((r.0, r.1, !eq))
}

/// What runs from one place on. `f` None: the interpreter does. `wait`: `waits`.
#[derive(Clone, Copy)]
struct Entry {
    f: Option<fn(&mut Core)>,
    wait: Option<(u8, u8, bool)>,
}
/// By address / 8; None: not met yet.
type Starts = [Option<Entry>; 512];

/// A state behind a computed jump and what was built from it on, by where the jump went.
struct Exit {
    set: usize,
    state: State,
    starts: Box<Starts>,
}

/// What one `Cpu`'s thread has built. A game resumes its programs some ten thousand times a field, so finding one is a look into a table.
struct Programs {
    scratch: Box<Scratch>,
    /// by hash of micro memory
    known: HashMap<u64, usize>,
    sets: Vec<Box<Starts>>,
    exits: Vec<Exit>,
    /// micro memory's generation and place, and which set that is
    now: (u32, usize),
    hash: u64,
    set: usize,
    /// Places left to the interpreter only because there was no memory for their code: (exit or MAX, set, slot), tried again now and then.
    refused: Vec<(usize, usize, usize)>,
    missed: u32,
    said: u32,
}

impl Programs {
    /// The code for `slot`, behind exit `via` or (MAX) from the start of a run.
    #[cold]
    fn make(&mut self, c: &Cpu, via: usize, slot: usize) -> Entry {
        let t = std::time::Instant::now();
        let mut from = if via == usize::MAX { State::new(0) } else { self.exits[via].state.clone() };
        from.pc = (slot * 8) as u16;
        let set = self.set;
        let r = build(c, from, set, &mut self.exits, &*self.scratch);
        self.said += 1;
        if self.said <= 200 {
            let how = if via == usize::MAX { "" } else { " (computed jump)" };
            match &r {
                Ok(_) => eprintln!("jit: vector program {:016x} at {:03x}{how}: built in {} us", self.hash, slot * 8, t.elapsed().as_micros()),
                Err(e) => eprintln!("jit: vector program {:016x} at {:03x}{how}: left to the interpreter ({e})", self.hash, slot * 8),
            }
        }
        // code memory's own errors (mem.rs)
        if r.as_ref().is_err_and(|e| e.contains("memory") || e.contains("refused")) {
            self.refused.push((via, set, slot));
        }
        let e = Entry { f: r.ok(), wait: if via == usize::MAX { waits(c, slot * 8) } else { None } };
        if via == usize::MAX { self.sets[set][slot] = Some(e) } else { self.exits[via].starts[slot] = Some(e) }
        e
    }
    /// A run went to the interpreter: what had no memory is tried again every few thousand times.
    #[cold]
    fn miss(&mut self) {
        self.missed += 1;
        if self.missed >= 20_000 {
            self.missed = 0;
            for (via, set, slot) in std::mem::take(&mut self.refused) {
                if via == usize::MAX { self.sets[set][slot] = None } else { self.exits[via].starts[slot] = None }
            }
        }
    }
}

fn scratch() -> Box<Scratch> {
    let s4 = |x: f32| [x; 4];
    let mut s = Box::new(Scratch {
        up: [0; 4],
        max: [0x7f7f_ffff; 4],
        sign: [0x8000_0000; 4],
        abs: [0x7fff_ffff; 4],
        scales: [s4(1.0), s4(0.0625), s4(1.0 / 4096.0), s4(1.0 / 32768.0), s4(1.0), s4(16.0), s4(4096.0), s4(32768.0)],
        exp: [0x7f80_0000; 4],
        big: [0x4e80_0000; 4],
        ones: [u32::MAX; 4],
        flight: [0; 8],
        q: 0,
        clip: 0,
        clip_new: 0,
        cond: 0,
        jump: 0,
        end: 0,
        left: 0,
        status: [0; 256],
    });
    for (m, v) in s.status.iter_mut().enumerate() {
        let st = (m & 0xf != 0) as u32 | ((m & 0xf0 != 0) as u32) << 1;
        *v = st | st << 6;
    }
    s
}

/// The one used last. Each belongs to the micro memory at `now.1`, that is to one `Cpu`, and is only touched by who holds that `Cpu`.
static LAST: std::sync::atomic::AtomicPtr<Programs> = std::sync::atomic::AtomicPtr::new(std::ptr::null_mut());
static ALL: std::sync::Mutex<Vec<(usize, usize)>> = std::sync::Mutex::new(Vec::new());

#[cold]
fn programs(at: usize) -> *mut Programs {
    let mut all = ALL.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(p) = all.iter().find(|a| a.0 == at) {
        return p.1 as *mut Programs;
    }
    let p = Box::into_raw(Box::new(Programs { scratch: scratch(), known: HashMap::new(), sets: Vec::new(), exits: Vec::new(), now: (0, at), hash: 0, set: usize::MAX, refused: Vec::new(), missed: 0, said: 0 }));
    all.push((at, p as usize));
    p
}

/// `Cpu::vu0_exec_interp`, built. None: this program is left to the interpreter.
pub fn run(c: &mut Cpu, pc: usize) -> Option<Result<u64, String>> {
    use std::sync::atomic::Ordering::{Acquire, Release};
    let at = c.mem.vu0m.as_ptr() as usize;
    let mut last = LAST.load(Acquire);
    // SAFETY: never freed; `now.1` never changes.
    if last.is_null() || unsafe { (&raw const (*last).now.1).read() } != at {
        last = programs(at);
        LAST.store(last, Release);
    }
    // SAFETY: it is this `Cpu`'s, which is borrowed mutably here.
    let p = unsafe { &mut *last };
    {
        // micro memory changes only with its generation number
        if p.now.0 != c.mem.vu0m_gen || p.set == usize::MAX {
            let h = c.mem.vu0m.chunks_exact(8).fold(0xcbf2_9ce4_8422_2325u64, |h, b| (h ^ u64::from_le_bytes(b.try_into().unwrap())).wrapping_mul(0x100_0000_01b3).rotate_left(23));
            let sets = &mut p.sets;
            p.set = *p.known.entry(h).or_insert_with(|| {
                sets.push(Box::new([None; 512]));
                sets.len() - 1
            });
            (p.now.0, p.hash) = (c.mem.vu0m_gen, h);
        }
        let slot = pc >> 3 & 511;
        let e = match p.sets[p.set][slot] {
            Some(e) => e,
            None => p.make(c, usize::MAX, slot),
        };
        // parked at a loop whose condition still holds: it waits on, nothing else changes
        if let Some((a, b, eq)) = e.wait && (c.vi[a as usize] as u16 == c.vi[b as usize] as u16) == eq {
            c.vu0_stats[1] += 1;
            c.vi[29] = 1 | (pc as u32) << 16;
            return Some(Ok(0));
        }
        let Some(mut f) = e.f else {
            p.miss();
            return None;
        };
        {
            let s = &mut *p.scratch;
            (s.end, s.left, s.clip) = (0, 5_000_000, c.vi[18]);
        }
        let _chop = ee_core::fpu::ChopGuard::new();
        loop {
            f(c.core_mut());
            // the code changed them behind the compiler's back
            let s = &raw const *p.scratch;
            let end = unsafe { (&raw const (*s).end).read_volatile() };
            return Some(match end & 0xffff {
                0 => Err(format!("VU0 microprogram ran without ending or waiting (from {pc:04x})")),
                1 => Ok(0),
                2 => {
                    c.vu0_stats[1] += 1;
                    c.vi[29] = 1 | (end >> 16) << 16;
                    Ok(0)
                }
                _ => {
                    let via = (end >> 16) as usize;
                    let slot = unsafe { (&raw const (*s).jump).read_volatile() } as usize >> 3 & 511;
                    p.scratch.end = 0;
                    let e = match p.exits[via].starts[slot] {
                        Some(e) => e,
                        None => p.make(c, via, slot),
                    };
                    if let Some(g) = e.f {
                        f = g;
                        continue;
                    }
                    p.miss();
                    // the interpreter takes over with what is on its way
                    let (st, s) = (&p.exits[via].state, unsafe { std::ptr::read_volatile(&raw const *p.scratch) });
                    let from = ee_oracle::vu::Flight {
                        ready: st.ready,
                        q: st.q.map(|q| (q, s.q)),
                        flags: st.fl.iter().map(|&(n, clip, k)| (n, clip, s.flight[k as usize])).collect(),
                        clip: s.clip,
                        end: st.end,
                    };
                    c.vu0_exec_interp_from(slot * 8, Some(&from))
                }
            });
        }
    }
}

/// From now on VU0 programs run built.
pub fn start() {
    let _ = ee_oracle::vu0aot::VU0_JIT.set(run);
}
