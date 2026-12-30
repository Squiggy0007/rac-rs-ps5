//! [PS5 port] Keeps the game's sound on the game's own time. The driver's register writes are made in game time (240 ticks a second of
//! fields the game ran), the device plays in real time: while the game runs slow or stands still, a voice line that was started went on in
//! real time and was over before the picture was, and stayed ahead after every hitch. Here the sound waits for the game:
//! - in time (the usual case): the samples go through untouched;
//! - behind: a piece of what was just played (5 to 20 ms, chosen where the wave repeats itself) is played again, cross-faded, so the
//!   sound gets longer with its pitch unchanged;
//! - far behind (the game stands still): a short fade out, silence, and on from the same place with a fade in;
//! - too far ahead (fields caught up after a hitch): such a piece is left out.

use crate::spumix::{Frame, SpuVoices};
use std::collections::VecDeque;

/// Cross-fade, samples at 48 kHz (5 ms).
const FADE: usize = 240;
/// Shortest and longest piece repeated or left out.
const SHORT: usize = 240;
const LONG: usize = 960;
/// Played samples kept for repeating.
const KEEP: usize = LONG + 64;
/// Game time still to play below which a piece is repeated (fields come 800 samples at a time, up to 1920 ahead).
const LOW: i64 = 480;
/// ... and below which the sound stops and waits.
const STOP: i64 = -960;
/// Game time to play above which a piece is left out.
const HIGH: i64 = 3600;
/// New samples between two pieces.
const GAP: usize = 240;

#[derive(Default)]
pub struct SoundSync {
	/// The mix, oldest first; `r` = the next one to play. Samples from `r` on are made but not played.
	buf: Vec<[i32; 2]>,
	r: usize,
	/// A cross-fade being played.
	fade: VecDeque<[i32; 2]>,
	/// New samples played since the last piece.
	fresh: usize,
	/// 0 silent .. FADE full.
	gain: usize,
	stopped: bool,
	last: Frame,
	/// Pieces repeated, pieces left out, stops (tests, the log).
	pub counts: [u64; 3],
}

impl SoundSync {
	pub fn new() -> SoundSync {
		SoundSync { gain: FADE, ..Default::default() }
	}

	fn make(&mut self, spu: &mut SpuVoices, n: usize) {
		while self.buf.len() < self.r + n {
			self.last = spu.frame();
			self.buf.push(self.last.dry);
		}
	}

	/// The distance (SHORT..=LONG) at which the wave at `a` is most like the one `sign` * distance away.
	fn alike(&self, a: usize, back: bool, longest: usize) -> usize {
		let mono = |i: usize| (self.buf[i][0] + self.buf[i][1]) as f32;
		let (mut best, mut at) = (f32::MIN, longest);
		for d in (SHORT..=longest).step_by(4) {
			let b = if back { a - d } else { a + d };
			let (mut dot, mut e) = (0.0f32, 1.0f32);
			for k in (0..FADE).step_by(4) {
				let y = mono(b + k);
				dot += mono(a + k) * y;
				e += y * y;
			}
			let v = dot / e.sqrt();
			if v >= best {
				(best, at) = (v, d);
			}
		}
		at
	}

	fn splice(&mut self, to: usize) {
		for k in 0..FADE {
			let (a, b) = (self.buf[self.r + k], self.buf[to + k]);
			self.fade.push_back([0, 1].map(|c| (a[c] * (FADE - k) as i32 + b[c] * k as i32) / FADE as i32));
		}
		self.r = to + FADE;
		self.fresh = 0;
	}

