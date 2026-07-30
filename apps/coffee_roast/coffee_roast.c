/**
 * @file coffee_roast.c
 * @brief Coffee roast monitor for a popcorn-popper roaster.
 *
 * Rewritten around the timings of an air-popper roast, which are short and
 * unforgiving: drying ~1 min (~120 C), first crack 2.5-3 min (182-188 C),
 * second crack ~4 min (216-221 C). Two consequences drive the design:
 *
 *  - A DS18B20 cannot do this at all. It saturates at 125 C, i.e. during the
 *    drying phase. Hence the MAX31855 K-type path (see max31855.h).
 *  - Second crack arrives only ~60-90 s after first crack, so absolute
 *    temperature alone is too coarse to act on. What matters is rate of rise
 *    (C/min) and time since first crack, expressed as development time ratio.
 *
 * Sampling runs at 4 Hz. The MAX31855 converts in ~100 ms so this is free, and
 * at 1 Hz there would be only ~15 points across the whole decision window.
 */

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <storage/storage.h>

#include "max31855.h"
#include "roast_log.h"

#define SAMPLE_HZ        4U
#define SAMPLE_PERIOD_MS (1000U / SAMPLE_HZ)
#define POLL_PERIOD_MS   25U

/** Ring capacity: 12 minutes at 4 Hz. Comfortably longer than any popper roast. */
#define MAX_MINUTES 12U
#define MAX_SAMPLES (SAMPLE_HZ * 60U * MAX_MINUTES)

/** Rate of rise is measured over a trailing window rather than sample-to-sample,
 *  which would be dominated by sensor noise. */
#define ROR_WINDOW_SEC     30U
#define ROR_WINDOW_SAMPLES (SAMPLE_HZ * ROR_WINDOW_SEC)

/* Reference points, converted from the popper guide's Fahrenheit figures. Shown
 * as guides only - you mark the real crack by ear, which is why marking is a
 * button rather than a threshold. */
#define FIRST_CRACK_REF_C  182.0f /* 360 F */
#define SECOND_CRACK_REF_C 216.0f /* 420 F */

/* Fixed graph scale. Autoscaling to the visible window stretches early-roast
 * sensor jitter to full height, which reads as chaos on a 40 px tall plot. */
#define GRAPH_MIN_C 50.0f
#define GRAPH_MAX_C 240.0f

#define GRAPH_X 5
#define GRAPH_Y 25
#define GRAPH_W 118
#define GRAPH_H 37

#define NO_MARK ((size_t)-1)

/** How long the "hold Back to exit" hint stays up after a short Back press. */
#define HINT_MS 2000U

typedef enum {
    RoastIdle,
    RoastRunning,
    RoastDone,
} RoastState;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    Storage* storage;
    RoastLog* log;

    RoastState state;

    float* samples; /**< Bean temperature, one per sample period. */
    size_t sample_count;

    Max31855Reading latest;
    float ror; /**< C/min over the trailing window. */
    float peak_c;

    size_t first_crack; /**< Sample index, or NO_MARK. */
    size_t second_crack;

    bool log_failed; /**< Logging is best-effort; surface it but keep roasting. */

    /* Short Back is inert mid-roast, so it has to say so. An unresponsive-looking
     * button is indistinguishable from a hung app. */
    bool hint_shown;
    uint32_t hint_tick;
} RoastApp;

/* --------------------------------------------------------------- roast maths */

static float roast_elapsed_seconds(size_t sample_count) {
    return (float)sample_count / (float)SAMPLE_HZ;
}

/** Rate of rise in C/min across the trailing window, shrinking it early on. */
static float roast_compute_ror(const RoastApp* app) {
    if(app->sample_count < 2) return 0.0f;

    size_t window = ROR_WINDOW_SAMPLES;
    if(window >= app->sample_count) window = app->sample_count - 1;

    const float newest = app->samples[app->sample_count - 1];
    const float oldest = app->samples[app->sample_count - 1 - window];
    const float minutes = (float)window / (float)SAMPLE_HZ / 60.0f;
    if(minutes <= 0.0f) return 0.0f;

    return (newest - oldest) / minutes;
}

/**
 * Development time ratio: the share of the roast spent after first crack. This
 * is the number roasters use to make a drop repeatable across batches.
 *
 * @return percentage, or -1 if first crack hasn't been marked.
 */
static float roast_dtr_percent(const RoastApp* app) {
    if(app->first_crack == NO_MARK || app->sample_count == 0) return -1.0f;

    const float total = roast_elapsed_seconds(app->sample_count);
    if(total <= 0.0f) return -1.0f;

    const float development = total - roast_elapsed_seconds(app->first_crack);
    return (development / total) * 100.0f;
}

