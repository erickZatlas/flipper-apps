/**
 * @file bbq.c
 * @brief Two-probe barbecue monitor with target alarms and CSV logging.
 *
 * Built around what a long cook actually needs, which is almost the opposite of
 * a coffee roast: 8-14 hours instead of 4 minutes, and you are not watching the
 * screen. So the alarm is the feature, not the graph.
 *
 *  - Two probes on separate pins: pit and meat (see ds18b20.h for why separate).
 *  - Alarms on meat target reached and pit drifting out of its window, via the
 *    notification service so they are audible and haptic, not just visual.
 *  - Every sample logged to CSV, because no on-device buffer holds a 14-hour
 *    cook at useful resolution.
 *  - Stall detection: the plateau around 65-80 C where evaporative cooling
 *    stalls the meat for hours. Knowing you are in it is what tells you to wrap.
 *
 * RANGE CAVEAT: the DS18B20 stops at 125 C. That covers any meat temperature and
 * a pit at 225-250 F (107-121 C), but NOT 275 F (135 C) or hotter. Readings near
 * the ceiling are flagged rather than silently clamped, and the default pit
 * window tops out at 121 C to stay inside the sensor's range.
 */

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <math.h>
#include <notification/notification_messages.h>
#include <storage/storage.h>

#include "cook_log.h"
#include "ds18b20.h"

/* One probe per pin; the role is positional so it can't be ambiguous. */
#define PIT_PIN  (gpio_ext_pa7) /* header pin 4 */
#define MEAT_PIN (gpio_ext_pa6) /* header pin 3 */

#define POLL_PERIOD_MS 25U
#define CYCLE_PERIOD_S 5U
/** A 12-bit conversion needs up to 750 ms; read on the next phase, not inline. */
#define CONVERSION_MS 800U

#define MAX_GRAPH_POINTS   720U
#define GRAPH_PERIOD_S_MIN 60U

#define STALL_WINDOW_S    (30U * 60U)
#define STALL_MAX_DELTA_C 1.0f
#define STALL_LOW_C       60.0f
#define STALL_HIGH_C      85.0f

#define ALARM_REPEAT_S 30U

/** How long the "hold Back to exit" hint stays up after a short Back press. */
#define HINT_MS 2000U

#define GRAPH_MIN_C 0.0f
#define GRAPH_MAX_C 140.0f
#define GRAPH_X     2
#define GRAPH_Y     26
#define GRAPH_W     124
#define GRAPH_H     26

#define TARGET_MEAT_DEFAULT_C 93.0f
#define TARGET_PIT_MIN_C      105.0f
/* Defaults to 121 C (250 F) rather than higher: above this the DS18B20 is at its
 * ceiling and the reading stops being trustworthy. */
#define TARGET_PIT_MAX_C 121.0f

#define TARGET_MIN_C 30.0f
#define TARGET_STEP  1.0f

typedef enum {
    CookIdle,
    CookRunning,
} CookState;

typedef enum {
    ScreenMonitor,
    ScreenSetup,
} Screen;

typedef enum {
    AlarmMeatReady = 1 << 0,
    AlarmPitLow = 1 << 1,
    AlarmPitHigh = 1 << 2,
    AlarmProbeFault = 1 << 3,
} AlarmFlag;

typedef enum {
    FieldMeatTarget,
    FieldPitMin,
    FieldPitMax,
    FieldUnit,
    FieldCount,
} SetupField;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    Storage* storage;
    NotificationApp* notifications;
    CookLog* log;

    Ds18b20* pit;
    Ds18b20* meat;
    Ds18b20Reading pit_reading;
    Ds18b20Reading meat_reading;

    CookState state;
    Screen screen;
    SetupField field;
    bool fahrenheit;

    float target_meat_c;
    float target_pit_min_c;
    float target_pit_max_c;

    uint32_t elapsed_s;
    bool log_failed;

    /* Graph series. Resolution halves whenever the buffer fills, so an
     * arbitrarily long cook fits in fixed memory while still showing all of it. */
    float graph_pit[MAX_GRAPH_POINTS];
    float graph_meat[MAX_GRAPH_POINTS];
    size_t graph_count;
    uint32_t graph_period_s;
    uint32_t last_graph_s;

    /* Short Back is inert mid-cook, so it has to say so. An unresponsive-looking
     * button is indistinguishable from a hung app. */
    bool hint_shown;
    uint32_t hint_tick;

    uint8_t alarms;
    uint8_t alarms_silenced;
    uint32_t last_alarm_s;
    bool stalled;
} BbqApp;

