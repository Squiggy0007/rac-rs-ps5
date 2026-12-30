//! Compares built VU0 programs with the interpreter, from random states: every program found in a level's code image (VIF0 MPG
//! packets), from every address the code starts it at and from each packet's start. SPDX-License-Identifier: GPL-3.0-or-later
//! usage: ORACLE_ISO=... vucheck LEVEL [ROUNDS]
use ee_oracle::cpu::Cpu;
use std::collections::BTreeSet;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0.wrapping_mul(0x2545_f491_4f6c_dd1d)
    }
    fn float(&mut self) -> u32 {
        match self.next() % 9 {
            0 => 0,
            1 => 0x8000_0000,
            2 => self.next() as u32,
            3 => 0x7f80_0000,
            4 => 0x3f80_0000,
            _ => (((self.next() % 2000) as f32 - 1000.0) * 0.37).to_bits(),
        }
    }
}
type State = (Vec<[u32; 4]>, [u32; 4], [u32; 32], Vec<u8>);
fn save(c: &Cpu) -> State {
    (c.vf.to_vec(), c.vacc, c.vi, c.mem.vu0d.clone())
}
fn load(c: &mut Cpu, s: &State) {
    c.vf.copy_from_slice(&s.0);
    (c.vacc, c.vi) = (s.1, s.2);
    c.mem.vu0d.copy_from_slice(&s.3);
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let level: u32 = a[1].parse().unwrap();
    let rounds: usize = a.get(2).map_or(20, |x| x.parse().unwrap());
    let iso = std::env::var("ORACLE_ISO").unwrap();
    let mut m = ee_oracle::Machine::cold(&iso, "stubs-none").unwrap();
    let ram = if ee_oracle::ver::rc2() { ee_jit::disc2::image(&iso, level).unwrap().0 } else if level < 19 { ee_jit::disc::image(&iso, level).unwrap() } else { ee_jit::disc::boot_image(&iso, "SCUS_971.99").unwrap() };
    let w: Vec<u32> = ram.chunks_exact(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).collect();
    // VURAM=file: the image itself, to look at
    if let Ok(f) = std::env::var("VURAM") {
        std::fs::write(f, &ram).unwrap();
        return;
    }
    // MPG packets whose pairs all look like code
    let c = &mut m.cpu;
    let mut packs: Vec<(usize, Vec<u32>)> = Vec::new();
    for i in 0x4_0000..w.len() {
        let v = w[i];
        let (at, n) = ((v & 0xffff) as usize * 8, match v >> 16 & 0xff { 0 => 256, n => n as usize });
        if v >> 24 & 0x7f != 0x4a || i & 1 == 0 || at + n * 8 > 4096 || i + 1 + 2 * n > w.len() || n < 4 {
            continue;
        }
        let code = &w[i + 1..i + 1 + 2 * n];
        let good = code.chunks_exact(2).filter(|p| c.vu_upper_g::<true>(p[1] & 0x07ff_ffff, 0).is_ok() && p[1] & 0x1800_0000 == 0).count();
        let nops = code.chunks_exact(2).filter(|p| p[0] == 0x8000_033c || p[1] & 0x7ff == 0x2ff).count();
        // VU1's own: XTOP, XITOP, XGKICK
        let vu1 = code.chunks_exact(2).any(|p| p[0] >> 25 == 0x40 && p[0] & 0x3c == 0x3c && matches!(p[0] >> 4 & 0x7c | p[0] & 3, 0x64..=0x73));
        if good == n && !vu1 && nops * 5 > n {
            packs.push((at, code.to_vec()));
        }
    }
    let calls: BTreeSet<usize> = w.iter().filter(|&&o| o >> 26 == 18 && o >> 25 & 1 == 1 && o & 63 == 0x38).map(|o| (o >> 6 & 0x7fff) as usize * 8).filter(|p| *p < 4096).collect();
    println!("{} packets {:x?}; starts {:x?}", packs.len(), packs.iter().map(|p| (p.0, p.1.len() / 2)).collect::<Vec<_>>(), calls);
    // memory images: packets in order; one that overlaps an earlier one opens a new image as well
    let mut images: Vec<Vec<u8>> = Vec::new();
    let mut now = vec![0u8; 4096];
    let mut used = vec![false; 4096];
    for (at, code) in &packs {
        let r = *at..at + code.len() * 4;
        if used[r.clone()].iter().any(|x| *x) {
            images.push(now.clone());
            if *at == 0 {
                used.fill(false);
            }
        }
        for (k, v) in code.iter().enumerate() {
            now[at + 4 * k..at + 4 * k + 4].copy_from_slice(&v.to_le_bytes());
        }
        used[r].fill(true);
    }
    images.push(now);
    // VUDUMP=580,40: pairs from there
    if let Ok(v) = std::env::var("VUDUMP") {
        let (p, n) = v.split_once(',').unwrap();
        let (p, n) = (usize::from_str_radix(p, 16).unwrap(), n.parse::<usize>().unwrap());
        for im in &images {
            println!("--");
            for k in (p..4096).step_by(8).take(n) {
                let r = |a: usize| u32::from_le_bytes(im[a..a + 4].try_into().unwrap());
                println!("{k:03x} {:08x} {:08x}", r(k), r(k + 4));
            }
        }
        return;
    }
    let mut g = Rng(0x1234_5678_9abc_def1 ^ level as u64);
    let blank = save(c);
    let (mut same, mut bad, mut left, mut errors, mut resumed) = (0, 0, 0, 0, 0);
    let mut spent = [0u64; 2];
    for im in &images {
        c.mem.vu0m[..4096].copy_from_slice(im);
        c.mem.vu0m_changed();
        let starts: BTreeSet<usize> = calls.iter().copied().chain(packs.iter().map(|p| p.0)).filter(|&p| im[p..p + 8].iter().any(|b| *b != 0)).collect();
        for &start in &starts {
            if std::env::var("VUFROM").is_ok_and(|v| v != format!("{start:x}")) {
                continue;
            }
            for _ in 0..rounds {
                let mut s = blank.clone();
                for v in s.0[1..].iter_mut().chain([&mut s.1]) {
                    *v = [0; 4].map(|_| g.float());
                }
                for v in &mut s.2[1..16] {
                    *v = if g.next() & 1 == 0 { g.next() as u32 & 0xffff } else { g.next() as u32 & 15 };
                }
                (s.2[21], s.2[22], s.2[18], s.2[20]) = (g.float(), g.float(), g.next() as u32 & 0xff_ffff, 0x3f80_0000 | g.next() as u32 & 0x7f_ffff);
                for b in s.3.chunks_exact_mut(4) {
                    b.copy_from_slice(&g.float().to_le_bytes());
                }
                let mut pc = start;
                // a start, and a few times on from where it waits
                for turn in 0..6 {
                    s.2[29] = 0;
                    load(c, &s);
                    let t = std::time::Instant::now();
                    let i = c.vu0_exec_interp_from(pc, None);
                    let t1 = t.elapsed().as_nanos() as u64;
                    let ri = save(c);
                    load(c, &s);
                    let t = std::time::Instant::now();
                    let b = ee_jit::vu0::run(c, pc);
                    let t2 = t.elapsed().as_nanos() as u64;
                    let rb = save(c);
                    let Some(b) = b else { left += 1; break };
                    if i.is_err() || b.is_err() {
                        errors += 1;
                        if i.is_err() != b.is_err() && !i.as_ref().is_err_and(|e| e.contains("5000000")) {
                            println!("{pc:03x}: {i:?} / {b:?}");
                            bad += 1;
                        }
                        break;
                    }
                    spent[0] += t1;
                    spent[1] += t2.min(20_000);
                    if ri == rb {
                        same += 1;
                    } else {
                        bad += 1;
                        if bad <= 10 {
                            let vf: Vec<_> = (0..32).filter(|&k| ri.0[k] != rb.0[k]).collect();
                            let vi: Vec<_> = (0..32).filter(|&k| ri.2[k] != rb.2[k]).map(|k| (k, rb.2[k], ri.2[k])).collect();
                            for &k in &vf { println!("  vf{k} built {:08x?} interpreter {:08x?} (before {:08x?})", rb.0[k], ri.0[k], s.0[k]); }
                            println!("{pc:03x} turn {turn}: vf {vf:?} acc {} vi {vi:x?} mem {}", ri.1 != rb.1, ri.3 != rb.3);
                        }
                        break;
                    }
                    if rb.2[29] & 1 == 0 {
                        break;
                    }
                    resumed += 1;
                    pc = (rb.2[29] >> 16) as usize;
                    s = rb;
                    // the EE changes a register, or none
                    let k = 1 + g.next() as usize % 15;
                    s.2[k] = if g.next() & 1 == 0 { 0 } else { g.next() as u32 & 0xffff };
                }
            }
        }
    }
    println!("level {level}: {} images; same {same}, different {bad}, left to the interpreter {left}, errors in both {errors}, resumed {resumed}; interpreter {} us, built {} us", images.len(), spent[0] / 1000, spent[1] / 1000);
}