static void roast_format_mmss(float seconds, char* out, size_t out_size) {
    const uint32_t total = (uint32_t)seconds;
    snprintf(out, out_size, "%lu:%02lu", (unsigned long)(total / 60U), (unsigned long)(total % 60U));
}

/* ------------------------------------------------------------------ sampling */

static void roast_take_sample(RoastApp* app) {
    Max31855Reading reading;
    max31855_read(&reading); /* Faults are reported through the struct. */

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    app->latest = reading;

    /* Only healthy readings enter the series; a faulted sample must not be
     * plotted or logged as if it were a temperature. */
    if(reading.valid && app->sample_count < MAX_SAMPLES) {
        app->samples[app->sample_count++] = reading.thermocouple_celsius;
        if(reading.thermocouple_celsius > app->peak_c) {
            app->peak_c = reading.thermocouple_celsius;
        }
        app->ror = roast_compute_ror(app);
    }

    const float elapsed = roast_elapsed_seconds(app->sample_count);
    const float bean = reading.thermocouple_celsius;
    const float internal = reading.internal_celsius;
    const float ror = app->ror;
    const uint8_t faults = reading.faults;

    furi_mutex_release(app->mutex);

    const char* event = (faults != 0) ? "FAULT" : NULL;
    roast_log_write(app->log, elapsed, bean, internal, ror, event);
}

/* ------------------------------------------------------------------- drawing */

static void roast_draw_graph(Canvas* canvas, const RoastApp* app) {
    canvas_draw_frame(canvas, GRAPH_X, GRAPH_Y, GRAPH_W, GRAPH_H);

    if(app->sample_count < 2) return;

    /* Reference lines for the two crack temperatures, so the curve can be read
     * against them without doing arithmetic mid-roast. */
    const float span = GRAPH_MAX_C - GRAPH_MIN_C;
    const float refs[2] = {FIRST_CRACK_REF_C, SECOND_CRACK_REF_C};
    for(uint8_t i = 0; i < 2; i++) {
        const int32_t ry =
            GRAPH_Y + GRAPH_H - (int32_t)(((refs[i] - GRAPH_MIN_C) / span) * (float)GRAPH_H);
        if(ry <= GRAPH_Y || ry >= GRAPH_Y + GRAPH_H) continue;
        for(int32_t x = GRAPH_X + 2; x < GRAPH_X + GRAPH_W - 1; x += 6) {
            canvas_draw_dot(canvas, x, ry);
        }
    }

    /* Stride so the whole roast always fits the plot width; the series outgrows
     * 118 px after 30 s at 4 Hz. */
    const size_t inner_w = GRAPH_W - 2U;
    const size_t stride = (app->sample_count / inner_w) + 1U;
    const size_t points = app->sample_count / stride;
    if(points < 2) return;

    int32_t prev_x = 0;
    int32_t prev_y = 0;
    for(size_t i = 0; i < points; i++) {
        const float value = app->samples[i * stride];
        float norm = (value - GRAPH_MIN_C) / span;
        if(norm < 0.0f) norm = 0.0f;
        if(norm > 1.0f) norm = 1.0f;

        const int32_t x = GRAPH_X + 1 + (int32_t)((i * inner_w) / points);
        const int32_t y = GRAPH_Y + GRAPH_H - (int32_t)(norm * (float)GRAPH_H);

        if(i > 0) canvas_draw_line(canvas, prev_x, prev_y, x, y);
        prev_x = x;
        prev_y = y;
    }
}

static void roast_draw_idle(Canvas* canvas, const RoastApp* app) {
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 11, "Coffee Roast");
    canvas_set_font(canvas, FontSecondary);

    const char* fault = max31855_fault_text(app->latest.faults);
    if(fault != NULL) {
        canvas_draw_str(canvas, 2, 26, fault);
        canvas_draw_str(canvas, 2, 38, "MAX31855 on 3V3 (pin 9),");
        canvas_draw_str(canvas, 2, 48, "SCK/MISO/CS = pins 5/3/2");
    } else {
        char line[40];
        snprintf(line, sizeof(line), "Probe: %.1f C", (double)app->latest.thermocouple_celsius);
        canvas_draw_str(canvas, 2, 26, line);
        snprintf(line, sizeof(line), "Ambient: %.1f C", (double)app->latest.internal_celsius);
        canvas_draw_str(canvas, 2, 38, line);
    }

    canvas_draw_str(canvas, 2, 62, "OK: start   Back: exit");
}

