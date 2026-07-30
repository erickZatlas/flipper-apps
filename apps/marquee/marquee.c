/**
 * @file marquee.c
 * @brief Scrolling marquee message for the Flipper Zero.
 *
 * Renders a single line of text scrolling right-to-left, repeating seamlessly.
 *
 * Timing notes — these matter a lot on this hardware. The Flipper's screen is a
 * passive-matrix STN LCD with a slow pixel response, so it smears when content
 * changes faster than the pixels can settle. Two consequences:
 *
 *  1. We only push a frame when something actually changed (see `dirty`). Redrawing
 *     identical content at 30 Hz gives the panel no chance to settle and reads as
 *     shimmer.
 *  2. Moving 1 px very often is the *worst* case for this panel, not the smoothest:
 *     the pixels are in permanent transition. Moving a larger step less often, at the
 *     same average velocity, lets each frame settle and looks markedly sharper.
 *     `MarqueeModeCrisp` does the latter; `MarqueeModeSmooth` keeps the old behaviour
 *     so the two can be compared on real hardware.
 *
 * The scroll advances from the main loop, so there is a single writer. The draw
 * callback runs on the GUI service thread, so shared state is mutex-guarded.
 */

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>

#define MARQUEE_TEXT "Hi Mr. Hisashi"

/** Input poll interval. Kept short so keys stay responsive at any scroll speed. */
#define POLL_PERIOD_MS 20U

/** Blank space between repeats of the text, in pixels. */
#define REPEAT_GAP_PX 28

#define SPEED_MIN     1U
#define SPEED_MAX     8U
#define SPEED_DEFAULT 3U

/** Scroll velocity in pixels/second for a given speed setting. */
#define VELOCITY_PX_PER_SEC(speed) ((speed) * 15U)

/** Step size per update, per mode. Larger steps => fewer refreshes => less smear. */
#define STEP_SMOOTH_PX 1U
#define STEP_CRISP_PX  6U

/** Don't ask the panel for frames faster than this regardless of settings. */
#define MIN_INTERVAL_MS 25U

#define TEXT_BASELINE_Y 38
#define HINT_BASELINE_Y 62

typedef enum {
    MarqueeModeCrisp, /**< Chunky steps, fewer refreshes. Sharper on this LCD. */
    MarqueeModeSmooth, /**< 1 px steps. Smoother in principle, smears in practice. */
} MarqueeMode;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    int32_t offset; /**< Pixels scrolled so far. */
    uint8_t speed; /**< 1..8, maps to a velocity. */
    MarqueeMode mode;
    bool paused;
} MarqueeApp;

static uint8_t marquee_step_px(MarqueeMode mode) {
    return (mode == MarqueeModeCrisp) ? STEP_CRISP_PX : STEP_SMOOTH_PX;
}

/**
 * Interval between scroll updates, chosen so that both modes advance at the same
 * average velocity: interval = step / velocity.
 */
static uint32_t marquee_interval_ms(const MarqueeApp* app) {
    const uint32_t velocity = VELOCITY_PX_PER_SEC(app->speed);
    const uint32_t interval = (marquee_step_px(app->mode) * 1000U) / velocity;
    return MAX(interval, MIN_INTERVAL_MS);
}

