# Aura Edge

**Ambient light that listens to your music.** A soft, music-reactive glow around the edges of your Windows screen, with 24 aesthetic effects. It reacts to whatever is playing: Spotify, YouTube, games, any player.

![Aura Edge launch film](media/aura-edge-launch.gif)

▶ **[Watch the 30 s launch film (1080p, with sound)](media/aura-edge-launch-1080p.mp4)**

Every light in the film is rendered by the app's own shader, driven by the soundtrack. The soundtrack itself is original and made in code ([`launch/score.py`](launch/score.py)).

## Download

Get `AuraEdge.exe` from the [Releases](../../releases) page. It's one 360 KB file with no installer. Run it, and it lives in the tray (bottom-right).

Windows 10 or 11, any GPU with DirectX 10 or newer.

- **Left- or right-click the tray icon** for the full menu.
- **Middle-click it** for the next effect.
- Clicks always go through the glow.

## Effects (24)

| Mood | Effects |
|---|---|
| Cozy | Lo-fi Breath, Ember Hearth, Candlelight, Golden Hour, Heartbeat, Zen Focus |
| Dreamy | Aurora Drift, Northern Lights, Velvet Night, Liquid Silk, Ocean Tide, Liquid Plasma, Deep Space |
| Sparkle | Starlight, Fireflies, Rainy Window, Spark Rush, Comet Chase, Corner Bloom |
| Energy | Neon Pulse, Bass Shockwave, Thunder, Euphoria |
| Spatial / Dolby | Surround Stage |

New in v3:

- **Heartbeat:** a lub-dub thump on every kick, and a pressure ring that rolls inward.
- **Thunder:** rolling storm clouds, forked lightning, clouds lit up by each strike, and a violet afterglow.
- **New effects:** Northern Lights, Velvet Night, Golden Hour, Fireflies, Rainy Window, Liquid Silk, Candlelight, Euphoria and Deep Space.
- **Removed:** Glitch Storm, Rainbow Flow and Spectrum Edge, which were too loud for an aesthetic glow.
- **No seams:** every effect now flows round the whole screen with no seam.

## Menu

| Menu | What's in it |
|---|---|
| Effect | All 24 effects, grouped by mood |
| Colours | Match the effect, endless random harmony, or 21 palettes; when to change colours; colour strength |
| Auto DJ | Switches effects on drops and new songs; choose the pool (Everything, Cozy, Chill, Energy, Sparkle); Showcase tour |
| Surprise me / New colours | One click for a random effect or new colours |
| Look | Brightness, thickness, softness, motion speed, corners, which edges |
| Sound | Sensitivity, Surround / Dolby amount, what to do when silent |
| System | All monitors, hide in full-screen, gentle mode (no fast flashing), quality, frame rate, start with Windows |

## Hotkeys

| Keys | Action |
|---|---|
| Ctrl+Alt+G | Glow on / off |
| Ctrl+Alt+→ / ← | Next / previous effect |
| Ctrl+Alt+↑ / ↓ | Brighter / dimmer |
| Ctrl+Alt+PgUp / PgDn | Thicker / thinner |
| Ctrl+Alt+P | New colours |
| Ctrl+Alt+R | Surprise me |
| Ctrl+Alt+D | Auto DJ on / off |

## Dolby / surround

- **Speakers (5.1, 7.1, Dolby Atmos 7.1.4):** each speaker lights its own edge. Height speakers light the top, the sub and rear speakers light the bottom.
- **Atmos for Headphones:** Windows reports this as stereo, so the top follows the highs and the bottom follows the bass.

## Measured on this PC (1920×1080, 8 cores)

| Check | Result |
|---|---|
| CPU with music | 0.54 % |
| CPU when silent ("Dim breathing" setting) | 0.26 % |
| RAM | 20 MB private |

## Files and testing

- Settings are saved in `%APPDATA%\AuraEdge\settings.ini`.
- `python qa/gen_assets.py` makes the test music and screens. Then `python qa/sheet3.py sheet|stats|video` renders every effect with the app's own GPU shader: `AuraEdge.exe --render <wav> <effect> <seconds> <w> <h> <fps> <from> [stats]`.
- `python launch/score.py`, then `python launch/make.py`, rebuilds the launch film.

## License

MIT

## Build

Run `build.bat`. It needs WinLibs MinGW (`winget install BrechtSanders.WinLibs.POSIX.UCRT`).
