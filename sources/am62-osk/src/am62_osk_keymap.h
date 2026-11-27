/*
 * am62-osk — Static in-memory XKB keymap (evdev + 8 rule) & ASCII-to-evdev helper.
 * Uploaded via memfd_create + F_SEAL_* to zwp_virtual_keyboard_v1.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_OSK_KEYMAP_H
#define AM62_OSK_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Linux input-event-codes.h keycode constants (portable across OSes) */
#define AM62_KEY_ESC        1u
#define AM62_KEY_1          2u
#define AM62_KEY_2          3u
#define AM62_KEY_3          4u
#define AM62_KEY_4          5u
#define AM62_KEY_5          6u
#define AM62_KEY_6          7u
#define AM62_KEY_7          8u
#define AM62_KEY_8          9u
#define AM62_KEY_9         10u
#define AM62_KEY_0         11u
#define AM62_KEY_MINUS     12u
#define AM62_KEY_EQUAL     13u
#define AM62_KEY_BACKSPACE 14u
#define AM62_KEY_TAB       15u
#define AM62_KEY_Q         16u
#define AM62_KEY_W         17u
#define AM62_KEY_E         18u
#define AM62_KEY_R         19u
#define AM62_KEY_T         20u
#define AM62_KEY_Y         21u
#define AM62_KEY_U         22u
#define AM62_KEY_I         23u
#define AM62_KEY_O         24u
#define AM62_KEY_P         25u
#define AM62_KEY_LEFTBRACE 26u
#define AM62_KEY_RIGHTBRACE 27u
#define AM62_KEY_ENTER     28u
#define AM62_KEY_LEFTCTRL  29u
#define AM62_KEY_A         30u
#define AM62_KEY_S         31u
#define AM62_KEY_D         32u
#define AM62_KEY_F         33u
#define AM62_KEY_G         34u
#define AM62_KEY_H         35u
#define AM62_KEY_J         36u
#define AM62_KEY_K         37u
#define AM62_KEY_L         38u
#define AM62_KEY_SEMICOLON 39u
#define AM62_KEY_APOSTROPHE 40u
#define AM62_KEY_GRAVE     41u
#define AM62_KEY_LEFTSHIFT 42u
#define AM62_KEY_BACKSLASH 43u
#define AM62_KEY_Z         44u
#define AM62_KEY_X         45u
#define AM62_KEY_C         46u
#define AM62_KEY_V         47u
#define AM62_KEY_B         48u
#define AM62_KEY_N         49u
#define AM62_KEY_M         50u
#define AM62_KEY_COMMA     51u
#define AM62_KEY_DOT       52u
#define AM62_KEY_SLASH     53u
#define AM62_KEY_RIGHTSHIFT 54u
#define AM62_KEY_LEFTALT   56u
#define AM62_KEY_SPACE     57u
#define AM62_KEY_CAPSLOCK  58u
#define AM62_KEY_UP       103u
#define AM62_KEY_LEFT     105u
#define AM62_KEY_RIGHT    106u
#define AM62_KEY_DOWN     108u
#define AM62_KEY_DELETE   111u

/* XKB modifier bitmasks matching xkb_keymap below */
#define AM62_MOD_SHIFT    (1u << 0)
#define AM62_MOD_LOCK     (1u << 1)
#define AM62_MOD_CTRL     (1u << 2)
#define AM62_MOD_ALT      (1u << 3)

/*
 * Complete minimal US-QWERTY XKB keymap using the evdev + 8 keycode rule.
 * Note: virtual-keyboard-unstable-v1 requires the memfd size to INCLUDE the
 * trailing NUL byte (sizeof(AM62_OSK_XKB_KEYMAP)).
 */