static void marquee_draw_callback(Canvas* canvas, void* ctx) {
    MarqueeApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const int32_t offset = app->offset;
    const bool paused = app->paused;
    const uint8_t speed = app->speed;
    const MarqueeMode mode = app->mode;
    furi_mutex_release(app->mutex);

    const int32_t canvas_w = (int32_t)canvas_width(canvas);

    canvas_clear(canvas);

    /* Scrolling line. */
    canvas_set_font(canvas, FontPrimary);
    const int32_t text_w = (int32_t)canvas_string_width(canvas, MARQUEE_TEXT);
    const int32_t period = text_w + REPEAT_GAP_PX;

    /* Tile repeats from just off the left edge until past the right edge, so the
     * loop reads as one continuous ribbon with no visible seam. */
    for(int32_t x = -(offset % period); x < canvas_w; x += period) {
        canvas_draw_str(canvas, x, TEXT_BASELINE_Y, MARQUEE_TEXT);
    }

    /* Hint line. */
    canvas_set_font(canvas, FontSecondary);
    char hint[36];
    if(paused) {
        snprintf(hint, sizeof(hint), "PAUSED  OK: resume");
    } else {
        snprintf(
            hint,
            sizeof(hint),
            "%s  spd %u  ^:mode",
            (mode == MarqueeModeCrisp) ? "crisp" : "smooth",
            speed);
    }
    canvas_draw_str(canvas, 2, HINT_BASELINE_Y, hint);
}

static void marquee_input_callback(InputEvent* event, void* ctx) {
    MarqueeApp* app = ctx;
    furi_message_queue_put(app->event_queue, event, FuriWaitForever);
}

/** @return false when the app should exit. */
static bool marquee_handle_input(MarqueeApp* app, const InputEvent* event, bool* dirty) {
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) {
        return true;
    }
    if(event->key == InputKeyBack) {
        return false;
    }

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    switch(event->key) {
    case InputKeyOk:
        app->paused = !app->paused;
        break;
    case InputKeyRight:
        if(app->speed < SPEED_MAX) app->speed++;
        break;
    case InputKeyLeft:
        if(app->speed > SPEED_MIN) app->speed--;
        break;
    case InputKeyUp:
    case InputKeyDown:
        app->mode = (app->mode == MarqueeModeCrisp) ? MarqueeModeSmooth : MarqueeModeCrisp;
        break;
    default:
        break;
    }
    furi_mutex_release(app->mutex);

    *dirty = true; /* The hint line changed. */
    return true;
}

static void marquee_run(MarqueeApp* app) {
    uint32_t last_scroll = furi_get_tick();
    bool dirty = true; /* Paint the first frame. */

    for(bool is_running = true; is_running;) {
        InputEvent event;
        const FuriStatus status =
            furi_message_queue_get(app->event_queue, &event, POLL_PERIOD_MS);

        if(status == FuriStatusOk) {
            is_running = marquee_handle_input(app, &event, &dirty);
        }

        furi_mutex_acquire(app->mutex, FuriWaitForever);
        const bool paused = app->paused;
        const uint32_t interval_ticks = furi_ms_to_ticks(marquee_interval_ms(app));
        const uint8_t step = marquee_step_px(app->mode);
        furi_mutex_release(app->mutex);

        const uint32_t now = furi_get_tick();
        if(!paused && (now - last_scroll) >= interval_ticks) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->offset += step;
            /* Keep the offset bounded. The draw callback takes it modulo the repeat
             * period, so any large multiple is an equivalent position. */
            if(app->offset > (INT32_MAX / 2)) {
                app->offset = 0;
            }
            furi_mutex_release(app->mutex);
            last_scroll = now;
            dirty = true;
        }

        /* Only touch the panel when the image actually changed. Refreshing identical
         * content just keeps the LCD in transition and looks like shimmer. */
        if(dirty) {
            view_port_update(app->view_port);
            dirty = false;
        }
    }
}

static MarqueeApp* marquee_app_alloc(void) {
    MarqueeApp* app = malloc(sizeof(MarqueeApp));

    app->offset = 0;
    app->speed = SPEED_DEFAULT;
    app->mode = MarqueeModeCrisp;
    app->paused = false;

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, marquee_draw_callback, app);
    view_port_input_callback_set(app->view_port, marquee_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void marquee_app_free(MarqueeApp* app) {
    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);

    furi_message_queue_free(app->event_queue);
    furi_mutex_free(app->mutex);
    free(app);
}

int32_t marquee_app(void* p) {
    UNUSED(p);
    MarqueeApp* app = marquee_app_alloc();
    marquee_run(app);
    marquee_app_free(app);
    return 0;
}
