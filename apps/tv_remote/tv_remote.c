/**
 * @file tv_remote.c
 * @brief Maps the Flipper's physical D-pad to a TV's navigation buttons.
 *
 * The stock infrared app presents a saved remote as a scrolling list, which is
 * unusable for navigating a TV menu: you scroll to "Up", press OK, then scroll
 * again. This app binds the Flipper's hardware keys straight through to the
 * corresponding TV commands, so navigation is one press per action.
 *
 * Deliberately brand-agnostic. It reads any saved .ir remote from
 * /ext/infrared and binds buttons by name, matching against a table of aliases
 * because community IR files name the same button inconsistently ("Up", "UP",
 * "Nav_Up", "Cursor_Up"). Nothing about a specific TV is compiled in, and no IR
 * codes are hardcoded.
 *
 * Note on why this can't be a zero-setup universal remote: the stock universal
 * remote works by brute-forcing every known code until the TV reacts, which is
 * fine for Power/Volume but not for navigation. A menu cursor needs sub-100ms
 * response rather than seconds of blasting, and since many brands share the NEC
 * protocol at differing addresses, spraying candidate "Up" codes risks the TV
 * acting on an unrelated command. So the brand is chosen once, up front.
 */

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <storage/storage.h>
#include <flipper_format/flipper_format.h>
#include <infrared/encoder_decoder/infrared.h>
#include <infrared/worker/infrared_transmit.h>

/* The infrared_signal_* helpers that read .ir files are present in the firmware
 * API but DISABLED for external apps, so a FAP cannot use them. Only
 * infrared_send / infrared_send_raw_ext are exported. We therefore parse the
 * .ir file ourselves with FlipperFormat and build the messages by hand. */

/** Upper bound on raw timing entries we'll accept for one button. */
#define MAX_RAW_TIMINGS 512U

#define IR_DIR       EXT_PATH("infrared")
#define IR_EXTENSION ".ir"

#define MAX_REMOTES     24U
#define REMOTE_NAME_LEN 40U
#define VISIBLE_ROWS    4U
#define SENT_FLASH_MS   500U
#define POLL_PERIOD_MS  50U

/** Logical TV buttons this app knows how to bind. */
typedef enum {
    TvBtnUp,
    TvBtnDown,
    TvBtnLeft,
    TvBtnRight,
    TvBtnOk,
    TvBtnBack,
    TvBtnVolUp,
    TvBtnVolDown,
    TvBtnChUp,
    TvBtnChDown,
    TvBtnMute,
    TvBtnMenu,
    TvBtnSource,
    TvBtnHome,
    TvBtnPower,
    TvBtnCount,
} TvButton;

#define MAX_ALIASES 5U

/**
 * Accepted names per logical button, already normalised (lowercase, only
 * alphanumerics plus '+'/'-' retained). '+' and '-' are kept deliberately so
 * "Vol+" and "Vol-" don't normalise to the same string.
 */
static const char* const tv_button_aliases[TvBtnCount][MAX_ALIASES] = {
    [TvBtnUp] = {"up", "navup", "cursorup", "arrowup", NULL},
    [TvBtnDown] = {"down", "navdown", "cursordown", "arrowdown", NULL},
    [TvBtnLeft] = {"left", "navleft", "cursorleft", "arrowleft", NULL},
    [TvBtnRight] = {"right", "navright", "cursorright", "arrowright", NULL},
    [TvBtnOk] = {"ok", "enter", "select", "naventer", NULL},
    [TvBtnBack] = {"back", "return", "exit", "prev", NULL},
    [TvBtnVolUp] = {"vol+", "volup", "volumeup", "volume+", NULL},
    [TvBtnVolDown] = {"vol-", "voldown", "volumedown", "volume-", NULL},
    [TvBtnChUp] = {"ch+", "chup", "channelup", "channel+", NULL},
    [TvBtnChDown] = {"ch-", "chdown", "channeldown", "channel-", NULL},
    [TvBtnMute] = {"mute", "silence", NULL, NULL, NULL},
    [TvBtnMenu] = {"menu", "settings", NULL, NULL, NULL},
    [TvBtnSource] = {"source", "input", "tvav", "av", NULL},
    [TvBtnHome] = {"home", "smarthub", "hub", NULL, NULL},
    [TvBtnPower] = {"power", "pwr", "powertoggle", "onoff", NULL},
};

