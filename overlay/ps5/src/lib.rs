//! The PS5 start of rac-rs: folders, controller, then the game's own `main`.
#[cfg(target_vendor = "sie")]
mod random;

use rac_engine::input::pad::{self, XRaw};
use std::ffi::{CString, c_char, c_int};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

#[cfg(not(feature = "game2"))]
mod game {
	/// Settings, saves, mods and logs of this game.
	pub const DATA: &str = "/data/rac-ps5";
	pub const NAME: &str = "Ratchet & Clank (2002)";
	/// The disc image's size: US v1.00.
	pub const DISC: u64 = 4_214_095_872;
	pub use ee_jit::disc::start as compile;
	pub use rac_game::{main, set_register};
}
#[cfg(feature = "game2")]
mod game {
	pub const DATA: &str = "/data/rac-ps5/rac2";
	pub const NAME: &str = "Going Commando";
	/// US v2.00.
	pub const DISC: u64 = 3_824_615_424;
	pub use ee_jit::disc2::start as compile;
	pub use rac2::{main, set_register};
}
use game::DATA;

#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Sample {
	buttons: u32,
	sticks: [u8; 4],
	triggers: [u8; 2],
	touch_count: u8,
	touch_id: u8,
	touch: [u16; 2],
	connected: i32,
}

unsafe extern "C" {
	fn ps5_log(msg: *const c_char);
	fn ps5_thread_altstack();
	fn ps5_notify(msg: *const c_char);
	fn ps5_pad_init(detail: *mut i32) -> c_int;
	fn ps5_pad_open(detail: *mut i32) -> c_int;
	fn ps5_pad_read(out: *mut Sample) -> c_int;
}

static PAD: Mutex<Option<XRaw>> = Mutex::new(None);
static CONNECTED: AtomicBool = AtomicBool::new(false);

/// A line in start.txt (written even if the game's own log is not open yet).
fn step(s: &str) {
	if let Ok(c) = CString::new(s) {
		unsafe { ps5_log(c.as_ptr()) }
	}
}

fn notify(s: &str) {
	step(s);
	if let Ok(c) = CString::new(s) {
		unsafe { ps5_notify(c.as_ptr()) }
	}
}

/// The console's sample as the XInput report the game's own pad code reads (Cross = A, Circle = B, Square = X, Triangle = Y,
/// Options = Start, a press of the touchpad = Back / Select).
fn to_xinput(s: &Sample) -> XRaw {
	const MAP: [(u32, u16); 13] = [
		(0x10, 1), (0x40, 2), (0x80, 4), (0x20, 8), (0x8, 0x10), (0x10_0000, 0x20), (0x2, 0x40),
		(0x4, 0x80), (0x400, 0x100), (0x800, 0x200), (0x4000, 0x1000), (0x2000, 0x2000), (0x8000, 0x4000),
	];
	let mut buttons = MAP.iter().filter(|m| s.buttons & m.0 != 0).fold(0, |b, m| b | m.1);
	if s.buttons & 0x1000 != 0 {
		buttons |= 0x8000;
	}
	// 0..255 with 128 at rest; the console counts down as positive, XInput up
	let x = |v: u8| ((v as i32 - 128) * 257).clamp(-32768, 32767) as i16;
	let y = |v: u8| ((128 - v as i32) * 257).clamp(-32768, 32767) as i16;
	XRaw { buttons, lt: s.triggers[0], rt: s.triggers[1], lx: x(s.sticks[0]), ly: y(s.sticks[1]), rx: x(s.sticks[2]), ry: y(s.sticks[3]) }
}

fn start_pad() {
	pad::set_hid_reader(|| PAD.lock().ok().and_then(|p| *p), || CONNECTED.load(Ordering::Relaxed));
	let _ = std::thread::Builder::new().name("controller".into()).spawn(|| {
		let mut detail = 0;
		eprintln!("pad: init {} (0x{detail:08x})", unsafe { ps5_pad_init(&mut detail) });
		while unsafe { ps5_pad_open(&mut detail) } != 0 {
			std::thread::sleep(Duration::from_millis(250));
		}
		loop {
			let mut s = Sample::default();
			if unsafe { ps5_pad_read(&mut s) } == 1 {
				// The top bit: the system has the controller (the PS menu is open); the game sees nothing pressed.
				let taken = s.connected == 0 || s.buttons & 0x8000_0000 != 0;
				CONNECTED.store(s.connected != 0, Ordering::Relaxed);
				if let Ok(mut p) = PAD.lock() {
					*p = Some(if taken { XRaw::default() } else { to_xinput(&s) });
				}
			}
			std::thread::sleep(Duration::from_millis(2));
		}
	});
}

/// The graphics library's own messages, into the same log.
struct Messages;
impl log::Log for Messages {
	fn enabled(&self, m: &log::Metadata) -> bool {
		m.level() <= log::Level::Warn || (m.level() == log::Level::Debug && m.target().starts_with("wgpu_hal::vulkan::instance"))
	}
	fn log(&self, r: &log::Record) {
		if self.enabled(r.metadata()) {
			eprintln!("[{} {}] {}", r.level(), r.target(), r.args());
		}
	}
	fn flush(&self) {}
}
static MESSAGES: Messages = Messages;

