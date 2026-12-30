/* The daemon: waits at the screen edge, crosses over and comes back. See docs/design.md for why it works this way. */
#include <glib-unix.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "edge.h"               /* made from kwin/edge.js */
#include "x2vnc.h"

#define OBJ_PATH "/x2vnc"
#define FLUSH_MS 8              /* pointer motion is sent at most this often */
#define CORNER_PX 8             /* height of the return zone at a remote corner */
#define PUSH_COUNTS 60          /* how far to push sideways against that corner to return */
#define CORNER_BACK_PX 30       /* where the local pointer reappears: distance from a corner, from an edge */
#define EDGE_BACK_PX 2
#define REENTER_US 500000       /* edge reports ignored this long after a return */
#define HELD_MS 50              /* the hotkey is waited for to be let go, looking this often, this many times */
#define HELD_TRIES 40
#define SLOW_SQ 5               /* motion shorter than the root of this is not accelerated (from x2vnc) */
#define KWIN_WAIT_S 10          /* at login KWin may come up after this program */
#define MAX_SCREENS 16

typedef struct {
    double left, top, width, height;
} Rect;

typedef struct {                /* where a crossing begins */
    bool known;
    double x, y;
    Rect desktop;
} Entry;

Options opt;
GDBusConnection *bus;

static const Capture *capture;
static char *password;

static Rfb *rfb;                /* the connection while crossed over, or NULL */
static unsigned crossing;       /* counts them, to know late answers */
static Entry entry;
static bool by_hotkey;
static Rect screens[MAX_SCREENS];   /* the local ones, at the last report */
static int screen_count;
static bool have_last;          /* the remote pointer's place, as fractions, when last left by key */
static double last_x, last_y;
static gint64 left_at, active_at;
static guint rfb_source, flush_source;

static double x, y, speed, push;
static int mask;
static bool moved;
static bool held[KEY_CNT];
static uint32_t keys[KEY_CNT];  /* held code -> keysym sent for it */

static bool corner(void)
{
    return opt.dx && opt.dy;
}

