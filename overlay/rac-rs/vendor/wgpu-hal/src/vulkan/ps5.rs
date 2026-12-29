//! PS5 homebrew: the statically linked Vulkan driver and its one display. The approach follows RUFFLE5's src/gpu.rs
//! (github.com/TheUnwelcomed/RUFFLE5, GPL-3.0-or-later).
use alloc::{format, string::String};
use ash::{khr, vk};

extern "C" {
    fn ps5_vk_get_instance_proc_addr() -> *const core::ffi::c_void;
    fn ps5_winit_set_display(width: u32, height: u32, refresh_mhz: u32);
}

pub(super) unsafe fn entry() -> ash::Entry {
    let f: vk::PFN_vkGetInstanceProcAddr = unsafe { core::mem::transmute(ps5_vk_get_instance_proc_addr()) };
    unsafe { ash::Entry::from_static_fn(ash::StaticFn { get_instance_proc_addr: f }) }
}

/// Largest height to use for the picture: RAC_PS5_HEIGHT (default 2160, the console scales what is smaller).
fn max_height() -> u32 {
    std::env::var("RAC_PS5_HEIGHT").ok().and_then(|v| v.parse().ok()).unwrap_or(2160)
}

pub(super) unsafe fn surface(entry: &ash::Entry, instance: &ash::Instance) -> Result<vk::SurfaceKHR, String> {
    let e = |what: &'static str| move |r: vk::Result| format!("{what}: {r}");
    unsafe {
        let d = khr::display::Instance::new(entry, instance);
        let phys = *instance.enumerate_physical_devices().map_err(e("devices"))?.first().ok_or("no GPU")?;
        let display = d.get_physical_device_display_properties(phys).map_err(e("displays"))?.first().ok_or("no display")?.display;
        let modes = d.get_display_mode_properties(phys, display).map_err(e("display modes"))?;
        let best = modes
            .iter()
            .filter(|m| m.parameters.visible_region.height <= max_height())
            .max_by_key(|m| (m.parameters.visible_region.height, m.parameters.refresh_rate))
            .or(modes.first())
            .ok_or("no display mode")?;
        let size = best.parameters.visible_region;
        let planes = d.get_physical_device_display_plane_properties(phys).map_err(e("planes"))?.len() as u32;
        let plane = (0..planes)
            .find(|&i| d.get_display_plane_supported_displays(phys, i).is_ok_and(|v| v.contains(&display)))
            .ok_or("no display plane")?;
        let info = vk::DisplaySurfaceCreateInfoKHR::default()
            .display_mode(best.display_mode)
            .plane_index(plane)
            .transform(vk::SurfaceTransformFlagsKHR::IDENTITY)
            .global_alpha(1.0)
            .alpha_mode(vk::DisplayPlaneAlphaFlagsKHR::OPAQUE)
            .image_extent(size);
        let s = d.create_display_plane_surface(&info, None).map_err(e("display surface"))?;
        ps5_winit_set_display(size.width, size.height, best.parameters.refresh_rate);
        Ok(s)
    }
}
