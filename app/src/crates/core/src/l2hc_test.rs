//! Local playback test for the experimental L2HC negotiation profiles.
//! The clip generator uses the bundled encoder: see tools/l2hc/make_test_clip.py.

use std::fmt;
use std::fs::File;
use std::io::{self, Read};
use std::path::Path;
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::thread;
use std::time::{Duration, Instant};

use bt_host::BtHost;
use bt_host::media::{MAX_MEDIA_PACKET_SIZE, MediaPacket};
use codec::l2hc::Profile;
use win_sys::mmcss::{MmcssGuard, MmcssTask};

use crate::messages::Msg;
use crate::service::Inner;

const HEADER_LEN: usize = b"BC-L2HC320\n".len();
const MAX_CLIP_BYTES: usize = HEADER_LEN + MAX_FRAMES * Profile::Kbps960.frame_bytes();
const FRAME_SAMPLES: u32 = 480;
const PERIOD: Duration = Duration::from_millis(10);
const MAX_FRAMES: usize = 3000;
/// A short, externally encoded clip for a single 48 kHz / 24-bit test profile.
#[derive(Clone, PartialEq, Eq)]
pub struct Clip {
    profile: Profile,
    data: Arc<[u8]>,
}

impl fmt::Debug for Clip {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("L2hcTestClip").field("profile", &self.profile).field("frames", &self.frames().len()).finish()
    }
}

impl Clip {
    pub fn read(path: &Path) -> io::Result<Self> {
        if !path.metadata()?.is_file() {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "expected a regular test clip file"));
        }
        let mut bytes = Vec::new();
        File::open(path)?.take((MAX_CLIP_BYTES + 1) as u64).read_to_end(&mut bytes)?;
        Self::parse(&bytes)
    }

    fn parse(bytes: &[u8]) -> io::Result<Self> {
        let profile = match bytes.get(..HEADER_LEN) {
            Some(b"BC-L2HC320\n") => Profile::Kbps320,
            Some(b"BC-L2HC480\n") => Profile::Kbps480,
            Some(b"BC-L2HC640\n") => Profile::Kbps640,
            Some(b"BC-L2HC960\n") => Profile::Kbps960,
            _ => return Err(io::Error::new(io::ErrorKind::InvalidData, "expected a BC-L2HC320/480/640/960 header")),
        };
        let frames = &bytes[HEADER_LEN..];
        let size = profile.frame_bytes();
        if frames.is_empty() || !frames.len().is_multiple_of(size) || frames.len() / size > MAX_FRAMES {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("expected 1 to {MAX_FRAMES} complete {size}-byte frames"),
            ));
        }
        Ok(Self { profile, data: frames.into() })
    }

    pub(crate) fn profile(&self) -> Profile {
        self.profile
    }

    fn frames(&self) -> impl ExactSizeIterator<Item = &[u8]> {
        self.data.chunks_exact(self.profile.frame_bytes())
    }

    pub(crate) fn prepare(&self, mtu: u16) -> Result<PreparedPlayback<'_>, usize> {
        Ok(PreparedPlayback { clip: self, chunk_bytes: chunk_bytes(self.profile, mtu)? })
    }
}

pub(crate) struct PreparedPlayback<'a> {
    clip: &'a Clip,
    chunk_bytes: usize,
}

fn chunk_bytes(profile: Profile, media_limit: u16) -> Result<usize, usize> {
    profile.chunk_bytes(usize::from(media_limit).min(MAX_MEDIA_PACKET_SIZE))
}

fn packet(fragment: &[u8], index: u32, starts_frame: bool) -> MediaPacket {
    let len = 1 + fragment.len();
    let mut packet = MediaPacket { len: len as u16, timestamp: index * FRAME_SAMPLES, ..Default::default() };
    // The reference PipeWire packetizer uses 0x01 on the start and 0x00
    // on continuations. All pieces of a frame have the same timestamp.
    packet.data[0] = u8::from(starts_frame);
    packet.data[1..len].copy_from_slice(fragment);
    packet
}