void say(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

bool crossed_over(void)
{
    return rfb != NULL;
}

/* -- D-Bus helpers -- */

static GVariant *ask(const char *name, const char *path, const char *iface, const char *method, GVariant *args,
                     const char *type, GError **error)
{
    return g_dbus_connection_call_sync(bus, name, path, iface, method, args, type ? G_VARIANT_TYPE(type) : NULL,
                                       G_DBUS_CALL_FLAGS_NONE, 1000, NULL, error);
}

static GVariant *ask_bus(const char *method, const char *type)
{
    return ask("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", method,
               g_variant_new("(s)", "org.kde.KWin"), type, NULL);
}

static void unload_kwin_script(void)
{
    g_autoptr(GVariant) reply = ask("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
                                    g_variant_new("(s)", BUS_NAME), NULL, NULL);
}

static void G_GNUC_NORETURN shut_down(int status)
{
    leave("shutting down", false);
    if (opt.kwin_script)
        unload_kwin_script();
    exit(status);
}

void fail(int status, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    g_autofree char *why = g_strdup_vprintf(format, args);
    va_end(args);
    leave(why, false);
    say("%s", why);
    shut_down(status);
}

/* -- crossing over and back -- */

/* Where the local pointer should reappear. False if that is not known. */
static bool way_back(bool over_edge, double point[2])
{
    if (!entry.known)
        return false;
    double px = entry.x, py = entry.y;
    const Rect *d = &entry.desktop, *best = d;
    if (over_edge && !corner()) {               /* at the height, or width, of the remote pointer */
        if (opt.dx)
            py = d->top + y / MAX(rfb->height - 1, 1) * (d->height - 1);
        else
            px = d->left + x / MAX(rfb->width - 1, 1) * (d->width - 1);
    }
    /* That side of the screen there: with screens of different sizes the desktop's own may be in the void. */
    double best_missing = INFINITY, best_outer = 0;
    for (int i = 0; i < screen_count; i++) {
        const Rect *s = &screens[i];
        double missing = 0, outer = 0;
        if (opt.dy) {
            missing += MAX(MAX(s->left - px, px - (s->left + s->width - 1)), 0);
            outer += opt.dy > 0 ? s->top + s->height : -s->top;
        }
        if (opt.dx) {
            missing += MAX(MAX(s->top - py, py - (s->top + s->height - 1)), 0);
            outer += opt.dx > 0 ? s->left + s->width : -s->left;
        }
        if (missing < best_missing || (missing == best_missing && outer > best_outer)) {
            best = s;
            best_missing = missing;
            best_outer = outer;
        }
    }
    int inside = corner() ? CORNER_BACK_PX : EDGE_BACK_PX;
    if (opt.dx)
        px = opt.dx > 0 ? best->left + best->width - 1 - inside : best->left + inside;
    if (opt.dy)
        py = opt.dy > 0 ? best->top + best->height - 1 - inside : best->top + inside;
    point[0] = px;
    point[1] = py;
    return true;
}

void leave(const char *why, bool over_edge)
{
    double point[2];
    if (!rfb)
        return;
    g_autofree char *reason = g_strdup(why);    /* WHY may belong to the connection */
    bool known = way_back(over_edge, point);
    Rfb *r = g_steal_pointer(&rfb);

    have_last = !over_edge;
    last_x = x / MAX(r->width - 1, 1);
    last_y = y / MAX(r->height - 1, 1);
    left_at = g_get_monotonic_time();
    capture->release(known ? point : NULL);     /* give the input back first of all */
    if (rfb_source)
        g_source_remove(rfb_source);
    if (flush_source)
        g_source_remove(flush_source);
    rfb_source = flush_source = 0;
    for (int code = 0; code < KEY_CNT; code++)
        if (keys[code])
            rfb_key(r, keys[code], false);
    if (mask)
        rfb_pointer(r, (int)x, (int)y, 0);
    say("left: %s", reason);
    if (opt.clipboard && r->remote_text && *r->remote_text)
        g_dbus_connection_call(bus, "org.kde.klipper", "/klipper", "org.kde.klipper.klipper", "setClipboardContents",
                               g_variant_new("(s)", r->remote_text), NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000,
                               NULL, NULL, NULL);
    rfb_close(r);
}

/* To be called after anything that may have used the connection: never keep the input after an error. */
static bool still_connected(void)
{
    if (rfb && rfb->error) {
        g_autofree char *why = g_strdup_printf("connection lost: %s", rfb->error);
        leave(why, false);
    }
    return rfb != NULL;
}

static void flush(void)
{
    if (moved)
        rfb_pointer(rfb, (int)x, (int)y, mask);
    moved = false;
}

static gboolean on_server(G_GNUC_UNUSED int fd, G_GNUC_UNUSED GIOCondition condition, G_GNUC_UNUSED void *data)
{
    guint source = rfb_source;
    rfb_source = 0;                             /* leave() must not remove what is running */
    rfb_read(rfb);
    if (!still_connected())
        return G_SOURCE_REMOVE;
    rfb_source = source;
    x = MIN(x, rfb->width - 1.0);               /* its size may have changed */
    y = MIN(y, rfb->height - 1.0);
    return G_SOURCE_CONTINUE;
}

static gboolean on_flush(G_GNUC_UNUSED void *data)
{
    guint source = flush_source;
    flush_source = 0;
    flush();
    rfb_offer_plainly(rfb);
    if (!still_connected())
        return G_SOURCE_REMOVE;
    if (opt.timeout && g_get_monotonic_time() - active_at > opt.timeout * G_USEC_PER_SEC) {
        leave("no input for a while", false);
        return G_SOURCE_REMOVE;
    }
    flush_source = source;
    return G_SOURCE_CONTINUE;
}

static void on_local_clipboard(GObject *source, GAsyncResult *result, void *data)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (!reply) {
        say("clipboard: %s", error->message);
        return;
    }
    if (!rfb || GPOINTER_TO_UINT(data) != crossing)
        return;
    g_autofree char *text = NULL;
    g_variant_get(reply, "(s)", &text);
    if (opt.trimsel && g_regex_match_simple("^\\s*\\w+://\\S+\\s*$", text, 0, 0))
        g_strstrip(text);
    if (*text)
        rfb_offer_text(rfb, text);
    still_connected();
}

