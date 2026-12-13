#pragma once
/* console.c: the console window of the game, for what a player can use. level: N notice, I information, W warning, E error */
void console_open(void);
#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
void console_log(char level, const char *where, const char *fmt, ...);
