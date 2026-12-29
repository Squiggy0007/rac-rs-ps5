use std::cell::Cell;
use std::collections::VecDeque;
use std::marker::PhantomData;
use std::sync::atomic::Ordering;
use std::sync::mpsc;
use std::time::{Duration, Instant};

use super::{MonitorHandle, PlatformSpecificEventLoopAttributes, WindowId, REDRAW};
use crate::error::EventLoopError;
use crate::event::{Event, StartCause, WindowEvent};
use crate::event_loop::{self, ControlFlow, DeviceEvents};
use crate::window::{CustomCursor as RootCustomCursor, CustomCursorSource, Theme, WindowId as RootWindowId};

pub struct EventLoop<T: 'static> {
    window_target: event_loop::ActiveEventLoop,
    user_events_sender: mpsc::Sender<T>,
    user_events_receiver: mpsc::Receiver<T>,
}

impl<T: 'static> EventLoop<T> {
    pub(crate) fn new(_: &PlatformSpecificEventLoopAttributes) -> Result<Self, EventLoopError> {
        let (user_events_sender, user_events_receiver) = mpsc::channel();
        Ok(Self {
            window_target: event_loop::ActiveEventLoop {
                p: ActiveEventLoop { control_flow: Cell::new(ControlFlow::default()), exit: Cell::new(false) },
                _marker: PhantomData,
            },
            user_events_sender,
            user_events_receiver,
        })
    }

    pub fn run<F>(self, mut handler: F) -> Result<(), EventLoopError>
    where
        F: FnMut(Event<T>, &event_loop::ActiveEventLoop),
    {
        let target = &self.window_target;
        let id = RootWindowId(WindowId { fd: 1 });
        let mut cause = StartCause::Init;
        loop {
            handler(Event::NewEvents(cause), target);
            if cause == StartCause::Init {
                handler(Event::Resumed, target);
                handler(Event::WindowEvent { window_id: id, event: WindowEvent::Resized(super::size()) }, target);
                handler(Event::WindowEvent { window_id: id, event: WindowEvent::Focused(true) }, target);
            }
            while let Ok(event) = self.user_events_receiver.try_recv() {
                handler(Event::UserEvent(event), target);
            }
            if REDRAW.swap(false, Ordering::SeqCst) {
                handler(Event::WindowEvent { window_id: id, event: WindowEvent::RedrawRequested }, target);
            }
            handler(Event::AboutToWait, target);
            if target.p.exiting() {
                break;
            }
            // Nothing outside the program wakes this loop, so a wait looks again every millisecond.
            let start = Instant::now();
            cause = match target.p.control_flow() {
                ControlFlow::Poll => StartCause::Poll,
                ControlFlow::Wait => {
                    if !REDRAW.load(Ordering::SeqCst) {
                        std::thread::sleep(Duration::from_millis(1));
                    }
                    StartCause::WaitCancelled { start, requested_resume: None }
                },
                ControlFlow::WaitUntil(t) => {
                    if !REDRAW.load(Ordering::SeqCst) {
                        std::thread::sleep(t.saturating_duration_since(start).min(Duration::from_millis(1)));
                    }
                    if Instant::now() >= t {
                        StartCause::ResumeTimeReached { start, requested_resume: t }
                    } else {
                        StartCause::WaitCancelled { start, requested_resume: Some(t) }
                    }
                },
            };
        }
        handler(Event::LoopExiting, target);
        Ok(())
    }

    pub fn window_target(&self) -> &event_loop::ActiveEventLoop {
        &self.window_target
    }

    pub fn create_proxy(&self) -> EventLoopProxy<T> {
        EventLoopProxy { user_events_sender: self.user_events_sender.clone() }
    }
}

pub struct EventLoopProxy<T: 'static> {
    user_events_sender: mpsc::Sender<T>,
}

impl<T> EventLoopProxy<T> {
    pub fn send_event(&self, event: T) -> Result<(), event_loop::EventLoopClosed<T>> {
        self.user_events_sender.send(event).map_err(|mpsc::SendError(x)| event_loop::EventLoopClosed(x))
    }
}

impl<T> Clone for EventLoopProxy<T> {
    fn clone(&self) -> Self {
        Self { user_events_sender: self.user_events_sender.clone() }
    }
}

impl<T> Unpin for EventLoopProxy<T> {}

pub struct ActiveEventLoop {
    control_flow: Cell<ControlFlow>,
    exit: Cell<bool>,
}

impl ActiveEventLoop {
    pub fn create_custom_cursor(&self, source: CustomCursorSource) -> RootCustomCursor {
        let _ = source.inner;
        RootCustomCursor { inner: super::PlatformCustomCursor }
    }

    pub fn primary_monitor(&self) -> Option<MonitorHandle> {
        Some(MonitorHandle)
    }

    pub fn available_monitors(&self) -> VecDeque<MonitorHandle> {
        let mut v = VecDeque::with_capacity(1);
        v.push_back(MonitorHandle);
        v
    }

    #[inline]
    pub fn listen_device_events(&self, _allowed: DeviceEvents) {}

    #[inline]
    pub fn system_theme(&self) -> Option<Theme> {
        None
    }

    #[cfg(feature = "rwh_06")]
    #[inline]
    pub fn raw_display_handle_rwh_06(
        &self,
    ) -> Result<rwh_06::RawDisplayHandle, rwh_06::HandleError> {
        Ok(rwh_06::RawDisplayHandle::Gbm(rwh_06::GbmDisplayHandle::new(std::ptr::NonNull::dangling())))
    }

    pub fn set_control_flow(&self, control_flow: ControlFlow) {
        self.control_flow.set(control_flow)
    }

    pub fn control_flow(&self) -> ControlFlow {
        self.control_flow.get()
    }

    pub(crate) fn exit(&self) {
        self.exit.set(true);
    }

    pub(crate) fn exiting(&self) -> bool {
        self.exit.get()
    }

    pub(crate) fn owned_display_handle(&self) -> OwnedDisplayHandle {
        OwnedDisplayHandle
    }
}

#[derive(Clone)]
pub(crate) struct OwnedDisplayHandle;

impl OwnedDisplayHandle {
    #[cfg(feature = "rwh_06")]
    #[inline]
    pub fn raw_display_handle_rwh_06(
        &self,
    ) -> Result<rwh_06::RawDisplayHandle, rwh_06::HandleError> {
        Ok(rwh_06::GbmDisplayHandle::new(std::ptr::NonNull::dangling()).into())
    }
}
