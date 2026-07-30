# BBQ Monitor

Two-probe barbecue monitor: pit and meat temperature, target alarms, stall
detection, and CSV logging of the whole cook.

Builds and runs on **firmware 1.4.3 / API 87.1**.

## Why the alarm is the feature

A brisket runs 8–14 hours and you are not watching the screen. So unlike the
[coffee roast app](../coffee_roast) — where a 4-minute roast means the live graph
and rate of rise are everything — here the important part is that the Flipper
gets your attention when something needs it. Alarms use the notification service,
so they are audible and haptic with an LED, not just a change on screen.

## Hardware

Two DS18B20 probes, each on its **own** GPIO pin. Powered from 3V3 — no 5 V OTG
needed, the DS18B20 runs from 2.5 V.

| Probe | Flipper pin |
| --- | --- |
| Pit | 4 (PA7) |
| Meat | 3 (PA6) |
| VDD (both) | 9 (3V3) |
| GND (both) | 8 / 11 / 18 |

Each data line needs a **4.7 kΩ pull-up to 3V3**.

### Why one probe per pin instead of a shared bus

1-Wire is a bus and both probes *could* share one pin, but then each has to be
addressed by its 64-bit ROM ID, and you'd have to work out — and re-establish
whenever probes are swapped — which ROM ID is the pit probe. One probe per pin
makes the role positional and unambiguous, and removes the ROM search entirely.

### Range limit — read this before trusting a pit reading

> [!IMPORTANT]
> **The DS18B20 stops at 125 °C.**

| Pit target | °C | DS18B20 |
| --- | --- | --- |
| 225 °F | 107 °C | fine |
| 250 °F | 121 °C | fine, near ceiling |
| 275 °F | 135 °C | **over the limit** |
| 300 °F | 149 °C | **over the limit** |

Meat internal temperature never exceeds ~95 °C, so the meat probe is always fine.
The **pit** probe is only adequate if you cook at 250 °F or below.

The app does not hide this: readings from 118 °C up are flagged `MAX` on screen,
and the pit-max target won't set above 125 °C. If you run hotter, the pit probe
needs a K-type + MAX31855 instead — see the
[coffee roast app](../coffee_roast) for that driver.

## Controls

| Key | Action |
| --- | --- |
| OK | Start / stop cook |
| OK (hold) | Targets screen |
| → | Silence active alarm |
| Back | Exit (only when idle) |
| Back (hold) | Exit always |

Short Back won't end a running cook — that needs a hold, so 12 hours can't be
lost to the device being fumbled in a pocket.

On the targets screen: ↑↓ pick a field, ←→ adjust, Back to return.

## Alarms

| Alarm | Fires when |
| --- | --- |
| `MEAT READY` | Meat probe reaches the target (default 93 °C) |
| `PIT LOW` | Pit drops below the window (default 105 °C) |
| `PIT HIGH` | Pit rises above the window (default 121 °C) |
| `PROBE FAULT` | Either probe stops responding or fails CRC |

An active alarm inverts the status bar so it reads from across a yard, and
re-alerts every 30 s until silenced.

**Silencing is per-condition and self-rearming.** Silencing `PIT LOW` clears the
latch as soon as the pit recovers, so if it drops again later you get alerted
again. A silence can't permanently mask a recurring problem.

`PROBE FAULT` alarms rather than sitting quietly on screen — a probe falling out
at 3 a.m. is exactly when you need to know.

## Stall detection

The status bar shows `STALL` when the meat temperature has moved less than 1 °C
over the last 30 minutes while sitting in the 60–85 °C band — the plateau where
evaporative cooling stalls the meat for hours. That's the signal to wrap, and
knowing you're in it is the difference between waiting and panicking.

## Graph

Pit is drawn as a **solid line**, meat as **dots** — the only reliable way to
distinguish two series on a 1-bit display. Fixed scale 0–140 °C so both fit
without rescaling.

The buffer holds 720 points. When it fills, it decimates in place and halves the
resolution: 60 s per point for the first 12 hours, then 120 s, and so on. So an
arbitrarily long cook always shows in full rather than losing its beginning, in
fixed memory.

## Logging

Each cook writes `/ext/apps_data/bbq/cook_NNN.csv`:

```csv
t_seconds,pit_c,meat_c,event
0,24.50,23.75,
...
7200,110.25,71.00,
10800,109.50,71.50,
...
28800,112.00,93.25,MEAT READY
28805,112.00,93.50,END
```

A faulted probe logs an **empty cell**, not `0`, so a spreadsheet reads it as a
gap rather than plotting a plunge to freezing. Logging is best-effort — if the
file can't be created the cook continues.

## Practical notes

- **Power.** A 12-hour cook with the screen on will outlast the internal battery.
  Plan on a USB power bank.
- **Probe placement.** Pit probe at grate level near the meat, not near the
  firebox — you want the air the meat is in. Meat probe in the thickest part,
  avoiding bone and fat pockets.
- **Sampling is every 5 s**, which is far more than a cook needs but keeps the
  display responsive; a 12-bit DS18B20 conversion takes 750 ms and is done in a
  separate phase so it never blocks input.

## Common targets

| Cut | Internal |
| --- | --- |
| Brisket / pork shoulder (pulled) | 92–96 °C (198–205 °F) |
| Pork ribs | 88–93 °C (190–200 °F) |
| Chicken (thigh) | 74 °C (165 °F) |
| Beef steak (medium rare) | 54–57 °C (130–135 °F) |

Set units to °F on the targets screen if you prefer; values are stored in °C and
converted for display.

## Build

```bash
ufbt          # -> dist/bbq.fap
ufbt launch   # build, install, run
```

## Still open

- Targets aren't persisted across launches — they reset to defaults each time.
- No predicted finish time from the current rate of rise.
- No on-device review of past cooks; pull the CSVs off the SD card.
