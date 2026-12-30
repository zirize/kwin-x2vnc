/* A minimal VNC (RFB) client: pointer, keys and clipboard text. It never asks for a framebuffer update, so the
 * server sends no pixels. Everything read here comes from the network: check each length before use. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#include "x2vnc.h"

#define TIMEOUT_US (1 * G_USEC_PER_SEC)     /* limit of a connect, a send, a step of the handshake */
#define SILENCE_MS 5000                     /* input not even acknowledged for so long: the network is gone */
#define PLAINLY_US 300000

#define ENC_DESKTOP_SIZE (-223)
#define ENC_EXT_CLIPBOARD ((int32_t)0xC0A1E5CE)
#define CLIP_TEXT 1u
#define CLIP_CAPS (1u << 24)
#define CLIP_REQUEST (1u << 25)
#define CLIP_NOTIFY (1u << 27)
#define CLIP_PROVIDE (1u << 28)
#define CLIP_MAX (4 << 20)
#define NAME_MAX_BYTES (1 << 20)

G_DEFINE_QUARK(rfb-error, rfb_error)

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int get16(const uint8_t *p)
{
    return p[0] << 8 | p[1];
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

static bool broken(Rfb *r, const char *format, ...) G_GNUC_PRINTF(2, 3);

/* Note the first error. Always false. */
static bool broken(Rfb *r, const char *format, ...)
{
    if (!r->error) {
        va_list args;
        va_start(args, format);
        r->error = g_strdup_vprintf(format, args);
        va_end(args);
    }
    return false;
}

/* Wait until the socket is ready. False at the deadline, with errno set. */
static bool wait_for(int fd, short events, gint64 deadline)
{
    struct pollfd p = {.fd = fd, .events = events};
    for (;;) {
        gint64 left = deadline - g_get_monotonic_time();
        int n = left > 0 ? poll(&p, 1, left / 1000 + 1) : 0;
        if (n > 0)
            return true;
        if (n == 0) {
            errno = ETIMEDOUT;
            return false;
        }
        if (errno != EINTR)
            return false;
    }
}

static bool send_all(Rfb *r, const void *data, size_t size)
{
    const uint8_t *p = data;
    gint64 deadline = g_get_monotonic_time() + TIMEOUT_US;
    while (size && !r->error) {
        ssize_t n = send(r->fd, p, size, MSG_NOSIGNAL);
        if (n >= 0) {
            p += n;
            size -= n;
        } else if (errno == EAGAIN) {
            if (!wait_for(r->fd, POLLOUT, deadline))
                broken(r, "%s", g_strerror(errno));
        } else if (errno != EINTR) {
            broken(r, "%s", g_strerror(errno));
        }
    }
    return !r->error;
}

static bool recv_all(Rfb *r, void *data, size_t size)
{
    uint8_t *p = data;
    gint64 deadline = g_get_monotonic_time() + TIMEOUT_US;
    while (size && !r->error) {
        ssize_t n = recv(r->fd, p, size, 0);
        if (n > 0) {
            p += n;
            size -= n;
        } else if (n == 0) {
            broken(r, "server closed the connection");
        } else if (errno == EAGAIN) {
            if (!wait_for(r->fd, POLLIN, deadline))
                broken(r, "%s", g_strerror(errno));
        } else if (errno != EINTR) {
            broken(r, "%s", g_strerror(errno));
        }
    }
    return !r->error;
}

/* The server's words about a refusal. */
static char *reason(Rfb *r)
{
    uint8_t size[4];
    char text[1001] = "";
    if (recv_all(r, size, 4)) {
        uint32_t n = MIN(get32(size), sizeof text - 1);
        if (recv_all(r, text, n))
            text[n] = '\0';
        else
            text[0] = '\0';
    }
    for (char *p = text; *p; p++)               /* it goes to a terminal */
        if (g_ascii_iscntrl(*p))
            *p = ' ';
    return g_utf8_make_valid(text, -1);
}

static bool handshake(Rfb *r, PasswordFunc ask, GError **error)
{
    uint8_t b[256], types[255];
    int count = 0, minor = 8, kind = 0;

    if (!recv_all(r, b, 12))
        return false;
    b[12] = '\0';
    if (!g_regex_match_simple("^RFB \\d{3}\\.\\d{3}\n$", (char *)b, 0, 0) || memcmp(b + 4, "003", 3) < 0)
        return broken(r, "this is not a VNC server");
    if (memcmp(b + 4, "003", 3) == 0)
        minor = atoi((char *)b + 8);
    minor = minor >= 8 ? 8 : minor == 7 ? 7 : 3;
    char version[13];
    g_snprintf(version, sizeof version, "RFB 003.%03d\n", minor);
    if (!send_all(r, version, 12))
        return false;
    if (minor == 3) {                           /* the server decides */
        if (!recv_all(r, b, 4))
            return false;
        if (get32(b)) {
            types[0] = MIN(get32(b), 255);
            count = 1;
        }
    } else {
        if (!recv_all(r, b, 1) || !recv_all(r, types, b[0]))
            return false;
        count = b[0];
    }
    if (!count) {
        g_autofree char *why = reason(r);
        g_clear_pointer(&r->error, g_free);
        return broken(r, "the server refuses: %s", why);
    }
    for (int i = 0; i < count; i++)
        if (types[i] == 1 || (types[i] == 2 && kind != 1))
            kind = types[i];
    if (!kind) {
        g_autoptr(GString) list = g_string_new(NULL);
        for (int i = 0; i < count; i++)
            g_string_append_printf(list, " %d", types[i]);
        return broken(r, "the server offers only unsupported security types:%s", list->str);
    }
    b[0] = kind;
    if (minor > 3 && !send_all(r, b, 1))
        return false;
    if (kind == 2) {
        g_autofree char *password = ask(error);
        if (error && *error)
            return false;
        if (!password || !password[0])
            return broken(r, "the server wants a password; use -passwdfile");
        uint8_t answer[16];
        if (!recv_all(r, b, 16))
            return false;
        vnc_response(password, b, answer);
        if (!send_all(r, answer, 16))
            return false;
    }
    if (kind == 2 || minor == 8) {
        if (!recv_all(r, b, 4))
            return false;
        if (get32(b)) {
            g_autofree char *why = minor == 8 ? reason(r) : NULL;
            g_set_error(error, RFB_ERROR, RFB_ERROR_PASSWORD, "wrong password%s%s%s",
                        why ? " (" : "", why ? why : "", why ? ")" : "");
            return false;
        }
    }
    if (!send_all(r, "\1", 1) || !recv_all(r, b, 24))       /* 1 = shared: leave the other viewers connected */
        return false;
    r->width = get16(b);
    r->height = get16(b + 2);
    if (!r->width || !r->height)
        return broken(r, "the server has no desktop");
    uint32_t left = get32(b + 20);              /* the desktop's name */
    if (left > NAME_MAX_BYTES)
        return broken(r, "this is not a proper VNC server");
    for (; left; left -= MIN(left, sizeof b))
        if (!recv_all(r, b, MIN(left, sizeof b)))
            return false;
    /* Without DesktopSize, TigerVNC closes the connection when the desktop changes its size. */
    uint8_t encodings[16] = {2, 0, 0, 3};
    put32(encodings + 8, (uint32_t)ENC_DESKTOP_SIZE);       /* after 0, raw */
    put32(encodings + 12, (uint32_t)ENC_EXT_CLIPBOARD);
    return send_all(r, encodings, sizeof encodings);
}

static int open_socket(const char *host, int port, GError **error)
{
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *list = NULL;
    char number[8];
    int fd = -1, code;

    g_snprintf(number, sizeof number, "%d", port);
    if ((code = getaddrinfo(host, number, &hints, &list)) != 0) {
        g_set_error(error, RFB_ERROR, RFB_ERROR_FAILED, "%s: %s", host, gai_strerror(code));
        return -1;
    }
    code = EHOSTUNREACH;
    for (struct addrinfo *a = list; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) {
            code = errno;
            continue;
        }
        int one = 1, silence = SILENCE_MS;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &silence, sizeof silence);
        code = 0;
        if (connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
            socklen_t size = sizeof code;
            code = errno;
            if (code == EINPROGRESS) {
                if (!wait_for(fd, POLLOUT, g_get_monotonic_time() + TIMEOUT_US))
                    code = errno;
                else
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &code, &size);
            }
        }
        if (code) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(list);
    if (fd < 0)
        g_set_error_literal(error, RFB_ERROR, RFB_ERROR_FAILED, g_strerror(code));
    return fd;
}

