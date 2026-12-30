//! A texture pack in one file, `levels.pack` in its textures folder, as the console's launcher writes it: a PS5 takes 5 ms to
//! make one file and more the more there are, minutes for the thousands of pictures of a pack. The pictures keep the paths they would have
//! as files of that folder; `read` and `head` look here first.
//!
//! The format: "ORPACK1\n"; the files, each at a multiple of 64; for each folder and file: folder? (u32), length of its path (u32),
//! place (u64), size (u64), path; at the end where that list begins (u64) and how many it has (u64). Little endian.
use std::collections::HashMap;
use std::fs::File;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};

pub const NAME: &str = "levels.pack";

#[derive(Clone)]
struct Place {
	file: Arc<File>,
	at: u64,
	size: u64,
}

fn places() -> &'static Mutex<HashMap<PathBuf, Place>> {
	static P: OnceLock<Mutex<HashMap<PathBuf, Place>>> = OnceLock::new();
	P.get_or_init(Default::default)
}

#[cfg(unix)]
fn read_at(f: &File, buf: &mut [u8], at: u64) -> io::Result<()> {
	std::os::unix::fs::FileExt::read_exact_at(f, buf, at)
}
#[cfg(not(unix))]
fn read_at(f: &File, buf: &mut [u8], at: u64) -> io::Result<()> {
	use std::io::{Read, Seek};
	let mut f = f.try_clone()?;
	f.seek(io::SeekFrom::Start(at))?;
	f.read_exact(buf)
}

fn list(f: &File) -> io::Result<Vec<(String, u64, u64)>> {
	let bad = || io::Error::new(io::ErrorKind::InvalidData, "damaged");
	let len = f.metadata()?.len();
	let mut head = [0u8; 8];
	read_at(f, &mut head, 0)?;
	if &head != b"ORPACK1\n" || len < 24 {
		return Err(bad());
	}
	let mut end = [0u8; 16];
	read_at(f, &mut end, len - 16)?;
	let u64_at = |b: &[u8], i: usize| u64::from_le_bytes(b[i..i + 8].try_into().unwrap());
	let (begin, n) = (u64_at(&end, 0), u64_at(&end, 8));
	if begin > len - 16 || len - 16 - begin > 256 << 20 {
		return Err(bad());
	}
	let mut b = vec![0u8; (len - 16 - begin) as usize];
	read_at(f, &mut b, begin)?;
	let (mut out, mut i) = (Vec::new(), 0usize);
	for _ in 0..n {
		let h = b.get(i..i + 24).ok_or_else(bad)?;
		let (dir, name_len) = (h[0] != 0, u32::from_le_bytes(h[4..8].try_into().unwrap()) as usize);
		let (at, size) = (u64_at(h, 8), u64_at(h, 16));
		let name = i.checked_add(24).and_then(|s| b.get(s..s.checked_add(name_len)?)).ok_or_else(bad)?;
		i += 24 + name_len;
		if !dir {
			if at.checked_add(size).is_none_or(|e| e > begin) {
				return Err(bad());
			}
			out.push((String::from_utf8_lossy(name).into_owned(), at, size));
		}
	}
	out.sort();
	Ok(out)
}

/// The paths of the pictures in `dir`'s one file, sorted, as if they were files below `dir`; empty when it has none.
pub fn open(dir: &Path) -> Vec<PathBuf> {
	let path = dir.join(NAME);
	let Ok(f) = File::open(&path) else { return Vec::new() };
	let files = match list(&f) {
		Ok(l) => l,
		Err(e) => {
			eprintln!("textures: {}: {e}", path.display());
			return Vec::new();
		}
	};
	let file = Arc::new(f);
	let mut p = places().lock().unwrap();
	files
		.into_iter()
		.map(|(name, at, size)| {
			let path = dir.join(name);
			p.insert(path.clone(), Place { file: file.clone(), at, size });
			path
		})
		.collect()
}

fn find(path: &Path) -> Option<Place> {
	places().lock().unwrap().get(path).cloned()
}

/// `std::fs::read` for a picture of a pack.
pub fn read(path: &Path) -> io::Result<Vec<u8>> {
	let Some(p) = find(path) else { return std::fs::read(path) };
	let mut b = vec![0u8; p.size as usize];
	read_at(&p.file, &mut b, p.at)?;
	Ok(b)
}

/// The first `n` bytes of a picture (fewer when it is shorter) and its size.
pub fn head(path: &Path, n: usize) -> io::Result<(Vec<u8>, u64)> {
	use std::io::Read;
	let mut b = Vec::with_capacity(n);
	let Some(p) = find(path) else {
		let f = File::open(path)?;
		let len = f.metadata()?.len();
		f.take(n as u64).read_to_end(&mut b)?;
		return Ok((b, len));
	};
	b.resize(p.size.min(n as u64) as usize, 0);
	read_at(&p.file, &mut b, p.at)?;
	Ok((b, p.size))
}
