//! The compiler's float and vector instructions, written out in place. While such a function runs, the processor itself rounds as the
//! PS2 does (`fpu::CSR_CHOP`: toward zero, no denormals); only infinities and NaNs, which the PS2 does not have, are taken care of here.
//! Results match the interpreter bit for bit (bin/jitcheck.rs). SPDX-License-Identifier: GPL-3.0-or-later
use super::*;
use ee_core::cpu::{BC_KIND, FULL, MADD, MAX, MIN, MSUB, MUL, QI, SUB};
use ee_core::fpu::CSR_CHOP;

/// Constants next to the code, 16 bytes each.
#[derive(Clone, Copy)]
#[repr(usize)]
pub(super) enum K {
    /// Clamp: the largest positive and the largest negative float as numbers.
    Pos, Neg, Mag, Sign, Exp, N24, S4, S12, S15, F4, F12, F15, Csr, Lanes,
}
pub(super) const POOL_LEN: usize = K::Lanes as usize + 16;

fn pool(normal: u32) -> Vec<[u32; 4]> {
    let f = |x: f32| [x.to_bits(); 4];
    let mut v = vec![
        [0x7f7f_ffff; 4], [0xff7f_ffff; 4], [0x7fff_ffff; 4], [0x8000_0000; 4], [0x7f80_0000; 4], [24; 4],
        f(1.0 / 16.0), f(1.0 / 4096.0), f(1.0 / 32768.0), f(16.0), f(4096.0), f(32768.0), [CSR_CHOP, normal, 0, 0],
    ];
    v.extend((0..16u32).map(|d| std::array::from_fn(|l| if d & (8 >> l) != 0 { !0 } else { 0 })));
    v
}

fn csr_now() -> u32 {
    let mut v = 0u32;
    unsafe { std::arch::asm!("stmxcsr dword ptr [{}]", in(reg) &mut v, options(nostack)) };
    v
}

/// Lanes of `dest` with lane 0 at bit 0.
fn lanes(dest: u32) -> u8 {
    ((dest & 1) << 3 | (dest & 2) << 1 | (dest & 4) >> 1 | (dest & 8) >> 3) as u8
}

