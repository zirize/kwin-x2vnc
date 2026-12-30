/* Capture backend that grabs the devices in /dev/input. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <linux/input.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "x2vnc.h"

#define AWAKE_US (20 * G_USEC_PER_SEC)          /* tell KWin this often that the user is not idle */
#define BYTES(bits) ((bits) / 8 + 1)

typedef struct {
    int fd;
    guint source;
    char name[128];
} Device;

static GArray *devices;                         /* those grabbed; NULL while the input is local */
static unsigned generation;                     /* changes with every release */

static bool bit(const uint8_t *bits, int n)
{
    return bits[n / 8] >> (n % 8) & 1;
}

static void device_clear(void *p)
{
    Device *d = p;
    if (d->source)
        g_source_remove(d->source);
    close(d->fd);                               /* also drops the grab */
}

/* Whether this is a physical mouse or keyboard, or, in tests, one with the right name. */
static bool wanted(int fd, const char *node, const char *name)
{
    uint8_t keys[BYTES(KEY_MAX)] = {0}, axes[BYTES(REL_MAX)] = {0};
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
    ioctl(fd, EVIOCGBIT(EV_REL, sizeof axes), axes);
    if (!bit(keys, KEY_A) && !(bit(keys, BTN_LEFT) && bit(axes, REL_X)))
        return false;
    if (opt.device_name)
        return strstr(name, opt.device_name) != NULL;
    /* Leave uinput devices (input tools, macro programs) local. */
    g_autofree char *link = g_strconcat("/sys/class/input/", node, NULL);
    char *path = realpath(link, NULL);
    bool physical = path && !strstr(path, "/virtual/");
    free(path);
    return physical;
}

static GArray *open_devices(void)
{
    GArray *found = g_array_new(FALSE, TRUE, sizeof(Device));
    g_array_set_clear_func(found, device_clear);
    DIR *dir = opendir("/dev/input");
    for (struct dirent *entry; dir && (entry = readdir(dir));) {
        if (!g_str_has_prefix(entry->d_name, "event"))
            continue;
        g_autofree char *path = g_strconcat("/dev/input/", entry->d_name, NULL);
        Device d = {.fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
        if (d.fd < 0)
            continue;
        ioctl(d.fd, EVIOCGNAME(sizeof d.name - 1), d.name);
        if (wanted(d.fd, entry->d_name, d.name))
            g_array_append_val(found, d);
        else
            close(d.fd);
    }
    if (dir)
        closedir(dir);
    return found;
}

static bool any_key_down(GArray *list)
{
    for (guint i = 0; i < list->len; i++) {
        uint8_t keys[BYTES(KEY_MAX)] = {0};
        ioctl(g_array_index(list, Device, i).fd, EVIOCGKEY(sizeof keys), keys);
        for (size_t j = 0; j < sizeof keys; j++)
            if (keys[j])
                return true;
    }
    return false;
}

static void forward(const struct input_event *ev)
{
    if (ev->type == EV_REL) {
        switch (ev->code) {
        case REL_X: input_motion(ev->value, 0); break;
        case REL_Y: input_motion(0, ev->value); break;
        case REL_WHEEL: input_wheel(0, ev->value); break;
        case REL_HWHEEL: input_wheel(ev->value, 0); break;
        }
    } else if (ev->type == EV_KEY && ev->value != 2) {      /* 2 = autorepeat, the server's job */
        input_key(ev->code, ev->value);
    }
}

/* KWin sees nothing of a grabbed device and would lock the screen under a user at work over there. */
static void stay_awake(void)
{
    static gint64 last;
    gint64 now = g_get_monotonic_time();
    if (last && now - last < AWAKE_US)
        return;
    last = now;
    g_dbus_connection_call(bus, "org.freedesktop.ScreenSaver", "/ScreenSaver", "org.freedesktop.ScreenSaver",
                           "SimulateUserActivity", NULL, NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, NULL, NULL, NULL);
}

static gboolean on_input(int fd, G_GNUC_UNUSED GIOCondition condition, G_GNUC_UNUSED void *data)
{
    struct input_event events[64];
    unsigned mine = generation;
    ssize_t n = read(fd, events, sizeof events);

    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return G_SOURCE_CONTINUE;
    if (n <= 0) {                               /* unplugged */
        for (guint i = 0; i < devices->len; i++)
            if (g_array_index(devices, Device, i).fd == fd) {
                g_array_index(devices, Device, i).source = 0;
                g_array_remove_index(devices, i);
                break;
            }
        if (!devices->len)
            leave("all input devices are gone", false);
        return G_SOURCE_REMOVE;
    }
    stay_awake();
    for (size_t i = 0; i < n / sizeof *events && mine == generation; i++)
        forward(&events[i]);                    /* any event may lead back, and release() ends this source */
    return G_SOURCE_CONTINUE;
}

static bool evdev_arm(Rfb *rfb, GError **error)
{
    GArray *found = open_devices();
    const char *problem = NULL;
    /* A key or button held across the grab would stay pressed in KWin for ever. */
    if (!found->len)
        problem = "no input device that this user may read";
    else if (any_key_down(found))
        problem = "a key or button is held";
    for (guint i = 0; i < found->len && !problem; i++)
        if (ioctl(g_array_index(found, Device, i).fd, EVIOCGRAB, 1) != 0)
            problem = g_strerror(errno);
    if (problem) {
        g_set_error_literal(error, RFB_ERROR, RFB_ERROR_FAILED, problem);
        g_array_unref(found);
        return false;
    }
    g_autoptr(GString) names = g_string_new(NULL);
    for (guint i = 0; i < found->len; i++) {
        Device *d = &g_array_index(found, Device, i);
        d->source = g_unix_fd_add(d->fd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_input, NULL);
        g_string_append_printf(names, "%s%s", i ? ", " : "", d->name);
    }
    devices = found;
    begin(rfb, names->str);
    return true;
}

static bool evdev_armed(void)
{
    return false;                               /* it crosses at once, so nothing is ever waiting */
}

static bool evdev_held(void)
{
    GArray *list = open_devices();
    bool held = any_key_down(list);
    g_array_unref(list);
    return held;
}

static int evdev_locks(int codes[2])
{
    bool caps = false, num = false;
    int n = 0;
    for (guint i = 0; i < devices->len; i++) {
        uint8_t leds[BYTES(LED_MAX)] = {0};
        ioctl(g_array_index(devices, Device, i).fd, EVIOCGLED(sizeof leds), leds);
        caps |= bit(leds, LED_CAPSL);
        num |= bit(leds, LED_NUML);
    }
    if (caps)
        codes[n++] = KEY_CAPSLOCK;
    if (num)
        codes[n++] = KEY_NUMLOCK;
    return n;
}

/* The local pointer cannot be placed from here and stays where it was. */
static void evdev_release(G_GNUC_UNUSED const double *point)
{
    generation++;
    g_clear_pointer(&devices, g_array_unref);
}

static void evdev_start(void)
{
}

const Capture evdev_capture = {evdev_start, evdev_arm, evdev_armed, evdev_held, evdev_locks, evdev_release};
