//! The compiler: the functions of a code image (the game's own MIPS code, from the player's disc) to x86-64. The same rules as
//! tools/recgen_iso.py, which writes Rust instead: blocks, instruction counts, interrupt checks and calls match the interpreter.
//! SPDX-License-Identifier: GPL-3.0-or-later
use crate::asm::*;
use crate::mem::{Code, epilogue, prologue};
use ee_core::cpu::Cpu;
use ee_core::rec::Fn;
use std::collections::{HashMap, HashSet};
use std::mem::offset_of;

/// rbp = the state + BIAS, so that the first 16 registers have short addresses.
const BIAS: i32 = 128;
const RAM: u32 = 32 << 20;
const TABLE_LO: u32 = 0x10_0000;

macro_rules! at {
    ($($f:tt)+) => { offset_of!(Cpu, $($f)+) as i32 - BIAS };
}
#[path = "vec.rs"]
mod vec;

fn gr(r: usize) -> i32 {
    at!(r) + 16 * r as i32
}
fn fr(r: usize) -> i32 {
    at!(f) + 4 * r as i32
}
fn vf(r: usize) -> i32 {
    at!(vf) + 16 * r as i32
}

/// Where a Vec keeps its pointer (not promised by Rust, so looked up once).
pub fn vec_ptr() -> i32 {
    let v: Vec<u64> = Vec::with_capacity(77);
    let w: [usize; 3] = unsafe { std::ptr::read(&v as *const _ as *const [usize; 3]) };
    8 * w.iter().position(|&x| x == v.as_ptr() as usize).unwrap() as i32
}

// ---- what built code calls ----
mod help {
    use ee_core::cpu::Cpu;
    use ee_core::fpu;
    pub extern "C-unwind" fn hand(c: &mut Cpu, entry: u32) -> u32 {
        c.hand(entry) as u32
    }
    pub extern "C-unwind" fn poll(c: &mut Cpu, n: u64, l: u32, last: u32, brl: u32) -> u32 {
        if c.poll(n) {
            0
        } else if c.pc != l || !c.slow(last, brl) {
            2
        } else {
            1
        }
    }
    pub extern "C-unwind" fn slow(c: &mut Cpu, last: u32, brl: u32) -> u32 {
        c.slow(last, brl) as u32
    }
    /// The place of plain memory at `a`, counted from the start of RAM; -1: not plain memory.
    pub extern "C-unwind" fn place(c: &mut Cpu, a: u32, n: u64) -> i64 {
        let ram = c.mem.ram.as_ptr() as i64;
        c.mem.fbuf(a, n as usize).map_or(-1, |b| b.as_ptr() as i64 - ram)
    }
    /// A hardware access as instruction number `n`; `rem` more follow in the block. 0: go on, 1: the block is done, 2: leave.
    pub extern "C-unwind" fn hw(c: &mut Cpu, op: u32, pc: u32, n: u64, rem: u32, ends: u64) -> u32 {
        c.hw(op, pc, n, pc.wrapping_add(4));
        if rem != 0 && !c.go(rem as u64) {
            return if c.slow(ends as u32, (ends >> 32) as u32) { 1 } else { 2 };
        }
        0
    }
    /// LWL and its family.
    pub extern "C-unwind" fn part(c: &mut Cpu, op: u32, pc: u32, n: u64, rem: u32, ends: u64) -> u32 {
        let a = (c.g((op >> 21 & 31) as usize) as u32).wrapping_add(op as u16 as i16 as i32 as u32);
        let w = if matches!(op >> 26, 26 | 27 | 44 | 45) { 8 } else { 4 };
        if c.mem.fast(a & !(w - 1), w as usize) {
            c.exec(op, pc);
            return 0;
        }
        hw(c, op, pc, n, rem, ends)
    }
    pub extern "C-unwind" fn call_dyn(c: &mut Cpu, t: u32, ret: u32) {
        c.call_dyn(t, ret)
    }
    pub extern "C-unwind" fn tail(c: &mut Cpu) {
        c.tail()
    }
    pub extern "C-unwind" fn jump(c: &mut Cpu) -> usize {
        ee_oracle::cpu::Cpu::full(c).tail_jump()
    }
    pub extern "C-unwind" fn vblank(c: &mut Cpu) -> u32 {
        if super::DEPTH_LOG.load(std::sync::atomic::Ordering::Relaxed) {
            super::depth(&c as *const _ as usize);
        }
        (!c.vsync_armed || c.vblank_hook()) as u32
    }
    pub extern "C-unwind" fn poll_head(c: &mut Cpu, pc: u32) {
        c.ff(1, pc);
    }
    pub extern "C-unwind" fn skin(c: &mut Cpu, pc: u32) -> u32 {
        c.ff(0, pc) as u32
    }
    pub extern "C-unwind" fn other(c: &mut Cpu, op: u32, pc: u32) {
        let (o, rs, rt, rd, sa) = (op >> 26, op >> 21 & 31, op >> 16 & 31, op >> 11 & 31, op >> 6 & 31);
        match o {
            28 => c.mmi(op, pc, rs as usize, rt as usize, rd as usize, sa),
            18 if rs >= 16 && op & 63 >= 60 => c.vu_special2(op, pc),
            18 if rs >= 16 => c.vu_special1(op, pc),
            18 => c.cop2(op, pc, rs as usize, rt as usize, rd as usize),
            _ => c.exec(op, pc),
        }
    }
    pub extern "C-unwind" fn add(a: u32, b: u32) -> u32 {
        fpu::add(a, b)
    }
    pub extern "C-unwind" fn sub(a: u32, b: u32) -> u32 {
        fpu::sub(a, b)
    }
    pub extern "C-unwind" fn mul(a: u32, b: u32) -> u32 {
        fpu::mul(a, b)
    }
    pub extern "C-unwind" fn madd(a: u32, b: u32, acc: u32) -> u32 {
        fpu::add(acc, fpu::mul(a, b))
    }
    pub extern "C-unwind" fn msub(a: u32, b: u32, acc: u32) -> u32 {
        fpu::sub(acc, fpu::mul(a, b))
    }
    pub extern "C-unwind" fn div(a: u32, b: u32, csr: u32) -> u32 {
        fpu::div(a, b, csr)
    }
    pub extern "C-unwind" fn sqrt(_: u32, b: u32, csr: u32) -> u32 {
        fpu::sqrt(b, csr)
    }
    pub extern "C-unwind" fn rsqrt(a: u32, b: u32, csr: u32) -> u32 {
        fpu::rsqrt(a, b, csr)
    }
    pub extern "C-unwind" fn cvt_w(a: u32) -> u32 {
        fpu::cvt_w(a)
    }
    pub extern "C-unwind" fn cvt_s(a: u32) -> u32 {
        fpu::cvt_s(a)
    }
    pub extern "C-unwind" fn max(a: u32, b: u32) -> u32 {
        fpu::max(a, b)
    }
    pub extern "C-unwind" fn min(a: u32, b: u32) -> u32 {
        fpu::min(a, b)
    }
    pub extern "C-unwind" fn eq(a: u32, b: u32) -> u32 {
        ((fpu::fz(a) == fpu::fz(b)) as u32) << 23
    }
    pub extern "C-unwind" fn lt(a: u32, b: u32) -> u32 {
        ((fpu::fz(a) < fpu::fz(b)) as u32) << 23
    }
    pub extern "C-unwind" fn le(a: u32, b: u32) -> u32 {
        ((fpu::fz(a) <= fpu::fz(b)) as u32) << 23
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(usize)]
enum H {
    Hand, Poll, Slow, Place, Hw, Part, CallDyn, Tail, Vblank, PollHead, Skin, Other,
    Add, Sub, Mul, Madd, Msub, Div, Sqrt, Rsqrt, CvtW, CvtS, Max, Min, Eq, Lt, Le, Jump,
}
fn helpers() -> [u64; 28] {
    macro_rules! p { ($($n:ident)*) => { [$(help::$n as *const () as u64),*] } }
    p!(hand poll slow place hw part call_dyn tail vblank poll_head skin other
       add sub mul madd msub div sqrt rsqrt cvt_w cvt_s max min eq lt le jump)
}

/// Tests: prints how far the stack has grown at the frame waits.
pub static DEPTH_LOG: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
fn depth(at: usize) {
    thread_local!(static D: std::cell::Cell<(usize, u32)> = const { std::cell::Cell::new((0, 0)) });
    let (mut top, n) = D.get();
    top = top.max(at);
    if n % 50 == 0 {
        eprintln!("frame wait {n}: stack {} KB", (top - at) / 1024);
    }
    D.set((top, n + 1));
}

// ---- the image ----

/// A code image: RAM as it is right after the code was loaded, and which functions to compile.
pub struct Image<'a> {
    pub ram: &'a [u8],
    /// (entry, end), sorted.
    pub fns: Vec<(u32, u32)>,
    /// Addresses the interpreter must see (stubs, the pad read).
    pub stops: HashSet<u32>,
    pub vblank_wait: u32,
    pub code_hi: u32,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Branch,
    Interp,
    Mem,
    Plain,
}

