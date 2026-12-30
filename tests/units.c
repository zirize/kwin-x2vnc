/* Lets the Python tests call single parts of the program. Each command prints its result. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "x2vnc.h"

static char *word;

static char *password(G_GNUC_UNUSED GError **error)
{
    return g_strdup(word);
}

static void unhex(const char *text, uint8_t *out)
{
    for (int i = 0; i < 8; i++)
        out[i] = g_ascii_xdigit_value(text[2 * i]) << 4 | g_ascii_xdigit_value(text[2 * i + 1]);
}

/* An Rfb without a handshake; what it sends ends up in *OTHER. */
static Rfb *loose(int *other)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) != 0)
        abort();
    Rfb *r = g_new0(Rfb, 1);
    r->fd = pair[0];
    r->in = g_byte_array_new();
    r->width = 800;
    r->height = 600;
    r->local_text = g_strdup("local\ntext \xed\x95\x9c");
    *other = pair[1];
    return r;
}

static void print_state(Rfb *r)
{
    printf("%dx%d %s|%s|%u left\n", r->width, r->height, r->error ? r->error : "ok",
           r->remote_text ? r->remote_text : "", r->in->len);
}

/* Messages from stdin, STEP bytes at a time. */
static void parse(int step)
{
    uint8_t data[65536];
    int other;
    Rfb *r = loose(&other);
    size_t size = fread(data, 1, sizeof data, stdin);
    for (size_t at = 0; at < size; at += step) {
        g_byte_array_append(r->in, data + at, MIN((size_t)step, size - at));
        if (!rfb_parse(r))
            break;
    }
    print_state(r);
    close(other);
    rfb_close(r);
}

/* Random and slightly wrong messages for SECONDS; the sanitizers watch. */
static void fuzz(int seconds, int seed)
{
    static const uint8_t good[][40] = {
        {2}, {0, 0, 0, 1, 0, 0, 0, 0, 4, 0, 3, 0, 0xff, 0xff, 0xff, 0x21},
        {3, 0, 0, 0, 0, 0, 0, 5, 'h', 'e', 'l', 'l', 'o'},
        {3, 0, 0, 0, 0xff, 0xff, 0xff, 0xf8, 0x1f, 0, 0, 1, 0, 0, 0, 0},                /* capabilities */
        {3, 0, 0, 0, 0xff, 0xff, 0xff, 0xfc, 0x08, 0, 0, 1}, {3, 0, 0, 0, 0xff, 0xff, 0xff, 0xfc, 0x02, 0, 0, 1},
        /* provide, with zlib of "\0\0\0\3ab\0" */
        {3, 0, 0, 0, 255, 255, 255, 237, 16, 0, 0, 1, 120, 156, 99, 96, 96, 96, 78, 76, 98, 0, 0, 1, 250, 0, 199}};
    static const int sizes[] = {1, 16, 13, 16, 12, 12, 27};
    g_autoptr(GRand) rnd = g_rand_new_with_seed(seed);
    gint64 end = g_get_monotonic_time() + seconds * G_USEC_PER_SEC;
    long runs = 0, refused = 0, texts = 0;
    while (g_get_monotonic_time() < end) {
        int other;
        uint8_t sink[4096];
        Rfb *r = loose(&other);
        for (int n = 0; n < 12 && !r->error; n++) {
            uint8_t m[600];
            int which = g_rand_int_range(rnd, 0, G_N_ELEMENTS(good) + 1), size;
            if (which < (int)G_N_ELEMENTS(good)) {
                size = sizes[which];
                memcpy(m, good[which], size);
                for (int flips = g_rand_int_range(rnd, -3, 4); flips > 0; flips--)
                    m[g_rand_int_range(rnd, 0, size)] = g_rand_int_range(rnd, 0, 256);
            } else {
                size = g_rand_int_range(rnd, 1, sizeof m);
                for (int i = 0; i < size; i++)
                    m[i] = g_rand_int_range(rnd, 0, 256);
                m[0] = g_rand_int_range(rnd, 0, 4);
            }
            for (int at = 0, step; at < size && !r->error; at += step) {
                step = g_rand_int_range(rnd, 1, 40);
                step = MIN(step, size - at);
                g_byte_array_append(r->in, m + at, step);
                rfb_parse(r);
            }
            if (r->remote_text && !g_utf8_validate(r->remote_text, -1, NULL))
                abort();
            if (!r->width || !r->height)
                abort();
            while (read(other, sink, sizeof sink) > 0)
                ;
        }
        runs++;
        refused += r->error != NULL;
        texts += r->remote_text != NULL;
        close(other);
        rfb_close(r);
    }
    printf("%ld runs, %ld refused, %ld with text\n", runs, refused, texts);
}

int main(int argc, char **argv)
{
    const char *command = argc > 1 ? argv[1] : "";
    g_autoptr(GError) error = NULL;

    if (!strcmp(command, "des")) {                          /* pairs of KEY BLOCK, then en- and decrypted */
        for (int i = 2; i + 1 < argc; i += 2) {
            uint8_t key[8], in[8], out[8], back[8];
            unhex(argv[i], key);
            unhex(argv[i + 1], in);
            des(key, in, out, false);
            des(key, out, back, true);
            for (int j = 0; j < 8; j++)
                printf("%02x", out[j]);
            printf(" %s\n", memcmp(back, in, 8) ? "bad" : "ok");
        }
    } else if (!strcmp(command, "readpw")) {
        g_autofree char *found = passwd_read(argv[2], &error);
        puts(found ? found : error->message);
    } else if (!strcmp(command, "writepw")) {
        return !passwd_write(argv[2], argv[3], &error);
    } else if (!strcmp(command, "options")) {
        Options o;
        options_parse(&o, argc - 1, argv + 1);
        g_autofree char *key = o.hotkey.set ? hotkey_qt_sequence(&o.hotkey) : g_strdup("none");
        printf("%s %d %s %d,%d %s %s %x timeout=%d accel=%g speed=%g delay=%d lines=%d wheel=%d%d nav=%d mac=%d trim=%d "
               "clip=%d layout=%s passwd=%s\n", o.host, o.port, o.side, o.dx, o.dy, o.evdev ? "evdev" : "portal", key,
               o.hotkey.set ? hotkey_qt_code(&o.hotkey) : 0, o.timeout, o.accel, o.speed, o.delay, o.scrolllines,
               o.wheelhack, o.reversewheel, o.navhack, o.mac, o.trimsel, o.clipboard, o.layout,
               o.passwdfile ? o.passwdfile : "");
    } else if (!strcmp(command, "keys")) {                  /* LAYOUT NAME... */
        if (!keymap_load(argv[2]))
            return 1;
        for (int i = 3; i < argc; i++)
            printf("%d ", keymap_code(argv[i]));
        puts("");
    } else if (!strcmp(command, "connect")) {               /* PORT PASSWORD TIMES */
        word = argv[3];                                     /* "" = nobody knows it */
        for (int i = 0; i < atoi(argv[4]); i++) {
            g_autoptr(GError) why = NULL;
            Rfb *r = rfb_connect("127.0.0.1", atoi(argv[2]), password, &why);
            if (r) {
                rfb_pointer(r, 1, 1, 0);
                printf("%dx%d\n", r->width, r->height);
            } else {
                puts(why->message);
            }
            rfb_close(r);
        }
    } else if (!strcmp(command, "parse")) {
        parse(atoi(argv[2]));
    } else if (!strcmp(command, "fuzz")) {
        fuzz(atoi(argv[2]), atoi(argv[3]));
    } else {
        return 2;
    }
    return 0;
}
