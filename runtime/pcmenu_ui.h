/* What pcmenu.c uses of Dear ImGui, as C functions (pcmenu_ui.cpp). Every call is made under pcmenu.c's lock. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { int mx, my, click, wheel, up, down, left, right, ok, back; } UiInput;      /* the mouse in the panel's pixels, mx < 0: not over the window; the rest held or not, the wheel in notches */

void ui_begin(int w, int h, float s, const UiInput *in);      /* a frame on a panel of w x h; s: the scale of everything; in NULL: nothing to point at or press */
int ui_end(uint8_t *px, int w, int h);                        /* its top left w x h as opaque BGRA; 0: the same as the last one, px is not written */

/* an overlay: lines and boxes at a place */
float ui_text_w(const char *t, float px);
float ui_text(float x, float y, const char *t, float px, uint32_t rgb);      /* returns where it ends */
void ui_rect(float x, float y, float w, float h, uint32_t rgb);

/* the menu: one window over the whole panel */
int ui_popup(void);                                           /* a list is open: Back closes it, not the menu */
int ui_menu(const char *title);                               /* 0: its close button was pressed */
int ui_tabs(const char *const *names, int n, int page, int go, int off);      /* go: show page; off: a bit per tab that cannot be chosen; returns the one shown */
void ui_rows(float foot_lines);                               /* the rows scroll above this many lines */
void ui_row(int id, const char *label, int mark, int focus);  /* mark: not the running value yet; focus: the keys start here */
int ui_combo(const char *shown, const char *const *names, int n, int cur, int locked);      /* the value picked, else -1 */
int ui_button(const char *t, int k, int of, int lit);         /* button k of `of` in the row */
int ui_hot(void);                                             /* the last combo or button is pointed at or chosen */
void ui_foot(const char *state, const char *help);            /* ends the rows and the window */
#ifdef __cplusplus
}
#endif