static const char* const tv_button_labels[TvBtnCount] = {
    [TvBtnUp] = "Up",
    [TvBtnDown] = "Down",
    [TvBtnLeft] = "Left",
    [TvBtnRight] = "Right",
    [TvBtnOk] = "OK",
    [TvBtnBack] = "Back",
    [TvBtnVolUp] = "Vol +",
    [TvBtnVolDown] = "Vol -",
    [TvBtnChUp] = "Ch +",
    [TvBtnChDown] = "Ch -",
    [TvBtnMute] = "Mute",
    [TvBtnMenu] = "Menu",
    [TvBtnSource] = "Source",
    [TvBtnHome] = "Home",
    [TvBtnPower] = "Power",
};

/** Pages let 15 logical buttons fit on 5 physical keys. */
typedef enum {
    TvPageNav,
    TvPageMedia,
    TvPageSystem,
    TvPageCount,
} TvPage;

static const char* const tv_page_names[TvPageCount] = {
    [TvPageNav] = "Nav",
    [TvPageMedia] = "Vol/Ch",
    [TvPageSystem] = "System",
};

/** Physical key order: Up, Down, Left, Right, Ok. */
typedef enum {
    KeySlotUp,
    KeySlotDown,
    KeySlotLeft,
    KeySlotRight,
    KeySlotOk,
    KeySlotCount,
} KeySlot;

static const TvButton tv_page_map[TvPageCount][KeySlotCount] = {
    [TvPageNav] = {TvBtnUp, TvBtnDown, TvBtnLeft, TvBtnRight, TvBtnOk},
    [TvPageMedia] = {TvBtnVolUp, TvBtnVolDown, TvBtnChDown, TvBtnChUp, TvBtnMute},
    [TvPageSystem] = {TvBtnMenu, TvBtnSource, TvBtnBack, TvBtnHome, TvBtnPower},
};

typedef enum {
    ScreenPicker,
    ScreenRemote,
} Screen;

typedef struct {
    char names[MAX_REMOTES][REMOTE_NAME_LEN];
    uint8_t count;
} RemoteList;

typedef enum {
    TvSigNone,
    TvSigParsed,
    TvSigRaw,
} TvSigKind;

/** One bound button's transmittable signal, in whichever form the file used. */
typedef struct {
    TvSigKind kind;
    /* Parsed form. */
    InfraredMessage message;
    /* Raw form. */
    uint32_t* timings;
    uint32_t timings_count;
    uint32_t frequency;
    float duty_cycle;
} TvSignal;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    Storage* storage;

    Screen screen;
    RemoteList remotes;
    uint8_t selected; /**< Index into remotes.names. */
    uint8_t scroll; /**< First visible row in the picker. */

    char loaded_name[REMOTE_NAME_LEN];
    TvSignal bindings[TvBtnCount]; /**< kind == TvSigNone where the file had no match. */
    uint8_t bound_count;

    TvPage page;
    const char* last_sent; /**< Label of the last transmitted button, for feedback. */
    uint32_t last_sent_tick;
} TvRemoteApp;

/* ------------------------------------------------------------------ naming */

/**
 * Normalise a signal name for alias comparison: lowercase, dropping everything
 * except alphanumerics and '+'/'-'.
 */
static void tv_normalise(const char* in, char* out, size_t out_size) {
    size_t j = 0;
    for(size_t i = 0; in[i] != '\0' && j + 1 < out_size; i++) {
        const char c = in[i];
        if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-') {
            out[j++] = c;
        } else if(c >= 'A' && c <= 'Z') {
            out[j++] = (char)(c - 'A' + 'a');
        }
    }
    out[j] = '\0';
}