	/// The next sample.
	pub fn frame(&mut self, spu: &mut SpuVoices) -> Frame {
		let Some((game, known)) = spu.leads() else {
			// not live, or the game has sent nothing yet
			return spu.frame();
		};
		let waiting = (self.buf.len() - self.r) as i64;
		if self.stopped && self.gain == 0 {
			if game + waiting < LOW + 960 {
				return Frame { dry: [0; 2], ..self.last };
			}
			self.stopped = false;
		}
		if self.fade.is_empty() && !self.stopped && self.gain == FADE {
			if game + waiting < STOP {
				self.stopped = true;
				self.counts[2] += 1;
			} else if self.r == self.buf.len() && game < LOW && self.fresh >= GAP && self.r >= KEEP {
				self.make(spu, FADE);
				let d = self.alike(self.r, true, LONG);
				self.splice(self.r - d);
				self.counts[0] += 1;
			} else if known + waiting > HIGH && self.fresh >= GAP {
				self.make(spu, LONG + FADE);
				let d = self.alike(self.r, false, LONG);
				self.splice(self.r + d);
				self.counts[1] += 1;
			}
		}
		let mut dry = match self.fade.pop_front() {
			Some(d) => d,
			None => {
				if self.r == self.buf.len() {
					self.make(spu, 1);
					self.fresh += 1;
				}
				self.r += 1;
				self.buf[self.r - 1]
			}
		};
		if self.stopped {
			self.gain -= 1;
		} else if self.gain < FADE {
			self.gain += 1;
		}
		if self.gain < FADE {
			dry = dry.map(|x| x * self.gain as i32 / FADE as i32);
		}
		if self.r > 8 * KEEP {
			let n = self.r - KEEP;
			self.buf.drain(..n);
			self.r = KEEP;
		}
		Frame { dry, ..self.last }
	}
}

#[cfg(test)]
mod tests {
	use super::*;
	use crate::spumix::Ev;
	use ee_oracle::snd989::voices::{Reg, SpuWrite};

	fn ev(tick: u32) -> Vec<Ev> {
		// a write that changes nothing heard
		vec![Ev { w: SpuWrite { tick, reg: Reg::Pitch, index: 40, value: 0x1000, bank: 0 }, bank: None, stream: None }]
	}

	/// Plays `secs` of real time with the game giving a field whenever `due(second)` says how many have run; the sound's distance behind
	/// the game (samples) at the end, and the counts.
	fn play(secs: f64, due: impl Fn(f64) -> f64) -> (i64, [u64; 3]) {
		let (mut spu, mut s) = (SpuVoices::new(0, true), SoundSync::new());
		let mut fields = 0u64;
		for n in 0..(secs * 48000.0) as u64 {
			if n % 256 == 0 {
				while (fields as f64) < due(n as f64 / 48000.0) {
					fields += 1;
					spu.push(ev((fields * 4) as u32));
				}
			}
			s.frame(&mut spu);
		}
		(spu.leads().unwrap().1 + (s.buf.len() - s.r) as i64, s.counts)
	}

	#[test]
	fn in_time_the_samples_are_untouched() {
		assert_eq!(play(20.0, |t| t * 60.0).1, [0; 3]);
		// 30 drawn frames a second hand over two fields at a time: one piece at the start at most
		assert!(play(20.0, |t| (t * 30.0).floor() * 2.0).1.iter().sum::<u64>() <= 3);
	}

	#[test]
	fn the_sound_follows_a_slow_game() {
		for rate in [28.0, 45.0, 55.0] {
			let (lead, c) = play(20.0, |t| t * rate);
			assert!((-1200..=2400).contains(&lead), "{rate}: {lead} {c:?}");
			assert!(c[0] > 20 && c[1] == 0, "{rate}: {c:?}");
			assert_eq!(c[2], 0, "{rate}: no stops {c:?}");
		}
	}

	/// Half a second without a field, then the lost time is gone (pace: more than 5 behind) or caught up at once.
	#[test]
	fn after_a_stop_it_is_in_step_again() {
		for lost in [30.0, 25.0] {
			let (lead, c) = play(10.0, |t| if t < 4.0 { t * 60.0 } else if t < 4.5 { 240.0 } else { t * 60.0 - lost });
			assert!((0..=4000).contains(&lead), "{lead} {c:?}");
			assert_eq!(c[2], 1, "{c:?}");
		}
	}

	/// A repeated piece of a tone neither clicks nor changes the pitch: no step larger than the tone's own.
	#[test]
	fn pieces_join_smoothly() {
		let mut s = SoundSync::new();
		s.buf = (0..KEEP + FADE).map(|i| [((i as f32 * 0.0576).sin() * 12000.0) as i32; 2]).collect();
		s.r = KEEP;
		let mut out: Vec<i32> = s.buf[..KEEP].iter().map(|x| x[0]).collect();
		let d = s.alike(s.r, true, LONG);
		s.splice(s.r - d);
		out.extend(s.fade.iter().map(|x| x[0]));
		out.extend(s.buf[s.r..].iter().map(|x| x[0]));
		let step = out.windows(2).map(|w| (w[1] - w[0]).abs()).max().unwrap();
		assert!(step < 760, "{step} at a distance of {d}");
	}
}
