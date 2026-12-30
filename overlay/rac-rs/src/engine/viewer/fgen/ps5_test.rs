//! [Test] FSR and frame generation through the game's own code (upscale/ffx.rs, the menu's choices, present.rs `Screen`, presenter.rs
//! `Cuts`), linked as on the PS5, in a window on a software GPU with a made-up scene. Built only with `--cfg ps5_host`
//! (ps5port/fsr/hosttest).
use super::*;
use crate::viewer::fgen::present::{Acquired, FrameImage, Screen};
use crate::viewer::presenter::Cuts;
use winit::window::Window;

type Rgb = [f32; 3];
fn disc(x: f32, y: f32, t: f32) -> bool {
	let (dx, dy) = (x - (200.0 + 6.0 * t), y - 260.0);
	dx * dx + dy * dy < 110.0 * 110.0
}
/// A fine still pattern and a chequered disc moving 6 pixels a frame.
fn scene(x: f32, y: f32, t: f32) -> Rgb {
	if disc(x, y, t) {
		let k = (((x - 6.0 * t) / 12.0).floor() as i32 + (y / 12.0).floor() as i32) & 1 == 1;
		return [if k { 0.95 } else { 0.75 }, if k { 0.55 } else { 0.2 }, 0.1];
	}
	let r2 = (x - 700.0) * (x - 700.0) + (y - 200.0) * (y - 200.0);
	let v = 0.5 + 0.4 * (r2 * 0.0016).sin();
	if (((x * 0.35 + y) % 23.0) - 11.0).abs() < 0.7 { [1.0, 1.0, 0.3 + v * 0.5] } else { [v * 0.4, v * 0.6, 0.3 + v * 0.5] }
}
fn halton(mut i: u32, b: u32) -> f32 {
	let (mut f, mut r) = (1.0, 0.0);
	while i > 0 {
		f /= b as f32;
		r += f * (i % b) as f32;
		i /= b;
	}
	r
}
fn half(f: f32) -> u16 {
	let a = f.to_bits();
	if f.abs() < 6.2e-5 { 0 } else { ((a >> 16 & 0x8000) | (((a >> 23 & 255) - 112) << 10) | (a >> 13 & 1023)) as u16 }
}

