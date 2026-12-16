#include "external_brightness.h"
#include "controls.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum { Detect, Read, Write, CheckWrite };
enum { Bus, Hiddev, Usb };
static const char *selectors[] = {"--bus", "--hiddev", "--usb"};

typedef struct { int success; char output[32768]; } Reply;
typedef struct { ExternalDisplayKey key; int level; } BrightnessRestore;

static char *
trim(char *value)
{
	while (isspace((unsigned char)*value))
		++value;
	char *end = value + strlen(value);
	while (end > value && isspace((unsigned char)end[-1]))
		*--end = '\0';
	return value;
}

static int
same_display(const ExternalDisplayKey *a, const ExternalDisplayKey *b)
{
	return a->selector == b->selector && !strcmp(a->address, b->address) &&
	       !strcmp(a->connector, b->connector) && !memcmp(a->identity, b->identity, sizeof a->identity);
}

static void
add_display(ExternalBrightness *state, ExternalDisplay *displays, int *count, ExternalDisplay display)
{
	if (!display.key.address[0] || *count == ExternalDisplayLimit)
		return;
	const char *connector = display.key.connector;
	if (!strncmp(connector, "card", 4) && strchr(connector, '-'))
		connector = strchr(connector, '-') + 1;
	if (!strncmp(connector, "eDP-", 4) || !strncmp(connector, "LVDS-", 5) || !strncmp(connector, "DSI-", 4))
		return;
	for (int i = 0; i < *count; ++i)
		if (same_display(&displays[i].key, &display.key))
			return;
	if (display.key.connector[0])
		snprintf(display.port, sizeof display.port, "%s", display.key.connector);
	else
		snprintf(display.port, sizeof display.port, "%s %s",
		         display.key.selector == Bus ? "I²C bus" : "USB", display.key.address);
	const char *model = display.key.identity[1];
	snprintf(display.model, sizeof display.model, "%s", *model ? model : "External display");
	display.queued = -1;
	for (int i = 0; i < state->count; ++i) {
		const ExternalDisplay *old = &state->displays[i];
		if (same_display(&old->key, &display.key)) {
			if (old->serial)
				display = *old;
			else
				display.restore = old->restore;
			break;
		}
	}
	if (!display.serial)
		display.serial = ++state->serial;
	displays[(*count)++] = display;
}

static int
display_order(const void *first, const void *second)
{
	const ExternalDisplay *a = first, *b = second;
	int order = strcmp(a->port, b->port);
	return order ? order : strcmp(a->key.address, b->key.address);
}

static void
detected(ExternalBrightness *state, char *report)
{
	ExternalDisplay displays[ExternalDisplayLimit];
	ExternalDisplay display = {0};
	ExternalDisplayKey *key = &display.key;
	int count = 0, valid = 0;
	char *lines = report;
	while (lines) {
		char *line = trim(strsep(&lines, "\n"));
		if (!*line || !strncmp(line, "Display ", 8) || !strncmp(line, "Invalid display", 15)) {
			if (valid)
				add_display(state, displays, &count, display);
			valid = !strncmp(line, "Display ", 8) && isdigit((unsigned char)line[8]);
			display = (ExternalDisplay){0};
		} else if (valid) {
			unsigned bus, device;
			if (sscanf(line, "USB bus:device: %u:%u", &bus, &device) == 2) {
				key->selector = Usb;
				snprintf(key->address, sizeof key->address, "%u.%u", bus, device);
				continue;
			}
			char *value = strchr(line, ':');
			if (!value)
				continue;
			*value++ = '\0';
			value = trim(value);
			if (!strcmp(line, "I2C bus") && !strncmp(value, "/dev/i2c-", 9)) {
				key->selector = Bus;
				snprintf(key->address, sizeof key->address, "%s", value+9);
			} else if (!strcmp(line, "USB hiddev device") && !strncmp(value, "/dev/usb/hiddev", 15)) {
				key->selector = Hiddev;
				snprintf(key->address, sizeof key->address, "%s", value+15);
			} else if ((!strcmp(line, "DRM connector") || !strcmp(line, "DRM_connector")) && strcmp(value, "unknown")) {
				snprintf(key->connector, sizeof key->connector, "%s", value);
			} else if (!strcmp(line, "Monitor")) {
				for (int i = 0; i < 3 && value; ++i) {
					char *field = i < 2 ? strsep(&value, ":") : value;
					snprintf(key->identity[i], sizeof key->identity[i], "%s", trim(field));
				}
			}
		}
	}
	if (valid)
		add_display(state, displays, &count, display);
	qsort(displays, count, sizeof displays[0], display_order);
	memcpy(state->displays, displays, count * sizeof displays[0]);
	state->count = count;
}

