#include "tray_brightness.h"
#include "controls.h"

#include <stdio.h>
#include <string.h>

enum DdcRequest { DdcDetect, DdcRead, DdcWrite };

typedef struct {
	char *id, *label, *connector, *address;
	const char *selector;
	char **identity;
	int level, maximum, queued;
	gboolean write_failed;
	gint64 next_read;
} ExternalDisplay;

typedef struct {
	Tray *tray;
	GSubprocess *process;
	enum DdcRequest request;
	char *id;
	int raw;
	guint timeout;
} DdcJob;

struct TrayBrightness {
	Controls local;
	int xfd;
	guint local_timer;
	gboolean local_adjustable;
	GPtrArray *displays;
	DdcJob *job;
	gint64 next_detect;
};

static const char laptop[] = "laptop";
static void ddc_tick(Tray *);

static void
free_display(gpointer data)
{
	ExternalDisplay *display = data;
	g_free(display->id);
	g_free(display->label);
	g_free(display->connector);
	g_free(display->address);
	g_strfreev(display->identity);
	g_free(display);
}

static ExternalDisplay *
find_display(const TrayBrightness *state, const char *id)
{
	for (guint i = 0; i < state->displays->len; ++i) {
		ExternalDisplay *display = state->displays->pdata[i];
		if (!strcmp(display->id, id))
			return display;
	}
	return NULL;
}

static gboolean
internal_connector(const char *connector)
{
	const char *dash = strchr(connector, '-');
	if (g_str_has_prefix(connector, "card") && dash)
		connector = dash+1;
	return g_str_has_prefix(connector, "eDP-") || g_str_has_prefix(connector, "LVDS-") ||
	       g_str_has_prefix(connector, "DSI-");
}

static void
add_display(TrayBrightness *state, GPtrArray *displays, const char *selector, const char *address,
            const char *connector, const char *description)
{
	if (!address || !*address || (connector && internal_connector(connector)))
		return;
	g_autofree char *id = g_strdup_printf("%s/%s/%s/%s", selector, address, connector ? connector : "", description);
	ExternalDisplay *old = find_display(state, id);
	ExternalDisplay *display = g_new0(ExternalDisplay, 1);
	display->id = g_steal_pointer(&id);
	display->selector = selector;
	display->connector = g_strdup(connector);
	display->address = g_strdup(address);
	display->identity = g_strsplit(description, ":", 3);
	const char *model = g_strv_length(display->identity) > 1 ? display->identity[1] : "";
	g_autofree char *port = connector ? g_strdup(connector) : g_strdup_printf("%s %s",
	                         !strcmp(selector, "--bus") ? "I²C bus" : "USB", address);
	g_autofree char *label = g_strdup_printf("%s · %s", port, *model ? model : "External display");
	display->label = tray_label(label);
	display->queued = -1;
	if (old) {
		display->level = old->level;
		display->maximum = old->maximum;
		display->queued = old->queued;
		display->write_failed = old->write_failed;
		display->next_read = old->next_read;
	}
	g_ptr_array_add(displays, display);
}

static int
display_order(gconstpointer first, gconstpointer second)
{
	const ExternalDisplay *a = *(ExternalDisplay *const *)first, *b = *(ExternalDisplay *const *)second;
	/* Prefer connector order, falling back to the hardware address. */
	int order = g_strcmp0(a->connector, b->connector);
	return order ? order : strcmp(a->id, b->id);
}

