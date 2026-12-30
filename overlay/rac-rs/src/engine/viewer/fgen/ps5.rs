//! [PS5] Frame generation: AMD FSR 3.1's (linked into the app), without AMD's replacement swapchain, which needs a second queue and
//! threads of its own. While it is on, every pass draws into our own window-size picture (`Core::back`). At the frame's end the
//! in-between picture is made from this frame and the last, and a thread shows both through wgpu's surface, evenly spaced (`Pacer`). While it is off nothing here runs.
//! The per-frame inputs are the ones fgen/frame.rs gives on Windows. Hooks: present.rs (`State`, `Frame`), frame.rs, choice.rs.

use super::ffx_fg_abi as fga;
use crate::viewer::Gpu;
use crate::viewer::upscale::{ffx, ffx_abi as abi};
use std::ffi::c_void;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::{Duration, Instant};

// SDK 1.1.4's (ffx_framegeneration.h): the 2.x kit ffx_fg_abi.rs follows has another prepare call.
const PREPARE: u64 = fga::EFFECT_FG | 0x04;
const PREPARE_CAMERA: u64 = fga::EFFECT_FG | 0x0a;
/// The app shows the pictures itself.
const NO_SWAPCHAIN: u32 = 1 << 3;
/// Pictures the driver may queue while generation is on (one on screen, two frames' pairs), and wgpu's word for it.
const LATENCY: u32 = 4;
const GEN_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

/// `ffxDispatchDescFrameGenerationPrepare`.
#[repr(C)]
struct Prepare {
	header: abi::Header,
	frame_id: u64,
	flags: u32,
	command_list: *mut c_void,
	render_size: abi::Dim,
	jitter_offset: abi::Coords,
	motion_vector_scale: abi::Coords,
	frame_time_delta: f32,
	unused_reset: bool,
	camera_near: f32,
	camera_far: f32,
	camera_fov_angle_vertical: f32,
	view_space_to_meters_factor: f32,
	depth: abi::Resource,
	motion_vectors: abi::Resource,
}

/// `ffxDispatchDescFrameGenerationPrepareCameraInfo`.
#[repr(C)]
struct PrepareCamera {
	header: abi::Header,
	position: [f32; 3],
	up: [f32; 3],
	right: [f32; 3],
	forward: [f32; 3],
}

/// `ffxDispatchDescFrameGeneration`.
#[repr(C)]
struct Generate {
	header: abi::Header,
	command_list: *mut c_void,
	present_color: abi::Resource,
	outputs: [abi::Resource; 4],
	num_generated_frames: u32,
	reset: bool,
	transfer_function: u32,
	min_max_luminance: [f32; 2],
	generation_rect: fga::Rect,
	frame_id: u64,
}

/// The sizes and places AMD's compiler gives these (checked against its headers in ps5port/fsr/layout.cpp).
const _: () = {
	use std::mem::offset_of;
	assert!(size_of::<Prepare>() == 184 && size_of::<PrepareCamera>() == 64 && size_of::<Generate>() == 312);
	assert!(size_of::<fga::ConfigureFg>() == 144 && size_of::<fga::CreateFg>() == 40);
	assert!(size_of::<abi::DispatchUpscale>() == 432 && size_of::<abi::CreateUpscale>() == 48 && size_of::<abi::Resource>() == 48 && size_of::<abi::BackendVk>() == 40);
	assert!(offset_of!(Prepare, command_list) == 32 && offset_of!(Prepare, frame_time_delta) == 64 && offset_of!(Prepare, depth) == 88);
	assert!(offset_of!(Generate, outputs) == 72 && offset_of!(Generate, num_generated_frames) == 264 && offset_of!(Generate, min_max_luminance) == 276 && offset_of!(Generate, frame_id) == 304);
	assert!(offset_of!(fga::ConfigureFg, hudless_color) == 64 && offset_of!(fga::ConfigureFg, flags) == 112 && offset_of!(fga::ConfigureFg, generation_rect) == 120 && offset_of!(fga::ConfigureFg, frame_id) == 136);
	assert!( abi::CREATE_UPSCALE == 0x10000 && abi::DISPATCH_UPSCALE == 0x10001 && fga::CREATE_FG == 0x20001 && fga::CONFIGURE_FG == 0x20002 && fga::DISPATCH_FG == 0x20003);
};

