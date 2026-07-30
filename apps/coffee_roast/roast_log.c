#include "roast_log.h"

#define LOG_DIR      EXT_PATH("apps_data/coffee_roast")
#define FILENAME_LEN 32U
#define LINE_LEN     96U
#define MAX_INDEX    999U

struct RoastLog {
    File* file;
    char filename[FILENAME_LEN];
};

RoastLog* roast_log_open(Storage* storage) {
    furi_assert(storage);

    storage_common_mkdir(storage, LOG_DIR);

    RoastLog* log = malloc(sizeof(RoastLog));
    log->file = storage_file_alloc(storage);
    log->filename[0] = '\0';

    /* Find the next free index. FSOM_CREATE_NEW fails if the file exists, which
     * doubles as the existence check, so no separate stat is needed. */
    FuriString* path = furi_string_alloc();
    bool opened = false;
    for(uint32_t i = 1; i <= MAX_INDEX && !opened; i++) {
        snprintf(log->filename, sizeof(log->filename), "roast_%03lu.csv", (unsigned long)i);
        furi_string_printf(path, "%s/%s", LOG_DIR, log->filename);
        opened = storage_file_open(
            log->file, furi_string_get_cstr(path), FSAM_WRITE, FSOM_CREATE_NEW);
    }
    furi_string_free(path);

    if(!opened) {
        storage_file_free(log->file);
        free(log);
        return NULL;
    }

    const char* header = "t_seconds,bean_c,internal_c,ror_c_per_min,event\n";
    storage_file_write(log->file, header, strlen(header));
    return log;
}

void roast_log_write(
    RoastLog* log,
    float elapsed_seconds,
    float bean_celsius,
    float internal_celsius,
    float ror_celsius_per_min,
    const char* event) {
    if(log == NULL) return;

    char line[LINE_LEN];
    const int written = snprintf(
        line,
        sizeof(line),
        "%.2f,%.2f,%.2f,%.2f,%s\n",
        (double)elapsed_seconds,
        (double)bean_celsius,
        (double)internal_celsius,
        (double)ror_celsius_per_min,
        (event != NULL) ? event : "");

    if(written > 0) {
        storage_file_write(log->file, line, (size_t)written);
    }
}

void roast_log_close(RoastLog* log) {
    if(log == NULL) return;
    storage_file_close(log->file);
    storage_file_free(log->file);
    free(log);
}

const char* roast_log_filename(const RoastLog* log) {
    return (log != NULL) ? log->filename : "";
}