Rfb *rfb_connect(const char *host, int port, PasswordFunc password, GError **error)
{
    GError *why = NULL;
    int fd = open_socket(host, port, error);
    if (fd < 0)
        return NULL;
    Rfb *r = g_new0(Rfb, 1);
    r->fd = fd;
    r->in = g_byte_array_new();
    if (handshake(r, password, &why))
        return r;
    if (!why)
        why = g_error_new_literal(RFB_ERROR, RFB_ERROR_FAILED, r->error ? r->error : "failed");
    g_propagate_error(error, why);
    rfb_close(r);
    return NULL;
}

void rfb_close(Rfb *r)
{
    if (!r)
        return;
    close(r->fd);
    g_byte_array_unref(r->in);
    g_free(r->error);
    g_free(r->remote_text);
    g_free(r->local_text);
    g_free(r);
}

void rfb_pointer(Rfb *r, int x, int y, int mask)
{
    uint8_t m[6] = {5, mask, x >> 8, x, y >> 8, y};
    send_all(r, m, sizeof m);
}

void rfb_key(Rfb *r, uint32_t keysym, bool down)
{
    uint8_t m[8] = {4, down};
    put32(m + 4, keysym);
    send_all(r, m, sizeof m);
}

/* -- clipboard: the extended clipboard pseudo-encoding (UTF-8), or plain Latin-1 -- */

