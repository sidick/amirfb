# Encodings

Every true encoding — the formats that actually carry pixel data — and how each one
compresses. Pseudo-encodings are in `pseudo-encodings.md`; numbers in `registries.md`.

Every rectangle in a `FramebufferUpdate` is prefixed by a 12-byte header (x, y, width,
height as `U16`, then encoding as `S32`), and the payload format below follows.

## Contents

- [Choosing an encoding](#choosing-an-encoding)
- [The three pixel types](#the-three-pixel-types-pixel-cpixel-tpixel)
- [Raw (0)](#raw-0)
- [CopyRect (1)](#copyrect-1)
- [RRE (2) and CoRRE (4)](#rre-2-and-corre-4)
- [Hextile (5)](#hextile-5)
- [TRLE (15)](#trle-15)
- [ZRLE (16)](#zrle-16)
- [ZYWRLE (17)](#zywrle-17)
- [zlib (6) and zlibhex (8)](#zlib-6-and-zlibhex-8)
- [Tight (7)](#tight-7)
- [Tight PNG (-260)](#tight-png--260)
- [JPEG (21)](#jpeg-21)
- [Open H.264 (50)](#open-h264-50)
- [Ultra (9) and Ultra2 (10)](#ultra-9-and-ultra2-10)
- [zlib stream discipline](#zlib-stream-discipline)

## Choosing an encoding

| Situation | Use |
|---|---|
| Must always work | Raw — mandatory for every client, always a legal fallback |
| Window moved or scrolled | CopyRect — a few bytes for any size |
| No compression library available | Hextile |
| General desktop, zlib available | Tight (best ratio, widest support) or ZRLE |
| Photographic or video content | Tight with JPEG, or Open H.264 |
| Very low CPU on the server | Hextile, or Raw with CopyRect |
| Legacy interop only | RRE, CoRRE, zlib, zlibhex |

Real-world support: every client handles Raw, CopyRect and Hextile. Tight and ZRLE are
near-universal. TRLE is specified but rarely implemented. Ultra, ZYWRLE and H.264 are
niche.

## The three pixel types: PIXEL, CPIXEL, TPIXEL

Getting these wrong produces colour corruption that looks like an endianness bug.

- **`PIXEL`** — `bitsPerPixel / 8` bytes, in the negotiated pixel format.
- **`CPIXEL`** (TRLE, ZRLE) — normally the same as `PIXEL`, but **3 bytes** when
  true-colour is set, bits-per-pixel is 32, depth is 24 *or less*, and all the red, green
  and blue bits fit within either the least-significant or the most-significant 3 bytes.
  In that case only those 3 bytes are sent.
- **`TPIXEL`** (Tight) — normally the same as `PIXEL`, but **3 bytes** when true-colour
  is set, bits-per-pixel is 32, depth is *exactly* 24, and each of red, green and blue is
  *exactly* 8 bits wide. In that case the 3 bytes are **always red, green, blue in that
  order**, regardless of the negotiated shifts and endianness.

Note the differences: CPIXEL's condition is depth ≤ 24 and preserves the format's own
byte arrangement; TPIXEL's condition is depth exactly 24 with 8-bit channels and forces
RGB order. They are not interchangeable.

## Raw (0)

`width × height` pixel values, left-to-right then top-to-bottom.

| Bytes | Type |
|---|---|
| width×height×bytesPerPixel | `PIXEL` array |

Every client **must** support Raw, and a server may send it at any time regardless of
what was requested. It is the universal fallback and the right first thing to implement.

## CopyRect (1)

| Bytes | Type | Field |
|---|---|---|
| 2 | `U16` | src-x-position |
| 2 | `U16` | src-y-position |

Copy from elsewhere in the client's existing framebuffer. Enormously efficient for window
drags and scrolling.

Two rules: a `FramebufferUpdateRequest` with `incremental` = 0 must **not** be answered
with CopyRect, and for maximum compatibility the source region should not overlap pixels
written by earlier rectangles in the same update.

## RRE (2) and CoRRE (4)

*Rise-and-run-length encoding* — a background colour plus a list of coloured
subrectangles.

| Bytes | Type | Field |
|---|---|---|
| 4 | `U32` | number-of-subrectangles |
| bytesPerPixel | `PIXEL` | background-pixel-value |

then per subrectangle: `PIXEL` value, then `U16` x, y, width, height.

**CoRRE** is the same idea with the rectangle pre-split into tiles of at most 255×255, so
subrectangle coordinates fit in `U8` instead of `U16`.

Both are obsolescent. They render trivially on simple graphics engines, which is why they
survive in embedded implementations, but compress poorly on anything complex.

## Hextile (5)

RRE applied to 16×16 tiles, left-to-right and top-to-bottom. Edge tiles are smaller when
the rectangle isn't a multiple of 16.

Each tile starts with a subencoding mask byte:

| Bit | Value | Meaning |
|---|---|---|
| 0 | 1 | Raw — `width × height` pixels follow; all other bits irrelevant |
| 1 | 2 | BackgroundSpecified — a `PIXEL` follows |
| 2 | 4 | ForegroundSpecified — a `PIXEL` follows |
| 3 | 8 | AnySubrects — a `U8` count follows |
| 4 | 16 | SubrectsColored — each subrect is preceded by its own `PIXEL` |

Subrectangles pack position and size into two bytes: the high nibble of the first is X and
the low nibble Y; the high nibble of the second is width−1 and the low nibble height−1.

The carry-over rules cause most Hextile bugs:

- Background and foreground carry over from the previous tile when not specified.
- **Neither carries over from a Raw tile.** Foreground also does not carry over from a
  tile with `SubrectsColored` set.
- The first non-Raw tile in a rectangle **must** set `BackgroundSpecified`.
- `ForegroundSpecified` and `SubrectsColored` are mutually exclusive.
- Foreground *may* carry over from a tile with `AnySubrects` clear, provided that tile
  itself had a valid carried-over foreground.

No compression library needed, which is why it remains the best choice for constrained
implementations.

## TRLE (15)

**Specified only in RFC 6143** — `rfbproto.rst` has no TRLE section, just a passing
mention in a registry table. The full format is given here; the normative text is at
`source/rfc6143.txt` section 7.7.5, line 1463.

Tiling, palettisation and run-length encoding, with no zlib. 16×16 tiles in
left-to-right, top-to-bottom order; edge tiles smaller. Uses `CPIXEL`.

Each tile begins with a subencoding byte. The top bit indicates RLE; the bottom 7 bits
give the palette size.

| Subencoding | Meaning |
|---|---|
| 0 | Raw — `width × height` `CPIXEL`s |
| 1 | Solid tile — one `CPIXEL` |
| 2–16 | Packed palette — palette of that many `CPIXEL`s, then packed indices |
| 17–126 | Unused (a packed palette this large never beats palette RLE) |
| 127 | Packed palette, palette reused from the previous tile |
| 128 | Plain RLE |
| 129 | Palette RLE, palette reused from the previous tile |
| 130–255 | Palette RLE with a palette of (subencoding − 128) entries |

**Packed palette bit widths:** 1 bit for palette size 2; 2 bits for 3–4; 4 bits for 5–16.
Bit fields pack into bytes most-significant-first (leftmost pixel first), and **each row
is padded to a whole number of bytes**. Packed data size is `div(width+7,8)×height` for
size 2, `div(width+3,4)×height` for 3–4, and `div(width+1,2)×height` for 5–16.

**Run lengths** use a continuation encoding: the length is one more than the sum of all
its bytes, and any byte other than 255 terminates it. So 1 is `[0]`, 255 is `[254]`, 256
is `[255,0]`, 257 is `[255,1]`, 511 is `[255,255,0]`.

**Plain RLE (128)**: repeated runs of `CPIXEL` value then length, continuing across row
boundaries until the tile is filled.

**Palette RLE (129, 130–255)**: after the palette, a run of length 1 is a bare palette
index byte; a longer run is the palette index **with the top bit set**, followed by the
length in the encoding above.

## ZRLE (16)

TRLE's tile scheme wrapped in zlib, with **64×64 tiles** instead of 16×16.

| Bytes | Type | Field |
|---|---|---|
| 4 | `U32` | length |
| length | `U8` array | zlibData |

Tiles inside the decompressed stream are encoded exactly as TRLE, **except that
subencodings 127 and 129 are forbidden** — palettes cannot be reused between tiles,
because zlib already exploits that redundancy.

A single zlib stream serves the whole connection, so rectangles must be encoded and
decoded strictly in order. The server flushes to a byte boundary at the end of each
rectangle but not between tiles, so decoders must not assume tile data is byte-aligned.
Large rectangles can be decoded incrementally.

## ZYWRLE (17)

Hitachi's lossy extension of ZRLE (Noriaki Yamazaki, Hitachi Systems & Services, 2006;
BSD-licensed reference implementation in libvncserver's `zywrletemplate.c`).

It applies an integer **Haar wavelet transform** to each tile and quantises the
high-frequency coefficients before handing the result to the ordinary ZRLE tile encoder.
Smooth photographic regions collapse to a few distinct values, which the palette and RLE
stages then compress far better than they could compress the original pixels.

Quantisation level comes from the client's `JPEG Quality Level` pseudo-encoding, so
ZYWRLE reuses that knob rather than defining its own. At the highest quality setting the
transform is skipped and the output is identical to ZRLE, which makes it a safe
drop-in — a decoder that handles ZRLE plus the inverse transform handles both.

Not in the IANA-documented set; the reference implementation is the specification. Rare
in the wild.

## zlib (6) and zlibhex (8)

**zlib** is raw pixel data pushed through a single per-connection zlib stream:

| Bytes | Type | Field |
|---|---|---|
| 4 | `U32` | length |
| length | `U8` array | zlibData |

Simple, and strictly worse than ZRLE or Tight on every realistic desktop. Historical.

**zlibhex** is Hextile with per-tile zlib. Each tile's subencoding mask gains two bits —
`ZlibRaw` and `Zlib` — and when either is set the tile body is a `U16` length followed by
that many compressed bytes, using one of two separate zlib streams. Tiles with neither
bit set follow ordinary Hextile rules.

## Tight (7)

The most effective general-purpose encoding, and the most widely supported after the
core three. Four independent per-connection zlib streams plus optional JPEG, with a
filter stage before compression.

**Rectangle width must not exceed 2048 pixels** — wider rectangles must be split by the
server and encoded separately.

Each rectangle starts with a **compression-control byte**:

- **Bits 0–3** — reset flags for zlib streams 0–3. Each bit independently resets that
  stream before decoding.
- **Bit 7 clear** → *BasicCompression*. Bits 5–4 select which zlib stream (0–3); bit 6,
  if set, means a `filter-id` byte follows.
- **Bit 7 set** → the high nibble selects the method:

| Bits 7–4 | Method |
|---|---|
| 1000 | FillCompression |
| 1001 | JpegCompression |
| 1010 | BasicCompression Without Zlib |
| 1110 | BasicCompression Without Zlib, with `filter-id` |
| other | invalid |

**FillCompression** — a single `TPIXEL`; the whole rectangle is that colour.

**JpegCompression** — a compactly-encoded length then a JFIF stream. Only legal when
bits-per-pixel is 16 or 32 *and* the client advertised a `JPEG Quality Level`
pseudo-encoding.

The **compact length** format appears throughout Tight: 1–3 bytes, 7 bits each,
little-endian in significance, with the high bit meaning "another byte follows".
`0xxxxxxx` covers 0–127; `1xxxxxxx 0yyyyyyy` covers 128–16383; `1xxxxxxx 1yyyyyyy
zzzzzzzz` covers up to 4194303. Decimal 10000 is `90 4E`.

**BasicCompression** filters the pixels, then compresses with the selected zlib stream.
`filter-id` is 0 CopyFilter (none), 1 PaletteFilter, 2 GradientFilter; absent means
CopyFilter.

- **CopyFilter** — raw `TPIXEL` values.
- **PaletteFilter** — a palette of up to 256 `TPIXEL`s, then indices. A 2-colour palette
  packs to 1 bit per pixel with rows padded to byte boundaries; larger palettes use one
  byte per pixel.
- **GradientFilter** — each channel is predicted from the pixel above, to the left, and
  above-left, and the residual is transmitted. Only for true-colour formats. Very
  effective on smooth gradients and photographs.

**BasicCompression Without Zlib** skips compression entirely — only legal when the client
advertised the `Tight Encoding Without Zlib` pseudo-encoding (−317). Useful when the
transport already compresses, or on CPU-starved servers.

If the filtered data is under a threshold (12 bytes in the reference implementation) it is
sent uncompressed even in normal BasicCompression, since zlib framing would cost more
than it saves.

## Tight PNG (-260)

TightVNC's variant replacing the zlib path with PNG. The compression-control byte works
as for Tight, with `JpegCompression` joined by a PNG method; basic zlib compression is
not used. Aimed at web clients that can decode PNG natively.

## JPEG (21)

A standalone JPEG rectangle rather than Tight's embedded form: a compact length followed
by a JFIF stream. Same constraints as Tight's JPEG mode — the client must have advertised
a quality level and the pixel format must be 16 or 32 bpp.

## Open H.264 (50)

Video-codec encoding for high-motion content. Each rectangle carries a `U32` length, a
`U32` flags field and then an H.264 access unit; the flags mark whether the frame is a
reset point. Decoders maintain state per rectangle position, so a stream of updates to
the same region forms a continuous video stream.

Requires an H.264 decoder (libavcodec, or the platform decoder on Windows). Excellent for
video and animation, poor for text — most implementations pair it with another encoding
for static regions.

Encoding 20 and `0x48323634` (VA H.264) are earlier, separately registered H.264
attempts; Open H.264 is the documented one.

## Ultra (9) and Ultra2 (10)

UltraVNC's encodings, using **LZO** rather than zlib — much faster to compress, at a
worse ratio. The reference implementation is libvncserver's `ultra.c` (built on
minilzo). Ultra2 is a later variant.

Not publicly specified beyond the implementation. Worth supporting only for UltraVNC
interoperability; LZO's speed advantage matters less now than it did.

## zlib stream discipline

This causes more mysterious corruption than anything else in RFB.

- **Streams are per-connection, not per-rectangle.** zlib, zlibhex, ZRLE and Tight all
  carry compression state across rectangles.
- **Rectangles must be encoded and decoded strictly in order.** You cannot reorder,
  parallelise across rectangles sharing a stream, or skip a rectangle you don't want.
- **A decoder that discards a rectangle must still decompress it** to keep the stream in
  sync.
- Tight's four streams exist so different data classes don't pollute each other's
  dictionaries; the reset bits let an encoder deliberately drop a stream's history.
- Corruption from a desynchronised stream typically appears *later* than the mistake,
  which is why the cause is so often misattributed. When debugging, first confirm your
  rectangle ordering.