/** @return the logical button a signal name maps to, or TvBtnCount if none. */
static TvButton tv_match_button(const char* raw_name) {
    char norm[REMOTE_NAME_LEN];
    tv_normalise(raw_name, norm, sizeof(norm));
    if(norm[0] == '\0') return TvBtnCount;

    for(size_t b = 0; b < TvBtnCount; b++) {
        for(size_t a = 0; a < MAX_ALIASES; a++) {
            const char* alias = tv_button_aliases[b][a];
            if(alias == NULL) break;
            if(strcmp(norm, alias) == 0) return (TvButton)b;
        }
    }
    return TvBtnCount;
}

/* ------------------------------------------------------------- file loading */

static void tv_scan_remotes(TvRemoteApp* app) {
    app->remotes.count = 0;

    File* dir = storage_file_alloc(app->storage);
    if(storage_dir_open(dir, IR_DIR)) {
        FileInfo info;
        char name[REMOTE_NAME_LEN + 8];
        while(app->remotes.count < MAX_REMOTES &&
              storage_dir_read(dir, &info, name, sizeof(name))) {
            if(file_info_is_dir(&info)) continue;

            const size_t len = strlen(name);
            const size_t ext_len = strlen(IR_EXTENSION);
            if(len <= ext_len || strcmp(name + len - ext_len, IR_EXTENSION) != 0) continue;

            /* Store without the extension, for display. */
            const size_t stem = len - ext_len;
            const size_t copy = (stem < REMOTE_NAME_LEN - 1) ? stem : REMOTE_NAME_LEN - 1;
            memcpy(app->remotes.names[app->remotes.count], name, copy);
            app->remotes.names[app->remotes.count][copy] = '\0';
            app->remotes.count++;
        }
        storage_dir_close(dir);
    }
    storage_file_free(dir);
}

static void tv_unload_bindings(TvRemoteApp* app) {
    for(size_t i = 0; i < TvBtnCount; i++) {
        if(app->bindings[i].timings != NULL) {
            free(app->bindings[i].timings);
        }
        memset(&app->bindings[i], 0, sizeof(TvSignal));
        app->bindings[i].kind = TvSigNone;
    }
    app->bound_count = 0;
}

/** Little-endian byte array (as stored in .ir files) to a uint32. */
static uint32_t tv_bytes_to_u32(const uint8_t* bytes, uint8_t length) {
    uint32_t value = 0;
    for(uint8_t i = 0; i < length && i < 4U; i++) {
        value |= ((uint32_t)bytes[i]) << (8U * i);
    }
    return value;
}

/** Reads the body of a `type: parsed` block into @p out. */
static bool tv_read_parsed(FlipperFormat* ff, FuriString* tmp, TvSignal* out) {
    if(!flipper_format_read_string(ff, "protocol", tmp)) return false;

    const InfraredProtocol protocol = infrared_get_protocol_by_name(furi_string_get_cstr(tmp));
    if(!infrared_is_protocol_valid(protocol)) return false;

    const uint8_t addr_len = infrared_get_protocol_address_length(protocol);
    const uint8_t cmd_len = infrared_get_protocol_command_length(protocol);
    uint8_t addr[4] = {0};
    uint8_t cmd[4] = {0};

    if(addr_len > sizeof(addr) || cmd_len > sizeof(cmd)) return false;
    if(!flipper_format_read_hex(ff, "address", addr, addr_len)) return false;
    if(!flipper_format_read_hex(ff, "command", cmd, cmd_len)) return false;

    out->kind = TvSigParsed;
    out->message.protocol = protocol;
    out->message.address = tv_bytes_to_u32(addr, addr_len);
    out->message.command = tv_bytes_to_u32(cmd, cmd_len);
    out->message.repeat = false;
    return true;
}

