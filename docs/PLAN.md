# Tweenlane plan

Date: 30 November 2026. Status: phase 0 done; phase 1 in progress (tasks 1.1 to 1.4 done).

How to read the claims: `[F..]` is an external source, listed at the end. **[decision]** is a choice
made by this plan. **[not verified]** could not be confirmed.

## 1. Decision in short

1. **Start with AMD AMF FRC**, in a Direct3D 12 library with its own API. Of the three paths it is
   the one made for ordinary video, with its runtime in the AMD driver and MIT headers.
2. **Challenger: an own generator** in compute shaders. It uses only the FidelityFX 1.1.4 optical
   flow (MIT) and does its own warping, occlusion handling and fallback.
3. **RIFE is the quality reference.** It enters the product only if it fits the time budget and the
   question about its weights is settled.
4. **FSR frame generation stays out of the product.** Its contract asks for depth, motion vectors
   and, in version 4, camera data. It may enter the benchmark only as a labeled reference.
5. **Way out:** if no challenger beats FRC by the rule in section 6.6 at the end of phase 2, the
   project becomes a thin FRC wrapper or stops there.

## 2. Requirements

| Item | Value |
|---|---|
| Deliverable | a library and its test tools; no existing project is changed |
| First target | 3840x2160, 30 to 60 fps (one generated frame per pair) |
| Second target | 3840x2160, 60 to 120 fps (one generated frame per pair) |
| Latency | at most 33 ms, from capture to present; the same ceiling is kept for the second target [decision] |
| Color | SDR first; the API is ready for HDR10 |
| Use | public distribution |
| Input | two pictures and their times; no depth and no motion vectors |
| Input formats, v1 | RGBA8 and NV12, BT.709 [decision] |
| Reference GPU | AMD Radeon RX 9070 XT, Windows 11 |

### Time budget [decision]

The generated frame sits in the middle of the pair, and real frame B is shown 16.7 ms after it:

`latency of B = capture and preparation + generation + 16.7 ms + present`

- 33.0 − 16.7 = **16.3 ms** for everything else.
- 6.3 ms are reserved for the host (capture, upscaling and present).
- **Generation, from feeding B to the frame being ready: p99 ≤ 10 ms.**

The second target changes what limits the generator:

| | 30 to 60 fps | 60 to 120 fps |
|---|---|---|
| Time between real frames | 33.3 ms | 16.7 ms |
| Wait of B for its turn | 16.7 ms | 8.3 ms |
| Host reserve | 6.3 ms | 6.3 ms |
| Generation ceiling (p99) | 10 ms | **8.3 ms** |
| Sum of the ceilings | 33.0 ms | 22.9 ms |

At 60 to 120 fps the latency leaves room, and **throughput** is the limit: a pair arrives every
16.7 ms, one pair is in flight, and the generator may not take more than half of that time, so the
GPU keeps room for the host and a game [decision]. At the ceiling, generation would use up to 50 % of
each interval, against 30 % in the first target. The motion between frames is half as large, so the
picture should be easier (**to be measured**).

## 3. Research and comparison

