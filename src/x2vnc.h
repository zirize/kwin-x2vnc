/* kwin-x2vnc: x2vnc for KDE Plasma on Wayland. What the source files share. See docs/design.md. */
#ifndef X2VNC_H
#define X2VNC_H

#include <gio/gio.h>
#include <stdbool.h>
#include <stdint.h>

#define VERSION "0.1.0"
#define PROG "kwin-x2vnc"
#define BUS_NAME "net.zirize.x2vnc"

/* -- options.c -- */

enum { MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, MOD_META = 8 };

typedef struct {
    bool set;
    unsigned mods;
    char *name;                 /* X keysym name */
    int code;                   /* evdev code; filled in once the keyboard layout is known */
} Hotkey;

typedef struct {
    char *host;
    int port;
    const char *side;
    int dx, dy;                 /* way over, per axis: +1 enters at the remote's left or top */
    Hotkey hotkey, escape;
    char *passwdfile, *layout, *device_name;
    double accel, speed;        /* speed 0: use accel */
    int timeout, edgewidth, scrolllines, delay;
    bool wheelhack, reversewheel, navhack, mac, trimsel, clipboard, evdev, kwin_script;
} Options;

void options_parse(Options *o, int argc, char **argv);  /* ends the program on an error */
bool options_server(const char *text, char **host, int *port);
bool options_hotkey(const char *text, Hotkey *key);
char *hotkey_qt_sequence(const Hotkey *key);
int hotkey_qt_code(const Hotkey *key);                  /* 0 for keys not known to it */

/* -- vncauth.c -- */

void des(const uint8_t key[8], const uint8_t in[8], uint8_t out[8], bool decrypt);
void vnc_response(const char *password, const uint8_t challenge[16], uint8_t answer[16]);
char *passwd_read(const char *path, GError **error);
bool passwd_write(const char *path, const char *password, GError **error);
char *passwd_ask(const char *path, GError **error);     /* NULL without error: nobody to ask, or nothing entered */

/* -- keymap.c: evdev key codes to X keysyms -- */

bool keymap_load(const char *layout);
void keymap_reset(void);                                /* nothing pressed, no lock on */
void keymap_update(int code, bool down);
uint32_t keymap_keysym(int code);
int keymap_code(const char *name);                      /* 0 if no key has that name */

/* -- rfb.c: the VNC client -- */

typedef struct {
    int fd;
    int width, height;
    char *error;                /* set by the first failure; nothing is sent after it */
    GByteArray *in;
    bool rich_clipboard;        /* the server knows the extended clipboard */
    gint64 offered_at;
    char *remote_text;          /* last text copied on the remote side */
    char *local_text;           /* offered to the remote side */
} Rfb;

typedef char *(*PasswordFunc)(GError **error);          /* returns a copy, or NULL */

#define RFB_ERROR rfb_error_quark()
enum { RFB_ERROR_FAILED, RFB_ERROR_PASSWORD };
GQuark rfb_error_quark(void);

Rfb *rfb_connect(const char *host, int port, PasswordFunc password, GError **error);
void rfb_close(Rfb *r);
void rfb_pointer(Rfb *r, int x, int y, int mask);
void rfb_key(Rfb *r, uint32_t keysym, bool down);
void rfb_offer_text(Rfb *r, const char *text);
void rfb_offer_plainly(Rfb *r);
bool rfb_read(Rfb *r);                                  /* false: r->error says why */
bool rfb_parse(Rfb *r);                                 /* the part after the socket, for tests */

/* -- the two capture backends: evdev.c, portal.c -- */

typedef struct {
    void (*start)(void);
    bool (*arm)(Rfb *rfb, GError **error);              /* takes rfb over if it succeeds */
    bool (*armed)(void);        /* waits for the push that crosses */
    bool (*held)(void);         /* a key or button is down */
    int (*locks)(int codes[2]); /* lock keys that are on; how many */
    void (*release)(const double *point);               /* point: where to put the pointer, or NULL */
} Capture;

extern const Capture evdev_capture, portal_capture;

/* -- daemon.c -- */

extern Options opt;
extern GDBusConnection *bus;

void say(const char *format, ...) G_GNUC_PRINTF(1, 2);
bool crossed_over(void);
void begin(Rfb *rfb, const char *source);
void leave(const char *why, bool over_edge);
void G_GNUC_NORETURN fail(int status, const char *format, ...) G_GNUC_PRINTF(2, 3);

/* Input from a backend. Each of these may end in leave(). */
void input_motion(double dx, double dy);
void input_wheel(int dx, int dy);                       /* whole notches; right and up are positive */
void input_key(int code, bool down);                    /* a key or a mouse button, by evdev code */

#endif
