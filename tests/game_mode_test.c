/* These are complete process command lines, including DOOM's executable. */
#include <stdio.h>
#include <string.h>
#include "game_mode.h"

int main(void)
{
    static const struct { const char *line; int active; } cases[] = {
        { NULL, 0 },
        { "", 0 },
        { "DOOMx64.exe", 0 },
        { "DOOMx64vk.exe +r_renderAPI -2 -steam", 0 },
        { "DOOMx64.exe +com_gameType -1", 0 },
        { "DOOMx64.exe +com_gameType 0", 0 },
        { "DOOMx64.exe +com_gameType 2", 0 },
        { "DOOMx64.exe +com_gameType 3", 0 },
        { "DOOMx64.exe +com_gameType 1", 1 },
        { "DOOMx64vk.exe +set com_gameType 1", 1 },
        { "\"D:\\Steam Games\\DOOM\\DOOMx64vk.exe\" +r_renderAPI -2 "
          "+sys_lang english +com_gameType 1 +liveTileArgs \"two words\"", 1 },
        { "DOOMx64.exe\t\"+SeT\"\t\"COM_gametype\" \"1\" -console", 1 },
        { "DOOMx64vk.exe \"+COM_GAMETYPE\" 1 -snapmap-plus-bench \"D:\\test me\"", 1 },
        { "DOOMx64.exe + com_gameType 1", 1 },
        { "DOOMx64.exe + SET com_gameType 1", 1 },
        { "DOOMx64.exe +seta com_gameType 1", 1 },
        { "DOOMx64.exe +com_gameType 1 +foo 7 +com_gameType 0", 0 },
        { "DOOMx64.exe +com_gameType 0 +set com_gameType 1", 1 },
        { "DOOMx64.exe +set com_gameType 1 +COM_GAMETYPE 2", 0 },
        { "DOOMx64.exe +com_gameType 1 +com_gameType", 0 },
        { "DOOMx64.exe +com_gameType 1 +set com_gameType \"\"", 0 },
        { "DOOMx64.exe +com_gameType nonsense", 0 },
        { "DOOMx64.exe +com_gameType 10", 0 },
        { "DOOMx64.exe +com_gameType 01", 1 },
        { "DOOMx64.exe +com_gameType 1.0", 1 },
        { "DOOMx64.exe +com_gameTypeExtra 1", 0 },
        { "DOOMx64.exe +set com_gameTypeExtra 1", 0 },
        { "DOOMx64.exe +com_gameType 1 +com_gameTypeExtra 2", 1 },
        { "DOOMx64.exe +com_gameType=1", 0 },
        { "DOOMx64.exe -com_gameType 1", 0 },
        { "DOOMx64.exe com_gameType 1", 0 },
        { "\"D:\\+com_gameType 1\\DOOMx64.exe\" -steam", 0 },
        { "DOOMx64.exe +echo \"+com_gameType 1\"", 0 },
        { "DOOMx64.exe \"+com_gameType\"Extra 1", 0 },
        { "DOOMx64.exe +echo \"a" "\\\\\\" "\" +com_gameType 1 b\"", 0 },
        { "DOOMx64.exe -dir \"D:\\test\\\" +com_gameType 1", 1 },
        { "DOOMx64.exe +com_gameType 1 +echo \"ignore +com_gameType 2\"", 1 },
        /* 1, 2 and 3 are shell selections. com_gameMode is not a startup cvar. */
        { "DOOMx64.exe +com_gameMode 1", 0 },
        { "DOOMx64.exe +com_gameMode 2", 0 },
        { "DOOMx64.exe +com_gameMode 3", 0 },
        { "DOOMx64.exe +set com_gameMode 3", 0 },
        { "DOOMx64.exe +com_gameModeExtra 3", 0 },
        { "DOOMx64.exe +com_gameMode 3 +com_gameMode 1", 0 },
        { "DOOMx64.exe +com_gameMode 1 +com_gameMode 3", 0 },
        { "DOOMx64.exe +com_gameType 1 +com_gameMode 2", 1 },
    };
    char boundary[512] = "DOOMx64.exe";
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        if (sh_game_is_snapmap(cases[i].line) != cases[i].active) {
            fprintf(stderr, "Unexpected startup decision for case %zu: %s\n",
                    i, cases[i].line ? cases[i].line : "(null)");
            return 1;
        }
    }
    for (int i = 0; i < 125; ++i) strcat_s(boundary, sizeof boundary, " x");
    strcat_s(boundary, sizeof boundary, " +com_gameType 1 +com_gameType 2");
    if (!sh_game_is_snapmap(boundary)) return 1;
    puts("OK  SnapMap startup, menu relaunch, quoted arguments and overrides");
    return 0;
}