/* ------------------------------------------------------------------- helpers */

static float bbq_display_temp(const BbqApp* app, float celsius) {
    return app->fahrenheit ? (celsius * 9.0f / 5.0f + 32.0f) : celsius;
}

static char bbq_unit_char(const BbqApp* app) {
    return app->fahrenheit ? 'F' : 'C';
}

static void bbq_format_hhmm(uint32_t seconds, char* out, size_t out_size) {
    snprintf(
        out,
        out_size,
        "%lu:%02lu",
        (unsigned long)(seconds / 3600U),
        (unsigned long)((seconds % 3600U) / 60U));
}

/* --------------------------------------------------------------------- graph */

static void bbq_graph_push(BbqApp* app, float pit, float meat) {
    if(app->graph_count >= MAX_GRAPH_POINTS) {
        /* Buffer full: decimate in place and halve the resolution. Keeps the
         * whole cook visible instead of dropping its start. */
        for(size_t i = 0; i < MAX_GRAPH_POINTS / 2U; i++) {
            app->graph_pit[i] = app->graph_pit[i * 2U];
            app->graph_meat[i] = app->graph_meat[i * 2U];
        }
        app->graph_count = MAX_GRAPH_POINTS / 2U;
        app->graph_period_s *= 2U;
    }

    app->graph_pit[app->graph_count] = pit;
    app->graph_meat[app->graph_count] = meat;
    app->graph_count++;
}

/**
 * Detects the barbecue stall: meat temperature essentially flat over the last
 * half hour while sitting in the plateau band.
 */
static bool bbq_detect_stall(const BbqApp* app) {
    if(app->graph_period_s == 0 || app->graph_count < 2) return false;

    const size_t back = STALL_WINDOW_S / app->graph_period_s;
    if(back == 0 || app->graph_count <= back) return false;

    const float now = app->graph_meat[app->graph_count - 1];
    const float then = app->graph_meat[app->graph_count - 1 - back];
    if(isnan(now) || isnan(then)) return false;
    if(now < STALL_LOW_C || now > STALL_HIGH_C) return false;

    return fabsf(now - then) < STALL_MAX_DELTA_C;
}

/* -------------------------------------------------------------------- alarms */

static void bbq_evaluate_alarms(BbqApp* app) {
    uint8_t alarms = 0;

    if(app->meat_reading.valid && app->meat_reading.celsius >= app->target_meat_c) {
        alarms |= AlarmMeatReady;
    }
    if(app->pit_reading.valid) {
        if(app->pit_reading.celsius < app->target_pit_min_c) alarms |= AlarmPitLow;
        if(app->pit_reading.celsius > app->target_pit_max_c) alarms |= AlarmPitHigh;
    }
    /* A probe dropping out during an unattended overnight cook is exactly when
     * you need to know, so it alarms rather than sitting quietly on screen. */
    if(!app->pit_reading.valid || !app->meat_reading.valid) {
        alarms |= AlarmProbeFault;
    }

    /* Drop the silence latch for any condition that has cleared, so it can alarm
     * again if it returns. */
    app->alarms_silenced &= alarms;
    app->alarms = alarms;
}

static const char* bbq_alarm_text(uint8_t alarms) {
    if(alarms & AlarmProbeFault) return "PROBE FAULT";
    if(alarms & AlarmMeatReady) return "MEAT READY";
    if(alarms & AlarmPitHigh) return "PIT HIGH";
    if(alarms & AlarmPitLow) return "PIT LOW";
    return NULL;
}

/** Re-alerts periodically while an unsilenced alarm is active. */
static void bbq_service_alarms(BbqApp* app) {
    const uint8_t active = app->alarms & (uint8_t)~app->alarms_silenced;
    if(active == 0) return;
    if(app->last_alarm_s != 0 && (app->elapsed_s - app->last_alarm_s) < ALARM_REPEAT_S) return;

    app->last_alarm_s = app->elapsed_s;
    notification_message(app->notifications, &sequence_audiovisual_alert);
}

