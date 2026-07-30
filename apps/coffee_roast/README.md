# Coffee Roast

Roast monitor for a popcorn-popper coffee roaster. Samples a K-type thermocouple
at 4 Hz and shows temperature, rate of rise, development time ratio, and a live
roast curve — then logs the whole roast to CSV so you can repeat it.

Builds and runs on **firmware 1.4.3 / API 87.1**.

## Why a thermocouple and not a DS18B20

An air-popper roast, per
[The Captain's Coffee guide](https://thecaptainscoffee.com/pages/roasting-coffee-in-a-popcorn-popper):

| Stage | Time | Temperature |
| --- | --- | --- |
| Drying | ~1 min | mid-200s °F (~120 °C) |
| First crack | 2.5–3 min | 360–370 °F (182–188 °C) |
| Second crack | ~4 min | 420–430 °F (216–221 °C) |

A DS18B20 tops out at **125 °C** — it saturates during the *drying phase*, before
anything interesting happens. It is not marginal for coffee roasting, it is
unusable. A K-type thermocouple reads to ~1260 °C.

## Hardware

MAX31855 K-type thermocouple amplifier on the external SPI bus.

| MAX31855 | Flipper pin |
| --- | --- |
| VIN | **9 (3V3)** |
| GND | 8 / 11 / 18 |
| SCK | 5 (PB3) |
| SO / MISO | 3 (PA6) |
| CS | 2 (PA4) |

> [!WARNING]
> **Power from 3V3 (pin 9), never 5 V OTG (pin 1).** The MAX31855 is a strictly
> 3.0–3.6 V part; 5 V will destroy a bare module. Adafruit's breakout has a
> regulator and is 5 V-safe, most bare modules are not. Flipper GPIO is 3.3 V, so
> no level shifting is needed. This app does not enable OTG.

> [!IMPORTANT]
> **Keep the MAX31855 board at ambient temperature.** It cold-junction
> compensates against its own die, so mounting it in the popper's exhaust skews
> every reading. Only the thermocouple goes near the heat.

### Probe choice matters more than you'd think

Use a **fine-gauge (26–30 AWG) exposed-junction** or ~1 mm sheathed K-type. The
whole roast is 4–5 minutes and second crack lands only 60–90 s after first
crack; a chunky 3 mm sheathed probe lags 10–20 s and will show you first crack
when you're already into second.

Placement for a side-vent air popper: through the chaff lid into the **fluidized
bean stream**, clear of the chamber wall and the element — wall temperature reads
far hotter than the beans.

## Controls

| Key | Action |
| --- | --- |
| OK | Start roast → mark **first crack** → mark **second crack** |
| → | Drop (finish roast) |
| Back (hold) | Exit |

Short Back is deliberately inert while roasting — four minutes is too short to
recover from fumbling out of the app.

## Reading the screen

```
 2:47                      RoR +14.2
 218.5C                  FC+0:32 14%
 +--------------------------------+
 |                          ......|   <- dotted lines at 182 C and 216 C
 |                     .....      |
 |            .........           |
 +--------------------------------+
```

- **RoR** — rate of rise in °C/min over a trailing 30 s window, not
  sample-to-sample, which would be dominated by sensor noise. Roasting is managed
  by keeping RoR declining smoothly.
- **FC+m:ss and %** — time since first crack, and **development time ratio** (the
  share of the roast after first crack). DTR is what makes a drop repeatable
  across batches.
- **Graph** — fixed scale 50–240 °C with dotted reference lines at the two crack
  temperatures. Fixed rather than autoscaled: autoscaling stretches early-roast
  jitter to full height. The series is strided so a full 12-minute roast always
  fits the plot width.

Cracks are marked **by button, not by threshold** — you hear the crack, and bean
mass and airflow shift the temperatures between batches, so a threshold would
fire at the wrong moment.

## Fault handling

If the thermocouple goes open-circuit, shorts to GND or VCC, or isn't connected,
the display shows `! FAULT` with the reason **instead of a temperature**, and the
faulted sample never enters the series, the graph, or the roast curve.

This is deliberate: a probe working loose mid-roast has to read as an error. The
failure mode to avoid is a plausible-looking number that quietly ruins a batch.

"No sensor - check wiring" is distinguished from a real probe fault — an
undriven MISO line reads as all-zeros or all-ones, which means no device rather
than a bad thermocouple.

## Logging

Each roast writes `/ext/apps_data/coffee_roast/roast_NNN.csv`:

```csv
t_seconds,bean_c,internal_c,ror_c_per_min,event
0.25,24.50,23.75,0.00,
...
165.00,183.25,26.50,14.80,FIRST_CRACK
...
268.50,219.75,27.00,9.20,DROP
```

Events recorded: `FIRST_CRACK`, `SECOND_CRACK`, `DROP`, `FAULT`. Logging is
best-effort — if the file can't be created the roast continues and the Done
screen says so.

## Roast levels

From the guide, by where you stop:

| Level | Stop at |
| --- | --- |
| Full City | early into second crack |
| Full City+ | a little further in |
| Vienna | rolling second crack ("machine gun" pops) |
| French | seconds beyond Vienna |

Batch size 3–4 oz (85–113 g), best results at 3 oz. Beans keep roasting after you
stop, so cool them fast.

## Safety

- **Don't remove the popper's thermal fuse.** It's the only protection against
  the element running away on a ~1400 W appliance full of flammable chaff. The
  guide correctly recommends no modifications.
- **Let the popper cool fully between batches** — they aren't designed for
  repeated high-heat cycles and you'll cook the motor or element.
- **Never run it unattended**, and roast outside: chaff goes everywhere and
  second-crack smoke is substantial.
- Keep the Flipper itself out of the hot exhaust; only the thermocouple wire
  belongs near heat.

## Build

```bash
ufbt          # -> dist/coffee_roast.fap
ufbt launch   # build, install, run
```

## Still open

- No audible/haptic alarm on reaching a reference temperature. The Flipper has a
  speaker, vibration motor and LED; worth wiring up for the drying-phase and
  first-crack windows.
- Stall/plateau detection.
- No on-device review of past roasts — pull the CSVs off the SD card.
