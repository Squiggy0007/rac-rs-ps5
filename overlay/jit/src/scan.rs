//! Finds the functions in code that no list covers (the front end: title and menus). A flow scan, as tools/recgen_iso.py
//! `discover_holes` does it: wrong bounds only cost speed, never a wrong result. SPDX-License-Identifier: GPL-3.0-or-later
use crate::translate::{Kind, kind, target};
use std::collections::{BTreeSet, HashSet};

pub(crate) fn valid(op: u32) -> bool {
    if op == 0xcdcd_cdcd {
        return false;
    }
    let (o, rs, rt, f) = (op >> 26, op >> 21 & 31, op >> 16 & 31, op & 63);
    match o {
        0 => match f {
            8 => op & 0x001f_ffc0 == 0 && rs != 0,
            9 => op & 0x001f_07c0 == 0,
            0 | 2..=4 | 6 | 7 | 10..=13 | 15..=20 | 22..=27 | 32..=52 | 54 | 56 | 58..=60 | 62 | 63 => true,
            _ => false,
        },
        1 => matches!(rt, 0..=3 | 8..=12 | 14 | 16..=19 | 24 | 25),
        16 => matches!(rs, 0 | 4 | 8 | 16),
        17 => matches!(rs, 0 | 2 | 4 | 6 | 8 | 16 | 20),
        18 => matches!(rs, 0 | 1 | 2 | 4 | 5 | 6 | 8) || rs >= 16,
        2..=15 | 20..=28 | 30..=47 | 49 | 51 | 54 | 55 | 57 | 62 | 63 => true,
        _ => false,
    }
}

struct Scan<'a> {
    ram: &'a [u8],
    lo: u32,
    hi: u32,
}
impl Scan<'_> {
    fn word(&self, a: u32) -> u32 {
        self.ram.get(a as usize..a as usize + 4).map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap()))
    }
    /// All code reached from `s`: (addresses, calls into the window, has a computed jump). None: not code.
    fn flow(&self, s: u32) -> Option<(BTreeSet<u32>, BTreeSet<u32>, bool)> {
        let inside = |a: u32| (self.lo..self.hi).contains(&a);
        let (mut seen, mut calls, mut computed) = (BTreeSet::new(), BTreeSet::new(), false);
        let mut todo = vec![s];
        while let Some(mut pc) = todo.pop() {
            while !seen.contains(&pc) {
                let op = self.word(pc);
                if !inside(pc) || pc & 3 != 0 || !valid(op) {
                    return None;
                }
                // blank words: hand-written code pads with a few, a long run is no code
                if op == 0 && (pc == s || (1..32).all(|i| self.word(pc + 4 * i) == 0)) {
                    return None;
                }
                seen.insert(pc);
                if seen.len() > 8192 {
                    return None;
                }
                if kind(op) != Kind::Branch {
                    if op >> 26 == 16 && op & 63 == 24 {
                        break;
                    }
                    pc += 4;
                    continue;
                }
                let d = self.word(pc + 4);
                if !inside(pc + 4) || !valid(d) || kind(d) == Kind::Branch {
                    return None;
                }
                seen.insert(pc + 4);
                let (o, rs, rt) = (op >> 26, op >> 21 & 31, op >> 16 & 31);
                if o == 0 {
                    if op & 63 == 9 {
                        pc += 8;
                        continue;
                    }
                    computed |= rs != 31;
                    break;
                }
                let t = target(op, pc).unwrap();
                if o == 2 || o == 3 {
                    if !(0x10_0000..0x40_0000).contains(&t) {
                        return None;
                    }
                    if o == 3 {
                        if inside(t) {
                            calls.insert(t);
                        }
                        pc += 8;
                    } else if inside(t) {
                        pc = t;
                    } else {
                        break;
                    }
                    continue;
                }
                if !inside(t) {
                    return None;
                }
                let link = o == 1 && rt >= 16;
                let always = matches!(o, 4 | 20) && rs == rt || matches!(o, 6 | 22) && rs == 0 || o == 1 && rs == 0 && matches!(rt, 1 | 3 | 17 | 19);
                todo.push(t);
                if always && !link {
                    break;
                }
                pc += 8;
            }
        }
        Some((seen, calls, computed))
    }
}

