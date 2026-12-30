/* Command line: x2vnc's own options first, then the additions of this program. */
#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x2vnc.h"

typedef enum {
    SIDE, FLAG, UNSET, TEXT, KEY, NUMBER, COUNT, FACTOR, BACKEND,
    IGNORED, IGNORED_VALUE, NO_EFFECT, NO_EFFECT_VALUE, NO_LISTEN, NO_TUNNEL, NO_TUNNEL_VALUE, SHOW_VERSION, SHOW_HELP
} Kind;

typedef struct {
    const char *name;
    Kind kind;
    size_t at;                  /* where in Options */
    const char *value, *help;   /* no help: not listed */
} Option;

#define AT(field) offsetof(Options, field)

static const Option OWN[] = {
    {"north", SIDE, 0, NULL, "the north edge leads to the other screen"},
    {"south", SIDE, 0, NULL, "the south edge leads to the other screen"},
    {"east", SIDE, 0, NULL, "the east edge leads to the other screen (default)"},
    {"west", SIDE, 0, NULL, "the west edge leads to the other screen"},
    {"hotkey", KEY, AT(hotkey), "KEY", "key that switches over and back, e.g. ctrl-F12 (default) or s-a-m-c-F1; "
                                       "none = no key. With the portal it only switches back"},
    {"passwdfile", TEXT, AT(passwdfile), "FILE", "password file made by vncpasswd; asked for and created if missing"},
    {"passwd", TEXT, AT(passwdfile), NULL, NULL},
    {"accel", FACTOR, AT(accel), "N", "pointer speed on the other screen, multiplied with a factor from the screen "
                                      "sizes (default 1.0)"},
    {"timeout", COUNT, AT(timeout), "SECONDS", "come back after this long without input; 0 = never (default 590)"},
    {"edgewidth", NUMBER, AT(edgewidth), "N", "0 = no edge, hotkey only; other values mean nothing here"},
    {"wheelhack", FLAG, AT(wheelhack), NULL, "send the wheel as up/down keys"},
    {"reversewheel", FLAG, AT(reversewheel), NULL, "invert the direction of -wheelhack"},
    {"scrolllines", NUMBER, AT(scrolllines), "N", "key presses per wheel step with -wheelhack"},
    {"navhack", FLAG, AT(navhack), NULL, "send the side buttons of the mouse as Alt+Left/Right"},
    {"mac", FLAG, AT(mac), NULL, "send the right button as Control+click"},
    {"trimsel", FLAG, AT(trimsel), NULL, "trim spaces around a copied URL"},
    {"version", SHOW_VERSION, 0, NULL, "print the version"},
    {"h", SHOW_HELP, 0, NULL, NULL}, {"help", SHOW_HELP, 0, NULL, NULL},
    /* nothing to do here */
    {"shared", IGNORED, 0, NULL, NULL}, {"resurface", IGNORED, 0, NULL, NULL}, {"noreconnect", IGNORED, 0, NULL, NULL},
    {"nowheel", IGNORED, 0, NULL, NULL}, {"debug", IGNORED, 0, NULL, NULL}, {"display", IGNORED_VALUE, 0, NULL, NULL},
    {"restingx", IGNORED_VALUE, 0, NULL, NULL}, {"restingy", IGNORED_VALUE, 0, NULL, NULL},
    /* not built */
    {"noblank", NO_EFFECT, 0, NULL, NULL}, {"desktop", NO_EFFECT_VALUE, 0, NULL, NULL},
    {"lockdelay", NO_EFFECT_VALUE, 0, NULL, NULL}, {"listen", NO_LISTEN, 0, NULL, NULL},
    {"tunnel", NO_TUNNEL, 0, NULL, NULL}, {"via", NO_TUNNEL_VALUE, 0, NULL, NULL},
    {"sshuser", IGNORED_VALUE, 0, NULL, NULL}, {"sshport", IGNORED_VALUE, 0, NULL, NULL}, {0}};

