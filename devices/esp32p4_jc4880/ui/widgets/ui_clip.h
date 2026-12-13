/**
 * SimpleGo - ui_clip.h
 * Phone 19j: the Phone's clipboard. One piece of text, in RAM only: the
 * address of a link copied from a message, pasted by holding the message
 * field. The lock wipes it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>

/* text copied (the earlier copy zeroed); false: no memory */
bool ui_clip_set(const char *text);

/* the copy, or NULL */
const char *ui_clip_get(void);

/* zeroed and gone */
void ui_clip_wipe(void);
