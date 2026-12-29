//! Runs the game without picture or sound and prints a fingerprint of its memory at every field, to compare the interpreter with
//! built code. SPDX-License-Identifier: GPL-3.0-or-later
//! usage: ORACLE_ISO=... STUBS=... [RAC_JIT_SKIP=...] jitbuild FIELDS OUT [interp]
use std::io::Write;
const MODE: u32 = 0x15_f604;
fn main() {
    let mut mode = 0;
    let iso = std::env::var("ORACLE_ISO").unwrap();
    let a: Vec<String> = std::env::args().collect();
    let n: u32 = a[1].parse().unwrap();
    let interp = a.get(3).is_some();
    let dump: Option<u32> = std::env::var("DUMP_AT").ok().and_then(|v| v.parse().ok());
    if !interp {
        ee_jit::disc::start(&iso);
    }
    let mut m = ee_oracle::Machine::cold(&iso, &std::env::var("STUBS").unwrap()).unwrap();
    m.cpu.add_stub(0x23_9d70, 1, "front end movie player");
    if !interp {
        println!("functions in use: {}", m.enable_rec());
    }
    // the float settings the game's thread starts with (threads take them over)
    if let Some(v) = std::env::var("MXCSR").ok().and_then(|v| u32::from_str_radix(&v, 16).ok()) {
        unsafe { std::arch::asm!("ldmxcsr dword ptr [{}]", in(reg) &v) };
    }
    let mut out = std::io::BufWriter::new(std::fs::File::create(&a[2]).unwrap());
    let every: u32 = std::env::var("UNWIND").map_or(0, |v| v.parse().unwrap());
    if std::env::var_os("GS").is_some() {
        let (tx, rx) = std::sync::mpsc::channel();
        m.cpu.mem.gsq = Some(tx);
        std::thread::spawn(move || while rx.recv().is_ok() {});
    }
    m.record_sound();
    ee_jit::translate::DEPTH_LOG.store(std::env::var_os("DEPTH").is_some(), std::sync::atomic::Ordering::Relaxed);
    let stay = std::env::var_os("STAY").is_some();
    let (mut seen, mut ri, mut interpreted) = (std::collections::HashMap::new(), 0usize, 0u64);
    let mut last = 0;
    let quick = std::env::var_os("QUICK").is_some();
    let mut part = std::time::Instant::now();
    let t = std::time::Instant::now();
    for i in 0..n {
        // Start and Cross until the level is there, then run around, jump and swing
        let k = i % 60;
        let menu = m.rd32(MODE);
        if menu != mode {
            println!("field {i}: mode {mode} -> {menu}");
            mode = menu;
        }
        let playing = !stay && i > 300 && menu < 3 && !m.cpu.rec.as_ref().map_or(i > 1800, |t| t.front_in_use());
        let b = if stay { 0 } else if !playing { if i > 260 && k < 4 && i < 330 { 0x0800 } else if i > 330 && (30..33).contains(&(i % 60)) { 0x40 } else if i > 330 && mode == 4 && (2..5).contains(&(i % 60)) { 0x20 } else { 0 } } else if k < 6 { 0x40 } else if (20..24).contains(&k) { 0x80 } else { 0 };
        let st = if playing { [0x80, 0x80, if i / 200 % 2 == 0 { 0xb0 } else { 0x80 }, 0] } else { [0x80; 4] };
        m.set_pad(b, st);
        if every != 0 && i % every == every - 1 && m.cpu.pc == m.cpu.vblank_pc {
            m.cpu.rec_unwind = true;
        }
        if let Err(e) = m.frame() {
            println!("field {i}: {e}");
            break;
        }
        if stay && i > 200 {
            interpreted += (m.cpu.ri - ri) as u64;
            for k in 0..64.min(m.cpu.ri - ri) {
                *seen.entry(m.cpu.ring[(m.cpu.ri - 1 - k) & 63] & !0xff).or_insert(0u32) += 1;
            }
            ri = m.cpu.ri;
        }
        if quick {
            if i % 100 == 99 {
                println!("fields {}..{i}: {:.2} ms each, {}k instructions a field, {} functions, menu {}, mode {}", i - 99, part.elapsed().as_secs_f64() * 10.0, (m.cpu.icount - last) / 100000, m.cpu.rec.as_ref().map_or(0, |t| t.len()), m.cpu.rec.as_ref().is_some_and(|t| t.front_in_use()), m.rd32(0x15_ed80 + 0));
                last = m.cpu.icount;
                part = std::time::Instant::now();
            }
            continue;
        }
        let h = m.cpu.mem.ram.chunks_exact(8).fold(0u64, |h, b| (h ^ u64::from_le_bytes(b.try_into().unwrap())).wrapping_mul(0x100_0000_01b3));
        writeln!(out, "{i} pc {:08x} count {} level {} ram {h:016x}", m.cpu.pc, m.cpu.icount, m.level()).unwrap();
        if dump == Some(i) {
            std::fs::write(format!("{}.ram", a[2]), &m.cpu.mem.ram).unwrap();
        }
    }
    if stay {
        let mut v: Vec<_> = seen.into_iter().collect();
        v.sort_by_key(|x| std::cmp::Reverse(x.1));
        println!("interpreted: {} instructions a field; last ones at {:x?}", interpreted / n as u64, &v[..v.len().min(16)]);
    }
    out.flush().unwrap();
    println!("{:?}", t.elapsed());
    std::process::exit(0);
}
