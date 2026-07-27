# Implementation and interoperability notes

The things that aren't in either specification but decide whether your implementation
works against real software.

## Contents

- [What real clients actually support](#what-real-clients-actually-support)
- [Ordering rules you cannot violate](#ordering-rules-you-cannot-violate)
- [Common bugs and their symptoms](#common-bugs-and-their-symptoms)
- [Testing](#testing)
- [Performance](#performance)
- [Writing a server for constrained hardware](#writing-a-server-for-constrained-hardware)
- [Reference implementations](#reference-implementations)

## What real clients actually support

If you implement only what's here, essentially everything connects:

| Feature | Support |
|---|---|
| Raw, CopyRect | universal, mandatory |
| Hextile | universal |
| Tight | near-universal (TigerVNC, TightVNC, TurboVNC, RealVNC, Remmina, noVNC, most mobile clients) |
| ZRLE | near-universal |
| zlib, RRE, CoRRE, zlibhex | widely decoded, never preferred |
| TRLE | specified but rarely implemented — do not rely on it |
| Cursor (−239) | universal |
| DesktopSize (−223) | universal |
| ExtendedDesktopSize (−308) | TigerVNC, noVNC, Remmina, RealVNC; not everywhere |
| LastRect (−224) | very wide |
| Fence, ContinuousUpdates | TigerVNC and derivatives; not universal |
| VNC Auth | universal |
| VeNCrypt | TigerVNC, Remmina, Vinagre, noVNC (with TLS), libvncclient |
| RSA-AES | TigerVNC 1.12+, RealVNC |

Practical minimum for a **server**: 3.8 handshake, `None` and VNC Auth, Raw + CopyRect +
one of Hextile/Tight/ZRLE, Cursor, DesktopSize, LastRect.

Practical minimum for a **client**: Raw, CopyRect, Hextile, Tight, ZRLE, Cursor,
both DesktopSize variants.

## Ordering rules you cannot violate

1. **zlib streams are per-connection.** ZRLE, zlib, zlibhex and Tight carry state across
   rectangles. Encode and decode strictly in order; never parallelise across rectangles
   sharing a stream; a decoder that discards a rectangle must still decompress it.
2. **`DesktopSize` must be the last rectangle** in its update.
3. **`ExtendedDesktopSize` must be sent once** immediately after the first
   `FramebufferUpdateRequest` if supported — that is how the client discovers support.
4. **`SetColourMapEntries` only after the client's first update request**, and only in
   colour-mapped formats.
5. **No unsolicited `FramebufferUpdate`** unless continuous updates are enabled.
6. **A non-incremental request must not be answered with CopyRect.**
7. **CopyRect sources should not overlap** pixels written earlier in the same update.

## Common bugs and their symptoms

| Symptom | Cause |
|---|---|
| Stream desyncs four bytes into `ServerInit` | Sent or expected `SecurityResult` after `None` on 3.3/3.7, where it is skipped |
| Client hangs after auth failure | 3.3/3.7 send no reason string; only 3.8 does |
| Auth always fails against real servers | DES key bits not reversed, or password not truncated to 8 chars |
| Colours wrong, looks like endianness | CPIXEL/TPIXEL condition misapplied, or pixel format cached from `ServerInit` and not updated after `SetPixelFormat` |
| Corruption appearing some time after a mode switch | zlib stream desynchronised earlier; the visible failure lags the cause |
| Corruption only with one encoding | Tile-boundary handling at non-multiple-of-16/64 edges |
| Hextile tiles wrong colour after a raw tile | Background/foreground carried over from a Raw tile, which is forbidden |
| Client shows stale cursor position | Cursor pseudo-encoding hotspot taken from payload rather than the rectangle's x,y |
| Resize works but client shows garbage | Framebuffer contents must be assumed lost after a size change |
| "Out of bounds" decode errors on resize | Update built against dimensions that changed mid-encode — capture width/height once per update, not per rectangle |
| Everything works until a second client connects | Shared-flag handling, or per-connection state (zlib streams, pixel format) stored globally |

That last pair is worth dwelling on. **Per-connection state must be per-connection**:
zlib streams, negotiated pixel format, requested encodings, cursor state and continuous-
update regions all belong to the client, not the server. Sharing any of them produces
failures that only appear with concurrent clients.

## Testing

- **`vncsnapshot`** or a scripted client — capture a single frame non-interactively and
  diff it. Removes the human from the loop.
- **TigerVNC's viewer** is the strictest widely-available client; it validates bounds
  and disconnects on protocol violations rather than rendering garbage. If your server
  satisfies TigerVNC it will satisfy most things.
- **noVNC** exercises a different decoder written in JavaScript, and catches assumptions
  the C implementations happen to share.
- **Wireshark has an RFB dissector** — invaluable for handshake and message-framing
  problems, though it won't decode compressed payloads.
- **Force one encoding at a time.** Most clients let you restrict the encoding list; a
  bug that appears only with Hextile is a different bug from one that appears with Tight.
- **Test non-multiple-of-16 and non-multiple-of-64 dimensions.** Tile-edge handling is
  where tiled encodings break, and 800×600 hides bugs that 803×601 exposes.
- **Test a resize with a client connected**, not just at startup.

## Performance

- **The round trip per frame is the latency floor.** `ContinuousUpdates` plus `Fence` is
  the standard fix; without fences a fast server just fills buffers.
- **Coalesce dirty regions before encoding**, not after. Merging overlapping rectangles
  is far cheaper than encoding them twice.
- **Encoding choice dominates bandwidth; region tracking dominates CPU.** A precise dirty
  region with Hextile usually beats a sloppy one with Tight.
- **CopyRect is nearly free** — detecting scrolls and window moves pays for itself
  immediately.
- **JPEG for photographic regions, lossless for text.** Tight's per-rectangle method
  selection exists for exactly this; classifying regions before choosing is where the
  real wins are.
- Tight's four zlib streams keep dissimilar data out of each other's dictionaries. Use
  them as intended — one for each data class — rather than always using stream 0.

## Writing a server for constrained hardware

RFB is unusually friendly to small systems, but some choices matter more than others:

- **Hextile is the sweet spot** with no compression library: decent ratios, tiny
  constant memory, no dictionary state.
- **Avoid zlib if RAM is tight.** A deflate stream needs a few hundred KB of window and
  state per connection, per stream — Tight's four streams multiply that.
- **`LastRect` frees you from counting rectangles up front**, so you can stream as you
  discover changes instead of buffering an update.
- **Serve the client's requested pixel format by conversion at encode time** rather than
  keeping multiple framebuffers, unless the conversion cost exceeds the memory saving.
- **Tile-hash dirty detection** (hash each tile, compare against last frame) is a good
  fit when you have no notification of what changed — cheap, bounded, and no MMU tricks
  needed.
- Keep the encoder off the interrupt/rendering path. Queue dirty rectangles into a
  single-producer/single-consumer ring and encode in a normal-priority task; a producer
  that blocks on the network stalls the whole display.

## Reference implementations

| Project | Language | Notable for |
|---|---|---|
| [TigerVNC](https://github.com/TigerVNC/tigervnc) | C++ | The de facto modern reference. RSA-AES, VeNCrypt, fences, congestion control. |
| [libvncserver / libvncclient](https://github.com/LibVNC/libvncserver) | C | Easiest to embed; widest encoding coverage including Ultra and ZYWRLE. |
| [noVNC](https://github.com/novnc/noVNC) | JavaScript | Browser client; independent decoder implementation. |
| [TurboVNC](https://github.com/TurboVNC/turbovnc) | C | JPEG-focused; origin of the fine-grained quality and subsampling pseudo-encodings. |
| [QEMU](https://gitlab.com/qemu-project/qemu) | C | The QEMU extensions themselves; server side. |
| [rfbproto](https://github.com/rfbproto/rfbproto) | reStructuredText | The community specification, bundled here. |

When the specification is ambiguous, **libvncserver shows what is common and TigerVNC
shows what is correct** — where they differ, TigerVNC is usually the stricter and more
standards-faithful reading, and is also what most users will point at your
implementation.
