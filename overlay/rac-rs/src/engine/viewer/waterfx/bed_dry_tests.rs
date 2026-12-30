use super::*;

const W: u32 = 317;
const H: u32 = 181;

fn wet(x: u32, y: u32) -> bool {
	// A slanted channel, single pixels and a shore along an edge.
	(x + 2 * y) % 211 < 23 && x > 60 || (x, y) == (3, 7) || (x, y) == (144, 160) || y == H - 1 && x < 40
}

/// On a real device: every bed texel a water pixel may read stays open, and the dry rest is laid at the near plane.
#[test]
fn only_unread_texels_are_covered() {
	let inst = wgpu::Instance::default();
	let Ok(ad) = pollster::block_on(inst.request_adapter(&wgpu::RequestAdapterOptions::default())) else {
		eprintln!("no adapter: not run");
		return;
	};
	let (dev, q) = pollster::block_on(ad.request_device(&wgpu::DeviceDescriptor::default())).expect("device");
	let depth = wgpu::TextureFormat::Depth32Float;
	let tex = |w, h, format, usage| dev.create_texture(&wgpu::TextureDescriptor { label: None, size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 }, mip_level_count: 1, sample_count: 1, dimension: wgpu::TextureDimension::D2, format, usage, view_formats: &[] });
	let att = wgpu::TextureUsages::RENDER_ATTACHMENT;
	let wd = tex(W, H, depth, att | wgpu::TextureUsages::TEXTURE_BINDING);
	let (bw, bh) = (W / 2, H / 2);
	let bed = tex(bw, bh, depth, att | wgpu::TextureUsages::COPY_SRC);
	let col = tex(bw, bh, wgpu::TextureFormat::Rgba8Unorm, att);
	let [wv, bv, cv] = [&wd, &bed, &col].map(|t| t.create_view(&Default::default()));
	let fill = dev.create_shader_module(wgpu::ShaderModuleDescriptor { label: None, source: wgpu::ShaderSource::Wgsl(format!("@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {{ return vec4<f32>(f32((i << 1u) & 2u) * 2.0 - 1.0, 1.0 - f32(i & 2u) * 2.0, 0.0, 1.0); }}
@fragment fn fs(@builtin(position) p: vec4<f32>) -> @builtin(frag_depth) f32 {{ let x = u32(p.x); let y = u32(p.y); if (!(((x + 2u * y) % 211u < 23u && x > 60u) || (x == 3u && y == 7u) || (x == 144u && y == 160u) || (y == {}u && x < 40u))) {{ discard; }} return 0.9999; }}", H - 1).into()) });
	let p = dev.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
		label: None,
		layout: None,
		vertex: wgpu::VertexState { module: &fill, entry_point: Some("vs"), compilation_options: Default::default(), buffers: &[] },
		fragment: Some(wgpu::FragmentState { module: &fill, entry_point: Some("fs"), compilation_options: Default::default(), targets: &[] }),
		primitive: Default::default(),
		depth_stencil: Some(wgpu::DepthStencilState { format: depth, depth_write_enabled: Some(true), depth_compare: Some(wgpu::CompareFunction::Less), stencil: Default::default(), bias: Default::default() }),
		multisample: Default::default(),
		multiview_mask: None,
		cache: None,
	});
	let dry = BedDry::new(&dev, wgpu::TextureFormat::Rgba8Unorm, depth, 1);
	let g = dry.groups(&dev, &wv, (bw, bh));
	let mut enc = dev.create_command_encoder(&Default::default());
	let pass = |enc: &mut wgpu::CommandEncoder, colour: Option<&wgpu::TextureView>, view: &wgpu::TextureView, f: &dyn Fn(&mut wgpu::RenderPass<'_>)| {
		let mut c = Vec::new();
		if let Some(view) = colour {
			c.push(Some(wgpu::RenderPassColorAttachment { view, resolve_target: None, depth_slice: None, ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store } }));
		}
		f(&mut enc.begin_render_pass(&wgpu::RenderPassDescriptor { label: None, color_attachments: &c, depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment { view, depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Clear(1.0), store: wgpu::StoreOp::Store }), stencil_ops: None }), timestamp_writes: None, occlusion_query_set: None, multiview_mask: None }));
	};
	pass(&mut enc, None, &wv, &|r| { r.set_pipeline(&p); r.draw(0..3, 0..1); });
	dry.dispatch(&mut enc, &g);
	pass(&mut enc, Some(&cv), &bv, &|r| dry.lay(r, &g));
	let row = (bw * 4).div_ceil(256) * 256;
	let out = dev.create_buffer(&wgpu::BufferDescriptor { label: None, size: (row * bh) as u64, usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ, mapped_at_creation: false });
	enc.copy_texture_to_buffer(bed.as_image_copy(), wgpu::TexelCopyBufferInfo { buffer: &out, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: None } }, wgpu::Extent3d { width: bw, height: bh, depth_or_array_layers: 1 });
	q.submit([enc.finish()]);
	out.slice(..).map_async(wgpu::MapMode::Read, |r| r.unwrap());
	dev.poll(wgpu::PollType::wait_indefinitely()).unwrap();
	let data = out.slice(..).get_mapped_range().unwrap();
	let at = |x: u32, y: u32| { let o = (y * row + x * 4) as usize; f32::from_le_bytes(data[o..o + 4].try_into().unwrap()) };
	for y in 0..H {
		for x in (0..W).filter(|&x| wet(x, y)) {
			// Any point within a pixel of the centre (a refracted point's four texels are all water), bilinear in the bed.
			for (dx, dy) in [(-0.5, -0.5), (0.5, 0.5), (1.5, 1.5), (-0.5, 1.5), (1.5, -0.5), (0.5, -0.5)] {
				let t = |v: u32, d: f32, n: u32, b: u32| ((v as f32 + d) / n as f32 * b as f32 - 0.5).floor() as i32;
				for k in 0..4 {
					let c = ((t(x, dx, W, bw) + (k & 1)).clamp(0, bw as i32 - 1) as u32, (t(y, dy, H, bh) + (k >> 1)).clamp(0, bh as i32 - 1) as u32);
					assert_eq!(at(c.0, c.1), 1.0, "bed texel {c:?} read by water pixel ({x}, {y}) is covered");
				}
			}
		}
	}
	let covered = (0..bh).flat_map(|y| (0..bw).map(move |x| (x, y))).filter(|&(x, y)| at(x, y) == 0.0).count();
	assert!(covered as u32 > bw * bh / 4, "{covered} of {} texels covered", bw * bh);
	eprintln!("covered {covered} of {}", bw * bh);
}
