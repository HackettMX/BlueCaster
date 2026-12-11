//! Safe interface to the bundled L2HC encoder, fixed at 48 kHz stereo
//! with MSB-aligned 24-bit PCM and 10 ms frames.

use std::ffi::c_void;
use std::ptr::NonNull;
use std::sync::Mutex;

pub const PCM_SAMPLES: usize = 480 * 2;
pub const MAX_KBPS: u16 = 960;
pub const MAX_FRAME_BYTES: usize = MAX_KBPS as usize * 10 / 8;

pub struct NativeEncoder(NonNull<c_void>);

unsafe extern "C" {
    fn l2hc_native_create() -> *mut c_void;
    fn l2hc_native_destroy(encoder: *mut c_void);
    fn l2hc_native_reset(encoder: *mut c_void);
    fn l2hc_native_set_bitrate(encoder: *mut c_void, kbps: u16) -> i32;
    fn l2hc_native_encode(encoder: *mut c_void, pcm: *const i32, samples: usize, out: *mut u8, capacity: usize) -> i32;
}

// Context creation populates a process-wide table once. Subsequent reads
// during encoding only touch the now-immutable table and per-context state.
static CREATE: Mutex<()> = Mutex::new(());

// SAFETY: a context is exclusively owned and all calls are synchronous.
unsafe impl Send for NativeEncoder {}

impl NativeEncoder {
    pub fn new() -> Option<Self> {
        let _guard = CREATE.lock().unwrap_or_else(|e| e.into_inner());
        // SAFETY: the C allocator is serialized for shared initialization.
        NonNull::new(unsafe { l2hc_native_create() }).map(Self)
    }

    pub fn set_bitrate(&mut self, kbps: u16) -> Result<(), i32> {
        // SAFETY: the C API validates the bitrate before touching this live context.
        let result = unsafe { l2hc_native_set_bitrate(self.0.as_ptr(), kbps) };
        if result == 0 { Ok(()) } else { Err(result) }
    }

    pub fn reset(&mut self) {
        // SAFETY: the context is live and exclusively borrowed.
        unsafe { l2hc_native_reset(self.0.as_ptr()) };
    }

    pub fn encode(&mut self, pcm: &[i32; PCM_SAMPLES], out: &mut [u8]) -> Result<usize, i32> {
        // SAFETY: the checked sizes describe valid nonoverlapping buffers
        // and the C function does not retain either pointer.
        let result =
            unsafe { l2hc_native_encode(self.0.as_ptr(), pcm.as_ptr(), pcm.len(), out.as_mut_ptr(), out.len()) };
        usize::try_from(result).map_err(|_| result)
    }
}

impl Drop for NativeEncoder {
    fn drop(&mut self) {
        // SAFETY: this instance owns the context returned by C.
        unsafe { l2hc_native_destroy(self.0.as_ptr()) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frames_and_output_capacity() {
        let mut enc = NativeEncoder::new().unwrap();
        let pcm = [i32::MAX; PCM_SAMPLES];
        let mut out = [0; MAX_FRAME_BYTES];
        assert_eq!(enc.set_bitrate(999), Err(-1));
        assert_eq!(enc.set_bitrate(1024), Err(-1));
        assert_eq!(enc.set_bitrate(MAX_KBPS + 4), Err(-1));
        for (rate, size) in [(320, 400), (480, 600), (640, 800), (960, 1200)] {
            enc.set_bitrate(rate).unwrap();
            assert_eq!(enc.encode(&pcm, &mut out[..size - 1]), Err(-2));
            assert_eq!(enc.encode(&pcm, &mut out[..size]), Ok(size));
            assert_eq!(out[0], 0x5c);
        }
    }

    #[test]
    fn bitrate_changes_preserve_history_but_stream_reset_clears_it() {
        let mut enc = NativeEncoder::new().unwrap();
        let mut baseline = NativeEncoder::new().unwrap();
        let tone = std::array::from_fn(|i| if i % 67 < 33 { 1 << 30 } else { -(1 << 30) });
        let silence = [0; PCM_SAMPLES];
        let (mut switched, mut expected) = ([0; MAX_FRAME_BYTES], [0; MAX_FRAME_BYTES]);
        baseline.set_bitrate(960).unwrap();
        enc.encode(&tone, &mut switched).unwrap();
        baseline.encode(&tone, &mut expected).unwrap();
        enc.set_bitrate(960).unwrap();
        enc.encode(&silence, &mut switched).unwrap();
        baseline.encode(&silence, &mut expected).unwrap();
        assert_eq!(switched, expected);

        enc.encode(&tone, &mut switched).unwrap();
        enc.reset();
        enc.encode(&silence, &mut switched).unwrap();
        baseline.encode(&silence, &mut expected).unwrap();
        assert_eq!(switched, expected);
    }
}
