/* evdev key codes to X keysyms for the remote layout, with libxkbcommon. */
#include <string.h>
#include <xkbcommon/xkbcommon.h>

#include "x2vnc.h"

static struct xkb_keymap *keymap;
static struct xkb_state *state;

bool keymap_load(const char *layout)
{
    char **parts = g_strsplit(layout, "(", 2);          /* LAYOUT(VARIANT) */
    if (parts[0] && parts[1])
        parts[1][strcspn(parts[1], ")")] = '\0';
    struct xkb_rule_names names = {"evdev", "pc105", parts[0] ? parts[0] : "", parts[0] && parts[1] ? parts[1] : "", ""};
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    xkb_state_unref(state);
    xkb_keymap_unref(keymap);
    state = NULL;
    keymap = ctx ? xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    xkb_context_unref(ctx);
    g_strfreev(parts);
    if (keymap)
        keymap_reset();
    return keymap != NULL;
}

void keymap_reset(void)
{
    xkb_state_unref(state);
    state = xkb_state_new(keymap);
}

void keymap_update(int code, bool down)
{
    xkb_state_update_key(state, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
}

uint32_t keymap_keysym(int code)
{
    return xkb_state_key_get_one_sym(state, code + 8);
}

int keymap_code(const char *name)
{
    xkb_keysym_t want = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
    if (want == XKB_KEY_NoSymbol)
        want = xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
    keymap_reset();
    for (int code = 1; want != XKB_KEY_NoSymbol && code < 248; code++)
        if (keymap_keysym(code) == want)
            return code;
    return 0;
}
