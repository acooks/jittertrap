# Changes

Each release's section is its GitHub release notes (scripts/release-notes.sh).

## 0.09

The first release since 0.08 (2016), and the first with packages: download the one for your system below. See [Installing JitterTrap](https://github.com/acooks/jittertrap#installing-jittertrap).

| System | Package |
|---|---|
| Ubuntu 22.04, 24.04, 26.04; Debian 12, 13 (amd64, arm64) | `jittertrap_0.09_<distro>_<arch>.deb` |
| Fedora 43, 44; Enterprise Linux 9, 10 with EPEL (x86_64, aarch64) | `jittertrap-0.09-1.<dist>.<arch>.rpm` |
| Alpine 3.22–3.25 (x86_64, aarch64) | `jittertrap-0.09-r0_alpine<release>_<arch>.apk` |
| OpenWrt 25.12 (x86_64, aarch64_generic, mips_24kc, arm_cortex-a7_neon-vfpv4) | `jittertrap-0.09-r1_openwrt25.12_<arch>.apk`, and `luci-app-jittertrap-0.09-r1_openwrt25.12.apk` |

The packages are not signed yet: Alpine and OpenWrt need `apk add --allow-untrusted`.

### What's new since 0.08

**Measurement**
- Top talkers: throughput and packet rate per flow (protocol, addresses, ports and DSCP, IPv4 and IPv6): the top 20, and the next 20 together as "other". VLAN-tagged traffic is decoded, including stacked tags (802.1Q and 802.1ad).
- TCP analysis per flow: round-trip time, advertised window (with scaling), and markers for SYN/FIN/RST, zero windows, duplicate ACKs, retransmissions and ECN.
- RTP video and audio streams are detected (H.264, H.265, VP8, VP9, AV1), with codec, frame rate, bitrate, jitter and loss, and resolution for H.264 and H.265; MPEG-TS video streams with their codec and continuity errors. H.264 and H.265 RTP video can be played in the browser over WebRTC (not with the OpenWrt packages).
- Charts: oscilloscope-style time axis, log/linear y-axis switch, side-by-side layout on wide screens, better mobile layout, and faster drawing for 10 Gbit/s and many streams.

**Impairments and capture**
- Rate limiting, alongside delay, jitter and loss.
- Impairment programs: scripted sequences of impairments, run from the web UI.
- A rolling 30-second packet capture: trigger it, then download the pcap. It is buffered in memory (10% of available memory by default, 16–256 MB; a client can ask for more, up to half of the available memory), written to a private directory, and the oldest captures are deleted to keep at most three.
- The interface list updates as interfaces come and go.

**Server and deployment**
- Runs as an unprivileged user with only the capabilities it needs (CAP_NET_RAW, CAP_NET_ADMIN, CAP_SYS_NICE); systemd and OpenRC services for the full tool and for a measurement-only monitor, of which only one runs at a time.
- Websocket messages are compressed, and slow clients get a lower message rate instead of stalling the server.
- Rejects malformed messages, and websockets opened by other sites' pages.
- Doesn't crash on malformed packets or messages, or when the chosen interface can't be captured on, no allowed interface is present yet, or netlink is unavailable. The packet decoders and message parsers are fuzz-tested (`make -C fuzz run`).
- Works behind a TLS reverse proxy (the web client uses wss:// over HTTPS); see `deploy/` for an nginx example.
- Runs on one-CPU systems, and uses real-time scheduling only where its threads can have CPUs of their own; real-time scheduling now also works with musl (Alpine, OpenWrt).

**jittertrap-cli** works again, with TLS: `-s` verifies the server's certificate, and `-k` accepts a self-signed one. Both programs have man pages.

### Upgrading from a source install

`make install` of earlier versions put `jt-server` in `/usr/bin` and the web UI in `/var/lib/jittertrap`. The packages replace `/usr/bin/jt-server`, and serve the web UI from `/usr/share/jittertrap/html`; remove `/var/lib/jittertrap` yourself once you have installed the package.

If you copied a unit file from `deploy/` to `/etc/systemd/system`, it overrides the package's: stop and disable it, remove `/etc/systemd/system/jittertrap*.service`, and run `systemctl daemon-reload` before enabling a packaged service.

### Security

The web UI has no authentication: anyone who can reach its port can choose any allowed interface (`-a`, or `allowed_ifaces` on OpenWrt, limits them), watch its traffic statistics, capture and download its packets (other hosts' traffic included), play the H.264 and H.265 RTP video it carries (except with the OpenWrt packages), and, with the full service, impair its traffic. The services listen on port 8080 on every address and are not enabled on install; restrict access to the port before you enable one.