/// The functions in `lo..hi`; `listed` are the known ones outside it, whose calls lead in.
pub fn functions(ram: &[u8], lo: u32, hi: u32, listed: &[(u32, u32)]) -> Vec<(u32, u32)> {
    let s = Scan { ram, lo, hi };
    let inside = |a: u32| (lo..hi).contains(&a) && a & 3 == 0;
    let mut hard = BTreeSet::new();
    for &(a, b, own) in listed.iter().map(|&(a, b)| (a, b, false)).chain([(lo, hi, true)]).collect::<Vec<_>>().iter() {
        for pc in (a..b).step_by(4) {
            let op = s.word(pc);
            if kind(op) == Kind::Branch {
                if let Some(t) = target(op, pc) && inside(t) && (!own || op >> 26 == 3) {
                    hard.insert(t);
                }
            } else if op >> 26 == 15 {
                for q in (pc + 4..(pc + 36).min(b)).step_by(4) {
                    let w = s.word(q);
                    if matches!(w >> 26, 9 | 13) && w >> 21 & 31 == op >> 16 & 31 {
                        let v = if w >> 26 == 9 { (op << 16).wrapping_add(w as i16 as i32 as u32) } else { op << 16 | w & 0xffff };
                        if inside(v) {
                            hard.insert(v);
                        }
                        break;
                    }
                }
            }
        }
    }
    let soft: BTreeSet<u32> = ram.chunks_exact(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).filter(|&w| inside(w)).collect();
    let (mut starts, mut visited, mut done) = (BTreeSet::new(), HashSet::new(), HashSet::new());
    let mut ext: Vec<(u32, u32)> = Vec::new();
    let first = (lo..hi).step_by(4).find(|&a| !matches!(s.word(a), 0 | 0xcdcd_cdcd)).unwrap_or(hi);
    let mut queue: std::collections::VecDeque<u32> = std::iter::once(first).chain(hard.iter().copied()).collect();
    while let Some(a) = queue.pop_front() {
        if visited.contains(&a) {
            starts.insert(a);
            continue;
        }
        if !done.insert(a) {
            continue;
        }
        let Some((mut seen, mut calls, computed)) = s.flow(a) else { continue };
        if computed {
            // code pointers inside the extent are a switch's cases
            let mut top = *seen.last().unwrap() + 4;
            loop {
                let mut grew = false;
                for &p in soft.range(a + 4..top.max(a + 4)).copied().collect::<Vec<_>>().iter() {
                    if p < top && !seen.contains(&p) && let Some((s2, c2, _)) = s.flow(p) {
                        seen.extend(s2);
                        calls.extend(c2);
                        top = top.max(*seen.last().unwrap() + 4);
                        grew = true;
                    }
                }
                if !grew {
                    break;
                }
            }
        }
        starts.insert(a);
        ext.push((a, *seen.last().unwrap() + 4));
        visited.extend(seen);
        queue.extend(calls);
    }
    for &p in &soft {
        if done.contains(&p) {
            continue;
        }
        if visited.contains(&p) {
            if s.word(p - 8) == 0x03e0_0008 {
                starts.insert(p);
            }
        } else if let Some((seen, _, _)) = s.flow(p) {
            done.insert(p);
            starts.insert(p);
            ext.push((p, *seen.last().unwrap() + 4));
            visited.extend(seen);
        }
    }
    ext.sort_unstable();
    let mut whole: Vec<(u32, u32)> = Vec::new();
    for (a, b) in ext {
        match whole.last_mut() {
            Some(l) if a < l.1 => l.1 = l.1.max(b),
            _ => whole.push((a, b)),
        }
    }
    let mut out = Vec::new();
    for (a, b) in whole {
        // a start never falls between a branch and its delay slot
        let mut cut: Vec<u32> = std::iter::once(a).chain(starts.range(a + 4..b).copied().filter(|&x| kind(s.word(x - 4)) != Kind::Branch)).collect();
        cut.push(b);
        out.extend(cut.windows(2).filter(|w| w[1] > w[0]).map(|w| (w[0], w[1])));
    }
    out
}