/* The capture backend has the input: forward it from here on. */
void begin(Rfb *connection, const char *source)
{
    double fx = 0.5, fy = 0.5, ratio = 1;
    const Rect *d = &entry.desktop;
    int locks[2];

    rfb = connection;
    crossing++;
    if (entry.known) {
        fx = CLAMP((entry.x - d->left) / (d->width - 1), 0, 1);
        fy = CLAMP((entry.y - d->top) / (d->height - 1), 0, 1);
        ratio = (double)rfb->width * rfb->height / (d->width * d->height);
    }
    if (by_hotkey && have_last) {               /* the key goes back to where it left off */
        fx = last_x;
        fy = last_y;
    } else {
        if (opt.dx)
            fx = opt.dx > 0 ? 0 : 1;
        if (opt.dy)
            fy = opt.dy > 0 ? 0 : 1;
    }
    x = fx * (rfb->width - 1);
    y = fy * (rfb->height - 1);
    speed = opt.speed ? opt.speed : opt.accel * pow(ratio, 0.25);
    active_at = g_get_monotonic_time();
    mask = 0;
    push = 0;
    moved = true;
    memset(held, 0, sizeof held);
    memset(keys, 0, sizeof keys);
    keymap_reset();
    for (int i = capture->locks(locks); i-- > 0;) {
        keymap_update(locks[i], true);
        keymap_update(locks[i], false);
    }
    rfb_source = g_unix_fd_add(rfb->fd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_server, NULL);
    flush_source = g_timeout_add(FLUSH_MS, on_flush, NULL);
    if (opt.clipboard)
        g_dbus_connection_call(bus, "org.kde.klipper", "/klipper", "org.kde.klipper.klipper", "getClipboardContents",
                               NULL, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, NULL,
                               on_local_clipboard, GUINT_TO_POINTER(crossing));
    say("entered %dx%d, input from: %s", rfb->width, rfb->height, source);
}

static char *known_password(G_GNUC_UNUSED GError **error)
{
    return g_strdup(password);
}

typedef struct {
    Entry from;
    int patience;
} Waiting;

static void enter(const Entry *from, bool hotkey, int patience);

static gboolean enter_again(void *data)
{
    Waiting *w = data;
    enter(&w->from, true, w->patience);
    return G_SOURCE_REMOVE;
}

static void enter(const Entry *from, bool hotkey, int patience)
{
    g_autoptr(GError) error = NULL;

    if (capture->armed() && from->known)
        entry = *from;                          /* still at the edge, but further along */
    if (rfb || capture->armed() || (left_at && g_get_monotonic_time() - left_at < REENTER_US))
        return;
    if (hotkey && patience && capture->held()) {
        Waiting *w = g_new(Waiting, 1);
        *w = (Waiting){*from, patience - 1};
        g_timeout_add_full(G_PRIORITY_DEFAULT, HELD_MS, enter_again, w, g_free);
        return;
    }
    Rfb *connection = rfb_connect(opt.host, opt.port, known_password, &error);
    if (!connection) {
        say("cannot connect: %s", error->message);
        return;
    }
    entry = *from;
    by_hotkey = hotkey;
    if (!capture->arm(connection, &error)) {
        rfb_close(connection);
        say("not entering: %s", error->message);
    }
}

/* -- input from the capture backend -- */

