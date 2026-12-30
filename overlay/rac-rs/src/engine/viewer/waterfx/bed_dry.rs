//! [PS5 W2] (speed) The bed only where water is seen. `draw_bed` draws the whole level again at half size, but on a frame without a
//! geometric sea `fs_water` reads that picture and its depth only at the water's own pixels: at the pixel itself (lava, mud, sludge and
//! the fallback `uvb`) or at a refracted point whose four texels are all water (`pic_ok`), bilinear at most. After "water positions" a
//! compute pass (`cs_dry_bed`) marks every 16 x 16 pixel tile with no water pixel in it or within `MARGIN` pixels round it; the bed pass
//! first lays the marked tiles' squares at the near plane (depth only), so the level behind them fails the depth test before it is
//! shaded. The texels under the marks hold the clear colour and depth 0, and no shader reads them.
//! Not used on a geometric sea (its shore map reads all the bed) nor with another bed size (`bed_div`). RAC_BED_DRY=0: off.

/// Full-size pixels round a tile that must be dry too: a bed texel is read from at most 4 pixels away (2 for the half size, 2 bilinear).
const MARGIN: u32 = 6;
const TILE: u32 = 16;

const WGSL: &str = r#"
@group(0) @binding(0) var wd: texture_depth_2d;
@group(0) @binding(1) var smp: sampler;
@group(0) @binding(2) var<storage, read_write> dry: array<u32>;
@group(0) @binding(3) var<storage, read> marks: array<u32>;
@group(0) @binding(4) var<uniform> dim: vec4<u32>; // tiles across, tiles down, bed width, bed height

@compute @workgroup_size(8, 8) fn cs_dry_bed(@builtin(global_invocation_id) id: vec3<u32>) {
	let size = textureDimensions(wd);
	let n = (size + vec2<u32>(TILEu - 1u)) / TILEu;
	if (any(id.xy >= n)) { return; }
	let o = vec2<i32>(id.xy) * TILE - MARGIN;
	var wet = 0u;
	// Two pixels a step: the gather's point is the corner the four texels share, so which four it reads is exact.
	for (var y = 0; y < TILE + 2 * MARGIN && wet == 0u; y += 2) {
		for (var x = 0; x < TILE + 2 * MARGIN; x += 2) {
			let g = textureGather(wd, smp, vec2<f32>(o + vec2<i32>(x + 1, y + 1)) / vec2<f32>(size));
			if (any(g < vec4<f32>(1.0))) { wet = 1u; break; }
		}
	}
	dry[id.y * n.x + id.x] = 1u - wet;
}

