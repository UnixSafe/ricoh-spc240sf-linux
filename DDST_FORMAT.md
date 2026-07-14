# Ricoh DDST (Distributed Document Streaming Technology) Format
## Reverse-engineered from RicohAficioSPC240SFFilter (macOS) – 2026-05-20

This document describes the binary spool format consumed by the Ricoh
Aficio SP C240SF over USB/network. The Mac/Windows hosts both produce
this stream; on Linux we have to generate it ourselves.

All multi-byte fields in DDST headers are **big-endian** unless stated.
Magic numbers appear as 4 ASCII characters when read in stream order.

## Stream layout

```
+-------------------+
| GDIJ (120 bytes)  | job header (copies, date, title and mode)
+-------------------+
| GJET (168 bytes)  | job metadata (host, title and accounting code)
+-------------------+
| GDIP (64 bytes)   | page 1 header
+-------------------+
| GDIB band 1.1     |
| K plane (JBIG)    |
| Y plane (JBIG)    | -- only if color (channelCount == 4)
| M plane (JBIG)    |
| C plane (JBIG)    |
+-------------------+
| GDIB band 1.N ... |
+-------------------+
| GDIP page 2 ...   |
+-------------------+
| JIDG (4 bytes)    | end of job marker
+-------------------+
```

## GJET — Job Start (168 bytes, written once)

| Offset | Size | Field          |
|--------|------|----------------|
| 0x00   | 4    | "GJET"         |
| 0x04   | 4    | BE32 = 0xA8 (length) |
| 0x08   | 64   | hostname (NUL padded; "localhost" if gethostname() fails) |
| 0x48   | 64   | print job name (from CUPS argv[3]) |
| 0x88   | 16   | reserved (zero) |
| 0x98   | 16   | Ricoh accounting `UserCode` (NUL padded; empty by default, not the Unix/CUPS login) |

## GDIJ — Job Header (120 bytes, written once)

| Offset | Size | Field |
|--------|------|-------|
| 0x00   | 4    | "GDIJ" |
| 0x04   | 4    | BE32 = 0x78 (length=120) |
| 0x08   | 1    | reserved (0x00) |
| 0x09   | 1    | format version = 0x64 (100) |
| 0x0A   | 2    | BE16 copy count (`cups_page_header2_t.NumCopies`) |
| 0x0C   | 4    | reserved (zero) |
| 0x10   | 1    | duplex byte: 0x00 simplex, 0x02 duplex |
| 0x11   | 1    | collate byte: 0x00 off, 0x08 on (independent of duplex) |
| 0x12   | 2    | BE16 = 0x00A8 (constant) |
| 0x14   | 4    | BE32 local `destinyDate` (packed date/time; not a process PID) |
| 0x18   | 1    | byte: 1 if color (channelCount==4), 0 if mono |
| 0x19   | 1    | reserved |
| 0x1A   | 6    | reserved |
| 0x20   | 1    | = 0x01 (constant) |
| 0x21   | 1    | = ditherBPP-1 (0 for 1-bit halftone) |
| 0x22   | 2    | little-endian 0x0200 → bytes 0x00 0x02 (NOT big-endian) |
| 0x24   | 20   | reserved (zero) |
| 0x38   | 64   | document/job title (CUPS argv[3], NUL padded) |
| 0x78   | end  | |

The `destinyDate` at `GDIJ+0x14` is built from local time. Its packed bits are
seconds/2 at 0–4, minutes at 5–10, hours at 11–15, `(year-1980) & 0x3f` at
16–21, month at 23–26 and day at 27–31; bit 22 remains zero. This layout was
confirmed in the macOS filter's `destinyDate` method and must not be replaced
with a PID or an Unix timestamp.

## GDIP — Page Header (64 bytes, before each page)