static const char AM62_OSK_XKB_KEYMAP[] =
"xkb_keymap {\n"
"xkb_keycodes \"am62_evdev\" {\n"
"    minimum = 8;\n"
"    maximum = 255;\n"
"    <ESC>  = 9;\n"
"    <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13; <AE05> = 14;\n"
"    <AE06> = 15; <AE07> = 16; <AE08> = 17; <AE09> = 18; <AE10> = 19;\n"
"    <AE11> = 20; <AE12> = 21; <BKSP> = 22; <TAB>  = 23;\n"
"    <AD01> = 24; <AD02> = 25; <AD03> = 26; <AD04> = 27; <AD05> = 28;\n"
"    <AD06> = 29; <AD07> = 30; <AD08> = 31; <AD09> = 32; <AD10> = 33;\n"
"    <AD11> = 34; <AD12> = 35; <RTRN> = 36; <LCTL> = 37;\n"
"    <AC01> = 38; <AC02> = 39; <AC03> = 40; <AC04> = 41; <AC05> = 42;\n"
"    <AC06> = 43; <AC07> = 44; <AC08> = 45; <AC09> = 46; <AC10> = 47;\n"
"    <AC11> = 48; <TLDE> = 49; <LFSH> = 50; <BKSL> = 51;\n"
"    <AB01> = 52; <AB02> = 53; <AB03> = 54; <AB04> = 55; <AB05> = 56;\n"
"    <AB06> = 57; <AB07> = 58; <AB08> = 59; <AB09> = 60; <AB10> = 61;\n"
"    <RTSH> = 62; <LALT> = 64; <SPCE> = 65; <CAPS> = 66;\n"
"    <UP>   = 111; <LEFT> = 113; <RGHT> = 114; <DOWN> = 116; <DELE> = 119;\n"
"};\n"
"xkb_types \"am62_types\" {\n"
"    virtual_modifiers NumLock,Alt;\n"
"    type \"ONE_LEVEL\" {\n"
"        modifiers = none;\n"
"        level_name[Level1] = \"Any\";\n"
"    };\n"
"    type \"TWO_LEVEL\" {\n"
"        modifiers = Shift;\n"
"        map[Shift] = Level2;\n"
"        level_name[Level1] = \"Base\";\n"
"        level_name[Level2] = \"Shift\";\n"
"    };\n"
"    type \"ALPHABETIC\" {\n"
"        modifiers = Shift+Lock;\n"
"        map[Shift] = Level2;\n"
"        map[Lock] = Level2;\n"
"        level_name[Level1] = \"Base\";\n"
"        level_name[Level2] = \"Caps\";\n"
"    };\n"
"};\n"
"xkb_compatibility \"am62_compat\" {\n"
"    interpret Shift_L { action = SetMods(modifiers=Shift); };\n"
"    interpret Shift_R { action = SetMods(modifiers=Shift); };\n"
"    interpret Caps_Lock { action = LockMods(modifiers=Lock); };\n"
"    interpret Control_L { action = SetMods(modifiers=Control); };\n"
"    interpret Alt_L { action = SetMods(modifiers=Mod1); };\n"
"};\n"
"xkb_symbols \"am62_us\" {\n"
"    name[group1] = \"English (US)\";\n"
"    key <ESC>  { [ Escape ] };\n"
"    key <AE01> { [ 1, exclam ] };\n"
"    key <AE02> { [ 2, at ] };\n"
"    key <AE03> { [ 3, numbersign ] };\n"
"    key <AE04> { [ 4, dollar ] };\n"
"    key <AE05> { [ 5, percent ] };\n"
"    key <AE06> { [ 6, asciicircum ] };\n"
"    key <AE07> { [ 7, ampersand ] };\n"
"    key <AE08> { [ 8, asterisk ] };\n"
"    key <AE09> { [ 9, parenleft ] };\n"
"    key <AE10> { [ 0, parenright ] };\n"
"    key <AE11> { [ minus, underscore ] };\n"
"    key <AE12> { [ equal, plus ] };\n"
"    key <BKSP> { [ BackSpace ] };\n"
"    key <TAB>  { [ Tab ] };\n"
"    key <AD01> { type=\"ALPHABETIC\", [ q, Q ] };\n"
"    key <AD02> { type=\"ALPHABETIC\", [ w, W ] };\n"
"    key <AD03> { type=\"ALPHABETIC\", [ e, E ] };\n"
"    key <AD04> { type=\"ALPHABETIC\", [ r, R ] };\n"
"    key <AD05> { type=\"ALPHABETIC\", [ t, T ] };\n"
"    key <AD06> { type=\"ALPHABETIC\", [ y, Y ] };\n"
"    key <AD07> { type=\"ALPHABETIC\", [ u, U ] };\n"
"    key <AD08> { type=\"ALPHABETIC\", [ i, I ] };\n"
"    key <AD09> { type=\"ALPHABETIC\", [ o, O ] };\n"
"    key <AD10> { type=\"ALPHABETIC\", [ p, P ] };\n"
"    key <AD11> { [ bracketleft, braceleft ] };\n"
"    key <AD12> { [ bracketright, braceright ] };\n"
"    key <RTRN> { [ Return ] };\n"
"    key <LCTL> { [ Control_L ] };\n"
"    key <AC01> { type=\"ALPHABETIC\", [ a, A ] };\n"
"    key <AC02> { type=\"ALPHABETIC\", [ s, S ] };\n"
"    key <AC03> { type=\"ALPHABETIC\", [ d, D ] };\n"
"    key <AC04> { type=\"ALPHABETIC\", [ f, F ] };\n"
"    key <AC05> { type=\"ALPHABETIC\", [ g, G ] };\n"
"    key <AC06> { type=\"ALPHABETIC\", [ h, H ] };\n"
"    key <AC07> { type=\"ALPHABETIC\", [ j, J ] };\n"
"    key <AC08> { type=\"ALPHABETIC\", [ k, K ] };\n"
"    key <AC09> { type=\"ALPHABETIC\", [ l, L ] };\n"
"    key <AC10> { [ semicolon, colon ] };\n"
"    key <AC11> { [ apostrophe, quotedbl ] };\n"
"    key <TLDE> { [ grave, asciitilde ] };\n"
"    key <LFSH> { [ Shift_L ] };\n"
"    key <BKSL> { [ backslash, bar ] };\n"
"    key <AB01> { type=\"ALPHABETIC\", [ z, Z ] };\n"
"    key <AB02> { type=\"ALPHABETIC\", [ x, X ] };\n"
"    key <AB03> { type=\"ALPHABETIC\", [ c, C ] };\n"
"    key <AB04> { type=\"ALPHABETIC\", [ v, V ] };\n"
"    key <AB05> { type=\"ALPHABETIC\", [ b, B ] };\n"
"    key <AB06> { type=\"ALPHABETIC\", [ n, N ] };\n"
"    key <AB07> { type=\"ALPHABETIC\", [ m, M ] };\n"
"    key <AB08> { [ comma, less ] };\n"
"    key <AB09> { [ period, greater ] };\n"
"    key <AB10> { [ slash, question ] };\n"
"    key <RTSH> { [ Shift_R ] };\n"
"    key <LALT> { [ Alt_L ] };\n"
"    key <SPCE> { [ space ] };\n"
"    key <CAPS> { [ Caps_Lock ] };\n"
"    key <UP>   { [ Up ] };\n"
"    key <LEFT> { [ Left ] };\n"
"    key <RGHT> { [ Right ] };\n"
"    key <DOWN> { [ Down ] };\n"
"    key <DELE> { [ Delete ] };\n"
"    modifier_map Shift   { <LFSH>, <RTSH> };\n"
"    modifier_map Lock    { <CAPS> };\n"
"    modifier_map Control { <LCTL> };\n"
"    modifier_map Mod1    { <LALT> };\n"
"};\n"
"};\n";