/// The camera and sizes of a frame.
#[derive(Clone, Copy)]
pub(super) struct PrepIn {
	pub render: (u32, u32),
	pub jitter: [f32; 2],
	pub reset: bool,
	pub far: f32,
	pub fov_y: f32,
	pub eye: [f32; 3],
	pub fwd: [f32; 3],
	pub up: [f32; 3],
}

/// A frame whose inputs are recorded: its in-between picture can be made at its end.
struct Ready {
	id: u64,
	reset: bool,
	/// Its picture without the HUD (None: the whole picture counts as the scene).
	hudless: Option<wgpu::Texture>,
}

/// Everything generation needs while it is on.
pub(super) struct Core {
	device: wgpu::Device,
	fns: ffx::Fns,
	ctx: abi::Context,
	pub(super) size: (u32, u32),
	/// The largest render size the context is made for.
	render: (u32, u32),
	format: wgpu::TextureFormat,
	/// What the game draws into, the scene without the HUD (when the upscaler's own picture is not that), and the in-between picture.
	pub(super) back: [wgpu::Texture; SLOTS],
	pub(super) hudless: wgpu::Texture,
	to_hudless: wgpu::util::TextureBlitter,
	pub(super) gen_tex: [wgpu::Texture; SLOTS],
	/// `gen_tex` was written by a pass of wgpu's: it does not know of AMD's writes and blanks a picture it thinks unwritten.
	written: [bool; SLOTS],
	next_id: u64,
	/// Of the frame in each slot.
	ready: [Option<Ready>; SLOTS],
	/// The last frame shown had its inputs: the history fits the next one.
	history: bool,
	clock: Option<Instant>,
	errors: u32,
	/// The surface changed under us: configure again before the next frame.
	stale: bool,
	/// (since, rendered, shown) for the log.
	count: (Option<Instant>, u32, u32),
	pacer: Pacer,
	/// The slot the frame in the making draws into (the render thread's).
	slot: usize,
	/// Frames handed out whose in-between picture is not made yet.
	making: Arc<Open>,
	/// The smoothed time between frames, ms.
	every: f32,
	last: Option<Instant>,
}

/// Frames in the making, waiting and on their way to the screen: each has pictures of its own.
const SLOTS: usize = 3;

/// Shows the pictures on a thread of its own: a frame's in-between picture, then the frame, handed to the display one right after the other
/// as soon as the GPU has the frame's work. The display shows each for at least one refresh, which is what spaces them; nothing here
/// sleeps. (Build 20 spaced them by hand from the time between frames as this thread saw it, which its own sleeps made longer: every
/// frame took longer than the last until 19 a second were left.)
struct Pacer {
	jobs: std::sync::mpsc::Sender<Job>,
	/// Frames handed over and not shown yet.
	open: Arc<Open>,
	stale: Arc<AtomicBool>,
	shown: Arc<std::sync::atomic::AtomicU32>,
}

struct Job {
	surf: Arc<wgpu::Surface<'static>>,
	queue: wgpu::Queue,
	/// The in-between picture and for how many refreshes.
	between: Option<(wgpu::Texture, u32)>,
	frame: wgpu::Texture,
	given: Instant,
}

/// A number of frames under way.
#[derive(Default)]
struct Open(Mutex<usize>, std::sync::Condvar);