/* ------------------------------------------------------------------ sampling */

static void bbq_read_probes(BbqApp* app) {
    Ds18b20Reading pit;
    Ds18b20Reading meat;
    ds18b20_read(app->pit, &pit);
    ds18b20_read(app->meat, &meat);

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    app->pit_reading = pit;
    app->meat_reading = meat;

    if(app->state != CookRunning) {
        furi_mutex_release(app->mutex);
        return;
    }

    app->elapsed_s += CYCLE_PERIOD_S;

    /* NAN marks a faulted probe so it logs as an empty cell and is skipped by the
     * graph, rather than being recorded as 0 degrees. */
    const float pit_c = pit.valid ? pit.celsius : NAN;
    const float meat_c = meat.valid ? meat.celsius : NAN;

    bbq_evaluate_alarms(app);
    const char* event = bbq_alarm_text(app->alarms & (uint8_t)~app->alarms_silenced);

    if((app->elapsed_s - app->last_graph_s) >= app->graph_period_s) {
        app->last_graph_s = app->elapsed_s;
        bbq_graph_push(app, pit_c, meat_c);
        app->stalled = bbq_detect_stall(app);
    }

    bbq_service_alarms(app);

    const uint32_t elapsed = app->elapsed_s;
    furi_mutex_release(app->mutex);

    cook_log_write(app->log, elapsed, pit_c, meat_c, event);
}

/* ------------------------------------------------------------------- drawing */

static void bbq_draw_probe(
    Canvas* canvas,
    const BbqApp* app,
    int32_t x,
    const char* label,
    const Ds18b20Reading* reading) {
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, x, 8, label);

    const char* fault = ds18b20_fault_text(reading->faults);
    if(fault != NULL) {
        canvas_draw_str(canvas, x, 20, fault);
        return;
    }

    char buf[20];
    canvas_set_font(canvas, FontPrimary);
    snprintf(
        buf,
        sizeof(buf),
        "%.0f%c",
        (double)bbq_display_temp(app, reading->celsius),
        bbq_unit_char(app));
    canvas_draw_str(canvas, x, 21, buf);

    /* Flag readings at the sensor's ceiling instead of presenting them as fact. */
    if(reading->at_range_limit) {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, x + 36, 21, "MAX");
    }
}

static void bbq_plot_point(Canvas* canvas, float value, int32_t x, int32_t* prev_x, int32_t* prev_y, bool* have_prev, bool as_line) {
    if(isnan(value)) return;

    float norm = (value - GRAPH_MIN_C) / (GRAPH_MAX_C - GRAPH_MIN_C);
    if(norm < 0.0f) norm = 0.0f;
    if(norm > 1.0f) norm = 1.0f;
    const int32_t y = GRAPH_Y + GRAPH_H - (int32_t)(norm * (float)GRAPH_H);

    if(as_line) {
        if(*have_prev) canvas_draw_line(canvas, *prev_x, *prev_y, x, y);
        *prev_x = x;
        *prev_y = y;
        *have_prev = true;
    } else {
        canvas_draw_dot(canvas, x, y);
    }
}

static void bbq_draw_graph(Canvas* canvas, const BbqApp* app) {
    canvas_draw_frame(canvas, GRAPH_X, GRAPH_Y, GRAPH_W, GRAPH_H);
    if(app->graph_count < 2) return;

    const size_t inner_w = GRAPH_W - 2U;
    const size_t points = (app->graph_count < inner_w) ? app->graph_count : inner_w;
    const size_t stride = (app->graph_count / points) + ((app->graph_count % points) ? 1U : 0U);

    int32_t prev_x = 0;
    int32_t prev_y = 0;
    bool have_prev = false;

    for(size_t i = 0; i < points; i++) {
        const size_t idx = i * stride;
        if(idx >= app->graph_count) break;

        const int32_t x = GRAPH_X + 1 + (int32_t)((i * inner_w) / points);

        /* Pit as a solid line, meat as dots: the only reliable way to tell two
         * series apart on a 1-bit display. */
        bbq_plot_point(canvas, app->graph_pit[idx], x, &prev_x, &prev_y, &have_prev, true);
        bbq_plot_point(canvas, app->graph_meat[idx], x, &prev_x, &prev_y, &have_prev, false);
    }
}

