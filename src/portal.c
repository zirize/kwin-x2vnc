/* Capture backend on the InputCapture portal and libei: needs no access to /dev/input. See docs/portal.md. */
#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <glob.h>
#include <libei.h>
#include <linux/input-event-codes.h>
#include <string.h>

#include "x2vnc.h"

#define PORTAL "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define IFACE "org.freedesktop.portal.InputCapture"
#define KEYBOARD_POINTER (1u | 2u)
#define CALL_MS 5000
#define ARMED_MS 1500           /* how long an edge report waits for the push that crosses */
#define SCROLL_NOTCH 15.0       /* libei scroll distance taken as one wheel notch */

typedef void (*Done)(GVariant *results);

static char *session;
static struct ei *ei;
static bool ready;              /* barriers are set, the session can be enabled */
static Rfb *armed;              /* waits for the push that crosses */
static guint arm_timer;
static bool capturing;
static double scroll_x, scroll_y;
static GArray *barriers;        /* of int[4] */
static guint32 zone_set;

static void get_zones(void);
static void portal_release(const double *point);
static void close_orphan(void);

/* -- calls -- */

static GVariant *call(const char *method, GVariant *args, GError **error)
{
    return g_dbus_connection_call_sync(bus, PORTAL, PATH, IFACE, method, args, NULL, G_DBUS_CALL_FLAGS_NONE,
                                       CALL_MS, NULL, error);
}

typedef struct {
    guint subscription;
    const char *method;
    Done done;
} Request;

static void on_response(GDBusConnection *c, G_GNUC_UNUSED const char *sender, G_GNUC_UNUSED const char *path,
                        G_GNUC_UNUSED const char *iface, G_GNUC_UNUSED const char *name, GVariant *params, void *data)
{
    Request r = *(Request *)data;
    guint32 code;
    g_autoptr(GVariant) results = NULL;

    g_dbus_connection_signal_unsubscribe(c, r.subscription);        /* data may be gone from here on */
    if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(ua{sv})")))
        fail(1, "portal: %s: strange answer", r.method);
    g_variant_get(params, "(u@a{sv})", &code, &results);
    if (code == 1)
        fail(0, "portal: permission was denied");                   /* 0: do not start again and ask again */
    if (code)
        fail(1, "portal: %s failed", r.method);
    r.done(results);
}

/* Prepare for a method that answers through a Request object. Its token goes into OPTIONS. */
static void expect(const char *method, GVariantBuilder *options, Done done)
{
    static unsigned serial;
    g_autofree char *token = g_strdup_printf("x2vnc%u", ++serial);
    g_autofree char *sender = g_strdelimit(g_strdup(g_dbus_connection_get_unique_name(bus) + 1), ".", '_');
    g_autofree char *path = g_strdup_printf(PATH "/request/%s/%s", sender, token);
    Request *r = g_new0(Request, 1);

    r->method = method;
    r->done = done;
    r->subscription = g_dbus_connection_signal_subscribe(bus, PORTAL, "org.freedesktop.portal.Request", "Response",
                                                         path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_response, r, g_free);
    g_variant_builder_add(options, "{sv}", "handle_token", g_variant_new_string(token));
}

static void request(const char *method, GVariant *args)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = call(method, args, &error);
    if (!reply)
        fail(1, "portal: %s: %s", method, error->message);
}

#define OPTIONS(name) g_auto(GVariantBuilder) name = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_VARDICT)

/* -- session setup -- */

static char *token_file(void)
{
    return g_build_filename(g_get_user_state_dir(), "x2vnc", "restore_token", NULL);
}

static void on_barriers(GVariant *results)
{
    g_autoptr(GVariant) failed = g_variant_lookup_value(results, "failed_barriers", G_VARIANT_TYPE("au"));
    static bool said;
    if (failed && g_variant_n_children(failed) >= barriers->len)
        fail(1, "portal: no usable screen edge");
    ready = true;
    if (!said)
        say("portal session ready");
    said = true;
}

/* Load the barriers. This also ends an earlier Enable, until the next one. */
static void set_barriers(void)
{
    OPTIONS(options);
    GVariantBuilder list;

    ready = false;
    if (!session)
        return;
    g_variant_builder_init(&list, G_VARIANT_TYPE("aa{sv}"));
    for (guint i = 0; i < barriers->len; i++) {
        const int *p = &g_array_index(barriers, int, 4 * i);
        g_variant_builder_open(&list, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&list, "{sv}", "barrier_id", g_variant_new_uint32(i + 1));
        g_variant_builder_add(&list, "{sv}", "position", g_variant_new("(iiii)", p[0], p[1], p[2], p[3]));
        g_variant_builder_close(&list);
    }
    expect("SetPointerBarriers", &options, on_barriers);
    request("SetPointerBarriers", g_variant_new("(oa{sv}aa{sv}u)", session, &options, &list, zone_set));
}

