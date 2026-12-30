//! Memory for code built at run time. The PS5 refuses memory that is writable and executable from the start, but lets a
//! filled block be changed to read + execute. SPDX-License-Identifier: GPL-3.0-or-later
use std::ffi::{c_int, c_void};

unsafe extern "C" {
    fn mmap(a: *mut c_void, n: usize, prot: c_int, flags: c_int, fd: c_int, off: i64) -> *mut c_void;
    fn munmap(a: *mut c_void, n: usize) -> c_int;
    #[cfg(not(target_vendor = "sie"))]
    fn mprotect(a: *mut c_void, n: usize, prot: c_int) -> c_int;
    #[cfg(target_vendor = "sie")]
    fn sceKernelMprotect(a: *const c_void, n: usize, prot: c_int) -> c_int;
    fn __register_frame(p: *const c_void);
    #[cfg(target_vendor = "sie")]
    fn ps5_code_block(at: *const c_void, n: usize);
}

const PAGE: usize = 0x4000;
const RW: c_int = 3;
const RX: c_int = 5;
#[cfg(target_os = "linux")]
const ANON: c_int = 0x22;
#[cfg(not(target_os = "linux"))]
const ANON: c_int = 0x1002;

fn protect(p: *mut u8, n: usize, prot: c_int) -> Result<(), String> {
    #[cfg(target_vendor = "sie")]
    let r = unsafe { sceKernelMprotect(p as _, n, prot) };
    #[cfg(not(target_vendor = "sie"))]
    let r = unsafe { mprotect(p as _, n, prot) };
    if r == 0 { Ok(()) } else { Err(format!("protection {prot} refused: 0x{r:08x}")) }
}

/// One region taken at the start, before anything else can use the memory up: the console gives an app 1 GB of the kind that code can
/// run from, and Going Commando's own threads had taken it all by the time a level's vector programs were built.
#[cfg(target_vendor = "sie")]
mod pool {
    use super::*;
    use std::sync::Mutex;
    unsafe extern "C" {
        fn sceKernelAvailableFlexibleMemorySize(n: *mut usize) -> c_int;
    }
    const MB: usize = 1 << 20;
    /// Left for the system's libraries.
    const REST: usize = 256 * MB;
    /// The end of the region is for vector programs alone: they are small, and a level without them is slow.
    const SMALL: usize = 24 * MB;
    struct Pool {
        at: usize,
        low: usize,
        high: usize,
    }
    static POOL: Mutex<Option<Pool>> = Mutex::new(None);

    pub fn free() -> usize {
        let mut n = 0;
        if unsafe { sceKernelAvailableFlexibleMemorySize(&mut n) } == 0 { n } else { 0 }
    }
    fn reserve() -> Pool {
        let there = free();
        let mut n = there.saturating_sub(REST).clamp(64 * MB, 768 * MB) / MB * MB;
        loop {
            let at = unsafe { mmap(std::ptr::null_mut(), n, RW, ANON, -1, 0) } as usize;
            if at as isize != -1 {
                eprintln!("jit: {} MB kept for built code ({} MB there, {} MB left)", n / MB, there / MB, free() / MB);
                return Pool { at, low: 0, high: n };
            }
            n -= 32 * MB;
            if n < 64 * MB {
                eprintln!("jit: no memory kept for built code ({} MB there)", there / MB);
                return Pool { at: 0, low: 0, high: 0 };
            }
        }
    }
    pub fn take(len: usize) -> Option<*mut u8> {
        let mut p = POOL.lock().unwrap_or_else(|e| e.into_inner());
        let p = p.get_or_insert_with(reserve);
        if len <= MB && p.high >= p.low + len {
            p.high -= len;
            return Some((p.at + p.high) as *mut u8);
        }
        if p.high >= p.low + len + SMALL {
            p.low += len;
            return Some((p.at + p.low - len) as *mut u8);
        }
        None
    }
}

/// Bytes every frame of built code takes below the return address: five pushes (rbp, rbx, r12, r13, r14).
/// The unwind note below describes exactly the state after them.
pub const PUSHES: usize = 5;