static void send_clip(Rfb *r, uint32_t flags, const uint8_t *payload, size_t size)
{
    g_autofree uint8_t *m = g_malloc0(12 + size);
    m[0] = 6;
    put32(m + 4, -(uint32_t)(4 + size));        /* a negative length marks the extension */
    put32(m + 8, flags);
    if (size)
        memcpy(m + 12, payload, size);
    send_all(r, m, 12 + size);
}

/* TEXT with every CRLF as LF, and then with every LF as EOL. */
static GString *with_eol(const char *text, const char *eol)
{
    GString *s = g_string_new(text);
    g_string_replace(s, "\r\n", "\n", 0);
    if (strcmp(eol, "\n") != 0)
        g_string_replace(s, "\n", eol, 0);
    return s;
}

static void provide_text(Rfb *r)
{
    g_autoptr(GString) text = with_eol(r->local_text, "\r\n");
    size_t size = text->len + 1;                /* the closing NUL counts */
    g_autofree uint8_t *raw = g_malloc(4 + size);
    uLongf packed_size = compressBound(4 + size);
    g_autofree uint8_t *packed = g_malloc(packed_size);
    put32(raw, size);
    memcpy(raw + 4, text->str, size);
    if (compress(packed, &packed_size, raw, 4 + size) == Z_OK)
        send_clip(r, CLIP_PROVIDE | CLIP_TEXT, packed, packed_size);
}

void rfb_offer_text(Rfb *r, const char *text)
{
    if (strlen(text) > CLIP_MAX)
        return;
    g_free(r->local_text);
    r->local_text = g_strdup(text);
    r->offered_at = g_get_monotonic_time();
    if (r->rich_clipboard)
        send_clip(r, CLIP_NOTIFY | CLIP_TEXT, NULL, 0);
}

/* For servers without the extended clipboard, which would have said so by now. */
void rfb_offer_plainly(Rfb *r)
{
    if (!r->offered_at || g_get_monotonic_time() - r->offered_at < PLAINLY_US)
        return;
    r->offered_at = 0;
    if (r->rich_clipboard)
        return;
    g_autoptr(GString) text = with_eol(r->local_text, "\n");
    g_autofree uint8_t *m = g_malloc0(8 + text->len);
    size_t size = 0;
    for (const char *p = text->str; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        m[8 + size++] = c < 256 ? c : '?';
    }
    m[0] = 6;
    put32(m + 4, size);
    send_all(r, m, 8 + size);
}

static void set_remote_text(Rfb *r, char *text)
{
    g_free(r->remote_text);
    r->remote_text = text;
}

