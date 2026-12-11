---
title: Advanced and Developer Mode
layout: default
nav_order: 3.3
---

# Advanced and Developer Mode
{: .no_toc }

Tools for testing devices, tuning the link and checking what BlueCaster sends. Most users never need them.

- Most of these tools need **Settings > Developer mode**.
- The others are expert tools: the command line, HCI captures and the peer receiver test.

## Table of contents
{: .no_toc .text-delta }

1. TOC
{:toc}

---

## Developer Mode {#developer-mode}

**Settings > Developer mode** takes effect without a restart. Developer mode adds:

- the [Developer](#developer) screen
- the SBC **Frame setup** in the codec settings (see [Codec options](#developer-codec-options))
- the **Opus (PipeWire)** codec
- the pairing keys under the **Services** tag on **Audio Devices** (see [Services and Pairing Keys](#shared-pairing))
- **Read chip info** on **Adapters** (see [Chip](#developer-chip))
- more details in the log

## Developer {#developer}

The **Developer** screen is for testing devices and troubleshooting. Some of its settings work only with certain devices. The screen has seven tabs.

### App settings {#developer-app-settings}

| Setting | What it does | Default |
|:--------|:-------------|:--------|
| **Use the Volume Mixer** | Turns on the **Volume Mixer** screen, the flyout's app list and the output mute (see [Volume Mixer and output mute](#volume-mixer)). Not recommended: VB-CABLE is a better way to keep the PC silent | Off |
| **Show every audio device in the source lists** | **Output Source** and **Input Source** on **Audio Devices** offer every device, including unsuitable ones (see [Every audio device in the source lists](#every-audio-device)) | Off |
| **Hide the virtual audio device warning** | Removes the warning about a missing VB-Audio cable (see [Virtual cables](usage#virtual-cables)) | Off |
| **Include Alphas in Update Checks** | Also offers alpha releases: builds between betas, for example with new chip support, released more often and tested less | On in alpha builds |

### Codec settings {#developer-codec-settings}

- Switches for finding out why a device stays silent: RTP marker bit, logging the first media packets, AAC configuration and encoder options.
- Each saved device's **Max media packet size** (see [Max Media Packet Size](#max-packet)).
- **Use each codec's settings when the codec is auto-selected**: with Auto-select on, a codec card's **…** opens without turning Auto-select off. The codec Auto picks then connects with those settings instead of Auto's.
- **Match the sample rate and bit depth to the PC's output**: a sample rate or bit depth set to Auto follows the format of the output device in Windows' sound settings, instead of 48 kHz.
  - Of the rates the device lists for the codec, BlueCaster takes the PC's own rate, else the nearest of the same family (multiples of 44.1 or 48 kHz), else the nearest higher rate.
  - A 16-bit output streams 16-bit.
- **Ignore the device's peak bit rate**: every codec runs at the bit rate of the chosen quality, even when the device lists a lower maximum (the bit rate of LHDC V5, AAC or Opus 05, or the SBC bitpool).
  - The **Codecs** screen then offers every quality and bitpool.
  - A device may drop out or go silent above its maximum.
- **Faster ABR with higher bit rates**: with ABR on, LHDC V5 climbs above 400 kbps, up to 1000 kbps or the device's maximum.
  - Above 400 kbps, LHDC V5 steps down one level at a time when the connection struggles.
  - LDAC raises quality one step per second, instead of every 2 to 6 seconds.
  - On a weak connection, expect more dropouts.
- **Send queue limit** (see [Send queue limit](#send-queue-limit)).
- **Encode at send time**: while the link stalls, audio waits unencoded, instead of as already-encoded packets.
  - With ABR on (SBC, SBC XQ, LDAC, LHDC V5 and aptX Adaptive), the audio is then sent at the bit rate ABR has lowered to in the meantime, not the one in use when the stall began.
  - The stall itself is not shorter: nothing is sent until the radio resumes. Only the catch-up afterwards takes less data.
  - Audio that waits longer than the send queue limit is dropped either way. Diagnostics counts the waiting audio in the send queue wait.

All of these are off by default and take effect when the next stream starts. While any switch is on, a banner says so. **Turn all off** resets them.

### Live L2HC {#l2hc-live}

The encoder is built into BlueCaster. No separate checkout, codec DLL, or build-time environment variable is needed. See [encoder provenance and DSP notes](../app/src/crates/l2hc-sys/SOURCE.md).

On **Codecs**, select the Classic device, disable **Auto-select**, choose **L2HC** and connect. Developer Mode is not required. If the card has not appeared yet, turn off the filter for supported codecs. Once a compatible Huawei endpoint has been seen, L2HC also appears in the device’s codec picker on Home and in the tray flyout, unless hidden for that device. Picking L2HC there turns off Auto-select and switches to Classic Bluetooth if needed. The CLI equivalent for live Windows loopback is `bluecaster-core --cli -d <address> -c l2hc`. Live A2DP uses the tested Huawei `0x4C37` compatibility configuration (`7D 02 00 00 37 4C 02 04 01 60`) and the peer-scoped Hiecho handshake. It prefers a discovered `0x4C37` sink, otherwise it tries `0x4C37` on a discovered `0x4C36` sink. No unrelated SEP or other codec is tried. The source is encoded as 48 kHz, 24-bit stereo by the existing encoder; this is not a native L2HC 4.0 implementation.

The encoder uses unity input gain with no fixed headroom attenuation. It uses the first quantization setting that fits the exact frame budget; the extra fine gain search is not used. Near-full-scale signals can exceed the codec's spectral range and distort.

The local encoder runs at a fixed 960 kbps: 1200 codec bytes per 10 ms. At the observed media MTU of 883, each frame is split into two 600-byte fragments with one L2HC header byte per packet. The minimum media MTU is 601; at 1201 or above the frame fits into a single packet. This is not a bitrate negotiated with the headset. If the stream drops within three seconds of START twice in a row, BlueCaster stops auto-reconnecting; connect manually to retry.

### Huawei Hiecho discovery probe {#l2hc-echo-probe}

`bluecaster-core --cli -d <address> -c l2hc --l2hc-echo-probe --hci-capture l2hc-echo.pklg`

Exit the tray app first so the CLI can use the adapter. This opt-in probe starts a fresh Classic AVDTP signaling session, exchanges Hiecho / Echo1 over L2CAP, discovers the sink endpoints, then disconnects. It replies to the documented profile, service list and audio capability messages from [CodecInjector PR #2](https://github.com/wxxsfxyzm/CodecInjector/pull/2). It does not configure or play audio, change the headset's sound quality setting, or alter the live encoder. The probe reports each Huawei (`0x027D`) sink's codec ID, SEID and raw codec-specific bytes without enabling playback. CodecInjector reports `0x4C37` for L2HC 2.0, but a FreeClip 2 trace with BlueCaster reported `0x4C36` (`01 04 01 F0`) after Echo1. That endpoint is not treated as `0x4C37` or assigned a codec version. An absent endpoint is not proof that the headset lacks support; check the HCI capture for the Echo exchange and AVDTP discovery order.

For an A/B comparison, repeat on a fresh link with `--l2hc-echo-ack` to send generic acknowledgments for other CRC-valid Huawei Echo commands. Without the flag, those commands use the normal L2CAP Echo handling. The flag requires `--l2hc-echo-probe` or `--l2hc-4c36-probe` and does not change the offered profile or enable audio.

### Huawei 0x4C36 configuration-only probe

`bluecaster-core --cli -d <address> -c l2hc --l2hc-4c36-probe --hci-capture l2hc-4c36.pklg`

After Hiecho on a fresh connection, the probe sends exactly one `SET_CONFIGURATION` to a discovered Huawei `0x027D / 0x4C36` sink, only if its advertised codec-specific bytes match `01 04 01 F0` from the FreeClip 2 trace. These opaque capability bytes are an experimental configuration candidate, not a documented mode. The probe reports acceptance or rejection and disconnects without `OPEN`, `START`, media, or a fallback. Acceptance cannot establish playback support, codec version, or bit rate.

Add `--l2hc-frames <path>` to continue on the same link: accepted configuration, then `OPEN`, then `START` if the media channel opens and the clip fits its MTU. This sends the existing 0x4C35 encoder format as an explicit compatibility experiment, not a 0x4C36 encoder or a 2.3 Mbps test. A successful host send still requires listening to confirm decoding. There is no codec fallback.

Use `--l2hc-4c36-no-echo` for the same fresh AVDTP probe without the private Hiecho handshake; normal L2CAP Echo handling remains active. Use `--l2hc-4c36-tail-zero` to change only the last configuration byte from `F0` to `00`. Neither is a playback fix.

**FreeClip 2 result:** The same 320 kbps left/right/both test clip played on both earbuds with the forced `0x4C35` configuration on SEID 2, but only one earbud played with `0x4C36` on SEID 18. Keeping Hiecho active through playback, changing `F0` to `00`, and skipping Hiecho did not restore both earbuds. In the no-Hiecho control, the peer still advertised `0x4C36` and accepted configuration, `OPEN`, and `START`. Both routes emitted 500 RTP packets with matching lengths, sequence numbers and timestamps. This comparison uses masked HCI captures and does not establish what the sink decoded or how it routed audio. Native `0x4C36` stereo remains unverified; continue with a known-good `0x4C36` trace or documented codec and media fields rather than increasing bitrate. The published [L2HC Bluetooth transport specification T/CAIACN 013-2024](https://www.ndls.org.cn/standard/detail/225a92968c8eb82953d9e3756f14fa8d) is a lead, not evidence that it describes this particular endpoint.

### Huawei 0x4C37 compatibility probe

`bluecaster-core --cli -d <address> -c l2hc --l2hc-4c37-probe --l2hc-echo-ack --hci-capture l2hc-4c37.pklg`

The probe tries the 48 kHz / 24-bit configuration from [CodecInjector PR #2](https://github.com/wxxsfxyzm/CodecInjector/pull/2/files) (`7D 02 00 00 37 4C 02 04 01 60`). It prefers an advertised `0x4C37` sink; if none is advertised, it sends the same `0x4C37` configuration once to an advertised `0x4C36` sink. It does not retry with a different codec. Without `--l2hc-frames`, it disconnects after the configuration result without opening a media channel.

**FreeClip 2 result:** The headset advertised `0x4C36` on SEID 18 but accepted the `0x4C37` configuration on that endpoint. With `--l2hc-frames` and the same 320 kbps test clip used above, it accepted `OPEN` and `START`, the host sent 500 RTP packets with no host-side drops, and the listener confirmed sound from both earbuds. A second run of the same clip confirmed channel separation by ear: left only, right only, then both. This verifies stereo playback on this experimental route at 320 kbps, not native `0x4C37` encoding. Test frames still come from the bundled `0x4C35` encoder. This probe does not establish support at other bitrates. Normal playback uses the same compatibility configuration, with live encoding.

### L2HC negotiation probe {#l2hc-probe}

For a signaling-only test, run `bluecaster-core --cli -d <address> -c l2hc --l2hc-probe --hci-capture l2hc.pklg`.

The probe requests Huawei vendor `0x027D`, codec `0x4C35`, at 48 kHz, 24-bit, 320 kbps and 10 ms. If this codec isn't listed by the device, it tries a discovered free audio sink endpoint, preferring SBC's endpoint. It checks for acceptance of AVDTP Set Configuration, Open and Start, and then disconnects. There is **no fallback, encoder, audio, or measured bit rate**; acceptance only confirms that this device accepted the signaling. Select your previous codec or turn Auto-select back on to resume playback.

#### Optional local playback test

`-c l2hc --l2hc-frames <file>` is a separate CLI test: the clip header selects 320, 480, 640 or 960 kbps for negotiation. If the earbuds accept and the media payload limit is large enough, it sends the clip, then disconnects. There is no fallback to another rate or codec. This diagnostic does not use the built-in live encoder or capture system audio, and it does not change the headset's sound quality setting.

With Python and GCC or Clang, generate a clip using the same bundled encoder. Exit the resident BlueCaster from the tray so the CLI can use the same adapter. Run these commands from the repository root on Windows (replace `AA:BB:CC:DD:EE:FF` with the earbud's Classic Bluetooth address):

```powershell
python tools/l2hc/make_test_clip.py target/debug/l2hc-320-test.clip
.\target\debug\bluecaster-core.exe --cli -d AA:BB:CC:DD:EE:FF -c l2hc --l2hc-frames target/debug/l2hc-320-test.clip --hci-capture-keep audio --hci-capture target/debug/l2hc-320-test.pklg
```

Start with low volume. The clip lasts five seconds and contains three rising tones. Each 10 ms frame contains 400, 600, 800 or 1,200 codec bytes, respectively. Each RTP payload starts with a 1-byte L2HC header. At 960 kbps the test splits a frame evenly across two packets with the same RTP timestamp if the full frame does not fit. If even two packets are not enough, it refuses playback. To generate a higher-rate clip, pass `--bitrate 480`, `--bitrate 640` or `--bitrate 960` and use a different output filename. The host reports its sent frame count and detected drops; hearing the tones on the headset is the playback check. Neither passing the probe nor a successful send proves that the speaker decoded the clip.

For an A/B test without battery-only HFP, add `--no-hfp-battery` to the command. This is per run, does not change saved settings, and does not disable an explicitly requested headset microphone.

### Vendors {#developer-vendors}

Vendors sets whether BlueCaster uses earbuds' own protocols: Huawei for LDAC, OPPO for Hi-Res, AirPods for battery and noise control (see [Codecs](usage#codecs)).

- Each vendor has **Vendor protocol**:
  - **Auto** (the default): earbuds that report that vendor as their maker, whatever their name
  - **Always**: any device
  - **Never**
- OPPO also has **Ask for Hi-Res on every connection (reconnects each time)**.
- Changes take effect when the next stream starts. While any setting is changed, a banner says so, and **Turn all off** resets them.
- These settings are not used while developer mode is off.

### Logging {#developer-logging}

- How long log files are kept (default 7 days).
- The daily size limit (default 100 MB).
- Verbose logging that stays on: no 24-hour or 1-hour limit, and active from the moment the core starts.
- The stream health line, every 10 seconds.
- **Add marker**: writes a numbered line to the log, so you can find that moment later.

Turning developer mode off restores the defaults.

### Peer Receiver Test {#developer-receiver}

Streams to the measuring receiver on another PC, and compares what was sent with what arrived (see [Peer Receiver Test](#receiver)).

### A2DP sink {#developer-sink}

Plays a phone or another PC through this PC, as a Bluetooth speaker does (see [A2DP Sink](#a2dp-sink)).

### More headphones {#developer-more-headphones}

Plays the stream on more headphones at the same time (see [More Headphones](#more-headphones)).

### Chip {#developer-chip}

- Runs a chip script on an adapter with WinUSB: requests to the chip, typed in or loaded from a file.
- The tab is for anyone adding support for a chip (see [Adding Chip Support](chip-support#chip-scripts)).
- Lines that may change the chip run only after you click **Run them**.
- Bluetooth stops for this, and restarts the next time it is needed.

On **Adapters**, developer mode also adds:

- **Read chip info**, on an adapter with WinUSB: saves the chip's answers to a few read commands to `logs\probe\`, for anyone adding support for the chip. Bluetooth stops for this, and restarts the next time it is needed. **Report on GitHub** then opens an issue with this information filled in.
- WinUSB for an adapter BlueCaster cannot use (see [Adapters BlueCaster cannot use](usage#unsupported-adapters)).

### Debug {#developer-debug}

Experiments, all off by default. Under **Pairing keys and Windows**:

- **Also copy the LE keys to Windows when restoring the original driver**: on **Restore original driver**, writes BlueCaster's LE keys (Long Term Key, EDIV, Rand, key size, Identity Resolving Key) to Windows.
  - Only for devices whose LE keys Windows already keeps for that adapter.
  - Windows' old keys are saved in `pairing\replaced_windows_keys.json`, readable only by your Windows user.
- **Compare with Windows** (administrator permission): for one adapter, counts the devices whose link keys and LE keys match in BlueCaster and Windows, differ, or exist on only one side.
  - The result shows and logs only numbers, never an address or a key, so it is safe to share.
  - The result also lists the names, types and sizes of the values Windows keeps for the adapter and its LE devices, never their data.

## Codec Options {#developer-codec-options}

### SBC frame setup {#sbc-frame-setup}

**Frame setup**, in the settings of SBC and SBC XQ, needs developer mode.

- Sets the blocks, subbands, bit allocation and, for SBC, the channel mode.
- Auto keeps 16 blocks, 8 subbands, Loudness and Joint stereo.
- If the device does not accept a value, BlueCaster uses Auto for it when connecting.
- On one Sony device a user tested, 12 blocks garble the sound and may cause a disconnect. The encoder's output decodes correctly, and the other block counts play fine.
- Your choices stay saved, but are not used while developer mode is off.

### aptX Adaptive: Source-timed {#aptx-adaptive-source-timed}

The **Source-timed** switch, in the settings of aptX Adaptive and aptX Adaptive LL, needs developer mode.

- It is for headphones that stay silent with aptX Adaptive, such as the Bose QC Ultra Headphones.
- BlueCaster marks each packet with the time to play it, taken from the Bluetooth adapter's clock.
- The adapter must be able to report that clock. If it cannot, the stream does not start and the log says why.
- Your choice stays saved, but is not used while developer mode is off.

### Opus (PipeWire) {#opus-pipewire}

- The **Opus (PipeWire)** card is PipeWire's Opus 05 codec, for PipeWire sinks. The card appears in developer mode only.
- BlueCaster uses Opus 05 only when you choose it, wherever its card is. Without developer mode, Opus 05 is not used even when chosen.

#### Opus 05 details {#opus-05}

Opus 05 is PipeWire's own A2DP Opus vendor codec (vendor ID 0x000005F1, codec 0x1005; PipeWire `opus_05`). Only PipeWire implements it, so the receiver has to be a PC running PipeWire as an A2DP sink.

- BlueCaster sends stereo music only (no 5.1 / 7.1, no return channel).
- 48 kHz, 10 ms frames (20 ms if the sink supports only that).
- The same libopus encoder and bit rates as Opus, capped at the sink's limit.
- Auto never picks it. Choose it on **Codecs** (developer mode) or with `-c opus05`.
- Opus 05 passes the end-to-end test against a virtual sink that offers PipeWire's capabilities, but has not been tried with a real PipeWire receiver.

| Ubuntu | PipeWire | Decodes |
|:--|:--|:--|
| 24.04 LTS | 1.0.5 | Opus 05 only |
| 25.10 | 1.4.7 | Opus 05 and Android's Opus |
| 26.04 LTS | 1.6.2 | Opus 05 and Android's Opus |

As an A2DP sink, PipeWire has decoded Opus 05 since 0.3.57 and Android's Opus (`opus_g`) since 1.2.0. Neither codec has been tested with BlueCaster yet.

### SSC {#ssc}

- The **SSC** card is Samsung's codec for Galaxy Buds. SSC stands for Samsung Scalable Codec; Samsung calls the 24-bit modes Samsung Seamless Codec.
- BlueCaster uses SSC only when you choose it, wherever its card is.
- SSC plays on Galaxy Buds 2 (see [Verified Hardware](hardware#headphones)). Other Galaxy Buds models have not been tested yet.

| Sample rate | Bit depth | Bit rate | With ABR |
|:--|:--|:--|:--|
| 44.1 kHz | 16 bit | 192 kbps | down to 128, then 88 kbps |
| 48 kHz | 16 or 24 bit | 192 kbps | down to 128, then 88 kbps |
| 96 kHz | 24 bit | 584 kbps | down to 291, then 152 kbps |

- On **Auto**, SSC runs at 48 kHz, and at 24 bit if the earbuds list that mode.
- At 44.1 and 48 kHz, SSC runs at 128 kbps if the earbuds do not list 192 kbps.
- **ABR** lowers the bit rate when the link is congested and raises it again once the link recovers. Galaxy phones do the same.
- On the command line, use `-c ssc`. Add `--rate 96000` for 96 kHz.
- 192 kbps is the highest bit rate at 44.1 and 48 kHz. Only the 96 kHz mode goes higher, and only earbuds that list that mode get it.
- Galaxy Buds 2 list 44.1 and 48 kHz in 16 bit and 48 kHz in 24 bit, but no 96 kHz mode. SSC therefore runs at 48 kHz, 24 bit and 192 kbps on these earbuds.
- BlueCaster is not affiliated with Samsung, and Samsung has not certified BlueCaster's SSC support.

### OPPO Hi-Res {#oppo-hi-res-again}

**Ask for Hi-Res again**, in LHDC V5's settings, forgets what the device listed and that BlueCaster already asked. The next connection then asks again (see [OPPO Hi-Res](usage#oppo-hi-res)).

## Audio Device Options {#developer-audio-options}

### Crossfeed {#crossfeed}

In developer mode, each device on **Audio Devices** has a **Crossfeed** setting below **Equalizer**. This makes headphones sound more like speakers: below the preset's frequency, each ear also hears a little of the other channel.

- The presets come from bs2b: **Default** (700 Hz, 4.5 dB), **Chu Moy** (700 Hz, 6 dB) and **Jan Meier** (650 Hz, 9.5 dB).
- **Very strong** (1000 Hz, 2 dB) and **Strong** (700 Hz, 3 dB) mix in more of the other channel than any bs2b preset.
- The flyout has a **Crossfeed** switch for the device in use. Turning it off keeps the preset.
- Crossfeed only affects stereo streams. Changes apply immediately, even during playback.

### Windows default devices {#developer-default-devices}

On **Audio Devices**, developer mode shows two switches that are always on outside developer mode:

- **Set as Windows default output while connected**, with a virtual device or a sound device (see [Windows default output while connected](usage#default-output-while-connected)). Windows has no public API for changing the default device. BlueCaster uses the undocumented IPolicyConfig interface, as other audio switching tools do (Windows 10 and 11).
- **Set as Windows default input while connected**, under **Input Source**: makes the cable's recording side (*CABLE Output*) the Windows default microphone while the device is connected.

The microphone's **On** mode keeps the microphone open. An app that records an output device (OBS's audio output capture, for example) can then pick up the microphone there. **Auto** cannot tell who is listening to a sound card. Without developer mode, a device set to **On** behaves like **Auto**.

### Every audio device in the source lists {#every-audio-device}

With **Developer > App settings > Show every audio device in the source lists** on, the **Output Source** and **Input Source** lists offer every device:

- Outputs without a recording side (speakers etc.) appear under **Monitoring**, since they only play the microphone.
- VB-CABLE's 16-channel cable appears as *CABLE Output · CABLE In 16ch*: the recording side it shares, then its own name.
- The Output Source's cable appears greyed out, with *(used as Output Source)* after its name.

### Volume Mixer and output mute {#volume-mixer}

With **Developer > App settings > Use the Volume Mixer** on, BlueCaster can mute the PC's output and set each app's volume.

- **Mute Windows default output while connected** (on the **Volume Mixer** screen; off by default) mutes that device while streaming, and unmutes it when streaming stops.
  - The mute applies to every capture source except the test tone.
  - The mute does not affect what BlueCaster captures.
- Windows' mute key then mutes the headphones instead: BlueCaster sends silence. Press the key again to resume. The device stays muted.
- The volume keys, which also unmute in Windows, keep the device muted and the headphones playing.
- With an LE Audio device, the mute key only keeps the device muted.
- A device you muted yourself stays muted.
- With developer mode off, the mute is never applied, whatever this setting says.
- The **Volume Mixer** screen and the flyout set each app's volume, with or without the mute. They keep working while the output is muted, when the Windows mixer may cut the sound.
- If the Windows default output is a virtual device, muting it can silence the stream too. Turn the mute off in that case.

{: .warning }
If BlueCaster exits unexpectedly, the device stays muted. Unmute it in Windows.

## Max Media Packet Size (per Device) {#max-packet}

**Max media packet size** sets the upper limit for the audio data in each Bluetooth packet, from 679 to 1679 bytes. Audio devices that need a different value can each have their own.

- Set it on **Developer > Codec settings**, one field per saved device, or with `--max-packet <bytes>` in CLI mode.
- The audio device's own limit (MTU) always applies too, and BlueCaster uses the smaller of the two.
- Changes take effect from the next connection.

**1023 (default) is recommended.**

- 1023 fits one Bluetooth baseband packet (3-DH5).
- Larger values save only 1-2% overhead, and each lost packet then loses more audio.
- 679 fits one 2-DH5 packet, and is the minimum LDAC accepts.

## Send Queue Limit {#send-queue-limit}

**Developer > Codec settings > Send queue limit** sets how long a media packet may wait in the send queue before it is dropped: 50 to 2000 ms (empty = 100 ms).

- The limit adds no delay itself, and on a good link no packet comes close to it. The limit does not reduce the delay on a good link (see [Latency](usage#latency)).
- The limit matters only when the radio stalls. A shorter limit then trades a gap in the sound for less delay afterwards.

## Stale Audio and Stream Restarts {#stale-audio}

- The adapter drops a media packet it could not deliver within 100 ms. Only the audio is dropped: control messages, AVRCP and calls always arrive. An adapter without this feature keeps every packet.
- The environment variable `BLUECASTER_MEDIA_FLUSH_MS` sets a different limit, up to 1279 ms. `0` turns dropping off, and the send queue limit goes back to 350 ms (100 ms with LHDC V5 low latency).
- If 40% or more of the audio is lost within 10 s, the stream restarts automatically once the link has been loss-free for 5 s. This happens at most once every 30 s. `BLUECASTER_RESYNC_LOSS_PCT` sets a different threshold, and `0` turns the restart off.
- **Packets dropped** in **Diagnostics > Link Quality** includes the packets the adapter dropped.

## Verifying the Media Stream (bluecaster_decode) {#verify-stream}

Most headphones cannot show which codec is in use. An HCI capture lets you check what BlueCaster actually sent.

### Recording a capture {#hci-capture}

- **Diagnostics > Start HCI Capture** / **Stop HCI Capture** records an HCI packet log: `hci_<date>_<time>.pklg`, at the top of the settings folder.
- The log holds the codec negotiation and every media packet sent.
- In CLI mode, `--hci-capture <file.pklg>` records the whole run.
- A capture is masked by default. It holds no audio, Bluetooth addresses, device names, pairing keys, or keyboard and mouse input. Packet sizes and timing are kept.
- **Save Diagnostic Bundle** includes masked captures.
- To keep the audio for `bluecaster_decode`, turn on **Developer > Logging > Keep audio in HCI captures** before you start the capture. In CLI mode, add `--hci-capture-keep audio`.
- **Keep addresses, keys and input in HCI captures** also keeps device names. A capture recorded with either switch on is left out of the diagnostic bundle.
- You can start a capture before connecting or while already streaming.
- If you start it during a connection, BlueCaster first writes the connection setup packets it remembered (L2CAP channel setup and AVDTP signaling, including the codec negotiation). The file can then still be analysed.
- Diagnostics shows the file path while it records and after it stops.

{: .warning }
At LDAC 990 kbps, a capture grows by roughly 0.5 GB per hour. Capture only as long as you need.

### Checking a capture {#check-capture}

Open the capture in Wireshark, or check it with the `bluecaster_decode` developer tool (built from source, see [Building](building)):

```
bluecaster_decode "%APPDATA%\BlueCaster\hci_20260925_120000.pklg" -o C:\temp\check
```

The tool follows the AVDTP signaling (SET_CONFIGURATION / RECONFIGURE, and whether the headphones accepted it). It extracts the media packets BlueCaster sent and checks them against the negotiated configuration:

| Codec | What is checked | Output |
|:------|:----------------|:-------|
| SBC, SBC XQ, FastStream, AAC, aptX, aptX HD, aptX LL, Opus, Opus 05, SSC | Full decode with the reference decoders; frame parameters vs configuration; media payload header frame count | `<prefix>.<n>.<codec>.wav` to listen to |
| LDAC | Frame headers only (sync word, sampling rate, channel mode, frame length), frame count, bitrate. No open-source LDAC decoder exists | Report only |
| LHDC V5 | Frame headers only (media payload header frame count, sequence numbers), bitrate. No open-source decoder exists | Report only |
| aptX Adaptive | Its own RTP header (sample count timestamp, latency mode) and the codec packet header only. No open-source decoder exists | Report only |

- `bluecaster_decode --le-audio` does the same for an LE Audio capture (LC3 over CIS).
- For every stream, the tool also reports RTP sequence gaps, how fast the RTP timestamp advances, the bitrate, and how many ACL packets the Bluetooth controller reported as completed.
- The last line is `RESULT: OK` or `RESULT: PROBLEMS FOUND` (exit code 0 or 1).

{: .note }
This shows what BlueCaster sent, and that it is valid for the negotiated codec. Since a sink can only decode the codec that was negotiated, correct audio from the headphones together with a clean report is strong evidence that the codec is really in use.

## Radio Tab and Blend {#radio-and-blend}

### The Radio tab {#radio-tab}

**Diagnostics > Radio** draws the channel map the adapter reports for the link (Read AFH Channel Map). You can see where the link meets interference, even on a PC without Wi-Fi.

- Red channels are those the adapter's own AFH left out.
- When most of a Wi-Fi channel's width is red, the tab names that channel.
- Channels BlueCaster asked the adapter to avoid (Auto or Manual, see [Avoiding Wi-Fi channels](usage#avoid-wifi)) are outlined.

In developer mode, **Scan** asks Windows for a fresh Wi-Fi scan, and draws each 2.4 GHz network over the band, higher the stronger it is.

- On Windows 11 24H2 and later, the list counts as location data. Windows may ask for location access, and with **Let desktop apps access your location** off, Windows returns no list.
- The scan does not change AFH: Auto still avoids only the PC's own channel (see [Avoiding Wi-Fi channels](usage#avoid-wifi) for why).

### Blend {#afh-blend}

In developer mode, **Avoid Wi-Fi channels** also offers **Blend**, with **Mild**, **Medium** or **Strong**. Blend avoids what Auto avoids, plus Bluetooth channels where two signals point to interference:

- Wi-Fi networks heard within 11 MHz, counted from -90 dBm, in full at -50 dBm.
- How often the adapter itself left the channel out of its recent channel maps.

| Setting | Channels that always stay in use (of 79) |
|:--------|:-----------------------------------------|
| **Mild** | 56 |
| **Medium** | 48 |
| **Strong** | 40 |

- The stricter the setting, the more readily a channel is avoided, and the fewer channels always stay in use.
- At Mild or Medium, a loud network alone is not enough if the adapter keeps using the channel without trouble.
- While Blend is active, BlueCaster scans for Wi-Fi every 2 minutes. The scan needs location access, just as **Scan** does. Without it, the adapter's map alone decides.
- Without developer mode, Blend runs as Auto.
- In `settings.json` and with `--afh`, the values are `blend-mild`, `blend-medium` and `blend-strong`.

{: .warning }
Blend has not been measured on real adapters yet, and may make the link worse than Auto. Compare it with the [peer receiver test](#receiver) before keeping it.

## Peer Receiver Test (tools/linux_sink) {#receiver}

The link quality view shows what BlueCaster sends. To see what actually arrives, run `tools/linux_sink/bluecaster_sink.py` on a second PC running Linux.

- The receiver drives that PC's ordinary Bluetooth adapter directly (the built-in one is fine; Bumble over the HCI user channel).
- It acts as an A2DP sink for every codec, including LDAC.
- It measures every media packet that arrives, and serves the statistics over the network.

### From the command line {#receiver-cli}

1. Copy the `tools/linux_sink` folder to the Linux PC. The folder alone is enough.
2. On the Linux PC, run:

   ```bash
   sh setup.sh      # once: decoder libraries, Python environment (Ubuntu / Debian, Python 3.11+)
   sudo sh run.sh   # start the receiver (root: it takes the Bluetooth adapter)
   ```

3. On the Windows PC, quit BlueCaster (tray > **Exit**) and run:

   ```bash
   bluecaster-core.exe --cli --remote-sink auto -c ldac --test-tone
   ```

- `--remote-sink auto` finds the receiver on the local network, and streams to its Bluetooth adapter unless `-d` names another device.
- `--remote-sink <host[:port]>` names the receiver instead of searching for it.
- Without `--test-tone`, the test sends the system audio.
- The receiver's statistics are printed every 5 seconds and at the end:
  - bitrate
  - lost and late packets (RTP sequence numbers)
  - jitter and gaps
  - dropouts and skips of a modelled playout buffer
  - stream / decode errors
  - the RSSI at the receiver, relative to its golden receive range: 0 = fine, negative = too weak

### From the window {#receiver-window}

You do not need to quit anything first: the window uses the running BlueCaster.

1. With **Settings > Developer mode** on, open **Developer > Peer Receiver Test**.
2. Leave **Receiver** empty to find the receiver on the local network, or enter its address. **Connect** connects to its statistics.
3. Choose the codec, its settings and the source (**Test tone** or **System audio**). If needed, set the L2CAP MTU and playout buffer the receiver offers.
4. Click **Start**. The test checks each step, and shows what this PC sent next to what the receiver counted.

### Reading the results {#receiver-results}

- Both sides count a stream's packets from its first packet, so the packets sent and received can be compared: the counts should match.
- Bluetooth retransmits lost radio packets inside the controllers. The adapter drops audio it could not deliver within 100 ms (see [Stale Audio and Stream Restarts](#stale-audio)).
- A poor radio link therefore shows up as gaps, jitter and dropouts at the receiver, and as packets dropped on the sending side.
- Neither side sees how often the controllers retransmit.
- The adapter's failed contacts count only packets it gave up on. They normally stay at 0, since BlueCaster does not give up on packets.

Notes:

- While the tool runs, the receiver's adapter is not available to that PC's own Bluetooth stack.
- Discovery uses a UDP broadcast on port 51201, so both PCs must be on the same network segment. Otherwise, enter the address.
- See `tools/linux_sink/README.md` for all options and the statistics protocol.

## A2DP Sink {#a2dp-sink}

A phone or another PC streams to BlueCaster, and the audio plays on a Windows output.

- Turn on **Developer > Features > A2DP sink**, then turn on **Receive audio** in **Tools > A2DP sink**.
- For 3 minutes, other devices find the PC as an audio receiver. Pair and connect from the phone. A device that paired before can connect later while the tool is on.
- Choose the output in the tool. The default output is used otherwise.
- The phone's volume sets the playback volume (AVRCP absolute volume).
- The codecs: SBC (with SBC XQ), AAC, aptX, aptX HD, aptX LL, FastStream, Opus, Opus 05 and SSC. BlueCaster has no decoder for LDAC, LHDC V5 or aptX Adaptive, so it doesn't offer them.
- A stream to headphones keeps running while the tool receives. Both share one adapter's airtime: with a high bit rate codec on both, either stream may stutter. A lower quality for the headphones helps, or a [second adapter](#a2dp-sink-second-adapter).
- Turning the tool off disconnects the device and makes the PC undiscoverable again. Restarting BlueCaster or Bluetooth turns it off too.
- The phone's clock never runs exactly at the PC's. BlueCaster plays a little faster or slower to keep the buffer level, without dropping or repeating samples. **Clock correction** shows by how much, in ppm.
- The tool shows the codec, bit rate, volume, buffer, and counts of lost packets, underruns (audio that came too late) and decoder errors.

From the command line: `bluecaster-core.exe --cli --a2dp-sink`, optionally with `--sink-output <file>.wav` or beside a stream (`-d <address>`).

{: .warning }
While the tool is on, any nearby device can pair with the PC without a confirmation. Turn it off when you're done.

### Sending the received audio on {#a2dp-sink-relay}

The received audio can be the source of a stream, so a phone plays through BlueCaster to headphones or to an Auracast broadcast. This works for a phone without LE Audio too.

- On **Audio Devices**, choose **Received over Bluetooth** as the device's source. For a broadcast, choose it as the source on the **Auracast** tab.
- The audio goes to the stream directly, not through a Windows device. While a stream uses it, the PC's output doesn't play it.
- The stream sends silence while nothing is received, and keeps running.
- When the phone's sample rate differs from the stream's, BlueCaster converts it. BlueCaster also follows the phone's clock, so the buffer stays at about 80 ms.
- The audio is decoded and encoded again. The delay adds up: the phone's link, the 80 ms buffer, then the headphones' or the broadcast's own delay.
- Outside developer mode, a device with this source sends what Windows plays instead.
- This works with the tool on a [second adapter](#a2dp-sink-second-adapter) too. Receiving and sending then each have a radio of their own.

From the command line: add `-m bluetooth` to `--a2dp-sink -d <address>` or to `--a2dp-sink --auracast <name>`.

### On a second adapter {#a2dp-sink-second-adapter}

Receiving on a second USB adapter gives receiving and the stream to headphones a radio each. The second adapter must use WinUSB.

- Choose the adapter under **Adapter for receiving**. The list appears only while a second adapter is on WinUSB. **Same as for headphones** is the default.
- **Adapter for headphones** shows the adapter the headphones use.
- The second adapter runs in a process of its own while the tool is on. BlueCaster's own Bluetooth stays off that adapter until the tool is turned off.
- A phone pairs with the second adapter separately. These pairings are kept in `sink-adapter\pairing\`, apart from your headphones' pairings.
- Turning the tool off or exiting BlueCaster ends that process. If the process stops unexpectedly, the tool turns off and the headphones keep playing.
- Two adapters next to each other still share the 2.4 GHz band. A USB extension cable helps to put some distance between them.
- This hasn't been tested with two real adapters yet.

From the command line: add `--sink-adapter <instance ID>` to `--a2dp-sink`. The instance ID is the one `-u` takes.
## More Headphones {#more-headphones}

Windows audio plays on up to 3 more headphones at once, alongside the stream's own headphones (A2DP only).

- Turn on **Developer > Features > More headphones**, then choose **Add** next to the saved headphones you want in **Tools > More headphones**.
- Added headphones connect whenever a stream is running. They reconnect automatically after being turned off or going out of range. **Remove** disconnects them.
- Added headphones each use their own codec: the best one they support, as Auto would pick it. They use the stream's sample rate if the codec supports it; otherwise BlueCaster resamples the audio.
- Added headphones each have their own send queue, ABR and stale-audio drops (see [Stale Audio](#stale-audio)). The stream's own settings (EQ, crossfeed, Swap L/R, volume sync) apply only to the stream's headphones. Headphones you add keep their own volume.
- **Alignment.** Headphones play each packet a short time after it arrives, and many report this delay (**Device delay** on Diagnostics). BlueCaster sends audio later to headphones with a shorter delay, so all of them play together if their reports are accurate. The tool shows this extra delay as **Sync delay**. If some headphones report the wrong delay, use **Offset** to make them play earlier or later.
- If added headphones have a longer delay than the stream's own headphones, BlueCaster delays the stream's headphones to match, so their audio pauses once.
- **Airtime.** One adapter carries every stream. Two streams of SBC or AAC fit on a good link; high bit rate codecs (LDAC, LHDC V5, aptX HD) on two or more headphones may not. A stream that can't keep up drops old audio, and ABR lowers its bit rate if the codec supports ABR. BlueCaster doesn't divide the airtime between the streams.
- The A2DP sink tool can run at the same time: a phone that connects to the PC goes to the sink tool, and headphones that BlueCaster connects go to the streams.
- Doesn't work with LE Audio streams. Headset mode (the voice link) pauses the added headphones along with the stream.

From the command line: `bluecaster-core.exe --cli -d <address> --also <address>[,<address>]`, with `--also-at`, `--also-for` and `--also-offset` (see `--help`).

## Services and Pairing Keys {#shared-pairing}

A saved device has a **Services** tag on **Audio Devices**.

- For an LE Audio entry, the tag lists the GATT services the device had at its last connection, with no keys.
- For a classic device, the tag opens the pairing keys (developer mode only) and the services list.

### Pairing keys {#pairing-keys}

In developer mode, **Pairing keys** comes first, collapsed until you click it. It is a **Name** / **Value** table like the services:

| Name | Value |
|:-----|:------|
| **Link Key** | The link key BlueCaster keeps for the device, and its type |
| **Long Term Key (LTK)** | The device's LE key, with its size (e.g. *Key Size 16*) |
| **Identity Resolving Key (IRK)** | The device's other LE key |

Where the LE keys come from:

- The LE keys come from the link key. BlueCaster asks the device for them right after pairing, or at the next connection if it was paired earlier (once per device each time Bluetooth starts).
- Both sides derive the Long Term Key from the link key (cross-transport key derivation), and the device sends its Identity Resolving Key.
- Only devices that support this provide the LE keys, and only on a connection BlueCaster leads (usually one it opened). LE Audio does not need to be on.
- A key BlueCaster does not have shows **Not available**, never a made-up value.
- If the LE keys are missing, a line below the keys explains why: not requested yet (BlueCaster asks only on a connection it opens), or the device's answer (cannot provide them, refused, no answer).

Copying keys:

- Keys are shown in the byte order Bluetooth sends them (least significant byte first).
- Windows does not store a key's type, so a key imported from Windows gets type 4.
- The copy button beside a key copies it. For example, you can give another system on the same PC the same pairing with the same adapter.

{: .warning }
Anyone with these keys can impersonate the device. Do not share them.

### Services {#services}

- Below the keys (or alone, outside developer mode), the tag lists the services the device offers, as a **Name** / **GUID** table.
- **Name** is the Bluetooth name, else the device's own, else a known vendor's name such as Qualcomm GAIA or Google Fast Pair. **Unknown service** appears if there is none.
- BlueCaster requests the list while the device is connected. Otherwise, the tag shows the list from the device's last connection.

## aptX Adaptive Encoder {#aptx-adaptive-encoder}

- The encoder is the pure-Rust aptX Adaptive encoder of [AKS-Logic/aptx-adaptive-linux](https://github.com/AKS-Logic/aptx-adaptive-linux) (MIT).
- Upstream describes it as a clean-room reimplementation whose numeric tables were reconstructed from lawfully obtained shipped Qualcomm binaries and on-air captures. No Qualcomm code, SDK or binary is included (see [Licenses](licenses)).
- aptX Adaptive passes the unit tests, upstream's bit-exact test suite and the end-to-end test against the virtual Bluetooth sink (`tools/emu`).
- The end-to-end test checks the RTP header, the packet sizes and the frame types. The audio is not decoded, since no open decoder exists.
- Upstream reports it working on Linux / PipeWire with Bose QuietComfort Ultra (gen 1) and B&W Px7 S2e at 48 kHz, in High and Low Latency.

## Codec implementation notes {#codec-implementation}

- **aptX HD and aptX Low Latency** follow the Android / PipeWire implementations and pass encode/decode round-trip tests.
- **LHDC V5**: BlueCaster uses a C port of the LHDC V5 encoder that Google added to Android 17 (AOSP, Apache-2.0). The port's output is bit-exact with the AOSP Rust encoder, and the A2DP signaling follows Android's `a2dp_vendor_lhdcv5`. LHDC V2/V3 and the lossless "LHDC-RAW" mode have no open-source encoder.
- **aptX Adaptive**: see [aptX Adaptive Encoder](#aptx-adaptive-encoder). Low Latency uses 270 kbps on R2 sinks. 96 kHz needs an R2 sink that lists 96 kHz. Low Latency never uses 96 kHz, and Auto streams 48 kHz. Choose aptX Adaptive with `-c aptxad` on the command line.
- **Opus**: Android's A2DP Opus vendor codec (Android 13+, vendor ID 0x000000E0 Google), 20 ms frames, libopus 1.6.1. 256 kbps stereo, as Android requests it (Standard 192, Mobile 128 kbps). Passes the end-to-end test against a virtual sink.
- **SBC XQ** uses dual channel, bitpool 43 at 48 kHz (552 kbps), and needs a sink whose SBC allows dual channel with bitpool 29 or more.
- **FastStream** passes the end-to-end test against a virtual sink.

## Platform Support {#platform-support}

| Component | Windows 10 (x64 / ARM64) | Windows 11 (x64 / ARM64) | Linux (Ubuntu) |
|:----------|:----------------:|:----------------:|:--------------:|
| **BlueCaster** (window, tray, CLI) | ✅ (not yet tried on real hardware) | ✅ | ❌ |
| [Building from source](building) (Rust, Visual Studio 2022+) | ✅ | ✅ | ❌ |
| `bluecaster_decode` (stream checker) | ✅ | ✅ | ❌ |
| End-to-end test `tools/emu/run_test.py` | ✅ | ✅ | ❌ |
| Virtual adapter `tools/emu/emu_vhci.py` | ❌ | ❌ | ✅ |
| [Measuring receiver](#receiver) `tools/linux_sink` | ❌ | ❌ | ✅ |

- The Linux tools need Python 3.11 or later (verified on Ubuntu 26.04).
- `setup.sh` targets Ubuntu / Debian. Other distributions need the packages installed by hand.

## Adapter details {#adapter-details}

- **Intel AX211**: loading the firmware from the bootloader takes 1.5–1.7 s. `ibt-0180-0041` is variant 0x1B, `ibt-1040-0041` variant 0x19.
- **Intel 7260 / 3160 / 7265 / 3165 / 3168**: BlueCaster applies the matching patch `ibt-hw-*.bseq` from linux-firmware `intel/` when it is present.
- **Broadcom**: BlueCaster also detects adapters that report the vendor class `FF/01/01` instead of Bluetooth `E0/01/01` (BCM20702 OEM dongles).
- **Actions ATS2851**: the adapter lists commands it does not support. BlueCaster hides them.
- **"Realtek Bluetooth 6.0" dongle (0BDA:A760)**: reports LMP subversion 0x8761.
- **Realtek firmware**: if linux-firmware has no config file for a chip, **Download Firmware** saves an empty `_config.bin`, and the chip uses its own settings. BlueCaster checks each file against its expected SHA-256 hash.
- **LE Audio on the MediaTek MT7925** (experimental) played only in some tests.

## Test equipment {#test-equipment}

| What | Setup | Codecs | Result |
|:--|:--|:--|:--|
| Measuring receiver [`tools/linux_sink`](#receiver) | TP-Link UB500 → Ubuntu 26.04 (Intel AX201) over the air | SBC, AAC, aptX, aptX HD, aptX LL, LDAC | ✅ Received without loss |
| Virtual link `tools/emu` (Bumble) | No radio | Every codec, and LE Audio | ✅ End-to-end test passes |

## All Options {#all-options}

All options of `bluecaster-core.exe --cli` (basic use: [CLI Mode](usage#cli-mode)):

| Option | Description |
|:-------|:------------|
| `-d <addr>` | Bluetooth address of the headphones / receiver (`AA:BB:CC:DD:EE:FF`; default: the first audio device paired with Windows) |
| `--device-name <name>` | The device's name, with `-d`, as for a saved device |
| `--noise-control <mode>` | AirPods: switches to this noise control mode (`off`, `anc`, `transparency`, `adaptive`) once the earbuds support it |
| `-l` | List the Bluetooth devices paired with Windows and exit |
| `-u <adapter>` | The USB adapter to use when several have WinUSB: instance ID, device path or `VID:PID` (e.g. `0bda:8771`) |
| `-c <codec>` | `ldac`, `aptxhd`, `aptxll`, `aptx`, `aptxad`, `aac`, `sbcxq`, `sbc`, `lhdcv5`, `opus`, `opus05`, `ssc`, `faststream`, `auto` (default: `auto`) |
| `-q <mode>` | Quality: `hq` (High, default); LDAC and LHDC V5 also `sq` (Medium) and `mq` (Low), LHDC V5 also `mhq` (Medium-High); aptX Adaptive also `ll` (Low Latency). Other codecs run any level as `hq` |
| `-a` | ABR (LDAC, LHDC V5 and aptX Adaptive; SBC / SBC XQ: adaptive bitpool) |
| `--fallback` | If the headphones do not offer the `-c` codec, fall back to the best one they offer, as the app does, instead of stopping with an error |
| `-m <mode>` | Capture mode: `loopback` (default), `virtual`, `app` |
| `--audio-device <id>` | Render device for `-m virtual` |
| `--app <exe>` | Executable for `-m app` (e.g. `spotify.exe`) |
| `--headset-mic` | Headset microphone (see [Input Source](usage#input-source)): plays the headphones' microphone into `--mic-output`; a classic device plays at call quality meanwhile. With `--le-audio`, uses the LE Audio setup that also carries the microphone |
| `--mic-output <name>` | The output device the microphone plays into, by part of its name (e.g. `"CABLE Input"`; default: the Windows default output), or a `.wav` file to write |
| `--voice-codec <cvsd\|msbc\|lc3_swb>` | With `--headset-mic`, a classic device: the best call codec to use (the next lower one if the headphones do not support it; default: the best both sides support) |
| `--mic-rate <Hz>` | With `--headset-mic --le-audio`: the microphone's sample rate (e.g. `16000`; if the headphones do not support it, the first rate they support is used) |
| `--mic-gain <dB>` | With `--headset-mic`: the microphone's gain (-12 to 24; default 0) |
| `--mic-noise-suppression` | With `--headset-mic`: suppresses noise on the microphone |
| `--rate <hz>` | Capture sample rate (default: 48 kHz, or another rate the device lists if it has no 48 kHz) |
| `--bits <16\|24>` | Bit depth (default: 24 where the codec carries it) |
| `--max-packet <bytes>` | Max media packet size, 679-1679, default 1023 (see [Max Media Packet Size](#max-packet)) |
| `--sbc-blocks <n>`, `--sbc-subbands <n>`, `--sbc-alloc <method>`, `--sbc-bitpool <n>` | SBC / SBC XQ frame setup: blocks 4/8/12/16 (default 16), subbands 4/8 (default 8), allocation `loudness` (default) or `snr`, bitpool (default: by quality) |
| `--sbc-mode <mode>` | SBC channel mode: `joint_stereo` (default), `stereo`, `mono` (dual channel is `-c sbcxq`) |
| `--afh <auto\|off\|6,11>` | AFH host channel classification (see [Link Quality and AFH](usage#link-quality)) |
| `--remote-sink <host[:port]\|auto>` | Show what the peer receiver gets; without `-d`, stream to that receiver (see [Peer Receiver Test](#receiver)) |
| `--scan [seconds]` | List nearby devices and exit (default 10 seconds) |
| `--probe` | Save the adapter's answers to read commands to `logs\probe\` and exit, for adapters BlueCaster cannot use yet (see [Adding Chip Support](chip-support)) |
| `--script <file>`, `--allow-writes` | Run a chip script on the adapter, save its report and exit; `--allow-writes` allows lines that may change the chip to run (see [Adding Chip Support](chip-support#chip-scripts)) |
| `-h` | Show the help. It also lists the LE Audio options |
| `--services` | List the services the device advertises in SDP once streaming |

### LE Audio options {#le-audio-cli}

`bluecaster-core.exe --cli -h` lists all LE options (see [LE Audio](usage#le-audio)):

| Option | Description |
|:-------|:------------|
| `--le-audio -d <address>` | Stream to an LE Audio device |
| `--le-device <address>` | Add another device of the group (the second earbud) |
| `--le-scan` | List the LE Audio devices nearby |
| `--le-low-latency` / `--le-preset <name>` | Choose the configuration |

### Options for development and testing {#cli-dev-options}

See [Building](building#emu).

| Option | Description |
|:-------|:------------|
| `--hci-tcp <host:port>` | A virtual controller over TCP instead of the WinUSB adapter |
| `--test-tone` | 1 kHz left / 1.5 kHz right instead of captured audio |
| `--duration <s>` | Stop after this many seconds |
| `--sessions <n>` | Stream n times in a row, like Disconnect / Connect in the app |
| `--restart` | With `--sessions`: restart Bluetooth between them |
| `--restart-on-link` | Restart the session as soon as its link is up, as changing a setting while connecting does |
| `--wait-off` | Turning the headphones off does not end the run |
| `--eq <Hz>:<dB>[:<Q>[:<type>]],...` | The Equalizer on with these points; type `peak`, `lowshelf`, `highshelf`, `highpass` or `lowpass` |
| `--hci-capture <file.pklg>` | HCI capture of the whole run |
| `--hci-capture-keep <what>` | What the capture keeps: `audio`, `private` (addresses, names, keys, input) or `all` |

### Running without --cli {#without-cli}

- Without `--cli`, `bluecaster-core.exe` runs as the resident program and also starts the window.
- `--background` starts only the tray icon. **Start with Windows** uses it when **Start in the tray** is on.
- `bluecaster-core.exe --quit` asks a running BlueCaster to stop streaming and exit. The installer uses this.
- `bluecaster-core.exe --resync` restarts the stream of a running BlueCaster, as **Reset audio delay** does.

## Settings Files {#settings-files}

- BlueCaster keeps one entry per device in `profiles.json`: the device's codec, each codec's settings and the device's codec order. In that file the entry is named "*device* | *codec*". The window and the tray menu show only the device's name.
- `settings.json` holds the app settings, for example **Avoid Wi-Fi channels** as `"afh"`.
- **Start with Windows** is the value `BlueCaster` under `HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run`. Its data is `"<folder>\bluecaster-core.exe"`, followed by `--background` when **Start in the tray** is on. To turn the setting off manually, delete that value.