struct T {
	device: wgpu::Device,
	q: wgpu::Queue,
	win: (u32, u32),
}
impl T {
	fn tex(&self, s: (u32, u32), f: wgpu::TextureFormat, u: wgpu::TextureUsages) -> wgpu::Texture {
		self.device.create_texture(&wgpu::TextureDescriptor { label: Some("test"), size: wgpu::Extent3d { width: s.0, height: s.1, depth_or_array_layers: 1 }, mip_level_count: 1, sample_count: 1, dimension: wgpu::TextureDimension::D2, format: f, usage: u, view_formats: &[] })
	}
	fn put(&self, t: &wgpu::Texture, d: &[u8]) {
		self.q.write_texture(t.as_image_copy(), d, wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(t.width() * 4), rows_per_image: None }, t.size());
	}
	/// `t` as rgb bytes.
	fn get(&self, t: &wgpu::Texture) -> Vec<u8> {
		let row = (t.width() * 4).next_multiple_of(256);
		let b = self.device.create_buffer(&wgpu::BufferDescriptor { label: None, size: (row * t.height()) as u64, usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ, mapped_at_creation: false });
		let mut e = self.device.create_command_encoder(&Default::default());
		e.copy_texture_to_buffer(t.as_image_copy(), wgpu::TexelCopyBufferInfo { buffer: &b, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: None } }, t.size());
		self.q.submit([e.finish()]);
		b.slice(..).map_async(wgpu::MapMode::Read, |_| {});
		self.device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
		let d = b.slice(..).get_mapped_range().unwrap();
		let bgr = t.format() == wgpu::TextureFormat::Bgra8Unorm;
		let mut v = Vec::new();
		for y in 0..t.height() as usize {
			for p in d[y * row as usize..][..t.width() as usize * 4].chunks_exact(4) {
				v.extend(if bgr { [p[2], p[1], p[0]] } else { [p[0], p[1], p[2]] });
			}
		}
		v
	}
	/// The scene at time `t` without the HUD box's place.
	fn truth(&self, t: f32) -> Vec<u8> {
		let mut v = Vec::new();
		for y in 0..self.win.1 {
			for x in 0..self.win.0 {
				let mut s = [0.0f32; 3];
				for a in 0..16 {
					let c = scene(x as f32 + ((a % 4) as f32 + 0.5) / 4.0, y as f32 + ((a / 4) as f32 + 0.5) / 4.0, t);
					(0..3).for_each(|k| s[k] += c[k] / 16.0);
				}
				v.extend(s.map(|c| (c * 255.0 + 0.5) as u8));
			}
		}
		v
	}
	fn psnr(&self, a: &[u8], b: &[u8]) -> f64 {
		let (mut e, mut n) = (0.0, 0);
		for y in 60..self.win.1 as usize - 8 {
			for i in (y * self.win.0 as usize + 8) * 3..(y * self.win.0 as usize + self.win.0 as usize - 8) * 3 {
				e += (a[i] as f64 - b[i] as f64).powi(2);
				n += 1;
			}
		}
		10.0 * (255.0 * 255.0 * n as f64 / e.max(1.0)).log10()
	}
	fn save(&self, name: &str, d: &[u8]) {
		let mut v = format!("P6 {} {} 255\n", self.win.0, self.win.1).into_bytes();
		v.extend(d);
		std::fs::write(name, v).unwrap();
	}
}

