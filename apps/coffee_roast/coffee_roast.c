/**
 * Article code, pasted essentially verbatim to test API 87 compatibility.
 * Only the entry point name is changed to match application.fam.
 */

#include <gui/gui.h>
#include <gui/view_port.h>
#include <core/thread.h>
#include <core/kernel.h>
#include <locale/locale.h>
#include <one_wire/maxim_crc.h>
#include <one_wire/one_wire_host.h>
#include <power/power_service/power.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define UPDATE_PERIOD_MS 1000UL
#define TEXT_STORE_SIZE  64U

#define DS18B20_CMD_SKIP_ROM        0xccU
#define DS18B20_CMD_CONVERT         0x44U
#define DS18B20_CMD_READ_SCRATCHPAD 0xbeU

#define DS18B20_CFG_RESOLUTION_POS  5U
#define DS18B20_CFG_RESOLUTION_MASK 0x03U
#define DS18B20_DECIMAL_PART_MASK   0x0fU

#define DS18B20_SIGN_MASK 0xf0U

#define THERMO_GPIO_PIN (gpio_ibutton)

#define MAX_RECORDS 120U

typedef enum {
    ReaderThreadFlagExit = 1,
} ReaderThreadFlag;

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
} DS18B20Scratchpad;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriThread* reader_thread;
    FuriMessageQueue* event_queue;
    OneWireHost* onewire;
    Power* power;
    float temp_celsius;
    bool has_device;
    uint32_t elapsed_time_seconds;
    float temperature_records[MAX_RECORDS];
    size_t record_count;
} ExampleThermoContext;

static void example_thermo_request_temperature(ExampleThermoContext* context) {
    OneWireHost* onewire = context->onewire;
    FURI_CRITICAL_ENTER();
    bool success = false;
    do {
        if(!onewire_host_reset(onewire)) break;
        onewire_host_write(onewire, DS18B20_CMD_SKIP_ROM);
        onewire_host_write(onewire, DS18B20_CMD_CONVERT);
        success = true;
    } while(false);
    context->has_device = success;
    FURI_CRITICAL_EXIT();
}

static void example_thermo_read_temperature(ExampleThermoContext* context) {
    if(!context->has_device) {
        return;
    }
    OneWireHost* onewire = context->onewire;
    FURI_CRITICAL_ENTER();
    bool success = false;
    do {
        DS18B20Scratchpad buf;
        size_t attempts_left = 10;
        do {
            if(!onewire_host_reset(onewire)) continue;
            onewire_host_write(onewire, DS18B20_CMD_SKIP_ROM);
            onewire_host_write(onewire, DS18B20_CMD_READ_SCRATCHPAD);
            onewire_host_read_bytes(onewire, buf.bytes, sizeof(buf.bytes));
            const uint8_t crc = maxim_crc8(buf.bytes, sizeof(buf.bytes) - 1, MAXIM_CRC8_INIT);
            if(crc == buf.fields.crc) break;
        } while(--attempts_left);
        if(attempts_left == 0) break;
        const uint8_t resolution_mode =
            (buf.fields.config >> DS18B20_CFG_RESOLUTION_POS) & DS18B20_CFG_RESOLUTION_MASK;
        const uint8_t decimal_mask =
            (DS18B20_DECIMAL_PART_MASK << (DS18B20_CFG_RESOLUTION_MASK - resolution_mode)) &
            DS18B20_DECIMAL_PART_MASK;
        const uint8_t integer_part = (buf.fields.temp_msb << 4U) | (buf.fields.temp_lsb >> 4U);
        const uint8_t decimal_part = buf.fields.temp_lsb & decimal_mask;
        const bool is_negative = (buf.fields.temp_msb & DS18B20_SIGN_MASK) != 0;
        const float temp_celsius_abs = integer_part + decimal_part / 16.f;
        context->temp_celsius = is_negative ? -temp_celsius_abs : temp_celsius_abs;
        success = true;
    } while(false);
    context->has_device = success;
    FURI_CRITICAL_EXIT();
}

static int32_t example_thermo_reader_thread_callback(void* ctx) {
    ExampleThermoContext* context = ctx;
    for(;;) {
        example_thermo_request_temperature(context);
        const uint32_t flags =
            furi_thread_flags_wait(ReaderThreadFlagExit, FuriFlagWaitAny, UPDATE_PERIOD_MS);
        if(flags != (unsigned)FuriFlagErrorTimeout) break;
        example_thermo_read_temperature(context);
        if(context->record_count < MAX_RECORDS) {
            context->temperature_records[context->record_count++] = context->temp_celsius;
        } else {
            memmove(
                context->temperature_records,
                context->temperature_records + 1,
                (MAX_RECORDS - 1) * sizeof(float));
            context->temperature_records[MAX_RECORDS - 1] = context->temp_celsius;
        }
        context->elapsed_time_seconds++;
    }
    return 0;
}

