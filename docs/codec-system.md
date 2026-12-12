# The codec system: design and expected results

Status: design agreed 2026-12-06 (v3). This file lives with the code and is updated at every step. The table in §6 holds
the expected result next to the measured one.

## Summary: the best codec by content (read this first)

Marks: ✅ measured (2026-12-06) · 🔎 from vendor documentation or inferred · ❓ not measured yet.

**Two words first.**
- **Chroma** (how much colour detail): **4:2:0** keeps colour at a quarter of the resolution. Fine for video, since
  cameras and films are 4:2:0 at the source, but coloured text and thin coloured lines smear. **4:4:4** keeps full colour
  on every pixel: sharp text, UI and CAD.
- **Bit depth** (steps per colour): **8-bit** = 256 steps, which is what a normal desktop is (sRGB, 8 bits per channel).
  **10-bit** = 1024 steps: it pays only for HDR, colour grading or wide smooth gradients (banding). On an 8-bit desktop
  it shows nothing more and costs decode time and hardware reach.

| Content | Best choice (codec · chroma · depth) | Why | Bit-depth tip (10 or 8) | Where it is weak |
|---|---|---|---|---|
| **Video, motion** (films, web video, games in the session) | **AV1 · 4:2:0 · 8-bit** | Video is 4:2:0 at the source, so 4:4:4 adds nothing. AV1 compresses best of the codecs GPUs decode 🔎. Hardware decode on RTX 5070 Laptop ✅ (2.37 ms/frame at 1080p), Apple M5 ✅, Intel Xe+ / AMD RDNA2+ 🔎 | **8-bit.** 10-bit only when the source itself is 10-bit or HDR: it decodes in hardware on the RTX (3.19 ms ✅) and the M5 ✅, but costs about 35 % more decode time on the RTX and adds nothing for an 8-bit source | No AV1 decoder (older GPUs): use **HEVC 4:2:0 8-bit** |
| **Text, UI, professional work** (code, office, CAD, coloured text) | **HEVC · 4:4:4 · 8-bit** | The **only 4:4:4 form that GPUs decode**: RTX 5070 Laptop ✅ (4.10 ms), Apple M5 ✅, Intel Ice Lake+ 🔎. AV1 4:4:4 is as sharp but **no vendor decodes it in hardware** (the RTX has no AV1 Profile 1 decoder ✅, the M5 refuses it ✅) | **8-bit.** 10-bit 4:4:4 also decodes in hardware on the RTX (4.15 ms ✅) and the M5 ✅: use it only for HDR or colour-critical work (photo, grading) | **AMD: no HEVC 4:4:4 decoder** 🔎 → AV1 4:4:4 8-bit in software (dav1d, 6.9 ms on a laptop CPU ✅) |
| **Bandwidth-sensitive** (thin or far links), strong CPUs at both ends | **AV2 · 4:4:4 · 8-bit** | The smallest stream 🔎 (AV1's successor; bit rate against AV1 not measured yet ❓). **CPU only at both ends**: no GPU decodes or encodes AV2 ✅, and libavm is the slowest encoder we have | **8-bit by default**: AV2 10-bit is built (libavm, software) but its cost is not measured yet ❓; name it with `AV2:i444:10` | A laptop on battery, a weak CPU: use **AV1 4:4:4 8-bit** (dav1d) instead |
| **Microsoft clients** (mstsc, Windows App) | **H.264 · 4:2:0 · 8-bit** | The one codec every Microsoft client takes; kept for interoperability, encoded on the GPU | **8-bit only**: no GPU decodes H.264 10-bit 🔎 | Blurry coloured text (4:2:0) |
| **An older low-power client** (Celeron J3455 1.5 GHz, Intel HD 500) | **Today: HEVC · 4:4:4 · 8-bit in software** for text (13.4 ms at 720p ✅); **AV1 · 4:2:0 · 8-bit** (dav1d 13.3 ms ✅) or HEVC 4:2:0 8-bit (software 13.9 ms ✅) for video | Its GPU decodes only H.264 and HEVC 4:2:0 8/10-bit ✅: **no HEVC 4:4:4, no AV1**. Today its hardware path is **slower** than software, because every picture is copied back from the GPU: HEVC 4:2:0 8-bit 49.3 ms hardware vs 13.9 ms software ✅. Zero-copy display (planned) should make HEVC 4:2:0 8-bit in hardware the winner 🔎 | **8-bit, firmly.** HEVC 10-bit: 104.3 ms in hardware, 12.4 ms in software ✅: 10-bit buys nothing here | 1080p has 2.25× the pixels of 720p: about 30 ms a frame in software 🔎, near its limit. No AV2 (too heavy for this CPU 🔎) |

The server's default order **HEVC → AV1 → AV2** (§3.3) follows from this: HEVC 4:4:4 is the one sharp form that GPUs
decode, AV1 is next, and AV2 is last because no hardware decodes it.

**Hardware decode by GPU, measured 2026-12-06** (1080p for the RTX; 720p for the Intel HD 500). The RTX times are
FFmpeg 8.1.3's decoder with its D3D11VA hardware path, per frame from packet in to the picture in system memory; most of
that time is the copy back to memory (AV1 4:2:0 8-bit: 0.21 ms decode + 2.16 ms copy), so zero-copy display is where the
next gain is. The client's own Windows AV1 path is not yet timed the same way ❓.

| GPU | HEVC 4:2:0 8 / 10 | HEVC 4:4:4 8 / 10 | AV1 4:2:0 8 / 10 | AV1 4:4:4 | AV2 |
|---|---|---|---|---|---|
| **NVIDIA RTX 5070 Laptop** (Windows, D3D11VA) | ✅ 2.25 / ✅ 3.09 ms | ✅ 4.10 / ✅ 4.15 ms | ✅ 2.37 / ✅ 3.19 ms | ❌ none (dav1d 6.9 ms) | ❌ none |
| **AMD Radeon 610M** | ❓ | ❌ 🔎 (AMD has no HEVC 4:4:4) | ✅ / ❓ | ❌ 🔎 | ❌ |
| **Apple M5** (VideoToolbox, hardware required) | 🔎 / ✅ | ✅ / ✅ | ✅ / ✅ | ❌ refused | ❌ 🔎 |
| **Intel HD 500** (VA-API) | ✅ / ✅ (slower than software today) | ❌ (no profile) | ❌ none | ❌ | ❌ |

Not measured yet: AV2 bit rate against AV1, the Radeon 610M's HEVC rows, the M5's HEVC 4:2:0 8-bit, and 1080p on the
Intel HD 500.

## 1. Goal

One design covers encoding and decoding on Windows, Linux and macOS, in the client and in the server. Its complexity
stays constant: adding an OS, a GPU or a codec never adds special cases. It is easy to understand, because the client
prints why it chose each codec backend, and easy to adjust, because changing the order means editing a list.

## 2. Four ideas

- **Form:** a codec × bit depth × chroma.
- **Backend:** one implementation behind one API (D3D11VA, Media Foundation, VA-API, VideoToolbox, dav1d, ...).
- **Round:** hardware first, then software.
- **Order:** a list that says which backend is tried first.

## 3. Three lists: the only places to adjust

### 3.1 FORMS: the support set, fixed at build time

| # | Codec | Chroma | Depth |
|---|---|---|---|
| 1 | H.264 | 4:2:0 (AVC420) | 8 |
| 2 | H.264 | AVC444 (two 4:2:0 streams) | 8 |
| 3 | HEVC | 4:2:0 | 8 |
| 4 | HEVC | 4:2:0 | 10 |
| 5 | HEVC | 4:4:4 | 8 |
| 6 | HEVC | 4:4:4 | 10 |
| 7 | AV1 | 4:2:0 | 8 |
| 8 | AV1 | 4:2:0 | 10 |
| 9 | AV1 | 4:4:4 | 8 |
| 10 | AV1 | 4:4:4 | 10 |
| 11 | AV2 | 4:2:0 | 8 |
| 12 | AV2 | 4:2:0 | 10 |
| 13 | AV2 | 4:4:4 | 8 |
| 14 | AV2 | 4:4:4 | 10 |

### 3.2 BACKEND_ORDER: per OS, per direction, per round

| OS | Round 1: hardware (every GPU, strongest first) | Round 2: software |
|---|---|---|
| Windows, decode | D3D11VA → D3D12VA → Media Foundation (hardware) | dav1d (AV1), libavcodec (H.264, HEVC), libavm (AV2) → Media Foundation (software) |
| Windows, encode | D3D12 → Media Foundation (hardware) | OpenH264 / libavcodec (H.264), Kvazaar (HEVC), SVT-AV1 / libaom (AV1), libavm (AV2) → Media Foundation (software) |
| Linux, decode | VA-API → (Vulkan Video, later) → NVIDIA Video Codec SDK (NVDEC) | the same libraries |
| Linux, encode | VA-API → (Vulkan Video, later) → NVIDIA Video Codec SDK (NVENC) | the same libraries |
| macOS, decode and encode | VideoToolbox | the same libraries |

Vendor SDKs: only NVIDIA's, and only last in the Linux hardware round. On Linux, VA-API on NVIDIA GPUs decodes only,
and Vulkan Video encode is young and missing on older systems. Intel and AMD GPUs reach VA-API first. Windows and macOS
use no vendor SDK; on macOS, VideoToolbox is the vendor's own path.

In the code the lists are strings in `libfreerdp/codec/codec_system.c`, one per OS, direction and round, so a change
is one edit there. A run can replace them without a rebuild, through `freerdp_codec_order_override()` or the
`FREERDP_CODEC_ORDER` environment variable, for example
`FREERDP_CODEC_ORDER="decode-hardware=NVDEC;decode-software=libaom,dav1d;server=AV1,HEVC,AV2"`. Each key replaces
its whole list; a name that is not a backend of that round, or not a codec, leaves every list as it was and says
why.

### 3.3 SERVER_CODEC_ORDER

HEVC → AV1 → AV2. The AV2 family comes last.

## 4. One loop: the same for encode, decode and `/codec-list`

    for round in (hardware, software):
        for adapter in adapters(round):            # every GPU, strongest first; software: the CPU
            for backend in BACKEND_ORDER[os][direction][round]:
                if backend.built and backend.probe(form, adapter) == yes:
                    return backend                 # /codec-list prints every step: yes / no + reason
    refuse(form, reasons)                          # never a lower form

Each backend has one small interface: `forms()` (what its API can express), `probe(form, adapter)` → yes / no +
reason, and `open(form, adapter)`. Adding a backend means one file plus one list entry. Per-GPU or per-OS special cases
are not allowed outside a backend's own file.

**One label style everywhere** a backend is named: the client's and the server's `/codec-list`, the statistics
overlay, the statistics JSON and the control door:

    <backend> (hardware, <GPU name>)      e.g.  D3D11VA (hardware, NVIDIA GeForce RTX 5070 Laptop GPU)
    <backend> (software)                  e.g.  dav1d (software)

In JSON the same fact is a field: `"kind": "hardware" | "software"`, plus `"device"` for hardware. In a list, a backend
that cannot do the form keeps its label and adds the reason: `D3D12VA (hardware, ...): no, <reason>`.

**The statistics overlay's lists** ("This client can", "This server can") show each form's whole answer in one row,
the hardware round then the software round, from the same probe as `/codec-list` (each end probes once per process, in
the background; the server sends both rounds in its statistics channel, `ASTATS_PDU_ABILITIES`):

    HEVC 4:2:0 8-bit: VA-API (hardware, Intel(R) UHD Graphics 770) · Kvazaar (software)
    AV2 4:2:0 8-bit: hardware: no — no hardware encoder for AV2 on this system · libavm (software)

A round without a backend says why (each backend's reason, or that the system has none for the codec). Which backend
decodes the stream of now is the overlay's Live part.

The BACKEND_ORDER and SERVER_CODEC_ORDER lists can be overridden at run time (a server setting, a client option),
without a rebuild.

## 5. Negotiation: which form a session uses

- The client offers every form it can decode. With no codec option, that is all 14, since the software round covers
  them all. There is no on/off switch for any codec family.
- A codec or form named by the user (`/gfx:...`) is followed: it is sent, or the session is refused with the reason.
  It is never silently lowered.
- A `/gfx:` list is exactly the codecs it names, in its order: a codec left out is off, AV1 and AV2 too, so a client
  sends only the codecs ticked and never `<CODEC>:off`. An old caller's `AV1:off` in such a list changes nothing; a list of
  `:off` alone names no codec and keeps its old meaning (the default order less that codec).
- Otherwise the server picks by SERVER_CODEC_ORDER among the forms both sides can do. The depth is 8-bit unless asked.
- If the chosen backend fails mid-stream, the next backend in the loop continues from the next key picture.

### 5.1 Asking for a depth: the client's `/gfx` and the server's `/codec`, side by side

Two options, in two styles, because they say two different things: the client asks for **one form for its own
session**; the server sets **a rule for every client**, next to its other encoder settings (`qp`, `bitrate`).

| | Client: `/gfx:<CODEC>:<chroma>:<depth>` | Server: `/codec:<codec>:bit-depth:<depth>` |
|---|---|---|
| Example | `/gfx:AV2:i444:10` | `/codec:av2:bit-depth:10` |
| What it is | A request: this codec, this chroma, this depth | A rule, in the encoder's `<codec>:<key>:<value>` list |
| Whom it affects | This one session | Every client that connects |
| Left out | The best this client decodes (HEVC); 8-bit unless the server is set for 10 (AV1, AV2) | AV1, AV2: 8-bit unless a client names 10. HEVC: 10-bit to every client that decodes it |
| `8` | Asks for 8-bit | 8-bit for every client |
| `10` | Asks for 10-bit | 10-bit to every client that decodes it |
| When they disagree | The client's named form wins: sent, or the session is refused with the reason (never lowered). The server set to 8 refuses a client that names 10 | |
| If it cannot be met | The session ends and says why (with `/gfx-codec-strict`, also on a picture of another form) | The server does not start (no 10-bit encoder for `bit-depth:10`) |

The same holds for `HEVC`, `AV1` and `AV2`. The chroma is asked for only by the client (`i420`, `i444`); the server
sends 4:4:4 to a client that offers it, when its encoder makes it.

## 6. Expected results (✅ measured, 🔎 expected from documentation, \* needs the conformance work in §7)

Example machines: a Windows laptop with an NVIDIA RTX 5070 Laptop GPU and an AMD Radeon 610M; a Linux PC with an NVIDIA
GPU; a Mac with Apple silicon. Each cell names the backend expected to win. Software backends are in *italics*.

| # | Form | Windows NVIDIA encode | Windows NVIDIA decode | Linux NVIDIA encode | Linux NVIDIA decode | macOS encode | macOS decode |
|---|---|---|---|---|---|---|---|
| 1 | H.264 4:2:0 | MF hw ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | VideoToolbox 🔎 | VideoToolbox 🔎 |
| 2 | H.264 AVC444 | MF hw ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | VideoToolbox 🔎 | VideoToolbox 🔎 |
| 3 | HEVC 4:2:0 8 | D3D12 ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | VideoToolbox 🔎 | VideoToolbox 🔎 |
| 4 | HEVC 4:2:0 10 | D3D12 / MF hw ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | VideoToolbox 🔎 | VideoToolbox 🔎 |
| 5 | HEVC 4:4:4 8 | MF hw \* | D3D11VA ✅ | NVENC 🔎 | NVDEC 🔎 | *Kvazaar* 🔎 | *libavcodec* 🔎 |
| 6 | HEVC 4:4:4 10 | MF hw \* | D3D11VA ✅ | NVENC 🔎 | NVDEC 🔎 | *Kvazaar* 🔎 | *libavcodec* 🔎 |
| 7 | AV1 4:2:0 8 | D3D12 🔎, else MF hw ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | *SVT-AV1 / libaom* 🔎 | VideoToolbox on M3 or later, else *dav1d* 🔎 |
| 8 | AV1 4:2:0 10 | D3D12 🔎, else MF hw ✅ | D3D11VA ✅ | NVENC 🔎 | VA-API or NVDEC 🔎 | *SVT-AV1 / libaom* 🔎 | VideoToolbox on M3 or later, else *dav1d* 🔎 |
| 9 | AV1 4:4:4 8 | *SVT-AV1 / libaom* | *dav1d* ✅ | *SVT-AV1 / libaom* | *dav1d* | *SVT-AV1 / libaom* | *dav1d* |
| 10 | AV1 4:4:4 10 | *SVT-AV1 / libaom* | *dav1d* ✅ | *SVT-AV1 / libaom* | *dav1d* | *SVT-AV1 / libaom* | *dav1d* |
| 11 | AV2 4:2:0 8 | *libavm* | *libavm* ✅ | *libavm* | *libavm* | *libavm* | *libavm* |
| 12 | AV2 4:2:0 10 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 |
| 13 | AV2 4:4:4 8 | *libavm* | *libavm* ✅ | *libavm* | *libavm* | *libavm* | *libavm* |
| 14 | AV2 4:4:4 10 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 | *libavm* 🔎 |

No current GPU encodes or decodes rows 9-14 in hardware, so they are software everywhere by design.

Measured (2026-12-06, the Windows laptop above): driver decode profiles (dxdiag), hardware Media Foundation transforms
(MFTEnumEx), the vendors' support tables and the client's `/codec-list` all agree on the decode column.

Code audit (2026-12-06, reading only, no run): no row changes from 🔎 to ✅. Rows 12 and 14 (AV2 10-bit) had no
code yet on either side; they have since (libavm both ways, a 10-bit round trip in the tests; see §8), still 🔎
until a session is measured. Rows 4-6 and 8 on Windows encode (MF hardware) are \* : the encoder asks for NV12 only and
refuses 10-bit. On Linux, decode tries NVDEC before VA-API (the design wants VA-API first, NVIDIA last).

## 7. Conformance: what the code must meet, and how it is checked

1. **Every backend implements every form its API can express.** Gap found: the Windows MF HEVC encoder offers no
   4:4:4, although the NVIDIA MFT accepts AYUV/Y410 (rows 5-6).
2. **Probes walk every adapter.** Gap found: the Windows HEVC encoder tries only DXGI's first adapter.
3. **One code path both picks the backend and prints `/codec-list`** for all 14 forms × both rounds. Gaps found: the
   server's list omits H.264, and omits D3D12 AV1, which the encoder tries first (the list prints only the MF path).
4. **Every backend of §3.2 is in the build for its OS**, and a CI check fails any build that misses one. The Windows
   build already checks D3D12 HEVC and AV1 this way; extend the check to every backend.
5. **A test loop compares `/codec-list` and the live decoder/encoder with §6** on real machines. A row where the
   hardware can but we say no, without a reason, is a bug.

### 7.1 Code audit, 2026-12-06 (reading only)

Measured against the rules above, before any change:

- **Rule 3, one path.** Decoding already has one order table, one probe per backend and one choice, which also prints
  the client's `/codec-list`. Encoding has no order table: H.264 and HEVC follow the order the encoders are
  registered in, and AV1 follows fixed code. The client's list skips H.264 and AV2 when the build has no AV1, never
  lists AV2 10-bit, and prints nothing for a backend the build lacks. The server's list names devices, not forms:
  no software round, no H.264, no D3D12 AV1, no VideoToolbox, every line labelled 4:2:0. With no hardware encoder it
  prints one line and exits with an error, although the software round can serve every form.
- **Rule 2, every adapter.** AV1 decoding (D3D11VA, VA-API) and VA-API H.264/HEVC decoding (with a build option)
  walk every GPU; since 2026-12-06 so do D3D11VA and D3D12VA H.264/HEVC decoding, D3D12 HEVC encoding and Media
  Foundation H.264/HEVC encoding, the high-performance GPU first (one enumerator, `dxgi_adapters.c`). Media
  Foundation H.264/HEVC decoding, NVDEC and the AV1 encoders still use one device.
- **Rule 1, every form the API can express.** Media Foundation HEVC encoding takes NV12, and AYUV for 4:4:4 8-bit
  since 2026-12-06 where the GPU's encoder accepts it (no Y410 or P010 yet: no 10-bit);
  Media Foundation AV1 encoding refuses 10-bit; D3D12 AV1 encoding refuses 10-bit; VA-API encoding is 4:2:0 8-bit;
  VA-API AV1 decoding is 8-bit 4:2:0.
- **Never a lower form.** The server sends 8-bit HEVC when 10-bit was asked, 4:4:4 falls to 4:2:0, and a missing AV2
  encoder moves the session to another codec, each without refusing. 8-bit HEVC streams are decoded with a decoder
  opened for 10 bits, which skips GPUs that decode 8-bit HEVC only.
- **Order.** The server's own codec order is AV2 → AV1 → HEVC (the client's order is followed by default, which hides
  it). The client has an AV2 on/off switch, on by default. On Windows, Media Foundation's software H.264 encoder is
  tried before OpenH264.
- **Rule 4, the build.** No build has NVENC, Vulkan Video or SVT-AV1; no check fails a build that misses a backend
  (the Windows host checks D3D12 HEVC and AV1 only).
- **Labels.** The statistics' hardware field is a number (0 unknown, 1 no, 2 yes) that reads as "true" when it means
  "no"; AV2 is counted under AV1.

## 8. Change log

| Date | Change |
|---|---|
| 2026-12-06 | v1: the design (§2-§5); expected results (§6); four Windows conformance gaps (§7) |
| 2026-12-06 | v3: one hardware/software label style in every list, overlay, JSON and the control door (§4) |
| 2026-12-06 | v2: D3D12 AV1 encode IS built on Windows; the gap is that `/codec-list` hides it (§7.3); whether it opens at run time is still to be proven (§6 rows 7-8) |
| 2026-12-06 | Code audit (§7.1): the gaps against rules 1-4, the order and the labels, before any change; §6 note on rows 4-6, 8, 12, 14 |
| 2026-12-06 | Never a lower form, server side: a form the client named (HEVC 10-bit, HEVC 4:4:4, AV1 10-bit) is sent or the session is refused with the reason; a depth the client left open may still fall to 8-bit, with an INFO line. The client shows the reason in its strict dialog (exit code 162) and does not reconnect |
| 2026-12-06 | The lists in code (§3.2): FORMS, BACKEND_ORDER and SERVER_CODEC_ORDER in `codec_system.c`, overridable at run time; decoding reads its order from them; Linux decoding now tries VA-API before NVIDIA's NVDEC. The client's `/codec-list` lists all 14 forms in every build, each backend in the one label, a missing backend as "not in this build", AV2 10-bit as "not implemented yet" |
| 2026-12-06 | The server's encoders follow the lists too: H.264 and HEVC encoders are tried as list 2 orders them (hardware round, then software); on Windows Microsoft's software H.264 encoder now comes after OpenH264 and libavcodec. The server's `/codec-list` lists all 14 forms with every encoder of the order and its answer, the software round included, and exits 0 (it exited 47). The AV1 encoders' per-form answers and the server's codec order come next |
| 2026-12-06 | AV1's GPU encoders (D3D12, Media Foundation, VA-API) answer per form in the server's `/codec-list` (4:2:0 8-bit only, the quality floor, a device that opens) and are passed by when an override leaves them out of list 2; D3D12 AV1 is no longer hidden. The server's default codec order is list 3, HEVC → AV1 → AV2, then the others (it was AV2 → AV1 → HEVC); it ranks only, and with the default `/gfx-client-order` the client still picks the capability set |
| 2026-12-06 | Summary: the best codec by content, with the chroma and bit-depth tips, and hardware decode by GPU, measured 2026-12-06 |
| 2026-12-06 | Windows, rule 2: D3D11VA and D3D12VA decoding, D3D12 HEVC encoding and Media Foundation H.264/HEVC encoding try every GPU, the high-performance one first, and say which GPU took a form (`/codec-list`, the decoder's name); a GPU that declines is named with its reason. Rule 1: Media Foundation encodes HEVC 4:4:4 8-bit (AYUV in, Main 4:4:4 out) where the GPU's encoder takes AYUV. Not yet measured on hardware |
| 2026-12-06 | §5.1: the client's `/gfx:<CODEC>:<chroma>:<depth>` and the server's `/codec:<codec>:bit-depth:<depth>` side by side (one form for one session, a rule for every client); the help of both points to it |
| 2026-12-06 | AV2 10-bit (rows 12 and 14), as AV1 10-bit: libavm encodes and decodes 4:2:0 and 4:4:4 at 10 bits (BT.709 full range); the client offers it in AV2's capability set and names it with `AV2:<chroma>:10`; the server sends it to a client that named it, or to every client that decodes it with `/codec:av2:bit-depth:10`, 8-bit by default, and refuses a named depth it cannot send; dav2d stays 8-bit (its 10-bit output is untested) |
| 2026-12-06 | The summary's RTX decode times are FFmpeg's D3D11VA path, most of it the copy back to memory; the client's own AV1 path is not yet timed (as the product plan's public summary v5) |
| 2026-12-06 | The statistics overlay's codec lists (§4): every form of both lists shows the hardware round (its backend and GPU, or "no" and why) and the software round, the answer of each end's `/codec-list`. The server sends two `ASTATS_PDU_ABILITIES` entries per form, one per round, each with a detail (the GPU, or why); an older client shows each entry as its own row, and may garble a reason that contains " (". The client's list was the decoders its flags allow, with a backend only for the stream decoded now; the server's showed one backend per form and nothing for a form without one |
| 2026-12-06 | VA-API on a host without a GPU: every VA-API row of every form, encoders (AV1, HEVC, H.264) and decoders, says "no GPU render node (/dev/dri/renderD*)" before any form limit; "4:2:0 8-bit only" there implied a GPU. A row whose VA-API encoder is not built for the codec names it ("no VA-API encoder for H.264 in this build"). `FREERDP_DRI_DIR` moves that check to another directory (an empty one is a host without a GPU; the test's fixture) |
| 2026-12-12 | §5: a `/gfx:` list is exactly the codecs it names (true since release-20261120.2), now written down; the help says it, and a test pins it with the strings rdp-kit-client and FreeRDP Web send, with and without `:off` (Boss Cong: "never pass something as off") |
