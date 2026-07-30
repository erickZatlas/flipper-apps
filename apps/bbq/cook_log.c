#include "cook_log.h"

#include <math.h>

#define LOG_DIR      EXT_PATH("apps_data/bbq")
#define FILENAME_LEN 32U
#define LINE_LEN     96U
#define CELL_LEN     16U
#define MAX_INDEX    999U

struct CookLog {
    File* file;
    char filename[FILENAME_LEN];
};

CookLog* cook_log_open(Storage* storage) {
    furi_assert(storage);

    storage_common_mkdir(storage, LOG_DIR);

    CookLog* log = malloc(sizeof(CookLog));
    log->file = storage_file_alloc(storage);
    log->filename[0] = '\0';

    /* FSOM_CREATE_NEW fails when the file exists, so it doubles as the existence
     * check while finding the next free index. */
    FuriString* path = furi_string_alloc();
    bool opened = false;
    for(uint32_t i = 1; i <= MAX_INDEX && !opened; i++) {
        snprintf(log->filename, sizeof(log->filename), "cook_%03lu.csv", (unsigned long)i);
        furi_string_printf(path, "%s/%s", LOG_DIR, log->filename);
        opened =
            storage_file_open(log->file, furi_string_get_cstr(path), FSAM_WRITE, FSOM_CREATE_NEW);
    }
    furi_string_free(path);

    if(!opened) {
        storage_file_free(log->file);
        free(log);
        return NULL;
    }

    const char* header = "t_seconds,pit_c,meat_c,event\n";
    storage_file_write(log->file, header, strlen(header));
    return log;
}

/** Renders a temperature, or an empty cell when the probe had no valid reading. */
static void cook_log_cell(float celsius, char* out, size_t out_size) {
    if(isnan(celsius)) {
        out[0] = '\0';
    } else {
        snprintf(out, out_size, "%.2f", (double)celsius);
    }
}

void cook_log_write(
    CookLog* log,
    uint32_t elapsed_seconds,
    float pit_celsius,
    float meat_celsius,
    const char* event) {
    if(log == NULL) return;

    char pit[CELL_LEN];
    char meat[CELL_LEN];
    cook_log_cell(pit_celsius, pit, sizeof(pit));
    cook_log_cell(meat_celsius, meat, sizeof(meat));

    char line[LINE_LEN];
    const int written = snprintf(
        line,
        sizeof(line),
        "%lu,%s,%s,%s\n",
        (unsigned long)elapsed_seconds,
        pit,
        meat,
        (event != NULL) ? event : "");

    if(written > 0) {
        storage_file_write(log->file, line, (size_t)written);
    }
}

void cook_log_close(CookLog* log) {
    if(log == NULL) return;
    storage_file_close(log->file);
    storage_file_free(log->file);
    free(log);
}

const char* cook_log_filename(const CookLog* log) {
    return (log != NULL) ? log->filename : "";
}
