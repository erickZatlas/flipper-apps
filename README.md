# Flipper Zero apps

A collection of Flipper Zero applications (FAPs), built with
[ufbt](https://github.com/flipperdevices/flipperzero-ufbt).

All apps build and run against **firmware 1.4.3 / API 87.1**, verified on hardware.

[![Build FAPs](https://github.com/erickZatlas/flipper-apps/actions/workflows/build.yml/badge.svg)](https://github.com/erickZatlas/flipper-apps/actions/workflows/build.yml)

## Apps

| App | What it does | Status |
| --- | --- | --- |
| [`bbq`](apps/bbq) | Two-probe barbecue monitor — target alarms, stall detection, CSV logging | Working, needs DS18B20 probes |
| [`coffee_roast`](apps/coffee_roast) | Popcorn-popper roast monitor — K-type probe, rate of rise, development time ratio, CSV logging | Working, needs a MAX31855 |
| [`marquee`](apps/marquee) | Scrolling marquee message, tuned for this LCD's slow pixel response | Working |
| [`tv_remote`](apps/tv_remote) | Maps the Flipper's D-pad to any TV's navigation buttons via a saved `.ir` remote | Working, needs a learned remote |

## Build

Each app is an independent ufbt project. Build from its own directory:

```bash
pipx install ufbt

cd apps/tv_remote
ufbt              # build -> dist/tv_remote.fap
ufbt launch       # build, install to the device, and run it
ufbt cli          # attach to the Flipper serial console
```

`ufbt` fetches the SDK matching your firmware channel, so build against the
release channel if your Flipper runs a release build. CI builds every app
against both `release` and `dev` so an API bump that breaks something surfaces
there rather than on the device.

## Repository layout

```
apps/<name>/          one ufbt project per app
  application.fam     app manifest
  <name>.c            source
  README.md           per-app docs
.github/workflows/    matrix build over every app x SDK channel
```

The repo root doubles as a local Flipper workspace. `tools/` (qFlipper),
`firmware/` (update packages), `backup/` (internal-memory dumps from the device)
and `update.log` all live here but are **git-ignored** — device state and
third-party blobs are deliberately kept out of version control.

## Notes for anyone porting Flipper code

Two things cost me time and aren't obvious from the SDK headers:

- **`canvas_draw_rect` was removed** around API 87. The replacement is
  `canvas_draw_frame` (unfilled rectangle). gcc suggests `canvas_draw_rbox`,
  which is a *filled, rounded* box — not equivalent.
- **The firmware builds with `-Werror=double-promotion`**, so passing a `float`
  through `snprintf` varargs is a hard error. Cast to `(double)`.
- **Some API functions are exported but disabled for external apps.** Every
  `infrared_signal_*` helper is present in the SDK headers yet unavailable to
  FAPs — you only find out at link time, via
  `Symbols not resolved using firmware's API`. Check
  `sdk_headers/f7_sdk/targets/f7/api_symbols.csv`: a `-` in the second column
  means unavailable. `infrared_send` / `infrared_send_raw_ext` are the exported
  alternatives.

## License

GPL-3.0. Code adapted from
[flipperzero-firmware](https://github.com/flipperdevices/flipperzero-firmware),
which is GPL-3.0 licensed.
