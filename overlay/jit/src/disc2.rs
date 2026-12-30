//! Going Commando (SCUS-97268 v2.00): its code from the player's disc, as `disc` does it for the first game. The disc's layout and
//! what must stay out of compiled code are tools/recgen_iso.py's of rac-rs2 (`iso_level_section`, `split_reach`, `hidden_splits`,
//! `split_extend`, `call_holes`). SPDX-License-Identifier: GPL-3.0-or-later
use crate::disc::u32_at;
use crate::scan::valid;
use crate::translate::{Image, Kind, compile, kind, target};
use ee_oracle::mem::Mem;
use ee_oracle::rec::{GAME2_FRONT, GAME2_LEVEL};
use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::sync::atomic::{AtomicU32, Ordering::Relaxed};

const SERIAL: &str = "SCUS_972.68";
/// The boot program's own code ends here; from here on each level's code replaces the front end's.
const LEVEL_CODE: u32 = 0x26_e780;
/// The list calls the front end in the boot program level 27.
const FRONT: u32 = 27;
/// Function addresses (addresses only).
static USA: &str = include_str!("../fns2_usa.txt");

/// RAM right after level `level` was loaded: the boot program and the level's code. The end of the code.
pub fn image(iso: &str, level: u32) -> Option<(Vec<u8>, u32)> {
    let mut ram = crate::disc::boot_image(iso, SERIAL)?;
    if level == FRONT {
        return Some((ram, 0x46_0000));
    }
    ram[LEVEL_CODE as usize..].fill(0);
    let code = level_code(iso, level)?;
    // records: address, size, flags, entry point, then the data; the one with the entry point is the code
    let (mut p, mut hi) = (0, 0x46_0000);
    while p < code.len() {
        let (load, size, entry) = (u32_at(&code, p)?, u32_at(&code, p + 4)?, u32_at(&code, p + 12)?);
        ram.get_mut(load as usize..load as usize + size as usize)?.copy_from_slice(code.get(p + 16..p + 16 + size as usize)?);
        if (load..load + size).contains(&entry) {
            hi = hi.max((load + size + 3) & !3);
        }
        p += 16 + size as usize;
    }
    Some((ram, hi))
}

/// A level's code records. The game finds its levels through RC2.HDR (sector 1001), which holds a copy of every level file's header:
/// 0x60 bytes, sector, and from +0x10 on pairs of sectors from there, in the order of the levels (the 22nd calls itself 30); the first pair is the block whose part 0 is the code.
fn level_code(iso: &str, level: u32) -> Option<Vec<u8>> {
    use std::io::{Read, Seek, SeekFrom};
    let mut f = std::fs::File::open(iso).ok()?;
    let mut rd = |at: u64, n: usize| {
        let mut v = vec![0; n];
        f.seek(SeekFrom::Start(at)).and_then(|_| f.read_exact(&mut v)).ok().map(|()| v)
    };
    let toc = rd(1001 * 2048, 200 * 2048)?;
    let h = toc.chunks_exact(2048).filter(|h| u32_at(h, 0) == Some(0x60) && u32_at(h, 4).is_some_and(|s| s > 1200)).nth(level as usize)?;
    let at = (u32_at(h, 4)? as u64 + u32_at(h, 0x10)? as u64) * 2048;
    let head = rd(at, 8)?;
    let (off, size) = (u32_at(&head, 0)?, u32_at(&head, 4)? as usize);
    if size > u32_at(h, 0x14)? as usize * 2048 {
        return None;
    }
    let v = rd(at + off as u64, size)?;
    if v.starts_with(b"WAD") { ee_oracle::wad::decompress(&v).ok() } else { Some(v) }
}

fn addresses(rules: &str, column: usize) -> impl Iterator<Item = u32> + '_ {
    rules.lines().filter(|l| !l.starts_with('#')).filter_map(move |l| u32::from_str_radix(l.split_whitespace().nth(column)?, 16).ok())
}

