## JitterTrap

[![Coverity Status](https://scan.coverity.com/projects/4088/badge.svg)](https://scan.coverity.com/projects/4088)
[![Build Status](https://github.com/acooks/jittertrap/actions/workflows/main.yml/badge.svg)](https://github.com/acooks/jittertrap/actions/workflows/main.yml)

JitterTrap is a real-time network performance analysis tool for engineers working with delay-sensitive networked applications and devices. It provides live measurements, per-flow TCP analysis, and network impairment emulation—all through a web-based interface.

### Key Features

**Real-time Traffic Analysis**
- Throughput (bits/s, packets/s) with configurable sampling intervals (5ms–1000ms)
- Inter-packet gap measurement to detect buffering and scheduling issues
- Top Talkers breakdown by flow (source/destination IP:port)
- Multicast streams from senders to subscribers, with warnings when IGMP subscriptions are going to run out

**TCP Flow Analysis**
- **Round-Trip Time (RTT)** — measured from TCP sequence/ACK pairs, with EWMA smoothing
- **Advertised Window** — tracks receive window with proper window scaling (RFC 7323)
- **Connection State** — visual markers for SYN, FIN, RST events
- **Congestion Events** — detects zero window, duplicate ACKs, retransmissions, ECN

**Video & Audio Stream Analysis**
- Automatic detection of RTP video streams (H.264, H.265, VP8/VP9) and MPEG-TS
- Codec identification, resolution, framerate, and bitrate extraction
- Jitter measurement and packet loss tracking per stream
- In-browser video playback via WebRTC (click the play button on any detected stream)

**Network Impairment Emulation**
- Inject delay, jitter, packet loss, and rate limit on egress traffic
- Scriptable impairment programs for automated testing

**Packet Capture**
- 30-second rolling buffer with trap-triggered capture
- Download as pcap for Wireshark analysis

### Use Cases

- **Characterise source behaviour** — measure throughput, packet rates, and jitter from devices under test
- **Characterise destination behaviour** — inject impairments to verify application resilience to delay, jitter, loss, and rate limiting
- **Debug TCP performance** — identify RTT spikes, window limitations, and retransmission patterns
- **Network congestion analysis** — real-time visibility into traffic patterns

The user interface is a web application. [Try the demo](http://demo.jittertrap.net) hosted on AWS Sydney.

Please use [GitHub Discussions](https://github.com/acooks/jittertrap/discussions) for questions and suggestions.


## Installing JitterTrap

[Releases](https://github.com/acooks/jittertrap/releases) carry packages for x86-64 and 64-bit Arm. Download the one for your system and install it; the package manager pulls in the dependencies.

Ubuntu 22.04, 24.04 and 26.04, Debian 12 and 13:

    sudo apt install ./jittertrap_0.09_ubuntu24.04_amd64.deb

Fedora 43 and 44, and Enterprise Linux 9 and 10 (built and tested on AlmaLinux), where EPEL provides libwebsockets:

    sudo dnf install epel-release                    # Enterprise Linux only
    sudo dnf install ./jittertrap-0.09-1.fc44.x86_64.rpm

Alpine 3.22 to 3.25. The package is signed with a throwaway build key, hence `--allow-untrusted`:

    apk add --allow-untrusted ./jittertrap-0.09-r0_alpine3.25_x86_64.apk

Each package installs two services and enables neither. Enable one only: only one can run at a time. Both listen on port 8080 on every address, so restrict access to that port first. With systemd:

    sudo systemctl enable --now jittertrap           # measurement and impairments
    sudo systemctl enable --now jittertrap-monitor   # measurement only

With OpenRC (Alpine):

    rc-update add jittertrap && rc-service jittertrap start   # or jittertrap-monitor

To switch, disable the one you have first, or either may start at the next boot:

    sudo systemctl disable --now jittertrap && sudo systemctl enable --now jittertrap-monitor
    rc-update del jittertrap && rc-service jittertrap stop     # OpenRC, then add the other

See [deploy/README.md](deploy/README.md) for the capabilities each service needs.

OpenWrt 25.12, for x86_64, aarch64_generic, mips_24kc and arm_cortex-a7_neon-vfpv4 (find your router's in `/etc/openwrt_release`, `DISTRIB_ARCH`). Copy the package to the router and install it, with the LuCI app (one file for every architecture) if you want a settings page; as with Alpine, `--allow-untrusted`:

    apk add --allow-untrusted ./jittertrap-0.09-r1_openwrt25.12_mips_24kc.apk
    apk add --allow-untrusted ./luci-app-jittertrap-0.09-r1_openwrt25.12.apk   # optional

The service is off after installing: it has no authentication, and with the default firewall anyone on the LAN can reach it. Enable it under Services → JitterTrap in LuCI, or:

    uci set jittertrap.main.enabled=1 && uci commit jittertrap && service jittertrap start

It listens on port 8080, runs in a procd jail as its own user, and pulls in `kmod-netem` for impairments. To build the packages yourself, see [contrib/openwrt](contrib/openwrt).

## Building JitterTrap
### Dependencies
* [libnl](https://www.infradead.org/~tgr/libnl/) >= 3.2.24
* [libwebsockets](https://libwebsockets.org/index.html) >= 1.6
* [libjansson](http://www.digip.org/jansson/) >= 2.6

#### Fedora  

Build dependencies:  

    sudo dnf install libnl3-devel jansson-devel libwebsockets-devel libpcap-devel

Run-time dependencies:

    sudo dnf install libnl3 jansson libwebsockets libpcap


#### Ubuntu  

Build dependencies:

    sudo apt-get install libnl-3-dev libnl-route-3-dev libnl-genl-3-dev libjansson-dev libwebsockets-dev libncurses5-dev libpcap-dev pkgconf

WebRTC playback also needs `cmake` and `libssl-dev` to build the bundled libdatachannel.

### Compiling JitterTrap

Fetch (with submodules for WebRTC support):

    git clone --recurse-submodules https://github.com/acooks/jittertrap.git

Or if you've already cloned:

    git submodule update --init --recursive

Build:

    cd jittertrap
    make

Run `make help` to see build configuration options, or `make config` to see current settings.

Install (to `/usr/bin`, `/usr/share/jittertrap/html` and, for the bundled libdatachannel, `/usr/lib/jittertrap`):

    sudo make install

`make install` only copies what `make` built, and stops if that is missing or out of date. Give it the same settings you gave `make` (for example `sudo make install WEB_SERVER_DOCUMENT_ROOT=/srv/jittertrap`): apart from `PKGLIBDIR`, it does not check them.

### WebRTC Video Playback

WebRTC video playback is enabled by default. JitterTrap bundles [libdatachannel](https://github.com/paullouisageneau/libdatachannel) 0.23+ which is built automatically on first compile.

**Supported codecs:** H.264 (all browsers), H.265/HEVC (Safari, or Chrome 136+ with hardware decoding)

**Browser requirements:**
- Chrome, Firefox, Edge, Safari for H.264
- Safari, or Chrome 136+ or Edge 136+ on a computer that can decode H.265 in hardware, for H.265/HEVC

To disable WebRTC playback (reduces binary size and build dependencies):

    make ENABLE_WEBRTC_PLAYBACK=0

## Running JitterTrap

Basic usage:

    sudo ./server/jt-server --port 8080 --resource_path html5-client/output/

Then open http://localhost:8080/ in your browser.

### Command-line Options

| Option | Description |
|--------|-------------|
| `-p, --port PORT` | HTTP server port (default: 80) |
| `-r, --resource_path PATH` | Path to web UI files |
| `-a, --allowed IFACE` | Restrict to specific interface(s) (repeatable) |
| `-i, --interface IFACE` | Bind the web server to one interface, e.g. `lo` behind a reverse proxy |
| `-O, --allow-origin LIST` | Also accept websockets from these origins (comma-separated), for a proxy that rewrites `Host` |

Example with interface filtering:

    sudo ./server/jt-server -p 8080 -r html5-client/output/ --allowed eth0 --allowed eth1

### Requirements

JitterTrap requires root privileges (or `CAP_NET_ADMIN` capability) for:
- Packet capture on network interfaces
- Network impairment injection via tc/netem

## Contributing

Contributions are welcome! Please use [GitHub Issues](https://github.com/acooks/jittertrap/issues) for bug reports and [GitHub Discussions](https://github.com/acooks/jittertrap/discussions) for questions and feature suggestions.
