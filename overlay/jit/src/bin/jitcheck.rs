//! Compares built code with the interpreter, block by block, from random states. SPDX-License-Identifier: GPL-3.0-or-later
//! usage: ORACLE_ISO=... jitcheck LEVEL [ROUNDS] (19: the menus; Going Commando: its levels, 27 the menus, 28 the menus found by the scan)
use ee_core::cpu::Cpu as Core;
use ee_oracle::cpu::Cpu;
use std::collections::BTreeMap;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0.wrapping_mul(0x2545_f491_4f6c_dd1d)
    }
}

#[derive(Clone, PartialEq)]
struct State {
    r: [u128; 34],
    small: Vec<u32>,
    icount: u64,
    spr: Vec<u8>,
    vu0d: Vec<u8>,
}
fn save(c: &Cpu) -> State {
    let mut r = [0; 34];
    r[..32].copy_from_slice(&c.r);
    (r[32], r[33]) = (c.hi, c.lo);
    let mut small = vec![c.sa, c.pc, c.npc, c.facc, c.fcr31];
    small.extend(c.f);
    small.extend(c.vf.iter().flatten());
    small.extend(c.vacc);
    small.extend(c.vi);
    State { r, small, icount: c.icount, spr: c.mem.spr.clone(), vu0d: c.mem.vu0d.clone() }
}
fn load(c: &mut Cpu, s: &State) {
    c.r.copy_from_slice(&s.r[..32]);
    (c.hi, c.lo) = (s.r[32], s.r[33]);
    (c.sa, c.pc, c.npc, c.facc, c.fcr31) = (s.small[0], s.small[1], s.small[2], s.small[3], s.small[4]);
    c.f.copy_from_slice(&s.small[5..37]);
    for i in 0..32 {
        c.vf[i].copy_from_slice(&s.small[37 + 4 * i..41 + 4 * i]);
    }
    c.vacc.copy_from_slice(&s.small[165..169]);
    c.vi.copy_from_slice(&s.small[169..201]);
    c.icount = s.icount;
    c.mem.spr.copy_from_slice(&s.spr);
    c.mem.vu0d.copy_from_slice(&s.vu0d);
    c.stop = None;
}
fn name(i: usize) -> String {
    match i {
        0..=4 => ["sa", "pc", "npc", "facc", "fcr31"][i].into(),
        5..=36 => format!("f{}", i - 5),
        37..=164 => format!("vf{}.{}", (i - 37) / 4, (i - 37) % 4),
        165..=168 => format!("acc{}", i - 165),
        _ => format!("vi{}", i - 169),
    }
}

fn random(g: &mut Rng, iso: &State, pc: u32) -> State {
    let mut s = iso.clone();
    let base = 0x0190_0000 + (g.next() as u32 & 0xffff0);
    for i in 1..32 {
        let v = g.next();
        let lo = match v & 15 {
            0..=6 => (base + (v >> 8) as u32 % 0x4000 & !15) as u64,
            7 => (0x7000_0000 + ((v >> 8) as u32 % 0x2000 & !15)) as u64,
            8 => (0x2000_0000 + base + ((v >> 8) as u32 % 0x4000 & !15)) as u64,
            9 => 0,
            10 => v >> 60,
            11 => (v >> 8) as i32 as i64 as u64,
            12 => g.next(),
            13 => u64::MAX,
            _ => ((v >> 8) as i16) as i64 as u64,
        };
        s.r[i] = lo as u128 | (g.next() as u128) << 64;
    }
    s.r[32] = g.next() as u128 | (g.next() as u128) << 64;
    s.r[33] = g.next() as u128 | (g.next() as u128) << 64;
    s.small[0] = g.next() as u32 & 15;
    s.small[4] = g.next() as u32 & 1 << 23 | 0x0100_0001;
    let fl = |g: &mut Rng| match g.next() % 9 {
        0 => 0,
        1 => 0x8000_0000,
        2 => g.next() as u32,
        3 => 0x7f80_0000,
        4 => 0x3f80_0000,
        _ => (((g.next() % 2000) as f32 - 1000.0) * 0.37).to_bits(),
    };
    s.small[3] = fl(g);
    for i in (5..37).chain(41..169) {
        s.small[i] = fl(g);
    }
    for i in 1..16 {
        s.small[169 + i] = g.next() as u32 & 0xffff;
    }
    s.small[169 + 21] = fl(g);
    s.small[169 + 22] = fl(g);
    (s.small[1], s.small[2]) = (pc, pc + 4);
    s.icount = 1000;
    s
}

/// The code image of a level of the disc's game, and the end of its code.
fn image(iso: &str, level: u32) -> (Vec<u8>, u32) {
    if ee_oracle::ver::rc2() {
        return ee_jit::disc2::image(iso, level.min(27)).unwrap();
    }
    (if level < 19 { ee_jit::disc::image(iso, level) } else { ee_jit::disc::boot_image(iso, "SCUS_971.99") }.unwrap(), 0x40_0000)
}
fn functions(ram: &[u8], level: u32, hi: u32) -> ee_jit::translate::Image<'_> {
    if !ee_oracle::ver::rc2() {
        return ee_jit::disc::usa(ram, level);
    }
    let mut im = ee_jit::disc2::usa(ram, level.min(27), hi);
    if level == 28 {
        im.fns = ee_jit::disc2::front_copy(ram);
    }
    im
}