const ACC: usize = 32;
enum T {
    All(usize),
    Lane(usize, usize),
    Vi(usize),
}
/// An FMAC-like op: kind, fs, second operand, destination.
fn form(op: u32) -> Option<(u8, usize, T, usize)> {
    if op >> 26 != 18 || op >> 21 & 31 < 16 {
        return None;
    }
    let (ft, fs, fd, bc) = ((op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as usize, (op & 3) as usize);
    let qi = |(k, i): (u8, bool)| (k, T::Vi(if i { 21 } else { 22 }));
    let f = (op & 63) as usize;
    let ((k, t), d) = match f {
        0..=27 => ((BC_KIND[f >> 2], T::Lane(ft, bc)), fd),
        28..=39 => (qi(QI[f - 28]), fd),
        40..=45 | 47 => ((FULL[f - 40], T::All(ft)), fd),
        60.. => {
            let x = ((op & 3) | (op >> 4 & 0x7c)) as usize;
            match x {
                0..=15 | 24..=27 => ((BC_KIND[x >> 2], T::Lane(ft, bc)), ACC),
                28 | 30 | 32..=39 => (qi(QI[x - 28]), ACC),
                40..=42 | 44 | 45 => ((FULL[x - 40], T::All(ft)), ACC),
                _ => return None,
            }
        }
        _ => return None,
    };
    Some((k, fs, t, d))
}
/// Writes the MAC and status flags.
fn sets_flags(op: u32) -> bool {
    let outer = op >> 26 == 18 && op >> 21 & 31 >= 16 && (op & 63 == 46 || op & 63 >= 60 && (op & 3 | op >> 4 & 0x7c) == 46);
    outer || form(op).is_some_and(|f| f.0 != MAX && f.0 != MIN)
}
/// May read the flags, or run a program that does.
fn needs_flags(op: u32) -> bool {
    op >> 26 == 18 && match op >> 21 & 31 {
        2 | 6 => true,
        16.. => matches!(op & 63, 56 | 57),
        _ => false,
    }
}
pub(super) fn is_float(op: u32) -> bool {
    match op >> 26 {
        17 => op >> 21 & 31 == 20 || op >> 21 & 31 == 16 && !matches!(op & 63, 5..=7),
        18 => op >> 21 & 31 >= 16,
        _ => false,
    }
}

/// The instructions of a block (in order, its delay slot last) whose flags a later one overwrites.
pub(super) fn dead_flags(ops: &[(u32, u32)], likely: bool) -> HashSet<u32> {
    let (mut dead, mut live) = (HashSet::new(), true);
    for (i, &(pc, op)) in ops.iter().enumerate().rev() {
        if likely && i + 1 == ops.len() {
            continue;
        }
        if needs_flags(op) {
            live = true;
        } else if sets_flags(op) {
            if !live {
                dead.insert(pc);
            }
            live = false;
        }
    }
    dead
}

/// x6, x7: results that were zero / negative in ops whose other flags are dead (`Gen::sticky`).
const Z: u8 = 6;
const N: u8 = 7;

impl Gen<'_> {
    /// `op x, constant`; page 0 for the plain two-byte opcodes.
    fn k(&mut self, pre: u8, page: u8, op: u8, x: u8, c: usize) {
        if pre != 0 {
            self.a.u8(pre);
        }
        self.a.u8(0x0f);
        if page != 0 {
            self.a.u8(page);
        }
        self.a.u8(op);
        self.a.u8(0x05 | x << 3);
        let mut l = std::mem::take(&mut self.pool[c]);
        self.a.dist(&mut l);
        self.pool[c] = l;
    }
    fn csr(&mut self, own: bool) {
        // ldmxcsr [rip + ..]: the pool entry holds both values
        let mut l = std::mem::take(&mut self.pool[if own { K::Csr as usize } else { POOL_LEN }]);
        self.a.b.extend_from_slice(&[0x0f, 0xae, 0x15]);
        self.a.dist(&mut l);
        self.pool[if own { K::Csr as usize } else { POOL_LEN }] = l;
    }
    /// The PS2's rounding, in functions that use it.
    pub(super) fn chop_on(&mut self) {
        if self.chop {
            self.csr(true);
        }
    }
    pub(super) fn chop_off(&mut self) {
        if self.chop {
            self.csr(false);
        }
    }
    /// The constants and the shared addition.
    pub(super) fn start(&mut self) {
        while self.a.at() & 15 != 0 {
            self.a.u8(0xcc);
        }
        self.pool = vec![Label::default(); POOL_LEN + 1];
        for (i, v) in pool(csr_now()).into_iter().enumerate() {
            let mut l = Label::default();
            self.a.here(&mut l);
            self.pool[i] = l;
            for (j, w) in v.into_iter().enumerate() {
                if i == K::Csr as usize && j == 1 {
                    let mut l = Label::default();
                    self.a.here(&mut l);
                    self.pool[POOL_LEN] = l;
                }
                self.a.u32(w);
            }
        }
        // x0 + x1 in the EE's way, to x0: before the addition, the smaller one loses the bits more than one place below the larger one's last
        // (`fpu::guard`). Uses x2 to x5.
        let mut l = Label::default();
        self.a.here(&mut l);
        self.sum = l;
        self.mv(2, 0);
        self.k(0x66, 0, 0xdb, 2, K::Exp as usize);
        self.mv(3, 1);
        self.k(0x66, 0, 0xdb, 3, K::Exp as usize);
        // the larger to x0
        self.mv(4, 3);
        self.a.sse_r(0x66, 0x66, 4, 2);
        self.mv(5, 0);
        self.a.sse_r(0x66, 0xef, 5, 1);
        self.a.sse_r(0x66, 0xdb, 5, 4);
        self.a.sse_r(0x66, 0xef, 0, 5);
        self.a.sse_r(0x66, 0xef, 1, 5);
        // x2: the distance d; x5: ones << d >> 1 where d <= 24, else the sign only
        self.a.sse_r(0x66, 0xfa, 2, 3);
        self.a.sse4_r(0x38, 0x1e, 2, 2);
        self.shift(0x72, 2, 2, 23);
        self.a.sse_r(0x66, 0x76, 5, 5);
        self.a.b.extend_from_slice(&[0xc4, 0xe2, (!5u8 & 15) << 3 | 1, 0x47, 0xc0 | 5 << 3 | 2]); // vpsllvd x5, x5, x2
        self.shift(0x72, 4, 5, 1);
        self.k(0x66, 0, 0x66, 2, K::N24 as usize);
        self.a.sse_r(0x66, 0xdf, 2, 5);
        self.k(0x66, 0, 0xeb, 2, K::Sign as usize);
        self.a.sse_r(0x66, 0xdb, 1, 2);
        self.clamp(0);
        self.clamp(1);
        self.a.sse_r(0xf3, 0x58, 0, 1);
        self.a.u8(0xc3);
    }
    fn add_call(&mut self) {
        let mut l = std::mem::take(&mut self.sum);
        self.a.call(&mut l);
        self.sum = l;
    }

    fn mv(&mut self, d: u8, s: u8) {
        self.a.sse_r(0, 0x28, d, s);
    }
    /// Shift each part by an immediate: ext 2 right, 4 right with sign, 6 left; op 71 halfwords, 72 words.
    fn shift(&mut self, op: u8, ext: u8, x: u8, n: u8) {
        self.a.b.extend_from_slice(&[0x66, 0x0f, op, 0xc0 | ext << 3 | x, n]);
    }
    /// Infinities and NaNs read as the largest float, its sign kept.
    fn clamp(&mut self, x: u8) {
        self.k(0x66, 0x38, 0x39, x, K::Pos as usize);
        self.k(0x66, 0x38, 0x3b, x, K::Neg as usize);
    }
    fn lds(&mut self, x: u8, d: i32) {
        self.a.sse_m(0xf3, 0x10, x, BP, d);
    }
    fn sts(&mut self, x: u8, d: i32) {
        self.a.sse_m(0xf3, 0x11, x, BP, d);
    }
    fn ldq(&mut self, x: u8, d: i32) {
        self.a.sse_m(0, 0x10, x, BP, d);
    }
    fn stq(&mut self, x: u8, d: i32) {
        self.a.sse_m(0, 0x11, x, BP, d);
    }

    /// x1 = x1 / x2 (raw operands), by the current rounding; by zero: the largest float.
    fn divide(&mut self) {
        self.mv(4, 1);
        self.a.sse_r(0x66, 0xef, 4, 2);
        self.k(0x66, 0, 0xdb, 4, K::Sign as usize);
        self.k(0x66, 0, 0xeb, 4, K::Pos as usize);
        self.mv(0, 2);
        self.k(0x66, 0, 0xdb, 0, K::Exp as usize);
        self.a.sse_r(0x66, 0xef, 3, 3);
        self.a.sse_r(0x66, 0x76, 0, 3);
        self.clamp(1);
        self.clamp(2);
        self.a.sse_r(0xf3, 0x5e, 1, 2);
        self.clamp(1);
        self.a.sse4_r(0x38, 0x14, 1, 4);
    }
    /// x = the root of |x| (raw operand).
    fn root(&mut self, x: u8) {
        self.k(0x66, 0, 0xdb, x, K::Mag as usize);
        self.clamp(x);
        self.a.sse_r(0xf3, 0x51, x, x);
    }

    /// COP1's arithmetic in place. False: not one of them.
    pub(super) fn fpu(&mut self, op: u32) -> bool {
        let (rs, rt, fs, fd, f) = (op >> 21 & 31, (op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as usize, op & 63);
        if !self.chop {
            return false;
        }
        if (rs, f) == (20, 32) {
            self.a.sse_r(0, 0x57, 0, 0);
            self.a.sse_m(0xf3, 0x2a, 0, BP, fr(fs));
            self.sts(0, fr(fd));
            return true;
        }
        if rs != 16 {
            return false;
        }
        let acc = at!(facc);
        match f {
            0 | 1 | 24 | 25 => {
                self.lds(0, fr(fs));
                self.lds(1, fr(rt));
                if f & 1 != 0 {
                    self.k(0x66, 0, 0xef, 1, K::Sign as usize);
                }
                self.add_call();
                self.sts(0, if f >= 24 { acc } else { fr(fd) });
            }
            2 | 26 | 28..=31 => {
                self.lds(1, fr(fs));
                self.lds(0, fr(rt));
                self.clamp(0);
                self.clamp(1);
                self.a.sse_r(0xf3, 0x59, 1, 0);
                if f >= 28 {
                    self.lds(0, acc);
                    if f & 1 != 0 {
                        self.k(0x66, 0, 0xef, 1, K::Sign as usize);
                    }
                    self.add_call();
                    self.sts(0, if f >= 30 { acc } else { fr(fd) });
                } else {
                    self.sts(1, if f == 26 { acc } else { fr(fd) });
                }
            }
            3 | 4 | 22 => {
                // rounding of its own
                self.a.b.extend_from_slice(&[0x0f, 0xae]);
                self.a.mem(2, BP, at!(div_csr));
                if f == 4 {
                    self.lds(1, fr(rt));
                    self.root(1);
                    self.clamp(1);
                } else {
                    self.lds(1, fr(fs));
                    self.lds(2, fr(rt));
                    if f == 22 {
                        self.root(2);
                        self.clamp(2);
                    }
                    self.divide();
                }
                self.csr(true);
                self.sts(1, fr(fd));
            }
            36 => {
                self.lds(0, fr(fs));
                self.a.ld32(CX, BP, fr(fs));
                self.a.sse_r(0xf3, 0x2c, AX, 0); // cvttss2si eax, x0
                // out of range: 80000000; a positive one is 7fffffff
                self.a.b.extend_from_slice(&[0xf7, 0xd1]); // not ecx
                self.a.sh(false, 7, CX, 31);
                self.a.rr(false, 0x31, DX, DX);
                self.a.ri(false, 7, AX, 1);
                self.a.cmov32(0, DX, CX); // overflow: eax was 80000000
                self.a.rr(false, 0x31, AX, DX);
                self.a.st32(AX, BP, fr(fd));
            }
            40 | 41 | 50 | 52 | 54 => {
                self.lds(0, fr(fs));
                self.lds(1, fr(rt));
                self.clamp(0);
                self.clamp(1);
                match f {
                    40 | 41 => {
                        self.a.ld32(AX, BP, fr(fs));
                        self.a.ld32(CX, BP, fr(rt));
                        let (x, y) = if f == 40 { (0, 1) } else { (1, 0) };
                        self.a.sse_r(0, 0x2f, x, y);
                        self.a.cmov32(6, AX, CX); // not above
                        self.a.st32(AX, BP, fr(fd));
                    }
                    _ => {
                        self.a.sse_r(0, 0x2f, 1, 0);
                        self.a.setcc_ax(match f { 50 => E, 52 => A, _ => AE });
                        self.a.sh(false, 4, AX, 23);
                        self.a.ld32(CX, BP, at!(fcr31));
                        self.a.ri(false, 4, CX, !(1 << 23));
                        self.a.rr(false, 0x09, CX, AX);
                        self.a.st32(CX, BP, at!(fcr31));
                    }
                }
            }
            _ => return false,
        }
        true
    }

    /// The low bits of the status for the results collected in x6 and x7. Uses `CX` and `DX`.
    pub(super) fn sticky_out(&mut self) {
        for (r, x, n) in [(CX, Z, 2), (DX, N, 3)] {
            self.a.sse_r(0, 0x50, r, x);
            self.a.ri(false, 0, r, 15);
            self.a.ri(false, 4, r, 16);
            self.a.sh(false, 4, r, n);
        }
        self.a.rr(false, 0x09, CX, DX);
        self.a.rm(false, 0x09, CX, BP, at!(vi) + 64);
    }
    pub(super) fn sticky_clear(&mut self) {
        self.a.sse_r(0, 0x57, Z, Z);
        self.a.sse_r(0, 0x57, N, N);
    }
    /// The flags of the result in x (kept).
    fn flags(&mut self, x: u8, dest: u32, dead: bool) {
        let mask = K::Lanes as usize + dest as usize;
        if dead {
            if !std::mem::replace(&mut self.sticky, true) {
                self.sticky_clear();
            }
            self.mv(0, x);
            self.shift(0x72, 6, 0, 1);
            self.a.sse_r(0x66, 0xef, 5, 5);
            self.a.sse_r(0x66, 0x76, 0, 5);
            if dest != 15 {
                self.k(0x66, 0, 0xdb, 0, mask);
            }
            self.a.sse_r(0x66, 0xeb, Z, 0);
            if dest == 15 {
                self.a.sse_r(0x66, 0xeb, N, x);
            } else {
                self.mv(0, x);
                self.k(0x66, 0, 0xdb, 0, mask);
                self.a.sse_r(0x66, 0xeb, N, 0);
            }
            return;
        }
        if std::mem::take(&mut self.sticky) {
            self.sticky_out();
        }
        self.a.sse_ri(0x66, 0x70, 0, x, 0x1b);
        self.a.sse_r(0, 0x50, CX, 0);
        self.shift(0x72, 6, 0, 1);
        self.a.sse_r(0x66, 0xef, 5, 5);
        self.a.sse_r(0x66, 0x76, 0, 5);
        self.a.sse_r(0, 0x50, AX, 0);
        if dest != 15 {
            self.a.ri(false, 4, AX, dest as i32);
            self.a.ri(false, 4, CX, dest as i32);
        }
        self.a.rr(false, 0x89, DX, CX);
        self.a.sh(false, 4, DX, 4);
        self.a.rr(false, 0x09, DX, AX);
        self.a.st32(DX, BP, at!(vi) + 68);
        self.a.ri(false, 0, AX, 15);
        self.a.ri(false, 4, AX, 16);
        self.a.sh(false, 5, AX, 4);
        self.a.ri(false, 0, CX, 15);
        self.a.ri(false, 4, CX, 16);
        self.a.sh(false, 5, CX, 3);
        self.a.rr(false, 0x09, AX, CX);
        self.a.rr(false, 0x89, CX, AX);
        self.a.sh(false, 4, CX, 6);
        self.a.rr(false, 0x09, AX, CX);
        self.a.ld32(DX, BP, at!(vi) + 64);
        self.a.ri(false, 4, DX, !15);
        self.a.rr(false, 0x09, DX, AX);
        self.a.st32(DX, BP, at!(vi) + 64);
    }
    /// The lanes `dest` of x (kept) to a vector register.
    fn vout(&mut self, x: u8, d: usize, dest: u32) {
        if d == 0 || dest == 0 {
            return;
        }
        let at = if d == ACC { at!(vacc) } else { vf(d) };
        if dest == 15 {
            self.stq(x, at);
        } else {
            self.ldq(5, at);
            self.a.sse4_r(0x3a, 0x0c, 5, x);
            self.a.u8(lanes(dest));
            self.stq(5, at);
        }
    }

    /// The VU's macro instructions in place. False: not one of them.
    pub(super) fn vu(&mut self, op: u32, pc: u32) -> bool {
        if !self.chop {
            return false;
        }
        let dest = op >> 21 & 15;
        let (ft, fs, fd) = ((op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as usize);
        let dead = self.dead.contains(&pc);
        if let Some((k, fs, t, d)) = form(op) {
            self.ldq(1, vf(fs));
            match t {
                T::All(r) => self.ldq(2, vf(r)),
                T::Lane(r, l) => self.lds(2, vf(r) + 4 * l as i32),
                T::Vi(r) => self.lds(2, at!(vi) + 4 * r as i32),
            }
            if !matches!(t, T::All(_)) {
                self.a.sse_ri(0, 0xc6, 2, 2, 0);
            }
            if k == MAX || k == MIN {
                self.mv(3, 1);
                self.mv(4, 2);
            }
            self.clamp(1);
            self.clamp(2);
            let x = match k {
                MAX | MIN => {
                    let (l, g) = if k == MAX { (2, 1) } else { (1, 2) };
                    self.mv(0, l);
                    self.a.sse_ri(0, 0xc2, 0, g, 1);
                    self.a.sse4_r(0x38, 0x14, 4, 3);
                    4
                }
                MADD | MSUB => {
                    self.a.sse_r(0, 0x59, 1, 2);
                    self.ldq(3, at!(vacc));
                    self.clamp(3);
                    self.a.sse_r(0, if k == MADD { 0x58 } else { 0x5c }, 3, 1);
                    3
                }
                _ => {
                    self.a.sse_r(0, match k { MUL => 0x59, SUB => 0x5c, _ => 0x58 }, 1, 2);
                    1
                }
            };
            self.vout(x, d, dest);
            if k != MAX && k != MIN {
                self.flags(x, dest, dead);
            }
            return true;
        }
        let f = op & 63;
        let x = if f >= 60 { op & 3 | op >> 4 & 0x7c } else { 1000 };
        match (f, x) {
            (46, _) | (_, 46) => {
                // the outer product
                self.ldq(1, vf(fs));
                self.a.sse_ri(0x66, 0x70, 1, 1, 0b11_00_10_01);
                self.ldq(2, vf(ft));
                self.a.sse_ri(0x66, 0x70, 2, 2, 0b11_01_00_10);
                self.clamp(1);
                self.clamp(2);
                self.a.sse_r(0, 0x59, 1, 2);
                let mut x = 1;
                if f == 46 {
                    self.ldq(3, at!(vacc));
                    self.clamp(3);
                    self.a.sse_r(0, 0x5c, 3, 1);
                    x = 3;
                }
                self.vout(x, if f == 46 { fd } else { ACC }, dest & 14);
                self.flags(x, dest & 14, dead);
            }
            (_, 16..=19) => {
                self.ldq(1, vf(fs));
                self.a.sse_r(0, 0x5b, 1, 1);
                if x > 16 {
                    self.k(0, 0, 0x59, 1, K::S4 as usize + x as usize - 17);
                }
                self.vout(1, ft, dest);
            }
            (_, 20..=23) => {
                self.ldq(1, vf(fs));
                self.clamp(1);
                if x > 20 {
                    self.k(0, 0, 0x59, 1, K::F4 as usize + x as usize - 21);
                }
                self.a.sse_r(0xf3, 0x5b, 2, 1);
                // out of range: 80000000; a positive one is 7fffffff
                self.mv(3, 2);
                self.k(0x66, 0, 0x76, 3, K::Sign as usize);
                self.shift(0x72, 4, 1, 31);
                self.a.sse_r(0x66, 0xdf, 1, 3);
                self.a.sse_r(0x66, 0xef, 2, 1);
                self.vout(2, ft, dest);
            }
            (_, 29 | 48 | 49) => {
                self.ldq(1, vf(fs));
                if x == 29 {
                    self.k(0x66, 0, 0xdb, 1, K::Mag as usize);
                } else if x == 49 {
                    self.a.sse_ri(0x66, 0x70, 1, 1, 0b00_11_10_01);
                }
                self.vout(1, ft, dest);
            }
            (_, 47 | 59) => {}
            (_, 56..=58) => {
                let (a, b) = (vf(fs) + 4 * (op >> 21 & 3) as i32, vf(ft) + 4 * (op >> 23 & 3) as i32);
                if x == 57 {
                    self.lds(1, b);
                    self.root(1);
                } else {
                    self.lds(1, a);
                    self.lds(2, b);
                    if x == 58 {
                        self.root(2);
                    }
                    self.divide();
                }
                self.sts(1, at!(vi) + 88);
            }
            _ => return false,
        }
        true
    }

    /// The 128-bit integer instructions that have a counterpart. False: not one of them.
    pub(super) fn mmi(&mut self, op: u32) -> bool {
        let (rs, rt, rd, sa) = ((op >> 21 & 31) as usize, (op >> 16 & 31) as usize, (op >> 11 & 31) as usize, op >> 6 & 31);
        let f = op & 63;
        // (page, opcode, the operands change places)
        let two = match (f, sa) {
            (8, 0) => (0, 0xfe, false),
            (8, 1) => (0, 0xfa, false),
            (8, 2) => (0, 0x66, false),
            (8, 3) => (0x38, 0x3d, false),
            (8, 4) => (0, 0xfd, false),
            (8, 5) => (0, 0xf9, false),
            (8, 6) => (0, 0x65, false),
            (8, 7) => (0, 0xee, false),
            (8, 8) => (0, 0xfc, false),
            (8, 9) => (0, 0xf8, false),
            (8, 10) => (0, 0x64, false),
            (8, 18) => (0, 0x62, true),
            (8, 20) => (0, 0xed, false),
            (8, 21) => (0, 0xe9, false),
            (8, 22) => (0, 0x61, true),
            (8, 24) => (0, 0xec, false),
            (8, 25) => (0, 0xe8, false),
            (8, 26) => (0, 0x60, true),
            (40, 2) => (0, 0x76, false),
            (40, 3) => (0x38, 0x39, false),
            (40, 6) => (0, 0x75, false),
            (40, 7) => (0, 0xea, false),
            (40, 10) => (0, 0x74, false),
            (40, 18) => (0, 0x6a, true),
            (40, 20) => (0, 0xdd, false),
            (40, 21) => (0, 0xd9, false),
            (40, 22) => (0, 0x69, true),
            (40, 24) => (0, 0xdc, false),
            (40, 25) => (0, 0xd8, false),
            (40, 26) => (0, 0x68, true),
            (9, 14) => (0, 0x6c, true),
            (9, 18) => (0, 0xdb, false),
            (9, 19) => (0, 0xef, false),
            (41, 14) => (0, 0x6d, false),
            (41, 18 | 19) => (0, 0xeb, false),
            _ => (0, 0, false),
        };
        let mut x = 0;
        if two.1 != 0 || (f, sa) == (8, 19) {
            if rd == 0 {
                return true;
            }
            self.ldq(0, gr(rs));
            self.ldq(1, gr(rt));
            let (d, s) = if two.2 || two.1 == 0 { (1, 0) } else { (0, 1) };
            x = d;
            match two.0 {
                _ if two.1 == 0 => self.a.sse_ri(0, 0xc6, d, s, 0x88),
                0 => self.a.sse_r(0x66, two.1, d, s),
                p => self.a.sse4_r(p, two.1, d, s),
            }
            if (f, sa) == (41, 19) {
                self.a.sse_r(0x66, 0x76, 1, 1);
                self.a.sse_r(0x66, 0xef, 0, 1);
            }
        } else {
            match (f, sa) {
                (16 | 18, _) => {
                    if rd != 0 {
                        self.a.ld64(AX, BP, 8 + if f == 16 { at!(hi) } else { at!(lo) });
                        self.put(rd, AX);
                    }
                    return true;
                }
                (17 | 19, _) => {
                    self.into(AX, rs);
                    self.a.st64(AX, BP, 8 + if f == 17 { at!(hi) } else { at!(lo) });
                    return true;
                }
                (41, 8 | 9) => {
                    self.ldq(0, gr(rs));
                    self.stq(0, if sa == 8 { at!(hi) } else { at!(lo) });
                    return true;
                }
                (9, 8 | 9 | 26 | 27 | 30 | 31) | (41, 26 | 27 | 30) | (52 | 54 | 55 | 60 | 62 | 63, _) if rd == 0 => return true,
                (9, 8 | 9) => self.ldq(0, if sa == 8 { at!(hi) } else { at!(lo) }),
                (9, 26 | 27) | (41, 26 | 27) => {
                    self.ldq(0, gr(rt));
                    let i = match (f, sa) { (9, 26) => 0xc6, (9, _) => 0x1b, (_, 26) => 0xd8, _ => 0 };
                    self.a.sse_ri(0xf2, 0x70, 0, 0, i);
                    self.a.sse_ri(0xf3, 0x70, 0, 0, i);
                }
                (9, 30 | 31) | (41, 30) => {
                    self.ldq(0, gr(rt));
                    self.a.sse_ri(0x66, 0x70, 0, 0, match (f, sa) { (9, 30) => 0xc6, (9, _) => 0xc9, _ => 0xd8 });
                }
                (52 | 54 | 55 | 60 | 62 | 63, _) => {
                    self.ldq(0, gr(rt));
                    let half = f < 60;
                    self.shift(if half { 0x71 } else { 0x72 }, match f & 3 { 0 => 6, 2 => 2, _ => 4 }, 0, if half { sa & 15 } else { sa } as u8);
                }
                _ => return false,
            }
        }
        self.stq(x, gr(rd));
        self.forget(rd);
        true
    }
}
