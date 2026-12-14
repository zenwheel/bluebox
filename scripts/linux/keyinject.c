/*
 * Keys pressed and let go of at set times, for keys-test.sh: through
 * GNOME Mutter's RemoteDesktop D-Bus API (a session that lasts the run)
 * with --mutter, else through the X server's XTEST extension (DISPLAY).
 * Each press and release is printed with the monotonic clock's time, the
 * clock `bluebox run --log keys` prints:
 *
 *   inject 1234.567 down 44
 *
 * Steps: sleep:MS, tap:CODE:MS (pressed, held MS, let go of), down:CODE,
 * up:CODE; CODE a Linux input event code (44 is Z).
 */
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static GDBusConnection *bus;
static char *session;
static Display *x;
static int (*fake_key)(Display *, unsigned, Bool, unsigned long);

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void ms(long m)
{
	struct timespec t = {m / 1000, (m % 1000) * 1000000};
	nanosleep(&t, NULL);
}

static GVariant *call(const char *path, const char *iface, const char *method, GVariant *args, const GVariantType *reply)
{
	GError *e = NULL;
	GVariant *r = g_dbus_connection_call_sync(bus, "org.gnome.Mutter.RemoteDesktop", path, iface, method, args,
	                                          reply, G_DBUS_CALL_FLAGS_NONE, -1, NULL, &e);
	if (!r) {
		fprintf(stderr, "keyinject: %s: %s\n", method, e->message);
		exit(1);
	}
	return r;
}

static void key(unsigned code, int down)
{
	if (bus) {
		g_variant_unref(call(session, "org.gnome.Mutter.RemoteDesktop.Session", "NotifyKeyboardKeycode",
		                     g_variant_new("(ub)", code, down), NULL));
	} else {
		fake_key(x, code + 8, down, 0);
		XFlush(x);
	}
	printf("inject %.3f %s %u\n", now(), down ? "down" : "up", code);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	int first = 1;
	if (argc > 1 && !strcmp(argv[1], "--mutter")) {
		first = 2;
		GError *e = NULL;
		bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &e);
		if (!bus) {
			fprintf(stderr, "keyinject: no session bus: %s\n", e->message);
			return 1;
		}
		GVariant *r = call("/org/gnome/Mutter/RemoteDesktop", "org.gnome.Mutter.RemoteDesktop", "CreateSession",
		                   NULL, G_VARIANT_TYPE("(o)"));
		g_variant_get(r, "(o)", &session);
		g_variant_unref(r);
		g_variant_unref(call(session, "org.gnome.Mutter.RemoteDesktop.Session", "Start", NULL, NULL));
	} else {
		void *xtst = dlopen("libXtst.so.6", RTLD_NOW);
		fake_key = xtst ? (int (*)(Display *, unsigned, Bool, unsigned long))dlsym(xtst, "XTestFakeKeyEvent") : NULL;
		x = XOpenDisplay(NULL);
		if (!fake_key || !x) {
			fprintf(stderr, "keyinject: no X display with XTEST\n");
			return 1;
		}
	}
	for (int i = first; i < argc; i++) {
		unsigned c;
		long m;
		if (sscanf(argv[i], "sleep:%ld", &m) == 1) {
			ms(m);
		} else if (sscanf(argv[i], "tap:%u:%ld", &c, &m) == 2) {
			key(c, 1);
			ms(m);
			key(c, 0);
		} else if (sscanf(argv[i], "down:%u", &c) == 1) {
			key(c, 1);
		} else if (sscanf(argv[i], "up:%u", &c) == 1) {
			key(c, 0);
		} else {
			fprintf(stderr, "keyinject: unknown step %s\n", argv[i]);
			return 2;
		}
	}
	return 0;
}