static void on_zones(GVariant *results)
{
    g_autoptr(GVariant) zones = g_variant_lookup_value(results, "zones", G_VARIANT_TYPE("a(uuii)"));
    GVariantIter iter;
    guint32 w, h;
    gint32 x, y;

    if (!zones || !g_variant_lookup(results, "zone_set", "u", &zone_set))
        fail(1, "portal: GetZones: strange answer");
    /* Only whole outer edges are accepted, so a corner takes the two that meet there. They are enabled when the
     * KWin script reports the pointer. Edges between two screens are refused, which is harmless. */
    g_array_set_size(barriers, 0);
    g_variant_iter_init(&iter, zones);
    while (g_variant_iter_next(&iter, "(uuii)", &w, &h, &x, &y)) {
        int right = x + (int)w, bottom = y + (int)h;
        int level[4] = {x, opt.dy < 0 ? y : bottom, right - 1, opt.dy < 0 ? y : bottom};
        int upright[4] = {opt.dx < 0 ? x : right, y, opt.dx < 0 ? x : right, bottom - 1};
        if (opt.dy)
            g_array_append_vals(barriers, level, 1);
        if (opt.dx)
            g_array_append_vals(barriers, upright, 1);
    }
    set_barriers();
}

static void get_zones(void)
{
    OPTIONS(options);
    ready = false;
    expect("GetZones", &options, on_zones);
    request("GetZones", g_variant_new("(oa{sv})", session, &options));
}

/* -- events -- */

static bool portal_armed(void)
{
    return armed != NULL;
}

/* Drop an arm() that has not been followed by a crossing. */
static void disarm(void)
{
    if (arm_timer)
        g_source_remove(arm_timer);
    arm_timer = 0;
    g_clear_pointer(&armed, rfb_close);
}

static gboolean on_arm_timeout(G_GNUC_UNUSED void *data)
{
    arm_timer = 0;
    say("at the edge, but not pushed any further: not entering");
    disarm();
    set_barriers();
    return G_SOURCE_REMOVE;
}

/* Collect fractions into whole notches. libei counts down as positive. */
static void wheel(double dx, double dy)
{
    scroll_x += CLAMP(dx, -100, 100);
    scroll_y += CLAMP(dy, -100, 100);
    int x = (int)scroll_x, y = (int)scroll_y;
    scroll_x -= x;
    scroll_y -= y;
    input_wheel(x, -y);
}

static void on_event(struct ei_event *event)
{
    enum ei_event_type type = ei_event_get_type(event);

    if (type == EI_EVENT_SEAT_ADDED) {
        ei_seat_bind_capabilities(ei_event_get_seat(event), EI_DEVICE_CAP_POINTER, EI_DEVICE_CAP_KEYBOARD,
                                  EI_DEVICE_CAP_SCROLL, EI_DEVICE_CAP_BUTTON, NULL);
    } else if (type == EI_EVENT_DISCONNECT) {
        fail(1, "portal: KWin closed the input connection");
    } else if (type == EI_EVENT_DEVICE_START_EMULATING) {
        if (capturing)
            return;                             /* it comes once per device */
        Rfb *rfb = g_steal_pointer(&armed);
        capturing = true;
        disarm();
        scroll_x = scroll_y = 0;
        if (rfb)
            begin(rfb, "portal");
        else                                    /* crossed just as the arming ran out */
            portal_release(NULL);
    } else if (!crossed_over()) {
        return;                                 /* the tail of a capture already left */
    } else if (type == EI_EVENT_POINTER_MOTION) {
        input_motion(ei_event_pointer_get_dx(event), ei_event_pointer_get_dy(event));
    } else if (type == EI_EVENT_BUTTON_BUTTON) {
        input_key(ei_event_button_get_button(event), ei_event_button_get_is_press(event));
    } else if (type == EI_EVENT_KEYBOARD_KEY) {
        input_key(ei_event_keyboard_get_key(event), ei_event_keyboard_get_key_is_press(event));
    } else if (type == EI_EVENT_SCROLL_DISCRETE) {
        wheel(ei_event_scroll_get_discrete_dx(event) / 120.0, ei_event_scroll_get_discrete_dy(event) / 120.0);
    } else if (type == EI_EVENT_SCROLL_DELTA) {
        wheel(ei_event_scroll_get_dx(event) / SCROLL_NOTCH, ei_event_scroll_get_dy(event) / SCROLL_NOTCH);
    }
}

