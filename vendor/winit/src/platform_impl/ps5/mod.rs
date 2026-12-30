//! PS5 homebrew backend: one full-screen window on the console's one display, no keyboard or mouse events.
//! The controller does not go through winit. Based on winit's orbital backend (Apache-2.0).
use std::fmt::{self, Display, Formatter};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use smol_str::SmolStr;

use crate::dpi::{PhysicalPosition, PhysicalSize};
use crate::keyboard::Key;

pub(crate) use self::event_loop::{ActiveEventLoop, EventLoop, EventLoopProxy, OwnedDisplayHandle};
mod event_loop;
pub use self::window::Window;
mod window;

/// The size of the picture (width << 32 | height); the app sets it from the display before the window opens.
static SIZE: AtomicU64 = AtomicU64::new((1920 << 32) | 1080);
static REFRESH_MHZ: AtomicU64 = AtomicU64::new(59940);
static MEASURED: AtomicBool = AtomicBool::new(false);
pub(crate) static REDRAW: AtomicBool = AtomicBool::new(false);

#[no_mangle]
pub extern "C" fn ps5_winit_set_display(width: u32, height: u32, refresh_mhz: u32) {
    SIZE.store((width as u64) << 32 | height as u64, Ordering::SeqCst);
    // what was measured (`ps5_winit_set_refresh`) stands: the driver may name a mode the display is not in
    if !MEASURED.load(Ordering::SeqCst) {
        REFRESH_MHZ.store(refresh_mhz as u64, Ordering::SeqCst);
    }
}
/// The rate measured on the display itself; from then on it alone counts.
#[no_mangle]
pub extern "C" fn ps5_winit_set_refresh(refresh_mhz: u32) {
    MEASURED.store(true, Ordering::SeqCst);
    REFRESH_MHZ.store(refresh_mhz as u64, Ordering::SeqCst);
}
pub(crate) fn size() -> PhysicalSize<u32> {
    let s = SIZE.load(Ordering::SeqCst);
    PhysicalSize::new((s >> 32) as u32, s as u32)
}

#[derive(Default, Debug, Copy, Clone, PartialEq, Eq, Hash)]
pub(crate) struct PlatformSpecificEventLoopAttributes {}

#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct WindowId {
    fd: u64,
}

impl WindowId {
    pub const fn dummy() -> Self {
        WindowId { fd: u64::MAX }
    }
}

impl From<WindowId> for u64 {
    fn from(id: WindowId) -> Self {
        id.fd
    }
}

impl From<u64> for WindowId {
    fn from(fd: u64) -> Self {
        Self { fd }
    }
}

#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct DeviceId;

impl DeviceId {
    pub const fn dummy() -> Self {
        DeviceId
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct PlatformSpecificWindowAttributes;

#[derive(Clone, Debug)]
pub struct OsError;

impl Display for OsError {
    fn fmt(&self, f: &mut Formatter<'_>) -> Result<(), fmt::Error> {
        f.write_str("not available on PS5")
    }
}

pub(crate) use crate::cursor::{
    NoCustomCursor as PlatformCustomCursor, NoCustomCursor as PlatformCustomCursorSource,
};
pub(crate) use crate::icon::NoIcon as PlatformIcon;

#[derive(Clone, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct MonitorHandle;

impl MonitorHandle {
    pub fn name(&self) -> Option<String> {
        Some("TV".to_owned())
    }

    pub fn size(&self) -> PhysicalSize<u32> {
        size()
    }

    pub fn position(&self) -> PhysicalPosition<i32> {
        (0, 0).into()
    }

    pub fn scale_factor(&self) -> f64 {
        1.0
    }

    pub fn refresh_rate_millihertz(&self) -> Option<u32> {
        Some(REFRESH_MHZ.load(Ordering::SeqCst) as u32)
    }

    pub fn video_modes(&self) -> impl Iterator<Item = VideoModeHandle> {
        let size = self.size().into();
        std::iter::once(VideoModeHandle {
            size,
            bit_depth: 32,
            refresh_rate_millihertz: REFRESH_MHZ.load(Ordering::SeqCst) as u32,
            monitor: self.clone(),
        })
    }
}

#[derive(Clone, Debug, Eq, Hash, PartialEq)]
pub struct VideoModeHandle {
    size: (u32, u32),
    bit_depth: u16,
    refresh_rate_millihertz: u32,
    monitor: MonitorHandle,
}

impl VideoModeHandle {
    pub fn size(&self) -> PhysicalSize<u32> {
        self.size.into()
    }

    pub fn bit_depth(&self) -> u16 {
        self.bit_depth
    }

    pub fn refresh_rate_millihertz(&self) -> u32 {
        self.refresh_rate_millihertz
    }

    pub fn monitor(&self) -> MonitorHandle {
        self.monitor.clone()
    }
}

#[derive(Debug, Clone, Eq, PartialEq, Hash)]
pub struct KeyEventExtra {
    pub key_without_modifiers: Key,
    pub text_with_all_modifiers: Option<SmolStr>,
}
