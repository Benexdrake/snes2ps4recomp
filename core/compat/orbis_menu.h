/* Game-specific menu entries, generated from games/<game>/ps4.toml. */
#pragma once

enum {
    ORBIS_MENU_CHEAT = 1,   /* presses `key` for the game's cheat plugin */
    ORBIS_MENU_MOD,         /* mod feature on/off, from the next start */
    ORBIS_MENU_OPTION,      /* mod option with fixed values, from the next start */
};

typedef struct {
    int kind;
    const char *label;
    const char *package, *version, *feature;
    const char *option;             /* OPTION only */
    const char *values[4];          /* OPTION only: what state.toml gets */
    const char *names[4];           /* OPTION only: what the menu shows */
    int count;                      /* OPTION only */
    int key;                        /* CHEAT only: SDL scancode */
    int def;                        /* MOD: enabled by default */
} OrbisMenuItem;

extern const OrbisMenuItem orbis_menu_items[];
extern const int orbis_menu_item_count;