void input_motion(double dx, double dy)
{
    if (!rfb)
        return;
    active_at = g_get_monotonic_time();
    double factor = speed;
    if (factor > 1 && !opt.speed && dx * dx + dy * dy < SLOW_SQ)
        factor = 1;                             /* keep small movements precise */
    double to_x = x + dx * factor, to_y = y + dy * factor;
    x = fmin(fmax(to_x, 0), rfb->width - 1);
    y = fmin(fmax(to_y, 0), rfb->height - 1);
    moved = true;
    /* How far this went beyond the side it came in by. */
    double out_x = (x - to_x) * opt.dx, out_y = (y - to_y) * opt.dy;
    if (mask) {
        push = 0;
    } else if (!corner()) {
        if (out_x > 0 || out_y > 0) {
            g_autofree char *why = g_strdup_printf("back over the %s edge", opt.side);
            leave(why, true);
        }
    } else if (dx * opt.dx > 0 || x != (opt.dx > 0 ? 0 : rfb->width - 1)
               || fabs(y - (opt.dy > 0 ? 0 : rfb->height - 1)) > CORNER_PX) {
        push = 0;
    } else if (out_x > 0) {                     /* in a corner a deliberate push is asked for */
        push += out_x;
        if (push >= PUSH_COUNTS) {
            g_autofree char *why = g_strdup_printf("back over the %s corner", opt.side);
            leave(why, true);
        }
    }
}

static void tap(uint32_t keysym)
{
    rfb_key(rfb, keysym, true);
    rfb_key(rfb, keysym, false);
}

void input_wheel(int dx, int dy)
{
    if (!rfb)
        return;
    active_at = g_get_monotonic_time();
    if (opt.wheelhack && dy) {
        bool up = (dy > 0) != opt.reversewheel;
        for (gint64 i = (gint64)abs(dy) * opt.scrolllines; i > 0 && !rfb->error; i--)
            tap(up ? XKB_KEY_Up : XKB_KEY_Down);
        dy = 0;
    }
    flush();
    for (; dy; dy -= dy > 0 ? 1 : -1) {
        rfb_pointer(rfb, (int)x, (int)y, mask | (dy > 0 ? 8 : 16));
        rfb_pointer(rfb, (int)x, (int)y, mask);
    }
    for (; dx; dx -= dx > 0 ? 1 : -1) {
        rfb_pointer(rfb, (int)x, (int)y, mask | (dx > 0 ? 64 : 32));
        rfb_pointer(rfb, (int)x, (int)y, mask);
    }
    still_connected();
}

/* Whether pressing CODE now completes KEY. */
static bool pressed(const Hotkey *key, int code)
{
    unsigned mods = (held[KEY_LEFTSHIFT] || held[KEY_RIGHTSHIFT] ? MOD_SHIFT : 0)
        | (held[KEY_LEFTCTRL] || held[KEY_RIGHTCTRL] ? MOD_CTRL : 0)
        | (held[KEY_LEFTALT] || held[KEY_RIGHTALT] ? MOD_ALT : 0)
        | (held[KEY_LEFTMETA] || held[KEY_RIGHTMETA] ? MOD_META : 0);
    return key->set && code == key->code && mods == key->mods;
}

static int button_bit(int code)
{
    switch (code) {
    case BTN_LEFT: return 1;
    case BTN_MIDDLE: return 2;
    case BTN_RIGHT: return 4;
    case BTN_SIDE: return 128;
    default: return 0;
    }
}

void input_key(int code, bool down)
{
    if (!rfb || code < 0 || code >= KEY_CNT)
        return;
    active_at = g_get_monotonic_time();
    if (down && (pressed(&opt.hotkey, code) || pressed(&opt.escape, code))) {
        leave("key pressed", false);
        return;
    }
    held[code] = down;
    flush();                                    /* arrive before clicking */
    int bit = button_bit(code);
    if (opt.navhack && (code == BTN_SIDE || code == BTN_EXTRA)) {
        if (down) {
            rfb_key(rfb, XKB_KEY_Alt_L, true);
            tap(code == BTN_SIDE ? XKB_KEY_Left : XKB_KEY_Right);
            rfb_key(rfb, XKB_KEY_Alt_L, false);
        }
    } else if (bit) {
        if (opt.mac && code == BTN_RIGHT) {
            bit = button_bit(BTN_LEFT);
            rfb_key(rfb, XKB_KEY_Control_L, down);
        }
        mask = down ? mask | bit : mask & ~bit;
        rfb_pointer(rfb, (int)x, (int)y, mask);
    } else {
        /* The release must name the keysym of the press, whatever Shift does meanwhile. */
        uint32_t keysym = down ? keymap_keysym(code) : keys[code];
        keys[code] = down ? keysym : 0;
        keymap_update(code, down);
        if (keysym)
            rfb_key(rfb, keysym, down);
    }
    still_connected();
}