/// A block of built code. Never freed once it runs: other code may hold addresses into it.
pub struct Code {
    pub at: *mut u8,
    pub len: usize,
}
unsafe impl Send for Code {}
unsafe impl Sync for Code {}

impl Code {
    /// Copies `code` into new memory, makes it executable and tells the unwinder about it. `place` runs on the writable copy first.
    pub fn new(code: &[u8], place: impl FnOnce(&mut [u8])) -> Result<Code, String> {
        let len = code.len().max(1).next_multiple_of(PAGE);
        #[cfg(target_vendor = "sie")]
        let kept = pool::take(len);
        #[cfg(not(target_vendor = "sie"))]
        let kept: Option<*mut u8> = None;
        let at = kept.unwrap_or_else(|| unsafe { mmap(std::ptr::null_mut(), len, RW, ANON, -1, 0) } as *mut u8);
        if at as isize == -1 {
            #[cfg(target_vendor = "sie")]
            eprintln!("jit: no memory for code: {} MB left in all", pool::free() >> 20);
            return Err(format!("no memory for {len} bytes of code"));
        }
        let s = unsafe { std::slice::from_raw_parts_mut(at, len) };
        s[..code.len()].copy_from_slice(code);
        s[code.len()..].fill(0xcc);
        place(&mut s[..code.len()]);
        if let Err(e) = protect(at, len, RX) {
            if kept.is_none() {
                unsafe { munmap(at as _, len) };
            }
            return Err(e);
        }
        unwind_note(at, len);
        #[cfg(target_vendor = "sie")]
        unsafe { ps5_code_block(at as _, len) };
        Ok(Code { at, len })
    }

    /// Back to writable (tests).
    pub fn writable(&self) -> Result<(), String> {
        protect(self.at, self.len, RW)
    }
    pub fn runnable(&self) -> Result<(), String> {
        protect(self.at, self.len, RX)
    }
}

/// The game leaves nested code by unwinding, so the unwinder must know the frames of built code: they all look the same.
fn unwind_note(at: *const u8, len: usize) {
    let mut b: Vec<u8> = Vec::new();
    let part = |body: &[u8], b: &mut Vec<u8>| {
        let n = (4 + body.len()).next_multiple_of(8) - 4 + 4;
        b.extend_from_slice(&(n as u32).to_le_bytes());
        b.extend_from_slice(body);
        b.resize(b.len() + n - body.len(), 0);
    };
    let cfa = 8 * (PUSHES as u8 + 1);
    // version 1, no augmentation, code align 1, data align -8, return address 16;
    // CFA = rsp + cfa; ra at CFA-8, rbp (6) at -16, rbx (3) at -24, r12, r13, r14 below
    part(&[0, 0, 0, 0, 1, 0, 1, 0x78, 16, 0x0c, 7, cfa, 0x80 | 16, 1, 0x80 | 6, 2, 0x80 | 3, 3, 0x80 | 12, 4, 0x80 | 13, 5, 0x80 | 14, 6], &mut b);
    let fde = b.len();
    let mut f = ((fde + 4) as u32).to_le_bytes().to_vec();
    f.extend_from_slice(&(at as u64).to_le_bytes());
    f.extend_from_slice(&(len as u64).to_le_bytes());
    part(&f, &mut b);
    b.extend_from_slice(&[0; 4]);
    // 8-aligned, kept for ever (the unwinder reads it later)
    let mut w = vec![0u64; b.len().div_ceil(8)];
    unsafe { std::ptr::copy_nonoverlapping(b.as_ptr(), w.as_mut_ptr() as *mut u8, b.len()) };
    let p = Box::leak(w.into_boxed_slice()).as_ptr() as *const u8;
    // LLVM's unwinder (PS5) takes one record; GNU's takes the whole list.
    let p = if cfg!(target_vendor = "sie") { unsafe { p.add(fde) } } else { p };
    unsafe { __register_frame(p as _) };
}

/// Fixed entry and exit of built code (`PUSHES`); leaves the stack 16-aligned for calls.
pub fn prologue(a: &mut crate::asm::Asm) {
    a.b.extend_from_slice(&[0x55, 0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56]);
}
pub fn epilogue(a: &mut crate::asm::Asm) {
    a.b.extend_from_slice(&[0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0x5d, 0xc3]);
}