impl Open {
	fn add(&self) {
		*self.0.lock().unwrap_or_else(|e| e.into_inner()) += 1;
	}
	fn done(&self) {
		*self.0.lock().unwrap_or_else(|e| e.into_inner()) -= 1;
		self.1.notify_all();
	}
	/// Waits until at most `most` are left.
	fn wait(&self, most: usize) {
		let g = self.0.lock().unwrap_or_else(|e| e.into_inner());
		let _ = self.1.wait_timeout_while(g, Duration::from_millis(500), |n| *n > most);
	}
}

impl Pacer {
	fn new(device: &wgpu::Device, format: wgpu::TextureFormat) -> Pacer {
		let (jobs, todo) = std::sync::mpsc::channel::<Job>();
		let (open, stale, shown) = (Arc::new(Open::default()), Arc::new(AtomicBool::new(false)), Arc::new(std::sync::atomic::AtomicU32::new(0)));
		let (device, o, s, n) = (device.clone(), open.clone(), stale.clone(), shown.clone());
		let r = std::thread::Builder::new().name("fgen show".into()).spawn(move || {
			let blit = wgpu::util::TextureBlitter::new(&device, format);
			// (frames, waiting for a free picture, handing over, whole job) for the log
			let mut t = (0u32, 0.0f32, 0.0f32, 0.0f32);
			let ms = |a: Instant| a.elapsed().as_secs_f32() * 1000.0;
			for j in todo {
				let mut show = |tex: &wgpu::Texture, second: i32| {
					use wgpu::CurrentSurfaceTexture as C;
					let t0 = Instant::now();
					let f = match j.surf.get_current_texture() {
						C::Success(f) | C::Suboptimal(f) => f,
						C::Outdated | C::Lost => return s.store(true, Ordering::Release),
						_ => return,
					};
					t.1 += ms(t0);
					let t0 = Instant::now();
					let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("fgen show") });
					blit.copy(&device, &mut enc, &tex.create_view(&Default::default()), &f.texture.create_view(&Default::default()));
					j.queue.submit([enc.finish()]);
					// SAFETY: hands over a number.
					unsafe { ps5_flip_next(second) };
					j.queue.present(f);
					t.2 += ms(t0);
					n.fetch_add(1, Ordering::Relaxed);
				};
				if let Some((b, times)) = &j.between {
					for _ in 0..*times {
						show(b, 0);
					}
				}
				show(&j.frame, j.between.is_some() as i32);
				o.done();
				t.3 += ms(j.given);
				t.0 += 1;
				if t.0 == 200 {
					eprintln!("fgen: showing a frame: {:.2} ms for free pictures, {:.2} ms handing over, {:.2} ms in all", t.1 / 200.0, t.2 / 200.0, t.3 / 200.0);
					t = (0, 0.0, 0.0, 0.0);
				}
			}
		});
		if let Err(e) = r {
			eprintln!("fgen: no thread to show the pictures: {e}");
		}
		Pacer { jobs, open, stale, shown }
	}

	fn give(&self, j: Job) {
		self.open.add();
		if self.jobs.send(j).is_err() {
			self.open.done();
		}
	}
}

// SAFETY: the context is only used under the mutex around `Core`.
unsafe impl Send for Core {}

fn vk_image(t: &wgpu::Texture) -> Option<*mut c_void> {
	// SAFETY: a VkImage is a 64-bit handle; it lives as long as `t`.
	unsafe { t.as_hal::<wgpu::hal::api::Vulkan>() }.map(|h| unsafe { std::mem::transmute_copy::<_, u64>(&h.raw_handle()) } as usize as *mut c_void)
}

fn resource(t: &wgpu::Texture, usage: u32, state: u32) -> Option<abi::Resource> {
	Some(ffx::texture(vk_image(t)?, t.format(), (t.width(), t.height()), usage, state))
}

fn read(t: &wgpu::Texture) -> Option<abi::Resource> {
	resource(t, abi::USAGE_READ_ONLY, abi::STATE_PIXEL_COMPUTE_READ)
}

fn moves(enc: &mut wgpu::CommandEncoder, list: &[(&wgpu::Texture, wgpu::TextureUses)]) {
	enc.transition_resources(std::iter::empty(), list.iter().map(|&(texture, state)| wgpu::TextureTransition { texture, selector: None, state }));
}

