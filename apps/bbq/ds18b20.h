/**
 * @file ds18b20.h
 * @brief DS18B20 1-Wire temperature probe, one probe per GPIO pin.
 *
 * Each instance owns its own 1-Wire bus with a single device on it, addressed
 * with SKIP_ROM. Two probes therefore mean two pins rather than one shared bus.
 *
 * That's deliberate. Sharing a bus would require a ROM search and then a mapping
 * from 64-bit ROM ID to "this is the pit probe" — which the user has to
 * establish and re-establish whenever probes are swapped. One probe per pin
 * makes the role positional and unambiguous, and removes the search entirely.
 *
 * WIRING (per probe), powered from 3V3 — no 5 V OTG needed, the DS18B20 runs
 * from 2.5 V:
 *
 *   VDD  -> pin 9  (3V3)
 *   GND  -> pin 8 / 11 / 18
 *   DQ   -> its own GPIO pin, with a 4.7k pull-up to 3V3
 *
 * RANGE LIMIT: the DS18B20 tops out at +125 C. That covers any meat internal
 * temperature and a pit at 225-250 F (107-121 C), but NOT 275 F (135 C) or
 * hotter. Callers should treat readings near the ceiling as suspect; see
 * DS18B20_MAX_CELSIUS.
 */

#pragma once

#include <furi.h>
#include <furi_hal_gpio.h>

/** Datasheet maximum. Readings at or above this are at the sensor's ceiling. */
#define DS18B20_MAX_CELSIUS 125.0f

/** Warn below the hard ceiling, so the user sees it coming. */
#define DS18B20_WARN_CELSIUS 118.0f

typedef enum {
    Ds18b20FaultNoDevice = 1 << 0, /**< Bus reset found nobody. */
    Ds18b20FaultCrc = 1 << 1, /**< Scratchpad CRC never matched. */
} Ds18b20Fault;

typedef struct {
    float celsius;
    uint8_t faults; /**< Bitmask of Ds18b20Fault; 0 when healthy. */
    bool valid;
    bool at_range_limit; /**< Reading is near/at the sensor's 125 C ceiling. */
} Ds18b20Reading;

typedef struct Ds18b20 Ds18b20;

Ds18b20* ds18b20_alloc(const GpioPin* pin);
void ds18b20_free(Ds18b20* dev);

/** Powers up the bus. Call before requesting conversions. */
void ds18b20_start(Ds18b20* dev);
void ds18b20_stop(Ds18b20* dev);

/**
 * Kicks off a temperature conversion. A 12-bit conversion takes up to 750 ms, so
 * wait at least that long before calling ds18b20_read().
 *
 * @return false if no device answered the bus reset.
 */
bool ds18b20_request(Ds18b20* dev);

/** Reads the result of the last requested conversion. */
bool ds18b20_read(Ds18b20* dev, Ds18b20Reading* out);

/** @return a short description of the first fault set, or NULL if healthy. */
const char* ds18b20_fault_text(uint8_t faults);
