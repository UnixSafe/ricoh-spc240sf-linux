#!/usr/bin/env python3
"""Dump and strictly validate a DDST file produced by rastertoddst."""

from __future__ import annotations

import struct
import sys


def be32(b: bytes, off: int) -> int:
    return struct.unpack(">I", b[off : off + 4])[0]


def be16(b: bytes, off: int) -> int:
    return struct.unpack(">H", b[off : off + 2])[0]


def dump(path: str) -> int:
    with open(path, "rb") as f:
        data = f.read()
    off = 0
    n = len(data)
    page = 0
    band = 0
    page_bands = 0
    expected_bands = 0
    page_channels = 0
    headers: list[bytes] = []
    errors: list[str] = []

    def error(message: str) -> None:
        errors.append(message)
        print(f"ERROR: {message}", file=sys.stderr)

    while off < n:
        if n - off < 4:
            error(f"truncated magic at 0x{off:08x}")
            break
        magic = data[off : off + 4]
        headers.append(magic)
        if magic == b"GJET":
            if n - off < 0xA8:
                error(f"truncated GJET at 0x{off:08x}")
                break
            length = be32(data, off + 4)
            if length != 0xA8:
                error(f"GJET length is {length}, expected 168")
            host = data[off + 8 : off + 0x48].rstrip(b"\0").decode("latin-1", "replace")
            title = data[off + 0x48 : off + 0x88].rstrip(b"\0").decode("latin-1", "replace")
            user_code = data[off + 0x98 : off + 0xA8].rstrip(b"\0").decode("latin-1", "replace")
            print(f"@{off:08x} GJET len={length} host={host!r} title={title!r} user_code={user_code!r}")
            off += length
        elif magic == b"GDIJ":
            if n - off < 0x78:
                error(f"truncated GDIJ at 0x{off:08x}")
                break
            length = be32(data, off + 4)
            if length != 0x78:
                error(f"GDIJ length is {length}, expected 120")
            version = data[off + 9]
            copies = be16(data, off + 0xA)
            duplex_b = data[off + 0x10]   # 0x00 simplex, 0x02 duplex
            collate_b = data[off + 0x11]  # 0x00 off, 0x08 on
            const = be16(data, off + 0x12)
            submitted = be32(data, off + 0x14)
            color = data[off + 0x18]
            bpp_flag = be16(data, off + 0x20)
            title = data[off + 0x38 : off + 0x78].rstrip(b"\0").decode("latin-1", "replace")
            second = (submitted & 0x1F) * 2
            minute = (submitted >> 5) & 0x3F
            hour = (submitted >> 11) & 0x1F
            year = 1980 + ((submitted >> 16) & 0x3F)
            month = (submitted >> 23) & 0x0F
            day = (submitted >> 27) & 0x1F
            submitted_text = f"{year:04d}-{month:02d}-{day:02d}T{hour:02d}:{minute:02d}:{second:02d}"
            if not (1 <= month <= 12 and 1 <= day <= 31 and hour <= 23 and minute <= 59 and second <= 59):
                error(f"invalid GDIJ submitted time 0x{submitted:08x}")
            print(
                f"@{off:08x} GDIJ len={length} version=0x{version:02x} copies={copies} "
                f"duplex=0x{duplex_b:02x} collate=0x{collate_b:02x} const=0x{const:04x} "
                f"submitted={submitted_text} color={color} bpp_flag=0x{bpp_flag:04x} title={title!r}"
            )
            off += length
        elif magic == b"GDIP":
            if n - off < 0x40:
                error(f"truncated GDIP at 0x{off:08x}")
                break
            if page and page_bands != expected_bands:
                error(f"page {page} has {page_bands} bands, expected {expected_bands}")
            length = be32(data, off + 4)
            if length != 0x40:
                error(f"GDIP length is {length}, expected 64")
            media = data[off + 0x08]
            tray = data[off + 0x09]
            paper_type = data[off + 0x0A]
            w = be16(data, off + 0x0C)
            h = be16(data, off + 0x0E)
            channels = data[off + 0x20]
            duplex_status = data[off + 0x21]
            side = be16(data, off + 0x22)
            bands = be16(data, off + 0x36)
            paper_w_um = be32(data, off + 0x38)
            paper_h_um = be32(data, off + 0x3C)
            page += 1
            band = 0
            page_bands = 0
            expected_bands = bands
            page_channels = channels
            if w % 128:
                error(f"page {page}: dither width {w} is not 128-bit aligned")
            if not (50_000 <= paper_w_um <= 1_500_000 and 50_000 <= paper_h_um <= 1_500_000):
                error(f"page {page}: implausible physical paper size in micrometres")
            print(
                f"@{off:08x} GDIP page={page} len={length} {w}x{h} ch={channels} "
                f"media=0x{media:02x} tray=0x{tray:02x} type=0x{paper_type:02x} "
                f"duplex=0x{duplex_status:02x} side={side} bands={bands} "
                f"paper_um={paper_w_um}x{paper_h_um}"
            )
            off += length
        elif magic == b"GDIB":
            if n - off < 0x20:
                error(f"truncated GDIB at 0x{off:08x}")
                break
            band += 1
            page_bands += 1
            flags = be32(data, off + 0x04)
            kS = be32(data, off + 0x08)
            yS = be32(data, off + 0x0C)
            mS = be32(data, off + 0x10)
            cS = be32(data, off + 0x14)
            w = be16(data, off + 0x18)
            h = be16(data, off + 0x1A)
            eop = data[off + 0x1E]
            print(
                f"@{off:08x} GDIB band={band} flags=0x{flags:08x} "
                f"K={kS} Y={yS} M={mS} C={cS} {w}x{h} eop={eop}"
            )
            sizes = (("K", kS), ("Y", yS), ("M", mS), ("C", cS))
            if page_channels == 1 and any(size for _, size in sizes[1:]):
                error(f"page {page} band {band}: mono page contains color planes")
            if page_channels == 4 and any(size == 0 for _, size in sizes):
                error(f"page {page} band {band}: color page is missing a plane")
            payload_off = off + 0x20
            payload_total = sum(size for _, size in sizes)
            if payload_off + payload_total > n:
                error(f"page {page} band {band}: payload exceeds file size")
                break
            for plane_name, size in sizes:
                if size == 0:
                    continue
                plane = data[payload_off : payload_off + size]
                if size < 20:
                    error(f"page {page} band {band} {plane_name}: JBIG payload shorter than BIH")
                else:
                    xd = be32(plane, 4)
                    yd = be32(plane, 8)
                    l0 = be32(plane, 12)
                    order, options = plane[18], plane[19]
                    if (size - 20) % 32:
                        error(f"page {page} band {band} {plane_name}: BID is not 32-byte aligned")
                    if (xd, yd) != (w, h):
                        error(f"page {page} band {band} {plane_name}: BIH is {xd}x{yd}, header is {w}x{h}")
                    if (l0, order, options) != (256, 0x03, 0x40):
                        error(
                            f"page {page} band {band} {plane_name}: "
                            f"BIH L0/order/options={l0}/0x{order:02x}/0x{options:02x}"
                        )
                payload_off += size
            off = payload_off
        elif magic == b"JIDG":
            if page and page_bands != expected_bands:
                error(f"page {page} has {page_bands} bands, expected {expected_bands}")
            print(f"@{off:08x} JIDG end-of-job")
            off += 4
        else:
            print(f"@{off:08x} UNKNOWN magic={magic!r}; aborting")
            error(f"unknown magic {magic!r} at 0x{off:08x}")
            break
    if headers[:2] != [b"GDIJ", b"GJET"]:
        error("job must start with GDIJ followed by GJET")
    if not headers or headers[-1] != b"JIDG":
        error("job is missing its final JIDG marker")
    print(f"-- end at {off:08x} (file size {n})")
    if errors:
        print(f"-- INVALID: {len(errors)} error(s)", file=sys.stderr)
        return 1
    print("-- VALID DDST stream")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("Usage: parse_ddst.py <file.ddst>", file=sys.stderr)
        sys.exit(2)
    sys.exit(dump(sys.argv[1]))