static const Option ADDED[] = {
    {"northeast", SIDE, 0, NULL, "the northeast corner leads to the other screen"},
    {"northwest", SIDE, 0, NULL, "the northwest corner leads to the other screen"},
    {"southeast", SIDE, 0, NULL, "the southeast corner leads to the other screen"},
    {"southwest", SIDE, 0, NULL, "the southwest corner leads to the other screen"},
    {"delay", COUNT, AT(delay), "MS", "cross over only if the pointer is still at the edge this long after KWin noticed "
        "the push, which itself takes 75 ms unless changed in the screen edge settings (default 0)"},
    {"backend", BACKEND, AT(evdev), "portal|evdev", "how the input is captured: portal asks through a dialog and needs "
        "Plasma 6.1+ (default); evdev needs access to /dev/input"},
    {"speed", FACTOR, AT(speed), "N", "remote pixels per unit of motion, instead of -accel"},
    {"escape", KEY, AT(escape), "KEY", "another key that comes back, e.g. Scroll_Lock"},
    {"layout", TEXT, AT(layout), "NAME", "keyboard layout, e.g. us or de(nodeadkeys) (default: this desktop's)"},
    {"no-clipboard", UNSET, AT(clipboard), NULL, "do not exchange copied text"},
    {"no-kwin", UNSET, AT(kwin_script), NULL, NULL},            /* tests */
    {"device-name", TEXT, AT(device_name), NULL, NULL}, {0}};   /* tests */

static void G_GNUC_NORETURN usage_error(const char *format, ...) G_GNUC_PRINTF(1, 2);

static void usage_error(const char *format, ...)
{
    va_list args;
    fprintf(stderr, "usage: " PROG " [options] host:display\n" PROG ": error: ");
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fprintf(stderr, "\nTry " PROG " -help.\n");
    exit(2);
}

static void print_options(const char *title, const Option *list)
{
    printf("\n%s:\n", title);
    for (const Option *o = list; o->name; o++) {
        if (!o->help)
            continue;
        int column = printf("  -%s%s%s", o->name, o->value ? " " : "", o->value ? o->value : "");
        if (column > 22)
            column = 99;
        g_auto(GStrv) words = g_strsplit(o->help, " ", -1);
        for (char **w = words; *w; w++) {
            if (column + 1 + (int)strlen(*w) > 79)
                column = printf("\n%*s", 24, "") - 1;
            else if (column < 24)
                column += printf("%*s", 24 - column, "");
            else
                column += printf(" ");
            column += printf("%s", *w);
        }
        printf("\n");
    }
}

static void G_GNUC_NORETURN print_help(void)
{
    printf("usage: " PROG " [options] host:display\n\n"
           "Push the pointer over an edge of this KDE Wayland desktop to use its mouse and\n"
           "keyboard on a VNC server. No picture is transferred. Display 0 is port 5900;\n"
           "numbers from 100 up are ports.\n");
    print_options("options of x2vnc", OWN);
    print_options("additions", ADDED);
    printf("\nOptions may be written with one or two dashes.\n");
    exit(0);
}

static bool whole_number(const char *text, int *value)
{
    char *end;
    errno = 0;
    long n = strtol(text, &end, 10);
    if (!*text || *end || errno || n < -1000000000 || n > 1000000000)
        return false;
    *value = n;
    return true;
}

/* HOST[:DISPLAY], HOST:PORT for ports from 100 up, or HOST::PORT; HOST may be [an IPv6 address]. */
bool options_server(const char *text, char **host, int *port)
{
    const char *end = text[0] == '[' ? strchr(text, ']') : NULL;
    size_t length = end ? (size_t)(end - text) + 1 : strcspn(text, ":");
    const char *rest = text + length;
    bool exact = g_str_has_prefix(rest, "::");
    int number = 0;

    if (*rest) {
        rest += exact ? 2 : 1;
        if (text[length] != ':' || !g_ascii_isdigit(*rest) || !whole_number(rest, &number))
            return false;
    }
    if (!exact && number < 100)
        number += 5900;
    if (number < 1 || number > 65535)
        return false;
    *port = number;
    *host = end ? g_strndup(text + 1, length - 2) : length ? g_strndup(text, length) : g_strdup("localhost");
    return true;
}

