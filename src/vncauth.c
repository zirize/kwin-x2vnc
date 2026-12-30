/* VNC password authentication: DES with the bit-reversed keys VNC uses, and vncpasswd files.
 *
 * DES is written out here because VNC needs it and libraries are dropping it. It protects next to nothing. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "x2vnc.h"

static const uint8_t PC1[56] = {
    57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2, 59, 51, 43, 35, 27, 19, 11, 3, 60, 52, 44, 36,
    63, 55, 47, 39, 31, 23, 15, 7, 62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45, 37, 29, 21, 13, 5, 28, 20, 12, 4};
static const uint8_t PC2[48] = {
    14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4, 26, 8, 16, 7, 27, 20, 13, 2,
    41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32};
static const uint8_t P[32] = {
    16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10, 2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25};
static const uint8_t SHIFTS[16] = {1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1};
static const char SBOX[8][65] = {               /* four rows of sixteen hexadecimal digits each */
    "e4d12fb83a6c5907" "0f74e2d1a6cb9538" "41e8d62bfc973a50" "fc8249175b3ea06d",
    "f18e6b34972dc05a" "3d47f28ec01a69b5" "0e7ba4d158c6932f" "d8a13f42b67c05e9",
    "a09e63f51dc7b428" "d709346a285ecbf1" "d6498f30b12c5ae7" "1ad069874fe3b52c",
    "7de3069a1285bc4f" "d8b56f03472c1ae9" "a690cb7df13e5284" "3f06a1d8945bc72e",
    "2c417ab6853fd0e9" "eb2c47d150fa3986" "421bad78f9c5630e" "b8c71e2d6f09a453",
    "c1af92680d34e75b" "af427c9561de0b38" "9ef528c3704a1db6" "432c95fabe17608d",
    "4b2ef08d3c975a61" "d0b7491ae35c2f86" "14bdc37eaf680592" "6bd814a7950fe23c",
    "d2846fb1a93e50c7" "1fd8a374c56b0e92" "7b419ce206adf358" "21e74a8dfc90356b"};

static void to_bits(const uint8_t in[8], uint8_t bits[64])
{
    for (int i = 0; i < 64; i++)
        bits[i] = in[i / 8] >> (7 - i % 8) & 1;
}

/* The initial permutation: where bit I of the result comes from. */
static int ip(int i)
{
    static const uint8_t first[8] = {57, 59, 61, 63, 56, 58, 60, 62};
    return first[i / 8] - 8 * (i % 8);
}

void des(const uint8_t key[8], const uint8_t in[8], uint8_t out[8], bool decrypt)
{
    uint8_t bits[64], k[56], sub[16][48], half[2][32];

    to_bits(key, bits);
    for (int i = 0; i < 56; i++)
        k[i] = bits[PC1[i] - 1];
    for (int round = 0, shift = 0; round < 16; round++) {
        shift += SHIFTS[round];
        for (int i = 0; i < 48; i++) {
            int from = PC2[i] - 1;
            sub[round][i] = k[from < 28 ? (from + shift) % 28 : 28 + (from - 28 + shift) % 28];
        }
    }
    to_bits(in, bits);
    for (int i = 0; i < 64; i++)
        half[i / 32][i % 32] = bits[ip(i)];
    for (int round = 0; round < 16; round++) {
        const uint8_t *s = sub[decrypt ? 15 - round : round], *right = half[1];
        uint8_t f[32], next[32];
        for (int box = 0; box < 8; box++) {
            uint8_t b[6];
            for (int j = 0; j < 6; j++)
                b[j] = right[(4 * box + j + 31) % 32] ^ s[6 * box + j];
            int value = g_ascii_xdigit_value(
                SBOX[box][(b[0] * 2 + b[5]) * 16 + b[1] * 8 + b[2] * 4 + b[3] * 2 + b[4]]);
            for (int j = 0; j < 4; j++)
                f[4 * box + j] = value >> (3 - j) & 1;
        }
        for (int i = 0; i < 32; i++)
            next[i] = half[0][i] ^ f[P[i] - 1];
        memcpy(half[0], half[1], 32);
        memcpy(half[1], next, 32);
    }
    memset(out, 0, 8);
    for (int i = 0; i < 64; i++) {              /* the halves are swapped at the end */
        int to = ip(i);
        out[to / 8] |= half[1 - i / 32][i % 32] << (7 - to % 8);
    }
}

/* Only 8 bytes of a password count, and every byte is mirrored. */
static void password_key(const char *password, uint8_t key[8])
{
    size_t length = strnlen(password, 8);
    memset(key, 0, 8);
    for (size_t i = 0; i < 64; i++)
        if (i / 8 < length && (uint8_t)password[i / 8] >> (i % 8) & 1)
            key[i / 8] |= 0x80 >> (i % 8);
}

void vnc_response(const char *password, const uint8_t challenge[16], uint8_t answer[16])
{
    uint8_t key[8];
    password_key(password, key);
    des(key, challenge, answer, false);
    des(key, challenge + 8, answer + 8, false);
}

static const char FILE_KEY[9] = {23, 82, 107, 6, 35, 78, 88, 7, 0};     /* the same in every VNC */

char *passwd_read(const char *path, GError **error)
{
    uint8_t data[8], key[8], plain[8];
    FILE *f = fopen(path, "rbe");
    if (!f) {
        g_set_error(error, RFB_ERROR, RFB_ERROR_PASSWORD, "cannot read %s: %s", path, g_strerror(errno));
        return NULL;
    }
    size_t got = fread(data, 1, 8, f);
    fclose(f);
    if (got < 8) {
        g_set_error(error, RFB_ERROR, RFB_ERROR_PASSWORD, "%s is not a VNC password file", path);
        return NULL;
    }
    password_key(FILE_KEY, key);
    des(key, data, plain, true);
    return g_strndup((char *)plain, 8);
}

bool passwd_write(const char *path, const char *password, GError **error)
{
    uint8_t key[8], plain[8] = {0}, data[8];
    memcpy(plain, password, strnlen(password, 8));
    password_key(FILE_KEY, key);
    des(key, plain, data, false);
    return g_file_set_contents_full(path, (char *)data, 8, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}

static struct termios terminal;

static void on_interrupt(int number)
{
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &terminal);
    _exit(128 + number);
}

char *passwd_ask(const char *path, GError **error)
{
    char line[256] = "";
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &terminal) != 0)
        return NULL;
    if (path)
        printf("%s does not exist. Enter a password to create it.\n", path);
    printf("Password: ");
    fflush(stdout);
    struct sigaction action = {.sa_handler = on_interrupt}, before_int, before_term;
    sigaction(SIGINT, &action, &before_int);
    sigaction(SIGTERM, &action, &before_term);
    struct termios silent = terminal;
    silent.c_lflag &= ~ECHO;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
    if (!fgets(line, sizeof line, stdin))
        line[0] = '\0';
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &terminal);
    sigaction(SIGINT, &before_int, NULL);
    sigaction(SIGTERM, &before_term, NULL);
    printf("\n");
    line[strcspn(line, "\n")] = '\0';
    line[8] = '\0';
    if (!line[0] || (path && !passwd_write(path, line, error)))
        return NULL;
    return g_strdup(line);
}
