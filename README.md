# cardputer-wifi-sounds

Turns the WiFi around you into music on an M5Stack **Cardputer ADV**. Every access point gets a fixed note, instrument
and loop period; its signal strength sets how present it sounds. Walk around and the mix changes.

Up to 8 access points sound at once, over a deep drone in D major, in a long reverb. All notes come from one
pentatonic scale, so any combination is consonant.

## Controls

Press `m`, `Tab` or the G0 button for the settings menu. It works like a monitor's on-screen menu: pages on the left
(Sound, Scene, Test, Device), the page's settings on the right. The music keeps playing while it is open.

| Key | In the menu |
|---|---|
| `;` `.` | Up / down. Past the end of a page it continues on the next one |
| `,` `/` | Change the selected value |
| `Enter` | Switch on/off, take the next option, or run |
| `Tab` | Next page |
| `` ` `` (Esc), `Backspace`, `m` | Close. It also closes after 30 s without a key |

Every setting has a direct key too, shown at the right of its menu row. Direct keys work with the menu open or closed;
on the main screen the bottom lines confirm the change for a moment.

| Key | Action |
|---|---|
| `[` `]` | Volume down / up in 2 % steps (hold to repeat) |
| `o` | Output profile: Headphones ↔ Speaker (each keeps its own volume) |
| `1` `2` `3` | Mute melody / drone / reverb |
| `k` | Tonal center: Major (default) → Auto → Minor |
| `Space` | Freeze the scene (it keeps playing, scans are ignored) |
| `;` `.` | Select row up / down |
| `Enter` | Play the selected voice once |
| `-` `=` | Screen brightness down / up |
| `t` | Live ↔ test mode (synthetic scenes) |

The speaker switches off by itself when headphones are plugged in. `o` only adapts level and drone octave to the output;
it starts on Headphones at 25 % (Speaker: 65 %). Volume is linear in dB (each 2 % step is 1.2 dB) and 100 % is as
loud as the board gets: above 80 % the sound is pushed into the limiter, so the loudest notes get slightly compressed.
Settings are not saved: every start begins with the defaults.

Test mode only: `a` 440 Hz sine, `b` one voice, `c` eight voices, `d` stress, `s` sweep slot 0, `i` next instrument on
slot 0, `r` release / return / reuse slot 0.

The same characters work over USB serial (`p` = Enter), plus `w` dump the scene table, `l` log notes, `z` reset stats,
`?` help.

## Screen

- **Top line**: tonal center (`Bm` minor, `D` major, `A:Bm` / `A:D` auto and what it picked), age of the last scan (`!` and orange = last scan failed), voiced/seen access points,
  output (`HP` / `SPK`) with its volume as a bar and percentage, battery.
- **Rows 0–7**: name, last two MAC bytes, note, instrument (● bell, ▲ pluck, ▬ pad), signal bar, dBm. A row flashes
  green when its note sounds; grey rows are fading out; the cyan mark is the selection.
- **Bottom**: selected access point (channel, security, signal) and state flags: `FRZ` frozen, `M` `D` `W` muted
  melody / drone / reverb. After a direct key it shows the change instead, for volume and brightness as a large bar.

## Build and flash

Needs [PlatformIO](https://platformio.org/).

```
pio run                 # build
tools/flash.sh --full   # first flash, over the stock firmware
tools/flash.sh          # later updates (app only)
tools/host_test.sh      # scene logic and menu tests on the host
tools/ui_preview.sh     # render the screens to PNG on the host (no board)
```

The flash scripts assume WSL with the board on a Windows COM port; see `CLAUDE.md` for details. How the sound mapping
works: `DESIGN.md`. Hardware notes: `HARDWARE.md`.