/* x2vnc's notation, e.g. ctrl-F12 or s-a-m-c-F1; none for no key. */
bool options_hotkey(const char *text, Hotkey *key)
{
    static const struct { const char *name; unsigned mod; } mods[] = {
        {"s", MOD_SHIFT}, {"shift", MOD_SHIFT}, {"c", MOD_CTRL}, {"ctrl", MOD_CTRL}, {"control", MOD_CTRL},
        {"a", MOD_ALT}, {"alt", MOD_ALT}, {"mod1", MOD_ALT},
        {"m", MOD_META}, {"meta", MOD_META}, {"super", MOD_META}, {"mod4", MOD_META}};

    *key = (Hotkey){0};
    if (g_ascii_strcasecmp(text, "none") == 0)
        return true;
    for (const char *dash; (dash = strchr(text, '-')); text = dash + 1) {
        size_t i = 0, length = dash - text;
        while (i < G_N_ELEMENTS(mods)
               && (strlen(mods[i].name) != length || g_ascii_strncasecmp(mods[i].name, text, length) != 0))
            i++;
        if (i == G_N_ELEMENTS(mods))
            return false;
        key->mods |= mods[i].mod;
    }
    key->set = true;
    key->name = g_strdup(text);
    return *text != '\0';
}

/* A hotkey as KWin wants it, e.g. Ctrl+F12. */
char *hotkey_qt_sequence(const Hotkey *key)
{
    g_auto(GStrv) parts = g_strsplit(key->name, "_", -1);
    g_autofree char *name = g_strjoinv("", parts);
    return g_strconcat(key->mods & MOD_META ? "Meta+" : "", key->mods & MOD_CTRL ? "Ctrl+" : "",
                       key->mods & MOD_ALT ? "Alt+" : "", key->mods & MOD_SHIFT ? "Shift+" : "", name, NULL);
}

/* The same as Qt's number. */
int hotkey_qt_code(const Hotkey *key)
{
    int number, code;
    if (key->name[0] == 'F' && g_ascii_isdigit(key->name[1]) && whole_number(key->name + 1, &number) && number <= 35)
        code = 0x0100002F + number;
    else if (strlen(key->name) == 1)
        code = g_ascii_toupper(key->name[0]);
    else
        return 0;
    return code | (key->mods & MOD_SHIFT ? 1 << 25 : 0) | (key->mods & MOD_CTRL ? 1 << 26 : 0)
        | (key->mods & MOD_ALT ? 1 << 27 : 0) | (key->mods & MOD_META ? 1 << 28 : 0);
}

/* The value of KEY in a file of KEY=VALUE or KEY="VALUE" lines, up to the first comma. */
static char *config_value(const char *text, const char *key)
{
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    char *found = NULL;
    size_t length = strlen(key);
    for (char **line = lines; *line; line++)
        if (strncmp(*line, key, length) == 0 && (*line)[length] == '=') {
            char *value = *line + length + 1;
            value += *value == '"';
            g_free(found);
            found = g_strndup(value, strcspn(value, "\",\r"));
        }
    return found;
}

static char *layout_from(const char *path, const char *layout_key, const char *variant_key)
{
    g_autofree char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL))
        return NULL;
    g_autofree char *use = config_value(text, "Use"), *layout = config_value(text, layout_key),
                    *variant = config_value(text, variant_key);
    if ((use && g_ascii_strcasecmp(use, "true") != 0) || !layout || !*layout)
        return NULL;
    return variant && *variant ? g_strdup_printf("%s(%s)", layout, variant) : g_strdup(layout);
}

/* The keyboard layout of this desktop as LAYOUT or LAYOUT(VARIANT). */
static char *local_layout(void)
{
    g_autofree char *path = g_build_filename(g_get_user_config_dir(), "kxkbrc", NULL);
    char *layout = layout_from(path, "LayoutList", "VariantList");
    if (!layout)
        layout = layout_from("/etc/default/keyboard", "XKBLAYOUT", "XKBVARIANT");
    return layout ? layout : g_strdup("us");
}

