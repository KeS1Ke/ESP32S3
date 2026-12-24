#pragma once

#include <stdint.h>

#include "settings_store.h"

/* Start the LVGL display, input, and UI task using settings already loaded by
 * main.c. Falls back to default settings when initial_settings is NULL. */
void ui_start(const settings_t *initial_settings);
