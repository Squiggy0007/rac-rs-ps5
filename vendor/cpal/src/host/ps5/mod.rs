//! PS5 homebrew backend: the console's main output, 48 kHz stereo, fed by a thread of its own.

use std::fmt;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use crate::{
    traits::{DeviceTrait, HostTrait, StreamTrait},
    Data, DeviceDescription, DeviceDescriptionBuilder, DeviceId, Error, FrameCount,
    InputCallbackInfo, OutputCallbackInfo, SampleFormat, StreamConfig, StreamInstant,
    OutputStreamTimestamp, SupportedBufferSize, SupportedStreamConfig, SupportedStreamConfigRange,
};

const RATE: u32 = 48_000;
/// Frames per block (5.3 ms); larger blocks are tried if the console refuses.
const BLOCKS: [u32; 3] = [256, 512, 1024];

extern "C" {
    fn ps5_audio_open(frames: u32, detail: *mut i32) -> i32;
    fn ps5_audio_output(port: i32, frames: *const i16) -> i32;
    fn ps5_audio_close(port: i32) -> i32;
    fn pthread_self() -> *mut std::ffi::c_void;
    fn scePthreadSetprio(thread: *mut std::ffi::c_void, priority: i32) -> i32;
}

pub struct Devices(bool);

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Device;

impl fmt::Display for Device {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let desc = self.description().map_err(|_| fmt::Error)?;
        f.write_str(desc.name())
    }
}

pub struct Host;

struct Shared {
    playing: AtomicBool,
    stop: AtomicBool,
}

