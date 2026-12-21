/* Launcher settings: one "key=value" file in the XDG config folder ($XDG_CONFIG_HOME/nbbm-launcher/launcher.ini),
 * or launcher.ini next to the program when a file "portable" lies there. Layout and names follow Neo Geo Launcher
 * (MIT, see frontend/THIRD_PARTY.md), reduced to what this single game needs. */
#pragma once
#include <map>
#include <string>

namespace nbbm {

/* Game inputs a player can bind; BOTH presses attack and jump together (the special move). */
enum { IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT, IN_ATTACK, IN_JUMP, IN_BOTH, IN_START, IN_COIN, IN_COUNT };
enum { PLAYERS = 4 };
/* gamepad bindings: an SDL_GameControllerButton, or one of these for the analog triggers */
enum { PAD_NONE = -1, PAD_LT = 100, PAD_RT = 101 };

struct InputMap {
    int key[PLAYERS][IN_COUNT];   /* SDL_Scancode, 0 = none */
    int pad[PLAYERS][IN_COUNT];
};
void input_defaults(InputMap &m);
extern const char *const input_names[IN_COUNT];

/* Launcher functions with their own key and gamepad binding (CONTROLS > LAUNCHER KEYS). Esc and the Guide
   button always open the menu as well. A gamepad binding is a button (or PAD_LT/PAD_RT), with PAD_WITH_BACK
   when it is pressed while Back (Select, Share) is held. */
enum { HK_MENU, HK_SAVE, HK_LOAD, HK_SLOT_PREV, HK_SLOT_NEXT, HK_REWIND, HK_FAST_FORWARD, HK_FULLSCREEN,
       HK_SCREENSHOT, HK_COUNT };
enum { PAD_WITH_BACK = 0x100 };
struct HotkeyMap {
    int key[HK_COUNT];            /* SDL_Scancode, 0 = none */
    int pad[HK_COUNT];            /* PAD_NONE, a button, PAD_LT/PAD_RT, optionally | PAD_WITH_BACK */
};
void hotkey_defaults(HotkeyMap &m);
extern const char *const hotkey_names[HK_COUNT];

enum { SCALE_FIT, SCALE_INTEGER };
enum { ASPECT_4_3, ASPECT_SQUARE, ASPECT_STRETCH };
enum { RATE_ORIGINAL, RATE_60, RATE_AUTO };
enum { MAX_FULLSCREEN_INTEGER_SCALE = 12 };
typedef std::map<std::string, float> ShaderParams;

struct Settings {
    std::string rom_dir;                 /* folder with nbbatman.zip (or the files by CRC in any zip) */
    int window_scale = 3;                /* window size in multiples of 320x240 */
    bool fullscreen = false, exclusive_fullscreen = false;
    int scale_mode = SCALE_INTEGER, fullscreen_integer_scale = 0, aspect = ASPECT_4_3;
    bool smooth = false;
    int volume = 100;
    int frame_rate = RATE_AUTO;          /* original (VRR), 60 Hz with vsync, or chosen by the refresh rate */
    bool shader_on = false;
    std::string shader, shader_dir;      /* preset ("bundled:<path>" or absolute), own preset folder */
    ShaderParams shader_params;
    int text_size = 1;                   /* 0 small, 1 medium, 2 large */
    int players = 2;                     /* cabinet: 2 or 4 players (latched by the game at boot) */
    int run_ahead = 0;                   /* frames the game is run ahead of the picture (0-2) */
    bool rewind = false;                 /* keep the last minutes for rewinding (hold R or R3) */
    int state_slot = 1;                  /* save state slot for F5/F8 */
    /* cabinet DIP switches (analysis/rea-evidence.md; read by the game at boot) */
    int lives = 2;                       /* 1..4 */
    int difficulty = 1;                  /* 0 easy, 1 normal, 2 hard, 3 hardest */
    bool bonus_rounds = true;
    int coinage = 0;                     /* 0: 1 coin 1 credit, 1: 2 coins 1 credit, 2: 1 coin 2 credits, 3: free play */
    bool demo_sound = true;
    bool any_button_start = true;
    bool save_scores = true;             /* keep the high score table between sessions */
    /* online play */
    int net_port = 7000;                 /* UDP port of this side */
    std::string net_host;                /* the host last joined (address or name, with :port if not 7000) */
    int net_delay = 2;                   /* input delay in frames */
    bool net_code = false;               /* connect by codes (ICE) instead of the host's address */
    int net_players = 2;                 /* host: players in the session (3 and 4 need the 4-player cabinet) */
    std::string net_stun = "stun.cloudflare.com:3478";   /* by codes: asked for the public address */
    /* updates (AppImage and Windows package only) */
    bool auto_check_updates = false;     /* ask GitHub once at startup */
    bool auto_install_updates = false;   /* then install and restart while no game runs */
    InputMap input;
    HotkeyMap hotkeys;
    Settings() { input_defaults(input); hotkey_defaults(hotkeys); }
};

std::string config_dir();
std::string data_dir();                  /* screenshots */
/* the DIP switch bytes the board reads (active low) for these settings and the cabinet */
unsigned dip_sw1(const Settings &s);
unsigned dip_sw2(const Settings &s);
std::string cache_dir();                 /* the assembled ROM files */
std::string exe_dir();
bool file_exists(const std::string &p);
bool make_dirs(const std::string &p);
Settings load_settings();
bool save_settings(const Settings &s);

std::string bundled_shader_dir();        /* the presets that come with the launcher (tools/fetch_deps.sh) */
std::string preset_to_setting(const std::string &path);
std::string preset_from_setting(const std::string &value);

} // namespace nbbm