static void
detected(TrayBrightness *state, const char *output)
{
	GPtrArray *displays = g_ptr_array_new_with_free_func(free_display);
	g_auto(GStrv) lines = g_strsplit(output, "\n", -1);
	gboolean valid = FALSE;
	const char *selector = NULL, *address = NULL, *connector = NULL, *description = "";
	char usb_address[32];
	for (guint i = 0; ; ++i) {
		char *line = lines[i] ? g_strstrip(lines[i]) : NULL;
		if (!line || !*line || g_str_has_prefix(line, "Display ") || g_str_has_prefix(line, "Invalid display")) {
			if (valid)
				add_display(state, displays, selector, address, connector, description);
			if (!line)
				break;
			valid = g_str_has_prefix(line, "Display ") && g_ascii_isdigit(line[8]);
			selector = address = connector = NULL;
			description = "";
		} else if (valid) {
			unsigned usb_bus, usb_device;
			if (sscanf(line, "USB bus:device: %u:%u", &usb_bus, &usb_device) == 2) {
				snprintf(usb_address, sizeof usb_address, "%u.%u", usb_bus, usb_device);
				selector = "--usb";
				address = usb_address;
				continue;
			}
			char *value = strchr(line, ':');
			if (!value)
				continue;
			*value++ = 0;
			value = g_strstrip(value);
			if (!strcmp(line, "I2C bus") && g_str_has_prefix(value, "/dev/i2c-")) {
				selector = "--bus";
				address = value + strlen("/dev/i2c-");
			} else if (!strcmp(line, "USB hiddev device") && g_str_has_prefix(value, "/dev/usb/hiddev")) {
				selector = "--hiddev";
				address = value + strlen("/dev/usb/hiddev");
			} else if ((!strcmp(line, "DRM connector") || !strcmp(line, "DRM_connector")) &&
			           *value && strcmp(value, "unknown")) {
				connector = value;
			} else if (!strcmp(line, "Monitor")) {
				description = value;
			}
		}
	}
	g_ptr_array_sort(displays, display_order);
	g_ptr_array_unref(state->displays);
	state->displays = displays;
}

static gboolean
ddc_level(const char *output, int *level, int *maximum)
{
	g_auto(GStrv) lines = g_strsplit(output, "\n", -1);
	for (guint i = 0; lines[i]; ++i) {
		int current, max;
		if (sscanf(g_strstrip(lines[i]), "VCP 10 C %d %d", &current, &max) == 2 &&
		    max > 0 && max <= 65535 && current >= 0 && current <= max) {
			*level = current;
			*maximum = max;
			return TRUE;
		}
	}
	return FALSE;
}

static void
write_failed(Tray *tray, ExternalDisplay *display)
{
	display->write_failed = TRUE;
	display->queued = -1;
	g_autofree char *message = g_strdup_printf("Could not change brightness on %s", display->label);
	tray_status(tray, TRUE, message);
}

static gboolean
ddc_timeout(gpointer data)
{
	DdcJob *job = data;
	job->timeout = 0;
	g_subprocess_force_exit(job->process);
	return G_SOURCE_REMOVE;
}

static void
ddc_cancel(TrayBrightness *state)
{
	DdcJob *job = g_steal_pointer(&state->job);
	if (job) {
		job->tray = NULL;
		g_subprocess_force_exit(job->process);
	}
}

static void
ddc_done(GObject *source, GAsyncResult *result, gpointer data)
{
	DdcJob *job = data;
	Tray *tray = job->tray;
	g_autoptr(GBytes) output = NULL;
	gboolean success = g_subprocess_communicate_finish(G_SUBPROCESS(source), result, &output, NULL, NULL) &&
	                   g_subprocess_get_successful(job->process);
	if (job->timeout)
		g_source_remove(job->timeout);
	if (tray) {
		TrayBrightness *state = tray->brightness;
		g_autofree char *report = success && g_bytes_get_size(output) ?
		                         g_strndup(g_bytes_get_data(output, NULL), g_bytes_get_size(output)) : g_strdup("");
		state->job = NULL;
		if (job->request == DdcDetect) {
			detected(state, report);
		} else {
			ExternalDisplay *display = find_display(state, job->id);
			if (job->request == DdcRead) {
				if (!success || !ddc_level(report, &display->level, &display->maximum)) {
					display->maximum = 0;
					display->queued = -1;
				}
			} else if (success) {
				display->level = job->raw;
			} else {
				write_failed(tray, display);
			}
		}
		tray_changed(tray);
		ddc_tick(tray);
	}
	g_object_unref(job->process);
	g_free(job->id);
	g_free(job);
}