pub fn kind(op: u32) -> Kind {
    let (o, rs, rt, f) = (op >> 26, op >> 21 & 31, op >> 16 & 31, op & 63);
    match o {
        0 => match f {
            8 | 9 => Kind::Branch,
            12 | 13 => Kind::Interp,
            _ => Kind::Plain,
        },
        1 => match rt {
            0..=3 | 16..=19 => Kind::Branch,
            8..=12 | 14 | 24 | 25 => Kind::Plain,
            _ => Kind::Interp,
        },
        2..=7 | 20..=23 => Kind::Branch,
        17 if rs == 8 => Kind::Branch,
        17 => Kind::Plain,
        18 if rs == 8 => Kind::Branch,
        18 if matches!(rs, 1 | 2 | 5 | 6) || rs >= 16 => Kind::Plain,
        8..=15 | 24 | 25 | 28 | 47 | 51 => Kind::Plain,
        26 | 27 | 30..=46 | 49 | 54 | 55 | 57 | 62 | 63 => Kind::Mem,
        _ => Kind::Interp,
    }
}

fn imm(op: u32) -> i32 {
    op as u16 as i16 as i32
}
pub fn target(op: u32, pc: u32) -> Option<u32> {
    match op >> 26 {
        2 | 3 => Some((pc + 4) & 0xf000_0000 | (op & 0x3ff_ffff) << 2),
        0 => None,
        _ => Some((pc + 4).wrapping_add((imm(op) << 2) as u32)),
    }
}
fn links(op: u32) -> bool {
    match op >> 26 {
        3 => true,
        0 => op & 63 == 9,
        1 => op >> 16 & 31 >= 16,
        _ => false,
    }
}

impl Image<'_> {
    pub fn word(&self, a: u32) -> u32 {
        self.ram.get(a as usize..a as usize + 4).map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap()))
    }

    /// Every address of code found in the image as data or built by an instruction pair: a possible jump target.
    fn pointers(&self) -> HashSet<u32> {
        let ok = |w: u32| (TABLE_LO..self.code_hi).contains(&w) && w & 3 == 0;
        let mut p: HashSet<u32> = self.ram.chunks_exact(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).filter(|&w| ok(w)).collect();
        for &(lo, hi) in &self.fns {
            for a in (lo..hi).step_by(4) {
                let w = self.word(a);
                if w >> 26 != 15 {
                    continue;
                }
                for b in (a + 4..(a + 36).min(hi)).step_by(4) {
                    let q = self.word(b);
                    if matches!(q >> 26, 9 | 13) && q >> 21 & 31 == w >> 16 & 31 {
                        let v = if q >> 26 == 9 { (w << 16).wrapping_add(imm(q) as u32) } else { w << 16 | q & 0xffff };
                        if lo < v && v < hi && v & 3 == 0 {
                            p.insert(v);
                        }
                        break;
                    }
                }
            }
        }
        p
    }

    fn labels(&self, lo: u32, hi: u32, ptrs: &HashSet<u32>) -> Vec<u32> {
        let mut l = vec![lo];
        if (lo..hi).contains(&self.vblank_wait) {
            l.push(self.vblank_wait);
        }
        for pc in (lo..hi).step_by(4) {
            let op = self.word(pc);
            match kind(op) {
                Kind::Branch => {
                    l.extend(target(op, pc));
                    l.push(pc + 8);
                }
                Kind::Interp => l.push(pc + 4),
                _ => {}
            }
            if ptrs.contains(&pc) {
                l.push(pc);
            }
        }
        l.retain(|a| (lo..hi).contains(a) && !self.stops.contains(a));
        l.sort_unstable();
        l.dedup();
        l
    }

    /// The vblank-start poll of sceGsSyncV (recgen_iso.py `poll_head`).
    fn poll_head(&self, a: u32) -> bool {
        let w = self.word(a);
        let (rs, rt) = (w >> 21 & 31, w >> 16 & 31);
        w >> 26 == 0x23 && rt != 0 && rs != rt && self.word(a + 4) == 0x3000_0004 | rt << 21 | rt << 16
            && self.word(a + 8) | self.word(a + 12) | self.word(a + 16) | self.word(a + 24) == 0
            && self.word(a + 20) == 0x1000_fffa | rt << 21
    }
    fn skin_head(&self, a: u32) -> bool {
        self.word(a) == 0x784b_0000 && self.hash(a, a + 4 * 166) == 0xe0a6_afc1_c2f6_f8db
    }
    pub fn hash(&self, lo: u32, hi: u32) -> u64 {
        (lo..hi).step_by(4).fold(0xcbf2_9ce4_8422_2325, |h, a| (h ^ self.word(a) as u64).wrapping_mul(0x100_0000_01b3))
    }
}

// ---- code writing ----

const POOL: [u8; 6] = [SI, DI, R8, R9, R10, R11];

/// Which guest registers (low 64 bits) host registers hold. Memory always has the value too.
#[derive(Clone, Default)]
struct Held {
    g: [u8; 6],
    age: [u32; 6],
    n: u32,
}
impl Held {
    fn find(&mut self, r: usize) -> Option<u8> {
        let i = self.g.iter().position(|&x| x as usize == r)?;
        self.n += 1;
        self.age[i] = self.n;
        Some(POOL[i])
    }
    fn take(&mut self, r: usize) -> u8 {
        let i = self.g.iter().position(|&x| x as usize == r).unwrap_or_else(|| {
            (0..6).min_by_key(|&i| if self.g[i] == 0 { 0 } else { self.age[i] }).unwrap()
        });
        self.n += 1;
        (self.g[i], self.age[i]) = (r as u8, self.n);
        POOL[i]
    }
    fn drop_all(&mut self) {
        self.g = [0; 6];
    }
}