static gboolean on_ei(G_GNUC_UNUSED int fd, G_GNUC_UNUSED GIOCondition condition, G_GNUC_UNUSED void *data)
{
    struct ei_event *event;
    ei_dispatch(ei);
    while ((event = ei_get_event(ei))) {
        on_event(event);
        ei_event_unref(event);                  /* libei stalls on events kept */
    }
    return G_SOURCE_CONTINUE;
}

static void on_signal(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *sender, G_GNUC_UNUSED const char *path,
                      G_GNUC_UNUSED const char *iface, const char *name, GVariant *params, G_GNUC_UNUSED void *data)
{
    if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(oa{sv})")))
        return;
    g_autoptr(GVariant) handle = g_variant_get_child_value(params, 0);
    if (strcmp(g_variant_get_string(handle, NULL), session) != 0)
        return;
    if (strcmp(name, "ZonesChanged") == 0) {
        capturing = ready = false;              /* KWin has ended it already */
        disarm();
        leave("the screens changed", false);
        get_zones();
    } else if (capturing) {                     /* Deactivated, Disabled */
        capturing = false;
        leave("KWin ended the capture", false);
    }
}

static void on_closed(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *sender, G_GNUC_UNUSED const char *path,
                      G_GNUC_UNUSED const char *iface, G_GNUC_UNUSED const char *name, G_GNUC_UNUSED GVariant *params,
                      G_GNUC_UNUSED void *data)
{
    fail(1, "portal: the session was closed");
}

/* -- the session begins -- */

static void on_session(const char *handle, GVariant *results)
{
    static const char *const names[] = {"Deactivated", "Disabled", "ZonesChanged"};
    guint32 capabilities = KEYBOARD_POINTER;
    g_autofree char *token = NULL;
    g_autoptr(GError) error = NULL;
    g_autoptr(GUnixFDList) fds = NULL;

    g_variant_lookup(results, "capabilities", "u", &capabilities);
    if ((capabilities & KEYBOARD_POINTER) != KEYBOARD_POINTER)
        fail(1, "portal: mouse and keyboard were not both granted");
    session = g_strdup(handle);
    if (g_variant_lookup(results, "restore_token", "s", &token)) {      /* single use: replaced at every start */
        g_autofree char *path = token_file(), *dir = g_path_get_dirname(path);
        g_mkdir_with_parents(dir, 0700);
        g_file_set_contents_full(path, token, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        g_dbus_connection_signal_subscribe(bus, PORTAL, IFACE, names[i], PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                           on_signal, NULL, NULL);
    g_dbus_connection_signal_subscribe(bus, PORTAL, "org.freedesktop.portal.Session", "Closed", session, NULL,
                                       G_DBUS_SIGNAL_FLAGS_NONE, on_closed, NULL, NULL);
    g_autoptr(GVariant) reply = g_dbus_connection_call_with_unix_fd_list_sync(
        bus, PORTAL, PATH, IFACE, "ConnectToEIS", g_variant_new("(oa{sv})", session, NULL), G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, &fds, NULL, &error);
    gint32 index = 0;
    if (reply)
        g_variant_get(reply, "(h)", &index);
    int fd = reply && fds ? g_unix_fd_list_get(fds, index, &error) : -1;
    if (fd < 0)
        fail(1, "portal: ConnectToEIS: %s", error ? error->message : "no connection");
    ei = ei_new_receiver(NULL);
    ei_configure_name(ei, "x2vnc");
    if (ei_setup_backend_fd(ei, fd) != 0)       /* takes the fd over */
        fail(1, "portal: libei refused the portal's connection");
    g_unix_fd_add(ei_get_fd(ei), G_IO_IN | G_IO_HUP | G_IO_ERR, on_ei, NULL);
    get_zones();
}

static void on_created(GVariant *results)       /* version 1 */
{
    g_autofree char *handle = NULL;
    if (!g_variant_lookup(results, "session_handle", "s", &handle)
            && !g_variant_lookup(results, "session_handle", "o", &handle))
        fail(1, "portal: CreateSession: no session");
    on_session(handle, results);
}

static char *new_handle;

static void on_started(GVariant *results)       /* version 2 */
{
    on_session(new_handle, results);
}

static void create_session(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *name,
                           G_GNUC_UNUSED const char *owner, G_GNUC_UNUSED void *data)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) value = NULL, created = NULL, results = NULL;
    OPTIONS(options);
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
        bus, PORTAL, PATH, "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", IFACE, "version"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, &error);
    if (!reply)
        fail(1, "portal: no InputCapture support (%s)", error->message);
    g_variant_get(reply, "(v)", &value);

    if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32) && g_variant_get_uint32(value) < 2) {
        g_variant_builder_add(&options, "{sv}", "capabilities", g_variant_new_uint32(KEYBOARD_POINTER));
        g_variant_builder_add(&options, "{sv}", "session_handle_token", g_variant_new_string("x2vnc"));
        expect("CreateSession", &options, on_created);
        request("CreateSession", g_variant_new("(sa{sv})", "", &options));
        return;
    }
    g_auto(GVariantBuilder) first = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&first, "{sv}", "session_handle_token", g_variant_new_string("x2vnc"));
    created = call("CreateSession2", g_variant_new("(a{sv})", &first), &error);
    if (!created)
        fail(1, "portal: CreateSession2: %s", error->message);
    if (g_variant_is_of_type(created, G_VARIANT_TYPE("(a{sv})")))
        results = g_variant_get_child_value(created, 0);
    if (!results || (!g_variant_lookup(results, "session_handle", "o", &new_handle)
                     && !g_variant_lookup(results, "session_handle", "s", &new_handle)))
        fail(1, "portal: CreateSession2: no session");
    g_variant_builder_add(&options, "{sv}", "capabilities", g_variant_new_uint32(KEYBOARD_POINTER));
    g_variant_builder_add(&options, "{sv}", "persist_mode", g_variant_new_uint32(2));
    g_autofree char *path = token_file(), *token = NULL;
    if (g_file_get_contents(path, &token, NULL, NULL) && g_utf8_validate(token, -1, NULL))
        g_variant_builder_add(&options, "{sv}", "restore_token", g_variant_new_string(token));
    expect("Start", &options, on_started);
    request("Start", g_variant_new("(osa{sv})", new_handle, "", &options));
}