| | RIFE (PyTorch) | RIFE Vulkan (ncnn) | AMD AMF FRC | FidelityFX Optical Flow | FSR Frame Generation 3.1 / 4 |
|---|---|---|---|---|---|
| Code license | MIT [F1][F2] | rife-ncnn-vulkan MIT [F3]; ncnn BSD-3 and third parties [F4] | headers and samples MIT [F5]; closed runtime, in the driver, whose terms are recorded in [licenses](licenses.md) | MIT in v1.1.4 [F8]; sources also MIT in 2.4.0 [F9] | FSR 3 sources MIT; DLLs redistributable in binary form only, no reverse engineering [F9] |
| Weights license | the author declares MIT for the models linked in the README [F2] | converted by third parties; same declaration at the origin; conversion chain **not verified** | no weights exposed | no network | FSR 4: inside the DLL, under the binary license |
| Training data | Vimeo90K in the paper [F10]; its page states no license [F11]. Data of the 4.x models: **not verified** | same | not applicable | not applicable | **not verified** |
| RX 9070 XT on Windows | HIP runtime listed as supported [F12]; PyTorch run **not verified** | runs on Vulkan GPUs, AMD included [F3]; run on this card **not verified** | no official list per GPU [F6]; third-party reports of it running on this card [F7] | needs SM 6.2 and `msad4` [F8]; stand-alone run **not verified** | FSR 4 needs RX 9000 or later and Windows 11, and AMD publishes figures for this card [F13] |
| Input | two frames and a time [F10] | two frames and a time [F3] | sequence of frames [F6] | color only, current and previous [F8] | color, **depth, motion vectors and camera** [F13][F14] |
| API | Python | Vulkan; the original program reads and writes files [F3] | D3D11 and D3D12 documented [F6]; the header also lists Vulkan | D3D12 and Vulkan | D3D12 and Vulkan |
| Time at 4K on the 9070 XT | **not verified** | **not verified**; no benchmark found | **not verified** on its own | **not verified** | FSR 4: 2.2 ms (AMD) [F13] |
| VRAM at 4K | not verified | not verified | not verified | not verified | 410 MB (FSR 4) [F13], 457 MB (3.1) [F15] |
| Maintenance | code changed 08/2026; newest listed model from 2024 [F2] | original without commits since 2022; TNTwise fork 02/2026; ncnn active [F3][F4][F16] | v1.5.3, 09/2026, active [F5] | last version with its own documentation: v1.1.4, 05/2025 [F8] | v2.4.0, 10/2026, active [F9] |
| Limit | heavy; PyTorch dependency | cost at 4K; D3D12 to Vulkan bridge | closed box; open issues | 8x8 blocks; no picture synthesis | needs data that video does not have |

Notes:

- **FidelityFX hypothesis: confirmed for the documented API.** `depth` and `motionVectors` are
  fields of the prepare step, and version 4 also uses the camera position and orientation
  [F13][F14]. The optical flow alone takes only color [F8].
- **FRC caveats:** open issues reported on the RX 9070 XT describe timestamps that do not match the
  content (622) and unexpected memory types when the engine differs from the context (621) [F7].
  They are third-party reports with an internal AMD ticket.
- **The FRC document and header disagree** on the defaults of `USE_FUTURE_FRAME`,
  `ENABLE_FALLBACK` and `INDICATOR` [F6], so all three are always set explicitly. A future frame
  costs one whole frame [F6], 33 ms at 30 fps, so it stays **off**. AMD recommends
  `FRC_PROFILE_SUPER` at 1440p or higher [F6].
- **AI runtimes:** DirectML is in maintenance mode [F17]. Windows ML marks the MIGraphX provider as
  deprecated and points to AMDGPUExecutionProvider [F18]. Shader Model 6.10 (LinAlg) was found only
  as a preview [F19]. So ncnn/Vulkan is the first test for RIFE, with the AMDGPU provider as the
  alternative.
- The ncnn sample turns fp16 arithmetic off and copies through the CPU [F3]. The measurement must
  separate the cost of the network from the cost of those copies.

### Fit to the requirements [decision]

| Requirement | RIFE ncnn | AMF FRC | Optical flow + own synthesis | FSR FG |
|---|---|---|---|---|
| Needs only video | yes | yes | yes | **no** |
| Public distribution | conditional (weights) | yes, runtime from the driver | yes | conditional (binary) |
| ≤ 10 ms at 4K | main doubt | likely | likely | yes |
| Control of the algorithm | medium | none | full | little |
| Effort | medium to high | low | high | medium |

**Recommendation:** FRC as the base, optical flow with own synthesis as the main challenger and RIFE
with reduced-resolution flow as the quality ceiling. The reason is the order of risk: the first phase
delivers something that runs and the instruments that decide whether the rest is worth writing.

## 4. Independence and licenses