/// The player's Ratchet & Clank disc image (US v1.00, told by its size): in this app's folder, or where OpenRAC keeps its discs.
fn find_iso() -> Result<PathBuf, String> {
	// the one the launcher chose
	if let Some(p) = std::env::var_os("ORACLE_ISO").map(PathBuf::from).filter(|p| p.is_file()) {
		return Ok(p);
	}
	let mut seen = String::new();
	for dir in [DATA, "/data/rac-ps5", "/data/rac-ps5/iso", "/data/openrac/iso", "/data/openrac"] {
		let mut v: Vec<_> = std::fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.path())
			.filter(|p| p.extension().is_some_and(|x| x.eq_ignore_ascii_case("iso"))).collect();
		v.sort();
		for p in v {
			let n = std::fs::metadata(&p).map_or(0, |m| m.len());
			if n == game::DISC {
				return Ok(p);
			}
			seen += &format!("{} ({n} bytes); ", p.display());
		}
	}
	Err(seen)
}

/// The game asks for its compiled code: built here, on the console, from the player's disc.
fn build_code() {
	if std::env::var("RAC_PS5_JIT").is_ok_and(|v| v == "0") {
		return;
	}
	if let Ok(iso) = std::env::var("ORACLE_ISO") {
		game::compile(&iso);
	}
}

/// The console's first thread has a small, fixed stack; the game gets one of its own.
#[unsafe(no_mangle)]
pub extern "C" fn rac_ps5_main() -> c_int {
	match std::thread::Builder::new().name("main".into()).stack_size(64 << 20).spawn(|| {
		unsafe { ps5_thread_altstack() };
		step("game thread up");
		start()
	}) {
		Ok(t) => t.join().unwrap_or(4),
		Err(e) => {
			notify(&format!("No game thread: {e}"));
			5
		}
	}
}

fn start() -> c_int {
	let data = Path::new(DATA);
	let player = data.join("player");
	let mods = data.join("mods");
	for d in [&player, &mods] {
		if let Err(e) = std::fs::create_dir_all(d) {
			notify(&format!("Cannot make {}: {e}", d.display()));
			return 1;
		}
	}
	step("folders ready");
	let iso = match find_iso() {
		Ok(p) => p,
		Err(seen) => {
			step(&format!("disc images seen: {seen}"));
			notify(&format!("No US disc image of {} found. Copy the .iso to /data/rac-ps5/iso", game::NAME));
			return 1;
		}
	};
	let set = |k: &str, v: &str| {
		// SAFETY: called before any thread starts.
		if std::env::var_os(k).is_none() { unsafe { std::env::set_var(k, v) } }
	};
	let iso = iso.to_string_lossy().into_owned();
	step(&format!("disc image: {iso} ({} bytes)", std::fs::metadata(&iso).map_or(0, |m| m.len())));
	set("ORACLE_ISO", &iso);
	#[cfg(feature = "game2")]
	set("RAC2_ISO", &iso);
	set("ORACLE_STUBS", "/app0/stubs.txt");
	set("RAC_PLAYER_DIR", &player.to_string_lossy());
	set("RAC_MODS_DIR", &mods.to_string_lossy());
	set("RAC_PS5_HEIGHT", "2160");
	set("RAC_GSCAP_GPU", "1"); // the menus and the HUD on the GPU: on the CPU the pause menu ran at 40 fps
	set("RUST_BACKTRACE", "0");
	set("RAC_FPS_METER", "log"); // test builds: the frame rate on the screen and in stderr.txt
	step(&format!("processors for the game: {}", std::thread::available_parallelism().map_or(0, |n| n.get())));
	// Handing frames to the driver on a thread of their own. RAC-RS does it on NVIDIA only, for a trouble with Windows' windows; here
	// the main thread stood still for it 6 to 10 ms of a 23 ms frame.
	set("RAC_PRESENT_THREAD", "1");
	set("RAC_PRESENT_LOG", "1");
	// The HUD and menus are drawn on the GPU too, behind the frame before in the same queue: a frame that wanted its own field's HUD
	// stood still until the GPU was done with that frame. It takes the HUD of one field ago (17 ms), which is ready.
	set("RAC_RETAIL_OV_DELAY", "1");
	// reading the game's state on a helper from the start: the automatic trial fell into a quiet moment and chose the slower way
	set("RAC_SNAP_PAR", "1");
	// a texture pack's pictures
	set("RAC_TEXPACK_THREADS", "5");
	set("RAC_PERF_LOG", "1");
	// where the time goes, into stderr.txt: the CPU every second
	// (not the GPU: RAC_GPU_PASSES=300 in env.txt; its read-back stood in the main thread's way for 5 ms a frame)
	set("RAC_GPU_LAPS", "0");
	set("RAC_FRAME_PROFILE", "1");
	set("RAC_PS5_ARGS", &["view", &iso, "0", "--retail-cold", "--modern-cam"].join("\u{1f}"));
	// settings for tests, one NAME=value per line
	if let Ok(t) = std::fs::read_to_string(data.join("env.txt")) {
		for (k, v) in t.lines().filter_map(|l| l.split_once('=')) {
			unsafe { std::env::set_var(k.trim(), v.trim()) }
		}
	}
	let _ = log::set_logger(&MESSAGES).map(|()| log::set_max_level(log::LevelFilter::Debug));
	eprintln!("error output works");
	step("settings ready");
	// The game leaves emulated code by unwinding whenever new code is loaded: check that it works here before relying on it.
	let caught = std::panic::catch_unwind(|| std::panic::resume_unwind(Box::new(42u32))).err().and_then(|p| p.downcast::<u32>().ok());
	step(if caught.is_some_and(|v| *v == 42) { "unwinding: works" } else { "unwinding: BROKEN" });
	start_pad();
	step("controller thread started; the game takes over (see stderr.txt)");
	game::set_register(build_code);
	// The outcome is in the game's log; ExitCode has no public number.
	let _ = game::main();
	0
}
