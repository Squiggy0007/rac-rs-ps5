//! Builds x86-64 code from the disc's own code on the machine that runs the game. SPDX-License-Identifier: GPL-3.0-or-later
pub mod asm;
pub mod translate;
pub mod disc;
pub mod disc2;
pub mod mem;
pub mod probe;
pub mod scan;
pub mod vu0;