- Tweenlane is built from public research and from code with a compatible license.
- **License gate:** before a generator is run, read or compared with, its license terms are read in
  full and recorded, with the date and the version. It is used only for what they allow. Without
  that record, or when the terms forbid it, the generator stays out. The gate covers the code, the
  weights and the runtime separately.
- The NVIDIA Video Effects SDK stays out: its binaries, models, headers, documentation and outputs
  are not used in any step.
- Code under the GPL is not copied into this repository.
- License: **MIT**, chosen by the author.
- Weights and test videos never go into Git. `THIRD_PARTY_NOTICES.md` exists from the first
  third-party code.
- Patents and trademark registration are **not verified**. This is not legal advice.

## 5. Frame flow architecture

```
Host (capture, upscaling, present)
   | D3D12 texture + fence + time + discontinuity mark
   v
[1 Intake] ring of 4 textures; checks order, repeats and interval
   v
[2 Analysis] reduced luma -> scene cut, repeated frame
   |-- discontinuity --> no generation: answers "hold A"
   v
[3 Engine] one of: amf | flow | neural | (blend, hold: baselines)
   |                flow = A->B and B->A flow, consistency,
   |                warping, occlusion, static HUD, confidence
   v
[4 Safety] deadline and confidence -> generated frame, or "hold A"
   v
[5 Output] texture + fence + target time (middle of the pair + presentation delay)
   v
Host decides when to present
```

Decisions:

- **Direct3D 12 is the backbone**, on its own compute queue, synchronized by fences, with no CPU wait
  on the hot path and no copy to system memory in production.
- **The library does not create windows, capture or present.** It reports the target time.
- **One clock, the host's:** every time is in nanoseconds of one clock chosen by the host, which also
  passes the current time to `tw_take`. B always arrives after the middle of its pair, so the target
  time is that middle **plus a presentation delay** given at `tw_open`.
- **The deadline is a rule:** a generated frame not ready, or not taken, by its target time plus a
  margin (2 ms by default) is dropped and counted.
- **The library never drops a real frame silently.** Each accepted picture gives exactly one `TW_OK`
  or `TW_HOLD`, in order. When the GPU is so far behind that the ring has no free texture, or 64
  results wait to be taken, `tw_feed` answers `TW_FULL` and the picture is not used.
- **Two fences per picture:** the host's says when the picture is ready, the library's says when the
  host may reuse its texture (the picture was copied into the ring).
- **One pair in flight.** A longer queue only adds latency.
- **External engines** (FRC) submit their work to a queue of their own. The session gives them A, B, a
  fence, and whether A ends their history; they answer with a texture and fences. The queue of the
  session waits for those, copies the texture to the output and signals the value of the pair. Nothing
  waits on the CPU. Their GPU time is not available.
- **FRC keeps a history** of the pictures it took. The engine submits one picture per pair, its B, and
  only when the GPU has ended the one before: two FRC inputs never wait for the GPU together. There is no
  warm-up and no reset at a cut. The first two pairs of a component, and the first pair after a cut, a
  gap or a busy skip, are holds: the output would be a copy of A, or mix both sides, and is thrown away.
  After EOF, or when no input is free, the component is initialized again, when the GPU is idle and at
  most three times in a session.
- **FRC never reads a texture of the session or of the host:** B is copied first into one of four
  textures of the engine. AMD does not document when FRC is done with an input. **Assumed:** after its
  own fence value, read again after each submit, after the output of a later submit, and when the
  component has no reference to its surface. What cannot be shown to be free is leaked, never freed. The
  public header does not say when FRC writes a fence value: they are read after both calls, and again
  before anything is submitted, reused or freed. If the value of an output came later than that, the
  session could copy it before it is complete: a limit, seen with the fake component.
- **After a removed device** nothing of FRC is called: the component and its objects are leaked. They keep
  a reference to the device, so the host may then not be able to create it again in the process. To be
  revisited after the case `lost` was watched by a person. The AMF runtime is never unloaded.
- **Repeated content** (30 fps inside 60) is found and dropped before pairs are formed. Pairs with
  an interval above 1.5x the normal one generate nothing.