/// The functions of an image: the boot program's and level `level`'s, cut and completed as recgen_iso.py does it.
pub fn usa(ram: &[u8], level: u32, code_hi: u32) -> Image<'_> {
    let hex = |s: &str| u32::from_str_radix(s, 16).unwrap();
    let mut fns: Vec<(u32, u32)> = USA.lines().filter(|l| !l.starts_with('#')).filter_map(|l| {
        let mut w = l.split(' ');
        let (a, b, k) = (w.next()?, w.next()?, w.next()?);
        (k == "b" || k.parse() == Ok(level)).then(|| (hex(a), hex(b)))
    }).collect();
    fns.sort_unstable();
    // The pad read and stubs.txt; a cold-boot rule at a function's entry runs from the compiled entry too, any other must be seen.
    let a = &ee_oracle::rc2::ADDRS_USA;
    let mut stops: HashSet<u32> = addresses(ee_oracle::rc2::STUBS, 0).chain([a.pad_read]).collect();
    stops.extend(addresses(ee_oracle::rc2::HOOKS_USA, 1).filter(|h| fns.binary_search_by_key(h, |f| f.0).is_err()));
    let mut im = Image { ram, fns, stops, vblank_wait: a.vblank_wait, code_hi };
    hidden_splits(&mut im);
    complete(&mut im);
    im
}

/// What one function's own flow reaches from `lo`; `None`: not all of it is code from `lo` on, or too much.
fn reach(im: &Image, entries: &BTreeSet<u32>, lo: u32, hi: u32) -> Option<BTreeSet<u32>> {
    let other = |a: u32| im.stops.contains(&a) || entries.contains(&a) && !(lo..hi).contains(&a);
    let (mut seen, mut todo) = (BTreeSet::new(), vec![lo]);
    while let Some(mut pc) = todo.pop() {
        while !seen.contains(&pc) && (pc == lo || !other(pc)) {
            let op = im.word(pc);
            if pc < lo || pc & 3 != 0 || !valid(op) {
                return None;
            }
            seen.insert(pc);
            if seen.len() > 0x4000 {
                return None;
            }
            if kind(op) != Kind::Branch {
                if op >> 26 == 16 && op & 63 == 24 {
                    break;
                }
                pc += 4;
                continue;
            }
            let d = im.word(pc + 4);
            if !valid(d) || kind(d) == Kind::Branch {
                return None;
            }
            if other(pc + 4) {
                break;
            }
            seen.insert(pc + 4);
            let (o, rs, rt) = (op >> 26, op >> 21 & 31, op >> 16 & 31);
            match o {
                0 if op & 63 == 9 => pc += 8,
                0 => break,
                2 => pc = target(op, pc)?,
                3 => pc += 8,
                1 if rt >= 16 => pc += 8,
                _ => {
                    todo.push(target(op, pc)?);
                    if matches!(o, 4 | 20) && rs == rt || matches!(o, 6 | 22) && rs == 0 || o == 1 && rs == 0 && matches!(rt, 1 | 3) {
                        break;
                    }
                    pc += 8;
                }
            }
        }
    }
    Some(seen)
}

/// Every address a listed function calls.
fn called(im: &Image) -> BTreeSet<u32> {
    let mut t = BTreeSet::new();
    for &(lo, hi) in &im.fns {
        t.extend((lo..hi).step_by(4).filter_map(|pc| {
            let op = im.word(pc);
            (op >> 26 == 3 || op >> 26 == 1 && matches!(op >> 16 & 31, 16..=19)).then(|| target(op, pc)).flatten()
        }));
    }
    t.retain(|a| a & 3 == 0 && !im.stops.contains(a));
    t
}