/// Code away from the straight path, written after the function.
enum Cold {
    Poll { from: Label, body: Label, n: u32, l: u32, last: u32, brl: u32, after: usize },
    Mem { sticky: bool, from: Label, back: Label, done: Label, before: Held, held: Held, op: u32, pc: u32, k: u32, rem: u32, n: u32, last: u32, brl: u32, after: usize },
    /// A block's end after the interpreter ran it.
    After { id: usize, how: After },
    Leave { from: Label, t: u32 },
}
#[derive(Clone)]
enum After {
    Go,
    Ret,
    CallTo { call: usize },
    CallIf { t: u32, call: usize },
    CallAny { ret: u32 },
}

struct Block {
    n: u32,
    k: u32,
    last: u32,
    brl: u32,
    pc: u32,
}

struct Gen<'a> {
    a: Asm,
    im: &'a Image<'a>,
    held: Held,
    thunks: Vec<Label>,
    /// function entry -> label, functions of this set only
    entries: HashMap<u32, Label>,
    /// guest address -> function entry
    owner: HashMap<u32, u32>,
    blocks: HashMap<u32, Label>,
    more: Vec<Label>,
    cold: Vec<Cold>,
    disp: Label,
    ret: Label,
    ram_at: i32,
    spr_at: i32,
    vec: i32,
    /// tests: every block returns at its end
    single: bool,
    /// Constants for the vector instructions, and the EE's addition (vec.rs).
    pool: Vec<Label>,
    sum: Label,
    /// The function at hand runs with the PS2's rounding.
    chop: bool,
    /// Instructions of the block at hand whose flags are overwritten before anything reads them.
    dead: HashSet<u32>,
    /// x6 and x7 hold what those instructions leave in the status.
    sticky: bool,
}