/* If the portal dies during a capture, its KDE half lives on, and KWin keeps the keyboard. End the session there. */
static void close_orphan(void)
{
    if (!session)
        return;
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.impl.portal.desktop.kde", session, "org.freedesktop.impl.portal.Session", "Close", NULL, NULL,
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, NULL, NULL);
}

static void on_portal_gone(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *name, G_GNUC_UNUSED void *data)
{
    close_orphan();
    fail(1, "portal: not available, or it went away");
}

/* -- interface used by the daemon -- */

static void portal_start(void)
{
    barriers = g_array_new(FALSE, FALSE, 4 * sizeof(int));
    g_bus_watch_name_on_connection(bus, PORTAL, G_BUS_NAME_WATCHER_FLAGS_AUTO_START, create_session, on_portal_gone,
                                   NULL, NULL);
}

static bool portal_arm(Rfb *rfb, GError **error)
{
    g_autoptr(GError) why = NULL;
    if (!ready) {
        g_set_error(error, RFB_ERROR, RFB_ERROR_FAILED, "the portal session is not ready (is its dialog waiting?)");
        return false;
    }
    g_autoptr(GVariant) reply = call("Enable", g_variant_new("(oa{sv})", session, NULL), &why);
    if (!reply) {
        g_set_error(error, RFB_ERROR, RFB_ERROR_FAILED, "Enable: %s", why->message);
        return false;
    }
    armed = rfb;
    arm_timer = g_timeout_add(ARMED_MS, on_arm_timeout, NULL);
    return true;
}

static bool portal_held(void)
{
    return false;                               /* unknown here; only the hotkey asks, and it cannot cross over */
}

/* Lock keys that are on now. KWin tells only from Plasma 6.7 on, so read the LEDs. */
static int portal_locks(int codes[2])
{
    static const struct { const char *leds; int code; } locks[] = {
        {"/sys/class/leds/*::capslock/brightness", KEY_CAPSLOCK}, {"/sys/class/leds/*::numlock/brightness", KEY_NUMLOCK}};
    int n = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(locks); i++) {
        glob_t found;
        bool on = false;
        if (glob(locks[i].leds, 0, NULL, &found) == 0)
            for (size_t j = 0; j < found.gl_pathc && !on; j++) {
                g_autofree char *text = NULL;
                on = g_file_get_contents(found.gl_pathv[j], &text, NULL, NULL) && atoi(text) > 0;
            }
        globfree(&found);
        if (on)
            codes[n++] = locks[i].code;
    }
    return n;
}

static void portal_release(const double *point)
{
    if (capturing) {
        OPTIONS(options);
        g_autoptr(GError) error = NULL;
        capturing = false;
        if (point)
            g_variant_builder_add(&options, "{sv}", "cursor_position", g_variant_new("(dd)", point[0], point[1]));
        g_autoptr(GVariant) reply = call("Release", g_variant_new("(oa{sv})", session, &options), &error);
        if (!reply) {
            close_orphan();
            say("portal: Release: %s", error->message);
        }
    }
    set_barriers();             /* not Disable: KDE's leaves the edges live (docs/portal.md) */
}

const Capture portal_capture = {portal_start, portal_arm, portal_armed, portal_held, portal_locks, portal_release};