static gboolean
ddc_start(Tray *tray, ExternalDisplay *display, enum DdcRequest request, int raw)
{
	char value[16];
	const char *argv[16] = {"ddcutil", "--brief"};
	int argc = 2;
	if (display) {
		argv[argc++] = display->selector;
		argv[argc++] = display->address;
		static const char *identity_options[] = {"--mfg", "--model", "--sn"};
		for (guint i = 0; display->identity[i]; ++i)
			if (*display->identity[i]) {
				argv[argc++] = identity_options[i];
				argv[argc++] = display->identity[i];
			}
	}
	if (request == DdcWrite)
		argv[argc++] = "--verify";
	argv[argc++] = request == DdcDetect ? "detect" : request == DdcRead ? "getvcp" : "setvcp";
	if (display)
		argv[argc++] = "10";
	if (request == DdcWrite) {
		snprintf(value, sizeof value, "%d", raw);
		argv[argc++] = value;
	}
	argv[argc] = NULL;
	g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
	                                                                   G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_setenv(launcher, "LC_ALL", "C", TRUE);
	GSubprocess *process = g_subprocess_launcher_spawnv(launcher, argv, NULL);
	if (!process)
		return FALSE;
	DdcJob *job = g_new0(DdcJob, 1);
	*job = (DdcJob){.tray = tray, .process = process, .request = request, .raw = raw,
	                .id = display ? g_strdup(display->id) : NULL};
	tray->brightness->job = job;
	job->timeout = g_timeout_add_seconds(5, ddc_timeout, job);
	g_subprocess_communicate_async(process, NULL, NULL, ddc_done, job);
	return TRUE;
}

static void
ddc_tick(Tray *tray)
{
	TrayBrightness *state = tray->brightness;
	if (state->job || tray->config.display_visibility == DisplaysNever)
		return;
	gint64 now = g_get_monotonic_time();
	if (now >= state->next_detect) {
		state->next_detect = now + 10 * G_USEC_PER_SEC;
		if (!ddc_start(tray, NULL, DdcDetect, 0) && state->displays->len) {
			g_ptr_array_set_size(state->displays, 0);
			tray_changed(tray);
		}
		return;
	}
	for (guint i = 0; i < state->displays->len; ++i) {
		ExternalDisplay *display = state->displays->pdata[i];
		if (display->queued >= 0) {
			int raw = (display->queued * display->maximum + 50) / 100;
			display->queued = -1;
			if (raw != display->level) {
				if (ddc_start(tray, display, DdcWrite, raw))
					return;
				write_failed(tray, display);
			}
		}
	}
	for (guint i = 0; i < state->displays->len; ++i) {
		ExternalDisplay *display = state->displays->pdata[i];
		if (!display->write_failed && now >= display->next_read) {
			display->next_read = now + 5 * G_USEC_PER_SEC;
			if (ddc_start(tray, display, DdcRead, 0))
				return;
			display->maximum = 0;
			tray_changed(tray);
		}
	}
}

static void
local_reaped(GPid pid, gint status, gpointer data)
{
	(void)pid;
	(void)status;
	(void)data;
}

static gboolean
local_tick(gpointer data)
{
	Tray *tray = data;
	TrayBrightness *state = tray->brightness;
	state->local_timer = 0;
	ControlJob *job = &state->local.jobs[ControlBrightness];
	pid_t running = job->fd >= 0 ? job->pid : 0;
	int changed = 0;
	int next = controls_tick(&state->local, &tray->config, 1u << ControlBrightness,
	                         state->xfd, shell_seconds(), &changed);
	if (job->fd >= 0 && job->pid != running)
		g_child_watch_add(job->pid, local_reaped, NULL);
	if (changed) {
		if (state->local.reading[ControlBrightness].failed)
			tray_status(tray, TRUE, "Could not change laptop display brightness");
		tray_changed(tray);
	}
	if (job->fd >= 0 || tray_panel_open(tray))
		state->local_timer = g_timeout_add(next, local_tick, tray);
	return G_SOURCE_REMOVE;
}

static void
refresh_local(Tray *tray)
{
	if (tray->brightness->local_timer)
		g_source_remove(tray->brightness->local_timer);
	local_tick(tray);
}

void
brightness_start(Tray *tray, int xfd)
{
	TrayBrightness *state = tray->brightness = g_new0(TrayBrightness, 1);
	state->xfd = xfd;
	state->displays = g_ptr_array_new_with_free_func(free_display);
	controls_init(&state->local);
	brightness_configure(tray, FALSE);
}