static bool take_provided(Rfb *r, const uint8_t *data, size_t size)
{
    g_autofree uint8_t *raw = g_malloc(CLIP_MAX);
    z_stream z = {.next_in = (uint8_t *)data, .avail_in = size, .next_out = raw, .avail_out = CLIP_MAX};
    if (inflateInit(&z) != Z_OK)
        return broken(r, "out of memory");
    int code = inflate(&z, Z_SYNC_FLUSH);
    size_t got = CLIP_MAX - z.avail_out;
    inflateEnd(&z);
    if ((code != Z_OK && code != Z_STREAM_END && code != Z_BUF_ERROR) || got < 4)
        return broken(r, "bad clipboard message");
    g_autofree char *text = g_utf8_make_valid((char *)raw + 4, strnlen((char *)raw + 4, MIN(get32(raw), got - 4)));
    set_remote_text(r, g_string_free(with_eol(text, "\n"), FALSE));
    return true;
}

static bool on_clip(Rfb *r, const uint8_t *body, size_t size)
{
    static const uint8_t no_unasked_text[4];
    if (size < 4)
        return broken(r, "bad clipboard message");
    uint32_t flags = get32(body);
    if (flags & CLIP_CAPS) {
        send_clip(r, CLIP_CAPS | CLIP_REQUEST | CLIP_NOTIFY | CLIP_PROVIDE | CLIP_TEXT, no_unasked_text, 4);
        r->rich_clipboard = true;
        if (r->local_text)
            send_clip(r, CLIP_NOTIFY | CLIP_TEXT, NULL, 0);
    } else if (!(flags & CLIP_TEXT)) {
        return true;
    } else if (flags & CLIP_NOTIFY) {
        send_clip(r, CLIP_REQUEST | CLIP_TEXT, NULL, 0);
    } else if (flags & CLIP_REQUEST) {
        if (r->local_text)
            provide_text(r);
    } else if (flags & CLIP_PROVIDE) {
        return take_provided(r, body + 4, size - 4);
    }
    return !r->error;
}

/* -- what the server sends -- */

/* Handle the message at P. Returns its length, 0 if more is needed, -1 on an error. */
static gint64 on_message(Rfb *r, const uint8_t *p, size_t have)
{
    if (p[0] == 0) {                            /* an update: not asked for, so only a new size */
        if (have < 4)
            return 0;
        size_t end = 4 + 12 * (size_t)get16(p + 2);
        for (size_t at = 4; at < end; at += 12) {
            if (have < at + 12)
                return 0;
            if ((int32_t)get32(p + at + 8) != ENC_DESKTOP_SIZE) {
                broken(r, "unexpected update, encoding %d", (int32_t)get32(p + at + 8));
                return -1;
            }
            if (get16(p + at + 4) && get16(p + at + 6)) {
                r->width = get16(p + at + 4);
                r->height = get16(p + at + 6);
            }
        }
        return end;
    }
    if (p[0] == 2)                              /* bell */
        return 1;
    if (p[0] == 3) {                            /* cut text */
        if (have < 8)
            return 0;
        gint64 size = (int32_t)get32(p + 4), length = ABS(size);
        if (8 + length > CLIP_MAX) {
            broken(r, "clipboard message too large");
            return -1;
        }
        if ((gint64)have < 8 + length)
            return 0;
        if (size < 0) {
            if (!on_clip(r, p + 8, length))
                return -1;
        } else {
            GString *text = g_string_new(NULL);
            for (gint64 i = 0; i < length && p[8 + i]; i++)
                g_string_append_unichar(text, p[8 + i]);
            set_remote_text(r, g_string_free(text, FALSE));
        }
        return 8 + length;
    }
    broken(r, "unexpected server message %d", p[0]);
    return -1;
}

bool rfb_parse(Rfb *r)
{
    size_t done = 0;
    gint64 n = 1;
    while (done < r->in->len && (n = on_message(r, r->in->data + done, r->in->len - done)) > 0)
        done += n;
    if (done)
        g_byte_array_remove_range(r->in, 0, done);
    return n >= 0;
}

bool rfb_read(Rfb *r)
{
    uint8_t data[65536];
    ssize_t n = recv(r->fd, data, sizeof data, 0);
    if (n == 0)
        return broken(r, "server closed the connection");
    if (n < 0)
        return errno == EAGAIN || errno == EINTR || broken(r, "%s", g_strerror(errno));
    g_byte_array_append(r->in, data, n);
    return rfb_parse(r);
}
