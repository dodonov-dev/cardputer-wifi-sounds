# cardputer-wifi-sounds

Turns the WiFi around you into music on an M5Stack **Cardputer ADV**. Every access point gets a fixed note, instrument
and loop period; its signal strength sets how present it sounds. Walk around and the mix changes.

Up to 8 access points sound at once, over a drone. All notes come from one pentatonic scale, so any combination is
consonant.

## Keys

| Key | Action |
|---|---|
| `[` `]` | Volume down / up |
| `o` | Output profile: Headphones ↔ Speaker (each keeps its own volume) |
| `k` | Tonal center: Minor → Major → Auto |
| `1` `2` `3` | Mute melody / drone / reverb |
| `Space` | Freeze the scene (it keeps playing, scans are ignored) |
| `;` `.` | Select row up / down |
| `Enter` | Play the selected voice once |
| `t` | Live ↔ test mode (synthetic scenes) |

The speaker switches off by itself when headphones are plugged in. `o` only adapts level and drone octave to the output;
it starts on Headphones.

Test mode only: `a` 440 Hz sine, `b` one voice, `c` eight voices, `d` stress, `s` sweep slot 0, `i` next instrument on
slot 0, `r` release / return / reuse slot 0.

The same characters work over USB serial (`p` = Enter), plus `w` dump the scene table, `l` log notes, `z` reset stats,
`?` help.

## Screen

- **Top line**: tonal center (`Bm` minor, `D` major, `A:Bm` / `A:D` auto and what it picked), age of the last scan (`!` and orange = last scan failed), voiced/seen access points,
  output and volume.
- **Rows 0–7**: name, last two MAC bytes, note, instrument (● bell, ▲ pluck, ▬ pad), signal bar, dBm. A row flashes
  green when its note sounds; grey rows are fading out; the cyan mark is the selection.
- **Bottom**: selected access point (channel, security, signal) and state flags: `FRZ` frozen, `M` `D` `W` muted
  melody / drone / reverb.

## Build and flash

Needs [PlatformIO](https://platformio.org/).

```
pio run                 # build
tools/flash.sh --full   # first flash, over the stock firmware
tools/flash.sh          # later updates (app only)
tools/host_test.sh      # scene logic tests on the host
```

The flash scripts assume WSL with the board on a Windows COM port; see `CLAUDE.md` for details. How the sound mapping
works: `DESIGN.md`. Hardware notes: `HARDWARE.md`.