/* -- D-Bus: what the KWin script calls -- */

static const char INTERFACE_XML[] =
    "<node><interface name='" BUS_NAME "'>"
    "<method name='Enter'/><method name='EnterAt'><arg type='s' direction='in'/></method><method name='Leave'/>"
    "<property name='Active' type='b' access='read'/></interface></node>";

/* TEXT is: edge or hotkey, the pointer's x y, then left top width height of the desktop and of each screen. */
static void enter_at(const char *text)
{
    double n[6 + 4 * MAX_SCREENS];
    int count = 0;
    g_auto(GStrv) words = g_strsplit(text, " ", -1);

    if (!words[0])
        return;
    for (char **w = words + 1; *w && count < (int)G_N_ELEMENTS(n); w++) {
        char *end;
        n[count] = g_ascii_strtod(*w, &end);
        if (!**w || *end || !isfinite(n[count]))
            return;
        count++;
    }
    if (count < 6 || n[4] <= 1 || n[5] <= 1)
        return;
    Entry from = {true, n[0], n[1], {n[2], n[3], n[4], n[5]}};
    screen_count = 0;
    for (int i = 6; i + 4 <= count; i += 4)
        screens[screen_count++] = (Rect){n[i], n[i + 1], n[i + 2], n[i + 3]};
    enter(&from, strcmp(words[0], "hotkey") == 0, HELD_TRIES);
}

static void on_call(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *sender, G_GNUC_UNUSED const char *path,
                    G_GNUC_UNUSED const char *iface, const char *method, GVariant *params,
                    GDBusMethodInvocation *invocation, G_GNUC_UNUSED void *data)
{
    g_autoptr(GVariant) args = g_variant_ref(params);
    g_dbus_method_invocation_return_value(invocation, NULL);
    if (strcmp(method, "Enter") == 0) {
        Entry nowhere = {0};
        enter(&nowhere, false, HELD_TRIES);
    } else if (strcmp(method, "EnterAt") == 0) {
        const char *text;
        g_variant_get(args, "(&s)", &text);
        enter_at(text);
    } else {
        leave("asked over D-Bus", false);
    }
}

static GVariant *on_get(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *sender, G_GNUC_UNUSED const char *path,
                        G_GNUC_UNUSED const char *iface, G_GNUC_UNUSED const char *name, G_GNUC_UNUSED GError **error,
                        G_GNUC_UNUSED void *data)
{
    return g_variant_new_boolean(rfb != NULL);
}

static void on_name_lost(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *name, G_GNUC_UNUSED void *data)
{
    say("another x2vnc is already running");
    exit(1);
}

/* -- the KWin script -- */

/* Say so if somebody else has the hotkey. KWin gives no error for that. */
static gboolean check_hotkey(G_GNUC_UNUSED void *data)
{
    int code = hotkey_qt_code(&opt.hotkey);
    g_autoptr(GVariant) reply = code ? ask("org.kde.kglobalaccel", "/kglobalaccel", "org.kde.KGlobalAccel",
                                           "getGlobalShortcutsByKey", g_variant_new("(i)", code), NULL, NULL) : NULL;
    if (!reply || !g_variant_n_children(reply))
        return G_SOURCE_REMOVE;
    g_autoptr(GVariant) list = g_variant_get_child_value(reply, 0);
    if (!g_str_has_prefix(g_variant_get_type_string(list), "a(ssss"))
        return G_SOURCE_REMOVE;
    for (gsize i = 0; i < g_variant_n_children(list); i++) {
        g_autoptr(GVariant) shortcut = g_variant_get_child_value(list, i);
        const char *name, *title, *component;
        g_variant_get_child(shortcut, 0, "&s", &name);
        g_variant_get_child(shortcut, 1, "&s", &title);
        g_variant_get_child(shortcut, 3, "&s", &component);
        if (g_str_has_prefix(name, "x2vnc "))
            continue;
        g_autofree char *key = hotkey_qt_sequence(&opt.hotkey);
        say("%s is taken by \"%s\" (%s), so here it only switches back. Free it in System Settings > Shortcuts, or "
            "choose another key with -hotkey", key, title, component);
    }
    return G_SOURCE_REMOVE;
}

