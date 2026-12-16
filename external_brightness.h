#ifndef MWM_EXTERNAL_BRIGHTNESS_H
#define MWM_EXTERNAL_BRIGHTNESS_H

#include <sys/types.h>

enum { ExternalDisplayLimit = 64 };

typedef struct {
	unsigned serial;
	char address[32], connector[64], port[64], model[96];
	char identity[3][96];
	int selector, level, maximum, queued, read_failed, write_failed;
	double next_read;
} ExternalDisplay;

typedef struct {
	ExternalDisplay displays[ExternalDisplayLimit];
	unsigned serial;
	int count, fd, request, target, raw;
	pid_t pid;
	double next_detect, deadline;
} ExternalBrightness;

void external_brightness_cancel(ExternalBrightness *);
int external_brightness_tick(ExternalBrightness *, int xfd, double now, int *changed);
int external_brightness_count(const ExternalBrightness *);
const ExternalDisplay *external_brightness_row(const ExternalBrightness *, int index);
int external_brightness_value(const ExternalBrightness *, const ExternalDisplay *);
int external_brightness_set(ExternalBrightness *, unsigned serial, int value, int relative);

#endif
