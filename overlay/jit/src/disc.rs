//! The code images on the player's disc. SPDX-License-Identifier: GPL-3.0-or-later
use crate::translate::Image;
use std::io::{Read, Seek, SeekFrom};

const RAM: usize = 32 << 20;
/// Where the level's code replaces the front end's.
const LEVEL_CODE: u32 = 0x15_ef00;
/// Function addresses of the USA disc (addresses only).
static USA: &str = include_str!("../fns_usa.txt");

pub(crate) fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}

const SERIAL: &str = "SCUS_971.99";

/// The boot program of the disc image, `name`.
fn boot_file(iso: &str, name: &str) -> Option<Vec<u8>> {
    let mut f = std::fs::File::open(iso).ok()?;
    let mut rd = |at: u64, n: usize| {
        let mut v = vec![0; n];
        f.seek(SeekFrom::Start(at)).and_then(|_| f.read_exact(&mut v)).ok().map(|()| v)
    };
    let pvd = rd(16 * 2048, 2048)?;
    let dir = rd(u32_at(&pvd, 158)? as u64 * 2048, u32_at(&pvd, 166)? as usize)?;
    let mut o = 0;
    while o + 33 < dir.len() {
        let n = dir[o] as usize;
        if n == 0 {
            o = (o / 2048 + 1) * 2048;
            continue;
        }
        if dir[o + 33..o + 33 + dir[o + 32] as usize].starts_with(name.as_bytes()) {
            return rd(u32_at(&dir, o + 2)? as u64 * 2048, u32_at(&dir, o + 10)? as usize);
        }
        o += n;
    }
    None
}

/// RAM with the boot program alone.
pub fn boot_image(iso: &str, serial: &str) -> Option<Vec<u8>> {
    let elf = boot_file(iso, serial)?;
    let mut ram = vec![0u8; RAM];
    let (ph, n) = (u32_at(&elf, 28)? as usize, u16::from_le_bytes(elf.get(44..46)?.try_into().ok()?) as usize);
    for i in 0..n {
        let o = ph + 32 * i;
        if u32_at(&elf, o)? == 1 {
            let (off, va, size) = (u32_at(&elf, o + 4)? as usize, u32_at(&elf, o + 8)? as usize, u32_at(&elf, o + 16)? as usize);
            ram.get_mut(va..va + size)?.copy_from_slice(elf.get(off..off + size)?);
        }
    }
    Some(ram)
}

/// RAM right after level `level` was loaded: the boot program and the level's code.
pub fn image(iso: &str, level: u32) -> Option<Vec<u8>> {
    let mut ram = boot_image(iso, SERIAL)?;
    ram[LEVEL_CODE as usize..].fill(0);
    let (lo, code) = ee_oracle::isolvl::overlay_image(level)?;
    ram.get_mut(*lo as usize..*lo as usize + code.len())?.copy_from_slice(code);
    Some(ram)
}

/// The functions of an image of the USA disc: the boot program's and level `level`'s.
pub fn usa(ram: &[u8], level: u32) -> Image<'_> {
    usa_part(ram, Some(level), true)
}

fn usa_part(ram: &[u8], level: Option<u32>, boot: bool) -> Image<'_> {
    let hex = |s: &str| u32::from_str_radix(s, 16).unwrap();
    let mut fns: Vec<(u32, u32)> = USA.lines().filter(|l| !l.starts_with('#')).filter_map(|l| {
        let mut w = l.split(' ');
        let (a, b, k) = (w.next()?, w.next()?, w.next()?);
        (if k == "b" { boot } else { level.is_some() && k.parse().ok() == level }).then(|| (hex(a), hex(b)))
    }).collect();
    fns.sort_unstable();
    let a = &ee_oracle::ver::RC1_ADDRS;
    // stubs.txt, and the pad read
    let stops = [0x12_4da0, 0x11_b1c8, 0x11_b3b8, 0x11_aff8, a.pad_read].into_iter().collect();
    Image { ram, fns, stops, vblank_wait: a.vblank_wait, code_hi: 0x40_0000 }
}

/// Functions of the front end that must stay with the interpreter: the game hooks them there (recgen_iso.py `FRONT_HOOKS`).
const HOOKED: [(u32, u32, u64); 6] = [
    (0x23_9d70, 0x23_9e18, 0x356d_e756_ae3b_5214), (0x23_a3b8, 0x23_a460, 0x00ae_5136_0805_9d46), (0x1f_da50, 0x1f_da90, 0x3a37_4b65_5554_81c1),
    (0x1f_dd10, 0x1f_dd50, 0x2858_bfe8_ef53_8d11), (0x1f_6270, 0x1f_62ec, 0x8235_b535_0495_27a9), (0x1f_6530, 0x1f_65ac, 0xb504_6549_2e14_7129),
];
/// The set-up of the title's Options list, found by its code (value, mask).
const TITLE: [(u32, u32); 11] = [
    (0x3c02_0000, 0xffff_0000), (0x8c42_0000, 0xffff_0000), (0x5040_0004, !0), (0x3c02_0000, 0xffff_0000), (0x3c02_0000, 0xffff_0000), (0x1000_0002, !0),
    (0x2442_0000, 0xffff_0000), (0x2442_0000, 0xffff_0000), (0xac82_0034, !0), (0x03e0_0008, !0), (0x0000_102d, !0),
];

