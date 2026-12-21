/* The game as a library built on the player's machine, as Neo Geo Launcher does: the launcher carries the
 * translator (translate.py and its modules) and the runtime headers, but no code derived from the game. On the
 * first start (or after an update of the translator) it assembles the ROM set into the cache folder, translates
 * the main and sound programs there, builds the library and opens it. Linux: python3 and the system's C compiler
 * (cc), libgame.so. Windows: the bundled Python (python/) and TinyCC (tcc/), game.dll. */
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nbbm {

struct GameApi {
    int (*open)(const uint8_t *code, unsigned size, const char *gfx_path, int four_players);
    int (*frame)(void);
    int (*render)(uint8_t *rgb24);
    uint8_t *(*inputs)(void);
    void (*pc)(unsigned *cs, unsigned *ip);
    int (*audio_load)(void);
    void (*audio)(int16_t *stereo, unsigned frames);
    void (*set_dips)(unsigned sw1, unsigned sw2);
    void (*set_scores)(const uint8_t *table);
    int (*scores)(uint8_t *table);
    void (*set_stage)(int index);
    unsigned (*peek)(unsigned address);
};

enum BuildState { BUILD_IDLE, BUILD_RUNNING, BUILD_DONE, BUILD_FAILED };

/* starts the build in a background thread when libgame.so is missing or out of date; BUILD_DONE at once
   if it is current. The working folder is the game's cache folder afterwards. */
void game_build_start(const std::string &rom_dir);
BuildState game_build_state();
std::string game_build_step();        /* what runs now ("TRANSLATING THE MAIN PROGRAM") or why it failed */
std::string game_build_log();         /* path of the log of the external commands */
bool game_open(GameApi &api, std::string &error);   /* after BUILD_DONE: dlopen and resolve */
std::vector<uint8_t> game_code();     /* the assembled main program (1 MiB) */

} // namespace nbbm
