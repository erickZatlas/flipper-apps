#include "ds18b20.h"

#include <one_wire/maxim_crc.h>
#include <one_wire/one_wire_host.h>

#define CMD_SKIP_ROM        0xCCU
#define CMD_CONVERT         0x44U
#define CMD_READ_SCRATCHPAD 0xBEU

#define CFG_RESOLUTION_POS  5U
#define CFG_RESOLUTION_MASK 0x03U
#define DECIMAL_PART_MASK   0x0FU
#define SIGN_MASK           0xF0U

#define READ_ATTEMPTS 10U

typedef union {
    struct {
        uint8_t temp_lsb;
        uint8_t temp_msb;
        uint8_t user_alarm_high;
        uint8_t user_alarm_low;
        uint8_t config;
        uint8_t reserved[3];
        uint8_t crc;
    } fields;
    uint8_t bytes[9];
} Ds18b20Scratchpad;

struct Ds18b20 {
    OneWireHost* host;
};

Ds18b20* ds18b20_alloc(const GpioPin* pin) {
    Ds18b20* dev = malloc(sizeof(Ds18b20));
    dev->host = onewire_host_alloc(pin);
    return dev;
}

void ds18b20_free(Ds18b20* dev) {
    onewire_host_free(dev->host);
    free(dev);
}

void ds18b20_start(Ds18b20* dev) {
    onewire_host_start(dev->host);
}

void ds18b20_stop(Ds18b20* dev) {
    onewire_host_stop(dev->host);
}

bool ds18b20_request(Ds18b20* dev) {
    bool present = false;

    /* 1-Wire is bit-banged with microsecond-scale timing, so the transaction has
     * to run with interrupts masked or the framing breaks. Kept as short as
     * possible for that reason. */
    FURI_CRITICAL_ENTER();
    if(onewire_host_reset(dev->host)) {
        onewire_host_write(dev->host, CMD_SKIP_ROM);
        onewire_host_write(dev->host, CMD_CONVERT);
        present = true;
    }
    FURI_CRITICAL_EXIT();

    return present;
}

bool ds18b20_read(Ds18b20* dev, Ds18b20Reading* out) {
    furi_assert(out);
    memset(out, 0, sizeof(Ds18b20Reading));

    Ds18b20Scratchpad buf;
    bool present = false;
    bool crc_ok = false;

    FURI_CRITICAL_ENTER();
    for(size_t attempt = 0; attempt < READ_ATTEMPTS && !crc_ok; attempt++) {
        if(!onewire_host_reset(dev->host)) continue;
        present = true;

        onewire_host_write(dev->host, CMD_SKIP_ROM);
        onewire_host_write(dev->host, CMD_READ_SCRATCHPAD);
        onewire_host_read_bytes(dev->host, buf.bytes, sizeof(buf.bytes));

        const uint8_t crc = maxim_crc8(buf.bytes, sizeof(buf.bytes) - 1, MAXIM_CRC8_INIT);
        crc_ok = (crc == buf.fields.crc);
    }
    FURI_CRITICAL_EXIT();

    if(!present) {
        out->faults = Ds18b20FaultNoDevice;
        return false;
    }
    if(!crc_ok) {
        out->faults = Ds18b20FaultCrc;
        return false;
    }

    /* Lower resolutions leave the unused low bits of temp_lsb undefined, so mask
     * them off according to the configured resolution. */
    const uint8_t resolution = (buf.fields.config >> CFG_RESOLUTION_POS) & CFG_RESOLUTION_MASK;
    const uint8_t decimal_mask = (DECIMAL_PART_MASK << (CFG_RESOLUTION_MASK - resolution)) &
                                 DECIMAL_PART_MASK;

    const uint8_t integer_part = (uint8_t)((buf.fields.temp_msb << 4U) | (buf.fields.temp_lsb >> 4U));
    const uint8_t decimal_part = buf.fields.temp_lsb & decimal_mask;
    const bool negative = (buf.fields.temp_msb & SIGN_MASK) != 0;

    const float magnitude = (float)integer_part + (float)decimal_part / 16.0f;
    out->celsius = negative ? -magnitude : magnitude;
    out->valid = true;
    out->at_range_limit = (out->celsius >= DS18B20_WARN_CELSIUS);
    return true;
}

const char* ds18b20_fault_text(uint8_t faults) {
    if(faults & Ds18b20FaultNoDevice) return "not connected";
    if(faults & Ds18b20FaultCrc) return "bad CRC";
    return NULL;
}