static void bbq_draw_monitor(Canvas* canvas, const BbqApp* app) {
    bbq_draw_probe(canvas, app, 2, "PIT", &app->pit_reading);
    bbq_draw_probe(canvas, app, 68, "MEAT", &app->meat_reading);

    bbq_draw_graph(canvas, app);

    char left[24];
    char right[28];

    if(app->state == CookIdle) {
        snprintf(left, sizeof(left), "OK: start  Back: exit");
        snprintf(
            right,
            sizeof(right),
            "target %.0f%c",
            (double)bbq_display_temp(app, app->target_meat_c),
            bbq_unit_char(app));
    } else if(app->hint_shown && (furi_get_tick() - app->hint_tick) < furi_ms_to_ticks(HINT_MS)) {
        bbq_format_hhmm(app->elapsed_s, left, sizeof(left));
        snprintf(right, sizeof(right), "hold Back to exit");
    } else {
        bbq_format_hhmm(app->elapsed_s, left, sizeof(left));
        const uint8_t active = app->alarms & (uint8_t)~app->alarms_silenced;
        const char* alarm = bbq_alarm_text(active);
        if(alarm != NULL) {
            snprintf(right, sizeof(right), "%s", alarm);
        } else if(app->stalled) {
            snprintf(right, sizeof(right), "STALL");
        } else {
            snprintf(
                right,
                sizeof(right),
                "-> %.0f%c",
                (double)bbq_display_temp(app, app->target_meat_c),
                bbq_unit_char(app));
        }
    }

    /* An active alarm inverts the status bar so it reads across a yard. */
    const bool alarming =
        (app->state == CookRunning) && ((app->alarms & (uint8_t)~app->alarms_silenced) != 0);
    if(alarming) {
        canvas_draw_box(canvas, 0, 54, 128, 10);
        canvas_set_color(canvas, ColorWhite);
    }
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 2, 62, left);
    canvas_draw_str_aligned(canvas, 126, 62, AlignRight, AlignBottom, right);
    if(alarming) {
        canvas_set_color(canvas, ColorBlack);
    }
}

static void bbq_draw_setup(Canvas* canvas, const BbqApp* app) {
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "Targets");
    canvas_set_font(canvas, FontSecondary);

    char rows[FieldCount][32];
    snprintf(
        rows[FieldMeatTarget],
        sizeof(rows[0]),
        "Meat target  %.0f%c",
        (double)bbq_display_temp(app, app->target_meat_c),
        bbq_unit_char(app));
    snprintf(
        rows[FieldPitMin],
        sizeof(rows[0]),
        "Pit min      %.0f%c",
        (double)bbq_display_temp(app, app->target_pit_min_c),
        bbq_unit_char(app));
    snprintf(
        rows[FieldPitMax],
        sizeof(rows[0]),
        "Pit max      %.0f%c",
        (double)bbq_display_temp(app, app->target_pit_max_c),
        bbq_unit_char(app));
    snprintf(rows[FieldUnit], sizeof(rows[0]), "Units        %s", app->fahrenheit ? "F" : "C");

    for(uint8_t i = 0; i < FieldCount; i++) {
        const int32_t y = 24 + i * 10;
        if(i == app->field) {
            canvas_draw_box(canvas, 0, y - 8, 128, 10);
            canvas_set_color(canvas, ColorWhite);
        }
        canvas_draw_str(canvas, 3, y, rows[i]);
        if(i == app->field) {
            canvas_set_color(canvas, ColorBlack);
        }
    }

    canvas_draw_str(canvas, 2, 63, "<>: adjust   Back: done");
}

static void bbq_draw_callback(Canvas* canvas, void* ctx) {
    BbqApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    if(app->screen == ScreenSetup) {
        bbq_draw_setup(canvas, app);
    } else {
        bbq_draw_monitor(canvas, app);
    }

    furi_mutex_release(app->mutex);
}