static void roast_draw_running(Canvas* canvas, const RoastApp* app) {
    char buf[40];

    /* Row 1: elapsed and rate of rise. */
    canvas_set_font(canvas, FontSecondary);
    roast_format_mmss(roast_elapsed_seconds(app->sample_count), buf, sizeof(buf));
    canvas_draw_str(canvas, 2, 9, buf);

    snprintf(buf, sizeof(buf), "RoR %+.1f", (double)app->ror);
    canvas_draw_str_aligned(canvas, 126, 9, AlignRight, AlignBottom, buf);

    /* Row 2: a fault replaces the temperature outright. A loose thermocouple
     * must not look like a reading. */
    const char* fault = max31855_fault_text(app->latest.faults);
    if(fault != NULL) {
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str(canvas, 2, 21, "! FAULT");
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 126, 21, AlignRight, AlignBottom, fault);
    } else {
        canvas_set_font(canvas, FontPrimary);
        snprintf(buf, sizeof(buf), "%.1fC", (double)app->latest.thermocouple_celsius);
        canvas_draw_str(canvas, 2, 22, buf);

        canvas_set_font(canvas, FontSecondary);
        if(app->first_crack != NO_MARK) {
            char since[12];
            roast_format_mmss(
                roast_elapsed_seconds(app->sample_count) -
                    roast_elapsed_seconds(app->first_crack),
                since,
                sizeof(since));
            snprintf(buf, sizeof(buf), "FC+%s %.0f%%", since, (double)roast_dtr_percent(app));
        } else {
            snprintf(buf, sizeof(buf), "OK: mark FC");
        }
        canvas_draw_str_aligned(canvas, 126, 22, AlignRight, AlignBottom, buf);
    }

    roast_draw_graph(canvas, app);

    /* Overlay the exit hint on the bottom of the plot rather than reserving a
     * permanent row: the graph needs the height more than the hint does. */
    if(app->hint_shown && (furi_get_tick() - app->hint_tick) < furi_ms_to_ticks(HINT_MS)) {
        canvas_draw_box(canvas, GRAPH_X, GRAPH_Y + GRAPH_H - 11, GRAPH_W, 11);
        canvas_set_color(canvas, ColorWhite);
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(
            canvas, 64, GRAPH_Y + GRAPH_H - 3, AlignCenter, AlignBottom, "Hold Back to exit");
        canvas_set_color(canvas, ColorBlack);
    }
}

static void roast_draw_done(Canvas* canvas, const RoastApp* app) {
    char buf[48];

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "Roast complete");
    canvas_set_font(canvas, FontSecondary);

    char total[12];
    roast_format_mmss(roast_elapsed_seconds(app->sample_count), total, sizeof(total));

    if(app->first_crack != NO_MARK) {
        char fc[12];
        roast_format_mmss(roast_elapsed_seconds(app->first_crack), fc, sizeof(fc));
        snprintf(
            buf, sizeof(buf), "%s total  FC %s  DTR %.0f%%", total, fc, (double)roast_dtr_percent(app));
    } else {
        snprintf(buf, sizeof(buf), "%s total  (no FC marked)", total);
    }
    canvas_draw_str(canvas, 2, 24, buf);

    snprintf(buf, sizeof(buf), "Peak %.1f C", (double)app->peak_c);
    canvas_draw_str(canvas, 2, 36, buf);

    if(app->log_failed) {
        canvas_draw_str(canvas, 2, 48, "Log: FAILED to write");
    } else {
        snprintf(buf, sizeof(buf), "Saved %s", roast_log_filename(app->log));
        canvas_draw_str(canvas, 2, 48, buf);
    }

    canvas_draw_str(canvas, 2, 62, "OK: new roast   Back: exit");
}

static void roast_draw_callback(Canvas* canvas, void* ctx) {
    RoastApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    switch(app->state) {
    case RoastIdle:
        roast_draw_idle(canvas, app);
        break;
    case RoastRunning:
        roast_draw_running(canvas, app);
        break;
    case RoastDone:
        roast_draw_done(canvas, app);
        break;
    }

    furi_mutex_release(app->mutex);
}

static void roast_input_callback(InputEvent* event, void* ctx) {
    RoastApp* app = ctx;
    furi_message_queue_put(app->event_queue, event, FuriWaitForever);
}

/* ---------------------------------------------------------------- transitions */

static void roast_start(RoastApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->sample_count = 0;
    app->first_crack = NO_MARK;
    app->second_crack = NO_MARK;
    app->peak_c = 0.0f;
    app->ror = 0.0f;
    app->state = RoastRunning;
    furi_mutex_release(app->mutex);

    app->log = roast_log_open(app->storage);
    app->log_failed = (app->log == NULL);
}

