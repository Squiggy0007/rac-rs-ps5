//! Stub (tools/skinff_ee.py --stub): no one-joint vertex loop of R&C2 here. Do not edit.
#![allow(unused_variables, dead_code, clippy::all)]
use super::*;
type St = super::St<Regs>;
pub const PASS_INSNS: u64 = 1;
pub const PASS_STORES: usize = 0;
pub const LOOP_END: u32 = 0;
pub const BLOCKS: [u32; 5] = [0; 5];

pub struct Regs;
impl Regs {
    #[inline(always)]
    pub fn load(_r: &[u128; 32]) -> Regs { Regs }
    #[inline(always)]
    pub fn store(&self, _r: &mut [u128; 32]) {}
}
pub fn block_0(_st: &mut St) -> (bool, u64, u32) { (true, 0, 0) }
pub fn block_1(_st: &mut St) -> (bool, u64, u32) { (true, 0, 0) }
pub fn block_2(_st: &mut St) -> (bool, u64, u32) { (true, 0, 0) }
pub fn block_3(_st: &mut St) -> (bool, u64, u32) { (true, 0, 0) }
pub fn block_4(_st: &mut St) -> (bool, u64, u32) { (true, 0, 0) }
