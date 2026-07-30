/**
 * @file max31855.h
 * @brief MAX31855 K-type thermocouple-to-digital converter, over the Flipper's
 *        external SPI bus.
 *
 * Read-only device: it continuously converts and you clock 32 bits out. No
 * registers to write, no commands to send.
 *
 * WIRING — the MAX31855 is a 3.0-3.6 V part. Power it from the Flipper's 3V3
 * (pin 9), NOT from 5 V OTG on pin 1. Flipper GPIO is 3.3 V so no level shifting
 * is needed. Bare modules are not 5 V tolerant; some breakouts (e.g. Adafruit's)
 * add a regulator and are.
 *
 *   MAX31855   Flipper pin
 *   VIN        9   (3V3)
 *   GND        8/11/18
 *   SCK        5   (PB3)
 *   SO/MISO    3   (PA6)
 *   CS         2   (PA4)
 *
 * The chip cold-junction compensates against its own die temperature, so the
 * BOARD must sit at ambient. Only the thermocouple goes near the heat.
 */

#pragma once

#include <furi.h>

/** Fault bits. Any non-zero value means the temperature reading is not usable. */
typedef enum {
    Max31855FaultOpenCircuit = 1 << 0, /**< Thermocouple not connected / broken. */
    Max31855FaultShortToGnd = 1 << 1,
    Max31855FaultShortToVcc = 1 << 2,
    Max31855FaultNoResponse = 1 << 3, /**< SPI failed, or nothing on the bus. */
} Max31855Fault;

typedef struct {
    float thermocouple_celsius; /**< Hot-junction (probe) temperature. */
    float internal_celsius; /**< Cold-junction (chip die) temperature. */
    uint8_t faults; /**< Bitmask of Max31855Fault; 0 when healthy. */
    bool valid; /**< True only when faults == 0. */
} Max31855Reading;

/**
 * Performs one 32-bit read.
 *
 * @param[out] out receives the reading. On failure, `valid` is false and
 *                 `faults` says why; the temperatures are left at 0.
 * @return the value of out->valid, for convenience.
 */
bool max31855_read(Max31855Reading* out);

/** @return a short human-readable description of the first fault set, or NULL. */
const char* max31855_fault_text(uint8_t faults);