fn cross(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
	[a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

fn norm(v: [f32; 3]) -> [f32; 3] {
	let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
	if l > 1e-9 { [v[0] / l, v[1] / l, v[2] / l] } else { [0.0, 0.0, 1.0] }
}

impl Core {
	pub(super) fn new(device: &wgpu::Device, size: (u32, u32), render: (u32, u32), format: wgpu::TextureFormat) -> Result<Core, String> {
		let (backend, dev) = ffx::device_handles(device).ok_or("no Vulkan device")?;
		let (_, fns) = ffx::load(&ffx::exe_dir()?, backend)?;
		let dim = abi::Dim { width: size.0, height: size.1 };
		let mut be = ffx::BackendDesc::of(backend, &dev);
		let mut create = fga::CreateFg { header: abi::Header::of(fga::CREATE_FG), flags: 0, display_size: dim, max_render_size: abi::Dim { width: render.0, height: render.1 }, back_buffer_format: ffx::surface_format(format) };
		// The picture without the HUD is the upscaler's (its channels in another order than the window's): AMD's code keeps last
		// frame's as a plain copy, so it has to know.
		let mut hud = fga::HeaderU32 { header: abi::Header::of(fga::CREATE_FG_HUDLESS), value: ffx::surface_format(GEN_FORMAT) };
		hud.header.next = be.header();
		create.header.next = &mut hud.header;
		let mut ctx: abi::Context = std::ptr::null_mut();
		// SAFETY: the three descriptions live across the call.
		let rc = unsafe { (fns.create)(&mut ctx, &mut create.header, std::ptr::null()) };
		if rc != abi::RETURN_OK || ctx.is_null() {
			return Err(format!("ffxCreateContext (frame generation) return code {rc}"));
		}
		let tex = |label, format, usage| device.create_texture(&wgpu::TextureDescriptor { label: Some(label), size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 }, mip_level_count: 1, sample_count: 1, dimension: wgpu::TextureDimension::D2, format, usage, view_formats: &[] });
		use wgpu::TextureUsages as U;
		let drawn = U::RENDER_ATTACHMENT | U::TEXTURE_BINDING | U::COPY_SRC | U::COPY_DST;
		Ok(Core {
			device: device.clone(),
			fns,
			ctx,
			size,
			render,
			format,
			back: std::array::from_fn(|_| tex("fgen picture", format, drawn)),
			hudless: tex("fgen hudless", GEN_FORMAT, drawn),
			to_hudless: wgpu::util::TextureBlitter::new(device, GEN_FORMAT),
			gen_tex: std::array::from_fn(|_| tex("fgen in-between", GEN_FORMAT, U::STORAGE_BINDING | U::RENDER_ATTACHMENT | U::TEXTURE_BINDING | U::COPY_SRC)),
			written: [false; SLOTS],
			next_id: 1,
			ready: std::array::from_fn(|_| None),
			history: false,
			clock: None,
			errors: 0,
			stale: false,
			count: (None, 0, 0),
			pacer: Pacer::new(device, format),
			slot: 0,
			making: Arc::default(),
			every: 0.0,
			last: None,
		})
	}

	/// Records a frame's inputs into a command buffer of their own. `depth` and `motion` are at the render size.
	pub(super) fn prepare(&mut self, enc: &mut wgpu::CommandEncoder, depth: &wgpu::Texture, motion: &wgpu::Texture, hudless: Option<wgpu::Texture>, p: &PrepIn) -> Option<wgpu::CommandBuffer> {
		let uses = wgpu::TextureUses::RESOURCE;
		moves(enc, &[(depth, uses), (motion, uses)]);
		let now = Instant::now();
		let ms = self.clock.replace(now).map_or(1000.0 / 60.0, |t| ((now - t).as_secs_f32() * 1000.0).clamp(1.0, 200.0));
		let right = norm(cross(p.fwd, p.up));
		let id = self.next_id;
		let mut cam = PrepareCamera { header: abi::Header::of(PREPARE_CAMERA), position: p.eye, up: norm(cross(right, p.fwd)), right, forward: norm(p.fwd) };
		let mut d = Prepare {
			header: abi::Header::of(PREPARE),
			frame_id: id,
			flags: 0,
			command_list: std::ptr::null_mut(),
			render_size: abi::Dim { width: p.render.0, height: p.render.1 },
			jitter_offset: abi::Coords { x: p.jitter[0], y: p.jitter[1] },
			// the vectors are in units of the picture: times its size = pixels
			motion_vector_scale: abi::Coords { x: p.render.0 as f32, y: p.render.1 as f32 },
			frame_time_delta: ms,
			unused_reset: p.reset,
			camera_near: crate::viewer::projection::RETAIL_NEAR,
			camera_far: p.far,
			camera_fov_angle_vertical: p.fov_y,
			view_space_to_meters_factor: 1.0,
			depth: read(depth)?,
			motion_vectors: read(motion)?,
		};
		d.header.next = &mut cam.header;
		let raw = self.record("prepare", &mut |s, cmd| {
			d.command_list = cmd;
			// SAFETY: `d`, `cam` and the textures live across the call; `cmd` is open.
			unsafe { (s.fns.dispatch)(&mut s.ctx, &d.header) }
		})?;
		self.next_id += 1;
		self.ready[self.slot] = Some(Ready { id, reset: p.reset || !self.history, hudless });
		Some(raw)
	}

	/// Makes the in-between picture of the frame in `back` and the one before it. False: not this time.
	pub(super) fn generate(&mut self, q: &wgpu::Queue, n: usize) -> bool {
		let Some(r) = self.ready[n].take() else {
			self.history = false;
			return false;
		};
		let (sampled, written) = (wgpu::TextureUses::RESOURCE, wgpu::TextureUses::STORAGE_READ_WRITE);
		let mut enc = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("fgen inputs") });
		if !std::mem::replace(&mut self.written[n], true) {
			let view = self.gen_tex[n].create_view(&Default::default());
			let att = wgpu::RenderPassColorAttachment { view: &view, depth_slice: None, resolve_target: None, ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store } };
			drop(enc.begin_render_pass(&wgpu::RenderPassDescriptor { label: Some("fgen first write"), color_attachments: &[Some(att)], ..Default::default() }));
		}
		let scene = r.hudless.unwrap_or_else(|| {
			// none: the whole picture, in the format AMD's code was told
			self.to_hudless.copy(&self.device, &mut enc, &self.back[n].create_view(&Default::default()), &self.hudless.create_view(&Default::default()));
			self.hudless.clone()
		});
		moves(&mut enc, &[(&self.back[n], sampled), (&scene, sampled), (&self.gen_tex[n], written)]);
		let (Some(back), Some(hudless), Some(out)) = (read(&self.back[n]), read(&scene), resource(&self.gen_tex[n], abi::USAGE_UAV, abi::STATE_UNORDERED_ACCESS)) else { return false };
		let rect = fga::Rect { left: 0, top: 0, width: self.size.0 as i32, height: self.size.1 as i32 };
		let none = abi::Resource::none();
		let c = fga::ConfigureFg {
			header: abi::Header::of(fga::CONFIGURE_FG),
			swap_chain: std::ptr::null_mut(),
			present_callback: None,
			present_callback_user: std::ptr::null_mut(),
			fg_callback: None,
			fg_callback_user: std::ptr::null_mut(),
			enabled: true,
			allow_async_workloads: false,
			hudless_color: hudless,
			flags: NO_SWAPCHAIN,
			only_present_generated: false,
			generation_rect: rect,
			frame_id: r.id,
		};
		// SAFETY: `c` lives across the call.
		let rc = unsafe { (self.fns.configure)(&mut self.ctx, &c.header) };
		if rc != abi::RETURN_OK {
			self.error("configure", rc);
			return false;
		}
		let mut d = Generate {
			header: abi::Header::of(fga::DISPATCH_FG),
			command_list: std::ptr::null_mut(),
			present_color: back,
			outputs: [out, none, none, none],
			num_generated_frames: 1,
			reset: r.reset,
			transfer_function: 0,
			min_max_luminance: [0.0, 1000.0],
			generation_rect: rect,
			frame_id: r.id,
		};
		let Some(raw) = self.record("generate", &mut |s, cmd| {
			d.command_list = cmd;
			// SAFETY: as in `prepare`.
			unsafe { (s.fns.dispatch)(&mut s.ctx, &d.header) }
		}) else {
			return false;
		};
		q.submit([enc.finish(), raw]);
		self.errors = 0;
		// Right after a cut there is nothing to blend with: the frame is shown alone.
		std::mem::replace(&mut self.history, true) && !r.reset
	}

	/// Runs `f` on a fresh command buffer that holds nothing else (wgpu 30 allows no mixing).
	fn record(&mut self, what: &str, f: &mut dyn FnMut(&mut Core, *mut c_void) -> u32) -> Option<wgpu::CommandBuffer> {
		let mut raw = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("fgen") });
		// SAFETY: the encoder is only used through this.
		let rc = unsafe { raw.as_hal_mut::<wgpu::hal::api::Vulkan, _, _>(|e| e.map_or(u32::MAX, |e| f(self, std::mem::transmute_copy::<_, *mut c_void>(&e.raw_handle())))) };
		if rc != abi::RETURN_OK {
			self.error(what, rc);
			return None;
		}
		Some(raw.finish())
	}

	fn error(&mut self, what: &str, rc: u32) {
		self.errors += 1;
		self.history = false;
		if self.errors == 1 {
			eprintln!("fgen: {what} failed: return code {rc:#x}");
		}
	}

	/// The frame's end, after its submit: the in-between picture is made, and both go to the thread that shows them.
	fn present(&mut self, surf: &Arc<wgpu::Surface<'static>>, q: &wgpu::Queue, n: usize) {
		let between = self.generate(q, n);
		let now = Instant::now();
		if let Some(d) = self.last.replace(now).map(|t| (now - t).as_secs_f32() * 1000.0).filter(|d| *d < 200.0) {
			self.every += (d - self.every) * if self.every == 0.0 { 1.0 } else { 0.1 };
		}
		// From three and a half refreshes a frame on, the in-between picture gets two of them.
		// (With VRR the display holds it as long as it takes: ps5/shell/driver.c spaces the two.)
		// SAFETY: reads a number.
		let times = if self.every > 3.4 * crate::viewer::pace::refresh_ms() && unsafe { ps5_display_vrr() } == 0 { 2 } else { 1 };
		self.pacer.give(Job { surf: surf.clone(), queue: q.clone(), between: between.then(|| (self.gen_tex[n].clone(), times)), frame: self.back[n].clone(), given: now });
		let since = *self.count.0.get_or_insert(now);
		self.count.1 += 1;
		let s = (now - since).as_secs_f32();
		if s >= 2.0 {
			eprintln!("fgen: {:.0} frames a second drawn, {:.0} shown", self.count.1 as f32 / s, self.pacer.shown.swap(0, Ordering::Relaxed) as f32 / s);
			self.count = (Some(now), 0, 0);
		}
	}
}