| Offset | Size | Field |
|--------|------|-------|
| 0x00   | 4    | "GDIP" |
| 0x04   | 4    | BE32 = 0x40 (length=64) |
| 0x08   | 1    | media size code (0x09=A4, 0x01=Letter, 0x05=Legal, 0x0B=A5, 0x0D=B5, 0x58=B6, 0x46=A6, 0x07=Exec, 0x14=Env10, 0x25=Monarch, 0x1B=DL, 0x1C=C5, 0x1F=C6, 0x2B=Postcard, 0xFF=Custom) |
| 0x09   | 1    | input tray: 0x00 auto, 0x01 bypass, 0x02 tray1, 0x03 tray2, 0x04 tray3, 0x05 tray4 |
| 0x0A   | 1    | paper type: 0x01 plain, 0x02 recycled, 0x0C thick, 0x0F thin, 0x0E envelope, 0x07 labels, … |
| 0x0B   | 1    | reserved (zero) |
| 0x0C   | 2    | BE16 dither width in bits; at 1 bpp this is the pixel width rounded up to a multiple of 128 |
| 0x0E   | 2    | BE16 page height in lines (cupsHeight) |
| 0x10   | 16   | reserved (zero) |
| 0x20   | 1    | channel count: 0x01 mono, 0x04 CMYK |
| 0x21   | 1    | face marker: 0x01 simplex; with zero-based page index, duplex 0x05 on index 0,2,… and 0x0D on index 1,3,… |
| 0x22   | 2    | BE16 side index: simplex = zero-based page index; duplex indices are pair-swapped `0,1,2,3 -> 1,0,3,2` |
| 0x24   | 16   | reserved (zero) |
| 0x34   | 2    | reserved (zero) |
| 0x36   | 2    | BE16 band count for this page (ditherBandCount) |
| 0x38   | 4    | BE32 physical paper width in micrometres (CUPS `PageSize[0]` points converted by ÷25.4×1000/72) |
| 0x3C   | 4    | BE32 physical paper height in micrometres |

## GDIB — Band Header (32 bytes, before each band's JBIG payload)

| Offset | Size | Field |
|--------|------|-------|
| 0x00   | 4    | "GDIB" |
| 0x04   | 4    | BE32 flags: bit 0 = first band of plane, bit 1 = last band of plane |
| 0x08   | 4    | BE32 K plane JBIG payload size |
| 0x0C   | 4    | BE32 Y plane JBIG payload size (0 if mono) |
| 0x10   | 4    | BE32 M plane JBIG payload size (0 if mono) |
| 0x14   | 4    | BE32 C plane JBIG payload size (0 if mono) |
| 0x18   | 2    | BE16 band width in pixels |
| 0x1A   | 2    | BE16 band height in lines |
| 0x1C   | 2    | reserved (zero) |
| 0x1E   | 1    | end-of-page marker (1 on last band of a finished page) |
| 0x1F   | 1    | reserved (zero) |

## JBIG payload encoding (per plane, per band)

Produced by jbigkit's encoder with these BIH parameters (`_jbigInitialize`):

* DL = 0, D = 0 (no differential layers)
* P = 1 (single plane)
* XD = band width in bits, YD = band height in lines
* L0 = 256 (stripe height)
* MX = 0, MY = 0
* Order = 0x03 (SMID + ILEAVE)
* Options = 0x40 (`JBG_LRLTWO`). The macOS `djz_Compress` path passes
  mode `1` to its JBIG encoder, selecting this value rather than 0x48.

This matches `pbmtojbg -s 256 -p 64 -o 3 -q -m 0` produced from a strict PBM
(P4) raster. Before compression, the macOS filter rounds its 1-bit dither
width up to a multiple of 128 bits. This alignment is independent from the
32-byte padding applied to the encoded BID below.

Each encoded plane starts with the 20-byte JBIG BIH. The BID portion after
that BIH is then zero-padded so its length is a multiple of 32 bytes:

```
padded_plane_size = 20 + ceil((encoded_size - 20) / 32) * 32
```

The corresponding size in the `GDIB` header includes this padding. The macOS
`djz_Compress` implementation performs this operation for every plane; an
unpadded stream is not wire-compatible even if a local JBIG decoder accepts
the encoded data.

## Duplex caveat

The macOS filter buffers the first side of a pair and emits the second page
before the first. For portrait long-edge binding it also rotates page indices
1,3,… by 180 degrees. The Linux filter now reproduces both behaviours. A blank
partner for an odd final page is not yet synthesized, so odd-page duplex jobs
remain experimental.

## Halftoning

Windows driver uses 1/2/4-bit dither matrices (gfegs{c,m,y,k}{1,2,4}.bin).
For our first Linux port we generate **1-bit** halftones using a simple
Floyd-Steinberg or ordered dither (see `rastertoddst.py`).