static int
read_level(ExternalDisplay *display, char *report)
{
	for (char *line; (line = strsep(&report, "\n"));) {
		int value, maximum;
		if (sscanf(trim(line), "VCP 10 C %d %d", &value, &maximum) == 2 &&
		    maximum > 0 && maximum <= 65535 && value >= 0 && value <= maximum) {
			display->level = value;
			display->maximum = maximum;
			if (value > 0)
				display->restore = value;
			return 1;
		}
	}
	return 0;
}

static int
start(ExternalBrightness *state, int request, int target, int raw, int xfd, double now)
{
	int fd[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fd) < 0)
		return 0;
	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		signal(SIGCHLD, SIG_DFL);
		close(xfd);
		close(fd[0]);
		setenv("LC_ALL", "C", 1);
		char value[16];
		char *argv[16] = {"ddcutil", "--brief"};
		int n = 2;
		if (request != Detect) {
			ExternalDisplayKey *key = &state->displays[target].key;
			argv[n++] = (char *)selectors[key->selector];
			argv[n++] = key->address;
			static char *options[] = {"--mfg", "--model", "--sn"};
			for (int i = 0; i < 3; ++i)
				if (key->identity[i][0]) {
					argv[n++] = options[i];
					argv[n++] = key->identity[i];
				}
		}
		if (request == Write)
			argv[n++] = "--verify";
		argv[n++] = request == Detect ? "detect" : request == Write ? "setvcp" : "getvcp";
		if (request != Detect)
			argv[n++] = "10";
		if (request == Write) {
			snprintf(value, sizeof value, "%d", raw);
			argv[n++] = value;
		}
		argv[n] = NULL;
		Reply reply = {0};
		reply.success = controls_command(argv, reply.output, sizeof reply.output);
		ssize_t sent;
		do {
			sent = send(fd[1], &reply, sizeof reply, MSG_NOSIGNAL);
		} while (sent < 0 && errno == EINTR);
		_exit(sent == sizeof reply ? 0 : 1);
	}
	close(fd[1]);
	if (pid < 0) {
		close(fd[0]);
		return 0;
	}
	setpgid(pid, pid);
	state->fd = fd[0];
	state->pid = pid;
	state->request = request;
	state->target = target;
	state->raw = raw;
	state->deadline = now + 5;
	return 1;
}

void
external_brightness_cancel(ExternalBrightness *state)
{
	if (state->fd >= 0) {
		kill(-state->pid, SIGKILL);
		close(state->fd);
		state->fd = -1;
	}
}