pub(crate) fn send(
    inner: &Inner,
    host: &BtHost,
    PreparedPlayback { clip, chunk_bytes }: PreparedPlayback<'_>,
) -> Result<Msg, Msg> {
    let Some(mut sink) = host.take_media_sink() else {
        return Err(Msg::new("error.l2hc_probe_clip_queue"));
    };
    let stats = host.stats();
    let timing = &stats.timing;
    let _ = timing.can_send_wait_us.take();
    let _ = timing.completed_gap_us.take();
    let _ = timing.controller_backlog_max.take();
    let _ = hci_transport::usb::take_acl_out_timing();
    let result = (|| {
        let _mmcss = MmcssGuard::register(MmcssTask::ProAudio).ok();
        let previous = stats.packets_sent.load(Ordering::Relaxed);
        let dropped_before = stats.dropped();
        let frames = clip.frames();
        let frame_count = frames.len();
        let mut codec_bytes = 0;
        let mut expected = 0;
        let mut next = Instant::now();
        let packet_count = clip.profile.frame_bytes().div_ceil(chunk_bytes);
        tracing::info!(
            "L2HC test clip: {} kbps, {frame_count} frames, {packet_count} RTP packet(s) per frame, up to {chunk_bytes} codec bytes per packet",
            clip.profile.kbps(),
        );
        for (index, frame) in frames.enumerate() {
            thread::sleep(next.saturating_duration_since(Instant::now()));
            if inner.stop_requested() {
                return Ok(Msg::new("status.ready"));
            }
            let now = Instant::now();
            next = if now.saturating_duration_since(next) >= PERIOD { now + PERIOD } else { next + PERIOD };
            let index = index as u32; // Clip length is bounded by MAX_FRAMES.
            let (first, tail) = frame.split_at(chunk_bytes);
            let first = packet(first, index, true);
            let (queued, packets) = if tail.is_empty() {
                (sink.send(&first), 1)
            } else {
                (sink.send_pair(&first, &packet(tail, index, false)), 2)
            };
            if !queued {
                return Err(Msg::with("error.l2hc_probe_clip_short", &[&(index + 1), &frame_count]));
            }
            expected += packets;
            codec_bytes += frame.len();
        }
        let sent = || stats.packets_sent.load(Ordering::Relaxed).saturating_sub(previous);
        // Give the last frame and the earbud playback buffer a moment to drain.
        // Counters describe the host side, not proof the sink decoded audio.
        let end = Instant::now() + Duration::from_millis(250);
        while Instant::now() < end {
            if inner.stop_requested() {
                return Ok(Msg::new("status.ready"));
            }
            thread::sleep(PERIOD);
        }
        let sent = sent();
        let dropped = stats.dropped().saturating_sub(dropped_before);
        if sent != expected || dropped != 0 {
            return Err(Msg::with("error.l2hc_probe_clip_dropped", &[&sent, &expected, &dropped]));
        }
        Ok(Msg::with("status.l2hc_probe_clip_sent", &[&frame_count, &codec_bytes]))
    })();
    let (usb_write, usb_in_flight) = hci_transport::usb::take_acl_out_timing();
    tracing::info!(
        "L2HC test timing: can-send max {} us, HCI completed-event gap max {} us, controller backlog max {} ACL packets, USB write max {} us ({} in flight)",
        timing.can_send_wait_us.take(),
        timing.completed_gap_us.take(),
        timing.controller_backlog_max.take(),
        usb_write.as_micros(),
        usb_in_flight,
    );
    host.return_media_sink(sink);
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn expects_only_bounded_whole_frames() {
        assert!(Clip::parse(&[]).is_err());
        for profile in [Profile::Kbps320, Profile::Kbps480, Profile::Kbps640, Profile::Kbps960] {
            let mut bytes = format!("BC-L2HC{}\n", profile.kbps()).into_bytes();
            assert!(Clip::parse(&bytes).is_err());
            let frame_bytes = profile.frame_bytes();
            bytes.resize(HEADER_LEN + frame_bytes, 0xaa);
            let clip = Clip::parse(&bytes).unwrap();
            assert_eq!(clip.profile(), profile);
            assert_eq!(clip.frames().len(), 1);
            bytes.push(0);
            assert!(Clip::parse(&bytes).is_err());
            bytes.resize(HEADER_LEN + (MAX_FRAMES + 1) * frame_bytes, 0);
            assert!(Clip::parse(&bytes).is_err());
        }
    }

    #[test]
    fn lower_rate_frames_keep_the_single_packet_format() {
        for (profile, size) in [(Profile::Kbps320, 400), (Profile::Kbps480, 600), (Profile::Kbps640, 800)] {
            let data = vec![0xa5; size];
            assert_eq!(chunk_bytes(profile, 883), Ok(size));
            let p = packet(&data, 3, true);
            assert!(p.rtp && !p.marker);
            assert_eq!(p.timestamp, 1440);
            assert_eq!(p.payload().len(), size + 1);
            assert_eq!(p.payload()[0], 1);
            assert_eq!(&p.payload()[1..], &data);
        }
    }

    #[test]
    fn l2hc960_split_preserves_bytes_and_frame_timestamp() {
        let profile = Profile::Kbps960;
        assert_eq!(profile.codec_info()[8], 0x08);
        let split = chunk_bytes(profile, 883).unwrap();
        assert_eq!(chunk_bytes(profile, 1201), Ok(1200));
        assert_eq!(chunk_bytes(profile, 600), Err(601));
        assert_eq!(chunk_bytes(profile, 601), Ok(600));
        assert_eq!(chunk_bytes(profile, 679), Ok(600));
        assert_eq!(chunk_bytes(profile, 1200), Ok(600));
        assert_eq!(chunk_bytes(Profile::Kbps640, 679), Err(801));
        let data: Vec<_> = (0..1200).map(|i| (i % 251) as u8).collect();
        let packets: Vec<_> = data.chunks(split).enumerate().map(|(i, d)| packet(d, 4, i == 0)).collect();
        assert_eq!(packets.len(), 2);
        assert!(packets.iter().all(|p| p.payload().len() == 601));
        assert!(packets.iter().all(|p| p.rtp && !p.marker && p.timestamp == 1920));
        assert_eq!(packets[0].payload()[0], 1);
        assert_eq!(packets[1].payload()[0], 0);
        assert_eq!(packets.iter().flat_map(|p| p.payload()[1..].iter().copied()).collect::<Vec<_>>(), data);
        assert_eq!(packet(&data[..split], 5, true).timestamp, 2400);
    }
}
