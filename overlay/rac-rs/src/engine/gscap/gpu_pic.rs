//! [PC] The sharp HUD picture kept on the GPU (RAC_OV_GPU). The capture and the window share one device and one queue; reading the
//! picture back meant waiting behind the window's frame in that queue, and the pixels went straight back up. Instead the capture copies
//! its stage plane into a pooled buffer, in the submit that finishes the picture, and hands the buffer over at once; the viewer records
//! the copy into the overlay texture at the start of its frame (gpu/draw/prepare.rs), which is submitted later on the same queue.
//! The holder of an `Arc<GpuPic>` keeps the buffer from being written again: it must hold it until the submit that reads it was made
//! (not until the GPU ran it: the queue is in order).
use std::sync::{Arc, OnceLock};

pub struct GpuPic {
	/// `w` x `rows` RGBA8 texels, rows packed (`w * 4` is a multiple of 256: `fits`).
	pub(crate) buf: wgpu::Buffer,
	pub(crate) dev: wgpu::Device,
	pub w: u32,
	pub rows: u32,
}

/// An overlay's pixels: in memory, or on the window's GPU.
pub enum Pix {
	Cpu(Vec<[u8; 4]>),
	Gpu(Arc<GpuPic>),
}

/// The texels in memory: none for a picture on the GPU.
impl std::ops::Deref for Pix {
	type Target = [[u8; 4]];
	fn deref(&self) -> &[[u8; 4]] {
		match self {
			Pix::Cpu(v) => v,
			Pix::Gpu(_) => &[],
		}
	}
}

/// Whether pictures stay on the GPU: RAC_OV_GPU=0 / 1, else on the PS5 only. Off for the debug switches that read their pixels.
pub fn wanted() -> bool {
	static ON: OnceLock<bool> = OnceLock::new();
	*ON.get_or_init(|| {
		let on = std::env::var("RAC_OV_GPU").map_or(cfg!(target_vendor = "sie"), |v| v != "0");
		on && !["RAC_GSCAP_OVHASH", "RAC_GSCAP_OVHASH8", "RAC_RETAIL_OVLOG", "RAC_RETAIL_OVDUMP"].iter().any(|k| std::env::var_os(k).is_some())
	})
}

/// Whether a buffer of `w` texels a row can be copied into a texture as it is.
pub(super) fn fits(w: u32, rows: u32) -> bool {
	w > 0 && rows > 0 && (w * 4) % wgpu::COPY_BYTES_PER_ROW_ALIGNMENT == 0
}

/// The buffers handed out and those that came back.
#[derive(Default)]
pub(super) struct Pool(Vec<Arc<GpuPic>>);

/// Buffers kept for reuse (12 MB each): one shown, one or two waiting, one being written.
const KEEP: usize = 5;

impl Pool {
	/// A picture nobody holds any more, or a new one.
	pub(super) fn get(&mut self, dev: &wgpu::Device, w: u32, rows: u32) -> Arc<GpuPic> {
		self.0.retain(|p| p.w == w && p.rows == rows);
		// `get_mut`: no other holder is left, and what the last one did comes before this.
		if let Some(p) = self.0.iter_mut().find_map(|p| Arc::get_mut(p).is_some().then(|| p.clone())) {
			return p;
		}
		let buf = dev.create_buffer(&wgpu::BufferDescriptor { label: Some("gs picture"), size: w as u64 * rows as u64 * 4, usage: wgpu::BufferUsages::COPY_SRC | wgpu::BufferUsages::COPY_DST, mapped_at_creation: false });
		let p = Arc::new(GpuPic { buf, dev: dev.clone(), w, rows });
		if self.0.len() < KEEP {
			self.0.push(p.clone());
		}
		p
	}
}
