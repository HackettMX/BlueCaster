//! Huawei L2HC AVDTP profiles and shared packet layout.

use crate::CodecKind;
use crate::caps::{ConfigRequest, Configuration, RemoteSep};

pub const FRAME_SAMPLES: usize = 480;
pub const SAMPLE_RATE: u32 = 48_000;
pub const CHANNELS: u32 = 2;
pub const BITS: u8 = 24;
pub const LIVE_PROFILE: Profile = Profile::Kbps960;
pub const COMPAT_CODEC_ID: u16 = 0x4C37;
/// Reference 48 kHz / 24-bit stereo CIE. This is not a bitrate declaration
/// for the bundled legacy encoder and must not be rewritten for longer frames.
pub const COMPAT_CODEC_INFO: [u8; 10] = [0x7d, 2, 0, 0, 0x37, 0x4c, 2, 4, 1, 0x60];

pub const fn frame_bytes(kbps: u16) -> usize {
    kbps as usize * 10 / 8
}

/// Codec bytes per RTP packet for a supported frame size.
pub fn frame_chunk_bytes(frame: usize, media_limit: usize) -> Option<Result<usize, usize>> {
    Some(Profile::from_frame_bytes(frame)?.chunk_bytes(media_limit))
}

fn chunk_bytes(frame: usize, media_limit: usize, max_packets: usize) -> Result<usize, usize> {
    for packets in 1..=max_packets {
        let chunk = frame.div_ceil(packets);
        if media_limit > chunk {
            return Ok(chunk);
        }
    }
    Err(1 + frame.div_ceil(max_packets))
}

pub(crate) const VENDOR_ID: u32 = 0x0000_027D;
pub(crate) const CODEC_ID: u16 = 0x4C35;

const BITS_24: u8 = 0x02;
const RATE_48K: u8 = 0x04;
const FRAME_10_MS: u8 = 0x00;

/// The test uses 48 kHz, 24-bit stereo and 10-ms frames.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum Profile {
    #[default]
    Kbps320,
    Kbps480,
    Kbps640,
    Kbps960,
}

impl Profile {
    pub const fn kbps(self) -> u16 {
        match self {
            Self::Kbps320 => 320,
            Self::Kbps480 => 480,
            Self::Kbps640 => 640,
            Self::Kbps960 => 960,
        }
    }

    pub const fn frame_bytes(self) -> usize {
        frame_bytes(self.kbps())
    }

    pub const fn media_bytes(self) -> usize {
        1 + self.frame_bytes()
    }

    /// Codec bytes per RTP packet; the supplied limit excludes RTP but
    /// includes the one-byte L2HC header. Balance the two 960 fragments.
    pub fn chunk_bytes(self, media_limit: usize) -> Result<usize, usize> {
        chunk_bytes(self.frame_bytes(), media_limit, if self == Self::Kbps960 { 2 } else { 1 })
    }

    pub const fn from_frame_bytes(bytes: usize) -> Option<Self> {
        match bytes {
            400 => Some(Self::Kbps320),
            600 => Some(Self::Kbps480),
            800 => Some(Self::Kbps640),
            1200 => Some(Self::Kbps960),
            _ => None,
        }
    }

    const fn rate_flag(self) -> u8 {
        match self {
            Self::Kbps320 => 0x01,
            Self::Kbps480 => 0x02,
            Self::Kbps640 => 0x04,
            Self::Kbps960 => 0x08,
        }
    }

    pub const fn codec_info(self) -> [u8; 10] {
        codec_info(self.rate_flag())
    }
}

// Vendor/codec IDs (LE), then depth, sample frequency, high-bitrate and
// low-bitrate/frame-length flags, from L2HC-native-linux's SPA build.
const fn codec_info(rates: u8) -> [u8; 10] {
    [0x7D, 0x02, 0, 0, 0x35, 0x4C, BITS_24, RATE_48K, rates, FRAME_10_MS]
}

/// Capabilities of the on-demand local SEP. SET_CONFIGURATION picks one rate.
pub const LOCAL_CAPS: [u8; 10] = codec_info(
    Profile::Kbps320.rate_flag()
        | Profile::Kbps480.rate_flag()
        | Profile::Kbps640.rate_flag()
        | Profile::Kbps960.rate_flag(),
);

/// One free advertised endpoint, kept apart from playable codec capabilities.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Peer {
    seid: u8,
    rates: u8,
}

impl Peer {
    pub(crate) fn from_capabilities(seid: u8, info: &[u8]) -> Self {
        let rates = if info.len() >= LOCAL_CAPS.len() && info[6] & BITS_24 != 0 && info[7] & RATE_48K != 0 {
            info[8]
        } else {
            0
        };
        Self { seid, rates }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, thiserror::Error)]
pub enum ProbeError {
    #[error("no free audio sink endpoint for L2HC")]
    NoFreeSink,
    #[error("the advertised L2HC endpoints do not list the requested profile")]
    ProfileNotListed,
}

/// Use an advertised endpoint matching the requested rate or, only when
/// unadvertised, deliberately force that profile on the fallback audio SEP.
pub(crate) fn configuration(
    peers: &[Peer],
    fallback: Option<RemoteSep>,
    profile: Profile,
) -> Result<(Configuration, bool), ProbeError> {
    let (seid, advertised) = if peers.is_empty() {
        (fallback.ok_or(ProbeError::NoFreeSink)?.seid, false)
    } else {
        let peer = peers.iter().find(|peer| peer.rates & profile.rate_flag() != 0);
        (peer.ok_or(ProbeError::ProfileNotListed)?.seid, true)
    };
    if !(1..=62).contains(&seid) {
        return Err(ProbeError::NoFreeSink);
    }
    Ok((
        Configuration {
            kind: CodecKind::L2hc,
            remote_seid: seid,
            request: ConfigRequest::Vendor(profile.codec_info().to_vec()),
        },
        advertised,
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn live_profile_fits_in_at_most_two_packets() {
        assert_eq!(LIVE_PROFILE.kbps(), 960);
        assert_eq!(LIVE_PROFILE.chunk_bytes(600), Err(601));
        assert_eq!(LIVE_PROFILE.chunk_bytes(601), Ok(600));
        assert_eq!(LIVE_PROFILE.chunk_bytes(883), Ok(600));
        assert_eq!(LIVE_PROFILE.chunk_bytes(1201), Ok(1200));
        assert_eq!(frame_chunk_bytes(1280, 883), None);
    }
}
