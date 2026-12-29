//! Stand-in: no native VU0 half (the loop never runs with the stand-in EE half either).
#![allow(dead_code)]
use std::arch::x86_64::*;
pub type V = __m128i;
pub struct Res { pub fu: V, pub fm: u32, pub park: usize, pub pairs: u64, pub ok: bool }
pub unsafe fn resume(park: usize, _n: usize, _w: &mut [V; 32], _dm: *mut u8, _vi: &mut [u32; 32], _acc: &mut V) -> Res {
    Res { fu: std::mem::zeroed(), fm: 0, park, pairs: 0, ok: false }
}
pub const VI02_WAITS: [usize; 4] = [usize::MAX; 4];