/** Reads the body of a `type: raw` block into @p out, allocating the timings. */
static bool tv_read_raw(FlipperFormat* ff, TvSignal* out) {
    uint32_t frequency = 0;
    float duty_cycle = 0.0f;
    uint32_t count = 0;

    if(!flipper_format_read_uint32(ff, "frequency", &frequency, 1)) return false;
    if(!flipper_format_read_float(ff, "duty_cycle", &duty_cycle, 1)) return false;
    if(!flipper_format_get_value_count(ff, "data", &count)) return false;
    if(count == 0 || count > MAX_RAW_TIMINGS) return false;

    uint32_t* timings = malloc(count * sizeof(uint32_t));
    if(!flipper_format_read_uint32(ff, "data", timings, (uint16_t)count)) {
        free(timings);
        return false;
    }

    out->kind = TvSigRaw;
    out->timings = timings;
    out->timings_count = count;
    out->frequency = frequency;
    out->duty_cycle = duty_cycle;
    return true;
}

/**
 * Parses a .ir file, binding the first signal matching each logical button.
 *
 * FlipperFormat reads sequentially, searching forward for the requested key, so
 * skipping an unwanted block is just a matter of asking for the next "name".
 *
 * @return true if at least one button was bound.
 */
static bool tv_load_remote(TvRemoteApp* app, const char* stem) {
    tv_unload_bindings(app);

    FuriString* path = furi_string_alloc();
    furi_string_printf(path, "%s/%s%s", IR_DIR, stem, IR_EXTENSION);

    FlipperFormat* ff = flipper_format_file_alloc(app->storage);
    const bool opened = flipper_format_file_open_existing(ff, furi_string_get_cstr(path));
    furi_string_free(path);

    if(opened) {
        FuriString* name = furi_string_alloc();
        FuriString* tmp = furi_string_alloc();

        while(flipper_format_read_string(ff, "name", name)) {
            const TvButton btn = tv_match_button(furi_string_get_cstr(name));
            /* Unwanted or already bound: leave the rest of the block unread and
             * let the next "name" lookup skip over it. */
            if(btn == TvBtnCount || app->bindings[btn].kind != TvSigNone) continue;

            if(!flipper_format_read_string(ff, "type", tmp)) break;

            TvSignal signal;
            memset(&signal, 0, sizeof(signal));
            bool ok = false;
            if(furi_string_equal_str(tmp, "parsed")) {
                ok = tv_read_parsed(ff, tmp, &signal);
            } else if(furi_string_equal_str(tmp, "raw")) {
                ok = tv_read_raw(ff, &signal);
            }

            if(ok) {
                app->bindings[btn] = signal;
                app->bound_count++;
            }
        }

        furi_string_free(tmp);
        furi_string_free(name);
    }

    flipper_format_free(ff);

    strncpy(app->loaded_name, stem, REMOTE_NAME_LEN - 1);
    app->loaded_name[REMOTE_NAME_LEN - 1] = '\0';
    return app->bound_count > 0;
}

/* ------------------------------------------------------------------ drawing */

static void tv_draw_picker(Canvas* canvas, TvRemoteApp* app) {
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "Pick your TV remote");
    canvas_set_font(canvas, FontSecondary);

    if(app->remotes.count == 0) {
        canvas_draw_str(canvas, 2, 26, "No .ir remotes found in");
        canvas_draw_str(canvas, 2, 36, "/ext/infrared");
        canvas_draw_str(canvas, 2, 50, "Learn one first:");
        canvas_draw_str(canvas, 2, 60, "Infrared > Learn New Remote");
        return;
    }

    for(uint8_t row = 0; row < VISIBLE_ROWS; row++) {
        const uint8_t idx = app->scroll + row;
        if(idx >= app->remotes.count) break;

        const int32_t y = 22 + row * 11;
        if(idx == app->selected) {
            canvas_draw_box(canvas, 0, y - 9, 128, 11);
            canvas_set_color(canvas, ColorWhite);
        }
        canvas_draw_str(canvas, 4, y, app->remotes.names[idx]);
        if(idx == app->selected) {
            canvas_set_color(canvas, ColorBlack);
        }
    }

    char footer[32];
    snprintf(footer, sizeof(footer), "%u/%u  OK: open", app->selected + 1, app->remotes.count);
    canvas_draw_str(canvas, 2, 62, footer);
}

