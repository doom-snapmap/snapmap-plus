/* Build 13954591 passes GetCommandLineA() to idCommonLocal. Keep the check
 * local to the loader thread: no allocation, Shell calls or engine access. */
#ifndef SH_GAME_MODE_H
#define SH_GAME_MODE_H

#include <stdlib.h>
#include <string.h>

/* The engine's startup argument buffer and token count include the executable. */
enum { SH_GAME_LINE_SIZE = 3072, SH_GAME_ARG_COUNT = 128 };

/* Remove the first pair of delimiters, retaining a suffix on the same word.
 * A backslash run before a quote has a special case in DOOM: the quote is
 * literal only for an odd run longer than one. No mode token contains a
 * backslash, so their count in the output is immaterial. */
static const char *sh_game_word(const char *p, const char *end, char *out)
{
    int quotes = 0, slashes = 0;
    while (p < end && (quotes == 1 || !strchr(" \t\r\n", *p))) {
        char ch = *p++;
        if (ch == '"' && quotes < 2 && !(slashes > 1 && (slashes & 1)))
            ++quotes;
        else
            *out++ = ch;
        slashes = ch == '\\' ? slashes + 1 : 0;
    }
    *out = '\0';
    return p;
}

static int sh_game_is_snapmap(const char *line)
{
    char word[SH_GAME_LINE_SIZE];
    const char *end;
    enum { COMMAND, NAME, SET_NAME, VALUE } state = COMMAND;
    int snapmap = 0;

    if (!line) return 0;
    end = line + strnlen(line, sizeof word - 1);
    for (int i = 0; i < SH_GAME_ARG_COUNT; ++i) {
        const char *name;
        while (line < end && strchr(" \t\r\n", *line)) ++line;
        if (line == end) break;
        line = sh_game_word(line, end, word);

        if (state == VALUE) {
            /* The integer cvar uses decimal atoi semantics. */
            snapmap = strtol(word, NULL, 10) == 1;
            state = COMMAND;
            continue;
        }
        name = word;
        if (state == COMMAND) {
            if (*name != '+') continue;
            ++name;
            if (!*name) {
                state = NAME;
                continue;
            }
        }
        /* A separate '+' is legal. The startup pass compares only the first
         * three letters of set commands, then looks up the whole cvar name. */
        if (state != SET_NAME && !_strnicmp(name, "set", 3)) {
            state = SET_NAME;
        } else {
            state = !_stricmp(name, "com_gameType") ? VALUE : COMMAND;
        }
    }
    /* A missing final value sets the cvar to the empty string (integer 0). */
    return state != VALUE && snapmap;
}

#endif
