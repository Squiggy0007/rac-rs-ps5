//! What this console allows and how fast it is: run once at the start of a test build. SPDX-License-Identifier: GPL-3.0-or-later
use crate::asm::*;
use crate::mem::*;
use std::time::Instant;

extern "C-unwind" fn leave() {
    std::panic::resume_unwind(Box::new(77u32));
}

/// A loop as compiled game code looks: load, add, xor, store in a state block, count down.
fn loop_code() -> Vec<u8> {
    let mut a = Asm::default();
    prologue(&mut a);
    a.rr(true, 0x89, BX, DI);
    let mut top = Label::default();
    a.here(&mut top);
    a.ld64(AX, BX, 0);
    a.ri(true, 0, AX, 7);
    a.rm(true, 0x33, AX, BX, 16);
    a.st64(AX, BX, 0);
    a.ri(true, 5, SI, 1);
    a.jcc(NE, &mut top);
    epilogue(&mut a);
    a.b
}

fn loop_rust(s: &mut [u64; 4], n: u64) {
    let p = s.as_mut_ptr();
    for _ in 0..n {
        unsafe { p.write_volatile(p.read_volatile().wrapping_add(7) ^ p.add(2).read_volatile()) };
    }
}

/// One line per test; the bool: all that the compiler needs works.
pub fn run(mut say: impl FnMut(String)) -> bool {
    let mut ok = true;
    let code = loop_code();
    let t = Instant::now();
    let c = match Code::new(&code, |_| ()) {
        Ok(c) => c,
        Err(e) => {
            say(format!("1 build and run code: NO ({e})"));
            return false;
        }
    };
    let made = t.elapsed();
    let near = (c.at as i64).wrapping_sub(run_addr()).unsigned_abs() < 0x7000_0000;
    let f: extern "C-unwind" fn(*mut u64, u64) = unsafe { std::mem::transmute(c.at) };
    const N: u64 = 300_000_000;
    let (mut x, mut y) = ([1u64, 0, 0x55, 0], [1u64, 0, 0x55, 0]);
    let t = Instant::now();
    f(x.as_mut_ptr(), N);
    let built = t.elapsed();
    let t = Instant::now();
    loop_rust(&mut y, N);
    let normal = t.elapsed();
    ok &= x == y;
    say(format!("1 build and run code: {} ({} us to make, {} the program)", if x == y { "yes" } else { "WRONG RESULT" }, made.as_micros(), if near { "near" } else { "far from" }));
    say(format!("2 speed of built code: {} ms, the same loop in the program {} ms", built.as_millis(), normal.as_millis()));

    // leaving through built code by unwinding
    let mut a = Asm::default();
    prologue(&mut a);
    a.mov_i(AX, leave as *const () as u64);
    a.call_r(AX);
    epilogue(&mut a);
    let r = Code::new(&a.b, |_| ()).map(|c| {
        let f: extern "C-unwind" fn() = unsafe { std::mem::transmute(c.at) };
        std::panic::catch_unwind(|| f()).err().and_then(|p| p.downcast::<u32>().ok()).is_some_and(|v| *v == 77)
    });
    let good = r == Ok(true);
    ok &= good;
    say(format!("3 leaving through built code: {}", if good { "yes".into() } else { format!("NO ({r:?})") }));

    // change a block after it ran
    let r = c.writable().and_then(|()| {
        unsafe { c.at.add(12).write(c.at.add(12).read()) };
        c.runnable()
    }).map(|()| {
        let mut z = [1u64, 0, 0x55, 0];
        f(z.as_mut_ptr(), 1000);
        z[0] != 1
    });
    say(format!("4 changing code later: {}", if r == Ok(true) { "yes".into() } else { format!("NO ({r:?})") }));

    // the whole game's code in one block
    for mb in [16usize, 64, 128] {
        let mut big = vec![0xccu8; mb << 20];
        let at = big.len() - code.len();
        big[at..].copy_from_slice(&code);
        let t = Instant::now();
        let r = Code::new(&big, |_| ()).map(|c| {
            let f: extern "C-unwind" fn(*mut u64, u64) = unsafe { std::mem::transmute(c.at.add(at)) };
            let mut z = [1u64, 0, 0x55, 0];
            f(z.as_mut_ptr(), 1000);
            z[0] != 1
        });
        say(format!("5 {mb} MB of code: {} ({} ms)", if r == Ok(true) { "yes".into() } else { format!("NO ({r:?})") }, t.elapsed().as_millis()));
        if r != Ok(true) {
            break;
        }
    }
    ok
}

fn run_addr() -> i64 {
    leave as *const () as i64
}
#[cfg(test)]
mod tests {
    #[test]
    fn works_here() {
        assert!(super::run(|s| println!("{s}")));
    }
}