/// The front end (title and menus) as the boot program brings it (`again` false), or as the game loads it later.
/// The RAM image and the functions in it.
pub fn front(iso: &str, again: bool) -> Option<(Vec<u8>, Vec<(u32, u32)>)> {
    let mut f = std::fs::File::open(iso).ok()?;
    let mut rd = |at: u64, n: usize| {
        let mut v = vec![0; n];
        f.seek(SeekFrom::Start(at)).and_then(|_| f.read_exact(&mut v)).ok().map(|()| v)
    };
    let toc = rd(1500 * 2048, 0x2960)?;
    let data = rd(u32_at(&toc, 0x4f8)? as u64 * 2048, u32_at(&toc, 0x4fc)? as usize * 2048)?;
    let mut ram = boot_image(iso, SERIAL)?;
    let end = ram.iter().rposition(|&b| b != 0)? as u32 & !3;
    if again {
        ram[LEVEL_CODE as usize..].fill(0);
    }
    let (mut p, mut lo, mut hi) = (0, 0, 0);
    while p + 16 <= data.len() {
        let (load, size, entry) = (u32_at(&data, p)?, u32_at(&data, p + 4)?, u32_at(&data, p + 12)?);
        if !(0x10_0000..0x200_0000).contains(&load) || load + size > 0x200_0000 {
            break;
        }
        if again {
            ram[load as usize..(load + size) as usize].copy_from_slice(data.get(p + 16..p + 16 + size as usize)?);
        }
        if (load..load + size).contains(&entry) {
            (lo, hi) = (load, load + size);
        }
        p += 16 + size as usize;
    }
    if hi == 0 {
        return None;
    }
    if !again {
        hi = end.min(0x40_0000);
    }
    let fns = front_functions(&ram, lo, hi);
    Some((ram, fns))
}

pub fn front_functions(ram: &[u8], lo: u32, hi: u32) -> Vec<(u32, u32)> {
    let im = usa_part(ram, None, true);
    let hooked = |a: u32, b: u32| {
        HOOKED.iter().any(|&(x, y, h)| (a..b).contains(&x) && im.hash(x, y) == h)
            || (a..b.saturating_sub(40)).step_by(4).any(|x| TITLE.iter().enumerate().all(|(k, t)| im.word(x + 4 * k as u32) & t.1 == t.0))
    };
    let mut fns = crate::scan::functions(ram, lo, hi, &im.fns);
    fns.retain(|&(a, b)| !hooked(a, b));
    fns
}

static ISO: std::sync::OnceLock<String> = std::sync::OnceLock::new();

/// Small sets: one changed word leaves out only its set.
const PART: u32 = 3000;

enum Job {
    Boot,
    Level(u32),
    Front(bool),
}

fn build_one(iso: &str, j: Job) -> Result<usize, String> {
    let (tag, sets) = match j {
        Job::Boot => {
            let ram = boot_image(iso, SERIAL).ok_or("no boot program on the disc")?;
            (None, crate::translate::compile(&usa_part(&ram, None, true), PART, false)?)
        }
        Job::Level(l) => {
            let ram = image(iso, l).ok_or(format!("level {l} cannot be read"))?;
            (Some(l), crate::translate::compile(&usa_part(&ram, Some(l), false), PART, false)?)
        }
        Job::Front(again) => {
            let (ram, fns) = front(iso, again).ok_or("the front end cannot be read")?;
            let mut im = usa_part(&ram, None, false);
            im.fns = fns;
            (Some(ee_oracle::rec::FRONT_LEVEL + again as u32), crate::translate::compile(&im, PART, false)?)
        }
    };
    let n = sets.iter().map(|s| s.len()).sum();
    for s in sets {
        match tag {
            Some(l) => ee_oracle::rec::register_level(l, s),
            None => ee_oracle::rec::register(s),
        }
    }
    Ok(n)
}

pub(crate) fn say(what: &str, t: std::time::Instant, r: Result<usize, String>) {
    let mb = crate::translate::BUILT.load(std::sync::atomic::Ordering::Relaxed) as f32 / 1048576.0;
    match r {
        Ok(n) => eprintln!("jit: {what}: {n} functions in {} ms ({mb:.1} MB of code so far)", t.elapsed().as_millis()),
        Err(e) => eprintln!("jit: {what}: not built ({e}); the interpreter runs it"),
    }
}

/// A level's code is built when the level is first loaded.
fn level_wanted(level: u32) {
    static HAVE: std::sync::Mutex<u32> = std::sync::Mutex::new(0);
    let mut have = HAVE.lock().unwrap();
    if level > 18 || *have & 1 << level != 0 {
        return;
    }
    *have |= 1 << level;
    let t = std::time::Instant::now();
    say(&format!("level {level}"), t, build_one(ISO.get().unwrap(), Job::Level(level)));
}

/// Before the game starts: builds the code that every level uses and the menus', from the player's disc.
pub fn start(iso: &str) {
    if ISO.set(iso.into()).is_err() {
        return;
    }
    if !std::env::var("RAC_JIT_SKIP").is_ok_and(|v| v.contains("vector")) {
        crate::vu0::start();
    }
    // RAC_JIT_SKIP=menus,boot,levels (tests): these stay with the interpreter
    let skip = std::env::var("RAC_JIT_SKIP").unwrap_or_default();
    std::thread::scope(|s| {
        for (what, j) in [("boot program", Job::Boot), ("menus", Job::Front(false)), ("menus, loaded again", Job::Front(true))] {
            if skip.split(',').any(|k| !k.is_empty() && what.starts_with(k)) {
                continue;
            }
            let _ = std::thread::Builder::new().stack_size(8 << 20).spawn_scoped(s, move || {
                let t = std::time::Instant::now();
                say(what, t, build_one(iso, j));
            });
        }
    });
    if !skip.contains("levels") {
        let _ = ee_oracle::rec::BEFORE_BUILD.set(level_wanted);
    }
}