- **The Vulkan engine (RIFE)** uses shared memory and fences; the cost of that bridge is
  **not verified**.
- **HDR10:** format, curve and luminance are already in the session description; v1 refuses them with
  a clear error.
- **VRAM:** at most 1.0 GB per session (neural engine: 2.0 GB), checked against the DXGI budget. Four
  4K RGBA8 textures take about 127 MiB.

Own API (C ABI, sketch only):

```c
typedef struct tw_session tw_session;
tw_status tw_open(const tw_setup*, tw_session**);          /* device, size, color, engine, interval, delay */
tw_status tw_feed(tw_session*, const tw_picture*, tw_release*); /* texture, ready fence, time, flags -> release fence */
tw_status tw_take(tw_session*, int64_t now_ns, tw_tween* out);  /* TW_OK | TW_HOLD | TW_NOT_READY | TW_EMPTY */
tw_status tw_give_back(tw_session*, const tw_tween*, ID3D12Fence*, uint64_t); /* consumer fence; null: free now */
tw_status tw_stats_read(tw_session*, tw_stats*);           /* results, holds by reason, vram (timings: 1.9) */
tw_status tw_close(tw_session*);                           /* waits at most 2 s, then leaks and says TW_TIMEOUT */
```

Repository layout:

```
include/tweenlane/tweenlane.h
src/core/            session, schedule (pairs, ring, deadline), engine interface
src/engines/         hold, blend, amf, flow, neural
tools/common/        shared Windows helpers (process handling, SHA-256)
tools/tw-guard/      memory watchdog (a test tool, not part of the library)
tools/tw-bench/      offline quality and timing runner
tools/tw-host/       reference D3D12 presenter (phase 4)
tools/metrics/       PSNR, SSIM, LPIPS and report
tests/               unit and synthetic tests (guard_* for the watchdog)
docs/                plan, design, benchmark protocol, evidence
```

## 6. Benchmark plan

### 6.1 Videos, the same for every candidate

Real video **at the output rate**: the even frames are kept, each odd frame is generated and compared
with the original that was withheld. 60 fps video gives the exact 33 ms gap of the first target;
**120 fps video** gives the 16.7 ms gap of the second. 60 fps video cannot score 60 to 120, because
the frames in between do not exist. Each clip has 10 s at 4K lossless (FFV1), with its SHA-256 recorded. To evaluate 300 frames a clip needs 601 frames at 60 fps, and 1,201 frames at 120 fps to evaluate 600, because the last pair needs its end frame.

| Group | Content | Clips |
|---|---|---|
| Synthetic | moving patterns with ground truth: 240, 960 and 2880 px/s | 3 |
| Fast motion | camera turns | 2 |
| Occlusion | objects and hands passing in front | 2 |
| Text and HUD | static HUD over a moving background; scrolling text | 2 |
| Scene change | hard cut, flash and fade | 2 |
| Transparency | smoke, glass, rain, particles | 2 |
| Easy | slow motion | 2 |

- Synthetic clips are generated by code. Real clips are the author's recordings or openly licensed
  video. Game recordings are not published.
- Real clips in YUV must carry BT.709 tags.
- Limits of the synthetic clips: the backgrounds pan only horizontally, and the textures are not
  natural images.
- One clip of each group is **held out** and never used for tuning (960 px/s in the synthetic group).
- The 120 fps set has the same groups. The source of real 4K 120 fps clips is **not settled**; until
  it is, only the synthetic clips, rendered at 120 fps, score the second target, labeled as such.
- Footage upscaled from 1080p is labeled apart, because it makes the problem easier.

### 6.2 Candidates

`hold`, `blend`, FRC (SUPER and HIGH, fallback on and off), optical flow with minimal warping, RIFE
ncnn (4.6, 4.25-lite, 4.25; flow at 1/2 and 1/4 with the final picture at 4K) and **FSR FG 3.1.6 and
4.0.2 labeled "outside its contract"**, with constant depth and zero vectors, which does not compete.
Every candidate passes the license gate of section 4 first.

