# Demo Video Script & Visual Storyboard (2:43)

- **Format:** 1920×1080 @ 30 fps, **2:43 (`163 s`)** — strictly under the Devpost 3-minute limit.
- **Animation Engine:** **Motion Canvas** in matte automotive cockpit style (**Polestar / Rivian HMI `#1B1C1F`**, zero neon glow, refined mineral pigments) driven directly by real 2 Hz bare-metal QNX 8.0 telemetry from `qnx-amd.local`.
- **Design Rule:** **Visual-first storytelling.** Communicate with animated cost curves, physical RAM containers, side-by-side bare-metal traces, matte IPC choreography, tile hit-rate strips, and stop-status dots — **zero text walls, zero tables, zero bullet lists, zero burned-in captions** (separate word-timed `.srt` provided for YouTube CC).
- **Consistent Process Color Palette (mineral matte, unchanged across every scene):**
  - `#6AA378` Eucalyptus Green — `cluster` (60 Hz digital instrument cluster, `critical`)
  - `#E28743` Cockpit Amber — `surround-view` (FMVSS 111 reversing camera, `critical`)
  - `#8E7AB5` Mineral Lavender — `nav-maps` (elastic map tile cache, `normal`)
  - `#5D8AA8` Petrol Blue — `assistant` (local voice assistant model, `normal`)
  - `#7A7E87` Tungsten Slate — `ota-agent` (real OpenSSL 3 SHA-256 + Ed25519 + zlib OTA verifier, `background`)
  - `#C85A53` Oxide Red — `fleet-sync` (unmodified third-party 710 MiB log uploader, `background`)
- **Presenter Camera Placeholder:**
  - **Beat 1 Hero (`0:00–0:35.4`):** Left half of screen, exact 16:9 (`840×473 px` at top-left `110, 314`).
  - **Smooth Shrink (`0:35.4–0:36.9`):** Ease-in-out cubic transition to bottom-right corner PiP (`320×180 px` at `1560, 860`).
  - **Beats 2–6 (`0:36.9–2:42`):** Pinned in bottom-right PiP; all charts and diagrams respect the bottom-right safe zone.

---

## Beat 1 (`0:00 – 0:38`) — Hook & The Six Cockpit Processes (`b1_container.tsx`)

### What is spoken (English Voiceover — replace `Nico` with your own live voice when recording)
> "Hi, I'm Nico. With RAM prices soaring, every extra gigabyte multiplies across millions of vehicles. So we built memgov, an intelligent, AI-assisted memory middleware for QNX 8.0. On bare metal, we test six real cockpit processes in one fixed four-gigabyte container: critical cluster and reversing camera, elastic map cache and voice assistant, plus OpenSSL OTA and a third-party log uploader. Because QNX wires physical RAM immediately, overlapping peaks hit the ceiling and fail."

### What appears and animates on screen
- **`0:00 – 0:02.5`:** Matte graphite `#1B1C1F` canvas fades in. On the left, the 16:9 **Presenter Hero** frame (`PRESENTER INTRO · 16:9`) sits beneath the minimal header `memgov · QNX 8.0`.
- **`0:02.5 – 0:14.8`:** On the right, a crisp matte **RAM cost / fleet** chart draws an upward amber trend line across rising fleet bars, followed by the clean `memgov · AI Memory Middleware` badge.
- **`0:14.8 – 0:21.4`:** The cost chart dissolves into an open-top vertical **4 GiB physical RAM container** with a dashed `4 GiB` ceiling line.
- **`0:21.4 – 0:30.2`:** On the exact spoken cue for each process, six color-coded mineral blocks drop into the container while right-margin tier tags (`critical`, `normal`, `background`) reveal beside each group: `cluster` → `surround-view` → `nav-maps` → `assistant` → `ota-agent` → `fleet-sync`.
- **`0:31.9 – 0:35.4`:** All six blocks expand simultaneously to their overlapping peak footprints. `fleet-sync` breaches the `4 GiB` ceiling, the ceiling turns oxide red, the top block physically rebounds, and a matte `ENOMEM` badge pops cleanly above.
- **`0:35.4 – 0:37.7`:** The container fades out while the **Presenter Hero smoothly shrinks and glides into the bottom-right 16:9 PiP corner**.

---