static void tv_draw_remote(Canvas* canvas, TvRemoteApp* app) {
    /* Header: which remote and which page. */
    canvas_set_font(canvas, FontSecondary);
    char header[48];
    snprintf(header, sizeof(header), "%s  [%s]", app->loaded_name, tv_page_names[app->page]);
    canvas_draw_str(canvas, 2, 8, header);
    canvas_draw_line(canvas, 0, 11, 127, 11);

    /* Cross layout mirroring the physical key positions. Unbound buttons render
     * in dashes so it's obvious the .ir file didn't provide them. */
    const TvButton* map = tv_page_map[app->page];
    char label[16];
    for(uint8_t slot = 0; slot < KeySlotCount; slot++) {
        const TvButton btn = map[slot];
        const bool bound = app->bindings[btn].kind != TvSigNone;
        if(bound) {
            snprintf(label, sizeof(label), "%s", tv_button_labels[btn]);
        } else {
            snprintf(label, sizeof(label), "-%s-", tv_button_labels[btn]);
        }

        int32_t x = 64;
        int32_t y = 34;
        Align ax = AlignCenter;
        const Align ay = AlignCenter;
        switch(slot) {
        case KeySlotUp:
            y = 21;
            break;
        case KeySlotDown:
            y = 47;
            break;
        case KeySlotLeft:
            x = 4;
            ax = AlignLeft;
            break;
        case KeySlotRight:
            x = 124;
            ax = AlignRight;
            break;
        default:
            break;
        }
        canvas_draw_str_aligned(canvas, x, y, ax, ay, label);
    }

    /* Footer: transmit feedback, else the control hint. */
    const uint32_t now = furi_get_tick();
    if(app->last_sent != NULL && (now - app->last_sent_tick) < furi_ms_to_ticks(SENT_FLASH_MS)) {
        char sent[32];
        snprintf(sent, sizeof(sent), "sent: %s", app->last_sent);
        canvas_draw_str(canvas, 2, 62, sent);
    } else {
        canvas_draw_str(canvas, 2, 62, "OK hold: page  Back hold: exit");
    }
}

static void tv_draw_callback(Canvas* canvas, void* ctx) {
    TvRemoteApp* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);
    if(app->screen == ScreenPicker) {
        tv_draw_picker(canvas, app);
    } else {
        tv_draw_remote(canvas, app);
    }

    furi_mutex_release(app->mutex);
}

static void tv_input_callback(InputEvent* event, void* ctx) {
    TvRemoteApp* app = ctx;
    furi_message_queue_put(app->event_queue, event, FuriWaitForever);
}

/* ------------------------------------------------------------ transmitting */

/** Transmits the signal bound to @p btn, if any. Must not run in the draw callback. */
static void tv_transmit(TvRemoteApp* app, TvButton btn) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const TvSignal signal = app->bindings[btn]; /* Shallow copy; timings not freed while in use. */
    furi_mutex_release(app->mutex);

    if(signal.kind == TvSigNone) return;

    if(signal.kind == TvSigParsed) {
        /* Some protocols only register on the TV after their minimum repeat count. */
        size_t repeats = infrared_get_protocol_min_repeat_count(signal.message.protocol);
        if(repeats == 0) repeats = 1;
        infrared_send(&signal.message, (int)repeats);
    } else {
        infrared_send_raw_ext(
            signal.timings, signal.timings_count, true, signal.frequency, signal.duty_cycle);
    }

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->last_sent = tv_button_labels[btn];
    app->last_sent_tick = furi_get_tick();
    furi_mutex_release(app->mutex);
}

/* --------------------------------------------------------------- input flow */