### 6.3 Quality

- **PSNR** on Y and RGB, **SSIM** on Y (FFmpeg), **LPIPS** with AlexNet, BSD-2 code [F20]. The
  license of the AlexNet weights is **not verified** and they are not distributed.
- Mean, worst 5 % of the frames and worst 64x64 block, always per group, never only the overall mean.
- LPIPS runs in 1024 px blocks, validated against the whole picture at 1080p (relative difference
  ≤ 1 %).
- Hard cuts have their own rule: the number of generated frames that mix both scenes (goal: 0).
- The instruments are checked first: the original against itself (SSIM 1, LPIPS 0), and a frame
  shifted by one position, which **must** score worse.

### 6.4 Performance

- Time per frame: mean, p50, p95, p99 and maximum, in three measures: CPU time of the call, GPU time
  by timestamp, and **feed until the fence is ready** (the one that decides).
- At the real pace of 30 and of 60 pairs per second, besides the maximum rate, which would hide GPU clock drops.
- 5 runs of 60 s per case (9,000 or 18,000 pairs), 5 s of warm-up, alternated order, a new process per run.
  Differences are attributed only from alternated pairs.
- VRAM by the process's `QueryVideoMemoryInfo` (peak and steady); GPU use by engine counters.
- **Three loads:** free, a constant synthetic load of 60 % and 90 % of the GPU, and a local game in a
  fixed scene capped at 60 fps. The game is measured too: its fps loss and its p99 frame time.
- Added latency: from the delivery of B to its present, in the reference host (phase 4).

### 6.5 Memory protection, in every test

| | Starts only with | Aborts at |
|---|---|---|
| Free committed memory | ≥ 12 GB | < 6 GB |
| Available RAM | ≥ 8 GB | < 3 GB |
| Free physical VRAM | ≥ 4 GB (≥ 6 GB with RIFE or a game) | < 1.5 GB (the 90 % DXGI budget rule belongs to `tw-bench`, see below) |
| Process ceiling (Job Object) | 6 GB | allocations fail; the watchdog then ends the tree |
| Hang | – | 5 s without a heartbeat (optional); device removed (TDR) is detected by `tw-bench` |

**The watchdog protects memory, not the GPU.** Work that hangs the GPU, or uses a resource that was
freed, resets the driver under every program of the PC before any limit of the table is reached, and the
watchdog cannot end a process that is stuck in the driver: it then says `kill_failed` and ends with 243.
So, for anything on a hardware GPU:

- one case per process, with nothing else running that matters, and with its author at the PC;
- one FRC component per process. The cases with several, those that cut work short and the one that
  removes the device run only with `--attended`; `repeat_*` keeps two, drained each, and runs last;
- the test beats between its own steps and while it waits for the GPU, never inside a call into AMF, and
  `--hang` is 20 s there: above the 10 s after which a wait is given up;
- the tests and tools refuse a hardware adapter unless `TWEENLANE_ALLOW_GPU` is exactly `1`, and no
  script sets it;
- the series stops at the **first** exit code that is not 0, of any kind. Before the first case and after
  each one the event log (System: Display, amdkmdag, WHEA; Application: 1000 and 1002 with a module of
  AMD or DXGI) and the free video memory of the PC are read. An event, more than 1 GB that became free,
  or a reading that fails stops it as well (`tests/run_hardware.py`, `tools/tw-bench/series.py`).

The watchdog (`tools/tw-guard`) is a separate process that reads every 100 ms, ends the whole process tree and records
why. It checks the start minimums before every run, so phase 0 is not repeated. The job limit makes
allocations fail, and the watchdog then ends the tree. Hang detection is by heartbeat and is
optional: the tested program has to send it. The rule of 90 % of the DXGI budget can only be read by the
process itself, so it belongs to `tw-bench` (task 1.9), as does device removed. A test with an artificial limit **must** trigger the abort before the first GPU test. Videos are
read frame by frame, with at most 8 in memory. Metrics and GPU work run at separate times.

