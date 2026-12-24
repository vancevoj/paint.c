/* update_internal.h - shared between update.c and update_flatpak.c. */
#ifndef UPDATE_INTERNAL_H
#define UPDATE_INTERNAL_H

#include "app_internal.h"

enum {
    UP_FP_UPDATED = 0,     /* the new version is installed */
    UP_FP_NOTHING,         /* the repository has nothing newer yet */
    UP_FP_FAILED,          /* err says why */
    UP_FP_NO_PORTAL,       /* no D-Bus or no Flatpak portal (very old flatpak) */
    UP_FP_CANCELLED
};

/* Update this Flatpak through org.freedesktop.portal.Flatpak and wait for
 * the result. progress receives 0 to 100; setting *cancel stops waiting.
 * Worker thread. */
int up_flatpak_update(pc_atomic_u32 *progress, pc_atomic_u32 *cancel, char *err, size_t cap);

#endif
