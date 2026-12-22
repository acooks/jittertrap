#!/usr/bin/env python3
"""Write seed inputs for fuzz-packet into the directory given: one file per
kind of traffic toptalk decodes, each a link-type byte (0 Ethernet, 1 Linux
cooked) then packets, each a 2-byte big-endian length and its bytes.
With --igmp, those for fuzz-igmp: one IGMP message each."""
import os
import struct
import sys


def csum(b):
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    s = (s >> 16) + (s & 0xFFFF)
    s += s >> 16
    return ~s & 0xFFFF


def ip4(proto, payload, src=b"\x0a\0\0\x01", dst=b"\x0a\0\0\x02", opts=b"", tos=0):
    ihl = 5 + len(opts) // 4
    h = struct.pack("!BBHHHBBH4s4s", 0x40 | ihl, tos, 20 + len(opts) + len(payload),
                    1, 0x4000, 64, proto, 0, src, dst) + opts
    return h[:10] + struct.pack("!H", csum(h)) + h[12:] + payload


def ip6(nh, payload, ext=b""):
    return (struct.pack("!IHBB", 6 << 28, len(ext) + len(payload), nh, 64)
            + b"\x20\x01\x0d\xb8" + b"\0" * 11 + b"\x01"
            + b"\x20\x01\x0d\xb8" + b"\0" * 11 + b"\x02" + ext + payload)


def tcp(sport, dport, flags, payload=b"", seq=1000, ack=0, opts=b""):
    off = (20 + len(opts)) // 4
    return struct.pack("!HHIIBBHHH", sport, dport, seq, ack, off << 4, flags,
                       65535, 0, 0) + opts + payload


def udp(sport, dport, payload):
    return struct.pack("!HHHH", sport, dport, 8 + len(payload), 0) + payload


def eth(ethertype, payload, vlan=None):
    h = b"\x02\0\0\0\0\x01\x02\0\0\0\0\x02"
    if vlan is not None:
        h += struct.pack("!HH", 0x8100, vlan)
    return h + struct.pack("!H", ethertype) + payload


def sll(ethertype, payload):
    return struct.pack("!HHH8sH", 0, 1, 6, b"\x02\0\0\0\0\x01\0\0", ethertype) + payload


def rtp(pt, seq, ts, payload, marker=0):
    return struct.pack("!BBHII", 0x80, (marker << 7) | pt, seq, ts, 0x1234) + payload


SYN_OPTS = b"\x02\x04\x05\xb4\x04\x02\x08\x0a\0\0\0\x01\0\0\0\0\x01\x03\x03\x07"
SPS = b"\x67\x42\xc0\x1f\xda\x01\x40\x16\xe8\x06\xd0\xa1\x35"
SDP = (b"RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Type: application/sdp\r\n"
       b"Content-Length: 120\r\n\r\nv=0\r\nm=video 0 RTP/AVP 96\r\n"
       b"a=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1\r\n"
       b"a=control:trackID=1\r\n")


def igmp(msg_type, code, rest):
    m = struct.pack("!BBH", msg_type, code, 0) + rest
    return m[:2] + struct.pack("!H", csum(m)) + m[4:]


GROUP = b"\xef\x01\x02\x03"
SSM_GROUP = b"\xe8\x01\x02\x03"
IGMP = {
    "v1-query": igmp(0x11, 0, b"\0" * 4),
    "v2-query": igmp(0x11, 100, b"\0" * 4),
    "v2-group-query": igmp(0x11, 10, GROUP),
    "v3-query": igmp(0x11, 100, b"\0" * 4 + b"\x02\x7d\0\0"),
    "v3-source-query": igmp(0x11, 0x8f, SSM_GROUP + b"\x0a\x9f\0\x01\x0a\0\0\x01"),
    "v1-report": igmp(0x12, 0, GROUP),
    "v2-report": igmp(0x16, 0, GROUP),
    "v2-leave": igmp(0x17, 0, GROUP),
    "v3-report": igmp(0x22, 0, b"\0\0\0\x03" + b"\x04\0\0\0" + GROUP
                      + b"\x05\x01\0\x01" + SSM_GROUP + b"\x0a\0\0\x01" + b"aux!"
                      + b"\x03\0\0\0" + GROUP),
}