### 6.6 Decision rule, fixed before measuring

A challenger replaces FRC only if it meets **all** of these, on the held-out clips:

1. mean LPIPS at least **10 % lower**, with a 95 % interval (resampling clips) that does not cross
   zero;
2. no group with LPIPS more than **5 % worse**;
3. PSNR at most **0.3 dB** lower;
4. feed-to-ready **p99 ≤ 10 ms** with the GPU free, and **p95 ≤ 10 / p99 ≤ 16 ms** with the 60 % load
   (second target: **p99 ≤ 8.3 ms** free, and **p95 ≤ 8.3 / p99 ≤ 16 ms** loaded);
5. late frames ≤ 1 %, VRAM within its ceiling and license approved.

The rule is applied to each target separately: the engine that wins one may lose the other. A result
of the second target does not block the first.

With few held-out clips the interval will be wide. If it crosses zero the result is a tie and **FRC
wins**; the set may be enlarged once.

## 7. Risks

| Risk | Likelihood | Impact | Answer |
|---|---|---|---|
| The PC runs out of memory | high | high | phase 0 and section 6.5 |
| FRC is already good enough | high | the project loses its reason | rule 6.6 and the stop in phase 2 |
| RIFE does not fit 10 ms at 4K | high | medium | flow at 1/4; leave in phase 2 |
| Uncertain rights over the RIFE training data | medium | high | weights outside the package, optional download by the user, author's decision |
| Terms that forbid comparing or using a runtime | not verified | high | license gate of section 4 |
| FRC faults (timing, memory, drivers) | medium | medium | same D3D12 engine and context, marked frames test, driver version recorded |
| A new driver changes FRC | medium | medium | short benchmark again on each driver |
| 8x8 flow blurs HUD and edges | high | medium | static content mask, two-way consistency, confidence |
| Generation too slow for 60 pairs per second | medium | high | throughput measured from phase 1; lower flow resolution; FRC as the fallback |
| No real 4K 120 fps footage for the quality test | high | medium | synthetic clips first; the author's captures or open video later |
| GPU busy with the game | medium | high | deadline, compute queue, cost to the game measured |
| Tuning for the test clips | medium | high | held-out clips and a rule fixed before |
| Patents | not verified | high | legal advice before version 1.0 |
| GPL code entering by mistake | low | high | origin reviewed in each pull request |

## 8. Phases

Estimates in working days, **not verified**.

| Phase | Delivery | Done when | Give up or change when |
|---|---|---|---|
| **0. Preparation** (0.5) | a PC fit for testing, and the approvals | the three minimums of 6.5 hold for 10 min in normal use | after a restart and with programs closed, < 12 GB of committed memory free: only work without the GPU |
| **1. Instruments and FRC** (4) | watchdog, core, `hold`, `blend`, FRC and report | criteria of section 9 | FRC at 4K with p99 > 10 ms free, or content late by more than 1 pair with the future frame off, unsolved in 2 days |
| **2. Contest** (6) | RIFE, minimal optical flow and labeled FSR in the same benchmark | every case with 5 valid runs or a documented failure; table of 6.6 filled | RIFE: p99 > 14 ms with flow at 1/4. Minimal optical flow: LPIPS > 25 % worse than FRC. **Both out: stop and offer only the wrapper** |
| **3. Own engine** (10) | the winner of phase 2 improved: occlusion, HUD, scene cuts, confidence | meets 6.6; 0 mixed frames on hard cuts; static HUD with SSIM ≥ 0.99 | 10 days without an LPIPS reduction ≥ 5 % over FRC on the tuning clips |
| **4. Real time** (5) | `tw-host`, full pacing and latency | 30 min at 4K: latency p95 ≤ 33 ms, display interval p95 ≤ 18 ms, late ≤ 1 %, 0 failures, VRAM grows ≤ 20 MB; with a game, its fps falls ≤ 10 % | latency p95 > 33 ms after 5 days, or the game loses > 20 % |
| **5. Second target** (4) | 4K 60 to 120 fps in the library and in `tw-host` | 30 min at 60 pairs/s: generation p99 ≤ 8.3 ms, latency p95 ≤ 33 ms, display interval p95 ≤ 9.3 ms on a display of 120 Hz or more, late ≤ 1 %; with a game, its fps falls ≤ 15 %; rule 6.6 applied with the 120 fps set | p99 > 12 ms after 4 days, or the game loses > 25 %: release with 30 to 60 only, and say so |
| **6. Robustness and release** (4) | API 0.1, documentation, CI, licenses | 2 h without failure; 100 open/close cycles with ≤ 5 MB of growth; builds on a clean machine; complete third-party notices | a required dependency without a redistributable license |
| **7. Extras** (to define) | HDR10, 30 to 90/120, integration in other projects | own benchmark and the author's approval | not before phase 6 |

