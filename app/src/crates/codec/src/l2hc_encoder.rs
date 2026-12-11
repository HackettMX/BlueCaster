//! In-process wrapper of the bundled L2HC encoder.

use l2hc_sys::NativeEncoder;

use crate::l2hc::{BITS, CHANNELS, FRAME_SAMPLES, LIVE_PROFILE, SAMPLE_RATE};
use crate::{CodecKind, Encoded, Encoder, EncoderConfig, EncoderDetails, EncoderError, Pcm, PcmFormat};

const SAMPLES: usize = FRAME_SAMPLES * CHANNELS as usize;
const _: () = assert!(SAMPLES == l2hc_sys::PCM_SAMPLES);
const KIND: CodecKind = CodecKind::L2hc;

pub(super) struct L2hcEncoder {
    native: NativeEncoder,
}

impl L2hcEncoder {
    pub(super) fn new(config: &EncoderConfig) -> Result<Self, EncoderError> {
        let kbps = LIVE_PROFILE.kbps();
        if (config.sample_rate, config.channels, config.bits_per_sample) != (SAMPLE_RATE, CHANNELS, BITS) {
            return Err(EncoderError::Unsupported { codec: KIND, what: "requires 48 kHz, stereo, 24-bit PCM".into() });
        }
        if let Err(required) = LIVE_PROFILE.chunk_bytes(config.mtu.into()) {
            return Err(EncoderError::Unsupported {
                codec: KIND,
                what: format!("{kbps} kbps needs at least {required} media payload bytes"),
            });
        }
        let mut native = NativeEncoder::new()
            .ok_or_else(|| EncoderError::Init { codec: KIND, what: "native context allocation failed".into() })?;
        native
            .set_bitrate(kbps)
            .map_err(|code| EncoderError::Init { codec: KIND, what: format!("setting {kbps} kbps failed ({code})") })?;
        tracing::info!(
            "L2HC 0x4C37 compatibility: fixed legacy encoder target {kbps} kbps ({} bytes/10 ms, media MTU {}). The receiver did not negotiate this bitrate.",
            LIVE_PROFILE.frame_bytes(),
            config.mtu,
        );
        Ok(Self { native })
    }
}

impl Encoder for L2hcEncoder {
    fn kind(&self) -> CodecKind {
        KIND
    }

    fn pcm_format(&self) -> PcmFormat {
        PcmFormat::I32
    }

    fn pcm_frames_per_encode(&self) -> usize {
        FRAME_SAMPLES
    }

    fn max_output_bytes(&self) -> usize {
        LIVE_PROFILE.frame_bytes()
    }

    fn encode(&mut self, pcm: Pcm<'_>, out: &mut [u8]) -> Result<Encoded, EncoderError> {
        let Pcm::I32(samples) = pcm else {
            return Err(EncoderError::Unsupported { codec: KIND, what: "requires MSB-aligned i32 PCM".into() });
        };
        let samples = <&[i32; SAMPLES]>::try_from(samples)
            .map_err(|_| EncoderError::InputLength { expected: SAMPLES, got: samples.len() })?;
        let bytes = LIVE_PROFILE.frame_bytes();
        if out.len() < bytes {
            return Err(EncoderError::OutputTooSmall { have: out.len(), need: bytes });
        }
        let written = self
            .native
            .encode(samples, out)
            .map_err(|status| EncoderError::Encode { codec: KIND, what: format!("native result {status}") })?;
        if written != bytes {
            return Err(EncoderError::Encode {
                codec: KIND,
                what: format!("native encoder wrote {written} bytes; expected {bytes}"),
            });
        }
        Ok(Encoded { bytes: written, frames: 1 })
    }

    fn bitrate_kbps(&self) -> u32 {
        LIVE_PROFILE.kbps().into()
    }

    fn reset(&mut self) {
        self.native.reset();
    }

    fn details(&self) -> EncoderDetails {
        EncoderDetails { frame_bytes: Some(LIVE_PROFILE.frame_bytes() as u32), ..Default::default() }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{PeerParams, Quality};

    #[test]
    fn live_uses_960_from_the_first_frame_even_if_abr_is_requested() {
        let mut config = EncoderConfig {
            sample_rate: SAMPLE_RATE,
            channels: CHANNELS,
            quality: Quality::High,
            mtu: 600,
            bits_per_sample: BITS,
            abr: true,
            peer: PeerParams::default(),
        };
        assert!(L2hcEncoder::new(&config).is_err());
        config.mtu = 601;
        let mut enc = L2hcEncoder::new(&config).unwrap();
        assert!(!enc.abr_active());
        assert_eq!(enc.bitrate_kbps(), 960);
        assert_eq!(enc.details().frame_bytes, Some(1200));
        let mut out = [0; l2hc_sys::MAX_FRAME_BYTES];
        let pcm = [1 << 27; SAMPLES];
        for depth in [0, 12, 64, 0] {
            enc.abr_adjust(depth);
            assert!(!enc.reduce(true));
            let frame = enc.encode(Pcm::I32(&pcm), &mut out).unwrap();
            assert_eq!(frame, Encoded { bytes: 1200, frames: 1 });
        }
        enc.reset();
        enc.abr_reset();
        assert_eq!(enc.encode(Pcm::I32(&pcm), &mut out).unwrap().bytes, 1200);

        config.mtu = 883;
        let mut enc = L2hcEncoder::new(&config).unwrap();
        assert_eq!(enc.bitrate_kbps(), 960);
        assert_eq!(enc.encode(Pcm::I32(&pcm), &mut out).unwrap().bytes, 1200);
    }
}