/// Whole functions with the functions they call.
fn calls(level: u32, rounds: usize) {
    let iso = std::env::var("ORACLE_ISO").unwrap();
    unsafe { std::env::set_var("ORACLE_HAND", "0") };
    let mut m = ee_oracle::Machine::cold(&iso, "stubs-none").unwrap();
    let (ram, end) = image(&iso, level);
    let rc2 = ee_oracle::ver::rc2();
    let mut im = functions(&ram, level, end);
    if level == 19 && !rc2 {
        let mut f = ee_jit::disc::front_functions(&ram, 0x15_ef00, 0x40_0000);
        im.fns.append(&mut f);
        im.fns.sort();
    }
    for s in ee_jit::translate::compile(&im, 3000, false).unwrap() {
        ee_oracle::rec::register(s);
    }
    let c = &mut m.cpu;
    c.mem.ram.copy_from_slice(&ram);
    c.stub_bits.fill(0);
    c.stubs.clear();
    c.cold = None;
    c.vsync_armed = false;
    let first = save(c);
    let table = ee_oracle::rec::Table::build(&c.mem, level);
    println!("level {level}: {} functions in use of {}", table.len(), im.fns.len());
    let mut table = Some(Box::new(table));
    let mut g = Rng(0x9876_5432_1abc_def1 ^ level as u64);
    let (mut good, mut bad, mut skipped, mut long) = (0, 0, 0, 0);
    let mut ram_i = vec![0u8; ram.len()];
    let quiet = std::panic::take_hook();
    std::panic::set_hook(Box::new(|_| {}));
    for _ in 0..rounds {
        for &(lo, hi) in &im.fns {
            if (lo..hi).contains(&im.vblank_wait) {
                continue;
            }
            let mut s = random(&mut g, &first, lo);
            (s.r[29], s.r[31]) = (0x01fe_0000, 0x10);
            let due = if g.next() & 1 == 0 { u64::MAX } else { s.icount + g.next() % 300 };
            let calm = |c: &mut Cpu| {
                (c.mem.due, c.mem.tick, c.mem.irq_dirty, c.mem.limit) = (due, u64::MAX, false, due);
            };
            load(c, &s);
            calm(c);
            c.rec = None;
            let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                for _ in 0..30000 {
                    let w = u32::from_le_bytes(c.mem.ram[(c.pc & 0x1ff_fffc) as usize..][..4].try_into().unwrap());
                    if c.stop.is_some() || !(0x10_0000..end).contains(&c.pc) || w >> 26 == 0 && matches!(w & 63, 12 | 13) || w >> 26 == 16 || c.pc == im.vblank_wait {
                        return false;
                    }
                    c.step();
                    if c.pc == 0x10 {
                        return c.stop.is_none();
                    }
                }
                false
            }));
            let i = save(c);
            let changed = c.mem.ram[0x10_0000..end as usize] != ram[0x10_0000..end as usize];
            let ok = matches!(r, Ok(true)) && !changed;
            if !ok {
                skipped += 1;
                c.mem.ram.copy_from_slice(&ram);
                continue;
            }
            ram_i.copy_from_slice(&c.mem.ram);
            c.mem.ram.copy_from_slice(&ram);
            load(c, &s);
            calm(c);
            c.rec = table.take();
            let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| c.call_dyn(lo, 0x10)));
            table = c.rec.take();
            let b = save(c);
            long += (i.icount - s.icount > 200) as usize;
            if r.is_ok() && b == i && c.mem.ram == ram_i {
                good += 1;
            } else {
                bad += 1;
                if bad <= 12 {
                    let d: Vec<String> = (0..34).filter(|&x| b.r[x] != i.r[x]).map(|x| format!("r{x} {:x}!={:x}", b.r[x], i.r[x]))
                        .chain((0..b.small.len()).filter(|&x| b.small[x] != i.small[x]).map(|x| format!("{} {:x}!={:x}", name(x), b.small[x], i.small[x]))).collect();
                    println!("{lo:08x} count {}!={} due {due:x} ram {}: {}", b.icount, i.icount, c.mem.ram == ram_i, d.join(", "));
                }
            }
            c.stop = None;
            c.mem.ram.copy_from_slice(&ram);
        }
    }
    std::panic::set_hook(quiet);
    println!("functions: same {good} ({long} long), different {bad}, not comparable {skipped}");
}