## Beat 2 (`0:38 – 1:05`) — Parallel Proof: Without `memgov` vs. With `memgov` (`b2_failures.tsx`)

### What is spoken (English Voiceover)
> "Watch the exact same bare-metal QNX drive side by side. Left, without memgov: the purple map cache fills to the ceiling, the red uploader locks RAM in critical pressure, and five of six uploads fail. Right, with memgov: the same four gigabytes breathe elastically. Zero critical episodes, warm map tiles, and all six uploads succeed on the first try."

### What appears and animates on screen
- **Layout:** Single-line matte process color key across the top; two real bare-metal QNX 8.0 `StackedRamChart`s side by side (`Without memgov` from `uncoordinated_c2` left; `With memgov` from `rules_c2` right); Presenter PiP pinned bottom-right.
- **`0:42 – 0:52`:** Left chart sweeps `0 → 80 s` with a crisp flat playhead cursor. Violet `nav-maps` floods to the 4 GiB ceiling, an oxide-red danger wash lights above the `LOW` line, and six circular **StopDots** appear underneath: **1 green `✓` and 5 red `✕`** (`uploads · 1 / 6`).
- **`0:52 – 1:03`:** Right chart sweeps `0 → 80 s`. The same six workloads breathe elastically with **zero** critical pressure: `nav-maps` steps down smoothly ahead of `surround-view` and `fleet-sync`. Beneath the right chart, a 20-tile **TileStrip** lights **17 / 20 warm violet tiles**, followed by **6 / 6 eucalyptus green `✓` StopDots** (`uploads · 6 / 6 · 0 critical`).

---

## Beat 3 (`1:05 – 1:35`) — Why It Works: Process Tiers, Policies & Verified Reclaim (`b3_memgov.tsx`)

### What is spoken (English Voiceover)
> "Why does it work with zero kernel changes? First, memgov classifies processes by criticality and enforces kernel memory tiers inside procnto: background stops earliest, normal above it, keeping open headroom for critical tasks. Second, in reverse, the orange camera asks memgov for room. memgov pulses the purple cache, verifies its physical memory dropped, and grants that space in milliseconds."

### What appears and animates on screen
- **Top-left tag:** `QNX 8.0 · /dev/memgov`.
- **Left half (`1:05 – 1:22`) — Process Criticality Tiers inside `procnto` (`RLIMIT_FREEMEM`):**
  - Vertical `procnto` vessel draws two dashed ceilings (`background` oxide red lowest, `normal` lavender above) and an open matte eucalyptus headroom band (`critical`) at the top.
  - Three colored dots rise from the bottom: coral (`fleet-sync`) bounces off `background`, lavender (`nav-maps`) bounces off `normal`, and amber (`surround-view`) rises freely into `critical` headroom.
- **Right half (`1:22 – 1:35`) — Cooperative Verified Reclaim:**
  - Compact amber `surround-view` block (top-left), matte `/dev/memgov` hub (center), and 6-slice violet `nav-maps` stack (top-right).
  - Amber signal (`grant?`) travels `surround-view → /dev/memgov`; hub ripples and sends `SIGEV_PULSE` to `nav-maps`; top 2 cold slices detach upward and vanish; eucalyptus verification scan sweeps `nav-maps` (`✓ MAPINFO drop`); grant pulse returns and `surround-view` smoothly expands (`granted · ~15 ms`).

---

## Beat 4 (`1:35 – 2:04`) — MILP Solver & AI Memory Prediction Behind a Safety Shield (`b4_optimizer_ai.tsx`)

### What is spoken (English Voiceover)
> "Third-party code like the red uploader never calls memgov, so reactive recovery dumps the whole purple cache. Above the target, our MILP optimizer solver computes memory budgets while an AI layer learns recurring bursts to predict memory demand ahead of time. Every proposal hits a deterministic safety shield and shadow test: unsafe rules bounce off, while the verified rule frees cold tiles before the uploader allocates."

### What appears and animates on screen
- **Top stage (`1:35 – 1:44`) — Reactive Stop 2 Zoom (`memgov_c1`, `t = 30..64 s`):**
  - Two matte curves draw (`nav-maps` lavender, `fleet-sync` oxide red). When `fleet-sync` hits `LOW`, `nav-maps` drops off a cliff (`1,873 → 131 MiB`), delaying the upload by 9 seconds.
