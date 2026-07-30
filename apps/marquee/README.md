# Marquee

Scrolling marquee message for the Flipper Zero.

## Controls

| Key | Action |
| --- | --- |
| ↑ / ↓ | Toggle **crisp** ↔ **smooth** scrolling |
| ← → | Speed 1–8 |
| OK | Pause / resume |
| Back | Exit |

## Why there are two scroll modes

The Flipper's screen is a passive-matrix STN LCD with slow pixel response, so it
smears when content changes faster than the pixels can settle. Two consequences
shaped this app:

- **Moving 1 px very often is the worst case, not the smoothest.** The pixels
  along the text edges never settle, so everything blurs. Moving a larger step
  less often *at the same average velocity* looks markedly sharper.
  `MarqueeModeCrisp` (6 px steps, proportionally longer interval) is the default;
  `MarqueeModeSmooth` (1 px) is kept so the two can be compared on hardware.
  Both modes scroll at the same velocity for a given speed setting, so it's a
  fair A/B.
- **Frames are only pushed when the image actually changed.** Redrawing
  identical content at 30 Hz gives the panel no chance to settle and reads as
  shimmer — including while paused.

## Known limitations

- The message is a compile-time constant (`MARQUEE_TEXT`), so changing it needs a
  rebuild. An on-device text-entry screen would fix this.
- Stock firmware has no large *letter* font — `FontBigNumbers` is digits only —
  so `FontPrimary` is as large as the text goes without a custom scaled renderer.

## Build

```bash
ufbt          # -> dist/marquee.fap
ufbt launch   # build, install, run
```