/* KWin's ElectricBorder numbers. An edge includes its corners, but not the top-left one: Plasma puts its Overview
 * there by default, and both would start. */
static const char *borders(void)
{
    static const char *const list[][2] = {
        {"north", "[0, 1]"}, {"east", "[1, 2, 3]"}, {"south", "[3, 4, 5]"}, {"west", "[5, 6]"},
        {"northeast", "[1]"}, {"southeast", "[3]"}, {"southwest", "[5]"}, {"northwest", "[7]"}};
    for (size_t i = 0; opt.edgewidth && i < G_N_ELEMENTS(list); i++)
        if (strcmp(list[i][0], opt.side) == 0)
            return list[i][1];
    return "[]";
}

static void fill_in(GString *script, const char *line, const char *format, ...) G_GNUC_PRINTF(3, 4);

static void fill_in(GString *script, const char *line, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    g_autofree char *value = g_strdup_vprintf(format, args);
    va_end(args);
    if (g_string_replace(script, line, value, 1) != 1)
        g_error("edge.js has no line '%s'", line);
}

static void load_kwin_script(G_GNUC_UNUSED GDBusConnection *c, G_GNUC_UNUSED const char *name,
                             G_GNUC_UNUSED const char *owner, G_GNUC_UNUSED void *data)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GString) script = g_string_new_len((const char *)edge_js, sizeof edge_js);
    g_autofree char *path = g_build_filename(g_get_user_runtime_dir(), "x2vnc-edge.js", NULL);
    /* The portal starts a capture only at an edge, so the key could not cross over. */
    g_autofree char *hotkey = opt.hotkey.set && opt.evdev ? hotkey_qt_sequence(&opt.hotkey) : NULL;
    gint32 number;

    fill_in(script, "BORDERS = []", "BORDERS = %s", borders());
    fill_in(script, "HOTKEY = \"\"", "HOTKEY = \"%s\"", hotkey ? hotkey : "");
    fill_in(script, "SIDE = \"\"", "SIDE = \"%s\"", opt.side);
    fill_in(script, "DELAY = 0", "DELAY = %d", opt.delay);
    unload_kwin_script();
    g_autoptr(GVariant) loaded = NULL, run = NULL;
    if (g_file_set_contents(path, script->str, script->len, &error))
        loaded = ask("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript",
                     g_variant_new("(ss)", path, BUS_NAME), "(i)", &error);
    if (loaded) {
        g_variant_get(loaded, "(i)", &number);
        g_autofree char *object = g_strdup_printf("/Scripting/Script%d", number);
        run = ask("org.kde.KWin", object, "org.kde.kwin.Script", "run", NULL, NULL, &error);
    }
    if (!run) {
        say("could not load the edge script: %s", error->message);
        exit(1);
    }
    if (opt.edgewidth)
        say("waiting at the %s %s", opt.side, corner() ? "corner" : "edge");
    else
        say("waiting for the hotkey");
    if (hotkey)
        g_timeout_add(1000, check_hotkey, NULL);
}

/* -- start -- */

