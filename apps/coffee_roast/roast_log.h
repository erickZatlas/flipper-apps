/**
 * @file roast_log.h
 * @brief CSV logging of a roast to the SD card.
 *
 * A roast is over in four or five minutes, so the point of logging isn't
 * capacity, it's comparability: you cannot repeat a roast you didn't record.
 * Files land in /ext/apps_data/coffee_roast/ and open in any spreadsheet.
 */

#pragma once

#include <furi.h>
#include <storage/storage.h>

typedef struct RoastLog RoastLog;

/**
 * Creates the next roast_NNN.csv and writes the header row.
 *
 * @param storage an open Storage record.
 * @return the log, or NULL if the file could not be created. Always check;
 *         logging is best-effort and the roast must continue without it.
 */
RoastLog* roast_log_open(Storage* storage);

/** Appends one sample. @p event may be NULL for an ordinary reading. */
void roast_log_write(
    RoastLog* log,
    float elapsed_seconds,
    float bean_celsius,
    float internal_celsius,
    float ror_celsius_per_min,
    const char* event);

/** Flushes, closes and frees. Safe to call with NULL. */
void roast_log_close(RoastLog* log);

/** @return the bare filename being written, for display. Empty if not open. */
const char* roast_log_filename(const RoastLog* log);