static void bbq_input_callback(InputEvent* event, void* ctx) {
    BbqApp* app = ctx;
    furi_message_queue_put(app->event_queue, event, FuriWaitForever);
}

/* --------------------------------------------------------------------- input */

static void bbq_adjust_field(BbqApp* app, float delta) {
    switch(app->field) {
    case FieldMeatTarget:
        app->target_meat_c += delta;
        if(app->target_meat_c < TARGET_MIN_C) app->target_meat_c = TARGET_MIN_C;
        if(app->target_meat_c > DS18B20_MAX_CELSIUS) app->target_meat_c = DS18B20_MAX_CELSIUS;
        break;
    case FieldPitMin:
        app->target_pit_min_c += delta;
        if(app->target_pit_min_c < TARGET_MIN_C) app->target_pit_min_c = TARGET_MIN_C;
        if(app->target_pit_min_c > app->target_pit_max_c) {
            app->target_pit_min_c = app->target_pit_max_c;
        }
        break;
    case FieldPitMax:
        app->target_pit_max_c += delta;
        if(app->target_pit_max_c < app->target_pit_min_c) {
            app->target_pit_max_c = app->target_pit_min_c;
        }
        /* No point targeting above what the probe can measure. */
        if(app->target_pit_max_c > DS18B20_MAX_CELSIUS) {
            app->target_pit_max_c = DS18B20_MAX_CELSIUS;
        }
        break;
    case FieldUnit:
        app->fahrenheit = !app->fahrenheit;
        break;
    default:
        break;
    }
}

static void bbq_start_cook(BbqApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->state = CookRunning;
    app->elapsed_s = 0;
    app->graph_count = 0;
    app->graph_period_s = GRAPH_PERIOD_S_MIN;
    app->last_graph_s = 0;
    app->alarms = 0;
    app->alarms_silenced = 0;
    app->last_alarm_s = 0;
    app->stalled = false;
    furi_mutex_release(app->mutex);

    app->log = cook_log_open(app->storage);
    app->log_failed = (app->log == NULL);
}

static void bbq_stop_cook(BbqApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const uint32_t elapsed = app->elapsed_s;
    const float pit = app->pit_reading.valid ? app->pit_reading.celsius : NAN;
    const float meat = app->meat_reading.valid ? app->meat_reading.celsius : NAN;
    app->state = CookIdle;
    app->alarms = 0;
    furi_mutex_release(app->mutex);

    cook_log_write(app->log, elapsed, pit, meat, "END");
    cook_log_close(app->log);
    app->log = NULL;
}

static bool bbq_handle_setup_input(BbqApp* app, const InputEvent* event) {
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return true;

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    switch(event->key) {
    case InputKeyUp:
        if(app->field > 0) app->field--;
        break;
    case InputKeyDown:
        if(app->field + 1 < FieldCount) app->field++;
        break;
    case InputKeyLeft:
        bbq_adjust_field(app, -TARGET_STEP);
        break;
    case InputKeyRight:
        bbq_adjust_field(app, TARGET_STEP);
        break;
    case InputKeyBack:
    case InputKeyOk:
        app->screen = ScreenMonitor;
        break;
    default:
        break;
    }
    furi_mutex_release(app->mutex);
    return true;
}

static bool bbq_handle_input(BbqApp* app, const InputEvent* event) {
    if(event->type == InputTypeLong && event->key == InputKeyBack) {
        return false; /* Hold Back always exits, even mid-cook. */
    }

    if(app->screen == ScreenSetup) {
        return bbq_handle_setup_input(app, event);
    }

    if(event->type == InputTypeLong && event->key == InputKeyOk) {
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->screen = ScreenSetup;
        furi_mutex_release(app->mutex);
        return true;
    }
    if(event->type != InputTypeShort) return true;

    switch(event->key) {
    case InputKeyOk:
        if(app->state == CookIdle) {
            bbq_start_cook(app);
        } else {
            bbq_stop_cook(app);
        }
        break;
    case InputKeyRight:
        /* Silence the active alarms. They re-arm automatically once the condition
         * clears, so silencing can't permanently mask a recurrence. */
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->alarms_silenced |= app->alarms;
        furi_mutex_release(app->mutex);
        break;
    case InputKeyBack:
        /* Short Back only leaves when idle; a running cook needs a hold, so 12
         * hours can't be lost to the device being fumbled in a pocket. It still
         * has to say so rather than appear dead. */
        if(app->state == CookIdle) return false;
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->hint_shown = true;
        app->hint_tick = furi_get_tick();
        furi_mutex_release(app->mutex);
        break;
    default:
        break;
    }
    return true;
}

