# WiFi scene sonification v1 · Cardputer ADV

Give each BSSID a **fixed note, timbre signature and repeat interval**. Let walking change how clearly each voice comes forward. The scene can shift between D major and B minor because their pentatonic scales share all five notes. A familiar router keeps its pitch through a change of key, channel or RSSI rank.

## Decisions on top of this spec (these win where they differ from the text below)

- **Default tonal center is D major pentatonic** (D E F# A B, drone on D): bright, and any combination of voices is
  consonant. The center mode is a setting: `Major` (default), `Minor` (B, same five notes, drone on B) and `Auto`
  (the voting rule in the table). The note set never changes, so a router keeps its pitch in every mode.
- **Sound character: major, deep, reverberant, slightly resonant.** These replace the matching numbers in sections 1-2:
  - *Drone*: an open triad over a sub-octave instead of root + fifth. Root, fifth, the third an octave up and the root
    an octave down at weights 0.42 / 0.18 / 0.10 / 0.30: D3 A3 F#4 over D2 (Major), B2 F#3 D4 over B1 (Minor). The
    third states the mode, the sub-octave gives the depth. The speaker profile plays all four an octave higher.
  - *Instruments*: each carries a partial one octave below its note (the mapped note is unchanged). Bell: carrier 0.7
    with a 1.1 s time constant over a hum tone at `f/2`, 0.3, 1.6 s; it ends at 4.9 s, inside the shortest loop period.
    Pluck: `f, 2f, 3f, f/2` at `1, 0.28, 0.10+0.10v, 0.35` with 1000 / 210 / 110 / 1400 ms, ending at 4.5 s. Pad:
    0.52 / 0.20 (detuned) / 0.28 (`f/2`).
  - *Room*: FDN lines of 1,009 / 1,249 / 1,489 / 1,801 samples (a larger space), nominal RT60 6 s, 2.4 kHz feedback
    low-pass, 70 Hz return high-pass. Reverb send `g*(0.30+0.70*(1-x)^2)`, drone send 50 %.
  - *Sympathetic resonance*: the melody feeds ten two-pole resonators on D3 E3 F#3 A3 B3 and D4 E4 F#4 A4 B4, unit
    gain at their note, ringing 8 s (T60). They hold what was just played as a quiet chord of sines; the notes of the
    current tonic triad resonate at full weight, the other two at 0.4. Mixed at 0.6 into the dry sum and 0.8 into the
    room.
- **Shared data contract** lives in `include/SceneTypes.h`. The scene logic is an Arduino-free library in `lib/scene/`
  with host tests in `test/host/`; the renderer derives gain, cutoff and reverb send from presence `x`.
- **Audio block size** starts at 256 samples. If scanning causes queue starvation, raise it to 512 before anything else.
- **Row selection keys**: `;` (up) and `.` (down), the Cardputer arrow keys, instead of `N`/`P`.
- Output is mono (ES8311). Stereo is out of scope for this prototype.
- **RSSI range widened after the first live run**: admission at `-95 dBm` and `x = clamp((r + 95) / 55, 0, 1)`, replacing
  `-88` and `/48` in the table. At the first test location most APs sat at -88..-95 dBm and got no voice.
- **Scene runs in the Arduino loop task** together with the UI (no separate scene task). `k` cycles Minor → Major → Auto.
  `t` switches between the live scene and the synthetic test fixtures; `w` dumps the scene table to serial.
- **Output profile, key `o`**: `Headphones` (default at boot, volume 25 %) or `Speaker` (volume 65 %, drone one octave up:
  B3/F#4 or D4/A4, because the small speaker cannot reproduce 120-185 Hz). Each profile keeps its own volume; a switch ramps
  over 2 s. This is voicing and level only: the board routes speaker vs jack in hardware (see `HARDWARE.md`).
- **Volume is shown and stepped in percent, linear in dB, and 100 % is the loudest the hardware plays.** 0–100 % spans
  60 dB (2 % = 1.2 dB; below 4 % it tapers to silence). Up to 80 % it sets the M5 speaker volume (0–216; at 216 the
  limiter's −3 dBFS ceiling reaches digital full scale, and more would clip in the library's mixer). From 80 % to 100 % the
  M5 volume stays at 216 and the rest is drive into the limiter, up to +12 dB. The live mix measured peaks of −19 dBFS
  median, −15 p90 and −10.5 max going into the limiter, so the old maximum left it idle. With +12 dB the p90 peaks reach
  the ceiling and the loudest are limited by about 4.5 dB. The ES8311's DAC volume stays at 0 dB: it sits after the limiter, so
  any gain there would clip. The NS4150B amp has a fixed gain. The heartbeat prints the mix peak/RMS (`mix pk … rms …`) and
  the applied stages. `[` / `]` step 2 % and repeat while held. The status line shows a bar and the percentage.
- **Settings menu** (`m`, `Tab` or the G0 button), modelled on a monitor's on-screen menu: pages Sound / Scene / Test /
  Device on the left, the page's items on the right, replacing the rows and the detail area while the status line stays.
  `;` `.` move through all items as one list, `,` `/` change a value, `Enter` toggles / cycles / runs, `Tab` jumps to the
  next page, `` ` `` / `Backspace` / `m` close, and 30 s without a key closes it. Each item acts through the same command
  as its direct key and shows that key in its row. Direct keys keep working while the menu is open; on the scene
  screen they answer with a 1.5 s toast in the detail area. New direct keys: `-` / `=` for screen brightness (10–100 %).
  Nothing is persisted, so every boot starts at the quiet headphone default.

## 1. Scene and sound mapping

Use a free-running 24,000 Hz sample clock. Define `H(tag, bytes)` as unsigned 32-bit FNV-1a over the ASCII tag, one zero byte, then the input bytes. Hash the six binary BSSID bytes in network order. Hash SSIDs case-sensitively as received. Use independent tags below and version this mapping as `1`.

| Input | Mapping |
|---|---|
| BSSID → pitch | `d = H("degree", BSSID) % 5`. MIDI note = `62 + [0,2,4,7,9][d] + 12*(H("oct", BSSID)%2)`. Range D4–B5, 294–988 Hz at A4 = 440 Hz. |
| BSSID → loop | Period `P = 120000 + H("period", BSSID)%360001` samples, exactly 5–20 s. First strike after `0.4 + (H("entry", BSSID)%2401)/1000` seconds of admission. Subsequent onsets add exactly `P` to the preceding deadline. Scans never restart a loop. |
| SSID → instrument | `H("family", SSID)%3` selects felt bell, pluck or breath pad. Hidden SSIDs use BSSID as fallback. Remember the last known nonempty name for that BSSID. Apply a newly resolved family on the next strike. BSSID signature `v = (H("color", BSSID)%1001)/1000` varies the recipe within a family. |
| RSSI → presence | Initialize `r` to first RSSI. At each observation, `r += (raw-r)*(1-exp(-Δt/τ))`, with elapsed seconds since the last observation and `τ=2.5 s` rising, `6 s` falling. Set `x=clamp((r+88)/48,0,1)`. Hold between observations. Ramp new audio targets over 0.8 s. |
| Presence → sound | Peak dry gain `g=10^((-36+23*x)/20)` gives −36 to −13 dBFS per unit-peak voice. One-pole low-pass cutoff `650*6^x` Hz gives 650–3,900 Hz. Post-filter reverb send `g*(0.15+0.75*(1-x)^2)` gives wet/dry input ratios of 90% far and 15% near. Even the distant reverb gets quieter as its source recedes. |
| Channel and auth | Display both. Keep register tied to BSSID. An AP moving from channel 1 to 11 retains its note, and the many APs on channel 6 can occupy either register. |
| Admission and loss | Keep up to 64 BSSIDs, eight melodic slots. Admit fresh APs at `r ≥ −88 dBm`, strongest first, ties by ascending BSSID. Fade in over 2 s. After two consecutive **completed** scans miss an AP, stop scheduling strikes and fade its dry/send inputs over 6 s. Keep the effect tail. If rediscovered during release, reverse the fade from its current value. Expire records after 30 s of confirmed absence. |
| Stealing | At capacity, a challenger must beat the weakest incumbent by ≥5 dB on two consecutive completed scans. Replace at most one occupied slot per scan. Fade the old voice over 400 ms, then reuse its slot. Fill vacant slots immediately. At table capacity, evict expired entries first, then the weakest unvoiced entry if the newcomer is stronger. |
| Tonal center | Each of the strongest three fresh APs votes D major pentatonic or B minor pentatonic by `H("home", BSSID)%2`, weighted `0.25+x`. Initial majority wins, ties choose D. Switch only after the challenger holds ≥60% of the weight for 20 s of successful observations. Crossfade the drone’s root/fifth pair over 8 s, D3/A3 ↔ B2/F♯3. Melody and reverb continue through the transition. |

**One AP** gets one recognizable loop above a quiet sustained fifth. **Forty APs** give eight loops and one drone. Set drone peak gain to `10^((-34+7*min(1,Σx_unvoiced/12))/20)` times the strongest AP’s `0.25+0.75*x`. This caps the bed at −27 dBFS. Ramp its level over 4 s. With zero APs, fade the drone over 6 s and let the room decay to silence. A failed scan holds the last scene and marks it stale.

## 2. Mono synth and output

Render **24 kHz float32 mono**, 256 samples per block, 10.67 ms per deadline. Convert once to signed 16-bit PCM. Feed one explicit M5Unified channel with `playRaw(buf,256,24000,false,1,0,false)`. Keep the speaker output configured at **48 kHz**. M5Unified handles rate conversion, ES8311 setup and I2S1. This keeps all eight musical voices and their shared reverb on one clock while preserving the board’s codec initialization. The ADV setup selects the pins and codec callback without overriding the 48 kHz speaker default. [Speaker configuration](ref/M5Unified/src/utility/Speaker_Class.hpp) (line 49) · [ADV board setup](ref/M5Unified/src/M5Unified.inl) (line 2602)

| Instrument | Unit-peak recipe |
|---|---|
| Felt bell | Two-operator sine FM, modulator at `2f`, initial index `0.55+0.45v` radians decaying with 300 ms time constant. Half-cosine attack 18 ms, exponential amplitude decay with 850 ms time constant. Fade the final 30 ms to zero at 4.5 s. |
| Soft pluck | Add sines at `f, 2f, 3f` with weights `1, 0.28, 0.10+0.10v`, normalized by their sum. Attack 12 ms. Partial decay constants 720, 210 and 110 ms. End at 3.5 s with a 30 ms fade. |
| Breath pad | Two sines at `f` and `f` raised by `2+3v` cents, weights 0.72/0.28. Half-cosine attack 800 ms, hold 1.2 s, release 2 s. The detuning produces slow mono beating. |
| Drone | Sines at root and fifth, weights 0.7/0.3. Apply ±6% amplitude movement with an 11 s sine. Send 35% to the room. |

Use a 1,024-entry interpolated sine table, phase accumulators and envelope recurrences. Compute exponentials and filter targets at control rate. Skip finished envelopes.

**Room.** At 24 kHz, feed two serial allpasses of 113 and 173 samples, coefficient 0.55, into a four-line feedback delay network of 719, 887, 1,061 and 1,279 samples. Mix feedback with a normalized 4×4 Hadamard matrix (`±0.5`). Give each line a 2.8 kHz feedback low-pass and gain `10^(-3*length/(24000*3.2))` for a nominal low-frequency RT60 of 3.2 s. Inject half the input into each line and sum outputs with signs `+ − + −` at gain 0.25 each. High-pass the return at 120 Hz. Delay storage totals 16.6 KiB in float32.

**Headroom.** Sum dry and wet at master gain 0.65. Use a 48-sample lookahead peak limiter with a −3 dBFS ceiling, gain derived from the maximum absolute sample in the lookahead window, immediate reduction and 180 ms recovery. Start the M5 speaker volume at 32/255. Measure jack level with the intended headphones. Target DSP mean ≤2.7 ms/block, p99 ≤4 ms and maximum <7 ms with eight notes, drone crossfade and room active. These are engineering budgets pending hardware measurements.

## 3. Firmware and data flow

| Owner | Responsibility |
|---|---|
| Core 0, radio worker, priority 3 | Unassociated STA. Start `WiFi.scanNetworks(true,true,true,120,0)` every 4 s start-to-start when idle. Poll `scanComplete()` every 50 ms. Passive dwell totals about 1.56 s across 13 channels before overhead. Verify the configured country channel set. Copy BSSID, SSID, RSSI, primary channel and auth into bounded storage before `scanDelete()`. Publish one complete generation with monotonic timestamp and status. |
| Core 1, scene task, priority 4 | Consume complete observations, own the AP table, ranks and tonal-center timers. Publish fixed-size voice targets through a one-element overwrite queue. Use BSSID plus slot generation to distinguish a replacement from an RSSI update. |
| Core 1, renderer, priority 6 | Read latest targets without waiting at block boundaries. Own oscillator state, fades, loop deadlines and the 64-bit sample counter. Trigger at the exact sample offset inside each block. Publish note-on IDs and sample times for the display. |
| Core 1, M5 speaker task, priority 7 | Set pinning and priority before speaker startup. Use three static PCM blocks, two library request slots and one block available to render ahead. Register `setBufferReleaseCallback` before first playback. Callback returns the exact pointer via task-notification bits. Reuse only released blocks. Retain a block on enqueue failure. Mutes ramp gains while the stream runs. [Buffer ownership contract](ref/M5Unified/src/utility/Speaker_Class.hpp) (line 120) |
| Arduino loop, core 1, priority 1 | Poll keyboard at 50 Hz, redraw changed rows at 10 Hz, aggregate serial diagnostics at 1 Hz. Keep display SPI, keyboard I²C, formatting and serial writes out of audio tasks. |

A scan can delay CPU service and increase transient heap pressure. It has no reason to change musical time. Preallocate DSP, queues and task stacks before the first scan. Keep the M5 DMA defaults of 256 frames × 8 descriptors initially. Prime playback with prepared blocks and ramp up from silence. Measure actual output latency to align screen flashes. DMA depth alone does not establish latency.

**Module boundaries.** `src/main.cpp` handles board setup and diagnostics. Use `src/Radio.h` for timestamped observations, `ScanRadio.cpp` for the producer, `Scene.h/.cpp` for identity and allocation, `Audio.h/.cpp` for sequencing and buffer ownership, `Synth.h/.cpp` for DSP, and `Ui.h/.cpp` for display and keys.

**Step 2 seam.** `Radio.h` accepts complete scan generations, individual AP RSSI observations and channel windows `{channel, listened_us, data_count, probe_count}`. One radio owner switches between discovery and hopping. Favor the two strongest occupied channels with a repeating 60/60/60 ms schedule: favorite A, favorite B, one rotating survey channel. Several RSSI updates/s are possible on busy favorites. Other channels update opportunistically. A hop window cannot declare an AP missing. The receive callback runs in the WiFi driver task. Keep only bounded metadata and counters there. [ESP-IDF WiFi driver guide](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-guides/wifi.html#wi-fi-sniffer-mode)

Estimate traffic as summed data frames divided by summed **listened seconds per channel** over 4 s. Let the busiest observed channel control a soft fifth harmonic at −46 to −34 dBFS, saturating at 100 frames/s. Any observed probe can trigger one 1.5 s breath-pad note at −36 dBFS, with a scene-wide 12 s cooldown. Store aggregate counts only.

**Step 3 seam.** Log versioned observations, controls and their applied sample positions to SD through a low-priority buffered writer. Include mapping version and initial state. Replay from sample zero through the same scene interface. Record overflow as a gap.

## 4. Listener interface

On the 240×135 display, reserve 16 px for mode, scan age and `8/40` voiced/seen count. Use eight 12 px rows for shortened SSID, distinguishable BSSID suffix, note, instrument glyph and RSSI bar. Hold row positions across scans. Pulse the sounding row for 350 ms at estimated audible onset. Use the bottom 23 px for selected AP details and freeze/mute state.

`[` / `]` adjust volume by 4, `K` cycles Auto/D/B, `1` mutes melody, `2` drone, `3` wet return. `Space` freezes the musical scene while loops and reverb continue. Unfreeze applies the latest snapshot with normal fades. `J/K` would conflict with key selection, so use `N/P` to select rows and `Enter` to audition the selected voice once at its mapped gain.

## 5. Flashable milestones and first measurements

1. **Output and clock.** Stream a continuous 440 Hz diagnostic sine. Verify pitch within 1% at the jack, click-free block boundaries and correct buffer reuse. Measure jack gain, baseline noise and output latency.
2. **Synthetic scene.** Flash fixed one-AP and 40-AP fixtures. Verify the same BSSID logs identical MIDI note and sample period after reset. Force both tonal centers and hear the bass move under a sustained, fixed melody. Stress simultaneous onsets and log limiter reduction.
3. **Live scan.** Enable scans and voice allocation. Walk toward one AP, then away. Its note should remain identifiable while its attack brightens and its level rises. Verify one missed scan preserves its slot and two misses initiate release. Check channels 12/13 where configured.
4. **UI and soak.** Run scans, display and keyboard for 30 minutes in a dense scene. Require zero audible gaps or post-prime queue starvation, render maximum <7 ms and no downward heap trend. Log minimum internal heap, largest free block during scan completion, task stack margins and callback intervals. Compare jack noise during scanning on battery and USB. If clicks occur, capture the analog output alongside queue timing to distinguish a missing PCM block from radio interference.