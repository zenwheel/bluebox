/*
 * The shell and the Linux desktop (gtkshell.h): files shown in the file
 * manager, the Trash, and the focus handed to another process.
 *
 * Showing files: org.freedesktop.FileManager1's ShowItems on the session
 * bus (Nautilus, Dolphin, Nemo, Thunar and Caja answer it), which opens
 * their folder with them selected; with no file manager there, the folder
 * opened with xdg-open (or GIO's default handler), unselected.
 */
#include "gtkshell.h"

#ifdef __linux__

#include <gtk/gtk.h>
#include <string.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif

typedef struct {
    char **paths;
} reveal_job;

/* The first path's folder opened as the desktop opens folders. */
static void open_folder(char **paths)
{
    if (!paths || !paths[0])
        return;
    char *folder = g_path_get_dirname(paths[0]);
    fprintf(stderr, "shell: no file manager showed the items; opening %s\n", folder);
    char *argv[] = {"xdg-open", folder, NULL};
    GError *e = NULL;
    bool ok = g_find_program_in_path("xdg-open") &&
              g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                            NULL, NULL, NULL, &e);
    g_clear_error(&e);
    if (!ok) {
        char *uri = g_filename_to_uri(folder, NULL, NULL);
        ok = uri && g_app_info_launch_default_for_uri(uri, NULL, &e);
        if (!ok) {
            char *msg = g_strdup_printf("Could not open %s: %s", folder, e ? e->message : "no program opens folders");
            bbshell_say(msg);
            g_free(msg);
        }
        g_clear_error(&e);
        g_free(uri);
    }
    g_free(folder);
}

static void shown(GObject *source, GAsyncResult *result, gpointer data)
{
    reveal_job *job = data;
    GError *e = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &e);
    if (r) {
        g_variant_unref(r);
    } else {
        open_folder(job->paths);
        g_clear_error(&e);
    }
    g_strfreev(job->paths);
    g_free(job);
}

void bbshell_reveal(const char *paths)
{
    char **list = g_strsplit(paths ? paths : "", "\n", -1);
    GVariantBuilder uris;
    g_variant_builder_init(&uris, G_VARIANT_TYPE("as"));
    int n = 0;
    for (char **p = list; *p; p++) {
        if (!**p)
            continue;
        char *uri = g_filename_to_uri(*p, NULL, NULL);
        if (uri) {
            g_variant_builder_add(&uris, "s", uri);
            n++;
        }
        g_free(uri);
    }
    GDBusConnection *bus = n ? g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL) : NULL;
    if (!bus) {
        g_variant_builder_clear(&uris);
        open_folder(list);
        g_strfreev(list);
        return;
    }
    char *token = bbshell_activation_token();
    reveal_job *job = g_new0(reveal_job, 1);
    job->paths = list;
    /* No autostart: a desktop without a file manager on the bus gets
     * xdg-open at once rather than after D-Bus's timeout. */
    g_dbus_connection_call(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                           "org.freedesktop.FileManager1", "ShowItems",
                           g_variant_new("(ass)", &uris, token ? token : ""), NULL,
                           G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL, shown, job);
    g_free(token);
    g_object_unref(bus);
}

/* An interim Trash: GIO's, which follows the freedesktop.org Trash
 * specification (the home Trash, or a volume's own .Trash-UID).  The shell
 * calls it only through moveToTrash (ShellTrash.swift). */
bool bbshell_trash(const char *path, char *err, size_t errlen)
{
    GFile *f = g_file_new_for_path(path);
    GError *e = NULL;
    bool ok = g_file_trash(f, NULL, &e);
    if (!ok && err && errlen)
        g_strlcpy(err, e ? e->message : "it could not be moved to the Trash", errlen);
    g_clear_error(&e);
    g_object_unref(f);
    return ok;
}

char *bbshell_activation_token(void)
{
    char *token = bbshell_tray_take_token();
    if (token)
        return token;
    GdkDisplay *display = gdk_display_get_default();
    if (!display)
        return NULL;
    /* GDK asks the window system: an xdg-activation token on Wayland (good
     * while the shell had the last input), a startup ID with the time of
     * it on X11. */
#ifdef GDK_WINDOWING_X11
    /* No input yet (a session driven by a script): a startup ID of time 0
     * would tell the window manager not to focus the window at all. */
    if (GDK_IS_X11_DISPLAY(display) && gdk_x11_display_get_user_time(display) == 0)
        return NULL;
#endif
    GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(display);
    GAppInfo *me = g_app_info_create_from_commandline("bluebox", "Blue Box",
                                                      G_APP_INFO_CREATE_SUPPORTS_STARTUP_NOTIFICATION, NULL);
    token = me ? g_app_launch_context_get_startup_notify_id(G_APP_LAUNCH_CONTEXT(ctx), me, NULL) : NULL;
    if (me)
        g_object_unref(me);
    g_object_unref(ctx);
    return token;
}

#endif