pub fn run(window: Arc<Window>, out: &str) {
	let mut desc = wgpu::InstanceDescriptor::new_without_display_handle();
	desc.backends = wgpu::Backends::VULKAN;
	desc.flags = if std::env::var("VAL").is_ok() { wgpu::InstanceFlags::VALIDATION | wgpu::InstanceFlags::DEBUG } else { wgpu::InstanceFlags::empty() };
	let instance = wgpu::Instance::new(desc);
	let surface = instance.create_surface(window.clone()).unwrap();
	let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions { compatible_surface: Some(&surface), ..Default::default() })).unwrap();
	let (device, q) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor { required_features: if std::env::var("NO_F16").is_ok() { wgpu::Features::empty() } else { ffx::gpu_features(&adapter) }, ..Default::default() })).unwrap();
	let size = window.inner_size();
	let win = (size.width, size.height);
	let mut config = surface.get_default_config(&adapter, win.0, win.1).unwrap();
	config.format = wgpu::TextureFormat::Bgra8Unorm;
	config.present_mode = wgpu::PresentMode::Fifo;
	config.usage |= wgpu::TextureUsages::COPY_SRC | wgpu::TextureUsages::COPY_DST;
	println!("{} {win:?}, formats {:?}", adapter.get_info().name, surface.get_capabilities(&adapter).formats);
	// The menu's rows, as the game sets them.
	use crate::viewer::{fgen_choice as fc, upscale_choice as uc};
	let mut opts = crate::pcopts::PcOptions::default();
	uc::init(&opts);
	fc::init(&opts);
	let rt = ffx::runtime(&device).expect("FidelityFX");
	uc::set_runs(uc::FFX_VALUE, true);
	let mut screen = Screen::open(instance, window, surface, &adapter, &device, &q, &config);
	screen.configure(&device, &config);
	let t = T { device: device.clone(), q: q.clone(), win };
	use wgpu::{TextureFormat as F, TextureUsages as U};
	let render = (win.0 * 2 / 3, win.1 * 2 / 3);
	let inp = U::TEXTURE_BINDING | U::COPY_DST | U::COPY_SRC;
	let (color, depth, motion) = (t.tex(render, F::Bgra8Unorm, inp), t.tex(render, F::R32Float, inp), t.tex(render, F::Rg16Float, inp));
	let mid = t.tex(win, F::Rgba8Unorm, U::STORAGE_BINDING | U::RENDER_ATTACHMENT | U::TEXTURE_BINDING | U::COPY_SRC);
	let blit = wgpu::util::TextureBlitter::new(&device, F::Bgra8Unorm);
	let clear = |e: &mut wgpu::CommandEncoder, t: &wgpu::Texture| {
		let v = t.create_view(&Default::default());
		let att = wgpu::RenderPassColorAttachment { view: &v, depth_slice: None, resolve_target: None, ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store } };
		drop(e.begin_render_pass(&wgpu::RenderPassDescriptor { color_attachments: &[Some(att)], ..Default::default() }));
	};
	let mut e = device.create_command_encoder(&Default::default());
	clear(&mut e, &mid);
	q.submit([e.finish()]);
	let mut up = ffx::UpscaleContext::create(rt, render, win, Some(rt.versions[0].0)).expect("the upscaler starts");
	println!("upscaler: {}", up.version());
	assert!(fc::offered(fc::FSR_VALUE), "the menu offers frame generation");
	let ratio = win.0 as f32 / render.0 as f32;
	let (mut skipped, mut own, mut plain) = (0, 0, 0);
	let frames = 44;
	for n in 0..frames {
		// upscaler on at 2, generation on at 4, off at 16, on again at 20
		if n == 2 {
			uc::set_kind(&mut opts, uc::FFX_VALUE);
			assert_eq!(uc::kind_in_force(), uc::FFX_VALUE as u8, "FSR in force");
		}
		if n == 4 || n == 16 || n == 20 {
			fc::set(&mut opts, if n == 16 { 0 } else { fc::FSR_VALUE });
		}
		let time = n as f32;
		let mut frame = loop {
			match screen.acquire() {
				Acquired::Frame(f) => break f,
				Acquired::Outdated => {
					screen.configure(&device, &config);
					skipped += 1;
				}
				Acquired::Skip => panic!("no picture"),
			}
			assert!(skipped < 20, "configures without end");
		};
		let _ = &mut frame;
		let on = matches!(frame, FrameImage::Ps5(_));
		(own, plain) = (own + on as u32, plain + !on as u32);
		assert_eq!(on, (4..16).contains(&n) || n >= 20, "frame {n}");
		let (jx, jy) = (halton(n % 18 + 1, 2) - 0.5, halton(n % 18 + 1, 3) - 0.5);
		let (mut c, mut d, mut m) = (Vec::new(), Vec::new(), Vec::new());
		for y in 0..render.1 {
			for x in 0..render.0 {
				let (px, py) = ((x as f32 + 0.5 - jx) * ratio, (y as f32 + 0.5 - jy) * ratio);
				let s = scene(px, py, time).map(|c| (c * 255.0 + 0.5) as u8);
				c.extend([s[2], s[1], s[0], 255]);
				let hit = disc(px, py, time);
				d.extend((if hit { 0.5f32 } else { 0.9 }).to_le_bytes());
				m.extend(half(if hit { -6.0 / win.0 as f32 } else { 0.0 }).to_le_bytes());
				m.extend([0, 0]);
			}
		}
		t.put(&color, &c);
		t.put(&depth, &d);
		t.put(&motion, &m);
		let mut enc = device.create_command_encoder(&Default::default());
		let mut cuts = Cuts::new();
		// The upscaler, as upscale/ffx_frame.rs `record_vk`.
		moves(&mut enc, &[(&color, wgpu::TextureUses::RESOURCE), (&depth, wgpu::TextureUses::RESOURCE), (&motion, wgpu::TextureUses::RESOURCE), (&mid, wgpu::TextureUses::STORAGE_READ_WRITE)]);
		let f = ffx::Frame { render, win, jitter: [jx, jy], sharpness: 0.2, frame_ms: 16.7, reset: n == 0, near: 0.1, far: 1000.0, fov_y: 1.0 };
		let mut desc = ffx::dispatch_desc(std::ptr::null_mut(), read(&color).unwrap(), read(&depth).unwrap(), read(&motion).unwrap(), resource(&mid, abi::USAGE_UAV, abi::STATE_UNORDERED_ACCESS).unwrap(), &f);
		let mut raw = device.create_command_encoder(&Default::default());
		unsafe {
			raw.as_hal_mut::<wgpu::hal::api::Vulkan, _, _>(|e| {
				desc.command_list = std::mem::transmute_copy::<_, *mut c_void>(&e.unwrap().raw_handle());
				up.dispatch(&desc).expect("upscaler dispatch");
			})
		};
		cuts.raw(&device, &mut enc, raw.finish());
		let mv = mid.create_view(&Default::default());
		if let Some(core) = screen.ps5().core().filter(|_| on) {
			let mut c = lock(core);
			c.to_hudless.copy(&device, &mut enc, &mv, &c.hudless.create_view(&Default::default())); // COPY=1: the copy, else the upscaler's own picture
			let p = PrepIn { render, jitter: [jx, jy], reset: n == 0, far: 1000.0, fov_y: 1.0, eye: [0.0; 3], fwd: [1.0, 0.0, 0.0], up: [0.0, 0.0, 1.0] };
			let plain = if std::env::var("COPY").is_ok() { c.hudless.clone() } else { mid.clone() };
			let raw = c.prepare(&mut enc, &depth, &motion, Some(plain), &p).expect("prepare");
			cuts.raw(&device, &mut enc, raw);
		}
		blit.copy(&device, &mut enc, &mv, &frame.texture().create_view(&Default::default()));
		// a HUD: a white box in the top left corner, over the picture
		q.submit([]);
		let hud = t.tex((200, 40), F::Bgra8Unorm, inp);
		t.put(&hud, &vec![255u8; 200 * 40 * 4]);
		enc.copy_texture_to_texture(hud.as_image_copy(), wgpu::TexelCopyTextureInfo { origin: wgpu::Origin3d { x: 10, y: 10, z: 0 }, ..frame.texture().as_image_copy() }, hud.size());
		frame.encode_out(&mut enc);
		frame.encode_present(&mut enc);
		cuts.submit_frame(&q, enc.finish(), Some(&frame));
		frame.present(&q);
		if let Some(core) = screen.ps5().core().filter(|_| on) {
			let (g, h) = {
				let c = lock(core);
				(c.gen_tex[c.slot].clone(), c.history)
			};
			assert!(h, "frame {n} has a history");
			if n == 5 || n == frames - 1 {
				let got = t.get(&g);
				let near: Vec<f64> = [time - 1.0, time - 0.5, time].iter().map(|&w| t.psnr(&got, &t.truth(w))).collect();
				println!("frame {n}: in-between picture against 1 / half / 0 frames ago: {near:.2?} dB; HUD {:?}", &got[(30 * win.0 as usize + 100) * 3..][..3]);
				assert!(near[1] > near[0] && near[1] > near[2], "it is half-way");
				assert!(got[(30 * win.0 as usize + 100) * 3] > 250, "the HUD is in it");
				t.save(&format!("{out}/gen{n}.ppm"), &got);
				t.save(&format!("{out}/up{n}.ppm"), &t.get(&mid));
				t.save(&format!("{out}/truth{n}.ppm"), &t.truth(time - 0.5));
			}
		}
	}
	println!("upscaled picture: {:.2} dB", t.psnr(&t.get(&mid), &t.truth(frames as f32 - 1.0)));
	println!("{own} frames with generation, {plain} without, {skipped} configures between frames");
	drop(up);
	drop(screen);
	println!("done");
}
