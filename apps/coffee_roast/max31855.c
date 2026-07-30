#include "max31855.h"

#include <furi_hal.h>

#define SPI_HANDLE       (&furi_hal_spi_bus_handle_external)
#define SPI_TIMEOUT_MS   100U
#define MAX31855_FRAME_B 4U

/*
 * Output frame, 32 bits, MSB first (datasheet Table 4):
 *
 *   31..18  thermocouple temperature, 14-bit signed, 0.25 C/LSB
 *   17      reserved
 *   16      FAULT  (set if any of bits 2..0 are set)
 *   15..4   cold-junction temperature, 12-bit signed, 0.0625 C/LSB
 *   3       reserved
 *   2       SCV    short to Vcc
 *   1       SCG    short to GND
 *   0       OC     open circuit
 *
 * When FAULT is set the temperature field is not meaningful, so we surface the
 * fault rather than a plausible-looking number. That matters here: a
 * thermocouple working loose mid-roast must read as an error, not as a
 * temperature.
 */
#define BIT_OC          (1UL << 0)
#define BIT_SCG         (1UL << 1)
#define BIT_SCV         (1UL << 2)
#define TC_SHIFT        18U
#define TC_MASK         0x3FFFUL
#define TC_BITS         14U
#define TC_LSB_C        0.25f
#define INTERNAL_SHIFT  4U
#define INTERNAL_MASK   0xFFFUL
#define INTERNAL_BITS   12U
#define INTERNAL_LSB_C  0.0625f

/** Two's-complement sign extension from an arbitrary bit width. */
static int32_t max31855_sign_extend(uint32_t value, uint8_t bits) {
    const uint32_t sign_bit = 1UL << (bits - 1U);
    if(value & sign_bit) {
        return (int32_t)(value | ~((1UL << bits) - 1U));
    }
    return (int32_t)value;
}

bool max31855_read(Max31855Reading* out) {
    furi_assert(out);

    memset(out, 0, sizeof(Max31855Reading));

    uint8_t rx[MAX31855_FRAME_B] = {0};

    /* The chip converts continuously while CS is high and latches the result
     * when CS falls, so a plain read per sample is all that's required. The
     * external bus preset is mode 0 (CPOL=0, CPHA=0), which is what this part
     * wants; its 5 MHz ceiling is above the bus clock. */
    furi_hal_spi_acquire(SPI_HANDLE);
    furi_hal_gpio_write(SPI_HANDLE->cs, false);
    const bool transferred = furi_hal_spi_bus_rx(SPI_HANDLE, rx, sizeof(rx), SPI_TIMEOUT_MS);
    furi_hal_gpio_write(SPI_HANDLE->cs, true);
    furi_hal_spi_release(SPI_HANDLE);

    if(!transferred) {
        out->faults = Max31855FaultNoResponse;
        return false;
    }

    const uint32_t raw = ((uint32_t)rx[0] << 24) | ((uint32_t)rx[1] << 16) |
                         ((uint32_t)rx[2] << 8) | (uint32_t)rx[3];

    /* Nothing driving MISO reads as all-zeros or all-ones depending on the pull.
     * Either way there is no device, which is worth distinguishing from a real
     * fault so the UI can say "check wiring" instead of "open circuit". */
    if(raw == 0UL || raw == 0xFFFFFFFFUL) {
        out->faults = Max31855FaultNoResponse;
        return false;
    }

    if(raw & BIT_OC) out->faults |= Max31855FaultOpenCircuit;
    if(raw & BIT_SCG) out->faults |= Max31855FaultShortToGnd;
    if(raw & BIT_SCV) out->faults |= Max31855FaultShortToVcc;

    if(out->faults != 0) {
        return false;
    }

    out->thermocouple_celsius =
        (float)max31855_sign_extend((raw >> TC_SHIFT) & TC_MASK, TC_BITS) * TC_LSB_C;
    out->internal_celsius =
        (float)max31855_sign_extend((raw >> INTERNAL_SHIFT) & INTERNAL_MASK, INTERNAL_BITS) *
        INTERNAL_LSB_C;
    out->valid = true;
    return true;
}

const char* max31855_fault_text(uint8_t faults) {
    if(faults & Max31855FaultNoResponse) return "No sensor - check wiring";
    if(faults & Max31855FaultOpenCircuit) return "Probe open circuit";
    if(faults & Max31855FaultShortToGnd) return "Probe short to GND";
    if(faults & Max31855FaultShortToVcc) return "Probe short to VCC";
    return NULL;
}