/* End with an explanation if this is not KWin on Wayland. */
static void check_session(void)
{
    bool x11 = g_strcmp0(g_getenv("XDG_SESSION_TYPE"), "x11") == 0, up = false;
    for (int tries = 0; !x11 && !up; tries++) {
        g_autoptr(GVariant) reply = ask_bus("NameHasOwner", "(b)");
        gboolean has_owner = FALSE;
        if (reply)
            g_variant_get(reply, "(b)", &has_owner);
        up = has_owner;
        if (up)
            break;
        if (tries >= 2 * KWIN_WAIT_S) {
            fprintf(stderr, PROG ": KWin is not running; this program needs KDE Plasma on Wayland\n");
            exit(1);
        }
        g_usleep(G_USEC_PER_SEC / 2);
    }
    if (up) {
        g_autoptr(GVariant) reply = ask_bus("GetConnectionUnixProcessID", "(u)");
        g_autofree char *path = NULL, *comm = NULL;
        guint32 pid = 0;
        if (reply)
            g_variant_get(reply, "(u)", &pid);
        path = g_strdup_printf("/proc/%u/comm", pid);
        x11 = g_file_get_contents(path, &comm, NULL, NULL) && g_str_has_prefix(comm, "kwin_x11");
    }
    if (!x11)
        return;
    fprintf(stderr, PROG ": this is an X11 session, and this program works on Wayland only.\n"
            "Use the original x2vnc instead, for example: x2vnc%s%s %s:", corner() ? "" : " -", corner() ? "" : opt.side,
            opt.host);
    if (opt.port >= 5900 && opt.port < 6000)
        fprintf(stderr, "%d\n", opt.port - 5900);
    else
        fprintf(stderr, "DISPLAY\n");
    exit(1);
}

static char *asked_password(GError **error)
{
    password = passwd_ask(NULL, error);
    return g_strdup(password);
}

/* Get the password now if there is somebody to ask, rather than in the middle of a crossing. */
static void first_password(void)
{
    g_autoptr(GError) error = NULL;
    const char *path = opt.passwdfile;
    if (path) {
        password = g_file_test(path, G_FILE_TEST_EXISTS) ? passwd_read(path, &error) : passwd_ask(path, &error);
        if (!password || !*password) {
            if (error)
                fprintf(stderr, PROG ": %s\n", error->message);
            else
                fprintf(stderr, PROG ": no password in %s\n", path);
            exit(1);
        }
    } else if (isatty(STDIN_FILENO)) {
        Rfb *r = rfb_connect(opt.host, opt.port, asked_password, &error);
        rfb_close(r);
        if (g_error_matches(error, RFB_ERROR, RFB_ERROR_PASSWORD)) {
            fprintf(stderr, PROG ": %s\n", error->message);
            exit(1);
        }
        if (error)                              /* it may come up later */
            say("cannot connect yet: %s", error->message);
    }
}

static void find_key(Hotkey *key)
{
    if (key->set && !(key->code = keymap_code(key->name))) {
        fprintf(stderr, PROG ": no key '%s' on the keyboard\n", key->name);
        exit(1);
    }
}

static gboolean on_signal(G_GNUC_UNUSED void *data)
{
    shut_down(0);
}

int main(int argc, char **argv)
{
    static const GDBusInterfaceVTable vtable = {.method_call = on_call, .get_property = on_get};
    g_autoptr(GError) error = NULL;

    options_parse(&opt, argc, argv);
    bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (!bus) {
        fprintf(stderr, PROG ": %s\n", error->message);
        return 1;
    }
    if (opt.kwin_script)
        check_session();
    if (!keymap_load(opt.layout)) {
        fprintf(stderr, PROG ": bad keyboard layout '%s'\n", opt.layout);
        return 1;
    }
    find_key(&opt.hotkey);
    find_key(&opt.escape);
    first_password();
    capture = opt.evdev ? &evdev_capture : &portal_capture;

    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(INTERFACE_XML, NULL);
    g_dbus_connection_register_object(bus, OBJ_PATH, node->interfaces[0], &vtable, NULL, NULL, NULL);
    g_bus_own_name_on_connection(bus, BUS_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL, on_name_lost, NULL, NULL);
    if (opt.kwin_script)
        g_bus_watch_name_on_connection(bus, "org.kde.KWin", G_BUS_NAME_WATCHER_FLAGS_NONE, load_kwin_script, NULL, NULL,
                                       NULL);
    capture->start();
    g_unix_signal_add(SIGTERM, on_signal, NULL);
    g_unix_signal_add(SIGINT, on_signal, NULL);
    g_main_loop_run(g_main_loop_new(NULL, FALSE));
    return 0;
}