After each phase: evidence in `docs/evidence/`, and a stop for the author's decision.

## 9. Phase 1 in detail

| # | Task | Files | Check |
|---|---|---|---|
| 1.1 | CMake skeleton (C++20, `/W4 /WX`, Ninja presets), license and notices | `CMakeLists.txt`, `CMakePresets.json`, `LICENSE`, `THIRD_PARTY_NOTICES.md` | builds and runs an empty test |
| 1.2 | Memory watchdog, **before any GPU code**; a test tool, not part of the library | `tools/tw-guard/`, `tests/guard_*` | artificial limit aborts in ≤ 300 ms; child process ended; reason recorded |
| 1.3 | Deterministic synthetic generator (motion, occlusion, HUD, cut, transparency) with ground truth | `tools/tw-bench/synth.*` | same SHA-256 in 2 runs |
| 1.4 | FFmpeg pipe reader and even/odd split | `tools/tw-bench/reader.*` | peak ≤ 8 frames in RAM; exact count |
| 1.5 | Core: API, ring, fences, deadline | `include/`, `src/core/` | order, repeat, time jump and discontinuity tests |
| 1.6 | `hold` and `blend` engines | `src/engines/` | `blend` matches the CPU result (error ≤ 1 level in 8 bits) |
| 1.7 | FRC engine: D3D12 context and engine, `ONLY_INTERPOLATED`, SUPER, future frame **off**, indicator **off**, explicit fallback; driver runtime loaded dynamically | `src/engines/amf.*`, `third_party/amf/` | see 1.8 |
| 1.8 | **Marked frames test:** luma = 40 + 8·n, frame by frame | `tests/amf_alignment_test.cpp` | output between n and n+1, at most 1 pair late, D3D12 memory type in 100 % of 1,000 outputs |
| 1.9 | Timing: CPU, timestamps, feed to fence, VRAM, GPU use | `tools/tw-bench/timing.*` | work of known cost measured with error ≤ 5 % |
| 1.10 | Metrics and JSON + Markdown report | `tools/metrics/` | instrument checks of 6.3 pass |
| 1.11 | Synthetic GPU load (60 % and 90 %) | `tools/tw-bench/load.*` | target ±5 points for 60 s |
| 1.12 | Benchmark: `hold`, `blend` and FRC on the 3 synthetic clips and the real ones available | `docs/evidence/phase-1.md` | 5 runs per case, at 30 and at 60 pairs/s (the second one is information only) |

Order: 1.1 → 1.2 → (1.3, 1.4) → 1.5 → 1.6 → 1.9 → 1.10 → 1.7 → 1.8 → 1.11 → 1.12. One task per pull
request. Test before code in 1.2, 1.5, 1.6 and 1.8.

**Size of the phase 1 benchmark.** Reduced on 30 November 2026, before any number of the FRC engine in
Tweenlane existed, because the full set would take about 11 h of scoring and 3.5 h of GPU time:

- Quality: 7 synthetic clips at 3840x2160 and 60 fps (`motion` at 240, 960 and 2880 px/s; `occlusion`,
  `hud`, `cut` and `transparency` at 960 px/s), **201 frames each, 100 pairs** instead of 300. Engines:
  `hold`, `blend`, and FRC SUPER with the fallback on and off. Real clips go back to 300 pairs.