impl Gen<'_> {
    fn new_label(&mut self) -> usize {
        self.more.push(Label::default());
        self.more.len() - 1
    }
    fn state(&mut self) {
        self.quiet();
        self.a.lea64(DI, BP, -BIAS);
    }
    /// Other code runs with the usual rounding, and may use every vector register. Before the arguments are set: `quiet`.
    fn call(&mut self, h: H) {
        debug_assert!(!self.sticky);
        self.chop_off();
        let mut l = std::mem::take(&mut self.thunks[h as usize]);
        self.a.call(&mut l);
        self.thunks[h as usize] = l;
        self.chop_on();
    }
    /// Before a call: what x6 and x7 collected goes to the state. Uses `CX` and `DX`.
    fn quiet(&mut self) {
        if std::mem::take(&mut self.sticky) {
            self.sticky_out();
        }
    }
    /// Guest register to a host register (kept).
    fn get(&mut self, r: usize) -> u8 {
        if let Some(h) = self.held.find(r) {
            return h;
        }
        let h = self.held.take(r);
        self.a.ld64(h, BP, gr(r));
        h
    }
    /// Guest register into a given scratch register.
    fn into(&mut self, s: u8, r: usize) {
        if r == 0 {
            self.a.rr(false, 0x31, s, s);
        } else {
            let h = self.get(r);
            self.a.rr(true, 0x89, s, h);
        }
    }
    fn into32(&mut self, s: u8, r: usize) {
        if r == 0 {
            self.a.rr(false, 0x31, s, s);
        } else {
            let h = self.get(r);
            self.a.rr(false, 0x89, s, h);
        }
    }
    /// The result in `s` to guest register `r` (never 0).
    fn put(&mut self, r: usize, s: u8) {
        self.a.st64(s, BP, gr(r));
        let h = self.held.take(r);
        self.a.rr(true, 0x89, h, s);
    }
    fn reload(&mut self, h: &Held) {
        for i in 0..6 {
            if h.g[i] != 0 {
                self.a.ld64(POOL[i], BP, gr(h.g[i] as usize));
            }
        }
    }
    fn set_pc(&mut self, pc: u32) {
        self.a.st32_i(BP, at!(pc), pc);
        self.a.st32_i(BP, at!(npc), pc.wrapping_add(4));
    }
    fn count(&mut self, n: u32) {
        self.a.ri(true, 0, R14, n as i32);
        self.a.st64(R14, BP, at!(icount));
    }
    fn reload_count(&mut self) {
        self.a.ld64(R14, BP, at!(icount));
    }
    fn to(&mut self, cc: Option<u8>, id: usize) {
        let mut l = std::mem::take(&mut self.more[id]);
        match cc {
            Some(c) => self.a.jcc(c, &mut l),
            None => self.a.jmp(&mut l),
        }
        self.more[id] = l;
    }
    fn to_ret(&mut self, cc: Option<u8>) {
        let mut l = std::mem::take(&mut self.ret);
        match cc {
            Some(c) => self.a.jcc(c, &mut l),
            None => self.a.jmp(&mut l),
        }
        self.ret = l;
    }
    fn to_disp(&mut self, cc: Option<u8>) {
        let mut l = std::mem::take(&mut self.disp);
        match cc {
            Some(c) => self.a.jcc(c, &mut l),
            None => self.a.jmp(&mut l),
        }
        self.disp = l;
    }
    /// To guest address `t` (the count is stored, the PC is not).
    fn go(&mut self, cc: Option<u8>, t: u32) {
        if !self.single && let Some(l) = self.blocks.get_mut(&t) {
            match cc {
                Some(c) => self.a.jcc(c, l),
                None => self.a.jmp(l),
            }
            return;
        }
        let mut from = Label::default();
        match cc {
            Some(c) => self.a.jcc(c, &mut from),
            None => self.a.jmp(&mut from),
        }
        self.cold.push(Cold::Leave { from, t });
    }

    // ---- instructions ----

    /// `rd = rs op rt` on 64 bits.
    fn op64(&mut self, code: u8, d: usize, s: usize, t: usize) {
        self.into(AX, s);
        if t != 0 {
            let h = self.get(t);
            self.a.rr(true, code, AX, h);
        } else if code == 0x21 {
            self.a.rr(false, 0x31, AX, AX);
        }
        self.put(d, AX);
    }
    fn op32(&mut self, code: u8, d: usize, s: usize, t: usize) {
        self.into32(AX, s);
        if t != 0 {
            let h = self.get(t);
            self.a.rr(false, code, AX, h);
        }
        self.a.sx(AX, AX);
        self.put(d, AX);
    }

    fn special(&mut self, op: u32) -> bool {
        let (rs, rt, rd, sa, f) = ((op >> 21 & 31) as usize, (op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as u8, op & 63);
        let named = matches!(f, 0 | 2 | 3 | 4 | 6 | 7 | 10 | 11 | 16 | 18 | 20 | 22 | 23 | 32..=39 | 42..=47 | 56 | 58..=60 | 62 | 63);
        if f == 15 || named && rd == 0 {
            return true;
        }
        match f {
            0 | 2 | 3 => {
                self.into32(AX, rt);
                self.a.sh(false, [4, 0, 5, 7][f as usize], AX, sa);
                self.a.sx(AX, AX);
                self.put(rd, AX);
            }
            4 | 6 | 7 => {
                self.into32(AX, rt);
                self.into32(CX, rs);
                self.a.sh_cl(false, [4, 0, 5, 7][f as usize - 4], AX);
                self.a.sx(AX, AX);
                self.put(rd, AX);
            }
            20 | 22 | 23 => {
                self.into(AX, rt);
                self.into32(CX, rs);
                self.a.sh_cl(true, [4, 0, 5, 7][f as usize - 20], AX);
                self.put(rd, AX);
            }
            56 | 58 | 59 | 60 | 62 | 63 => {
                self.into(AX, rt);
                self.a.sh(true, [4, 0, 5, 7][f as usize & 3], AX, sa + if f >= 60 { 32 } else { 0 });
                self.put(rd, AX);
            }
            10 | 11 => {
                if rt == 0 {
                    if f == 10 {
                        self.into(AX, rs);
                        self.put(rd, AX);
                    }
                    return true;
                }
                self.into(AX, rd);
                self.into(CX, rs);
                let t = self.get(rt);
                self.a.rr(true, 0x85, t, t);
                // cmov rax, rcx
                self.a.b.extend_from_slice(&[0x48, 0x0f, 0x40 | if f == 10 { E } else { NE }, 0xc1]);
                self.put(rd, AX);
            }
            16 | 18 => {
                self.a.ld64(AX, BP, if f == 16 { at!(hi) } else { at!(lo) });
                self.put(rd, AX);
            }
            32 | 33 => self.op32(0x01, rd, rs, rt),
            34 | 35 => self.op32(0x29, rd, rs, rt),
            36 => self.op64(0x21, rd, rs, rt),
            37 => self.op64(0x09, rd, rs, rt),
            38 => self.op64(0x31, rd, rs, rt),
            39 => {
                self.into(AX, rs);
                if rt != 0 {
                    let h = self.get(rt);
                    self.a.rr(true, 0x09, AX, h);
                }
                self.a.not(AX);
                self.put(rd, AX);
            }
            42 | 43 => {
                self.into(AX, rs);
                if rt != 0 {
                    let h = self.get(rt);
                    self.a.rr(true, 0x39, AX, h);
                } else {
                    self.a.ri(true, 7, AX, 0);
                }
                self.a.setcc_ax(if f == 42 { L } else { B });
                self.put(rd, AX);
            }
            44 | 45 => self.op64(0x01, rd, rs, rt),
            46 | 47 => self.op64(0x29, rd, rs, rt),
            24 | 25 => {
                self.into32(AX, rs);
                self.into32(CX, rt);
                if f == 24 {
                    self.a.sx(AX, AX);
                    self.a.sx(CX, CX);
                }
                self.a.imul(AX, CX);
                self.a.rr(true, 0x89, CX, AX);
                self.a.sh(true, 7, CX, 32);
                self.a.sx(AX, AX);
                self.a.st64(AX, BP, at!(lo));
                self.a.st64(CX, BP, at!(hi));
                if rd != 0 {
                    self.put(rd, AX);
                }
            }
            _ => return false,
        }
        true
    }

    /// A result of a float helper called with f[x], f[y] (and a third value from the state).
    fn float(&mut self, h: H, x: usize, y: usize, third: Option<i32>, out: i32) {
        self.quiet();
        self.held.drop_all();
        self.a.ld32(DI, BP, fr(x));
        self.a.ld32(SI, BP, fr(y));
        if let Some(o) = third {
            self.a.ld32(DX, BP, o);
        }
        self.call(h);
        self.a.st32(AX, BP, out);
    }

    fn cop1(&mut self, op: u32) -> bool {
        let (rs, rt, fs, fd, f) = (op >> 21 & 31, (op >> 16 & 31) as usize, (op >> 11 & 31) as usize, (op >> 6 & 31) as usize, op & 63);
        match (rs, f) {
            (0, _) => {
                if rt != 0 {
                    self.a.ldsx32(AX, BP, fr(fs));
                    self.put(rt, AX);
                }
            }
            (4, _) => {
                self.into32(AX, rt);
                self.a.st32(AX, BP, fr(fs));
            }
            (20, 32) => self.float(H::CvtS, fs, fs, None, fr(fd)),
            (16, _) => {
                let (acc, csr) = (at!(facc), at!(div_csr));
                match f {
                    0 => self.float(H::Add, fs, rt, None, fr(fd)),
                    1 => self.float(H::Sub, fs, rt, None, fr(fd)),
                    2 => self.float(H::Mul, fs, rt, None, fr(fd)),
                    3 => self.float(H::Div, fs, rt, Some(csr), fr(fd)),
                    4 => self.float(H::Sqrt, fs, rt, Some(csr), fr(fd)),
                    22 => self.float(H::Rsqrt, fs, rt, Some(csr), fr(fd)),
                    24 => self.float(H::Add, fs, rt, None, acc),
                    25 => self.float(H::Sub, fs, rt, None, acc),
                    26 => self.float(H::Mul, fs, rt, None, acc),
                    28 => self.float(H::Madd, fs, rt, Some(acc), fr(fd)),
                    29 => self.float(H::Msub, fs, rt, Some(acc), fr(fd)),
                    30 => self.float(H::Madd, fs, rt, Some(acc), acc),
                    31 => self.float(H::Msub, fs, rt, Some(acc), acc),
                    36 => self.float(H::CvtW, fs, fs, None, fr(fd)),
                    40 => self.float(H::Max, fs, rt, None, fr(fd)),
                    41 => self.float(H::Min, fs, rt, None, fr(fd)),
                    5..=7 => {
                        self.a.ld32(AX, BP, fr(fs));
                        match f {
                            5 => self.a.ri(false, 4, AX, 0x7fff_ffff),
                            7 => self.a.ri(false, 6, AX, i32::MIN),
                            _ => {}
                        }
                        self.a.st32(AX, BP, fr(fd));
                    }
                    48 | 50 | 52 | 54 => {
                        self.quiet();
                        self.held.drop_all();
                        if f == 48 {
                            self.a.mov_i(AX, 0);
                        } else {
                            self.a.ld32(DI, BP, fr(fs));
                            self.a.ld32(SI, BP, fr(rt));
                            self.call(match f { 50 => H::Eq, 52 => H::Lt, _ => H::Le });
                        }
                        self.a.ld32(CX, BP, at!(fcr31));
                        self.a.ri(false, 4, CX, !(1 << 23));
                        self.a.rr(false, 0x09, CX, AX);
                        self.a.st32(CX, BP, at!(fcr31));
                    }
                    _ => return false,
                }
            }
            _ => return false,
        }
        true
    }

    fn cop2(&mut self, op: u32) -> bool {
        let (rs, rt, rd) = (op >> 21 & 31, (op >> 16 & 31) as usize, (op >> 11 & 31) as usize);
        match rs {
            1 if rt == 0 => {}
            1 => {
                self.a.sse_m(0, 0x10, 0, BP, vf(rd));
                self.a.sse_m(0, 0x11, 0, BP, gr(rt));
                self.forget(rt);
            }
            5 if rd == 0 => {}
            5 => {
                self.a.sse_m(0, 0x10, 0, BP, gr(rt));
                self.a.sse_m(0, 0x11, 0, BP, vf(rd));
            }
            2 if rt == 0 => {}
            2 => {
                self.a.ldsx32(AX, BP, at!(vi) + 4 * rd as i32);
                if rd == 20 {
                    self.a.ri(false, 4, AX, 0x7f_ffff);
                }
                self.put(rt, AX);
            }
            _ => return false,
        }
        true
    }
    fn forget(&mut self, r: usize) {
        for g in &mut self.held.g {
            if *g as usize == r {
                *g = 0;
            }
        }
    }

    fn plain(&mut self, op: u32, pc: u32) {
        let (o, rs, rt) = (op >> 26, (op >> 21 & 31) as usize, (op >> 16 & 31) as usize);
        let i = imm(op);
        let done = match o {
            47 | 51 => true,
            0 => self.special(op),
            17 => self.fpu(op) || self.cop1(op),
            18 => self.vu(op, pc) || self.cop2(op),
            28 => self.mmi(op),
            8..=15 | 24 | 25 if rt == 0 => true,
            8 | 9 => {
                self.into32(AX, rs);
                self.a.ri(false, 0, AX, i);
                self.a.sx(AX, AX);
                self.put(rt, AX);
                true
            }
            24 | 25 => {
                self.into(AX, rs);
                self.a.ri(true, 0, AX, i);
                self.put(rt, AX);
                true
            }
            10 | 11 => {
                self.into(AX, rs);
                self.a.ri(true, 7, AX, i);
                self.a.setcc_ax(if o == 10 { L } else { B });
                self.put(rt, AX);
                true
            }
            12..=14 => {
                self.into(AX, rs);
                self.a.ri(o != 12, [4, 1, 6][o as usize - 12], AX, (op & 0xffff) as i32);
                self.put(rt, AX);
                true
            }
            15 => {
                self.a.mov_i(AX, (op << 16) as i32 as i64 as u64);
                self.put(rt, AX);
                true
            }
            _ => false,
        };
        if !done {
            self.held.drop_all();
            self.state();
            self.a.mov_i(SI, op as u64);
            self.a.mov_i(DX, pc as u64);
            self.call(H::Other);
        }
    }

    fn mem_args(&mut self, op: u32, pc: u32, k: u32, rem: u32, last: u32, brl: u32) {
        self.state();
        self.a.mov_i(SI, op as u64);
        self.a.mov_i(DX, pc as u64);
        self.a.lea64(CX, R14, k as i32);
        self.a.mov_i(R8, rem as u64);
        self.a.mov_i(R9, last as u64 | (brl as u64) << 32);
    }

    /// Instruction number `k` of the block; `rem` more follow.
    fn ins(&mut self, op: u32, pc: u32, k: u32, rem: u32, b: &Block, after: usize) {
        if kind(op) != Kind::Mem {
            return self.plain(op, pc);
        }
        let (o, rs, rt) = (op >> 26, (op >> 21 & 31) as usize, (op >> 16 & 31) as usize);
        let n = match o {
            32 | 36 | 40 => 1,
            33 | 37 | 41 => 2,
            35 | 39 | 43 | 49 | 57 => 4,
            55 | 63 => 8,
            30 | 31 | 54 | 62 => 16,
            _ => {
                self.held.drop_all();
                self.mem_args(op, pc, k, rem, b.last, b.brl);
                self.call(H::Part);
                self.a.ri(false, 7, AX, 1);
                self.to(Some(E), after);
                self.to_ret(Some(A));
                return;
            }
        };
        // a store's value first: getting it may need a host register
        let value = matches!(o, 40 | 41 | 43 | 63) && rt != 0;
        if rs == 0 {
            self.a.mov_i(AX, (imm(op) as u32 & if n == 16 { !15 } else { !0 }) as u64);
        } else {
            self.into32(AX, rs);
            self.a.ri(false, 0, AX, imm(op));
            if n == 16 {
                self.a.ri(false, 4, AX, !15);
            }
        }
        if value {
            self.get(rt);
        }
        let mut from = Label::default();
        self.a.ri(false, 7, AX, (RAM - n) as i32);
        self.a.jcc(A, &mut from);
        let mut back = Label::default();
        self.a.here(&mut back);
        let before = self.held.clone();
        match o {
            32 => self.a.rx(true, true, 0xbe, AX, R12, AX),
            33 => self.a.rx(true, true, 0xbf, AX, R12, AX),
            35 => self.a.rx(true, false, 0x63, AX, R12, AX),
            36 => self.a.rx(false, true, 0xb6, AX, R12, AX),
            37 => self.a.rx(false, true, 0xb7, AX, R12, AX),
            39 | 49 => self.a.rx(false, false, 0x8b, AX, R12, AX),
            55 => self.a.rx(true, false, 0x8b, AX, R12, AX),
            30 | 54 => self.a.sse_x(0, 0x10, 0, R12, AX),
            31 | 62 => {
                self.a.sse_m(0, 0x10, 0, BP, if o == 31 { gr(rt) } else { vf(rt) });
                self.a.sse_x(0, 0x11, 0, R12, AX);
            }
            57 => {
                self.a.ld32(CX, BP, fr(rt));
                self.a.rx(false, false, 0x89, CX, R12, AX);
            }
            _ => {
                let v = if rt == 0 {
                    self.a.rr(false, 0x31, CX, CX);
                    CX
                } else {
                    self.held.find(rt).unwrap()
                };
                match n {
                    1 => self.a.st8x(v, R12, AX),
                    2 => self.a.st16x(v, R12, AX),
                    4 => self.a.rx(false, false, 0x89, v, R12, AX),
                    _ => self.a.rx(true, false, 0x89, v, R12, AX),
                }
            }
        }
        match o {
            32 | 33 | 35 | 36 | 37 | 39 | 55 if rt != 0 => self.put(rt, AX),
            49 => self.a.st32(AX, BP, fr(rt)),
            30 if rt != 0 => {
                self.a.sse_m(0, 0x11, 0, BP, gr(rt));
                self.forget(rt);
            }
            54 => self.a.sse_m(0, 0x11, 0, BP, vf(rt)),
            _ => {}
        }
        let mut done = Label::default();
        self.a.here(&mut done);
        self.cold.push(Cold::Mem { sticky: self.sticky, from, back, done, before, held: self.held.clone(), op, pc, k, rem, n, last: b.last, brl: b.brl, after });
    }

    /// Sets the flags for a branch; the condition code that takes it (None: never taken / always, see the bool).
    fn cond(&mut self, op: u32) -> Result<u8, bool> {
        let (o, rs, rt) = (op >> 26, (op >> 21 & 31) as usize, (op >> 16 & 31) as usize);
        match o {
            4 | 20 | 5 | 21 => {
                let eq = o & 1 == 0;
                if rs == rt {
                    return Err(eq);
                }
                let (x, y) = if rs == 0 { (rt, 0) } else { (rs, rt) };
                let h = self.get(x);
                if y == 0 {
                    self.a.rr(true, 0x85, h, h);
                } else {
                    let g = self.get(y);
                    self.a.rr(true, 0x39, h, g);
                }
                Ok(if eq { E } else { NE })
            }
            17 => {
                self.a.ld32(AX, BP, at!(fcr31));
                self.a.ri(false, 4, AX, 1 << 23);
                Ok(if rt & 1 == 0 { E } else { NE })
            }
            18 => Err(rt & 1 == 0),
            _ => {
                let cc = match o {
                    1 if rt & 1 == 0 => S,
                    1 => NS,
                    6 | 22 => LE,
                    _ => G,
                };
                if rs == 0 {
                    return Err(cc == NS || cc == LE);
                }
                let h = self.get(rs);
                self.a.rr(true, 0x85, h, h);
                Ok(cc)
            }
        }
    }

    /// Whether the delay slot `d` can run before the branch `op` reads its condition.
    fn slot_first(op: u32, d: u32) -> bool {
        if d == 0 {
            return true;
        }
        let (rs, rt) = (op >> 21 & 31, op >> 16 & 31);
        let (dt, dd) = (d >> 16 & 31, d >> 11 & 31);
        let w = match d >> 26 {
            0 if !matches!(d & 63, 24..=27) => dd,
            0 => return false,
            8..=15 | 24 | 25 | 30 | 32 | 33 | 35 | 36 | 37 | 39 | 55 => dt,
            31 | 40 | 41 | 43 | 49 | 54 | 57 | 62 | 63 => 0,
            _ => return false,
        };
        match op >> 26 {
            4 | 5 | 20 | 21 => w == 0 || w != rs && w != rt,
            17 => true,
            _ => w == 0 || w != rs,
        }
    }

    /// The call at a block's end: the state is at the target `t`; afterwards on to `ret`.
    fn guest_call(&mut self, t: u32, ret: u32) {
        self.state();
        if !self.single && let Some(e) = self.owner.get(&t).copied().filter(|e| self.entries.contains_key(e)) {
            self.chop_off();
            self.a.call(self.entries.get_mut(&e).unwrap());
            self.chop_on();
        } else {
            self.a.mov_i(SI, t as u64);
            self.a.mov_i(DX, ret as u64);
            self.call(H::CallDyn);
        }
        self.back_at(ret);
    }
    /// After a call: on at `ret` if that is where the PC is.
    fn back_at(&mut self, ret: u32) {
        self.reload_count();
        self.a.ld32(AX, BP, at!(pc));
        self.a.ri(false, 7, AX, ret as i32);
        self.to_disp(Some(NE));
        self.go(None, ret);
    }

    fn block(&mut self, l: u32, lo: u32, hi: u32, labels: &HashSet<u32>) {
        let im = self.im;
        let mut start = self.blocks.remove(&l).unwrap();
        self.a.here(&mut start);
        self.blocks.insert(l, start);
        self.held.drop_all();
        if l == im.vblank_wait {
            self.set_pc(l);
            self.state();
            self.call(H::Vblank);
            self.a.rr(false, 0x85, AX, AX);
            self.to_ret(Some(E));
            self.reload_count();
        }
        if im.skin_head(l) {
            self.set_pc(l);
            self.state();
            self.a.mov_i(SI, l as u64);
            self.call(H::Skin);
            self.reload_count();
            self.a.rr(false, 0x85, AX, AX);
            self.to_disp(Some(NE));
        }
        if im.poll_head(l) {
            self.set_pc(l);
            self.state();
            self.a.mov_i(SI, l as u64);
            self.call(H::PollHead);
            self.reload_count();
        }
        // where the block ends
        #[derive(PartialEq)]
        enum End {
            Fall,
            Interp,
            Pair,
            Branch,
        }
        let mut p = l;
        let end = loop {
            if p >= hi || im.stops.contains(&p) || p != l && labels.contains(&p) {
                break End::Fall;
            }
            match kind(im.word(p)) {
                Kind::Interp => break End::Interp,
                Kind::Branch => {
                    let d = kind(im.word(p + 4));
                    break if matches!(d, Kind::Branch | Kind::Interp) || p + 4 >= hi || im.stops.contains(&(p + 4)) { End::Pair } else { End::Branch };
                }
                _ => p += 4,
            }
        };
        let k = (p - l) / 4;
        let op = im.word(p);
        let o = op >> 26;
        let likely = o != 0 && match o {
            1 | 17 | 18 => op >> 16 & 31 & 2 != 0,
            _ => (20..=23).contains(&o),
        };
        let b = match end {
            End::Fall => Block { n: k, k, last: p.wrapping_sub(4), brl: 0, pc: p },
            End::Interp => Block { n: k, k, last: p, brl: 0, pc: p },
            End::Pair => Block { n: k, k, last: p + 4, brl: if likely { p } else { 0 }, pc: p },
            End::Branch => Block { n: k + 2, k, last: p + 4, brl: if likely { p } else { 0 }, pc: p },
        };
        let after = self.new_label();
        let slot = (end == End::Branch).then(|| (p + 4, im.word(p + 4)));
        let ops: Vec<(u32, u32)> = (l..p).step_by(4).map(|a| (a, im.word(a))).chain(slot).collect();
        self.dead = vec::dead_flags(&ops, likely);
        self.sticky = false;
        if b.n != 0 {
            let (mut from, mut body) = (Label::default(), Label::default());
            self.a.lea64(AX, R14, b.n as i32);
            self.a.rm(true, 0x3b, AX, BP, at!(mem) + offset_of!(ee_core::mem::Mem, limit) as i32);
            self.a.jcc(A, &mut from);
            self.a.here(&mut body);
            self.cold.push(Cold::Poll { from, body, n: b.n, l, last: b.last, brl: b.brl, after });
        }
        for i in 0..k {
            let pc = l + 4 * i;
            self.ins(im.word(pc), pc, i + 1, b.n - i - 1, &b, after);
        }
        match end {
            End::Fall => {
                self.count(k);
                self.go(None, p);
                self.cold.push(Cold::After { id: after, how: After::Go });
            }
            End::Interp | End::Pair => {
                self.count(k);
                self.set_pc(p);
                self.state();
                self.a.mov_i(SI, b.last as u64);
                self.a.mov_i(DX, b.brl as u64);
                self.call(H::Slow);
                self.a.rr(false, 0x85, AX, AX);
                self.to_ret(Some(E));
                self.to(None, after);
                let how = if end == End::Pair && links(op) { After::CallAny { ret: p + 8 } } else { After::Go };
                self.cold.push(Cold::After { id: after, how });
            }
            End::Branch => {
                let how = self.branch(&b, after, likely);
                self.cold.push(Cold::After { id: after, how });
            }
        }
        let _ = lo;
    }

    fn branch(&mut self, b: &Block, after: usize, likely: bool) -> After {
        let (p, k) = (b.pc, b.k);
        let (op, d) = (self.im.word(p), self.im.word(p + 4));
        let next = p + 8;
        match op >> 26 {
            o @ (2 | 3) => {
                let t = target(op, p).unwrap();
                if o == 3 {
                    self.a.mov_i(AX, next as u64);
                    self.put(31, AX);
                }
                self.ins(d, p + 4, k + 2, 0, b, after);
                self.count(k + 2);
                if o == 2 {
                    self.go(None, t);
                    return After::Go;
                }
                self.set_pc(t);
                if self.single {
                    self.to_ret(None);
                    return After::Ret;
                }
                let call = self.new_label();
                self.here(call);
                self.guest_call(t, next);
                After::CallTo { call }
            }
            0 => {
                let (rs, rd) = ((op >> 21 & 31) as usize, (op >> 11 & 31) as usize);
                self.into32(BX, rs);
                let call = op & 63 == 9;
                if call && rd != 0 {
                    self.a.mov_i(AX, next as u64);
                    self.put(rd, AX);
                }
                self.ins(d, p + 4, k + 2, 0, b, after);
                self.count(k + 2);
                self.a.st32(BX, BP, at!(pc));
                self.a.ri(false, 0, BX, 4);
                self.a.st32(BX, BP, at!(npc));
                if self.single {
                    self.to_ret(None);
                    return After::Ret;
                }
                if call {
                    self.to(None, after);
                    After::CallAny { ret: next }
                } else if rs == 31 {
                    self.to_ret(None);
                    After::Ret
                } else {
                    self.to_disp(None);
                    After::Go
                }
            }
            o => {
                let t = target(op, p).unwrap();
                let link = o == 1 && op >> 16 & 31 >= 16;
                if likely {
                    let cc = self.cond(op);
                    if link {
                        self.a.mov_i(AX, next as u64); // no flags touched below: `mov` only
                        self.a.st64(AX, BP, gr(31));
                        self.forget(31);
                    }
                    let mut not = Label::default();
                    match cc {
                        Ok(c) => self.a.jcc(c ^ 1, &mut not),
                        Err(true) => {}
                        Err(false) => self.a.jmp(&mut not),
                    }
                    self.ins(d, p + 4, k + 2, 0, b, after);
                    self.count(k + 2);
                    let how = self.taken(t, next, link);
                    self.a.here(&mut not);
                    self.held.drop_all();
                    self.count(k + 1);
                    self.go(None, next);
                    return how;
                }
                if !link && Self::slot_first(op, d) {
                    self.ins(d, p + 4, k + 2, 0, b, after);
                    self.count(k + 2);
                    match self.cond(op) {
                        Ok(c) => {
                            self.go(Some(c), t);
                            self.go(None, next);
                        }
                        Err(always) => self.go(None, if always { t } else { next }),
                    }
                    return After::Go;
                }
                match self.cond(op) {
                    Ok(c) => {
                        self.a.setcc_ax(c);
                        self.a.rr(false, 0x89, BX, AX);
                    }
                    Err(v) => self.a.mov_i(BX, v as u64),
                }
                if link {
                    self.a.mov_i(AX, next as u64);
                    self.put(31, AX);
                }
                self.ins(d, p + 4, k + 2, 0, b, after);
                self.count(k + 2);
                self.a.rr(false, 0x85, BX, BX);
                if !link {
                    self.go(Some(NE), t);
                    self.go(None, next);
                    return After::Go;
                }
                let mut not = Label::default();
                self.a.jcc(E, &mut not);
                let how = self.taken(t, next, true);
                self.a.here(&mut not);
                self.go(None, next);
                how
            }
        }
    }
    fn taken(&mut self, t: u32, next: u32, link: bool) -> After {
        if !link || t == next {
            self.go(None, t);
            return After::Go;
        }
        self.set_pc(t);
        if self.single {
            self.to_ret(None);
            return After::Ret;
        }
        let call = self.new_label();
        self.here(call);
        self.guest_call(t, next);
        After::CallIf { t, call }
    }
    fn here(&mut self, id: usize) {
        let mut l = std::mem::take(&mut self.more[id]);
        self.a.here(&mut l);
        self.more[id] = l;
    }

    fn cold_parts(&mut self) {
        while let Some(c) = self.cold.pop() {
            match c {
                Cold::Poll { mut from, mut body, n, l, last, brl, after } => {
                    self.a.here(&mut from);
                    self.set_pc(l);
                    self.state();
                    self.a.mov_i(SI, n as u64);
                    self.a.mov_i(DX, l as u64);
                    self.a.mov_i(CX, last as u64);
                    self.a.mov_i(R8, brl as u64);
                    self.call(H::Poll);
                    self.reload_count();
                    self.a.ri(false, 7, AX, 1);
                    self.a.jcc(B, &mut body);
                    self.to(Some(E), after);
                    self.to_ret(None);
                }
                Cold::Mem { sticky, mut from, mut back, mut done, before, held, op, pc, k, rem, n, last, brl, after } => {
                    self.a.here(&mut from);
                    let mut no = Label::default();
                    self.a.lea64(CX, AX, -0x7000_0000);
                    self.a.ri(true, 7, CX, 0x4000 - n as i32);
                    self.a.jcc(A, &mut no);
                    self.a.rr(true, 0x89, AX, CX);
                    self.a.rr(true, 0x01, AX, R13);
                    self.a.jmp(&mut back);
                    self.a.here(&mut no);
                    if sticky {
                        self.sticky_out();
                    }
                    self.state();
                    self.a.rr(false, 0x89, SI, AX);
                    self.a.mov_i(DX, n as u64);
                    self.call(H::Place);
                    if sticky {
                        self.sticky_clear();
                    }
                    self.reload(&before);
                    self.a.ri(true, 7, AX, -1);
                    self.a.jcc(NE, &mut back);
                    self.mem_args(op, pc, k, rem, last, brl);
                    self.call(H::Hw);
                    if sticky {
                        self.sticky_clear();
                    }
                    self.reload(&held);
                    self.a.ri(false, 7, AX, 1);
                    self.a.jcc(B, &mut done);
                    self.to(Some(E), after);
                    self.to_ret(None);
                }
                Cold::After { id, how } => {
                    self.here(id);
                    match how {
                        _ if self.single => self.to_ret(None),
                        After::Go => self.to_disp(None),
                        After::Ret => self.to_ret(None),
                        After::CallTo { call } => self.to(None, call),
                        After::CallIf { t, call } => {
                            self.a.ld32(AX, BP, at!(pc));
                            self.a.ri(false, 7, AX, t as i32);
                            self.to(Some(E), call);
                            self.to_disp(None);
                        }
                        After::CallAny { ret } => {
                            // the PC is the target (or, for a branch pair, may be the return address already)
                            self.a.ld32(SI, BP, at!(pc));
                            let mut same = Label::default();
                            self.a.ri(false, 7, SI, ret as i32);
                            self.a.jcc(E, &mut same);
                            self.state();
                            self.a.mov_i(DX, ret as u64);
                            self.call(H::CallDyn);
                            self.a.here(&mut same);
                            self.back_at(ret);
                        }
                    }
                }
                Cold::Leave { mut from, t } => {
                    self.a.here(&mut from);
                    self.set_pc(t);
                    if self.single {
                        self.to_ret(None);
                    } else {
                        self.to_disp(None);
                    }
                }
            }
        }
    }

    fn function(&mut self, lo: u32, hi: u32, labels: &[u32]) {
        self.blocks = labels.iter().map(|&l| (l, Label::default())).collect();
        self.more.clear();
        (self.disp, self.ret) = (Label::default(), Label::default());
        while self.a.at() & 15 != 0 {
            self.a.u8(0xcc);
        }
        let mut e = self.entries.remove(&lo).unwrap();
        self.a.here(&mut e);
        self.entries.insert(lo, e);
        prologue(&mut self.a);
        self.chop = (lo..hi).step_by(4).filter(|&a| vec::is_float(self.im.word(a))).count() >= 3;
        self.chop_on();
        self.a.lea64(BP, DI, BIAS);
        self.a.ld64(R12, BP, self.ram_at);
        self.a.ld64(R13, BP, self.spr_at);
        self.a.rr(true, 0x29, R13, R12);
        self.reload_count();
        self.a.ld32(AX, BP, at!(pc));
        self.a.ri(false, 7, AX, lo as i32);
        self.to_disp(Some(NE));
        let mut hand = Label::default();
        let mut go = Label::default();
        if !self.single && self.blocks.contains_key(&lo) {
            // a hook at the entry? (`Cpu::hand`: a stub bit, or a hand-written replacement)
            let test = |a: &mut Asm, bit: u32| {
                // test byte [rax + bit / 8], 1 << (bit & 7)
                a.b.extend_from_slice(&[0xf6, 0x80]);
                a.u32(bit / 8);
                a.u8(1 << (bit & 7));
            };
            self.a.ld64(AX, BP, at!(stub_bits) + self.vec);
            test(&mut self.a, (lo & 0x1ff_ffff) >> 2);
            self.a.jcc(NE, &mut hand);
            self.a.ld64(AX, BP, at!(rec));
            self.a.ld64(AX, AX, offset_of!(ee_core::rec::RecHot, hand_bits) as i32 + self.vec);
            test(&mut self.a, (lo - TABLE_LO) >> 2);
            self.a.jcc(NE, &mut hand);
        }
        self.a.here(&mut go);
        let set: HashSet<u32> = labels.iter().copied().collect();
        for &l in labels {
            self.block(l, lo, hi, &set);
        }
        if hand_used(&hand) {
            self.a.here(&mut hand);
            self.state();
            self.a.mov_i(SI, lo as u64);
            self.call(H::Hand);
            self.a.rr(false, 0x85, AX, AX);
            self.a.jcc(E, &mut go);
            self.to_ret(None);
        }
        self.cold_parts();
        // the PC says where
        let (mut tab, mut tail) = (Label::default(), Label::default());
        let mut l = std::mem::take(&mut self.disp);
        self.a.here(&mut l);
        self.disp = l;
        self.reload_count();
        self.a.ld32(AX, BP, at!(pc));
        self.a.ri(false, 5, AX, lo as i32);
        self.a.ri(false, 7, AX, (hi - lo) as i32);
        self.a.jcc(AE, &mut tail);
        self.a.b.extend_from_slice(&[0xa8, 3]); // test al, 3
        self.a.jcc(NE, &mut tail);
        self.a.lea_l(CX, &mut tab);
        // movsxd rax, [rcx + rax]
        self.a.rx(true, false, 0x63, AX, CX, AX);
        self.a.rr(true, 0x85, AX, AX);
        self.a.jcc(E, &mut tail);
        self.a.rr(true, 0x01, AX, CX);
        self.a.jmp_r(AX);
        self.a.here(&mut tail);
        // Is it a return? The PC is the return address, or the link still points into this function (it kept its own return address
        // in another register): then the caller goes on, or its caller. Running the PC's code from here instead would be right too,
        // but nest deeper with every such return, until the next unwind.
        let mut away = Label::default();
        self.a.ld32(CX, BP, gr(31));
        self.a.ld32(AX, BP, at!(pc));
        self.a.rr(false, 0x39, AX, CX);
        self.to_ret(Some(E));
        self.a.ri(false, 5, CX, lo as i32);
        self.a.ri(false, 7, CX, (hi - lo) as i32);
        self.a.jcc(AE, &mut away);
        self.to_ret(None);
        self.a.here(&mut away);
        self.state();
        self.call(H::Jump);
        self.a.ri(true, 7, AX, 1);
        self.to_ret(Some(B));
        let mut call = Label::default();
        self.a.jcc(E, &mut call);
        // on in the other function, in place of this one
        self.state();
        self.chop_off();
        epilogue(&mut self.a);
        self.a.b.pop();
        self.a.jmp_r(AX);
        self.a.here(&mut call);
        self.state();
        self.call(H::Tail);
        let mut l = std::mem::take(&mut self.ret);
        self.a.here(&mut l);
        self.ret = l;
        self.chop_off();
        epilogue(&mut self.a);
        while self.a.at() & 3 != 0 {
            self.a.u8(0xcc);
        }
        self.a.here(&mut tab);
        let t = tab.pos().unwrap();
        for pc in (lo..hi).step_by(4) {
            let v = self.blocks.get(&pc).and_then(|l| l.pos()).map_or(0, |p| p as i32 - t as i32);
            self.a.u32(v as u32);
        }
    }
}