impl Drop for Core {
	fn drop(&mut self) {
		self.pacer.open.wait(0);
		let _ = self.device.poll(wgpu::PollType::wait_indefinitely());
		// SAFETY: the GPU is done with it.
		unsafe { (self.fns.destroy)(&mut self.ctx, std::ptr::null()) };
	}
}

/// What the game's frame holds instead of a window picture.
pub(crate) struct Frame {
	back: wgpu::Texture,
	surf: Arc<wgpu::Surface<'static>>,
	core: Arc<Mutex<Core>>,
	slot: usize,
	making: Arc<Open>,
}

impl Drop for Frame {
	fn drop(&mut self) {
		self.making.done();
	}
}

impl Frame {
	pub(super) fn texture(&self) -> &wgpu::Texture {
		&self.back
	}

	pub(super) fn present(self, q: &wgpu::Queue) {
		lock(&self.core).present(&self.surf, q, self.slot);
	}
}

fn lock(c: &Mutex<Core>) -> MutexGuard<'_, Core> {
	c.lock().unwrap_or_else(|e| e.into_inner())
}

/// The part of present.rs `Screen` that is ours.
#[derive(Default)]
pub(crate) struct State {
	core: Option<Arc<Mutex<Core>>>,
	failed: bool,
	/// The surface was configured with generation's queue length.
	deep: bool,
}