static const Option *find(const char *name)
{
    const Option *lists[] = {OWN, ADDED};
    for (size_t i = 0; i < G_N_ELEMENTS(lists); i++)
        for (const Option *o = lists[i]; o->name; o++)
            if (strcmp(o->name, name) == 0)
                return o;
    return NULL;
}

static bool takes_value(Kind kind)
{
    switch (kind) {
    case TEXT: case KEY: case NUMBER: case COUNT: case FACTOR: case BACKEND:
    case IGNORED_VALUE: case NO_EFFECT_VALUE: case NO_TUNNEL_VALUE:
        return true;
    default:
        return false;
    }
}

static void apply(Options *o, const Option *option, const char *value)
{
    void *to = (char *)o + option->at;
    char *end;

    switch (option->kind) {
    case SIDE:
        o->side = option->name;
        break;
    case FLAG:
        *(bool *)to = true;
        break;
    case UNSET:
        *(bool *)to = false;
        break;
    case TEXT:
        g_free(*(char **)to);
        *(char **)to = g_strdup(value);
        break;
    case KEY:
        g_free(((Hotkey *)to)->name);
        if (!options_hotkey(value, to))
            usage_error("-%s: cannot read the key '%s'; use e.g. ctrl-F12", option->name, value);
        break;
    case NUMBER:
    case COUNT:
        if (!whole_number(value, to))
            usage_error("-%s: '%s' is not a whole number", option->name, value);
        if (option->kind == COUNT && *(int *)to < 0)
            usage_error("-%s: cannot be less than 0", option->name);
        break;
    case FACTOR:
        *(double *)to = g_ascii_strtod(value, &end);
        if (!*value || *end || !isfinite(*(double *)to))
            usage_error("-%s: '%s' is not a number", option->name, value);
        break;
    case BACKEND:
        if (strcmp(value, "portal") != 0 && strcmp(value, "evdev") != 0)
            usage_error("-backend: use portal or evdev");
        *(bool *)to = strcmp(value, "evdev") == 0;
        break;
    case IGNORED:
    case IGNORED_VALUE:
        break;
    case NO_EFFECT:
    case NO_EFFECT_VALUE:
        printf(PROG ": -%s has no effect in this version\n", option->name);
        break;
    case NO_LISTEN:
        usage_error("-listen is not supported");
    case NO_TUNNEL:
    case NO_TUNNEL_VALUE:
        usage_error("-tunnel and -via are not supported; run ssh -L 5901:localhost:5900 HOST "
                    "and connect to localhost:1");
    case SHOW_VERSION:
        printf(PROG " " VERSION "\n");
        exit(0);
    case SHOW_HELP:
        print_help();
    }
}

void options_parse(Options *o, int argc, char **argv)
{
    const char *server = NULL;

    *o = (Options){.side = "east", .accel = 1.0, .timeout = 590, .edgewidth = 1, .scrolllines = 1, .clipboard = true,
                   .kwin_script = true};
    options_hotkey("ctrl-F12", &o->hotkey);
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-' || !argv[i][1]) {
            if (server)
                usage_error("more than one server: %s and %s", server, argv[i]);
            server = argv[i];
            continue;
        }
        const Option *option = find(argv[i] + (argv[i][1] == '-' ? 2 : 1));
        if (!option)
            usage_error("unknown option %s", argv[i]);
        if (takes_value(option->kind) && i + 1 == argc)
            usage_error("%s needs a value", argv[i]);
        apply(o, option, takes_value(option->kind) ? argv[++i] : NULL);
    }
    if (!server)
        usage_error("which server? Give host:display");
    if (!options_server(server, &o->host, &o->port))
        usage_error("cannot read '%s'; use host:display, e.g. host:0", server);
    if (o->edgewidth == 0 && (!o->evdev || !o->hotkey.set))
        usage_error("-edgewidth 0 leaves only the hotkey, which needs -backend evdev");
    o->dx = (strstr(o->side, "east") != NULL) - (strstr(o->side, "west") != NULL);
    o->dy = (strstr(o->side, "south") != NULL) - (strstr(o->side, "north") != NULL);
    if (!o->layout)
        o->layout = local_layout();
}
