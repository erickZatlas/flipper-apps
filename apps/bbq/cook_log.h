/**
 * @file cook_log.h
 * @brief CSV logging of a cook to the SD card.
 *
 * A brisket runs 8-14 hours, so unlike a roast the log is the only complete
 * record — no on-device buffer holds the whole thing at useful resolution.
 * Files land in /ext/apps_data/bbq/ and open in any spreadsheet.
 */

#pragma once

#include <furi.h>
#include <storage/storage.h>

typedef struct CookLog CookLog;

/**
 * Creates the next cook_NNN.csv and writes the header row.
 *
 * @return the log, or NULL if the file could not be created. Always check;
 *         logging is best-effort and the cook must continue without it.
 */
CookLog* cook_log_open(Storage* storage);

/**
 * Appends one sample. Pass NAN for a probe that faulted, which is written as an
 * empty cell so a spreadsheet reads it as a gap rather than as 0 degrees.
 * @p event may be NULL for an ordinary reading.
 */
void cook_log_write(
    CookLog* log,
    uint32_t elapsed_seconds,
    float pit_celsius,
    float meat_celsius,
    const char* event);

/** Flushes, closes and frees. Safe to call with NULL. */
void cook_log_close(CookLog* log);

/** @return the bare filename being written, for display. Empty if not open. */
const char* cook_log_filename(const CookLog* log);