static void roast_finish(RoastApp* app, const char* event) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const float elapsed = roast_elapsed_seconds(app->sample_count);
    const float bean = app->latest.thermocouple_celsius;
    const float internal = app->latest.internal_celsius;
    const float ror = app->ror;
    app->state = RoastDone;
    furi_mutex_release(app->mutex);

    roast_log_write(app->log, elapsed, bean, internal, ror, event);
    /* Deliberately not closed here: the Done screen shows the filename, and the
     * file is closed on exit or when a new roast starts. */
}

/** Marks first crack, then second crack, logging each. */
static void roast_mark(RoastApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const char* event = NULL;
    if(app->first_crack == NO_MARK) {
        app->first_crack = app->sample_count;
        event = "FIRST_CRACK";
    } else if(app->second_crack == NO_MARK) {
        app->second_crack = app->sample_count;
        event = "SECOND_CRACK";
    }
    const float elapsed = roast_elapsed_seconds(app->sample_count);
    const float bean = app->latest.thermocouple_celsius;
    const float internal = app->latest.internal_celsius;
    const float ror = app->ror;
    furi_mutex_release(app->mutex);

    if(event != NULL) {
        roast_log_write(app->log, elapsed, bean, internal, ror, event);
    }
}

/* --------------------------------------------------------------------- loop */

static bool roast_handle_input(RoastApp* app, const InputEvent* event) {
    if(event->type == InputTypeLong && event->key == InputKeyBack) {
        return false; /* Hold Back always exits. */
    }
    if(event->type != InputTypeShort) return true;

    switch(app->state) {
    case RoastIdle:
        if(event->key == InputKeyOk) roast_start(app);
        if(event->key == InputKeyBack) return false;
        break;

    case RoastRunning:
        if(event->key == InputKeyOk) roast_mark(app);
        if(event->key == InputKeyRight) roast_finish(app, "DROP");
        /* Short Back doesn't exit mid-roast - four minutes is too short to
         * recover from fumbling out - but it must say so rather than appear
         * dead. */
        if(event->key == InputKeyBack) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->hint_shown = true;
            app->hint_tick = furi_get_tick();
            furi_mutex_release(app->mutex);
        }
        break;

    case RoastDone:
        if(event->key == InputKeyOk) {
            roast_log_close(app->log);
            app->log = NULL;
            roast_start(app);
        }
        if(event->key == InputKeyBack) return false;
        break;
    }
    return true;
}

static void roast_run(RoastApp* app) {
    uint32_t last_sample = furi_get_tick();
    const uint32_t sample_ticks = furi_ms_to_ticks(SAMPLE_PERIOD_MS);

    for(bool running = true; running;) {
        InputEvent event;
        const FuriStatus status =
            furi_message_queue_get(app->event_queue, &event, POLL_PERIOD_MS);
        if(status == FuriStatusOk) {
            running = roast_handle_input(app, &event);
        }

        const uint32_t now = furi_get_tick();
        if((now - last_sample) >= sample_ticks) {
            last_sample = now;
            /* Sampled in every state so the idle screen can double as a wiring
             * check, but only appended to the series while running. */
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            const RoastState state = app->state;
            furi_mutex_release(app->mutex);

            if(state == RoastRunning) {
                roast_take_sample(app);
            } else {
                Max31855Reading reading;
                max31855_read(&reading);
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                app->latest = reading;
                furi_mutex_release(app->mutex);
            }
        }

        view_port_update(app->view_port);
    }
}

/* -------------------------------------------------------------- alloc / free */

static RoastApp* roast_app_alloc(void) {
    RoastApp* app = malloc(sizeof(RoastApp));

    app->state = RoastIdle;
    app->samples = malloc(MAX_SAMPLES * sizeof(float));
    app->sample_count = 0;
    app->ror = 0.0f;
    app->peak_c = 0.0f;
    app->first_crack = NO_MARK;
    app->second_crack = NO_MARK;
    app->log = NULL;
    app->log_failed = false;
    app->hint_shown = false;
    app->hint_tick = 0;
    memset(&app->latest, 0, sizeof(app->latest));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->storage = furi_record_open(RECORD_STORAGE);

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, roast_draw_callback, app);
    view_port_input_callback_set(app->view_port, roast_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void roast_app_free(RoastApp* app) {
    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);

    roast_log_close(app->log);
    furi_record_close(RECORD_STORAGE);
    furi_message_queue_free(app->event_queue);
    furi_mutex_free(app->mutex);
    free(app->samples);
    free(app);
}

int32_t coffee_roast_app(void* p) {
    UNUSED(p);
    RoastApp* app = roast_app_alloc();
    roast_run(app);
    roast_app_free(app);
    return 0;
}
