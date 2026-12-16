/* Start-up report of the flash layout the application runs in; see app_layout.c. */
#pragma once

#include <stdbool.h>

/* Log where the application runs and whether updates are possible in this
 * layout. Returns true when the application runs from an OTA slot and the
 * table has otadata. Reads the partition table only; changes nothing. */
bool app_layout_report(void);
