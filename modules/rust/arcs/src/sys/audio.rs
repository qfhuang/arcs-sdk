//! FFI binding for drivers/lisa_audio/lisa_audio.h
//!
//! Playback subset: play_config / play_write / play_control (start/flush/stop
//! via the IOCTL cmd codes). Record + callback ops are declared in the vtable
//! for correct field offsets but not wrapped here. play_write copies into the
//! driver's buffer pool and blocks when the pool is full (DMA drains it).
//!
//! Hand-written **subset** (enum values as `const`, only the play path wrapped)
//! — intentionally NOT routed through bindgen-drift, like sys/display.rs.

use crate::sys::device::LisaDevice;
use core::ffi::{c_int, c_void};

// ── enum values (C enum = 4-byte int → u32) ──────────────────────────
// lisa_audio_rate_t
pub const RATE_8K: u32 = 8000;
pub const RATE_16K: u32 = 16000;
pub const RATE_48K: u32 = 48000;
// lisa_audio_channel_t
pub const CH_LEFT: u32 = 0x01;
pub const CH_RIGHT: u32 = 0x02;
pub const CH_STEREO: u32 = 0x03;
// lisa_audio_bits_t (value = bytes per sample)
pub const BIT_16: u32 = 2;
pub const BIT_24: u32 = 3;
pub const BIT_32: u32 = 4;

// lisa_audio_ioctl_cmd_t — play control commands (passed to play_control)
pub const IOCTL_PLAY_START: u32 = 0x20;
pub const IOCTL_PLAY_STOP: u32 = 0x21;
pub const IOCTL_PLAY_SET_GAIN: u32 = 0x22;
pub const IOCTL_PLAY_FLUSH: u32 = 0x27;

#[repr(C)]
pub struct AudioFormat {
    pub sample_rate: u32, // lisa_audio_rate_t
    pub channels: u32,    // lisa_audio_channel_t
    pub sample_bits: u32, // lisa_audio_bits_t
}

#[repr(C)]
pub struct AudioGain {
    pub analog_gain: i8,
    pub digital_gain: i8,
}

#[repr(C)]
pub struct AudioPlayConfig {
    pub format: AudioFormat,
    pub gain: AudioGain,
    pub buffer_count: u8,
    pub buffer_samples: u16,
}

#[repr(C)]
pub struct AudioRecordConfig {
    pub format: AudioFormat,
    pub gain: AudioGain,
    pub enable_hpf: bool,
    pub differential_input: bool,
}

#[repr(C)]
pub struct AudioEvent {
    pub record_buffer: *const c_void,
    pub echo_buffer: *const c_void,
    pub record_samples: u32,
    pub echo_samples: u32,
}

/// `lisa_audio_callback_t` — `void (*)(const lisa_audio_event_t *, void *)`.
pub type AudioCallback = unsafe extern "C" fn(*const AudioEvent, *mut c_void);

// ── api vtable (mirrors lisa_audio_api_t) ────────────────────────────
#[repr(C)]
pub struct AudioApi {
    pub register_callback:
        Option<unsafe extern "C" fn(*mut LisaDevice, Option<AudioCallback>, *mut c_void) -> c_int>,
    pub unregister_callback:
        Option<unsafe extern "C" fn(*mut LisaDevice, Option<AudioCallback>) -> c_int>,
    pub record_config:
        Option<unsafe extern "C" fn(*mut LisaDevice, *const AudioRecordConfig) -> c_int>,
    pub record_control: Option<unsafe extern "C" fn(*mut LisaDevice, u32, *mut c_void) -> c_int>,
    pub play_config: Option<unsafe extern "C" fn(*mut LisaDevice, *const AudioPlayConfig) -> c_int>,
    pub play_write: Option<unsafe extern "C" fn(*mut LisaDevice, *const c_void, u32) -> c_int>,
    pub play_get_buffer:
        Option<unsafe extern "C" fn(*mut LisaDevice, *mut *mut c_void, u32) -> c_int>,
    pub play_control: Option<unsafe extern "C" fn(*mut LisaDevice, u32, *mut c_void) -> c_int>,
    pub ioctl: Option<unsafe extern "C" fn(*mut LisaDevice, u8, *mut c_void) -> c_int>,
}

extern "C" {
    pub fn arcs_rust_dev_get_api(dev: *mut LisaDevice) -> *const c_void;
}

/// # Safety
/// `dev` valid audio device; `cfg` points to an initialised `AudioPlayConfig`.
#[inline]
pub unsafe fn play_config(dev: *mut LisaDevice, cfg: *const AudioPlayConfig) -> c_int {
    let api = unsafe { arcs_rust_dev_get_api(dev) as *const AudioApi };
    if api.is_null() {
        return -1;
    }
    match unsafe { (*api).play_config } {
        Some(f) => unsafe { f(dev, cfg) },
        None => -6,
    }
}

/// Returns the number of samples written (>= 0) or a negative error code.
///
/// # Safety
/// `dev` valid audio device; `buffer` points to `samples` PCM samples.
#[inline]
pub unsafe fn play_write(dev: *mut LisaDevice, buffer: *const c_void, samples: u32) -> c_int {
    let api = unsafe { arcs_rust_dev_get_api(dev) as *const AudioApi };
    if api.is_null() {
        return -1;
    }
    match unsafe { (*api).play_write } {
        Some(f) => unsafe { f(dev, buffer, samples) },
        None => -6,
    }
}

/// Issue a play control command (`IOCTL_PLAY_*`).
///
/// # Safety
/// `dev` valid audio device; `arg` as required by `cmd` (NULL for start/stop/
/// flush).
#[inline]
pub unsafe fn play_control(dev: *mut LisaDevice, cmd: u32, arg: *mut c_void) -> c_int {
    let api = unsafe { arcs_rust_dev_get_api(dev) as *const AudioApi };
    if api.is_null() {
        return -1;
    }
    match unsafe { (*api).play_control } {
        Some(f) => unsafe { f(dev, cmd, arg) },
        None => -6,
    }
}