- Timing: 5 runs of 60 s per case, only for the cases that decide: 30 pairs/s, RGBA8, `hold`, `blend`
  and FRC SUPER, with the GPU free and at 60 % and 90 % load; NV12 for FRC only. FRC at 60 pairs/s
  (RGBA8, GPU free) once, as information.
- The rule of section 6.6 is **not** applied in phase 1: there is no challenger, and most groups have a
  single synthetic clip, so nothing is held out from anything.
- The second target does not block: if it becomes an obstacle, the work goes on with 30 to 60 fps only,
  and what was found is recorded.

**Phase 1 is done when all of these hold:**

1. the watchdog aborts in 10 of 10 tests;
2. the instruments pass the checks of 6.3;
3. FRC is aligned (1.8), with **p99 ≤ 10 ms** at 4K and the GPU free;
4. FRC beats `blend` in LPIPS on the 3 synthetic clips. If it does not, the instruments and the
   alignment are investigated before any conclusion;
5. repeating the benchmark changes the mean time by ≤ 5 %;
6. no run lacks its memory record, driver version and video SHA-256.

**Out of phase 1:** RIFE, optical flow, FSR, windows, capture, HDR and changes in other projects.

## 10. Sources (read on 30 November 2026)

- [F1] RIFE, ECCV 2022 (MIT): <https://github.com/hzwer/ECCV2022-RIFE>
- [F2] Practical-RIFE, models and MIT declaration: <https://github.com/hzwer/Practical-RIFE>
- [F3] rife-ncnn-vulkan: <https://github.com/nihui/rife-ncnn-vulkan>, and its `src/rife.cpp`
- [F4] ncnn (BSD-3 and third parties), 20261020: <https://github.com/Tencent/ncnn>
- [F5] AMF v1.5.3 and license: <https://github.com/GPUOpen-LibrariesAndSDKs/AMF>; page: <https://gpuopen.com/advanced-media-framework/>
- [F6] AMF FRC: [document](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/blob/master/amf/doc/AMF_FRC_API.md), [header](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/blob/master/amf/public/include/components/FRC.h); hardware wiki, with no mention of FRC: <https://github.com/GPUOpen-LibrariesAndSDKs/AMF/wiki/GPU-and-APU-HW-Features-and-Support>
- [F7] AMF issues: [621](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/issues/621), [622](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/issues/622), [624](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/issues/624)
- [F8] FidelityFX SDK v1.1.4: [Optical Flow](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/docs/techniques/optical-flow.md), [MIT license](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/LICENSE.txt)
- [F9] FSR SDK 2.4.0: [license per file](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/license.md)
- [F10] RIFE paper: <https://arxiv.org/abs/2011.06294> (text: <https://arxiv.org/html/2011.06294>)
- [F11] Vimeo-90K: <http://toflow.csail.mit.edu/>
- [F12] HIP SDK on Windows, requirements (page marked as legacy): <https://rocm.docs.amd.com/projects/install-on-windows/en/latest/reference/system-requirements.html>
- [F13] FSR Frame Generation 4.0.2: [document](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/frame-interpolation-ml.md)
- [F14] Frame generation API: [document](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md)
- [F15] FSR Frame Generation 3.1.6: [document](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/frame-interpolation.md)
- [F16] Maintained ncnn fork: <https://github.com/TNTwise/rife-ncnn-vulkan>
- [F17] DirectML in maintenance mode: <https://github.com/microsoft/DirectML>
- [F18] Windows ML providers: <https://learn.microsoft.com/en-us/windows/ai/new-windows-ml/supported-execution-providers>
- [F19] Shader Model 6.10 preview (read only through the search summary): <https://devblogs.microsoft.com/directx/announcing-agilitysdk-721-preview-and-more-shader-model-6-10-features/>
- [F20] LPIPS: <https://github.com/richzhang/PerceptualSimilarity>