pub struct Stream {
    shared: Arc<Shared>,
    start: Instant,
    frames: u32,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Drop for Stream {
    fn drop(&mut self) {
        self.shared.stop.store(true, Ordering::SeqCst);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

fn since(start: Instant, extra: Duration) -> StreamInstant {
    let d = start.elapsed() + extra;
    StreamInstant::new(d.as_secs(), d.subsec_nanos())
}

fn no_input() -> Error {
    Error::from(crate::ErrorKind::UnsupportedOperation)
}

// Compile-time assertion that Stream is Send and Sync
crate::assert_stream_send!(Stream);
crate::assert_stream_sync!(Stream);

#[derive(Clone)]
pub struct SupportedInputConfigs;
#[derive(Clone)]
pub struct SupportedOutputConfigs(bool);

impl Host {
    #[allow(dead_code)]
    pub fn new() -> Result<Self, Error> {
        Ok(Self)
    }
}

impl DeviceTrait for Device {
    type SupportedInputConfigs = SupportedInputConfigs;
    type SupportedOutputConfigs = SupportedOutputConfigs;
    type Stream = Stream;

    fn description(&self) -> Result<DeviceDescription, Error> {
        Ok(DeviceDescriptionBuilder::new("PS5 main output").build())
    }

    fn id(&self) -> Result<DeviceId, Error> {
        Ok(DeviceId::new(crate::platform::HostId::Ps5, ""))
    }

    fn supported_input_configs(&self) -> Result<SupportedInputConfigs, Error> {
        Ok(SupportedInputConfigs)
    }

    fn supported_output_configs(&self) -> Result<SupportedOutputConfigs, Error> {
        Ok(SupportedOutputConfigs(true))
    }

    fn default_input_config(&self) -> Result<SupportedStreamConfig, Error> {
        Err(no_input())
    }

    fn default_output_config(&self) -> Result<SupportedStreamConfig, Error> {
        Ok(SupportedStreamConfig::new(2, RATE, SupportedBufferSize::Unknown, SampleFormat::F32))
    }

    fn build_input_stream_raw<D, E>(
        &self,
        _config: StreamConfig,
        _sample_format: SampleFormat,
        _data_callback: D,
        _error_callback: E,
        _timeout: Option<Duration>,
    ) -> Result<Self::Stream, Error>
    where
        D: FnMut(&Data, &InputCallbackInfo) + Send + 'static,
        E: FnMut(Error) + Send + 'static,
    {
        Err(no_input())
    }

    /// Create an output stream.
    fn build_output_stream_raw<D, E>(
        &self,
        config: StreamConfig,
        sample_format: SampleFormat,
        mut data_callback: D,
        mut error_callback: E,
        _timeout: Option<Duration>,
    ) -> Result<Self::Stream, Error>
    where
        D: FnMut(&mut Data, &OutputCallbackInfo) + Send + 'static,
        E: FnMut(Error) + Send + 'static,
    {
        if sample_format != SampleFormat::F32 || config.channels != 2 || config.sample_rate != RATE {
            return Err(Error::from(crate::ErrorKind::UnsupportedConfig));
        }
        let mut detail = 0;
        let (port, frames) = BLOCKS
            .iter()
            .map(|&n| (unsafe { ps5_audio_open(n, &mut detail) }, n))
            .find(|&(p, _)| p >= 0)
            .ok_or_else(|| Error::from(crate::ErrorKind::DeviceNotAvailable))?;
        let shared = Arc::new(Shared { playing: AtomicBool::new(false), stop: AtomicBool::new(false) });
        let (state, start) = (shared.clone(), Instant::now());
        let thread = std::thread::Builder::new()
            .name("audio out".into())
            .spawn(move || {
                // Before the game's threads (700): a block is 5.3 ms, and a late one is heard as a crackle.
                unsafe { scePthreadSetprio(pthread_self(), 400) };
                let samples = frames as usize * 2;
                let mut mix = vec![0f32; samples];
                let mut out = vec![0i16; samples];
                let block = Duration::from_nanos(frames as u64 * 1_000_000_000 / RATE as u64);
                while !state.stop.load(Ordering::SeqCst) {
                    if state.playing.load(Ordering::SeqCst) {
                        let info = OutputCallbackInfo {
                            timestamp: OutputStreamTimestamp { callback: since(start, Duration::ZERO), playback: since(start, 2 * block) },
                        };
                        // SAFETY: `mix` holds `samples` f32 values and outlives the call.
                        let mut data = unsafe { Data::from_parts(mix.as_mut_ptr().cast(), samples, SampleFormat::F32) };
                        data_callback(&mut data, &info);
                        for (o, m) in out.iter_mut().zip(&mix) {
                            *o = (m.clamp(-1.0, 1.0) * 32767.0) as i16;
                        }
                    } else {
                        out.fill(0);
                    }
                    // Blocks until the console has room, which sets the pace.
                    if unsafe { ps5_audio_output(port, out.as_ptr()) } < 0 {
                        error_callback(Error::from(crate::ErrorKind::DeviceNotAvailable));
                        break;
                    }
                }
                unsafe { ps5_audio_close(port) };
            })
            .map_err(|_| Error::from(crate::ErrorKind::DeviceNotAvailable))?;
        Ok(Stream { shared, start, frames, thread: Some(thread) })
    }
}

impl HostTrait for Host {
    type Devices = Devices;
    type Device = Device;

    fn is_available() -> bool {
        true
    }

    fn devices(&self) -> Result<Self::Devices, Error> {
        Ok(Devices(true))
    }

    fn default_input_device(&self) -> Option<Self::Device> {
        None
    }

    fn default_output_device(&self) -> Option<Self::Device> {
        Some(Device)
    }
}

impl StreamTrait for Stream {
    fn play(&self) -> Result<(), Error> {
        self.shared.playing.store(true, Ordering::SeqCst);
        Ok(())
    }

    fn pause(&self) -> Result<(), Error> {
        self.shared.playing.store(false, Ordering::SeqCst);
        Ok(())
    }

    fn now(&self) -> StreamInstant {
        since(self.start, Duration::ZERO)
    }

    fn buffer_size(&self) -> Result<FrameCount, Error> {
        Ok(self.frames)
    }
}

impl Iterator for Devices {
    type Item = Device;

    fn next(&mut self) -> Option<Self::Item> {
        std::mem::take(&mut self.0).then_some(Device)
    }
}

impl Iterator for SupportedInputConfigs {
    type Item = SupportedStreamConfigRange;

    fn next(&mut self) -> Option<Self::Item> {
        None
    }
}

impl Iterator for SupportedOutputConfigs {
    type Item = SupportedStreamConfigRange;

    fn next(&mut self) -> Option<Self::Item> {
        std::mem::take(&mut self.0).then_some(SupportedStreamConfigRange {
            channels: 2,
            min_sample_rate: RATE,
            max_sample_rate: RATE,
            buffer_size: SupportedBufferSize::Unknown,
            sample_format: SampleFormat::F32,
        })
    }
}