int
external_brightness_tick(ExternalBrightness *state, int xfd, double now, int *changed)
{
	if (state->fd >= 0) {
		Reply reply;
		ssize_t bytes = recv(state->fd, &reply, sizeof reply, MSG_DONTWAIT);
		if (bytes < 0 && (errno == EAGAIN || errno == EINTR) && now < state->deadline)
			return 30;
		if (bytes < 0 && now >= state->deadline)
			kill(-state->pid, SIGKILL);
		close(state->fd);
		state->fd = -1;
		int ok = bytes == sizeof reply && reply.success;
		if (state->request == Detect) {
			if (ok)
				detected(state, reply.output);
			else
				state->count = 0;
		} else {
			ExternalDisplay *display = &state->displays[state->target];
			if (state->request == Write) {
				if (ok) {
					display->level = state->raw;
					if (state->raw > 0)
						display->restore = state->raw;
					display->read_failed = 0;
					display->write_failed = 0;
				} else {
					/* The monitor may have applied the write before verification failed. */
					if (start(state, CheckWrite, state->target, state->raw, xfd, now))
						return 30;
					display->write_failed = 1;
					display->next_read = now;
				}
			} else {
				int readable = ok && read_level(display, reply.output);
				if (!readable && display->read_failed) {
					display->maximum = 0;
					display->queued = -1;
					display->toggle = 0;
				}
				display->read_failed = !readable;
				if (state->request == CheckWrite)
					display->write_failed = !readable || display->level != state->raw;
				display->next_read = now + (!readable && display->maximum ? 1 : 5);
			}
		}
		*changed = 1;
	}
	if (now >= state->next_detect) {
		state->next_detect = now + 10;
		if (start(state, Detect, -1, 0, xfd, now))
			return 30;
		state->count = 0;
		*changed = 1;
	}
	double due = state->next_detect;
	for (int i = 0; i < state->count; ++i) {
		ExternalDisplay *display = &state->displays[i];
		if (!display->maximum || (display->queued < 0 && !display->toggle))
			continue;
		int raw;
		if (display->queued >= 0) {
			raw = (display->queued * display->maximum + 50) / 100;
			display->queued = -1;
		} else {
			int restore = display->restore > 0 ? display->restore : (display->maximum + 1) / 2;
			if (restore > display->maximum)
				restore = display->maximum;
			raw = display->level > 0 ? 0 : restore;
			display->toggle = 0;
		}
		if (raw != display->level) {
			if (start(state, Write, i, raw, xfd, now))
				return 30;
			display->write_failed = 1;
			display->next_read = now;
		}
		*changed = 1;
	}
	for (int i = 0; i < state->count; ++i) {
		ExternalDisplay *display = &state->displays[i];
		if (now >= display->next_read) {
			display->next_read = now + 5;
			if (start(state, Read, i, 0, xfd, now))
				return 30;
			display->maximum = 0;
			*changed = 1;
		}
		due = fmin(due, display->next_read);
	}
	return fmax(1, fmin(1000, ceil(1000 * (due-now))));
}

int
external_brightness_count(const ExternalBrightness *state)
{
	int count = 0;
	for (int i = 0; i < state->count; ++i)
		count += state->displays[i].maximum > 0;
	return count;
}

const ExternalDisplay *
external_brightness_row(const ExternalBrightness *state, int index)
{
	for (int i = 0; i < state->count; ++i) {
		const ExternalDisplay *display = &state->displays[i];
		if (display->maximum > 0 && index-- == 0)
			return display;
	}
	return NULL;
}

int
external_brightness_value(const ExternalBrightness *state, const ExternalDisplay *display)
{
	if (display->queued >= 0)
		return display->queued;
	int raw = display->level;
	if (state->fd >= 0 && (state->request == Write || state->request == CheckWrite) &&
	    display == &state->displays[state->target])
		raw = state->raw;
	return (raw * 100 + display->maximum/2) / display->maximum;
}

int
external_brightness_set(ExternalBrightness *state, unsigned serial, int value, int relative)
{
	for (int i = 0; i < state->count; ++i) {
		ExternalDisplay *display = &state->displays[i];
		if (display->maximum <= 0 || (serial && serial != display->serial))
			continue;
		if (relative)
			value += external_brightness_value(state, display);
		display->queued = value < 0 ? 0 : value > 100 ? 100 : value;
		display->toggle = 0;
		return 1;
	}
	return 0;
}

void
external_brightness_toggle(ExternalBrightness *state)
{
	for (int i = 0; i < state->count; ++i)
		if (state->displays[i].maximum > 0) {
			state->displays[i].toggle ^= 1;
			return;
		}
}

int
external_brightness_save(const ExternalBrightness *state, FILE *file)
{
	BrightnessRestore saved[ExternalDisplayLimit] = {0};
	for (int i = 0; i < state->count; ++i) {
		const ExternalDisplay *display = &state->displays[i];
		saved[i] = (BrightnessRestore){display->key, display->restore};
	}
	return fwrite(saved, sizeof saved, 1, file) == 1;
}

int
external_brightness_resume(ExternalBrightness *state, FILE *file)
{
	/* Earlier binaries ended the restart handoff before this section. */
	BrightnessRestore saved[ExternalDisplayLimit];
	size_t bytes = fread(saved, 1, sizeof saved, file);
	if (bytes != sizeof saved)
		return bytes == 0 && !ferror(file);
	for (int i = 0; i < ExternalDisplayLimit; ++i) {
		if (saved[i].level < 1 || saved[i].level > 65535)
			continue;
		ExternalDisplay *display = &state->displays[state->count++];
		display->key = saved[i].key;
		display->key.address[sizeof display->key.address - 1] = '\0';
		display->key.connector[sizeof display->key.connector - 1] = '\0';
		display->restore = saved[i].level;
	}
	return 1;
}
