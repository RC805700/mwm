#ifndef MWM_TRAY_BRIGHTNESS_H
#define MWM_TRAY_BRIGHTNESS_H

#include "tray.h"

typedef struct {
	const char *id, *label;
	int value, minimum;
	gboolean adjustable;
} BrightnessRow;

void brightness_start(Tray *, int xfd);
void brightness_stop(Tray *);
void brightness_configure(Tray *, gboolean backlight_changed);
void brightness_show(Tray *);
void brightness_rescan(Tray *);
void brightness_tick(Tray *);
int brightness_count(const Tray *);
gboolean brightness_row(const Tray *, int index, BrightnessRow *);
gboolean brightness_external(const Tray *);
gboolean brightness_adjust_external(Tray *, int direction);
void brightness_set(Tray *, const char *id, int value);

#endif