unsafe extern "C" {
	/// ps5/shell/driver.c: the next picture is a pair's first (0) or second (1); 2: no pairs any more.
	fn ps5_flip_next(which: i32);
	fn ps5_display_vrr() -> i32;
}

/// A menu over a world that stands still: frames are shown alone. There is nothing to put between two of them, and the menu's own
/// picture needs the time (the pause menu ran in slow motion).
static STILL: AtomicBool = AtomicBool::new(false);

pub fn still(on: bool) {
	STILL.store(on, Ordering::Relaxed);
}

/// A frame was drawn larger than the context was made for (the quality was raised): from then on it is made for the window's size.
static WHOLE: AtomicBool = AtomicBool::new(false);

/// Generation is on but this frame goes without it (a picture box).
static PAUSED: AtomicBool = AtomicBool::new(false);

pub(super) fn paused_now() -> bool {
	PAUSED.load(Ordering::Relaxed)
}

impl State {
	/// Whether the menu (or RAC_FG=fsr) asks for generation and it works.
	fn want(&self) -> bool {
		!self.failed && if super::follow::forced() { super::mode() == super::Mode::Fsr } else { super::follow::generates() }
	}

	pub(super) fn core(&self) -> Option<&Arc<Mutex<Core>>> {
		self.core.as_ref()
	}