static void tv_picker_input(TvRemoteApp* app, const InputEvent* event, bool* running) {
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return;

    switch(event->key) {
    case InputKeyBack:
        *running = false;
        break;
    case InputKeyUp:
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        if(app->selected > 0) {
            app->selected--;
            if(app->selected < app->scroll) app->scroll = app->selected;
        }
        furi_mutex_release(app->mutex);
        break;
    case InputKeyDown:
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        if(app->selected + 1 < app->remotes.count) {
            app->selected++;
            if(app->selected >= app->scroll + VISIBLE_ROWS) {
                app->scroll = app->selected - VISIBLE_ROWS + 1;
            }
        }
        furi_mutex_release(app->mutex);
        break;
    case InputKeyOk:
        if(app->remotes.count == 0) break;
        /* Loading touches the filesystem, so do it outside the mutex, then
         * publish the result under it. */
        if(tv_load_remote(app, app->remotes.names[app->selected])) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->screen = ScreenRemote;
            app->page = TvPageNav;
            app->last_sent = NULL;
            furi_mutex_release(app->mutex);
        }
        break;
    default:
        break;
    }
}

static void tv_remote_input(TvRemoteApp* app, const InputEvent* event, bool* running) {
    /* Long presses: page cycle and exit. */
    if(event->type == InputTypeLong) {
        if(event->key == InputKeyOk) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->page = (TvPage)((app->page + 1) % TvPageCount);
            furi_mutex_release(app->mutex);
            return;
        }
        if(event->key == InputKeyBack) {
            *running = false;
            return;
        }
    }

    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return;

    /* Short Back sends the TV's own Back rather than leaving the app; holding
     * Back exits. Navigation needs Back far more often than exit does. */
    if(event->key == InputKeyBack) {
        tv_transmit(app, TvBtnBack);
        return;
    }

    KeySlot slot;
    switch(event->key) {
    case InputKeyUp:
        slot = KeySlotUp;
        break;
    case InputKeyDown:
        slot = KeySlotDown;
        break;
    case InputKeyLeft:
        slot = KeySlotLeft;
        break;
    case InputKeyRight:
        slot = KeySlotRight;
        break;
    case InputKeyOk:
        slot = KeySlotOk;
        break;
    default:
        return;
    }

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    const TvPage page = app->page;
    furi_mutex_release(app->mutex);

    tv_transmit(app, tv_page_map[page][slot]);
}

static void tv_run(TvRemoteApp* app) {
    for(bool running = true; running;) {
        InputEvent event;
        const FuriStatus status =
            furi_message_queue_get(app->event_queue, &event, POLL_PERIOD_MS);

        if(status == FuriStatusOk) {
            if(app->screen == ScreenPicker) {
                tv_picker_input(app, &event, &running);
            } else {
                tv_remote_input(app, &event, &running);
            }
        }

        /* Repaint at the poll rate: the "sent" flash expires on a timer, so the
         * display has to refresh without an input event arriving. */
        view_port_update(app->view_port);
    }
}

/* ------------------------------------------------------------ alloc / free */

static TvRemoteApp* tv_app_alloc(void) {
    TvRemoteApp* app = malloc(sizeof(TvRemoteApp));

    app->screen = ScreenPicker;
    app->selected = 0;
    app->scroll = 0;
    app->page = TvPageNav;
    app->bound_count = 0;
    app->last_sent = NULL;
    app->last_sent_tick = 0;
    app->loaded_name[0] = '\0';
    memset(app->bindings, 0, sizeof(app->bindings));
    memset(&app->remotes, 0, sizeof(app->remotes));

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->storage = furi_record_open(RECORD_STORAGE);

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, tv_draw_callback, app);
    view_port_input_callback_set(app->view_port, tv_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void tv_app_free(TvRemoteApp* app) {
    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);

    tv_unload_bindings(app);
    furi_record_close(RECORD_STORAGE);
    furi_message_queue_free(app->event_queue);
    furi_mutex_free(app->mutex);
    free(app);
}

int32_t tv_remote_app(void* p) {
    UNUSED(p);
    TvRemoteApp* app = tv_app_alloc();
    tv_scan_remotes(app);
    tv_run(app);
    tv_app_free(app);
    return 0;
}