- **Bottom stage (`1:44 – 1:58`) — `MILP Solver` + `AI Predictor` → `Shield (shadow test)` → `QNX Target`:**
  - `MILP Solver` (`memory budgets`, petrol blue) reveals first on cue, followed by `AI Predictor` (`burst forecast`, lavender), connecting into the amber hexagonal `Shield` (`shadow test`) and eucalyptus `QNX Target`.
  - An unsafe proposal (`cap io-usb-otg`) hits the `Shield` and **ricochets downward off-screen**.
  - A verified predictive rule (`trim nav-maps`) crosses cleanly **through** the `Shield` (turning it eucalyptus green) into `QNX Target`.
- **Live Real-Data Morph (`1:58 – 2:04`):**
  - The top chart smoothly morphs (`memgov_c1 → rules_c1`): green trigger line `rule · 40.7s` appears, the lavender curve **lifts cleanly out of the crash into a warm 1,039 MiB shelf**, the red upload slides 9 seconds earlier to finish on the first try, and **6 / 6 green StopDots** light up at top right.

---

## Beat 5 (`2:04 – 2:27`) — Half a Gigabyte Less RAM & Offline Autonomy (`b5_stress_offline.tsx`)

### What is spoken (English Voiceover)
> "Now cut half a gigabyte of physical RAM. Static partitions crush the purple cache to almost nothing, while memgov finishes every upload, OpenSSL update, and camera deadline on less hardware. Even on an unseen route when we kill the supervisor and AI agent mid-drive, the target's verified rule protects every remaining stop offline."

### What appears and animates on screen
- **Part 1 (`2:04 – 2:17`) — Live `−512 MiB` Hardware Cut:**
  - Side-by-side `Static` vs `memgov` bare-metal charts physically lower both ceiling lines together (`4,114 → 3,602 MiB`, brass `−512 MiB` badge) while morphing into the real `−512 MiB` traces (`static_m512_c2` and `memgov_m512_c2`).
  - Static's violet `TileStrip` collapses `6 → 1` lit tile; `memgov` stays resilient at `11` tiles with three clean eucalyptus checks: `✓ uploads`, `✓ OpenSSL`, `✓ camera`.
- **Part 2 (`2:17 – 2:27`) — Unseen Route (Seed 99) + Mid-Drive `SIGKILL` (`disconnect_all`, `0..480 s`):**
  - Full-width 8-minute bare-metal trace sweeps `0 → 200 s` (Stops 1 & 2 green).
  - At **`t = 200 s`**, `supervisor + AI agent` is replaced by a matte oxide-red `✕ SIGKILL` badge and vertical `offline · t = 200 s` divider.
  - Trace continues effortlessly across `200 → 480 s` with zero LOW pressure while Stops 3, 4, 5, and 6 light up green (`✓ ✓ ✓ ✓`).

---

## Beat 6 (`2:27 – 2:43`) — Memorable Close (`b6_close.tsx`)

### What is spoken (English Voiceover)
> "RAM isn't getting cheaper, but memory management just got smarter. Don't buy another gigabyte. Govern the ones you already ship. memgov for QNX 8.0."

### What appears and animates on screen
- **`2:27 – 2:36`:** Direct visual payoff of the opening hook: a matte `governed RAM` container smoothly expands its usable interior while an extra `+1 GiB $$$` memory module next to it receives a crisp oxide-red diagonal slash (`✕`).
- **`2:36 – 2:43`:** Dissolves to the matte Polestar closing card: bold **`memgov`**, amber rule, **`for QNX 8.0`**, and tagline **`Govern the RAM you already ship.`** Presenter PiP fades cleanly with the title.

---

## Reproducible Video Assets

All video sources, telemetry preparation, Motion Canvas scenes, headless renderer, YouTube `.srt`, and presenter camera compositor live in the companion `videopresentacion/` project:
- **Motion Canvas scenes:** `motion-canvas/src/scenes/b1_container.tsx` .. `b6_close.tsx`
- **Interactive timeline editor:** `cd motion-canvas; npm start`
- **Headless 1080p30 FFmpeg render:** `cd motion-canvas; node render.mjs` → `out/memgov-mc-1080p30.mp4`
- **YouTube captions:** `out/memgov-mc.srt`
- **Presenter camera overlay:** `.\overlay_mc_presenter.ps1 -PresenterVideo .\camera.mp4`