/* Size including trailing NUL byte, required by zwp_virtual_keyboard_v1_keymap */
static inline size_t am62_osk_keymap_size_with_nul(void) {
    return sizeof(AM62_OSK_XKB_KEYMAP);
}

/* Convert printable ASCII character to Linux evdev keycode + XKB modifier bitmask. */
static inline bool am62_osk_ascii_to_evdev(char c, uint32_t *out_code, uint32_t *out_mods) {
    uint32_t code = 0;
    uint32_t mods = 0;

    if (c >= 'a' && c <= 'z') {
        static const uint32_t alpha[26] = {
            AM62_KEY_A, AM62_KEY_B, AM62_KEY_C, AM62_KEY_D, AM62_KEY_E,
            AM62_KEY_F, AM62_KEY_G, AM62_KEY_H, AM62_KEY_I, AM62_KEY_J,
            AM62_KEY_K, AM62_KEY_L, AM62_KEY_M, AM62_KEY_N, AM62_KEY_O,
            AM62_KEY_P, AM62_KEY_Q, AM62_KEY_R, AM62_KEY_S, AM62_KEY_T,
            AM62_KEY_U, AM62_KEY_V, AM62_KEY_W, AM62_KEY_X, AM62_KEY_Y,
            AM62_KEY_Z
        };
        code = alpha[c - 'a'];
    } else if (c >= 'A' && c <= 'Z') {
        static const uint32_t alpha[26] = {
            AM62_KEY_A, AM62_KEY_B, AM62_KEY_C, AM62_KEY_D, AM62_KEY_E,
            AM62_KEY_F, AM62_KEY_G, AM62_KEY_H, AM62_KEY_I, AM62_KEY_J,
            AM62_KEY_K, AM62_KEY_L, AM62_KEY_M, AM62_KEY_N, AM62_KEY_O,
            AM62_KEY_P, AM62_KEY_Q, AM62_KEY_R, AM62_KEY_S, AM62_KEY_T,
            AM62_KEY_U, AM62_KEY_V, AM62_KEY_W, AM62_KEY_X, AM62_KEY_Y,
            AM62_KEY_Z
        };
        code = alpha[c - 'A'];
        mods = AM62_MOD_SHIFT;
    } else {
        switch (c) {
            case '1': code = AM62_KEY_1; break;
            case '2': code = AM62_KEY_2; break;
            case '3': code = AM62_KEY_3; break;
            case '4': code = AM62_KEY_4; break;
            case '5': code = AM62_KEY_5; break;
            case '6': code = AM62_KEY_6; break;
            case '7': code = AM62_KEY_7; break;
            case '8': code = AM62_KEY_8; break;
            case '9': code = AM62_KEY_9; break;
            case '0': code = AM62_KEY_0; break;
            case '!': code = AM62_KEY_1; mods = AM62_MOD_SHIFT; break;
            case '@': code = AM62_KEY_2; mods = AM62_MOD_SHIFT; break;
            case '#': code = AM62_KEY_3; mods = AM62_MOD_SHIFT; break;
            case '$': code = AM62_KEY_4; mods = AM62_MOD_SHIFT; break;
            case '%': code = AM62_KEY_5; mods = AM62_MOD_SHIFT; break;
            case '^': code = AM62_KEY_6; mods = AM62_MOD_SHIFT; break;
            case '&': code = AM62_KEY_7; mods = AM62_MOD_SHIFT; break;
            case '*': code = AM62_KEY_8; mods = AM62_MOD_SHIFT; break;
            case '(': code = AM62_KEY_9; mods = AM62_MOD_SHIFT; break;
            case ')': code = AM62_KEY_0; mods = AM62_MOD_SHIFT; break;
            case '-': code = AM62_KEY_MINUS; break;
            case '_': code = AM62_KEY_MINUS; mods = AM62_MOD_SHIFT; break;
            case '=': code = AM62_KEY_EQUAL; break;
            case '+': code = AM62_KEY_EQUAL; mods = AM62_MOD_SHIFT; break;
            case '[': code = AM62_KEY_LEFTBRACE; break;
            case '{': code = AM62_KEY_LEFTBRACE; mods = AM62_MOD_SHIFT; break;
            case ']': code = AM62_KEY_RIGHTBRACE; break;
            case '}': code = AM62_KEY_RIGHTBRACE; mods = AM62_MOD_SHIFT; break;
            case ';': code = AM62_KEY_SEMICOLON; break;
            case ':': code = AM62_KEY_SEMICOLON; mods = AM62_MOD_SHIFT; break;
            case '\'': code = AM62_KEY_APOSTROPHE; break;
            case '"': code = AM62_KEY_APOSTROPHE; mods = AM62_MOD_SHIFT; break;
            case '`': code = AM62_KEY_GRAVE; break;
            case '~': code = AM62_KEY_GRAVE; mods = AM62_MOD_SHIFT; break;
            case '\\': code = AM62_KEY_BACKSLASH; break;
            case '|': code = AM62_KEY_BACKSLASH; mods = AM62_MOD_SHIFT; break;
            case ',': code = AM62_KEY_COMMA; break;
            case '<': code = AM62_KEY_COMMA; mods = AM62_MOD_SHIFT; break;
            case '.': code = AM62_KEY_DOT; break;
            case '>': code = AM62_KEY_DOT; mods = AM62_MOD_SHIFT; break;
            case '/': code = AM62_KEY_SLASH; break;
            case '?': code = AM62_KEY_SLASH; mods = AM62_MOD_SHIFT; break;
            case ' ': code = AM62_KEY_SPACE; break;
            case '\n': code = AM62_KEY_ENTER; break;
            case '\t': code = AM62_KEY_TAB; break;
            default: return false;
        }
    }

    if (out_code) *out_code = code;
    if (out_mods) *out_mods = mods;
    return true;
}

#endif /* AM62_OSK_KEYMAP_H */