fn hand_used(l: &Label) -> bool {
    l.waits()
}

/// Bytes of code built so far.
pub static BUILT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);

/// Compiles the image; one set per `chunk` instructions (a set runs only while all of its code is unchanged in RAM).
pub fn compile(im: &Image, chunk: u32, single: bool) -> Result<Vec<&'static [Fn]>, String> {
    let ptrs = im.pointers();
    let vec = vec_ptr();
    let mem = at!(mem);
    let mut g = Gen {
        a: Asm::default(),
        im,
        held: Held::default(),
        thunks: vec![Label::default(); 28],
        entries: HashMap::new(),
        owner: HashMap::new(),
        blocks: HashMap::new(),
        more: Vec::new(),
        cold: Vec::new(),
        disp: Label::default(),
        ret: Label::default(),
        ram_at: mem + offset_of!(ee_core::mem::Mem, ram) as i32 + vec,
        spr_at: mem + offset_of!(ee_core::mem::Mem, spr) as i32 + vec,
        vec,
        single,
        pool: Vec::new(),
        sum: Label::default(),
        chop: false,
        dead: HashSet::new(),
        sticky: false,
    };
    for (i, h) in helpers().into_iter().enumerate() {
        let mut l = std::mem::take(&mut g.thunks[i]);
        g.a.here(&mut l);
        g.thunks[i] = l;
        g.a.b.extend_from_slice(&[0x48, 0xb8]);
        g.a.u64(h);
        g.a.jmp_r(AX);
    }
    g.start();
    let mut sets = Vec::new();
    let mut i = 0;
    while i < im.fns.len() {
        let mut n = 0;
        let mut j = i;
        while j < im.fns.len() && n < chunk {
            n += (im.fns[j].1 - im.fns[j].0) / 4;
            j += 1;
        }
        let part: Vec<(u32, u32, Vec<u32>)> = im.fns[i..j].iter().map(|&(lo, hi)| (lo, hi, im.labels(lo, hi, &ptrs))).collect();
        g.entries = part.iter().map(|p| (p.0, Label::default())).collect();
        g.owner = part.iter().flat_map(|p| p.2.iter().map(move |&l| (l, p.0))).collect();
        for (lo, hi, labels) in &part {
            g.function(*lo, *hi, labels);
        }
        sets.push(part.into_iter().map(|(lo, hi, labels)| (lo, hi, labels, g.entries[&lo].pos().unwrap())).collect::<Vec<_>>());
        i = j;
    }
    let code = Code::new(&g.a.b, |_| ())?;
    BUILT.fetch_add(code.len, std::sync::atomic::Ordering::Relaxed);
    let at = code.at as usize;
    Ok(sets.into_iter().map(|s| {
        let v: Vec<Fn> = s.into_iter().map(|(lo, hi, labels, p)| Fn {
            entry: lo,
            end: hi,
            hash: im.hash(lo, hi),
            labels: Vec::leak(labels),
            // SAFETY: built code takes the state's address in rdi, as Rust passes a single reference.
            f: unsafe { std::mem::transmute::<usize, fn(&mut Cpu)>(at + p) },
        }).collect();
        &*Vec::leak(v)
    }).collect())
}