@vertex fn vs_dry_bed(@builtin(vertex_index) v: u32, @builtin(instance_index) i: u32) -> @builtin(position) vec4<f32> {
	if (marks[i] == 0u) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
	let c = vec2<u32>(select(0u, 1u, v == 1u || v == 2u || v == 4u), select(0u, 1u, v == 2u || v == 4u || v == 5u));
	// (Half size: 8 bed texels a tile; the last tile may reach past the edge.)
	let p = vec2<f32>((vec2<u32>(i % dim.x, i / dim.x) + c) * (TILEu / 2u)) / vec2<f32>(dim.zw);
	return vec4<f32>(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}
@fragment fn fs_dry_bed() -> @location(0) vec4<f32> { return vec4<f32>(0.0); }
"#;

pub(super) fn source() -> String {
	WGSL.replace("TILEu", &format!("{TILE}u")).replace("TILE", &TILE.to_string()).replace("MARGIN", &MARGIN.to_string())
}

pub(super) struct BedDry {
	mark_l: wgpu::BindGroupLayout,
	read_l: wgpu::BindGroupLayout,
	mark: wgpu::ComputePipeline,
	lay: wgpu::RenderPipeline,
	sampler: wgpu::Sampler,
}

/// The marks and the groups on them, made with the water targets.
pub(super) struct DryBed {
	g_mark: wgpu::BindGroup,
	g_read: wgpu::BindGroup,
	tiles: (u32, u32),
}

pub(super) fn enabled() -> bool {
	static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
	*ON.get_or_init(|| !matches!(std::env::var("RAC_BED_DRY").as_deref().map(str::trim), Ok("0")) && super::tune::bed_div() == 2)
}

impl BedDry {
	/// `colour` / `depth` / `samples`: the bed pass's targets.
	pub(super) fn new(device: &wgpu::Device, colour: wgpu::TextureFormat, depth: wgpu::TextureFormat, samples: u32) -> BedDry {
		let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor { label: Some("water bed dry"), source: wgpu::ShaderSource::Wgsl(source().into()) });
		let buffer = |binding, visibility, ty| wgpu::BindGroupLayoutEntry { binding, visibility, ty: wgpu::BindingType::Buffer { ty, has_dynamic_offset: false, min_binding_size: None }, count: None };
		let (c, v) = (wgpu::ShaderStages::COMPUTE, wgpu::ShaderStages::VERTEX);
		let mark_l = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
			label: Some("water bed dry marks"),
			entries: &[
				wgpu::BindGroupLayoutEntry { binding: 0, visibility: c, ty: wgpu::BindingType::Texture { sample_type: wgpu::TextureSampleType::Depth, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false }, count: None },
				wgpu::BindGroupLayoutEntry { binding: 1, visibility: c, ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::NonFiltering), count: None },
				buffer(2, c, wgpu::BufferBindingType::Storage { read_only: false }),
			],
		});
		let read_l = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
			label: Some("water bed dry squares"),
			entries: &[buffer(3, v, wgpu::BufferBindingType::Storage { read_only: true }), buffer(4, v, wgpu::BufferBindingType::Uniform)],
		});
		let mark_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: Some("water bed dry marks"), bind_group_layouts: &[Some(&mark_l)], immediate_size: 0 });
		let lay_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: Some("water bed dry squares"), bind_group_layouts: &[Some(&read_l)], immediate_size: 0 });
		let mark = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor { label: Some("water bed dry marks"), layout: Some(&mark_pl), module: &shader, entry_point: Some("cs_dry_bed"), compilation_options: Default::default(), cache: None });
		let lay = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
			label: Some("water bed dry squares"),
			layout: Some(&lay_pl),
			vertex: wgpu::VertexState { module: &shader, entry_point: Some("vs_dry_bed"), compilation_options: Default::default(), buffers: &[] },
			fragment: Some(wgpu::FragmentState { module: &shader, entry_point: Some("fs_dry_bed"), compilation_options: Default::default(), targets: &[Some(wgpu::ColorTargetState { format: colour, blend: None, write_mask: wgpu::ColorWrites::empty() })] }),
			primitive: Default::default(),
			depth_stencil: Some(wgpu::DepthStencilState { format: depth, depth_write_enabled: Some(true), depth_compare: Some(wgpu::CompareFunction::Always), stencil: Default::default(), bias: Default::default() }),
			multisample: wgpu::MultisampleState { count: samples, ..Default::default() },
			multiview_mask: None,
			cache: None,
		});
		BedDry { mark_l, read_l, mark, lay, sampler: device.create_sampler(&wgpu::SamplerDescriptor { label: Some("water bed dry"), ..Default::default() }) }
	}

	/// The marks for the water depth `wdepth` and a bed of `bed` texels.
	pub(super) fn groups(&self, device: &wgpu::Device, wdepth: &wgpu::TextureView, bed: (u32, u32)) -> DryBed {
		let s = wdepth.texture().size();
		let tiles = (s.width.div_ceil(TILE), s.height.div_ceil(TILE));
		let marks = device.create_buffer(&wgpu::BufferDescriptor { label: Some("water bed dry marks"), size: tiles.0 as u64 * tiles.1 as u64 * 4, usage: wgpu::BufferUsages::STORAGE, mapped_at_creation: false });
		let dim = device.create_buffer(&wgpu::BufferDescriptor { label: Some("water bed dry size"), size: 16, usage: wgpu::BufferUsages::UNIFORM, mapped_at_creation: true });
		if let Ok(mut m) = dim.slice(..).get_mapped_range_mut() {
			m.copy_from_slice(bytemuck::bytes_of(&[tiles.0, tiles.1, bed.0, bed.1]));
		}
		dim.unmap();
		let g_mark = device.create_bind_group(&wgpu::BindGroupDescriptor {
			label: Some("water bed dry marks"),
			layout: &self.mark_l,
			entries: &[
				wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(wdepth) },
				wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.sampler) },
				wgpu::BindGroupEntry { binding: 2, resource: marks.as_entire_binding() },
			],
		});
		let g_read = device.create_bind_group(&wgpu::BindGroupDescriptor {
			label: Some("water bed dry squares"),
			layout: &self.read_l,
			entries: &[wgpu::BindGroupEntry { binding: 3, resource: marks.as_entire_binding() }, wgpu::BindGroupEntry { binding: 4, resource: dim.as_entire_binding() }],
		});
		DryBed { g_mark, g_read, tiles }
	}

	/// The marks from this frame's water depth (stored by "water positions").
	pub(super) fn dispatch(&self, enc: &mut wgpu::CommandEncoder, d: &DryBed) {
		let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("water bed dry"), timestamp_writes: crate::viewer::passtime::cw("water bed dry") });
		cp.set_pipeline(&self.mark);
		cp.set_bind_group(0, &d.g_mark, &[]);
		cp.dispatch_workgroups(d.tiles.0.div_ceil(8), d.tiles.1.div_ceil(8), 1);
	}

	/// The marked squares at the near plane: the bed pass's first draw (its scissor stays; group 0 is this one's after it).
	pub(super) fn lay(&self, pass: &mut wgpu::RenderPass<'_>, d: &DryBed) {
		pass.set_pipeline(&self.lay);
		pass.set_bind_group(0, &d.g_read, &[]);
		pass.draw(0..6, 0..d.tiles.0 * d.tiles.1);
	}
}

#[cfg(test)]
#[path = "bed_dry_tests.rs"]
mod tests;