static void example_thermo_draw_callback(Canvas* canvas, void* ctx) {
    ExampleThermoContext* context = ctx;
    char text_store[TEXT_STORE_SIZE];
    const size_t canvas_w = canvas_width(canvas);
    const size_t canvas_h = canvas_height(canvas);
    const size_t middle_x = canvas_w / 2U;

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, middle_x, 10, AlignCenter, AlignBottom, "Coffee Roasting");

    canvas_set_font(canvas, FontSecondary);
    snprintf(text_store, TEXT_STORE_SIZE, "Time: %lus", context->elapsed_time_seconds);
    canvas_draw_str_aligned(canvas, middle_x, 22, AlignCenter, AlignBottom, text_store);

    {
        float temp;
        char temp_units;
        switch(locale_get_measurement_unit()) {
        case LocaleMeasurementUnitsMetric:
            temp = context->temp_celsius;
            temp_units = 'C';
            break;
        case LocaleMeasurementUnitsImperial:
            temp = locale_celsius_to_fahrenheit(context->temp_celsius);
            temp_units = 'F';
            break;
        default:
            furi_crash("Illegal measurement units");
        }
        canvas_set_font(canvas, FontSecondary);
        snprintf(text_store, TEXT_STORE_SIZE, "Temp: %+.1f%c", (double)temp, temp_units);
        canvas_draw_str_aligned(canvas, middle_x, 34, AlignCenter, AlignBottom, text_store);
    }

    const uint8_t margin_left = 5;
    const uint8_t margin_right = 5;
    const uint8_t margin_top = 38;
    const uint8_t margin_bottom = 5;
    const uint8_t graph_x = margin_left;
    const uint8_t graph_y = margin_top;
    const uint8_t graph_w = canvas_w - margin_left - margin_right;
    const uint8_t graph_h = canvas_h - margin_top - margin_bottom;

    /* API 87: canvas_draw_rect is gone; canvas_draw_frame is the unfilled rectangle. */
    canvas_draw_frame(canvas, graph_x, graph_y, graph_w, graph_h);

    size_t total_points = context->record_count;
    size_t num_points = (total_points < graph_w) ? total_points : graph_w;
    if(num_points < 2) {
        return;
    }
    size_t start_index = total_points > num_points ? total_points - num_points : 0;

    float min_val = context->temperature_records[start_index];
    float max_val = context->temperature_records[start_index];
    for(size_t i = start_index; i < total_points; i++) {
        float val = context->temperature_records[i];
        if(val < min_val) {
            min_val = val;
        }
        if(val > max_val) {
            max_val = val;
        }
    }
    if(min_val == max_val) {
        min_val -= 0.5f;
        max_val += 0.5f;
    }

    int prev_x = graph_x;
    int prev_y =
        graph_y + graph_h -
        (int)(((context->temperature_records[start_index] - min_val) / (max_val - min_val)) *
              graph_h);
    for(size_t i = start_index + 1; i < total_points; i++) {
        uint8_t index = (uint8_t)(i - start_index);
        int curr_x = graph_x + ((index * graph_w) / (num_points - 1));
        int curr_y = graph_y + graph_h -
                     (int)(((context->temperature_records[i] - min_val) / (max_val - min_val)) *
                           graph_h);
        canvas_draw_line(canvas, prev_x, prev_y, curr_x, curr_y);
        prev_x = curr_x;
        prev_y = curr_y;
    }
}

static void example_thermo_input_callback(InputEvent* event, void* ctx) {
    ExampleThermoContext* context = ctx;
    furi_message_queue_put(context->event_queue, event, FuriWaitForever);
}

static void example_thermo_run(ExampleThermoContext* context) {
    power_enable_otg(context->power, true);
    onewire_host_start(context->onewire);
    furi_thread_start(context->reader_thread);
    for(bool is_running = true; is_running;) {
        InputEvent event;
        const FuriStatus status =
            furi_message_queue_get(context->event_queue, &event, FuriWaitForever);
        if((status != FuriStatusOk) || (event.type != InputTypeShort)) {
            continue;
        }
        if(event.key == InputKeyBack) {
            is_running = false;
        }
    }
    furi_thread_flags_set(furi_thread_get_id(context->reader_thread), ReaderThreadFlagExit);
    furi_thread_join(context->reader_thread);
    onewire_host_stop(context->onewire);
    power_enable_otg(context->power, false);
}

static ExampleThermoContext* example_thermo_context_alloc(void) {
    ExampleThermoContext* context = malloc(sizeof(ExampleThermoContext));
    context->view_port = view_port_alloc();
    view_port_draw_callback_set(context->view_port, example_thermo_draw_callback, context);
    view_port_input_callback_set(context->view_port, example_thermo_input_callback, context);
    context->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    context->reader_thread = furi_thread_alloc();
    furi_thread_set_stack_size(context->reader_thread, 1024U);
    furi_thread_set_context(context->reader_thread, context);
    furi_thread_set_callback(context->reader_thread, example_thermo_reader_thread_callback);
    context->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(context->gui, context->view_port, GuiLayerFullscreen);
    context->onewire = onewire_host_alloc(&THERMO_GPIO_PIN);
    context->power = furi_record_open(RECORD_POWER);
    context->elapsed_time_seconds = 0;
    context->record_count = 0;
    memset(context->temperature_records, 0, sizeof(context->temperature_records));
    return context;
}

static void example_thermo_context_free(ExampleThermoContext* context) {
    view_port_enabled_set(context->view_port, false);
    gui_remove_view_port(context->gui, context->view_port);
    onewire_host_free(context->onewire);
    furi_thread_free(context->reader_thread);
    furi_message_queue_free(context->event_queue);
    view_port_free(context->view_port);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_POWER);
}

int32_t coffee_roast_app(void* p) {
    UNUSED(p);
    ExampleThermoContext* context = example_thermo_context_alloc();
    example_thermo_run(context);
    example_thermo_context_free(context);
    return 0;
}
