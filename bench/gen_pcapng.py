#!/usr/bin/env python3
"""Deterministic benchmark pcapng: Ethernet/IPv4/UDP frames, 64-80 bytes.

Same seed and size always give the same bytes, so a dataset never has to be
shipped: every runner regenerates it identically.

usage: gen_pcapng.py <out> <size_mb> <seed>
"""

import random
import struct
import sys

MIN_LEN, MAX_LEN = 64, 80
SRC_MAC = bytes.fromhex("020000000001")  # locally administered
DST_MAC = bytes.fromhex("020000000002")
SRC_IP = bytes([10, 0, 0, 1])
DST_IP = bytes([10, 0, 0, 2])

EPB_HDR = struct.Struct("<IIIIIII")  # type, len, iface, ts_hi, ts_lo, cap, orig


def ipv4_checksum(hdr: bytes) -> int:
    s = sum(struct.unpack("!10H", hdr))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def l2l3l4_header(frame_len: int) -> bytes:
    ip_len = frame_len - 14
    ip = bytearray(
        struct.pack("!BBHHHBBH4s4s", 0x45, 0, ip_len, 0, 0x4000, 64, 17, 0, SRC_IP, DST_IP)
    )
    struct.pack_into("!H", ip, 10, ipv4_checksum(bytes(ip)))
    udp = struct.pack("!HHHH", 4000, 4001, ip_len - 20, 0)  # UDP csum 0 = none
    return DST_MAC + SRC_MAC + b"\x08\x00" + bytes(ip) + udp


def main() -> None:
    out, size_mb, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    target = size_mb * 1024 * 1024
    rng = random.Random(seed)
    headers = {n: l2l3l4_header(n) for n in range(MIN_LEN, MAX_LEN + 1)}
    pool = rng.randbytes(1 << 20)  # payload source, sliced at random offsets

    shb = struct.pack("<IIIHHqI", 0x0A0D0D0A, 28, 0x1A2B3C4D, 1, 0, -1, 28)
    idb = struct.pack("<IIHHII", 1, 20, 1, 0, 0, 20)  # linktype 1 = Ethernet

    written = 0
    ts_us = 0
    with open(out, "wb") as f:
        f.write(shb + idb)
        written += len(shb) + len(idb)
        buf = bytearray()
        while written < target:
            n = rng.randint(MIN_LEN, MAX_LEN)
            hdr = headers[n]
            off = rng.randrange(0, len(pool) - MAX_LEN)
            frame = hdr + pool[off : off + n - len(hdr)]
            pad = (-n) & 3
            total = EPB_HDR.size + n + pad + 4
            buf += EPB_HDR.pack(6, total, 0, ts_us >> 32, ts_us & 0xFFFFFFFF, n, n)
            buf += frame
            buf += b"\x00" * pad
            buf += struct.pack("<I", total)
            ts_us += 1
            written += total
            if len(buf) >= 1 << 22:
                f.write(buf)
                buf.clear()
        f.write(buf)


if __name__ == "__main__":
    main()