/* ---------------------------------------------------------------------- loop */

static void bbq_run(BbqApp* app) {
    const uint32_t cycle_ticks = furi_ms_to_ticks(CYCLE_PERIOD_S * 1000U);
    const uint32_t conversion_ticks = furi_ms_to_ticks(CONVERSION_MS);

    uint32_t cycle_start = furi_get_tick();
    uint32_t request_tick = cycle_start;
    bool awaiting_read = true;

    /* Kick off the first conversion immediately rather than idling a full cycle. */
    ds18b20_request(app->pit);
    ds18b20_request(app->meat);

    for(bool running = true; running;) {
        InputEvent event;
        const FuriStatus status =
            furi_message_queue_get(app->event_queue, &event, POLL_PERIOD_MS);
        if(status == FuriStatusOk) {
            running = bbq_handle_input(app, &event);
        }

        const uint32_t now = furi_get_tick();

        /* Two-phase, so the 750 ms conversion never blocks the input loop. */
        if(awaiting_read) {
            if((now - request_tick) >= conversion_ticks) {
                bbq_read_probes(app);
                awaiting_read = false;
            }
        } else if((now - cycle_start) >= cycle_ticks) {
            cycle_start = now;
            request_tick = now;
            awaiting_read = true;
            ds18b20_request(app->pit);
            ds18b20_request(app->meat);
        }

        view_port_update(app->view_port);
    }
}

/* -------------------------------------------------------------- alloc / free */

static BbqApp* bbq_app_alloc(void) {
    BbqApp* app = malloc(sizeof(BbqApp));

    app->state = CookIdle;
    app->screen = ScreenMonitor;
    app->field = FieldMeatTarget;
    app->fahrenheit = false;
    app->target_meat_c = TARGET_MEAT_DEFAULT_C;
    app->target_pit_min_c = TARGET_PIT_MIN_C;
    app->target_pit_max_c = TARGET_PIT_MAX_C;
    app->elapsed_s = 0;
    app->log = NULL;
    app->log_failed = false;
    app->graph_count = 0;
    app->graph_period_s = GRAPH_PERIOD_S_MIN;
    app->last_graph_s = 0;
    app->alarms = 0;
    app->alarms_silenced = 0;
    app->last_alarm_s = 0;
    app->stalled = false;
    app->hint_shown = false;
    app->hint_tick = 0;
    memset(&app->pit_reading, 0, sizeof(app->pit_reading));
    memset(&app->meat_reading, 0, sizeof(app->meat_reading));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->storage = furi_record_open(RECORD_STORAGE);
    app->notifications = furi_record_open(RECORD_NOTIFICATION);

    app->pit = ds18b20_alloc(&PIT_PIN);
    app->meat = ds18b20_alloc(&MEAT_PIN);
    ds18b20_start(app->pit);
    ds18b20_start(app->meat);

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, bbq_draw_callback, app);
    view_port_input_callback_set(app->view_port, bbq_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void bbq_app_free(BbqApp* app) {
    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);

    ds18b20_stop(app->pit);
    ds18b20_stop(app->meat);
    ds18b20_free(app->pit);
    ds18b20_free(app->meat);

    cook_log_close(app->log);
    furi_record_close(RECORD_NOTIFICATION);
    furi_record_close(RECORD_STORAGE);
    furi_message_queue_free(app->event_queue);
    furi_mutex_free(app->mutex);
    free(app);
}

int32_t bbq_app(void* p) {
    UNUSED(p);
    BbqApp* app = bbq_app_alloc();
    bbq_run(app);
    bbq_app_free(app);
    return 0;
}
