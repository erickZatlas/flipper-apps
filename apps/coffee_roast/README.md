# Coffee Roasting Temperature Dashboard — Flipper Zero

A Flipper Zero application that samples temperature once per second and displays a live
roast dashboard: elapsed timer, current reading, and a scrolling line graph of recent
history.

Built for monitoring coffee roast curves (including in a modified popcorn machine), but
it's a general-purpose temperature logger.

![build](https://github.com/erickZatlas/flipper-coffee-roast/actions/workflows/build.yml/badge.svg)

## Status

Builds and runs on **firmware 1.4.3 / API 87.1**, verified on hardware.

This is a working prototype, not a finished instrument. The sensor path currently
implemented is **DS18B20 (1-Wire)**, which tops out at **125 °C** — well below roast
temperatures (~200–230 °C). The K-type thermocouple path that makes it actually useful
for roasting is not written yet; see [Roadmap](#roadmap).

## Hardware

### Currently implemented — DS18B20 (1-Wire)

| Signal | Flipper pin |
| --- | --- |
| Data | 17 (`gpio_ibutton`) |
| VCC | 1 (5 V, enabled via OTG) |
| GND | 8/11/18 |

Change `THERMO_GPIO_PIN` to use a different pin. Valid choices: `gpio_ext_pc0`,
`gpio_ext_pc1`, `gpio_ext_pc3`, `gpio_ext_pb2`, `gpio_ext_pb3`, `gpio_ext_pa4`,
`gpio_ext_pa6`, `gpio_ext_pa7`, `gpio_ibutton`.

### Planned — K-type thermocouple + MAX31855 (SPI)

> [!WARNING]
> The current code calls `power_enable_otg(..., true)`, which puts **5 V on pin 1**.
> That's safe for the DS18B20, which is 5 V-tolerant. The **MAX31855 is not** — it is a
> strictly 3.0–3.6 V part. Powering a bare MAX31855 from 5 V will destroy it.
>
> For the thermocouple build, power from **3V3 (pin 9)** and remove the
> `power_enable_otg` calls. Flipper GPIO is 3.3 V, so no level shifting is needed.
>
> Adafruit's MAX31855 breakout includes a 3.3 V regulator and is 5 V-safe; bare modules
> usually are not. Check yours before wiring.

A K-type thermocouple reads to ~1260 °C, which covers roasting with plenty of headroom.
The MAX31855 amplifies the thermocouple's millivolt output, performs cold-junction
compensation, and exposes a digital reading over SPI.

## Build

Requires [ufbt](https://github.com/flipperdevices/flipperzero-ufbt):

```bash
pipx install ufbt
ufbt                # build -> dist/coffee_roast.fap
ufbt launch         # build, install to /ext/apps/Examples/, and run
ufbt cli            # attach to the Flipper serial console
```

`ufbt` fetches the SDK matching your firmware channel, so build against the release
channel if your Flipper is on a release build.

## Controls

| Key | Action |
| --- | --- |
| Back | Exit |

## Known limitations

These are real and worth understanding before relying on the output:

- **The graph only retains ~2 minutes.** `MAX_RECORDS` is 120 at 1 sample/second, while a
  roast runs 10–15 minutes. Older samples are discarded and nothing is persisted, so you
  cannot review or compare a full roast curve.
- **No fault detection.** The DS18B20 path reports CRC failures as "no device", but there
  is no thermocouple fault handling (open circuit, short to GND, short to VCC). A probe
  that works loose mid-roast will read a plausible-looking temperature rather than an error.
- **`free(context)` is missing** in the teardown path, leaking ~540 bytes per launch.
- **Unsynchronised sample buffer.** The reader thread writes `temperature_records` /
  `record_count` while the GUI draw callback reads them, with no mutex. The array is fixed
  size and the count is monotonic, so this cannot read out of bounds — it shows up as a
  transient graph glitch, not a crash. A mutex or a snapshot would make it correct.
- **Autoscaling amplifies noise.** The graph scales to the min/max of the visible window,
  so early-roast sensor jitter gets stretched to full height. A fixed 0–250 °C scale reads
  better for roasting.

## Roadmap

- [ ] MAX31855 SPI driver — 32-bit read, 14-bit signed temperature at 0.25 °C/LSB, plus
      decoding the open-circuit / SCG / SCV fault bits
- [ ] Larger history buffer with decimation, sized for a full roast
- [ ] CSV logging to `/ext` so roast curves can be reviewed and compared
- [ ] Fixed-scale graph option with axis labels
- [ ] First-crack / milestone markers

## API notes

Adapted from `example_thermo` in the Flipper Zero firmware tree. Two changes were needed
to build against API 87 (firmware 1.4.3), for anyone porting older Flipper example code:

| Old | New | Why |
| --- | --- | --- |
| `canvas_draw_rect(...)` | `canvas_draw_frame(...)` | `canvas_draw_rect` was removed. Note gcc suggests `canvas_draw_rbox`, which is a *filled, rounded* box — not equivalent. |
| `snprintf(..., temp)` | `snprintf(..., (double)temp)` | The firmware builds with `-Werror=double-promotion`, so implicit `float`→`double` promotion in varargs is an error. |

## License

GPL-3.0. Derived from
[flipperzero-firmware](https://github.com/flipperdevices/flipperzero-firmware), which is
GPL-3.0 licensed.