/// A listed range that holds more than one function is cut where another one, called from somewhere, begins behind a return.
fn hidden_splits(im: &mut Image) {
    let entries: BTreeSet<u32> = im.fns.iter().map(|f| f.0).collect();
    let targets = called(im);
    let after_return = |t: u32, lo: u32| {
        (0..7).map(|pad| t.wrapping_sub(8 + 4 * pad)).take_while(|&p| p >= lo && p < t && (p + 8..t).step_by(4).all(|a| im.word(a) == 0)).any(|p| im.word(p) == 0x03e0_0008)
    };
    let mut out = Vec::new();
    for (k, &(lo, hi)) in im.fns.iter().enumerate() {
        let mut from = lo;
        for &t in targets.range(lo + 4..hi.max(lo + 4)) {
            // inside this range alone
            let alone = !im.fns[..k].iter().rev().take(64).any(|f| f.1 > t) && im.fns.get(k + 1).is_none_or(|n| n.0 >= t);
            if entries.contains(&t) || !alone || !after_return(t, from) {
                continue;
            }
            let switch = (from..t).step_by(4).any(|a| im.word(a) & 0xfc00_003f == 8 && im.word(a) >> 21 & 31 != 31);
            if !switch && reach(im, &entries, from, hi).is_some_and(|r| r.last().unwrap() + 4 <= t) {
                out.push((from, t));
                from = t;
            }
        }
        out.push((from, hi));
    }
    im.fns = out;
}

/// The listed code as ranges without gaps.
struct Listed(BTreeMap<u32, u32>);
impl Listed {
    fn new(fns: &[(u32, u32)]) -> Listed {
        let mut m: BTreeMap<u32, u32> = BTreeMap::new();
        for &(a, b) in fns {
            match m.last_entry() {
                Some(mut l) if a <= *l.get() => *l.get_mut() = b.max(*l.get()),
                _ => drop(m.insert(a, b)),
            }
        }
        Listed(m)
    }
    fn has(&self, a: u32) -> bool {
        self.0.range(..=a).next_back().is_some_and(|l| a < *l.1)
    }
}

/// Functions the list cut short get the rest of their flow, and functions it lacks but which are called are added, both only when
/// every word of them is listed code or on that flow: a word the running game changes would leave out its whole set. A range ends
/// at the next listed function, where the flow goes on in that one's own code, after its hooks.
fn complete(im: &mut Image) {
    let listed = Listed::new(&im.fns);
    let entries: BTreeSet<u32> = im.fns.iter().map(|f| f.0).collect();
    let fits = |lo: u32, hi: u32, r: &BTreeSet<u32>| {
        let end = r.last().unwrap() + 4;
        (end >= hi && end - hi <= 0x4000 && !(lo < LEVEL_CODE && LEVEL_CODE < end) && end <= im.code_hi && (hi..end).step_by(4).all(|a| listed.has(a) || r.contains(&a))).then_some(end)
    };
    let next = |hi: u32, end: u32| entries.range(hi..end).next().copied().unwrap_or(end);
    let mut fns: Vec<(u32, u32)> = im.fns.iter().map(|&(lo, hi)| {
        (lo, reach(im, &entries, lo, hi).and_then(|r| fits(lo, hi, &r)).map_or(hi, |end| next(hi, end)))
    }).collect();
    let holes: Vec<u32> = called(im).into_iter().filter(|&t| (0x10_0000..im.code_hi).contains(&t) && !listed.has(t) && im.word(t) != 0).collect();
    let all: BTreeSet<u32> = entries.iter().chain(&holes).copied().collect();
    for t in holes {
        let Some(r) = reach(im, &all, t, t + 4) else { continue };
        let Some(end) = fits(t, t + 4, &r) else { continue };
        let blank = r.iter().any(|&a| !listed.has(a) && (0..6).all(|i| im.word(a + 4 * i) == 0));
        if !blank {
            fns.push((t, all.range(t + 4..end).next().copied().unwrap_or(end)));
        }
    }
    fns.sort_unstable();
    im.fns = fns;
}

// ---- in the running game

/// Small sets: one changed word leaves out only its set.
const PART: u32 = 3000;
static ISO: std::sync::OnceLock<String> = std::sync::OnceLock::new();
/// The levels whose code is made, or being made.
static HAVE: AtomicU32 = AtomicU32::new(0);

