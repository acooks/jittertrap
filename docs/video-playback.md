# Video Stream Playback

JitterTrap can detect and play back video streams directly in your browser using WebRTC. This allows you to visually verify the quality of video streams while simultaneously analyzing their network characteristics.

## Overview

When JitterTrap detects an RTP video stream (H.264, H.265/HEVC, VP8, VP9, or AV1), a play button appears next to the flow in the Top Talkers view. Clicking this button opens a video overlay that displays the live stream.

The video playback works by:
1. Depacketizing RTP packets received on the capture interface
2. Re-packetizing them into WebRTC format with SRTP encryption
3. Streaming to the browser via a WebRTC PeerConnection

This approach provides sub-second latency playback without requiring any plugins or external players.

## Supported Codecs

| Codec | Browser Support |
|-------|-----------------|
| H.264 | All modern browsers (Chrome, Firefox, Edge, Safari) |
| H.265/HEVC | Safari; Chrome 136+ and Edge 136+ with hardware decoding |

**Note:** H.265/HEVC WebRTC support was added to Chrome in version 136 (May 2025). It decodes H.265 only in hardware, so the computer's graphics hardware and driver must support it; on Linux they often don't. JitterTrap shows an error when the browser can't play H.265.

VP8, VP9, and AV1 streams are detected by JitterTrap but WebRTC playback is not yet implemented for these codecs.

## Using Video Playback

1. Start JitterTrap and select a network interface
2. Wait for video streams to be detected (shown in Top Talkers)
3. Click the **▶** play button next to a video flow
4. The video overlay opens and begins playback once a keyframe is received

### Video Overlay Controls

- **Close (×)** — Stop playback and close the overlay
- **Fullscreen (F)** — Toggle fullscreen mode
- **Escape** — Close the overlay (or exit fullscreen if active)

The overlay displays:
- Current playback status (Connecting, Waiting for keyframe, Playing)
- Video resolution and framerate

## Technical Details

### Mid-Stream Joins

When you start playback on an already-running stream, JitterTrap waits for the next keyframe (IDR/IRAP) before beginning playback. This ensures the decoder receives a clean starting point. For streams with long GOP intervals (e.g., 10 seconds), there may be a delay before video appears.

### Reordered and Lost Packets

Packets that arrive out of order are put back in order, waiting up to 50 ms for a missing one. A frame that lost a packet is not shown, unless it's a keyframe: a damaged one is still a better start for the frames after it than an old picture. The frames after a missing one build on it, so the picture can still show damage until the next keyframe: that is what the stream's receiver has to deal with too.

### Parameter Set Handling

For H.264, JitterTrap stores SPS (Sequence Parameter Set) and PPS (Picture Parameter Set) NAL units and bundles them with every IDR frame sent to the browser.

For H.265, JitterTrap stores VPS (Video Parameter Set), SPS, and PPS NAL units and bundles them with every IRAP frame. This ensures the decoder always has the necessary parameters.

### NACK Support

The WebRTC bridge includes a NACK responder that can retransmit lost packets when requested by the browser. This improves reliability on lossy networks.

## Build Configuration

WebRTC playback is enabled by default. To disable it:

```bash
make ENABLE_WEBRTC_PLAYBACK=0
```

This removes the libdatachannel dependency and reduces the binary size.

### libdatachannel

JitterTrap bundles libdatachannel 0.24.9 rather than using system packages because:

1. **Ubuntu 22.04** doesn't have libdatachannel in its repositories
2. **Fedora's libdatachannel 0.21.x** has a bug where H.265 RTP timestamps are not set correctly, causing playback to freeze

The bundled library is built automatically on first compile. To use a system-installed libdatachannel instead:

```bash
make LIBDATACHANNEL_DIR=/usr
```

## Troubleshooting

### "Waiting for keyframe" stays forever
The source stream may not be sending keyframes, or the keyframe interval is very long. Try waiting longer or check that the source is actively streaming. If the stream loses packets, its keyframes may arrive damaged: playback then starts with the second one, and shows the damage.

### "Codec not supported" error
Your browser doesn't support the stream's codec via WebRTC. For H.265, use Safari, or Chrome 136+ on a computer that can decode H.265 in hardware (`chrome://gpu` lists it under "Video Acceleration Information").

### Video freezes periodically
This may indicate packet loss between JitterTrap and the video source. Check the jitter and packet loss statistics in the flow details.

If no loss is shown there, the browser may be dropping packets. Firefox does with very large keyframes (seen with a 60 Mbit/s stream); try Chrome.

### No play button appears
JitterTrap may not have detected the stream as video. Ensure it's a valid RTP stream with a recognized payload type.