void
brightness_stop(Tray *tray)
{
	TrayBrightness *state = g_steal_pointer(&tray->brightness);
	ddc_cancel(state);
	if (state->local_timer)
		g_source_remove(state->local_timer);
	controls_reset(&state->local);
	g_ptr_array_unref(state->displays);
	g_free(state);
}

void
brightness_configure(Tray *tray, gboolean backlight_changed)
{
	TrayBrightness *state = tray->brightness;
	if (!state)
		return;
	if (backlight_changed)
		controls_reset(&state->local);
	g_autofree char *command = g_find_program_in_path("brightnessctl");
	state->local_adjustable = command != NULL;
	if (tray->config.display_visibility == DisplaysNever)
		brightness_rescan(tray);
	brightness_show(tray);
}

void
brightness_show(Tray *tray)
{
	TrayBrightness *state = tray->brightness;
	if (!state->job || state->job->request != DdcDetect)
		state->next_detect = 0;
	state->local.jobs[ControlBrightness].due = 0;
	refresh_local(tray);
	ddc_tick(tray);
}

void
brightness_rescan(Tray *tray)
{
	TrayBrightness *state = tray->brightness;
	if (!state)
		return;
	ddc_cancel(state);
	g_ptr_array_set_size(state->displays, 0);
	state->next_detect = 0;
	ddc_tick(tray);
	tray_changed(tray);
}

void
brightness_tick(Tray *tray)
{
	ddc_tick(tray);
}

static gboolean
adjustable(const ExternalDisplay *display)
{
	return display->maximum > 0 && !display->write_failed;
}

static int
external_value(const TrayBrightness *state, const ExternalDisplay *display)
{
	if (display->queued >= 0)
		return display->queued;
	int raw = display->level;
	if (state->job && state->job->request == DdcWrite && !strcmp(display->id, state->job->id))
		raw = state->job->raw;
	return (raw * 100 + display->maximum/2) / display->maximum;
}

int
brightness_count(const Tray *tray)
{
	const TrayBrightness *state = tray->brightness;
	int count = !!state->local.reading[ControlBrightness].available;
	for (guint i = 0; i < state->displays->len; ++i)
		count += adjustable(state->displays->pdata[i]);
	return count;
}

gboolean
brightness_row(const Tray *tray, int index, BrightnessRow *row)
{
	const TrayBrightness *state = tray->brightness;
	const ControlReading *local = &state->local.reading[ControlBrightness];
	if (local->available && index-- == 0) {
		*row = (BrightnessRow){.id = laptop, .label = "Laptop display", .minimum = local->minimum,
		                       .value = controls_value(&state->local, ControlBrightness),
		                       .adjustable = local->adjustable && state->local_adjustable};
		return TRUE;
	}
	for (guint i = 0; i < state->displays->len; ++i) {
		const ExternalDisplay *display = state->displays->pdata[i];
		if (adjustable(display) && index-- == 0) {
			*row = (BrightnessRow){.id = display->id, .label = display->label, .adjustable = TRUE,
			                       .value = external_value(state, display)};
			return TRUE;
		}
	}
	return FALSE;
}

gboolean
brightness_external(const Tray *tray)
{
	const TrayBrightness *state = tray->brightness;
	for (guint i = 0; i < state->displays->len; ++i)
		if (adjustable(state->displays->pdata[i]))
			return TRUE;
	return FALSE;
}

gboolean
brightness_adjust_external(Tray *tray, int direction)
{
	TrayBrightness *state = tray->brightness;
	for (guint i = 0; i < state->displays->len; ++i) {
		ExternalDisplay *display = state->displays->pdata[i];
		if (adjustable(display)) {
			int value = external_value(state, display) + direction * controls_step(&tray->config, ControlBrightness);
			brightness_set(tray, display->id, value);
			return TRUE;
		}
	}
	return FALSE;
}

void
brightness_set(Tray *tray, const char *id, int value)
{
	TrayBrightness *state = tray->brightness;
	if (!strcmp(id, laptop) && state->local_adjustable) {
		controls_set(&state->local, ControlBrightness, value);
		refresh_local(tray);
	} else {
		ExternalDisplay *display = find_display(state, id);
		if (!display || !adjustable(display))
			return;
		display->queued = CLAMP(value, 0, 100);
		ddc_tick(tray);
	}
	tray_changed(tray);
}
