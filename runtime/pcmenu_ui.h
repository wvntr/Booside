/* things pcmenu.c uses of imgui as C funcs (pcmenu_ui.cpp), the calls are made under pcmenu.c's lock! */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { int mx, my, click, wheel, up, down, left, right, ok, back; } UiInput;      /* mouse... mx < 0 means its not over the window, wheel is in notches */

void ui_begin(int w, int h, float s, const UiInput *in);      /* new frame of w x h, s is the scale of everything, in can be NULL when its just to look at */
int ui_end(uint8_t *px, int w, int h);                        /* top left w x h as BGRA and opaque, 0is the same as last one and px is not written, GOOD LUCK */

/* overlay lines and boxes */
float ui_text_w(const char *t, float px);
float ui_text(float x, float y, const char *t, float px, uint32_t rgb);
void ui_rect(float x, float y, float w, float h, uint32_t rgb);

/* menu (single window) */
int ui_popup(void);                                           /* list open and "back" closes the list instead of menu */
int ui_menu(const char *title);                               /* 0: close button was pressed */
int ui_tabs(const char *const *names, int n, int page, int go, int off);      /* go: show page, off: a bit per tab that cannot be chosen (the one shown will be returned!) */
void ui_rows(float foot_lines);                               /* rows scroll above this many lines */
void ui_heading(const char *title);
void ui_row(int id, const char *label, int mark, int focus);  /* mark: not the running value, focus: keys */
int ui_combo(const char *shown, const char *const *names, int n, int cur, int locked);      /* picked value or -1 */
int ui_button(const char *t, int k, int of, int lit);         /* button k of "of" in the row */
int ui_hot(void);                                             /* the last combo or button is pointed at or chosen */
void ui_foot(const char *state, const char *help);            /* ends the rows and the window */
#ifdef __cplusplus
}
#endif