fn build(iso: &str, level: u32) -> Result<usize, String> {
    let (ram, hi) = image(iso, level).ok_or("it cannot be read")?;
    let mut im = usa(&ram, level, hi);
    let mut n = 0;
    // the front end's image is the boot program's too
    let (boot, own): (Vec<_>, Vec<_>) = std::mem::take(&mut im.fns).into_iter().partition(|f| f.0 < LEVEL_CODE);
    for (fns, tag) in [(boot, None), (own, Some(GAME2_LEVEL + level))] {
        if fns.is_empty() || tag.is_none() && level != FRONT {
            continue;
        }
        im.fns = fns;
        for s in compile(&im, PART, false)? {
            n += s.len();
            match tag {
                Some(t) => ee_oracle::rec::register_level(t, s),
                None => ee_oracle::rec::register(s),
            }
        }
    }
    Ok(n)
}

fn on_a_thread(what: String, f: impl FnOnce() -> Result<usize, String> + Send + 'static) {
    let _ = std::thread::Builder::new().name("jit".into()).stack_size(8 << 20).spawn(move || {
        let t = std::time::Instant::now();
        crate::disc::say(&what, t, f());
    });
}

/// Makes a level's code beside the game, which goes on with the interpreter until it is ready (`Table::behind`).
fn want(level: u32) {
    if level < FRONT && HAVE.fetch_or(1 << level, Relaxed) & 1 << level == 0 {
        on_a_thread(format!("level {level}"), move || build(ISO.get().unwrap(), level));
    }
}

/// At every vblank: the level the game is in and the one it goes to, and the front end it loads after Quit Game.
fn field(mem: &Mem) {
    for l in &ee_oracle::rec::near(mem)[..2] {
        want(l.wrapping_sub(GAME2_LEVEL));
    }
    static SEEN: AtomicU32 = AtomicU32::new(0);
    if SEEN.load(Relaxed) < 30 && ee_oracle::rc2::front_copy(mem) {
        // half a second after it came, all of it is there
        if SEEN.fetch_add(1, Relaxed) == 29 {
            let ram = mem.ram.to_vec();
            on_a_thread("menus, loaded again".into(), move || {
                let fns = front_copy(&ram);
                let mut im = usa(&ram, FRONT, 0x40_0000);
                im.fns = fns;
                let sets = compile(&im, PART, false)?;
                let n = sets.iter().map(|s| s.len()).sum();
                sets.into_iter().for_each(|s| ee_oracle::rec::register_level(GAME2_FRONT, s));
                Ok(n)
            });
        }
    }
}

/// The functions of the front end loaded after Quit Game, which no list covers: it is the boot program's (its code up to 0x352ce4)
/// linked about 0x5310 lower. Its movie player is the host's (rac-rs/src/rac2/movie_overlay.rs `hook_front`): never compiled.
pub fn front_copy(ram: &[u8]) -> Vec<(u32, u32)> {
    let boot: Vec<(u32, u32)> = usa(ram, u32::MAX, LEVEL_CODE).fns;
    let mut fns = crate::scan::functions(ram, LEVEL_CODE, 0x34_e000, &boot);
    fns.retain(|&(a, b)| !(a..b).contains(&ee_oracle::rc2::FRONT_COPY_USA.0));
    fns
}

/// Before the game starts: the code every level uses and the menus', from the player's disc; the first level's beside it.
pub fn start(iso: &str) {
    if ISO.set(iso.into()).is_err() {
        return;
    }
    // RAC_JIT_SKIP=vector,boot,levels (tests): these stay with the interpreter
    let skip = std::env::var("RAC_JIT_SKIP").unwrap_or_default();
    if !skip.contains("vector") {
        crate::vu0::start();
    }
    if !skip.contains("boot") {
        let t = std::time::Instant::now();
        crate::disc::say("boot program and menus", t, build(iso, FRONT));
    }
    if !skip.contains("levels") {
        want(0);
        let _ = ee_oracle::rec::EACH_FIELD.set(field);
    }
}