fn main() {
    if std::env::args().nth(4).is_some() {
        return calls(std::env::args().nth(1).unwrap().parse().unwrap(), std::env::args().nth(2).unwrap().parse().unwrap());
    }
    let a: Vec<String> = std::env::args().collect();
    let level: u32 = a[1].parse().unwrap();
    let rounds: usize = a.get(2).map_or(1, |x| x.parse().unwrap());
    let every: usize = a.get(3).map_or(1, |x| x.parse().unwrap());
    let iso = std::env::var("ORACLE_ISO").unwrap();
    let mut m = ee_oracle::Machine::cold(&iso, "stubs-none").unwrap();
    let (ram, end) = image(&iso, level);
    let rc2 = ee_oracle::ver::rc2();
    let t = std::time::Instant::now();
    let mut im = functions(&ram, level, end);
    if level == 19 && !rc2 {
        im.fns = ee_jit::disc::front_functions(&ram, 0x15_ef00, 0x40_0000);
    }
    let sets = ee_jit::translate::compile(&im, 12000, true).unwrap();
    println!("level {level}: {} functions in {} sets, {:?}", im.fns.len(), sets.len(), t.elapsed());
    let c = &mut m.cpu;
    c.mem.ram.copy_from_slice(&ram);
    c.stub_bits.fill(0);
    c.stubs.clear();
    c.cold = None;
    c.rec = None;
    c.vsync_armed = false;
    let first = save(c);
    let mut g = Rng(0x1234_5678_9abc_def1 ^ level as u64);
    let (mut good, mut bad, mut odd) = (0usize, 0usize, 0usize);
    let mut ops: BTreeMap<String, usize> = BTreeMap::new();
    let mut ram_b = vec![0u8; ram.len()];
    let quiet = std::panic::take_hook();
    std::panic::set_hook(Box::new(|_| {}));
    for _ in 0..rounds {
        for (k, (f, l)) in sets.iter().flat_map(|s| s.iter()).flat_map(|f| f.labels.iter().map(move |l| (f, *l))).enumerate() {
            let calls = (l..f.end).step_by(4).take(40).any(|a| matches!(im.word(a), w if w >> 26 == 0 && matches!(w & 63, 12 | 13) || w >> 26 == 16));
            // JITCHECK_FLOAT=1: only blocks with float, vector or 128-bit instructions
            let plain = std::env::var_os("JITCHECK_FLOAT").is_some() && !(l..f.end).step_by(4).take(8).any(|a| matches!(im.word(a) >> 26, 17 | 18 | 28));
            if plain || k % every != 0 || l == im.vblank_wait || calls {
                continue;
            }
            let s = random(&mut g, &first, l);
            let calm = |c: &mut Cpu| {
                (c.mem.due, c.mem.tick, c.mem.irq_dirty, c.mem.limit) = (u64::MAX, u64::MAX, false, u64::MAX);
            };
            // built code
            load(c, &s);
            calm(c);
            let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                (f.f)(unsafe { &mut *(&mut ***c as *mut Cpu as *mut Core) });
            }));
            let b = save(c);
            let stop_b = c.stop.take();
            ram_b.copy_from_slice(&c.mem.ram);
            c.mem.ram.copy_from_slice(&ram);
            // the interpreter, the same number of instructions
            load(c, &s);
            calm(c);
            let n = b.icount - s.icount;
            let q = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| c.run(n)));
            let i = save(c);
            let stop_i = c.stop.take();
            if r.is_err() || q.is_err() || stop_b.is_some() || stop_i.is_some() {
                odd += 1;
                c.mem.ram.copy_from_slice(&ram);
                continue;
            }
            let same = b == i && c.mem.ram == ram_b;
            if same && n > 0 {
                good += 1;
            } else {
                bad += 1;
                let mut d = Vec::new();
                for x in 0..34 {
                    if b.r[x] != i.r[x] {
                        d.push(format!("r{x} {:x}!={:x}", b.r[x], i.r[x]));
                    }
                }
                for x in 0..b.small.len() {
                    if b.small[x] != i.small[x] {
                        d.push(format!("{} {:x}!={:x}", name(x), b.small[x], i.small[x]));
                    }
                }
                if b.spr != i.spr { d.push("spr".into()); }
                if b.vu0d != i.vu0d { d.push("vu0d".into()); }
                if let Some(x) = (0..ram.len()).find(|&x| c.mem.ram[x] != ram_b[x]) { d.push(format!("ram {x:x}")); }
                if bad <= 12 {
                    println!("{l:08x} n={n}: {}", d.join(", "));
                    for x in 0..n.min(24) as u32 {
                        let w = im.word(l + 4 * x);
                        print!(" {w:08x}");
                    }
                    println!();
                }
                for x in 0..n as u32 {
                    let w = im.word(l + 4 * x);
                    let key = match w >> 26 { 0 => format!("0/{}", w & 63), 17 | 18 => format!("{}/{}/{}", w >> 26, w >> 21 & 31, w & 63), 28 => format!("28/{}/{}", w & 63, w >> 6 & 31), o => format!("{o}") };
                    *ops.entry(key).or_default() += 1;
                }
            }
            c.mem.ram.copy_from_slice(&ram);
        }
    }
    std::panic::set_hook(quiet);
    println!("same {good}, different {bad}, not comparable {odd}");
    let mut v: Vec<_> = ops.into_iter().collect();
    v.sort_by_key(|x| std::cmp::Reverse(x.1));
    println!("{:?}", &v[..v.len().min(12)]);
}
