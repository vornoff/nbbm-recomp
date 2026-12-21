/* Launcher settings (see settings.h). Plain "key=value" lines, written atomically. */
#include "settings.h"
#include "platform.h"

#include <SDL.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#define fsync _commit
#else
#include <unistd.h>
#endif

namespace nbbm {

const char *const input_names[IN_COUNT] = { "UP", "DOWN", "LEFT", "RIGHT", "ATTACK", "JUMP", "ATTACK+JUMP",
                                            "START", "COIN" };
static const char *const input_keys[IN_COUNT] = { "up", "down", "left", "right", "attack", "jump", "both",
                                                  "start", "coin" };

/* The keyboard layout of controls.h (the SDL viewer): arrows, Z attack, X jump, 1 start, 5 coin for player 1. */
void input_defaults(InputMap &m)
{
    static const int keys[2][IN_COUNT] = {
        { SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_Z, SDL_SCANCODE_X,
          SDL_SCANCODE_C, SDL_SCANCODE_1, SDL_SCANCODE_5 },
        { SDL_SCANCODE_I, SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_7, SDL_SCANCODE_8,
          SDL_SCANCODE_9, SDL_SCANCODE_2, SDL_SCANCODE_6 },
    };
    static const int pad[IN_COUNT] = {
        SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
        SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_A,
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_BACK };
    for (int p = 0; p < PLAYERS; p++)
        for (int i = 0; i < IN_COUNT; i++) { m.key[p][i] = p < 2 ? keys[p][i] : 0; m.pad[p][i] = pad[i]; }
}

const char *const hotkey_names[HK_COUNT] = { "MENU", "SAVE STATE", "LOAD STATE", "PREVIOUS SLOT", "NEXT SLOT",
                                              "REWIND (HOLD)", "FAST FORWARD (HOLD)", "FULLSCREEN", "SCREENSHOT" };
static const char *const hotkey_keys[HK_COUNT] = { "menu", "save", "load", "slot_prev", "slot_next", "rewind",
                                                   "fast_forward", "fullscreen", "screenshot" };

/* F1 menu, F5 save, F8 load, F6/F7 slot, hold R rewind, hold Tab fast forward, F11 fullscreen, F12 screenshot;
   on a gamepad Back+Start menu, Back+RB save, Back+LB load, Back+left/right slot, hold R3 rewind, hold L3 fast
   forward (no game input uses these buttons with Back held, or the sticks' buttons, by default) */
void hotkey_defaults(HotkeyMap &m)
{
    static const int keys[HK_COUNT] = { SDL_SCANCODE_F1, SDL_SCANCODE_F5, SDL_SCANCODE_F8, SDL_SCANCODE_F6,
                                         SDL_SCANCODE_F7, SDL_SCANCODE_R, SDL_SCANCODE_TAB, SDL_SCANCODE_F11,
                                         SDL_SCANCODE_F12 };
    static const int pad[HK_COUNT] = {
        PAD_WITH_BACK | SDL_CONTROLLER_BUTTON_START, PAD_WITH_BACK | SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
        PAD_WITH_BACK | SDL_CONTROLLER_BUTTON_LEFTSHOULDER, PAD_WITH_BACK | SDL_CONTROLLER_BUTTON_DPAD_LEFT,
        PAD_WITH_BACK | SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
        SDL_CONTROLLER_BUTTON_LEFTSTICK, PAD_NONE, PAD_NONE };
    for (int h = 0; h < HK_COUNT; h++) { m.key[h] = keys[h]; m.pad[h] = pad[h]; }
}

bool file_exists(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }

bool make_dirs(const std::string &p)
{
    for (size_t i = 1; i <= p.size(); i++)
        if (i == p.size() || p[i] == '/') plat_mkdir(p.substr(0, i).c_str());
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string exe_dir()
{
    static std::string dir;
    if (!dir.empty()) return dir;
    return dir = plat_exe_dir();
}

static std::string xdg(const char *var, const char *fallback)
{
    if (file_exists(exe_dir() + "/portable")) return exe_dir();
    const char *v = getenv(var);
    std::string base = v && *v ? v : std::string(getenv("HOME") ? getenv("HOME") : ".") + fallback;
    return base + "/nbbm-launcher";
}
std::string config_dir() { return xdg("XDG_CONFIG_HOME", "/.config"); }
std::string data_dir() { return xdg("XDG_DATA_HOME", "/.local/share"); }
std::string cache_dir() { return xdg("XDG_CACHE_HOME", "/.cache"); }

static const char BUNDLED[] = "bundled:";

std::string bundled_shader_dir()
{
    static std::string dir;
    static bool done = false;
    if (done) return dir;
    done = true;
    const char *env = getenv("NBBM_SHADER_ROOT");
    const std::string e = exe_dir();
    const std::string cands[] = { env ? env : "", e + "/shaders", e + "/../share/nbbm-launcher/shaders" };
    for (auto &c : cands) {
        if (c.empty() || !file_exists(c + "/LICENSES.md")) continue;
        char buf[4096];
        dir = plat_realpath(c.c_str(), buf, sizeof buf) ? buf : c;
        break;
    }
    return dir;
}
std::string preset_to_setting(const std::string &path)
{
    const std::string b = bundled_shader_dir();
    if (!b.empty() && path.size() > b.size() && path.compare(0, b.size(), b) == 0 && path[b.size()] == '/')
        return BUNDLED + path.substr(b.size() + 1);
    return path;
}
std::string preset_from_setting(const std::string &value)
{
    if (value.compare(0, sizeof BUNDLED - 1, BUNDLED) == 0) {
        const std::string b = bundled_shader_dir();
        return b.empty() ? std::string() : b + "/" + value.substr(sizeof BUNDLED - 1);
    }
    return value;
}

static int to_int(const std::string &v, int lo, int hi, int def)
{
    char *end = nullptr;
    long n = strtol(v.c_str(), &end, 10);
    return end && *end == 0 && !v.empty() ? (int)std::clamp<long>(n, lo, hi) : def;
}

Settings load_settings()
{
    Settings s;
    FILE *f = fopen((config_dir() + "/launcher.ini").c_str(), "r");
    if (!f) return s;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        std::string k = line, v = eq + 1;
        if (k == "rom_dir") s.rom_dir = v;
        else if (k == "window_scale") s.window_scale = to_int(v, 1, 8, s.window_scale);
        else if (k == "fullscreen") s.fullscreen = v == "1";
        else if (k == "exclusive_fullscreen") s.exclusive_fullscreen = v == "1";
        else if (k == "scale_mode") s.scale_mode = to_int(v, 0, 1, s.scale_mode);
        else if (k == "fullscreen_integer_scale")
            s.fullscreen_integer_scale = to_int(v, 0, MAX_FULLSCREEN_INTEGER_SCALE, 0);
        else if (k == "aspect") s.aspect = to_int(v, 0, 2, s.aspect);
        else if (k == "smooth") s.smooth = v == "1";
        else if (k == "volume") s.volume = to_int(v, 0, 100, s.volume);
        else if (k == "frame_rate") s.frame_rate = to_int(v, 0, 2, s.frame_rate);
        else if (k == "shader_on") s.shader_on = v == "1";
        else if (k == "shader") s.shader = v;
        else if (k == "shader_dir") s.shader_dir = v;
        else if (k.compare(0, 13, "shader_param.") == 0) s.shader_params[k.substr(13)] = (float)atof(v.c_str());
        else if (k == "text_size") s.text_size = to_int(v, 0, 2, s.text_size);
        else if (k == "players") s.players = v == "4" ? 4 : 2;
        else if (k == "run_ahead") s.run_ahead = to_int(v, 0, 2, 0);
        else if (k == "rewind") s.rewind = v == "1";
        else if (k == "state_slot") s.state_slot = to_int(v, 1, 10, 1);
        else if (k == "lives") s.lives = to_int(v, 1, 4, 2);
        else if (k == "difficulty") s.difficulty = to_int(v, 0, 3, 1);
        else if (k == "bonus_rounds") s.bonus_rounds = v == "1";
        else if (k == "coinage") s.coinage = to_int(v, 0, 3, 0);
        else if (k == "demo_sound") s.demo_sound = v == "1";
        else if (k == "any_button_start") s.any_button_start = v == "1";
        else if (k == "save_scores") s.save_scores = v == "1";
        else if (k == "net_port") s.net_port = to_int(v, 1024, 65535, 7000);
        else if (k == "net_host") s.net_host = v;
        else if (k == "net_delay") s.net_delay = to_int(v, 0, 8, 2);
        else if (k == "net_code") s.net_code = v == "1";
        else if (k == "net_players") s.net_players = to_int(v, 2, 4, 2);
        else if (k == "net_stun") s.net_stun = v;
        else if (k == "auto_check_updates") s.auto_check_updates = v == "1";
        else if (k == "auto_install_updates") s.auto_install_updates = v == "1";
        else if (k.compare(0, 8, "hot.key.") == 0 || k.compare(0, 8, "hot.pad.") == 0) {
            /* hot.key.save=62, hot.pad.save=265 */
            for (int h = 0; h < HK_COUNT; h++)
                if (k.substr(8) == hotkey_keys[h]) {
                    if (k[4] == 'k') s.hotkeys.key[h] = to_int(v, 0, SDL_NUM_SCANCODES - 1, 0);
                    else s.hotkeys.pad[h] = to_int(v, PAD_NONE, PAD_WITH_BACK | PAD_RT, PAD_NONE);
                }
        }
        else if (k.size() > 4 && (k.compare(0, 4, "key.") == 0 || k.compare(0, 4, "pad.") == 0)) {
            /* key.p1.attack=29 */
            int p = k.size() > 6 && k[4] == 'p' ? k[5] - '1' : -1;
            if (p < 0 || p >= PLAYERS || k[6] != '.') continue;
            for (int i = 0; i < IN_COUNT; i++)
                if (k.substr(7) == input_keys[i]) {
                    if (k[0] == 'k') s.input.key[p][i] = to_int(v, 0, SDL_NUM_SCANCODES - 1, 0);
                    else s.input.pad[p][i] = to_int(v, PAD_NONE, PAD_RT, PAD_NONE);
                }
        }
    }
    fclose(f);
    /* a key is either a game input or a launcher function (older files may bind R or Tab to a player) */
    for (int h = 0; h < HK_COUNT; h++)
        for (int p = 0; p < PLAYERS; p++)
            for (int i = 0; i < IN_COUNT; i++)
                if (s.hotkeys.key[h] && s.input.key[p][i] == s.hotkeys.key[h]) s.hotkeys.key[h] = 0;
    return s;
}

/* Raw switch bits from the ROM's decoding at 0000:0478 (lives table CS:0470, difficulty at 07ae, bonus gate at
   345e) and the pricing code at 0000:197e; checked for all 65536 words by analysis/verify-cabinet.c. Bits the
   launcher does not offer keep their defaults: SW1 80 service off, SW2 01 (flip), 04 common coin chute, 08 with
   04 selects the one-nibble pricing mode. */
unsigned dip_sw1(const Settings &s)
{
    static const unsigned lives[] = { 0, 3, 2, 1 };           /* raw for 1, 2, 3, 4 lives */
    static const unsigned difficulty[] = { 0x08, 0x0c, 0x04, 0x00 };
    return 0x80 | (s.demo_sound ? 0 : 0x40) | (s.any_button_start ? 0 : 0x20) | (s.bonus_rounds ? 0x10 : 0) |
           difficulty[s.difficulty & 3] | lives[(s.lives - 1) & 3];
}

unsigned dip_sw2(const Settings &s)
{
    static const unsigned coins[] = { 0xf, 0xe, 0x9, 0x0 };   /* 1C1C, 2C1C, 1C2C, free play */
    return coins[s.coinage & 3] << 4 | 0x0c | (s.players == 4 ? 0 : 0x02) | 0x01;
}

bool save_settings(const Settings &s)
{
    std::string dir = config_dir(), path = dir + "/launcher.ini", tmp = path + ".tmp";
    if (!make_dirs(dir)) return false;
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) return false;
    fprintf(f, "rom_dir=%s\nwindow_scale=%d\nfullscreen=%d\nexclusive_fullscreen=%d\nscale_mode=%d\n"
               "fullscreen_integer_scale=%d\naspect=%d\nsmooth=%d\nvolume=%d\nframe_rate=%d\nshader_on=%d\n"
               "shader=%s\nshader_dir=%s\ntext_size=%d\nplayers=%d\nrun_ahead=%d\nrewind=%d\nstate_slot=%d\n",
            s.rom_dir.c_str(), s.window_scale, s.fullscreen, s.exclusive_fullscreen, s.scale_mode,
            s.fullscreen_integer_scale, s.aspect, s.smooth, s.volume, s.frame_rate, s.shader_on, s.shader.c_str(),
            s.shader_dir.c_str(), s.text_size, s.players, s.run_ahead, s.rewind, s.state_slot);
    fprintf(f, "lives=%d\ndifficulty=%d\nbonus_rounds=%d\ncoinage=%d\ndemo_sound=%d\nany_button_start=%d\nsave_scores=%d\n",
            s.lives, s.difficulty, s.bonus_rounds, s.coinage, s.demo_sound, s.any_button_start, s.save_scores);
    fprintf(f, "net_port=%d\nnet_host=%s\nnet_delay=%d\nnet_code=%d\nnet_players=%d\nnet_stun=%s\n", s.net_port,
            s.net_host.c_str(), s.net_delay, s.net_code, s.net_players, s.net_stun.c_str());
    fprintf(f, "auto_check_updates=%d\nauto_install_updates=%d\n", s.auto_check_updates, s.auto_install_updates);
    for (auto &p : s.shader_params) fprintf(f, "shader_param.%s=%g\n", p.first.c_str(), p.second);
    for (int p = 0; p < PLAYERS; p++)
        for (int i = 0; i < IN_COUNT; i++)
            fprintf(f, "key.p%d.%s=%d\npad.p%d.%s=%d\n", p + 1, input_keys[i], s.input.key[p][i], p + 1, input_keys[i],
                    s.input.pad[p][i]);
    for (int h = 0; h < HK_COUNT; h++)
        fprintf(f, "hot.key.%s=%d\nhot.pad.%s=%d\n", hotkey_keys[h], s.hotkeys.key[h], hotkey_keys[h], s.hotkeys.pad[h]);
    bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    return ok && plat_rename(tmp.c_str(), path.c_str()) == 0;
}

} // namespace nbbm
