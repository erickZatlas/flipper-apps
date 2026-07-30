# TV D-Pad Remote

Maps the Flipper's physical D-pad straight through to a TV's navigation buttons.

The stock infrared app presents a saved remote as a *scrolling list* — to press
"Up" you scroll to the "Up" entry and hit OK, then scroll again. That's unusable
for navigating a TV menu. This app binds the hardware keys directly, so
navigation is one press per action.

Brand-agnostic: it reads any saved `.ir` remote and binds buttons by name.
No IR codes are compiled in.

## Setup

You need a `.ir` remote for your TV in `/ext/infrared`. Either:

- **Learn it** (best fidelity, works for any TV): on the device,
  **Infrared → Learn New Remote**, then capture each button off your physical
  remote into a single remote file; or
- **Drop in a file** from the community IR database for your brand and model.

Then launch the app and pick your remote from the list.

Button names are matched case-insensitively, ignoring spaces, underscores and
hyphens, against these aliases:

| Logical button | Accepted names |
| --- | --- |
| Up / Down / Left / Right | `Up`, `Nav_Up`, `Cursor_Up`, `Arrow_Up` (and equivalents) |
| OK | `Ok`, `Enter`, `Select`, `Nav_Enter` |
| Back | `Back`, `Return`, `Exit`, `Prev` |
| Vol + / − | `Vol+`, `Vol_up`, `Volume_up` |
| Ch + / − | `Ch+`, `Ch_up`, `Channel_up` |
| Mute | `Mute`, `Silence` |
| Menu | `Menu`, `Settings` |
| Source | `Source`, `Input`, `TV/AV`, `AV` |
| Home | `Home`, `Smart_Hub`, `Hub` |
| Power | `Power`, `Pwr`, `Power_Toggle`, `On_Off` |

A partial file is fine. Unbound buttons render as `-Name-` so gaps are visible
at a glance.

## Controls

Three pages put 15 TV buttons on 5 physical keys. **Hold OK** cycles pages.

| Page | ↑ | ↓ | ← | → | OK |
| --- | --- | --- | --- | --- | --- |
| **Nav** | Up | Down | Left | Right | Enter |
| **Vol/Ch** | Vol + | Vol − | Ch − | Ch + | Mute |
| **System** | Menu | Source | Back | Home | Power |

**Short Back** sends the TV's own Back — you need that constantly while
navigating. **Hold Back** exits the app.

## Why this can't be a zero-setup universal remote

The stock universal remote brute-forces every known code until the TV reacts.
That works for Power and Volume: you press once, accept a second or two of
blasting, and codes your TV doesn't recognise are ignored.

Navigation breaks that model twice over. A menu cursor needs sub-100ms response,
not seconds of blasting. And because many brands share the NEC protocol at
differing addresses, spraying hundreds of candidate "Up" codes risks the TV
acting on an unrelated command — changing input or powering off mid-navigation.

So the brand is selected once, up front, exactly as every real universal remote
has always done.

## Implementation note

The obvious API for this — `infrared_signal_read()` / `infrared_signal_transmit()`
— is present in the SDK headers but **disabled for external apps**. It compiles,
then fails at link with `Symbols not resolved using firmware's API`. Only
`infrared_send` / `infrared_send_raw_ext` are exported.

So this app parses `.ir` files itself with `FlipperFormat`, handling both block
types: `parsed` (protocol, address, command — converted from the little-endian
byte arrays the format stores, repeated per
`infrared_get_protocol_min_repeat_count` since some protocols won't register on a
single shot) and `raw` (timings, frequency, duty cycle; capped at 512 entries).

## Build

```bash
ufbt          # -> dist/tv_remote.fap
ufbt launch   # build, install, run
```