def seeds():
    yield "tcp4-handshake", 0, [
        eth(0x0800, ip4(6, tcp(40000, 80, 0x02, opts=SYN_OPTS))),
        eth(0x0800, ip4(6, tcp(80, 40000, 0x12, seq=5000, ack=1001, opts=SYN_OPTS),
                        src=b"\x0a\0\0\x02", dst=b"\x0a\0\0\x01")),
        eth(0x0800, ip4(6, tcp(40000, 80, 0x18, b"GET / HTTP/1.1\r\n\r\n", seq=1001, ack=5001))),
        eth(0x0800, ip4(6, tcp(80, 40000, 0x10, seq=5001, ack=1019),
                        src=b"\x0a\0\0\x02", dst=b"\x0a\0\0\x01")),
        eth(0x0800, ip4(6, tcp(40000, 80, 0x11, seq=1019, ack=5001))),
    ]
    yield "tcp6", 0, [eth(0x86dd, ip6(6, tcp(40000, 443, 0x02, opts=SYN_OPTS)))]
    yield "ip6-ext", 0, [eth(0x86dd, ip6(0, udp(5000, 5001, b"x" * 16),
                                         ext=bytes([17, 0]) + b"\x01\x04\0\0\0\0"))]
    yield "ip4-options", 0, [eth(0x0800, ip4(17, udp(5000, 5001, b"y" * 8),
                                             opts=b"\x07\x07\x04\0\0\0\0\x01"))]
    yield "vlan", 0, [eth(0x0800, ip4(17, udp(5000, 5001, b"z" * 8)), vlan=100)]
    yield "qinq", 0, [eth(0x8100, struct.pack("!HH", 200, 0x0800)
                          + ip4(17, udp(5000, 5001, b"z" * 8)), vlan=100)]
    yield "icmp4", 0, [eth(0x0800, ip4(1, b"\x08\0\0\0\0\x07\0\x01" + b"p" * 8))]
    yield "icmp6", 0, [eth(0x86dd, ip6(58, b"\x80\0\0\0\0\x07\0\x01" + b"p" * 8))]
    yield "sll-udp", 1, [sll(0x0800, ip4(17, udp(53, 5353, b"q" * 12), tos=0xb8))]
    rtp_pkts = []
    for i in range(4):
        nal = SPS if i == 0 else b"\x7c\x85" + b"\xaa" * 40  # SPS, then FU-A IDR
        rtp_pkts.append(eth(0x0800, ip4(17, udp(6000, 6002, rtp(96, i, 3000 * i, nal, i == 3)),
                                        tos=0x88)))
    yield "rtp-h264", 0, rtp_pkts
    ts = b"\x47\x40\x00\x10" + b"\xff" * 184
    yield "mpegts", 0, [eth(0x0800, ip4(17, udp(7000, 1234, ts * 7)))]
    yield "rtsp", 0, [
        eth(0x0800, ip4(6, tcp(40001, 554, 0x18,
                               b"DESCRIBE rtsp://cam/stream RTSP/1.0\r\nCSeq: 2\r\n\r\n"))),
        eth(0x0800, ip4(6, tcp(554, 40001, 0x18, SDP, seq=7000),
                        src=b"\x0a\0\0\x02", dst=b"\x0a\0\0\x01")),
    ]
    yield "igmp", 0, [eth(0x0800, ip4(2, m, dst=GROUP, opts=b"\x94\x04\0\0"))
                      for m in IGMP.values()]


def main():
    out = sys.argv[-1]
    os.makedirs(out, exist_ok=True)
    if "--igmp" in sys.argv[1:-1]:
        for name, data in IGMP.items():
            with open(os.path.join(out, name), "wb") as f:
                f.write(data)
        return
    for name, link, pkts in seeds():
        data = bytes([link]) + b"".join(struct.pack("!H", len(p)) + p for p in pkts)
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
