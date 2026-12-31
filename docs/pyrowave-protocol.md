# PyroWave over the GameStream/Sunshine protocol

This fork streams [PyroWave](https://github.com/Themaister/pyrowave), Hans-Kristian
Arntzen's intra-only GPU wavelet codec, over the normal Sunshine video stream.
Every frame decodes independently. Optional fast LZ4 compression packs detail
records into independent groups; it preserves coefficients and partial-frame
recovery without references to earlier frames or acknowledgements. PyroWave needs substantial
bandwidth and is intended for wired LANs; processing and delivery costs depend on
the device, format, and scene.

The same document lives in both repositories (`moonlight-qt/docs/pyrowave-protocol.md`
and `vibeshine/docs/pyrowave-protocol.md`). Change both together.

## Codec library and bitstream version

Both ends vendor upstream PyroWave at the same commit through
`pyrowave/vendor-pyrowave.ps1` (moonlight-qt) and `third-party/pyrowave`
(vibeshine); see `VENDOR.txt`. The current library implements the frozen upstream v1 bitstream. Hosts and clients retain the original wire identifier so previously deployed peers can negotiate the same format.

| Name | Value |
|---|---|
| `PYROWAVE_BITSTREAM_ID` | `186f0393` (GameStream compatibility identifier for this bitstream) |

Local patches retain the native bitstream layout. The deterministic-padding encoder patch
initializes unused sign bits and word-alignment bytes so identical coefficients
produce identical records; decoded coefficient values remain unchanged.

## Negotiation

The capability and format constants match the Aurora (moonlight-qt fork) and
Solarflare (Sunshine fork) PyroWave implementation, so those clients and hosts can
negotiate with ours. Other PyroWave forks share the capability bits but use
different frame framing; see "Compatibility".

### `/serverinfo`

The host ORs these bits into `ServerCodecModeSupport` when PyroWave encoding works
on the capture adapter:

A PyroWave-capable host can advertise `PyroWaveCompressionVersion=1`. Moonlight's
compression setting and session opt-in were removed on 2026-10-01; production
sessions use ordinary PyroWave and discard saved compression/Hybrid preferences.
The compression contract below remains implemented in shared protocol code and
framing tests, but production sessions do not request it.

For a paired HTTPS `/serverinfo` request, a capable host also returns
`PyroWaveHostLinkMbps` (zero if its outbound route is not a known physical wired
link) and `PyroWaveBandwidthProbeBytes=33554432`. The link number is the host's
local transmit speed, not measured end-to-end throughput. Linux and Windows
resolve the route to the requesting client; Linux ignores virtual, wireless,
half-duplex and inactive interfaces.

The legacy 32 MiB HTTPS download probe remains available for old clients.
New calibration uses authenticated UDP probes to measure loss and stability;
see [FEC-inclusive recommendations](#fec-inclusive-recommendations-and-udp-calibration).

| Bit | Value | Meaning |
|---|---|---|
| `SCM_PYROWAVE` | `0x00800000` | 8-bit 4:2:0 |
| `SCM_PYROWAVE_444` | `0x01000000` | 8-bit 4:4:4 |
| `SCM_PYROWAVE_HDR10` | `0x02000000` | 10-bit 4:2:0 (HDR10 when the display is HDR) |
| `SCM_PYROWAVE_HDR10_444` | `0x04000000` | 10-bit 4:4:4 |

`SCM_MASK_10BIT` gains the two HDR10 bits and `SCM_MASK_YUV444` the two 4:4:4 bits.

Client-local format constants (moonlight-common-c `Limelight.h`, never on the wire):

| Constant | Value |
|---|---|
| `VIDEO_FORMAT_PYROWAVE` | `0x010000` |
| `VIDEO_FORMAT_PYROWAVE_444` | `0x020000` |
| `VIDEO_FORMAT_PYROWAVE_HDR10` | `0x040000` |
| `VIDEO_FORMAT_PYROWAVE_HDR10_444` | `0x080000` |
| `VIDEO_FORMAT_MASK_PYROWAVE` | `0x0F0000` |
| `VIDEO_FORMAT_MASK_10BIT` | `0xCAA00` (adds `0x40000 \| 0x80000`) |
| `VIDEO_FORMAT_MASK_YUV444` | `0xACC04` (adds `0x20000 \| 0x80000`) |

Extending the two masks makes the existing SDP and `/launch` code emit
`chromaSamplingType=1`, `dynamicRangeMode=1` and `hdrMode=1` for the matching
PyroWave profiles without further changes.

### RTSP DESCRIBE (host to client)

```
a=rtpmap:99 PYROWAVE/90000
a=x-ss-pyrowave.bitstream:186f0393
```

The `rtpmap` line is a capability marker only; no RTP payload type 99 is sent.
Aurora clients require it. Our client selects PyroWave only when the user chose the
PyroWave codec and `ServerCodecModeSupport` has `SCM_PYROWAVE`; it does not require
the marker, because the dimizago/azafrob-protocol hosts omit it and their framing is
detected per frame (see below). It picks the best mutual profile: HDR10 4:4:4,
HDR10, 4:4:4, then 8-bit 4:2:0. PyroWave is never chosen automatically, since it
needs a wired link with hundreds of Mbps to spare.

### RTSP ANNOUNCE (client to host)

| Attribute | Value |
|---|---|
| `x-nv-vqos[0].bitStreamFormat` | `3` (PyroWave; 0/1/2 are H.264/HEVC/AV1) |
| `x-ss-video[0].chromaSamplingType` | `1` for 4:4:4, else `0` (stock attribute) |
| `x-nv-video[0].dynamicRangeMode` | `1` for 10-bit, else `0` (stock attribute) |
| `x-ss-video[0].pyrowaveAdaptiveFec` | `0` (Aurora attribute; its presence selects record framing) |
| `x-ss-video[0].pyrowaveAdaptiveBitrate` | `0` (Aurora attribute) |
| `x-ss-video[0].pyrowaveFeatures` | bitmask, below |
| `x-ss-video[0].pyrowaveCompression` | `1` only when compression version 1 is enabled and advertised |

`pyrowaveFeatures` bits:

| Bit | Name | Meaning |
|---|---|---|
| `0x1` | `PYROWAVE_FEATURE_RECORD_FRAMING` | Client parses record framing with padding records. |
| `0x8` | `PYROWAVE_FEATURE_COMPRESSION` | Client expands independent LZ4 detail groups. |

`0x2` was once reserved for partial-frame decoding. No bit is needed: ordinary
record-framed frames use the partial-recovery layout when the negotiated packet size supports
record alignment (see "Record framing"), and hosts ignore `0x2`.

The host rejects `bitStreamFormat=3` with `400 BAD REQUEST` when PyroWave is
unavailable, like HEVC/AV1. Compression requests require the exact version `1`,
record framing, and feature `0x8`; unsupported combinations are rejected. A
compression client sends features `0x9`. The old Hybrid feature `0x4` and
`pyrowaveHybrid` attribute are retired; explicit nonzero Hybrid requests are
rejected instead of reinterpreting their incompatible wire format.

Colour: the stock `x-nv-video[0].encoderCscMode` selects range and SDR matrix
exactly as for the other codecs. 10-bit streams on an HDR display use BT.2020 PQ
unless 10-bit SDR is preferred or SDR is forced; those streams use the SDR matrix.
The host keeps sending the usual HDR mode and metadata control messages.

## Frames

PyroWave frames ride the stock Sunshine video path unchanged: RTP, the
`NV_VIDEO_PACKET` header and FEC block layout (up to four blocks), optional
AES-GCM, and the 8-byte short frame header in front of the first payload. The frame
header `frameType` is always `2` (IDR). moonlight-common-c trims the last payload
to `lastPayloadLen` as it does for AV1. The host ignores IDR and
reference-invalidation requests for all PyroWave sessions, including compression.

Every PyroWave frame is independent, so a lost packet costs at most
that frame, and with record framing usually only the detail it carried (see
"Partial frames"). The coarsest wavelet level is required for decoding. With aligned record framing and
`pyrowave_critical_fec_percentage > 0`, its leading shards receive parity at that
percentage, with at least two parity shards. Protection is skipped if the critical
data and parity cannot fit in one Reed-Solomon block of 255 shards. Length-prefixed
frames and ordinary record frames without shard alignment have no critical prefix and
receive no parity. `fec_percentage` does not apply to PyroWave. Finer detail
normally has no parity, but the host can protect it alongside the critical data
when sustained low frame rates make loss-induced flicker more visible.

For record framing with `pyrowave_critical_fec_percentage > 0`, the encoded image
budget is capped at the encoder bitrate divided by the negotiated frame rate.
At session setup, the host derives the encoder bitrate from the client's requested
bandwidth budget after allowing for audio, packet overhead and control traffic.
A frame-rate drop leaves bandwidth available for protection instead of making
each encoded image larger. For example, an encoder bitrate of 800 Mbps at 120 FPS
allows about 0.83 MB of encoded data per frame; that ceiling remains about 0.83 MB
at 60 or 30 FPS. Faster-than-negotiated submissions still receive a smaller
elapsed-time budget.

The adaptive policy requires at least 250 ms of frames below negotiated FPS with at
least 75% unchanged encoded record bytes. It compares records by block ID,
ignoring sequence numbers, padding and packing order. This is a conservative
proxy for picture activity, not a pixel motion measurement: changes in encoder
quantization count as changes too. A 1% timing tolerance ignores small cadence
noise. The requested detail parity percentage is
`min(50, 100 * (negotiated FPS / observed FPS - 1))`. Thus a 120 FPS session
requests about 9% at 110 FPS, 20% at 100 FPS, 33% at 90 FPS and 50% at 80 FPS or
below. This cap is independent of the critical block's configured parity rate;
the critical rate remains unchanged. Motion or a return to negotiated cadence disables extra
protection immediately; cadence smoothing and the entry delay avoid reacting to
isolated hitches.

Extra parity uses only unused bytes from the current bitrate allowance, after
accounting for data, baseline parity, network headers and encryption. The
allowance uses the smaller of the current and smoothed frame intervals, capped
at 50 ms, without accumulating idle credit. A frame that already fills its
allowance gets no extra parity. This limits overhead against the configured
bitrate; it does not estimate available downstream network capacity.
Unused bandwidth beyond useful parity is left idle; the sender does not try to
fill the configured bitrate after a cadence drop.

The 50% cap corresponds to an ideal one-third missing-packet tolerance within a
fully protected block, not a guarantee at one-third average network loss. The
planner may select less parity or protect only part of the detail to satisfy
the wire budget and the four-block limit.

The planner prefers protecting all finer detail, reducing its parity percentage
if necessary. Frames too large for that receive partial coverage: first by
extending the critical block, then adding protected detail blocks where space
allows. Every protected block stays within the Reed-Solomon limit of 255 data
plus parity packets, and the frame still fits four blocks. The announced
critical packet count continues to describe only the required coarse data.
No new client protocol is needed. Setting `pyrowave_critical_fec_percentage=0`
also disables adaptive detail FEC; length-prefixed clients keep their existing
behavior. The debug statistic `PyroWave: detail packets protected` reports actual
coverage after budget and block limits, rather than just the requested rate.

The last two bytes of the 8-byte short frame header carry the little-endian
critical-packet count, zero when unknown. In record framing,
`NV_VIDEO_PACKET.extraFlags` bit `0x80` marks payloads beginning with a record;
the first packet always does. Unknown clients ignore these extensions.

The frame is split into at most four blocks. The host caps a frame at 3000
packets when critical FEC is on and 4000 when it is off. The codec budget and
record padding honor this limit and the negotiated packet size. PyroWave
refreshes the routed link speed every two seconds for pacing; if it is unavailable,
pacing follows packet demand and stream bitrate. `pyrowave_send_rate_mbps`
is ignored. Other codecs retain their existing pacing and FEC settings.

When sending falls behind, a newly encoded PyroWave frame replaces that
session's pending frame in the send queue. The frame already being sent
completes, and other sessions keep their queue positions.

### Record framing (host default for PyroWave-aware clients)

Used when the client sent
`x-ss-video[0].pyrowaveAdaptiveFec` or `pyrowaveFeatures & 0x1`. The frame payload
is a concatenation of 32-bit
little-endian records:

1. A PyroWave `BitstreamSequenceHeader` (8 bytes, `extended = 1`, `code = 0`),
   first in the frame, with the negotiated width, height and chroma resolution and
   `total_blocks` equal to the number of block records in the frame.
2. PyroWave block records (`BitstreamHeader` + payload, `payload_words` words
   including the header, `sequence` equal to the sequence header's), in any order.
   PyroWave places blocks by `block_index`.
3. Padding records, anywhere between other records:
   `0xFFFFFFFF`, a word count `N`, then `N` zero words (`8 + 4N` bytes). Decoded as a
   sequence header this would be an impossible 16384-pixel width with code 3, so it
   cannot be confused with real data.

Layout: the RTP layer splits the frame into payloads of `packetSize - 16` bytes
(1376 for the usual 1392-byte packets); the first payload also carries the 8-byte
frame header, so its frame data ends 8 bytes early. Alignment requires this payload
size to be a multiple of four and at least 24 bytes. Otherwise (for example, with
1390-byte packets), the host copies the encoder's records without reordering or
padding and reports no critical prefix. The layout below applies when alignment
is available. After the sequence header our host sends two groups:

1. PyroWave's coarsest wavelet level: block indices below
   `12 * ceil(W / 32) * ceil(H / 32)`, where `W` and `H` are the frame's width and
   height rounded up to 32 pixels (at least 128), divided by 32. PyroWave indexes
   these first. They end in the last critical packet.
2. All other records.

Within each group, oversized records (too large to share a payload with a padding
record: more than a payload less 8 bytes) come first, in encoder order, and span
payloads; a minimal padding record goes before one that would otherwise end 4 bytes
before a payload boundary. The group's other records follow, packed first-fit: when
the next record does not fit the rest of a payload, a later record of the group
that does fills it, and padding fills it only when none fits (well under 1% of the
frame in practice, against 16-21% if records kept strict encoder order). None of
them crosses a payload boundary, and no 4-byte remainder (too small for a padding
record) is left, so every payload after the second group's oversized records starts
with a record.

Receivers must not rely on this layout to parse a complete frame: they parse
records sequentially and accept straddling records and padding anywhere. Only
partial-frame recovery depends on it.

Receivers must reject a block record whose `payload_words` is smaller than 2 (the
header itself), a record that runs past the end of the frame, a sequence header
whose size or chroma resolution differs from the negotiated stream, a second
sequence header, a block record before the sequence header or with another
`sequence`, and `block_index` values outside the frame. A rejected frame is
dropped; the next frame is independent.

This is the Aurora/Solarflare framing, minus their conditional-replenishment
extensions (sequence code 1 "keep previous" frames and header-only zero blocks),
which upstream PyroWave does not decode and our host never sends.

### Length-prefixed framing (compatibility)

Used for clients that request PyroWave without either attribute above (the
azafrob/andygrundman/dimizago Moonlight PyroWave clients, including Moonlight
PyroWave for Xbox):

```
[u32 LE packet_count] { [u32 LE size] [size bytes: PyroWave packet] } * packet_count
```

Each PyroWave packet is the output of `pyrowave_encoder_packetize` with a 1024-byte
boundary; packet 0 starts with the sequence header.

Our client detects the framing per frame: a record-framed frame starts with a
sequence header, whose first word has bit 31 (`extended`) set, while a packet count
never does.

### Independent compression version 1

After native encoding and ordinary record framing, the host preserves the sequence
header and the entire coarse-data prefix byte for byte. Detail records are grouped
into at most 64 KiB and compressed with fast LZ4 (acceleration 1). A 4 KiB sample
skips full compression when savings look unlikely. There is no XOR against old
frames, omitted unchanged detail, retained reference cache, frame ID or ACK.

Every compressed group starts on an RTP shard boundary and carries four
little-endian u32 words, followed by compressed bytes padded to four bytes:

| Offset | Field |
|---|---|
| 0 | magic `0xFFFFFFFE` (distinct from padding `0xFFFFFFFF`) |
| 4 | compressed payload byte count |
| 8 | native group byte count, nonzero, word-aligned, at most 65,536 |
| 12 | CRC32C of the exact native group bytes |

Expanded groups contain only complete ordinary native detail records, with the
current frame's sequence value. Sequence headers, padding, coarse records, nested
compression and records outside the negotiated geometry are rejected. CRC32C uses
the Castagnoli polynomial, with runtime SSE4.2 acceleration and a portable
slicing-by-eight fallback. LZ4 decoding validates exact output size before GPU use.

Groups that do not save their header/alignment overhead use native records. If
repacking erases the total gain, the original frame is sent verbatim. Output never
exceeds the original framed bytes; image quality and bitrate budget are unchanged.
The encoder still initializes unused sign/alignment bits to avoid needless entropy.
If compression cannot transform a native frame, the host sends that frame normally.
This also handles native framing's unpadded fallback at the transport ceiling,
where no protected coarse prefix is available for grouping.

Unrepaired loss skips only affected detail records/groups. When a group header is
lost, the receiver resumes at the next received shard marked as a record start.
No damaged group reaches the GPU. The intact coarse prefix still permits a partial
image; the next intact intra frame restores every coefficient immediately. A group
may span several packets, so one lost shard can remove up to 64 KiB of detail.
Critical FEC remains unchanged. Optional detail-FEC observation runs on native
records before compression, and parity is assigned to the resulting wire shards.

The shared implementation and wire contract are in
`pyrowave/compression/` in Moonlight and `src/pyrowave_compression/` in Vibeshine;
the shared C++ files and vendored LZ4 must match. This adds no future-frame
lookahead or pacing delay. Compression/decompression still consume CPU time;
savings and live-link delivery time depend on content and device.

## Decoding

The decoder is cleared before every frame (`pyrowave_decoder_clear`), all records
are pushed, and the frame is decoded when `pyrowave_decoder_decode_is_ready`
reports it complete. Clearing per frame keeps PyroWave's 3-bit sequence counter from
discarding frames after four or more consecutive network drops.

### Partial frames

Our client decodes a record-framed frame that lost packets, including independently
compressed detail groups.
moonlight-common-c
first repairs what parity can (critical packets and any protected detail). It does not drop a PyroWave
frame whose FEC block cannot complete: once the next block or frame starts
arriving, each missing data packet is replaced by zeros and delivered as a
`BUFFER_TYPE_LOST` buffer. Once its final data packet has arrived, a final block
without parity can also complete after 1 ms of packet silence, without waiting
for the next frame. The final packet is identified by its sequence position in
the announced data-packet count; an EOF flag on an earlier packet is insufficient. When the client
reports that the frame's VRR slot is nearer than that
(`LiSetVideoReassemblyDeadlineCallback()`), the silence shrinks to the slot, but
never below 250 us after the last unique packet. This requires a
record-start flag, the short frame header's nonzero critical packet count, and
all packets in that critical prefix to be present. Unique arrivals renew the
deadline, including reordered packets; duplicates do not. The receiver drains
queued socket data before expiring the deadline. If the final data packet is
absent, the tail may still be in flight, so the allowance must exceed a host
pacing gap (1 ms groups, timer overshoot measured to ~1.1 ms): 3 ms of silence,
or the frame's VRR slot but never sooner than 1.2 ms after the last unique
packet. Loss costs detail, not timing; before this, a lost tail (typically a
receiver dropping a whole 12-16 packet USB transfer) waited for the next frame
and arrived 5+ ms late. The 800 us and 2.5 ms gap regressions still keep their
tails. Interior detail arriving after expiry is discarded,
trading a bounded reorder allowance for prompt partial-frame delivery. Parity-bearing
blocks and unknown or incomplete critical prefixes retain boundary-based
recovery. The frame is still dropped when its first packet
(sequence header) or a whole FEC block is missing, which parity on the critical
block makes rare. Packets flagged `0x80` arrive as `BUFFER_TYPE_RECORD_START`
buffers, and the critical packet count as `DECODE_UNIT.pyrowaveCriticalPackets`.

The parser skips every record that lost a byte. A record whose header arrived but
whose payload did not has a known end, so parsing continues after it. When a
header itself was lost, parsing resumes at the next received payload flagged as
starting with a record. From a host that does not flag payloads, it resumes at the
next received payload only once a finer record of ordinary size (one that fits a
payload with 8 bytes to spare) was seen inside a single payload, which the layout
above makes a record boundary; before that the rest of the frame is given up.

The coarsest level is intact when none of the announced critical packets was lost
(without an announcement: when no loss came before the first finer record). The
frame is then decoded however many finer records were lost
(`pyrowave_decoder_decode_is_ready_with_sideband` with no pristine-band or
received-ratio requirement); missing finer blocks decode as zero coefficients, which blurs their
area for that frame. Losing the packets right after the critical ones blurs the
most, since they hold the next-coarsest level. PyroWave's own pristine-band check
is not used because it cannot tell a lost block from an all-zero block that was
never sent.

Length-prefixed frames with any loss lose the frame, and frames from hosts that do
not follow the layout lose everything after the first lost record header.

Output planes are three single-channel UNORM images (R8 for 8-bit streams, R16 for
10-bit): full-resolution Y, and Cb/Cr at half resolution in each direction for
4:2:0. Sample values are normalized code values `code / (2^N - 1)` with `N` = 8 or
10, in the negotiated range and matrix. 4:2:0 chroma is sited at the center of each
2x2 luma quad.

## Rate control

Moonlight sends the total wire budget in `x-ml-video.configuredBitrateKbps`.
Vibeshine reserves negotiated audio, audio parity and control at RTSP setup.
The record-framed encoder then reserves packet overhead and baseline critical parity. The initial per-frame byte budget uses the negotiated frame rate. With record
framing and FEC enabled, subsequent image budgets use the smaller of that interval
and the elapsed time between encoding attempts, including repeated images.
Slower submissions therefore keep the same encoded image ceiling and make room
for adaptive detail FEC. Disabling FEC or using length-prefixed compatibility
framing retains elapsed-time image budgets. Dynamic bitrate changes update the
ceiling using the new bitrate and the original negotiated FPS. The negotiated
transport capacity also bounds the budget. Budgets are rounded
down to codec words; a budget too small for the codec headers skips that attempt.
Length-prefixed compatibility streams retain their legacy overhead accounting.

When no new capture arrives, the host re-encodes the last image. By default the
wait is one negotiated frame interval, so a static screen can recover promptly
from a lost frame. An explicit `minimum_fps_target` can reduce the repeat cadence
and is capped at the negotiated frame rate. Capture mutex waits are also bounded
by the negotiated frame interval. Packetizer storage follows the codec's reported
bitstream buffer size plus its sequence header.

The author's 35 dB PSNR-HVS-M-H curve estimates the **encoded image bitrate**
at a viewing distance of twice the screen height. Moonlight also applies his
approximate 1.2× HDR10 allowance. The image target scales with FPS.
[Themaister's bitrate evaluation](https://github.com/Themaister/pyrowave/blob/master/eval-results/objective-bitrate-evaluation.md)

Moonlight's bitrate setting is the **total wire budget**. The automatic default
rounds the image target up to the 5 Mbps calibration step, budgets critical
parity and transport overhead, then rounds up to the next supported wire rate.
These examples use 1392-byte LAN packets, 20% critical FEC, at least two parity
shards, and the conservative audio/control reserve. The calculation allows for
both clear and encrypted packet layouts and the capture timestamp.

| Format | Model image rate | Moonlight default |
|---|---:|---:|
| 1080p60 4:2:0 SDR | 220 Mbps | 285 Mbps |
| 1440p60 4:2:0 SDR | 289 Mbps | 360 Mbps |
| 4K60 4:2:0 SDR | 291 Mbps | 365 Mbps |
| 4K116 4:4:4 HDR10 | 728 Mbps | 880 Mbps |
| 4K120 4:4:4 HDR10 | 753 Mbps | 910 Mbps |

At launch, automatic bitrate uses the host's advertised critical FEC and the
estimated packet size for the route. Calibration also checks the capacity of
the connection and decoder. Manual and calibrated rates already include overhead.

## Compatibility

| Peer | Result |
|---|---|
| Aurora client, our host | Negotiates PyroWave, record framing. Aurora's decoder is an older WiVRn-derived PyroWave; frames decode only if its bitstream matches `186f0393`. |
| Our client, Solarflare host | Negotiates PyroWave. Solarflare's full frames decode; its "keep previous" frames (code 1) are rejected and dropped. A frame that lost packets keeps only the records before its first lost record header unless Solarflare lays frames out as ours does. |
| Xbox / azafrob-protocol client, our host | Negotiates PyroWave, length-prefixed framing. Bitstream compatibility depends on their PyroWave commit. |
| Our client, dimizago Vibepollo host | Negotiates PyroWave from the SCM bits; length-prefixed framing is detected per frame. |
| Stock Moonlight | Never sees PyroWave; negotiates H.264/HEVC/AV1 as before. |

## FEC-inclusive recommendations and UDP calibration

Paired server info advertises `PyroWaveWireBudgetVersion=1`,
`PyroWaveCriticalFecPercentage`, `PyroWaveMinParityShards=2`, and
`PyroWaveUdpProbeVersion=1`. The bitrate applied by calibration is a total
wire allowance. `pyrowavebandwidth.h` (Moonlight) and `pyrowave_bandwidth.h`
(Vibeshine) share the conversion between it and the image allowance: reserve
one maximum feasible critical FEC block, packet rounding, IPv6, encryption,
Ethernet overhead, and 3572 kbps for up to eight high-quality audio channels,
audio parity and control. Adaptive detail parity spends unused cadence budget
inside this allowance; it is not another blanket 50% charge. Quality labels
use the remaining image allowance against the author's 35 dB recommendation.

The paired client requests `/pyrowave-udp-probe?kbps=...&port=...&packetsize=...&token=...`
over pinned HTTPS. Parameters are 5000–3000000 kbps, a nonprivileged UDP port,
a 256–1392 byte packet size, and a fresh 32-character lowercase hex token.
The destination IP is always the authenticated HTTPS peer's IP; this is a
LAN probe. Windows clients additionally require `PyroWaveUdpHandshakeVersion=1`;
Linux and macOS use this capability when available and retain the legacy probe
with older hosts. Handshake clients request `handshake=1`. The host binds its UDP sender, sends an ungraded
32-byte token warmup, and flushes an `X-PyroWave-Udp-Port` header over paired
HTTPS before completing the response body. The client sends the same token
from its receiving socket to that announced port, retrying every 100 ms until
measured data arrives. The host allows at most 1500 ms for a matching token
from the authenticated HTTPS peer's IP, using the observed UDP source port as
the return destination. Its token warmups retry every 100 ms during that wait.
The measured two-second transfer starts only after this exchange; warmups are
excluded from all delivery scores. This opens outbound UDP state on both peers
without requiring unsolicited inbound allowances. The client accepts measured
packets only from the announced host IP and port. Missing support is reported
as a host update requirement, and failed handshakes produce no recommendation.
The successful HTTPS response uses connection-close framing so its final XML
can follow the completed measurement. Handshake failures after the initial
headers return XML with `status_code=500` and the failure message. Hosts retain
the legacy transfer when `handshake` is absent or zero for older clients.
The host refuses probes during stream activity and serializes them with stream
operations on the existing blocking worker. Each probe lasts two seconds and
paces whole packets in 1 ms groups. Its UDP payload is `packetsize + 48` bytes:
ASCII token at bytes 0–31, big-endian sequence at bytes 32–35, then filler.
Each packet is charged `packetsize + 134` wire bytes, matching the conservative
IPv6/encrypted streaming budget. HTTPS returns XML `expected`, `sent`, and
`elapsedMs`; reliable counts include lost final packets. Duplicates, foreign
packets, and previous probes cannot inflate delivery. Sequence IDs tolerate
reordering; a 100 ms drain still charges tail delay against the send schedule.

Calibration uses two screens. Step one contains the host selector, four target
cards and bandwidth test/stop controls. Controller left/right selects a target;
opening the card starts no test. Next remains disabled until a successful fresh
network test finishes for the selected host and target. Next starts decoder and
rendering stress testing on step two, using that same in-session confirmed wire
budget. Format choices become available when stress testing finishes. Closing
calibration invalidates the budget; a cancelled test requires fresh bandwidth
measurement. Changing host or target blocks results for another combination.

Calibration offers four targets: Minimum is half the developer's recommended
image bitrate rounded down to 5 Mbps (at least 5 Mbps), Recommended is the full
image recommendation, Moderate aims for 60% of the slower known link speed (never below
Recommended, lowered to the stable budget when the path cannot carry it),
and Maximum uses the full stable budget. Applied rates include FEC and overhead;
Moderate's 60% includes those costs.

The UDP search starts at the ceiling bounded by known routed endpoint link
speeds and the 3 Gbps UI limit. For Minimum and Recommended, the ceiling also
stops at the largest quality target in the matrix, allowing applied rounding
and the 5% confirmation margin. Failed ceilings are bisected to 5 Mbps. A pass requires at least 98% of planned packets sent
(unsent packets count as lost), under 2% aggregate loss and under 5% in any
100 ms window, finite timing measurements, delay growth at most 2 ms, and sender duration within
2% of the requested duration. These are calibration policy thresholds, not FEC
recovery guarantees. The highest passing rate is reduced by 5% where possible
and measured twice afresh. Failed confirmation reduces the rate by 20% and
retests; persistent loss, blocked UDP, malformed responses, or an unsupported
host do not produce a rate. Cancellation abandons the current result.
The separate strict diagnostic grade retains the 4 ms p99 transit-variation
threshold. It does not gate the usable budget or produce a calibration warning;
result colors reflect whether the selected image-quality target is met.

Each GPU format tests its chosen image target directly within that confirmed
wire budget. A passing ceiling stops the search; no lower successful probes are
needed first. After a failure, the author guide can establish a lower bracket
for bandwidth targets. The existing lower-quality floor probe and 10% GPU-cost
saving check govern recovery below the guide. At most six bitrate bisections
refine the device boundary. Every passing candidate uses the same full timed
measurement as before (at least 300 frames or three seconds of frames, p99),
with the same warmup and system-stall retry. UDP duration, loss/delay thresholds,
5 Mbps search precision and two fresh confirmations are unchanged.
Results show the applied total Mbps, visible reduced/low quality, and image Mbps
in the details. Format measurements use the selected packet size and respect
the sender's frame capacity. Rates round up to 5 Mbps only when they still fit
the confirmed budget.

Moonlight announces `x-ss-video[0].pyrowaveLinkMbps` when the routed client wired
link speed is known. Host packet pacing uses the smaller known host/client link
speed, preventing a faster host from sending oversized groups into a slower
receiver. The host limits the total budget at physical link capacity; it no
longer silently applies a second 20% reduction to an already tested allowance.

Frame pacing. The capacity probe spreads each millisecond's share evenly, but
the stream sends every frame back-to-back in 1 ms groups. A receiver can pass
the capacity probe yet drop frame tails: a USB 2.5GbE dock (RTL8156B behind a
hub) lost whole 12-16 packet USB transfers whenever a frame arrived above
~2.2 Gbps, although both links reported 2.5 Gbps. Hosts advertising
`PyroWaveUdpProbeBurstVersion=1` accept `&fps=N&pacekbps=P` on the UDP probe
(10-500 FPS, `kbps <= P <= 9999999`): the same packets leave as `N` frames per
second, each sent on the stream pacer's schedule of `P` kbps worth of
back-to-back packets per 1 ms group. Only loss and the host's sending
duration grade these probes (`PyroWaveLink::paceQualified`). Qualification
requires under 2% overall packet loss and under 5% in every 100 ms window,
no frame losing **more than 10%** of its packets, and fewer than 2% of frames
with holes in the final 1 ms send group. Exactly 10% per-frame loss is allowed;
a single frame above it fails, regardless of the aggregate loss. Small
interior losses remain acceptable within the aggregate limits; the share of
frames with any hole is recorded for diagnosis rather than used as a gate.
The receiver reconstructs frame boundaries as
`floor(expected * frame / frames)`, with `frames = fps * 2000 / 1000`, and
matches the host's group size using the probe payload and actual IPv4/IPv6
wire overhead. Counts include unsent packets, entirely missing frames and
missing final tails; a surviving final packet does not hide holes in the
tail group. Arrival ordering and duplicates cannot change frame membership.
After the capacity search, calibration sends the selected video settings'
bitrate for the chosen target (capped by the measured budget) as frames at the
test frame rate and searches from the smaller known link speed down to 125%
of the budget (`PyroWaveLink::searchPace`). The link is tried first and
confirmed twice; otherwise a bisected qualifying edge is reduced 5% and
confirmed twice, stepping down 10% on failure. If this path finds no passing
speed, all remaining 50 Mbps steps are tested before concluding that no
speed qualifies. Loss can be nonmonotonic; a failed floor is insufficient.
If none qualifies, usable measurements are ranked by fewer violated limits,
fewer tail-damaged frames, fewer frames over 10%, worst frame loss, aggregate
loss and worst-window loss, then faster pace on ties. The worst observation
at each speed includes failed confirmations. The selected fallback is
measured twice afresh, and the status and summary warn explicitly if it
still fails. Invalid or incomplete probes cannot become a fallback; exceptions
invalidate the recommendation. Packet-speed failure does not automatically
reduce the bitrate budget. Both fresh confirmations must satisfy all limits
before a pace is described as confirmed. All format recommendations are
capped by the actual frame-tested budget, even if aggregate capacity is higher.
Applying a calibrated format
stores the pace, and Moonlight announces it at launch as
`x-ss-video[0].pyrowavePaceMbps`. The host paces PyroWave there, capped at its
link and never below the frame's demand; uncalibrated sessions use 80% of the
smaller link. Hosts without support ignore the attribute, but calibration
requires burst-v1 support and a known endpoint link speed before issuing a
recommendation; it cannot silently substitute an untested default pace.
The PyroWave Packet speed (Mbps) control beside video bitrate edits this same
saved value independently of calibration. Zero/Automatic uses the host's
default; manual changes apply on the next stream, and applying a calibration
result replaces the value. The host's link cap and minimum rate required by
the frame still apply to manual requests.

This tests fresh UDP delivery and synthetic GPU work separately. It does not
prove sustained gameplay smoothness, host encoding speed, or physical scanout. The older 32 MiB HTTPS download endpoint remains available
for older clients; new calibration does not use its loss-hidden throughput as
proof of stability.