	/// The surface's configuration for the next frames; makes or drops what generation needs.
	pub(super) fn configure(&mut self, device: &wgpu::Device, config: &wgpu::SurfaceConfiguration) -> wgpu::SurfaceConfiguration {
		let mut config = config.clone();
		let size = (config.width, config.height);
		// AMD's pictures at the render size, not the window's: it clears them whole every frame.
		let render = match crate::viewer::upscale::slot::active() {
			Some(s) if !WHOLE.load(Ordering::Relaxed) => s.render_size(size, u32::MAX),
			_ => size,
		};
		let made = self.core.as_ref().map(|c| {
			let c = lock(c);
			(c.size, c.render, c.format)
		});
		if made.is_some_and(|m| !self.want() || m != (size, render, config.format)) {
			self.core = None;
			// SAFETY: hands over a number.
			unsafe { ps5_flip_next(2) };
			eprintln!("fgen: off");
		}
		if self.want() && self.core.is_none() {
			match Core::new(device, size, render, config.format) {
				Ok(c) => {
					eprintln!("fgen: FSR 3.1 frame generation on, {}x{}", size.0, size.1);
					self.core = Some(Arc::new(Mutex::new(c)));
				}
				Err(e) => {
					eprintln!("fgen: {e}: no frame generation in this run");
					self.failed = true;
					super::choice::refuse(super::choice::FSR_VALUE);
				}
			}
		}
		self.deep = self.core.is_some();
		if let Some(c) = &self.core {
			let mut c = lock(c);
			c.pacer.open.wait(0);
			c.pacer.stale.store(false, Ordering::Release);
			c.stale = false;
			config.desired_maximum_frame_latency = LATENCY;
		}
		config
	}

	/// The frame to draw into. Ok(None): generation is off, wgpu's surface as always. Err: configure first.
	pub(super) fn acquire(&mut self, surf: &Arc<wgpu::Surface<'static>>) -> Result<Option<Frame>, ()> {
		if self.want() != self.deep {
			return Err(());
		}
		let Some(core) = &self.core else { return Ok(None) };
		let mut c = lock(core);
		if c.errors >= 60 && !self.failed {
			eprintln!("fgen: refused 60 times in a row: no frame generation in this run");
			self.failed = true;
			super::choice::refuse(super::choice::FSR_VALUE);
		}
		if c.stale || self.failed {
			return Err(());
		}
		let open = c.pacer.open.clone();
		drop(c); // the thread that ends the last frame needs it
		// at most one frame waits to be shown: more would only show the player's moves later
		{
			let _t = crate::viewer::profile::span("fg_wait");
			open.wait(1);
		}
		let mut c = lock(core);
		if c.pacer.stale.load(Ordering::Acquire) {
			return Err(());
		}
		c.slot = (c.slot + 1) % SLOTS;
		let slot = c.slot;
		c.ready[slot] = None; // a dropped frame's inputs
		c.making.add();
		Ok(Some(Frame { back: c.back[slot].clone(), surf: surf.clone(), core: core.clone(), slot, making: c.making.clone() }))
	}
}

impl Gpu {
	/// fgen/frame.rs `fg_encode`: this frame's motion, depth and picture without the HUD (nothing while generation is off).
	pub(super) fn fg_encode_ps5(&mut self, enc: &mut wgpu::CommandEncoder, cuts: &mut crate::viewer::presenter::Cuts) {
		if crate::splitview::classic() {
			return;
		}
		let Some(core) = self.screen.ps5().core().cloned() else { return };
		let boxed = self.abox_tex().is_some();
		PAUSED.store(boxed, Ordering::Relaxed);
		let (Some((motion, depth, jitter, reset)), Some((eye, fwd, up))) = (self.upscale.outputs(), self.upscale.fg_view()) else { return };
		let (motion, depth) = (motion.texture().clone(), depth.texture().clone());
		let render = (self.config.width, self.config.height);
		// The last frame's in-between picture first: AMD's code keeps track of its pictures in the order of these calls.
		let making = lock(&core).making.clone();
		making.wait(1);
		let mut c = lock(&core);
		if boxed || STILL.load(Ordering::Relaxed) || render.0 > c.size.0 || render.1 > c.size.1 {
			return;
		}
		if render.0 > c.render.0 || render.1 > c.render.1 {
			WHOLE.store(true, Ordering::Relaxed);
			c.stale = true;
			return;
		}
		// The scene before the HUD, when it is already at the window's size: the upscaler's picture itself (it stays until the next
		// frame's upscale, which the queue runs after this frame's in-between picture), else a copy.
		let fits = |t: &wgpu::Texture| (t.width(), t.height()) == c.size && t.sample_count() == 1 && self.win_size() == c.size;
		let hudless = match self.upscale.plain().filter(|t| fits(t) && t.format() == GEN_FORMAT) {
			Some(t) => Some(t.clone()),
			None => Some(self.upscale.hud_targets().map_or(&self.msaa, |t| t.0)).filter(|v| fits(v.texture()) && v.texture().usage().contains(wgpu::TextureUsages::TEXTURE_BINDING)).map(|v| {
				c.to_hudless.copy(&self.device, enc, v, &c.hudless.create_view(&Default::default()));
				c.hudless.clone()
			}),
		};
		let (far, fov_y) = self.upscale.fg_cam();
		let p = PrepIn { render, jitter, reset, far, fov_y, eye, fwd, up };
		if let Some(raw) = c.prepare(enc, &depth, &motion, hudless, &p) {
			cuts.raw(&self.device, enc, raw);
		}
	}
}

#[cfg(ps5_host)]
#[path = "ps5_test.rs"]
pub mod ps5_test;
