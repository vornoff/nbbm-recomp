/* Launcher and game window: the start menu (ROM folder, display, controls, game settings), the game picture through
 * OpenGL with optional RetroArch slang shader presets via librashader, and the in-game menu.
 *
 * Design, menu layout, preset browser and picture path are taken from Neo Geo Launcher (MIT, see
 * frontend/THIRD_PARTY.md), reduced to the entries that apply to this one game:
 * - The start menu runs the game's attract mode muted behind it; PLAY hands the controls to the players.
 * - The menu (Esc or F1, Back+Start or Guide on a gamepad) pauses the game.
 * - librashader (MPL-2.0) is a shared library opened at run time; the bundled presets
 *   (Sonkun, guest, crt-royale, more CRT), found in shaders/ next to the program.
 * - Save states, rewind, run-ahead and RESTART GAME work on the library's machine state (savestate.h).
 * - The game itself is translated and compiled on the first start (gamelib.h). */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL.h>

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"
#include "miniz.h"

#include "core.h"
#include "fullscreen.h"
#include "gamelib.h"
#include "neoui.h"
#include "netplay.h"
#include "platform.h"
#include "romset.h"
#include "savestate.h"
#include "settings.h"

#define LIBRA_RUNTIME_OPENGL
#include "librashader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <functional>
#include <memory>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace nbbm;

/* The framebuffer functions of GL 3: Windows' opengl32.dll exports only GL 1.1, so they are loaded from the
   context on every system (gl_load, after SDL_GL_CreateContext). */
static PFNGLGENFRAMEBUFFERSPROC p_glGenFramebuffers;
static PFNGLBINDFRAMEBUFFERPROC p_glBindFramebuffer;
static PFNGLFRAMEBUFFERTEXTURE2DPROC p_glFramebufferTexture2D;
static PFNGLBLITFRAMEBUFFERPROC p_glBlitFramebuffer;
#define glGenFramebuffers p_glGenFramebuffers
#define glBindFramebuffer p_glBindFramebuffer
#define glFramebufferTexture2D p_glFramebufferTexture2D
#define glBlitFramebuffer p_glBlitFramebuffer
static bool gl_load()
{
    p_glGenFramebuffers = (PFNGLGENFRAMEBUFFERSPROC)SDL_GL_GetProcAddress("glGenFramebuffers");
    p_glBindFramebuffer = (PFNGLBINDFRAMEBUFFERPROC)SDL_GL_GetProcAddress("glBindFramebuffer");
    p_glFramebufferTexture2D = (PFNGLFRAMEBUFFERTEXTURE2DPROC)SDL_GL_GetProcAddress("glFramebufferTexture2D");
    p_glBlitFramebuffer = (PFNGLBLITFRAMEBUFFERPROC)SDL_GL_GetProcAddress("glBlitFramebuffer");
    return p_glGenFramebuffers && p_glBindFramebuffer && p_glFramebufferTexture2D && p_glBlitFramebuffer;
}
using neoui::Row;
using neoui::upper;
using neoui::trim;

namespace {

/* ---------- librashader (opened at run time) ------------------------------------ */
struct Libra {
    bool tried = false, ok = false;
    std::string error;
    PFN_libra_instance_abi_version abi_version = nullptr;
    PFN_libra_preset_create preset_create = nullptr;
    PFN_libra_preset_free preset_free = nullptr;
    PFN_libra_preset_get_runtime_params get_params = nullptr;
    PFN_libra_preset_free_runtime_params free_params = nullptr;
    PFN_libra_gl_filter_chain_create chain_create = nullptr;
    PFN_libra_gl_filter_chain_frame chain_frame = nullptr;
    PFN_libra_gl_filter_chain_set_param chain_set_param = nullptr;
    PFN_libra_gl_filter_chain_free chain_free = nullptr;
    PFN_libra_error_write error_write = nullptr;
    PFN_libra_error_free_string error_free_string = nullptr;
    PFN_libra_error_free error_free = nullptr;
} libra;

bool libra_open()
{
    if (libra.tried) return libra.ok;
    libra.tried = true;
    std::vector<std::string> cands;
    if (const char *e = getenv("NBBM_LIBRASHADER")) cands.push_back(e);
#ifdef _WIN32
    cands.push_back(exe_dir() + "/librashader.dll");
#else
    cands.push_back(exe_dir() + "/librashader.so");
    cands.push_back(exe_dir() + "/../lib/nbbm-launcher/librashader.so");
    cands.push_back("librashader.so");
#endif
    void *h = nullptr;
    for (auto &c : cands) if ((h = plat_dlopen(c.c_str()))) break;
    if (!h) { libra.error = "librashader not found"; return false; }
#define SYM(field, name) libra.field = reinterpret_cast<decltype(libra.field)>(plat_dlsym(h, name))
    SYM(abi_version, "libra_instance_abi_version");
    SYM(preset_create, "libra_preset_create");
    SYM(preset_free, "libra_preset_free");
    SYM(get_params, "libra_preset_get_runtime_params");
    SYM(free_params, "libra_preset_free_runtime_params");
    SYM(chain_create, "libra_gl_filter_chain_create");
    SYM(chain_frame, "libra_gl_filter_chain_frame");
    SYM(chain_set_param, "libra_gl_filter_chain_set_param");
    SYM(chain_free, "libra_gl_filter_chain_free");
    SYM(error_write, "libra_error_write");
    SYM(error_free_string, "libra_error_free_string");
    SYM(error_free, "libra_error_free");
#undef SYM
    if (!libra.preset_create || !libra.chain_create || !libra.chain_frame || !libra.chain_free || !libra.abi_version) {
        libra.error = "librashader.so lacks the OpenGL runtime";
        return false;
    }
    if (libra.abi_version() != LIBRASHADER_CURRENT_ABI) {
        libra.error = "librashader.so has an incompatible ABI version";
        return false;
    }
    libra.ok = true;
    return true;
}

std::string libra_message(libra_error_t err)
{
    if (!err) return "";
    std::string msg = "unknown error";
    char *s = nullptr;
    if (libra.error_write && libra.error_write(err, &s) == 0 && s) { msg = s; libra.error_free_string(&s); }
    if (libra.error_free) libra.error_free(&err);
    return msg;
}

const void *gl_loader(const char *name) { return SDL_GL_GetProcAddress(name); }

struct Param { std::string name, desc; float value, initial, minimum, maximum, step; };

/* ---------- state ----------------------------------------------------------------- */
SDL_Window *win = nullptr;
SDL_GLContext glctx = nullptr;
GLuint tex_src = 0, fbo_src = 0, tex_out = 0, fbo_out = 0;
int src_w = 0, src_h = 0, out_w = 0, out_h = 0;
bool window_multisampled = false;
size_t frame_count = 0;

Settings cfg;
libra_gl_filter_chain_t chain = nullptr;
std::string chain_preset, shader_error;
std::vector<Param> params;

enum Mode { HOME, GAME };
Mode mode = HOME;
bool menu_open = true;                 /* HOME: the start menu; GAME: the in-game menu */
bool dirty = false;                    /* settings changed while a menu was open */
bool quit = false;
std::vector<uint8_t> boot_state;        /* the machine right after power-on: RESTART GAME puts it back */
std::vector<uint8_t> ready_state;       /* the first frame after the game initialized (score table set up) */
unsigned ready_sw1 = 0, ready_sw2 = 0;  /* the switches it booted with */
int coin_frames = 0;                    /* frames left of an automatic coin for player 1 */
int ready_wait = -1;                    /* frames from the score setup to the ready snapshot */
int state_action = 0;                   /* 3 save, 4 load into/from cfg.state_slot, done between frames */
std::vector<std::string> slot_desc;     /* "2026-12-18 11:42" or "EMPTY", refreshed when the pages open */
int latest_slot = 0;                    /* for CONTINUE */
bool rewinding = false, fast_forward = false;
std::string status_line;                /* bottom left while playing: rewind, fast forward */
bool core_ready = false, core_stopped = false;
int running_players = 2;               /* the cabinet the running game booted with */
unsigned running_sw1 = 0x9f, running_sw2 = 0xff;   /* the DIP switches it booted with */

GameApi game{};

/* ---------- high scores: data_dir/hiscore.dat, the game's 80-byte table behind a small header ---------- */
bool scores_tainted = false;           /* a state load, rewind or practice start since power-on: keep the file */
std::vector<uint8_t> scores_saved;      /* what the file holds */
const char SCORE_MAGIC[8] = { 'N', 'B', 'H', 'S', 1, 0, 80, 0 };

std::string scores_path() { return data_dir() + "/hiscore.dat"; }

std::vector<uint8_t> load_scores()
{
    std::vector<uint8_t> t;
    FILE *f = fopen(scores_path().c_str(), "rb");
    if (!f) return t;
    char head[8];
    uint8_t body[81];
    if (fread(head, 1, 8, f) == 8 && !memcmp(head, SCORE_MAGIC, 8) && fread(body, 1, 81, f) == 80) t.assign(body, body + 80);
    fclose(f);
    return t;
}

/* writes the live table when it changed, is not the ROM's default and the session is plain play */
void keep_scores()
{
    if (!core_ready || !cfg.save_scores || scores_tainted) return;
    uint8_t t[80];
    if (game.scores(t) != 1) return;
    if (scores_saved.size() == 80 && !memcmp(scores_saved.data(), t, 80)) return;
    make_dirs(data_dir());
    std::string path = scores_path(), tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = fwrite(SCORE_MAGIC, 1, 8, f) == 8 && fwrite(t, 1, 80, f) == 80;
    ok = fclose(f) == 0 && ok;
    if (ok && plat_rename(tmp.c_str(), path.c_str()) == 0) scores_saved.assign(t, t + 80);
}
std::string rom_error;
bool play_when_ready = false;
std::string toast;
Uint32 toast_until = 0;
neoui::Menu menu;
std::vector<SDL_GameController *> pads;   /* in connection order: player n uses the n-th gamepad */
uint8_t picture[CORE_W * CORE_H * 3];
uint32_t picture_bgra[CORE_W * CORE_H];
SDL_AudioDeviceID audio = 0;

void say(const std::string &s) { toast = s; toast_until = SDL_GetTicks() + 4000; }
void save_all() { if (!save_settings(cfg)) say("COULD NOT SAVE SETTINGS"); dirty = false; }

bool is_fullscreen() { return (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0; }
void set_fullscreen(bool enabled)
{
    if (const char *message = set_window_fullscreen(win, enabled, cfg.exclusive_fullscreen)) say(message);
}

/* ---------- shader presets ---------------------------------------------------------- */
void free_chain()
{
    if (chain) libra.chain_free(&chain);
    chain = nullptr;
    chain_preset.clear();
    params.clear();
}

bool load_preset(const std::string &stored, const ShaderParams &overrides)
{
    free_chain();
    shader_error.clear();
    const std::string path = preset_from_setting(stored);
    if (path.empty()) { if (!stored.empty()) shader_error = "bundled shaders not found"; return false; }
    if (!libra_open()) { shader_error = libra.error; return false; }
    libra_shader_preset_t preset = nullptr;
    libra_error_t err = libra.preset_create(path.c_str(), &preset);
    if (err) { shader_error = libra_message(err); return false; }
    std::vector<Param> ps;
    if (libra.get_params) {
        libra_preset_param_list_t list{};
        if (!libra.get_params(&preset, &list)) {
            for (uint64_t i = 0; i < list.length; i++) {
                const libra_preset_param_t &p = list.parameters[i];
                ps.push_back({ p.name ? p.name : "", p.description ? p.description : "", p.initial, p.initial,
                               p.minimum, p.maximum, p.step });
            }
            libra.free_params(list);
        }
    }
    filter_chain_gl_opt_t opt{};
    opt.version = LIBRASHADER_CURRENT_VERSION;
    opt.glsl_version = 330;
    opt.use_dsa = false;
    opt.disable_cache = true;                     /* the shader cache needs OpenGL 4.5 DSA */
    err = libra.chain_create(&preset, gl_loader, &opt, &chain);
    if (preset && libra.preset_free) libra.preset_free(&preset);
    if (err) { chain = nullptr; shader_error = libra_message(err); return false; }
    chain_preset = path;
    params = ps;
    for (auto &p : params) {
        auto it = overrides.find(p.name);
        if (it != overrides.end()) {
            p.value = it->second;
            if (libra.chain_set_param) libra.chain_set_param(&chain, p.name.c_str(), p.value);
        }
    }
    return true;
}

void apply_shader_settings()
{
    if (cfg.shader_on && !cfg.shader.empty()) load_preset(cfg.shader, cfg.shader_params);
    else free_chain();
    if (!shader_error.empty()) say("Shader: " + shader_error);
}

/* the shader state goes into the settings when they are saved */
void store_shader()
{
    cfg.shader_on = chain != nullptr;
    if (!chain) return;
    cfg.shader = preset_to_setting(chain_preset);
    cfg.shader_params.clear();
    for (auto &p : params) if (std::fabs(p.value - p.initial) > 1e-6f) cfg.shader_params[p.name] = p.value;
}

/* ---------- picture ------------------------------------------------------------------ */
void ensure_tex(GLuint &tex, GLuint &fbo, int &cw, int &ch, int w, int h, bool linear)
{
    if (!tex) { glGenTextures(1, &tex); glGenFramebuffers(1, &fbo); cw = ch = 0; }
    glBindTexture(GL_TEXTURE_2D, tex);
    if (cw != w || ch != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        /* one level only: librashader's samplers use mipmap filters, which see an incomplete texture
           (black) unless the texture says it has no further levels */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        cw = w; ch = h;
    }
    GLint f = linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
}

/* target rectangle in the window (pixels, origin top left) */
void target_rect(int dw, int dh, int w, int h, int &x, int &y, int &rw, int &rh)
{
    double ar = cfg.aspect == ASPECT_4_3 ? 4.0 / 3.0 : (double)w / h;
    if (cfg.aspect == ASPECT_STRETCH) { x = 0; y = 0; rw = dw; rh = dh; return; }
    if (cfg.scale_mode == SCALE_INTEGER && dh >= h && dw >= std::lround(h * ar)) {
        int k = dh / h;
        if (cfg.fullscreen_integer_scale && is_fullscreen()) k = std::min(k, cfg.fullscreen_integer_scale);
        while (k > 1 && (int)std::lround(k * h * ar) > dw) k--;
        rh = k * h;
        rw = (int)std::lround(rh * ar);
    } else {
        rh = dh; rw = (int)std::lround(dh * ar);
        if (rw > dw) { rw = dw; rh = (int)std::lround(dw / ar); }
    }
    x = (dw - rw) / 2; y = (dh - rh) / 2;
}

void draw_picture(bool have_picture, double fps)
{
    int dw, dh;
    SDL_GL_GetDrawableSize(win, &dw, &dh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!have_picture) return;
    const int w = CORE_W, h = CORE_H;
    for (int i = 0; i < w * h; i++)
        picture_bgra[i] = 0xff000000u | (uint32_t)picture[3 * i] << 16 | (uint32_t)picture[3 * i + 1] << 8 |
                          picture[3 * i + 2];
    ensure_tex(tex_src, fbo_src, src_w, src_h, w, h, cfg.smooth && !chain);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, picture_bgra);
    int x, y, rw, rh;
    target_rect(dw, dh, w, h, x, y, rw, rh);
    if (rw <= 0 || rh <= 0) return;
    int gy = dh - y - rh;                         /* GL window coordinates: origin bottom left */
    if (chain) {
        ensure_tex(tex_out, fbo_out, out_w, out_h, rw, rh, false);
        libra_image_gl_t in{ tex_src, GL_RGBA8, (uint32_t)w, (uint32_t)h };
        libra_image_gl_t out{ tex_out, GL_RGBA8, (uint32_t)rw, (uint32_t)rh };
        libra_viewport_t vp{ 0, 0, (uint32_t)rw, (uint32_t)rh };
        frame_gl_opt_t opt{};
        opt.version = LIBRASHADER_CURRENT_VERSION;
        opt.frame_direction = 1;
        opt.total_subframes = 1;
        opt.current_subframe = 1;
        opt.frames_per_second = (float)fps;
        opt.frametime_delta = (uint32_t)std::lround(1000.0 / fps);
        opt.brightness_nits = 200;               /* SDR reference white; 0 would render black */
        libra_error_t err = libra.chain_frame(&chain, frame_count, in, out, &vp, nullptr, &opt);
        if (err) {
            shader_error = libra_message(err);
            say("Shader: " + shader_error);
            free_chain();
        } else {
            /* librashader keeps the input's row order (row 0 = top line): flip like the unshaded path */
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_out);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, rw, rh, x, gy + rh, x + rw, gy, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return;
        }
    }
    GLenum filter = cfg.smooth ? GL_LINEAR : GL_NEAREST;
    GLuint read_fbo = fbo_src;
    int sw = w, sh = h;
    if (window_multisampled && (w != rw || h != rh)) {
        /* a blit involving the multisampled window framebuffer cannot scale: scale in a single-sample one first */
        ensure_tex(tex_out, fbo_out, out_w, out_h, rw, rh, false);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_src);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_out);
        glBlitFramebuffer(0, 0, w, h, 0, 0, rw, rh, GL_COLOR_BUFFER_BIT, filter);
        read_fbo = fbo_out;
        sw = rw; sh = rh;
        filter = GL_NEAREST;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, sw, sh, x, gy + rh, x + rw, gy, GL_COLOR_BUFFER_BIT, filter);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* ---------- preset browser (as in Neo Geo Launcher) --------------------------------- */
std::string short_name(const std::string &p)
{
    size_t s = p.rfind('/');
    std::string n = s == std::string::npos ? p : p.substr(s + 1);
    if (n.size() > 7 && n.compare(n.size() - 7, 7, ".slangp") == 0) n.resize(n.size() - 7);
    return n;
}
std::string fmt_num(float v, float step)
{
    char b[32];
    if (step >= 1.0f && std::fabs(v - std::round(v)) < 1e-4f) snprintf(b, sizeof b, "%d", (int)std::lround(v));
    else if (step >= 0.1f) snprintf(b, sizeof b, "%.1f", v);
    else if (step >= 0.01f) snprintf(b, sizeof b, "%.2f", v);
    else snprintf(b, sizeof b, "%.3f", v);
    return b;
}

Param *find_param(const std::string &name)
{
    for (auto &p : params) if (p.name == name) return &p;
    return nullptr;
}
void set_param(Param &p, float v)
{
    if (p.step > 0) v = p.minimum + std::round((v - p.minimum) / p.step) * p.step;
    p.value = std::clamp(v, std::min(p.minimum, p.maximum), std::max(p.minimum, p.maximum));
    if (libra.chain_set_param) libra.chain_set_param(&chain, p.name.c_str(), p.value);
    dirty = true;
}
Row param_row(Param &p, const std::string &label)
{
    Param *pp = &p;
    return neoui::number(label, [pp]() { return fmt_num(pp->value, pp->step); },
                         [pp](int d) { set_param(*pp, pp->value + d * (pp->step > 0 ? pp->step : 0.01f)); }, p.name);
}
std::string param_label(const Param &p) { return upper(trim(p.desc.empty() ? p.name : p.desc)); }

/* "Subpixel layout" of the display panel: the shaders name it differently; values are the shader's own */
struct LayoutParam { const char *name; std::vector<std::string> values; };
const LayoutParam layout_params[] = {
    { "mask_layout", { "RGB", "BGR" } },
    { "MONITOR_SUBPIXELS", { "RGB", "BGR" } },
    { "CN_MONITOR_SUBPIXELS", { "RGB", "BGR" } },
    { "SubpixelPattern", { "RGB", "BGR" } },
    { "BGR", { "BGR", "RGB" } },
    { "PIX_AA_SUBPX_ORIENTATION", { "RGB", "RGB VERTICAL", "BGR", "BGR VERTICAL" } },
    { "AUTH_GBC_SUBPX_ORIENTATION", { "RGB", "RGB VERTICAL", "BGR", "BGR VERTICAL" } },
};

/* The collections: the bundled Sonkun, guest, crt-royale and more CRT presets, plus an own folder if set. */
struct Collection { std::string name, dir, desc; bool files_only; std::string only; };
bool name_in(const std::string &only, const std::string &file)
{
    if (only.empty()) return true;
    bool neg = only[0] == '-';
    std::string pre = neg ? only.substr(1) : only;
    bool has = strncasecmp(file.c_str(), pre.c_str(), pre.size()) == 0;
    return neg ? !has : has;
}
bool in_collection(const Collection &c, const std::string &path)
{
    if (path.compare(0, c.dir.size() + 1, c.dir + "/") != 0) return false;
    std::string rel = path.substr(c.dir.size() + 1);
    if (c.files_only && rel.find('/') != std::string::npos) return false;
    return name_in(c.only, rel);
}

std::vector<Collection> collections()
{
    std::vector<Collection> v;
    const std::string b = bundled_shader_dir();
    if (!b.empty()) {
        v.push_back({ "SONKUN", b + "/sonkun", "Sonkun's crt-guest-advanced-hd presets: mask, screen, resolution", false, "" });
        v.push_back({ "GUEST", b + "/crt", "guest(r)'s own crt-guest-advanced presets", true, "crt-guest" });
        v.push_back({ "CRT-ROYALE", b + "/presets", "TroggleMonkey's crt-royale: full presets, fake-bloom and crt-royale-fast (with 4k)", false, "" });
        v.push_back({ "MORE CRT", b + "/crt", "EasyMode's crt-aperture", true, "-crt-guest" });
    }
    struct stat st;
    if (!cfg.shader_dir.empty() && stat(cfg.shader_dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        v.push_back({ "MY PRESETS", cfg.shader_dir, cfg.shader_dir, false, "" });
    return v;
}

bool has_presets(const std::string &dir, int depth = 0)
{
    DIR *d = opendir(dir.c_str());
    if (!d) return false;
    bool found = false;
    while (!found) {
        dirent *e = readdir(d);
        if (!e) break;
        if (e->d_name[0] == '.') continue;
        std::string n = e->d_name, p = dir + "/" + n;
        struct stat st;
        if (stat(p.c_str(), &st)) continue;
        if (S_ISDIR(st.st_mode)) found = depth < 4 && has_presets(p, depth + 1);
        else found = n.size() > 7 && strcasecmp(n.c_str() + n.size() - 7, ".slangp") == 0;
    }
    closedir(d);
    return found;
}

/* folders and .slangp files of a directory; flat-screen folders before curved ones. Folders without presets
   and "refs" (fragments other presets include) are left out. */
void list_dir(const std::string &dir, bool files_only, std::vector<std::string> &dirs, std::vector<std::string> &files,
              const std::string &only = "")
{
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string n = e->d_name, low = n;
        for (auto &c : low) c = (char)tolower((unsigned char)c);
        struct stat st;
        if (stat((dir + "/" + n).c_str(), &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (!files_only && low != "refs" && has_presets(dir + "/" + n)) dirs.push_back(n); }
        else if (low.size() > 7 && low.compare(low.size() - 7, 7, ".slangp") == 0 && name_in(only, n)) files.push_back(n);
    }
    closedir(d);
    auto key = [](const std::string &a) { return plat_strcasestr(a.c_str(), "flat") ? "0" + a : "1" + a; };
    std::sort(dirs.begin(), dirs.end(), [&](const std::string &a, const std::string &b) {
        return strcasecmp(key(a).c_str(), key(b).c_str()) < 0; });
    std::sort(files.begin(), files.end(), [](const std::string &a, const std::string &b) {
        return strcasecmp(a.c_str(), b.c_str()) < 0; });
}

std::string pretty(std::string s)
{
    for (auto &c : s) if (c == '-' || c == '_') c = ' ';
    return upper(s);
}

/* menu labels for the presets of one folder: a leading number is kept, a long shared prefix is dropped */
std::vector<std::string> preset_labels(const std::vector<std::string> &files)
{
    std::vector<std::string> num, rest;
    for (auto &f : files) {
        std::string n = short_name(f);
        size_t i = 0;
        while (i < n.size() && isdigit((unsigned char)n[i])) i++;
        bool numbered = i > 0 && i < n.size() && (n[i] == '-' || n[i] == '_');
        num.push_back(numbered ? n.substr(0, i) : "");
        rest.push_back(numbered ? n.substr(i + 1) : n);
    }
    size_t common = 0;
    if (rest.size() > 1) {
        common = rest[0].size();
        for (auto &r : rest) {
            size_t j = 0;
            while (j < common && j < r.size() && tolower((unsigned char)r[j]) == tolower((unsigned char)rest[0][j])) j++;
            common = j;
        }
        size_t dash = rest[0].find_last_of("-_", common ? common - 1 : 0);
        common = dash == std::string::npos ? 0 : dash + 1;
        if (common < 12) common = 0;
        for (auto &r : rest) if (r.size() <= common) common = 0;
    }
    std::vector<std::string> out;
    for (size_t i = 0; i < files.size(); i++)
        out.push_back((num[i].empty() ? "" : num[i] + " ") + pretty(rest[i].substr(common)));
    return out;
}

std::string preset_label(const std::string &path)
{
    static std::string last_path, last_label;   /* rows are rebuilt every frame: list the folder once */
    if (path == last_path) return last_label;
    last_path = path;
    last_label = upper(short_name(path));
    size_t s = path.rfind('/');
    if (s == std::string::npos) return last_label;
    std::vector<std::string> dirs, files;
    list_dir(path.substr(0, s), true, dirs, files);
    auto labels = preset_labels(files);
    for (size_t i = 0; i < files.size(); i++)
        if (files[i] == path.substr(s + 1)) last_label = labels[i];
    return last_label;
}
std::string preset_where(const std::string &path)
{
    for (auto &c : collections()) {
        if (!in_collection(c, path)) continue;
        std::string t = c.name, rel = path.substr(c.dir.size() + 1);
        for (size_t s; (s = rel.find('/')) != std::string::npos; rel = rel.substr(s + 1)) t += " / " + pretty(rel.substr(0, s));
        return t;
    }
    return path;
}

size_t display_depth = 0;   /* the DISPLAY page's depth: choosing a preset returns there */

void open_browser(const std::string &dir, const std::string &title, bool files_only, const std::string &only = "")
{
    auto dirs = std::make_shared<std::vector<std::string>>(), files = std::make_shared<std::vector<std::string>>();
    list_dir(dir, files_only, *dirs, *files, only);
    auto labels = std::make_shared<std::vector<std::string>>(preset_labels(*files));
    menu.push(title, [dir, title, dirs, files, labels]() {
        std::vector<Row> rows;
        rows.push_back(neoui::action("..", []() { menu.pop(); }, "one level up"));
        if (dirs->empty() && files->empty()) rows.push_back(neoui::header("NO PRESETS HERE"));
        for (auto &d : *dirs) {
            std::string sub = dir + "/" + d, t = title + " / " + pretty(d);
            bool here = chain && chain_preset.compare(0, sub.size() + 1, sub + "/") == 0;
            rows.push_back(neoui::page_row(pretty(d), [sub, t]() { open_browser(sub, t, false); }, "", true,
                                           [here]() { return std::string(here ? "*" : ""); }));
        }
        for (size_t i = 0; i < files->size(); i++) {
            std::string full = dir + "/" + (*files)[i];
            Row r = neoui::action((*labels)[i], [full]() {
                if (load_preset(full, {})) {
                    menu.say("SHADER: " + upper(short_name(full)));
                    dirty = true;
                    while (menu.pages.size() > display_depth) menu.pages.pop_back();   /* back to DISPLAY */
                } else menu.say("SHADER ERROR: " + shader_error, 8000);
            }, short_name(full));
            if (full == chain_preset) r.label = "* " + r.label;
            rows.push_back(r);
        }
        return rows;
    });
    int sel = 1;
    for (size_t i = 0; i < dirs->size(); i++)
        if (chain && chain_preset.compare(0, dir.size() + (*dirs)[i].size() + 2, dir + "/" + (*dirs)[i] + "/") == 0) sel = 1 + (int)i;
    for (size_t i = 0; i < files->size(); i++)
        if (chain && chain_preset == dir + "/" + (*files)[i]) sel = 1 + (int)(dirs->size() + i);
    if (!dirs->empty() || !files->empty()) menu.pages.back().sel = sel;
}

/* test: compile every bundled preset (or every Nth of the folder walks) */
void shader_check_dir(const std::string &dir, int every, int &ok, int &bad)
{
    std::vector<std::string> dirs, files;
    list_dir(dir, false, dirs, files);
    for (auto &d : dirs) shader_check_dir(dir + "/" + d, every, ok, bad);
    for (size_t i = 0; i < files.size(); i += (size_t)every) {
        std::string p = dir + "/" + files[i];
        if (load_preset(p, {}) && params.size() > 0) ok++;
        else { bad++; fprintf(stderr, "FAIL %s: %s\n", p.c_str(), shader_error.c_str()); }
    }
}
void shader_check(int every)
{
    int ok = 0, bad = 0;
    for (auto &c : collections()) {
        if (c.files_only) {
            std::vector<std::string> dirs, files;
            list_dir(c.dir, true, dirs, files, c.only);
            for (auto &f : files) { if (load_preset(c.dir + "/" + f, {})) ok++; else { bad++; fprintf(stderr, "FAIL %s: %s\n", f.c_str(), shader_error.c_str()); } }
        } else shader_check_dir(c.dir, every, ok, bad);
    }
    fprintf(stderr, "shader check: %d ok, %d failed\n", ok, bad);
    free_chain();
}

void open_presets(bool walk_to_current)
{
    auto cols = std::make_shared<std::vector<Collection>>(collections());
    menu.push("PRESETS", [cols]() {
        std::vector<Row> rows;
        if (cols->empty()) rows.push_back(neoui::header("BUNDLED SHADERS NOT FOUND"));
        for (auto &c : *cols) {
            bool here = chain && in_collection(c, chain_preset);
            Collection cc = c;
            rows.push_back(neoui::page_row(c.name, [cc]() { open_browser(cc.dir, cc.name, cc.files_only, cc.only); }, c.desc, true,
                                           [here]() { return std::string(here ? "*" : ""); }));
        }
        return rows;
    });
    if (!walk_to_current || !chain) return;
    for (auto &c : *cols) {
        if (!in_collection(c, chain_preset)) continue;
        std::string t = c.name;
        open_browser(c.dir, t, c.files_only, c.only);
        std::string rel = chain_preset.substr(c.dir.size() + 1), dir = c.dir;
        for (size_t s; !c.files_only && (s = rel.find('/')) != std::string::npos; rel = rel.substr(s + 1)) {
            dir += "/" + rel.substr(0, s);
            t += " / " + pretty(rel.substr(0, s));
            open_browser(dir, t, false);
        }
        break;
    }
}

void params_page()
{
    menu.push("SHADER PARAMETERS", []() {
        std::vector<Row> rows;
        if (params.empty()) rows.push_back(neoui::header("THIS PRESET HAS NO PARAMETERS"));
        for (auto &p : params) {
            std::string l = param_label(p);
            if (!l.empty() && l[0] == '[' && p.minimum == 0.0f && p.maximum <= 1.0f && p.step >= 1.0f) {
                size_t e = l.find(']');
                rows.push_back(neoui::header(e != std::string::npos ? l.substr(0, e + 1) : l));
                continue;
            }
            rows.push_back(param_row(p, l));
        }
        rows.push_back(neoui::action("RESET ALL PARAMETERS", []() { for (auto &p : params) set_param(p, p.initial); },
                                     "back to the preset's own values"));
        return rows;
    });
}

std::string current_preset() { return chain ? chain_preset : preset_from_setting(cfg.shader); }

/* Left/Right on PRESET: previous/next preset in the same folder; loaded when no further step came for 400 ms */
std::string pending_preset;
Uint32 pending_at = 0;

void load_pending_preset()
{
    if (pending_preset.empty() || SDL_GetTicks() < pending_at) return;
    std::string p = pending_preset;
    pending_preset.clear();
    if (p == chain_preset && chain) return;
    if (load_preset(p, {})) { dirty = true; menu.say("SHADER: " + preset_label(p)); }
    else menu.say("SHADER ERROR: " + shader_error, 8000);
}

void step_preset(int d)
{
    std::string cur = !pending_preset.empty() ? pending_preset : current_preset();
    size_t sl = cur.rfind('/');
    if (cur.empty() || sl == std::string::npos) { menu.say("CHOOSE A PRESET WITH A FIRST"); return; }
    std::string dir = cur.substr(0, sl);
    std::vector<std::string> dirs, files;
    list_dir(dir, true, dirs, files);
    if (files.empty()) return;
    int n = (int)files.size(), i = 0;
    for (int k = 0; k < n; k++) if (files[(size_t)k] == cur.substr(sl + 1)) i = k;
    pending_preset = dir + "/" + files[(size_t)((i + d + n) % n)];
    pending_at = SDL_GetTicks() + 400;
}

void shader_settings_page()
{
    menu.push("SHADER SETTINGS", []() {
        std::vector<Row> rows;
        if (!chain) { rows.push_back(neoui::header("NO SHADER ACTIVE")); return rows; }
        rows.push_back(neoui::header("PANEL & MASK"));
        bool any = false;
        for (auto &lp : layout_params) {
            Param *p = find_param(lp.name);
            if (!p) continue;
            auto names = std::make_shared<std::vector<std::string>>(lp.values);
            Row r = neoui::number("SUBPIXEL LAYOUT", [p, names]() {
                int i = (int)std::lround(p->value - p->minimum);
                return i >= 0 && i < (int)names->size() ? (*names)[(size_t)i] : fmt_num(p->value, 1);
            }, [p](int d) {
                float v = p->value + d * (p->step > 0 ? p->step : 1.0f);
                if (v > p->maximum) v = p->minimum;
                if (v < p->minimum) v = p->maximum;
                set_param(*p, v);
            }, "match your LCD/OLED panel's subpixel order (" + p->name + ")");
            r.kind = neoui::ROW_CHOICE;
            rows.push_back(r);
            any = true;
            break;
        }
        const char *mask_params[][2] = { { "shadowMask", "MASK TYPE" }, { "maskstr", "MASK STRENGTH" },
                                         { "masksize", "MASK SIZE" }, { "mask_gamma", "MASK GAMMA" },
                                         { "slotmask", "SLOT MASK BRIGHT" }, { "slotmask1", "SLOT MASK DARK" } };
        for (auto &mp : mask_params)
            if (Param *p = find_param(mp[0])) { rows.push_back(param_row(*p, mp[1])); any = true; }
        if (!any) rows.push_back(neoui::header("NO PANEL OPTIONS IN THIS PRESET"));
        rows.push_back(neoui::page_row("ALL PARAMETERS", []() { params_page(); },
                                       std::to_string(params.size()) + " parameters of this preset", !params.empty()));
        rows.push_back(neoui::action("RESET PARAMETERS", []() { for (auto &p : params) set_param(p, p.initial); }));
        return rows;
    }, nullptr, "", []() { return chain ? preset_label(chain_preset) : std::string(); });
}

/* ---------- folder browser (ROM folder, own preset folder) --------------------------- */
std::string browser_start(const std::string &current)
{
    struct stat st;
    if (!current.empty() && stat(current.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return current;
    const char *home = getenv("HOME");
    return home && *home ? home : "/";
}

void folder_browser(const std::string &dir, std::function<void(const std::string &)> chosen)
{
    auto subs = std::make_shared<std::vector<std::string>>();
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            std::string p = dir + (dir.back() == '/' ? "" : "/") + e->d_name;
            struct stat st;
            if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) subs->push_back(e->d_name);
        }
        closedir(d);
    }
    std::sort(subs->begin(), subs->end(), [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
    menu.push("SELECT FOLDER", [dir, subs, chosen]() {
        std::vector<Row> rows;
        rows.push_back(neoui::action("USE THIS FOLDER", [dir, chosen]() { chosen(dir); }, dir));
        std::string up = dir.substr(0, dir.find_last_of('/'));
        if (up.empty()) up = "/";
        if (up.size() == 2 && up[1] == ':') up += "/";   /* Windows: a drive's root is "C:/" */
        if (up != dir)
            rows.push_back(neoui::action(".. (PARENT FOLDER)", [up, chosen]() { menu.pop(); folder_browser(up, chosen); }, up));
#ifdef _WIN32
        else {   /* at a drive's root: the other drives */
            char drives[32];
            plat_drives(drives);
            for (const char *c = drives; *c; c++) {
                std::string root = std::string(1, *c) + ":/";
                if (root != dir)
                    rows.push_back(neoui::page_row(root, [root, chosen]() { menu.pop(); folder_browser(root, chosen); }, root));
            }
        }
#endif
        for (auto &s : *subs) {
            std::string sub = dir.back() == '/' ? dir + s : dir + "/" + s;
            rows.push_back(neoui::page_row(upper(s) + "/", [sub, chosen]() { folder_browser(sub, chosen); }, sub));
        }
        return rows;
    }, nullptr, "A:OPEN/USE  B:BACK", [dir]() { return dir; });
}

void pop_to(size_t depth) { while (menu.pages.size() > depth) menu.pages.pop_back(); }

/* ---------- controls (as Neo Geo Launcher's CONTROLS pages) -------------------------- */
std::string key_name(int sc)
{
    if (sc <= 0 || sc >= SDL_NUM_SCANCODES) return "-";
    const char *n = SDL_GetKeyName(SDL_GetKeyFromScancode((SDL_Scancode)sc));
    if (!n || !*n) n = SDL_GetScancodeName((SDL_Scancode)sc);
    return n && *n ? upper(n) : "KEY " + std::to_string(sc);
}

bool is_playstation_pad(const std::string &name)
{
    std::string n = upper(name);
    for (const char *k : { "PS3", "PS4", "PS5", "DUALSENSE", "DUALSHOCK", "PLAYSTATION" })
        if (n.find(k) != std::string::npos) return true;
    return false;
}

std::string pad_button_name(int b, bool ps)
{
    if (ps) {
        switch (b) {
        case PAD_LT: return "L2";
        case PAD_RT: return "R2";
        case SDL_CONTROLLER_BUTTON_A: return "CROSS";
        case SDL_CONTROLLER_BUTTON_B: return "CIRCLE";
        case SDL_CONTROLLER_BUTTON_X: return "SQUARE";
        case SDL_CONTROLLER_BUTTON_Y: return "TRIANGLE";
        case SDL_CONTROLLER_BUTTON_BACK: return "CREATE";
        case SDL_CONTROLLER_BUTTON_GUIDE: return "PS";
        case SDL_CONTROLLER_BUTTON_START: return "OPTIONS";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "L1";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "R1";
        default: break;
        }
    }
    switch (b) {
    case PAD_NONE: return "-";
    case PAD_LT: return "LT";
    case PAD_RT: return "RT";
    case SDL_CONTROLLER_BUTTON_A: return "A";
    case SDL_CONTROLLER_BUTTON_B: return "B";
    case SDL_CONTROLLER_BUTTON_X: return "X";
    case SDL_CONTROLLER_BUTTON_Y: return "Y";
    case SDL_CONTROLLER_BUTTON_BACK: return "BACK";
    case SDL_CONTROLLER_BUTTON_GUIDE: return "GUIDE";
    case SDL_CONTROLLER_BUTTON_START: return "START";
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "LEFT STICK";
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "RIGHT STICK";
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "LB";
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB";
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-PAD UP";
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-PAD DOWN";
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-PAD LEFT";
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-PAD RIGHT";
    default: {
        const char *n = SDL_GameControllerGetStringForButton((SDL_GameControllerButton)b);
        return n ? upper(n) : "BUTTON " + std::to_string(b);
    }
    }
}

std::string pad_name(int player)
{
    if (player < 0 || player >= (int)pads.size() || !pads[(size_t)player]) return "";
    const char *n = SDL_GameControllerName(pads[(size_t)player]);
    return n ? n : "GAMEPAD";
}

/* ---------- launcher keys (CONTROLS > LAUNCHER KEYS) ---------------------------------- */
int hotkey_of_key(int sc)
{
    for (int h = 0; h < HK_COUNT; h++) if (sc && cfg.hotkeys.key[h] == sc) return h;
    return -1;
}
int hotkey_of_pad(int code)
{
    for (int h = 0; h < HK_COUNT; h++) if (code != PAD_NONE && cfg.hotkeys.pad[h] == code) return h;
    return -1;
}
std::string hot_key_name(int h) { return key_name(cfg.hotkeys.key[h]); }
std::string hot_pad_name(int code, bool ps)
{
    if (code == PAD_NONE) return "-";
    std::string base = pad_button_name(code & 0xff, ps);
    return code & PAD_WITH_BACK ? pad_button_name(SDL_CONTROLLER_BUTTON_BACK, ps) + "+" + base : base;
}
bool pad_button_down(SDL_GameController *c, int b)
{
    if (b == PAD_LT) return SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000;
    if (b == PAD_RT) return SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000;
    return b >= 0 && SDL_GameControllerGetButton(c, (SDL_GameControllerButton)b) != 0;
}
bool hot_pad_down(SDL_GameController *c, int code)
{
    if (!c || code == PAD_NONE) return false;
    if ((code & PAD_WITH_BACK) && !SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_BACK)) return false;
    return pad_button_down(c, code & 0xff);
}
/* a held launcher function (rewind, fast forward) on the keyboard or any gamepad */
bool hot_held(int h, const Uint8 *keys)
{
    int k = cfg.hotkeys.key[h];
    if (k > 0 && k < SDL_NUM_SCANCODES && keys[k]) return true;
    for (auto *c : pads) if (hot_pad_down(c, cfg.hotkeys.pad[h])) return true;
    return false;
}

std::string who(int player, int input) { return "P" + std::to_string(player + 1) + " " + input_names[input]; }

void set_key(int p, int i, int sc)
{
    std::string moved;
    if (sc)
        for (int q = 0; q < PLAYERS; q++)
            for (int j = 0; j < IN_COUNT; j++)
                if ((q != p || j != i) && cfg.input.key[q][j] == sc) { cfg.input.key[q][j] = 0; moved = who(q, j); }
    cfg.input.key[p][i] = sc;
    dirty = true;
    if (!moved.empty()) menu.say(key_name(sc) + " TAKEN FROM " + moved);
}

void set_pad(int p, int i, int b)
{
    std::string moved;
    if (b != PAD_NONE)
        for (int j = 0; j < IN_COUNT; j++)
            if (j != i && cfg.input.pad[p][j] == b) { cfg.input.pad[p][j] = PAD_NONE; moved = who(p, j); }
    cfg.input.pad[p][i] = b;
    dirty = true;
    if (!moved.empty()) menu.say(pad_button_name(b, is_playstation_pad(pad_name(p))) + " TAKEN FROM " + moved);
}

int cap_player = -1, cap_pad = 0, cap_input = -1;   /* the row waiting for input */

void start_capture(int p, bool pad, int i)
{
    cap_player = p; cap_pad = pad; cap_input = i;
    menu.capture([p, pad, i](const SDL_Event *e) {
        bool done = false;
        if (e->type == SDL_KEYDOWN) {
            int sc = e->key.keysym.scancode;
            if (sc == SDL_SCANCODE_ESCAPE) done = true;
            else if (sc == SDL_SCANCODE_DELETE) {
                if (pad) set_pad(p, i, PAD_NONE); else set_key(p, i, 0);
                done = true;
            } else if (!pad) {
                int h = hotkey_of_key(sc);
                if (h >= 0) menu.say(key_name(sc) + " IS USED FOR " + hotkey_names[h]);
                else { set_key(p, i, sc); done = true; }
            }
        } else if (e->type == SDL_CONTROLLERBUTTONDOWN) {
            int h = hotkey_of_pad(e->cbutton.button);
            if (pad && h >= 0) menu.say(pad_button_name(e->cbutton.button, is_playstation_pad(pad_name(p))) +
                                        " IS USED FOR " + hotkey_names[h]);
            else if (pad) { set_pad(p, i, e->cbutton.button); done = true; }
            else if (e->cbutton.button == SDL_CONTROLLER_BUTTON_B) done = true;   /* gamepad B cancels a key */
        } else if (e->type == SDL_CONTROLLERAXISMOTION && pad && e->caxis.value > 16000) {
            if (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) { set_pad(p, i, PAD_LT); done = true; }
            if (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) { set_pad(p, i, PAD_RT); done = true; }
        }
        return done;
    });
}

void player_page(int p)
{
    menu.push("PLAYER " + std::to_string(p + 1), [p]() {
        std::vector<Row> rows;
        auto waiting = [p](bool pad, int i) {
            return menu.capturing() && cap_player == p && cap_pad == pad && cap_input == i;
        };
        rows.push_back(neoui::header("KEYBOARD"));
        for (int i = 0; i < IN_COUNT; i++) {
            Row r = neoui::action(input_names[i], [p, i]() { start_capture(p, false, i); },
                                  "A: new key, Esc cancels, Del clears");
            r.value = [p, i, waiting]() {
                return waiting(false, i) ? "PRESS A KEY " + std::to_string(menu.capture_seconds_left())
                                         : key_name(cfg.input.key[p][i]);
            };
            if (!cfg.input.key[p][i]) r.value_col = neoui::COL_GREY;
            if (waiting(false, i)) r.value_col = neoui::COL_YELLOW;
            rows.push_back(r);
        }
        rows.push_back(neoui::header("GAMEPAD"));
        std::string name = pad_name(p);
        rows.push_back(neoui::info("CONTROLLER", name.empty() ? "NONE CONNECTED" : upper(name)));
        bool ps = is_playstation_pad(name);
        for (int i = 0; i < IN_COUNT; i++) {
            Row r = neoui::action(input_names[i], [p, i]() { start_capture(p, true, i); },
                                  "A: new button, Esc cancels, Del clears; the left stick always moves too");
            r.value = [p, i, ps, waiting]() {
                return waiting(true, i) ? "PRESS A BUTTON " + std::to_string(menu.capture_seconds_left())
                                        : pad_button_name(cfg.input.pad[p][i], ps);
            };
            if (cfg.input.pad[p][i] == PAD_NONE) r.value_col = neoui::COL_GREY;
            if (waiting(true, i)) r.value_col = neoui::COL_YELLOW;
            rows.push_back(r);
        }
        rows.push_back(neoui::action("RESET PLAYER " + std::to_string(p + 1), [p]() {
            InputMap d;
            input_defaults(d);
            for (int i = 0; i < IN_COUNT; i++) { cfg.input.key[p][i] = d.key[p][i]; cfg.input.pad[p][i] = d.pad[p][i]; }
            dirty = true;
            menu.say("PLAYER " + std::to_string(p + 1) + " RESET");
        }, "back to the default keys and buttons"));
        return rows;
    }, [p](int key, int sel) {
        /* Y clears the selected binding */
        if (key != neoui::K_Y || sel < 1) return false;
        if (sel <= IN_COUNT) set_key(p, sel - 1, 0);
        else if (sel >= IN_COUNT + 3 && sel < 2 * IN_COUNT + 3) set_pad(p, sel - IN_COUNT - 3, PAD_NONE);
        else return false;
        return true;
    }, "A:SET  Y:CLEAR  B:BACK");
}

/* binding a launcher function takes the key or button from a game input or another function that had it */
void set_hot_key(int h, int sc)
{
    std::string moved;
    if (sc) {
        for (int g = 0; g < HK_COUNT; g++)
            if (g != h && cfg.hotkeys.key[g] == sc) { cfg.hotkeys.key[g] = 0; moved = hotkey_names[g]; }
        for (int p = 0; p < PLAYERS; p++)
            for (int i = 0; i < IN_COUNT; i++)
                if (cfg.input.key[p][i] == sc) { cfg.input.key[p][i] = 0; moved = who(p, i); }
    }
    cfg.hotkeys.key[h] = sc;
    dirty = true;
    if (!moved.empty()) menu.say(key_name(sc) + " TAKEN FROM " + moved);
}

void set_hot_pad(int h, int code)
{
    std::string moved;
    if (code != PAD_NONE) {
        for (int g = 0; g < HK_COUNT; g++)
            if (g != h && cfg.hotkeys.pad[g] == code) { cfg.hotkeys.pad[g] = PAD_NONE; moved = hotkey_names[g]; }
        if (!(code & PAD_WITH_BACK))   /* a button alone cannot also be a game input */
            for (int p = 0; p < PLAYERS; p++)
                for (int i = 0; i < IN_COUNT; i++)
                    if (cfg.input.pad[p][i] == code) { cfg.input.pad[p][i] = PAD_NONE; moved = who(p, i); }
    }
    cfg.hotkeys.pad[h] = code;
    dirty = true;
    if (!moved.empty()) menu.say(hot_pad_name(code, false) + " TAKEN FROM " + moved);
}

int cap_hot = -1, cap_hot_pad = 0;   /* the launcher key row waiting for input */

void start_hot_capture(int h, bool pad)
{
    cap_hot = h; cap_hot_pad = pad;
    menu.capture([h, pad](const SDL_Event *e) {
        bool done = false;
        auto with_back = [](SDL_JoystickID id, int b) {
            SDL_GameController *c = SDL_GameControllerFromInstanceID(id);
            bool back = c && b != SDL_CONTROLLER_BUTTON_BACK && SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_BACK);
            return back ? b | PAD_WITH_BACK : b;
        };
        if (e->type == SDL_KEYDOWN) {
            int sc = e->key.keysym.scancode;
            if (sc == SDL_SCANCODE_ESCAPE) done = true;
            else if (sc == SDL_SCANCODE_DELETE) {
                if (pad) set_hot_pad(h, PAD_NONE); else set_hot_key(h, 0);
                done = true;
            } else if (!pad) { set_hot_key(h, sc); done = true; }
        } else if (e->type == SDL_CONTROLLERBUTTONDOWN) {
            if (pad) {
                /* Back itself waits for the second button; Back released alone binds Back */
                if (e->cbutton.button != SDL_CONTROLLER_BUTTON_BACK) {
                    set_hot_pad(h, with_back(e->cbutton.which, e->cbutton.button));
                    done = true;
                }
            } else if (e->cbutton.button == SDL_CONTROLLER_BUTTON_B) done = true;
        } else if (e->type == SDL_CONTROLLERBUTTONUP && pad && e->cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
            set_hot_pad(h, SDL_CONTROLLER_BUTTON_BACK);
            done = true;
        } else if (e->type == SDL_CONTROLLERAXISMOTION && pad && e->caxis.value > 16000) {
            if (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) { set_hot_pad(h, with_back(e->caxis.which, PAD_LT)); done = true; }
            if (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) { set_hot_pad(h, with_back(e->caxis.which, PAD_RT)); done = true; }
        }
        return done;
    });
}

void hotkeys_page()
{
    menu.push("LAUNCHER KEYS", []() {
        std::vector<Row> rows;
        auto waiting = [](bool pad, int h) { return menu.capturing() && cap_hot == h && cap_hot_pad == pad; };
        rows.push_back(neoui::header("KEYBOARD (ESC ALSO OPENS THE MENU)"));
        for (int h = 0; h < HK_COUNT; h++) {
            Row r = neoui::action(hotkey_names[h], [h]() { start_hot_capture(h, false); },
                                  "A: new key, Esc cancels, Del clears");
            r.value = [h, waiting]() {
                return waiting(false, h) ? "PRESS A KEY " + std::to_string(menu.capture_seconds_left()) : hot_key_name(h);
            };
            if (!cfg.hotkeys.key[h]) r.value_col = neoui::COL_GREY;
            if (waiting(false, h)) r.value_col = neoui::COL_YELLOW;
            rows.push_back(r);
        }
        rows.push_back(neoui::header("GAMEPAD (GUIDE ALSO OPENS THE MENU)"));
        bool ps = is_playstation_pad(pad_name(0));
        for (int h = 0; h < HK_COUNT; h++) {
            Row r = neoui::action(hotkey_names[h], [h]() { start_hot_capture(h, true); },
                                  "A: new button; hold Back first for a Back+button pair. Esc cancels, Del clears");
            r.value = [h, ps, waiting]() {
                return waiting(true, h) ? "PRESS A BUTTON " + std::to_string(menu.capture_seconds_left())
                                        : hot_pad_name(cfg.hotkeys.pad[h], ps);
            };
            if (cfg.hotkeys.pad[h] == PAD_NONE) r.value_col = neoui::COL_GREY;
            if (waiting(true, h)) r.value_col = neoui::COL_YELLOW;
            rows.push_back(r);
        }
        rows.push_back(neoui::action("RESET LAUNCHER KEYS", []() {
            hotkey_defaults(cfg.hotkeys);
            for (int h = 0; h < HK_COUNT; h++)   /* a game input keeps a key it was given meanwhile */
                for (int p = 0; p < PLAYERS; p++)
                    for (int i = 0; i < IN_COUNT; i++)
                        if (cfg.hotkeys.key[h] && cfg.input.key[p][i] == cfg.hotkeys.key[h]) cfg.hotkeys.key[h] = 0;
            dirty = true;
            menu.say("LAUNCHER KEYS RESET");
        }, "back to F1, F5, F8, F6/F7, R, Tab, F11, F12 and the gamepad defaults"));
        return rows;
    }, [](int key, int sel) {
        /* Y clears the selected binding */
        if (key != neoui::K_Y || sel < 1) return false;
        if (sel <= HK_COUNT) set_hot_key(sel - 1, 0);
        else if (sel >= HK_COUNT + 2 && sel < 2 * HK_COUNT + 2) set_hot_pad(sel - HK_COUNT - 2, PAD_NONE);
        else return false;
        return true;
    }, "A:SET  Y:CLEAR  B:BACK");
}

void controls_page()
{
    menu.push("CONTROLS", []() {
        std::vector<Row> rows;
        for (int p = 0; p < PLAYERS; p++) {
            std::string name = pad_name(p);
            bool used = p < cfg.players;
            rows.push_back(neoui::page_row("PLAYER " + std::to_string(p + 1), [p]() { player_page(p); },
                                           used ? "keyboard keys and gamepad buttons" : "used by the 4-player cabinet",
                                           true, [name]() { return name.empty() ? std::string("KEYBOARD") : upper(name); }));
        }
        rows.push_back(neoui::page_row("LAUNCHER KEYS", []() { hotkeys_page(); },
                                       "menu, save states, rewind, fast forward, fullscreen, screenshot"));
        rows.push_back(neoui::action("RESET ALL TO DEFAULTS", []() {
            input_defaults(cfg.input);
            hotkey_defaults(cfg.hotkeys);
            dirty = true;
            menu.say("ALL CONTROLS RESET");
        }));
        return rows;
    });
}

/* ---------- pages shared by the start menu and the in-game menu ---------------------- */
double refresh_hz()
{
    static double hz = 0;
    static Uint32 when = 0;
    Uint32 now = SDL_GetTicks();
    if (when && now - when < 1000) return hz;
    when = now;
    SDL_DisplayMode m;
    int d = SDL_GetWindowDisplayIndex(win);
    hz = d >= 0 && SDL_GetCurrentDisplayMode(d, &m) == 0 ? m.refresh_rate : 0;
    return hz;
}

/* AUTO: whether a screen has VRR cannot be asked through SDL; screens from 100 Hz up usually have it */
int frame_rate_mode()
{
    if (cfg.frame_rate != RATE_AUTO) return cfg.frame_rate;
    return refresh_hz() >= 100 ? RATE_ORIGINAL : RATE_60;
}

std::string rate_desc()
{
    char b[96];
    if (cfg.frame_rate == RATE_ORIGINAL) snprintf(b, sizeof b, "%.2f Hz as on the arcade board; for VRR", CORE_FRAME_HZ);
    else if (cfg.frame_rate == RATE_60)
        snprintf(b, sizeof b, "no tearing; game %.2f %% slower", (CORE_FRAME_HZ - 60.0) / CORE_FRAME_HZ * 100);
    else snprintf(b, sizeof b, "original from 100 Hz up, else 60 Hz");
    return b;
}

void display_page()
{
    menu.push("DISPLAY", []() {
        std::vector<Row> rows;
        rows.push_back(neoui::header("SHADER"));
        rows.push_back(neoui::choice("SHADER", { "OFF", "ON" }, []() { return chain ? 1 : 0; }, [](int v) {
            if (v) {
                if (cfg.shader.empty() || !load_preset(cfg.shader, cfg.shader_params)) {
                    if (!shader_error.empty()) menu.say("SHADER ERROR: " + shader_error, 8000);
                    open_presets(false);
                }
            } else free_chain();
            dirty = true;
        }, "RetroArch slang preset through librashader"));
        Row pr = neoui::page_row("PRESET", []() { open_presets(true); },
                                 chain ? "</>: next in " + preset_where(chain_preset) : "A: Sonkun, guest, crt-royale or your own",
                                 true, []() {
                                     std::string c = !pending_preset.empty() ? pending_preset : current_preset();
                                     return c.empty() ? std::string("NONE") : preset_label(c);
                                 });
        pr.change = [](int d) { step_preset(d); };
        if (!pending_preset.empty()) pr.value_col = neoui::COL_YELLOW;   /* shown, not loaded yet */
        rows.push_back(pr);
        rows.push_back(neoui::page_row("SHADER SETTINGS", []() { shader_settings_page(); },
                                       "mask, subpixel layout, all parameters", chain != nullptr));
        rows.push_back(neoui::page_row("MY PRESETS FOLDER", []() {
            size_t depth = menu.pages.size();
            folder_browser(browser_start(cfg.shader_dir), [depth](const std::string &d) {
                cfg.shader_dir = d; dirty = true; pop_to(depth); menu.say("PRESET FOLDER SET");
            });
        }, "optional, next to the bundled Sonkun, guest and crt-royale presets", true,
           []() { std::string d = cfg.shader_dir; return d.empty() ? std::string("NONE") : upper(d.substr(d.rfind('/') + 1)); }));
        if (!shader_error.empty()) rows.push_back(neoui::header("ERROR: " + upper(shader_error)));
        rows.push_back(neoui::header("PICTURE"));
        rows.push_back(neoui::choice("SCALING", { "FIT", "INTEGER" }, []() { return cfg.scale_mode; },
                                     [](int v) { cfg.scale_mode = v; dirty = true; }));
        rows.push_back(neoui::number("FULLSCREEN SCALE", []() {
            return cfg.fullscreen_integer_scale ? std::to_string(cfg.fullscreen_integer_scale) + "X" : "AUTO";
        }, [](int d) {
            cfg.fullscreen_integer_scale = std::clamp(cfg.fullscreen_integer_scale + d, 0, (int)MAX_FULLSCREEN_INTEGER_SCALE);
            dirty = true;
        }, "Integer scaling only. Auto uses the largest scale that fits"));
        rows.push_back(neoui::choice("ASPECT RATIO", { "4:3", "SQUARE PIXELS", "STRETCH" }, []() { return cfg.aspect; },
                                     [](int v) { cfg.aspect = v; dirty = true; }));
        rows.push_back(neoui::choice("FILTER", { "SHARP", "SMOOTH" }, []() { return cfg.smooth ? 1 : 0; },
                                     [](int v) { cfg.smooth = v != 0; dirty = true; }, "used when no shader is active"));
        rows.push_back(neoui::number("WINDOW SCALE", []() { return std::to_string(cfg.window_scale) + "X"; }, [](int d) {
            cfg.window_scale = std::clamp(cfg.window_scale + d, 1, 8);
            if (!is_fullscreen()) SDL_SetWindowSize(win, CORE_W * cfg.window_scale, CORE_H * cfg.window_scale);
            dirty = true;
        }, "window size in multiples of 320x240"));
        rows.push_back(neoui::choice("FULLSCREEN", { "OFF", "ON" }, []() { return is_fullscreen() ? 1 : 0; },
                                     [](int v) {
                                         set_fullscreen(v != 0);
                                         cfg.fullscreen = is_fullscreen();
                                         dirty = true;
                                     }, "saved for the next start; F11 switches only for now"));
        rows.push_back(neoui::choice("FULLSCREEN MODE", { "BORDERLESS", "EXCLUSIVE" },
                                     []() { return cfg.exclusive_fullscreen ? 1 : 0; },
                                     [](int v) {
                                         cfg.exclusive_fullscreen = v != 0;
                                         if (is_fullscreen()) set_fullscreen(true);
                                         dirty = true;
                                     }, "exclusive uses the desktop resolution and refresh rate"));
        rows.push_back(neoui::choice("FRAME RATE", { "ORIGINAL (VRR)", "60 HZ (VSYNC)", "AUTO (EXPERIMENTAL)" },
                                     []() { return cfg.frame_rate; }, [](int v) { cfg.frame_rate = v; dirty = true; },
                                     rate_desc()));
        rows.push_back(neoui::header("MENU"));
        rows.push_back(neoui::choice("TEXT SIZE", { "SMALL", "MEDIUM", "LARGE" }, []() { return cfg.text_size; },
                                     [](int v) { cfg.text_size = v; dirty = true; }));
        return rows;
    });
    display_depth = menu.pages.size();
}

void close_menu();
void home_page();
Row run_ahead_row();
Row rewind_row();

/* power-on again: the boot snapshot, with the cabinet and DIP settings latched as the game boots */
void restart_game(bool play)
{
    if (!core_ready) return;
    keep_scores();
    state_put_back(boot_state);
    running_sw1 = dip_sw1(cfg);
    running_sw2 = dip_sw2(cfg);
    if (running_sw1 != ready_sw1 || running_sw2 != ready_sw2) ready_state.clear();
    ready_wait = -1;
    game.set_dips(running_sw1, running_sw2);
    game.set_scores(cfg.save_scores && scores_saved.size() == 80 ? scores_saved.data() : nullptr);
    game.set_stage(-1);
    scores_tainted = false;
    running_players = cfg.players;
    rewind_reset();
    core_stopped = false;
    if (audio) SDL_ClearQueuedAudio(audio);
    memset(picture, 0, sizeof picture);
    if (play) { mode = GAME; close_menu(); say("GAME RESTARTED"); }
    else if (mode == GAME) { mode = HOME; menu_open = true; home_page(); }
    else menu.say("GAME RESTARTED");
}

void game_page()
{
    menu.push("GAME SETTINGS", []() {
        std::vector<Row> rows;
        const char *boot = "the game reads this when it starts";
        rows.push_back(neoui::choice("CABINET", { "2 PLAYERS", "4 PLAYERS" }, []() { return cfg.players == 4 ? 1 : 0; },
                                     [](int v) { cfg.players = v ? 4 : 2; dirty = true; }, boot));
        rows.push_back(neoui::choice("LIVES", { "1", "2", "3", "4" }, []() { return cfg.lives - 1; },
                                     [](int v) { cfg.lives = v + 1; dirty = true; }, boot));
        rows.push_back(neoui::choice("DIFFICULTY", { "EASY", "NORMAL", "HARD", "HARDEST" }, []() { return cfg.difficulty; },
                                     [](int v) { cfg.difficulty = v; dirty = true; }, boot));
        rows.push_back(neoui::choice("COINS", { "1 COIN 1 CREDIT", "2 COINS 1 CREDIT", "1 COIN 2 CREDITS", "FREE PLAY" },
                                     []() { return cfg.coinage; }, [](int v) { cfg.coinage = v; dirty = true; }, boot));
        rows.push_back(neoui::choice("BONUS ROUNDS", { "OFF", "ON" }, []() { return cfg.bonus_rounds ? 1 : 0; },
                                     [](int v) { cfg.bonus_rounds = v; dirty = true; }, boot));
        rows.push_back(neoui::choice("DEMO SOUND", { "OFF", "ON" }, []() { return cfg.demo_sound ? 1 : 0; },
                                     [](int v) { cfg.demo_sound = v; dirty = true; }, "sound in the attract mode"));
        rows.push_back(neoui::choice("START WITH ANY BUTTON", { "OFF", "ON" }, []() { return cfg.any_button_start ? 1 : 0; },
                                     [](int v) { cfg.any_button_start = v; dirty = true; }, boot));
        bool changed = core_ready && (cfg.players != running_players || dip_sw1(cfg) != running_sw1 ||
                                      dip_sw2(cfg) != running_sw2);
        rows.push_back(neoui::action("APPLY AND RESTART", []() { save_all(); restart_game(mode == GAME); },
                                     "these settings take effect when the game starts again", changed));
        rows.push_back(neoui::choice("SAVE HIGH SCORES", { "OFF", "ON" }, []() { return cfg.save_scores ? 1 : 0; },
                                     [](int v) { cfg.save_scores = v; dirty = true; },
                                     "keep the score table; not after loading a state, rewinding or practice"));
        rows.push_back(neoui::action("RESET HIGH SCORES", []() {
            remove(scores_path().c_str());
            scores_saved.clear();
            if (core_ready) game.set_scores(nullptr);
            menu.say("HIGH SCORES RESET: THE DEFAULTS RETURN WITH THE NEXT RESTART");
        }, "delete the saved table", !scores_saved.empty()));
        return rows;
    });
}

/* practice: the next game start begins at stage i + 1 */
void practice_start(int i)
{
    std::string n = std::to_string(i + 1);
    bool same = !ready_state.empty() && ready_sw1 == dip_sw1(cfg) && ready_sw2 == dip_sw2(cfg) &&
                running_players == cfg.players;
    if (same) {
        /* back to the initialized game, past the power-on test, with a coin inserted */
        keep_scores();
        state_put_back(ready_state);
        rewind_reset();
        core_stopped = false;
        if (audio) SDL_ClearQueuedAudio(audio);
        game.set_stage(i);
        coin_frames = 6;
        mode = GAME;
        close_menu();
        say("PRACTICE STAGE " + n + ": PRESS START");
    } else {
        restart_game(true);
        game.set_stage(i);
        say("PRACTICE STAGE " + n + ": WAIT FOR THE TITLE, INSERT A COIN AND PRESS START");
    }
    scores_tainted = true;
}

/* practice: choose the stage */
void practice_page()
{
    menu.push("PRACTICE", []() {
        std::vector<Row> rows;
        for (int i = 0; i < 7; i++)
            rows.push_back(neoui::action("STAGE " + std::to_string(i + 1), [i]() { practice_start(i); }, "the next game start begins at this stage"));
        return rows;
    });
}

bool start_core();

void rom_page()
{
    menu.push("ROM FOLDER", []() {
        std::vector<Row> rows;
        rows.push_back(neoui::page_row("FOLDER", []() {
            size_t depth = menu.pages.size();
            folder_browser(browser_start(cfg.rom_dir), [depth](const std::string &d) {
                cfg.rom_dir = d;
                save_all();
                pop_to(depth);
                std::string st = romset_status(d);
                menu.say("ROM FOLDER: " + st);
                if (st == "FOUND" && !core_ready) { rom_error.clear(); start_core(); }
            });
        }, "the folder with nbbatman.zip (MAME set; files are found by CRC in any zip there)", true,
           []() { return cfg.rom_dir.empty() ? std::string("NOT SET") : upper(cfg.rom_dir.substr(cfg.rom_dir.rfind('/') + 1)); }));
        static std::string status_dir, status;
        if (status_dir != cfg.rom_dir || status.empty()) { status_dir = cfg.rom_dir; status = romset_status(cfg.rom_dir); }
        Row st = neoui::info("STATUS", status);
        st.value_col = status == "FOUND" ? neoui::COL_GREEN : neoui::COL_RED;
        rows.push_back(st);
        if (!cfg.rom_dir.empty()) rows.push_back(neoui::info("PATH", upper(cfg.rom_dir)));
        if (!rom_error.empty()) {
            rows.push_back(neoui::header("ERROR: " + upper(rom_error)));
            rows.push_back(neoui::action("TRY AGAIN", []() { rom_error.clear(); start_core(); }, "log: " + game_build_log()));
        }
        return rows;
    });
}

/* ---------- start menu --------------------------------------------------------------- */
void close_menu();
std::string core_status();
void home_page();

void settings_page()
{
    menu.push("SETTINGS", []() {
        std::vector<Row> rows;
        rows.push_back(neoui::page_row("ROM FOLDER", []() { rom_page(); }, "where the game's ROM files are", true,
                                       []() { return core_ready ? std::string("FOUND") : romset_status(cfg.rom_dir); }));
        rows.push_back(neoui::page_row("DISPLAY", []() { display_page(); }, "shader, picture, fullscreen, frame rate, text size"));
        rows.push_back(neoui::number("VOLUME", []() { return std::to_string(cfg.volume) + "%"; },
                                     [](int d) { cfg.volume = std::clamp(cfg.volume + d * 5, 0, 100); dirty = true; }));
        rows.push_back(run_ahead_row());
        rows.push_back(rewind_row());
        rows.push_back(neoui::page_row("CONTROLS", []() { controls_page(); }, "keyboard and gamepad bindings"));
        rows.push_back(neoui::page_row("GAME SETTINGS", []() { game_page(); }, "cabinet, lives, difficulty, coins, high scores"));
        return rows;
    });
}

/* ---------- updates: tools/update_launcher.py checks GitHub and installs a release in place ---------- */
/* As in Neo Geo Launcher: only the AppImage and the portable Windows package can update themselves. The helper
 * runs detached; "prepare" downloads and checks the package, starts the installer and prints STAGED, then the
 * launcher quits; the installer waits for this process to end, replaces the files and starts the new version. */
int online_phase();
plat_proc *update_job = nullptr;
bool update_installing = false;
bool auto_install_pending = false;
std::string update_version, update_status;

/* the user's launcher: an AppImage runs the binary from a temporary mount, the outer file is what gets replaced */
std::string launcher_file()
{
#ifndef _WIN32
    if (const char *image = getenv("APPIMAGE"); image && *image == '/') return image;
#endif
    return plat_exe_path();
}

std::string update_helper()
{
#ifdef _WIN32
    return exe_dir() + "/tools/update_launcher.py";
#else
    if (!getenv("APPIMAGE")) return "";
    return exe_dir() + "/../share/nbbm-launcher/tools/update_launcher.py";
#endif
}

std::string update_result_path() { return cache_dir() + "/update-result.txt"; }
std::string update_request_path() { return cache_dir() + "/update-" + std::to_string(getpid()) + ".log"; }

bool updater_available()
{
    const std::string helper = update_helper();
    return !helper.empty() && file_exists(helper);
}

/* installing quits the launcher: not while a game runs, the game is prepared or an online session is open */
bool update_busy() { return mode == GAME || game_build_state() == BUILD_RUNNING || online_phase() != 0; }

std::string read_update_line(const std::string &path)
{
    FILE *f = plat_fopen(path.c_str(), "rb");
    if (!f) return "";
    char line[1024] = {};
    if (fgets(line, sizeof line, f)) line[strcspn(line, "\r\n")] = 0;
    fclose(f);
    return line;
}

std::string upper_text(std::string s)
{
    for (char &c : s) c = (char)toupper((unsigned char)c);
    return s;
}

void start_update(bool install, bool automatic = false)
{
    if (update_job || !updater_available()) return;
    if (install && update_busy()) {
        if (!automatic) update_status = "LEAVE THE GAME AND WAIT FOR PREPARING TO FINISH";
        return;
    }
    auto_install_pending = false;
#ifdef _WIN32
    std::string python = exe_dir() + "/python/python.exe";
#else
    std::string python = "python3";
#endif
    std::string helper = update_helper(), file = launcher_file(), log = update_request_path();
    std::string pid = std::to_string(getpid()), result = update_result_path();
    std::vector<const char *> args{python.c_str(), "-I", helper.c_str(), install ? "prepare" : "check",
                                   file.c_str(), NBBM_VERSION};
    if (install) args.insert(args.end(), {update_version.c_str(), pid.c_str(), result.c_str()});
    args.push_back(nullptr);
    make_dirs(cache_dir());
    update_job = plat_spawn(args.data(), log.c_str(), PLAT_DETACH | PLAT_NO_WINDOW);
    update_installing = install && update_job;
    if (!install) update_version.clear();
    update_status = !update_job ? "COULD NOT START THE UPDATER" : install ? "DOWNLOADING UPDATE" : "CHECKING FOR UPDATES";
}

void poll_update()
{
    int code;
    if (!update_job || !plat_poll(update_job, &code)) return;
    plat_free(update_job);
    update_job = nullptr;
    update_installing = false;
    std::string output = read_update_line(update_request_path());
    remove(update_request_path().c_str());
    if (!code && output == "STAGED") {
        quit = true;
    } else if (!code && output == "CURRENT") {
        update_status = "YOU HAVE THE LATEST RELEASE";
    } else if (!code && output.rfind("AVAILABLE ", 0) == 0) {
        update_version = output.substr(10);
        update_status = "UPDATE AVAILABLE";
        auto_install_pending = true;
    } else if (output.rfind("ERROR ", 0) == 0) {
        update_status = upper_text(output.substr(6));
    } else {
        update_status = "UPDATE FAILED";
    }
}

void updates_page()
{
    if (update_status.empty()) {
        std::string result = read_update_line(update_result_path());
        if (result.rfind("INSTALLED ", 0) == 0) update_status = "INSTALLED VERSION " + result.substr(10);
        if (result.rfind("ERROR ", 0) == 0) update_status = upper_text(result.substr(6));
    }
    menu.push("UPDATES", []() {
        std::vector<Row> rows{neoui::info("CURRENT VERSION", NBBM_VERSION)};
        if (!updater_available()) {
            rows.push_back(neoui::header("USE THE APPIMAGE OR THE WINDOWS PACKAGE TO UPDATE"));
            return rows;
        }
        rows.push_back(neoui::choice("AUTO-CHECK FOR UPDATES", { "OFF", "ON" },
                                     []() { return cfg.auto_check_updates ? 1 : 0; }, [](int v) {
            cfg.auto_check_updates = v != 0;
            dirty = true;
            if (v) start_update(false);
        }, "check GitHub once when the launcher starts"));
        if (cfg.auto_check_updates) {
            rows.push_back(neoui::choice("AUTO-INSTALL UPDATES", { "OFF", "ON" },
                                         []() { return cfg.auto_install_updates ? 1 : 0; }, [](int v) {
                cfg.auto_install_updates = v != 0;
                dirty = true;
                if (v && !update_version.empty()) auto_install_pending = true;
            }, "install and restart when no game runs"));
        }
        rows.push_back(neoui::action("CHECK FOR UPDATES", []() { start_update(false); },
                                     "checks GitHub for a newer stable release", !update_job));
        if (!update_version.empty()) {
            rows.push_back(neoui::info("AVAILABLE VERSION", update_version));
            rows.push_back(neoui::action("INSTALL AND RESTART", []() { start_update(true); },
                                         "downloads and installs the release in place", !update_job));
        }
        if (!update_status.empty()) rows.push_back(neoui::header(update_status));
        return rows;
    });
}

void refresh_slots();
void online_page();

void home_page()
{
    refresh_slots();
    menu.clear();
    menu.on_close = nullptr;
    menu.push("MAIN MENU", []() {
        std::vector<Row> rows;
        rows.push_back(neoui::action("PLAY", []() {
            mode = GAME;
            close_menu();
            say("ESC OR F1: MENU   F11: FULLSCREEN   F12: SCREENSHOT");
        }, core_ready ? "insert a coin and press start" : "set the ROM folder in the settings first", core_ready));
        rows.push_back(neoui::action("CONTINUE", []() { cfg.state_slot = latest_slot; state_action = 4; },
                                     latest_slot ? "load the newest save state (slot " + std::to_string(latest_slot) + ")"
                                                 : "no save state yet", core_ready && latest_slot > 0));
        rows.push_back(neoui::page_row("PRACTICE", []() { practice_page(); }, "start at a chosen stage", core_ready));
        rows.push_back(neoui::page_row("PLAY ONLINE", []() { online_page(); }, "play with others over the network (experimental)", core_ready));
        rows.push_back(neoui::page_row("SETTINGS", []() { settings_page(); }, "ROM folder, display, volume, controls, game"));
        rows.push_back(neoui::page_row("UPDATES", []() { updates_page(); }, "check for and install a new release"));
        rows.push_back(neoui::action("QUIT", []() { quit = true; }));
        return rows;
    }, nullptr, "", []() {
        std::string s = core_ready ? "" : game_build_state() == BUILD_RUNNING ? "PREPARING" : "NOT READY";
        if (!update_version.empty()) s += std::string(s.empty() ? "" : "  ") + "UPDATE " + update_version;
        return s;
    });
}

/* ---------- in-game menu -------------------------------------------------------------- */
bool screenshot_pending = false;
int online_phase();
std::string online_status();
void online_leave();

void refresh_slots()
{
    slot_desc.assign(STATE_SLOTS + 1, "EMPTY");
    for (int i = 1; i <= STATE_SLOTS; i++) {
        time_t t;
        if (!state_info(i, t)) continue;
        char b[32];
        strftime(b, sizeof b, "%Y-%m-%d %H:%M", localtime(&t));
        slot_desc[(size_t)i] = b;
    }
    latest_slot = state_latest();
}

/* save: an occupied slot asks first; load: an empty slot cannot be chosen */
void states_page(bool save)
{
    refresh_slots();
    menu.push(save ? "SAVE STATE" : "LOAD STATE", [save]() {
        std::vector<Row> rows;
        for (int i = 1; i <= STATE_SLOTS; i++) {
            bool empty = slot_desc[(size_t)i] == "EMPTY";
            std::string label = "SLOT " + std::to_string(i);
            Row r = neoui::action(label, [save, i, empty, label]() {
                cfg.state_slot = i;
                dirty = true;
                if (!save) { state_action = 4; return; }
                if (empty) { state_action = 3; return; }
                menu.push("OVERWRITE " + label + "?", [i]() {
                    std::vector<Row> rr;
                    rr.push_back(neoui::action("NO", []() { menu.pop(); }));
                    rr.push_back(neoui::action("YES, OVERWRITE", [i]() { cfg.state_slot = i; state_action = 3; menu.pop(); },
                                               "saved " + slot_desc[(size_t)i]));
                    return rr;
                });
            }, save ? (empty ? "save into this slot" : "overwrite (asks first)") : (empty ? "nothing saved here" : "continue from here"),
               save || !empty);
            r.value = [i]() { return slot_desc[(size_t)i]; };
            if (empty) r.value_col = neoui::COL_GREY;
            if (i == cfg.state_slot) r.label = "* " + r.label;
            rows.push_back(r);
        }
        return rows;
    }, nullptr, "", []() { return hot_key_name(HK_SAVE) + " SAVE  " + hot_key_name(HK_LOAD) + " LOAD"; });
    menu.pages.back().sel = cfg.state_slot - 1;
}

Row run_ahead_row()
{
    return neoui::choice("RUN-AHEAD", { "OFF", "1 FRAME", "2 FRAMES" }, []() { return cfg.run_ahead; },
                         [](int v) { cfg.run_ahead = v; dirty = true; },
                         "the game reacts 1 or 2 frames earlier than on the board (more CPU)");
}
Row rewind_row()
{
    return neoui::choice("REWIND", { "OFF", "ON" }, []() { return cfg.rewind ? 1 : 0; },
                         [](int v) { cfg.rewind = v != 0; if (!v) rewind_reset(); dirty = true; },
                         "hold " + hot_key_name(HK_REWIND) + " or " + hot_pad_name(cfg.hotkeys.pad[HK_REWIND], false) +
                         " to go back in time");
}

void game_menu_page()
{
    menu.clear();
    menu.on_close = []() { close_menu(); };
    menu.push("MENU", []() {
        std::vector<Row> rows;
        if (online_phase()) {   /* the game goes on for the others: no pause, no states */
            rows.push_back(neoui::action("RESUME", []() { close_menu(); }));
            Row info = neoui::info("ONLINE", "");
            info.value = []() { return online_phase() == 2 ? online_status() : std::string("CONNECTING"); };
            rows.push_back(info);
            rows.push_back(neoui::page_row("DISPLAY", []() { display_page(); }, "shader, picture, frame rate, text size"));
            rows.push_back(neoui::number("VOLUME", []() { return std::to_string(cfg.volume) + "%"; },
                                         [](int d) { cfg.volume = std::clamp(cfg.volume + d * 5, 0, 100); dirty = true; }));
            rows.push_back(neoui::page_row("CONTROLS", []() { controls_page(); }, "your player uses the player 1 bindings"));
            rows.push_back(neoui::action("SCREENSHOT", []() { screenshot_pending = true; close_menu(); }, "the game picture as PNG (F12)"));
            rows.push_back(neoui::action("LEAVE ONLINE GAME", []() { online_leave(); }, "back to the start menu"));
            rows.push_back(neoui::action("QUIT", []() { quit = true; }, "close the game and the launcher"));
            return rows;
        }
        rows.push_back(neoui::action("RESUME", []() { close_menu(); }));
        auto slot = []() { return "SLOT " + std::to_string(cfg.state_slot); };
        auto step = [](int d) { cfg.state_slot = (cfg.state_slot - 1 + d + STATE_SLOTS) % STATE_SLOTS + 1; dirty = true; };
        Row sv = neoui::page_row("SAVE STATE", []() { states_page(true); }, "</>: slot, A: choose; " + hot_key_name(HK_SAVE) + " saves", true, slot);
        sv.change = step;
        rows.push_back(sv);
        Row ld = neoui::page_row("LOAD STATE", []() { states_page(false); }, "</>: slot, A: choose; " + hot_key_name(HK_LOAD) + " loads", true, slot);
        ld.change = step;
        rows.push_back(ld);
        rows.push_back(neoui::page_row("DISPLAY", []() { display_page(); }, "shader, picture, frame rate, text size"));
        rows.push_back(neoui::number("VOLUME", []() { return std::to_string(cfg.volume) + "%"; },
                                     [](int d) { cfg.volume = std::clamp(cfg.volume + d * 5, 0, 100); dirty = true; }));
        rows.push_back(run_ahead_row());
        rows.push_back(rewind_row());
        rows.push_back(neoui::page_row("CONTROLS", []() { controls_page(); }, "keyboard and gamepad bindings"));
        rows.push_back(neoui::page_row("GAME SETTINGS", []() { game_page(); }, "cabinet, lives, difficulty, coins, high scores"));
        rows.push_back(neoui::action("SCREENSHOT", []() { screenshot_pending = true; close_menu(); }, "the game picture as PNG (F12)"));
        rows.push_back(neoui::page_row("PRACTICE", []() { practice_page(); }, "restart at a chosen stage"));
        rows.push_back(neoui::action("RESTART GAME", []() { restart_game(true); }, "power the board on again"));
        rows.push_back(neoui::action("QUIT TO LAUNCHER", []() { restart_game(false); }, "back to the start menu"));
        rows.push_back(neoui::action("QUIT", []() { quit = true; }, "close the game and the launcher"));
        return rows;
    });
}

void close_menu()
{
    if (mode == HOME) return;               /* the start menu stays until PLAY */
    menu_open = false;
    menu.clear();
    if (dirty) { store_shader(); save_all(); }
}

void open_game_menu()
{
    menu_open = true;
    game_menu_page();
    menu.ignore_held();
}

void draw_menu()
{
    ImGuiViewport *vp = ImGui::GetMainViewport();
    neoui::Style st;
    st.heading = "NINJA BASEBALL BAT MAN";
    st.text_size = cfg.text_size;
    st.scale_ref = vp->Size;
    st.help = "A:OK  B:BACK  <>:CHANGE";
    if (mode == HOME) {
        st.background_alpha = 160;          /* the attract mode stays visible behind the start menu */
        if (!core_ready) st.status = core_status();
        menu.draw(ImGui::GetForegroundDrawList(), vp->Pos, vp->Size, st);
        return;
    }
    st.fit_width = true;
    st.max_cols = 44;
    if (st.text_size == 0)
        st.max_cols = (int)(44 * neoui::pixel_scale(1, vp->Size) / neoui::pixel_scale(0, vp->Size));
    ImVec2 size(std::floor(vp->Size.x * 0.84f), std::floor(vp->Size.y * 0.86f));
    ImVec2 pos(vp->Pos.x + std::floor((vp->Size.x - size.x) / 2), vp->Pos.y + std::floor((vp->Size.y - size.y) / 2));
    menu.draw(ImGui::GetForegroundDrawList(), pos, size, st);
}

void draw_toast()
{
    if (toast.empty() || SDL_GetTicks() >= toast_until) return;
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float k = std::max(1.0f, std::floor(vp->Size.y / 360.0f)), sz = 8 * k;
    std::string t = upper(toast);
    float w = t.size() * sz + 8 * k;
    dl->AddRectFilled(ImVec2(vp->Pos.x + 6 * k, vp->Pos.y + 6 * k), ImVec2(vp->Pos.x + 6 * k + w, vp->Pos.y + 6 * k + sz + 8 * k),
                      IM_COL32(0, 0, 0, 191));
    neoui::text(dl, vp->Pos.x + 10 * k, vp->Pos.y + 10 * k, sz, neoui::COL_WHITE, t, k);
}

/* a line that stays while it applies (rewind, fast forward), bottom left */
void draw_status()
{
    if (status_line.empty()) return;
    ImGuiViewport *vp = ImGui::GetMainViewport();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float k = std::max(1.0f, std::floor(vp->Size.y / 360.0f)), sz = 8 * k;
    std::string t = upper(status_line);
    float w = t.size() * sz + 8 * k, y = vp->Pos.y + vp->Size.y - sz - 14 * k;
    dl->AddRectFilled(ImVec2(vp->Pos.x + 6 * k, y), ImVec2(vp->Pos.x + 6 * k + w, y + sz + 8 * k), IM_COL32(0, 0, 0, 160));
    neoui::text(dl, vp->Pos.x + 10 * k, y + 4 * k, sz, neoui::COL_WHITE, t, k);
}

/* ---------- game -------------------------------------------------------------------------- */
/* starts building the game library (first start, new launcher version or new ROM folder) or opens it */
bool start_core()
{
    if (core_ready) return true;
    rom_error.clear();
    game_build_start(cfg.rom_dir);
    return game_build_state() != BUILD_FAILED;
}

uint32_t hash32(const std::vector<uint8_t> &v);
extern uint32_t game_id;
/* called every frame: once the library is built, open it and boot the game */
void poll_core()
{
    if (core_ready || !rom_error.empty()) return;
    BuildState b = game_build_state();
    if (b == BUILD_FAILED) {
        rom_error = game_build_step();
        fprintf(stderr, "Game build failed: %s (log: %s)\n", rom_error.c_str(), game_build_log().c_str());
        return;
    }
    if (b != BUILD_DONE) return;
    std::string error;
    std::vector<uint8_t> code = game_code();
    game_id = hash32(code);
    if (!game_open(game, error)) { rom_error = error; return; }
    if (game.open(code.data(), (unsigned)code.size(), "build/gfx", cfg.players == 4)) {
        rom_error = "unsupported main program";
        return;
    }
    if (game.audio_load()) fprintf(stderr, "Cannot load the PCM bank\n");
    running_sw1 = dip_sw1(cfg);
    running_sw2 = dip_sw2(cfg);
    game.set_dips(running_sw1, running_sw2);
    scores_saved = load_scores();
    game.set_scores(cfg.save_scores && scores_saved.size() == 80 ? scores_saved.data() : nullptr);
    state_keep(boot_state);
    if (const char *n = getenv("NBBM_STATENAMES")) if (FILE *f = fopen(n, "w")) { state_names(f); fclose(f); }
    refresh_slots();
    running_players = cfg.players;
    core_ready = true;
    if (play_when_ready) { mode = GAME; menu_open = false; menu.clear(); }
}

/* the line under the start menu while the game is not ready */
std::string core_status()
{
    if (!rom_error.empty()) return "ROMS: " + rom_error;
    if (game_build_state() == BUILD_RUNNING) return "FIRST START: " + game_build_step();
    return "CHOOSE THE ROM FOLDER IN SETTINGS";
}

/* one player's input from the bindings of player b (keyboard and that player's gamepad) */
np_input read_player(int b, SDL_GameController *pad, const Uint8 *keys)
{
    /* with Back held, a button of a Back+button launcher key goes to the launcher, not the game */
    bool back = pad && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK);
    auto held = [&](int i) {
        int k = cfg.input.key[b][i], pb = cfg.input.pad[b][i];
        if (k > 0 && k < SDL_NUM_SCANCODES && keys[k]) return true;
        if (!pad || pb == PAD_NONE) return false;
        if (back && pb != SDL_CONTROLLER_BUTTON_BACK && hotkey_of_pad(pb | PAD_WITH_BACK) >= 0) return false;
        return pad_button_down(pad, pb);
    };
    int ax = pad ? SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX) : 0;
    int ay = pad ? SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY) : 0;
    np_input in{};
    if (held(IN_RIGHT) || ax > 16000) in.joy |= 1;
    if (held(IN_LEFT) || ax < -16000) in.joy |= 2;
    if (held(IN_DOWN) || ay > 16000) in.joy |= 4;
    if (held(IN_UP) || ay < -16000) in.joy |= 8;
    if (held(IN_JUMP)) in.joy |= 64;
    if (held(IN_ATTACK)) in.joy |= 128;
    if (held(IN_BOTH)) in.joy |= 192;
    if (held(IN_START)) in.buttons |= NP_START;
    if (held(IN_COIN)) in.buttons |= NP_COIN;
    return in;
}

/* the idle ports: nothing pressed */
void clear_ports(uint8_t *ports)
{
    ports[0] = ports[1] = ports[6] = ports[7] = 0xff;
    ports[2] |= 15;
}

/* player p's input into its port bits (active low) */
void put_player(uint8_t *ports, int p, const np_input &in)
{
    unsigned bits = in.joy;
    unsigned start = in.buttons & NP_START ? 1 : 0, coin = in.buttons & NP_COIN ? 1 : 0;
    /* as controls.h: players 1 and 2 have start and coin on port 2; players 3 and 4 start in their own port,
       and the common chute setting samples only the first two coin lines */
    if (p < 2) ports[2] &= (uint8_t)~((start | coin << 2) << p);
    else {
        bits |= start << 4;
        if (coin) ports[2] &= (uint8_t)~(1u << p);
    }
    ports[p < 2 ? p : p + 4] = (uint8_t)~bits;
}

/* the board's input ports (active low) from the bindings; idle when the players have no control */
void poll_inputs(bool active)
{
    uint8_t *ports = game.inputs();
    clear_ports(ports);
    if (coin_frames > 0) { coin_frames--; ports[2] &= (uint8_t)~4; }
    if (const char *press = getenv("NBBM_PRESS")) {
        /* test: frame:port:mask[,...] holds those active-low bits for 6 frames */
        for (const char *p = press; p && *p;) {
            unsigned long f = strtoul(p, (char **)&p, 10), port = 0, mask = 0;
            if (*p == ':') port = strtoul(p + 1, (char **)&p, 10);
            if (*p == ':') mask = strtoul(p + 1, (char **)&p, 10);
            if (frame_count >= f && frame_count < f + 6 && port < 8) ports[port] &= (uint8_t)~mask;
            p = strchr(p, ',');
            if (p) p++;
        }
    }
    if (!active) return;
    const Uint8 *keys = SDL_GetKeyboardState(nullptr);
    for (int p = 0; p < running_players; p++)
        put_player(ports, p, read_player(p, p < (int)pads.size() ? pads[(size_t)p] : nullptr, keys));
}

void open_audio()
{
    SDL_AudioSpec spec{};
    spec.freq = 48000;
    spec.channels = 2;
    spec.format = AUDIO_S16SYS;
    spec.samples = 512;
    audio = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
    if (!audio) fprintf(stderr, "Audio unavailable: %s\n", SDL_GetError());
}

/* one emulated frame of sound at the pace the frames are shown; muted in the start menu */
void play_block(std::vector<int16_t> &block, unsigned n, bool muted);
void queue_audio(double fps, bool muted, bool drop = false)
{
    static double owed = 0;
    owed += 48000.0 / fps;
    unsigned n = (unsigned)owed;
    owed -= n;
    static std::vector<int16_t> block;
    block.resize((size_t)n * 2);
    game.audio(block.data(), n);
    if (!drop) play_block(block, n, muted);
}

/* a block of n stereo frames to the audio device, at the volume */
void play_block(std::vector<int16_t> &block, unsigned n, bool muted)
{
    if (!audio) return;
    int vol = muted ? 0 : cfg.volume;
    for (auto &s : block) s = (int16_t)(s * vol / 100);
    Uint32 queued = SDL_GetQueuedAudioSize(audio);
    if (queued > 6 * n * 4) return;           /* more than six frames behind: drop this one */
    SDL_QueueAudio(audio, block.data(), (Uint32)(block.size() * sizeof(int16_t)));
    if (SDL_GetAudioDeviceStatus(audio) == SDL_AUDIO_PAUSED && queued + n * 4 >= 2 * n * 4) SDL_PauseAudioDevice(audio, 0);
}

void screenshot()
{
    std::string dir = data_dir() + "/screenshots";
    make_dirs(dir);
    time_t now = time(nullptr);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&now));
    std::string base = dir + "/nbbatman-" + stamp, path = base + ".png";
    for (int n = 2; file_exists(path) && n < 100; n++) path = base + "-" + std::to_string(n) + ".png";
    size_t len = 0;
    void *png = tdefl_write_image_to_png_file_in_memory(picture, CORE_W, CORE_H, 3, &len);
    bool ok = false;
    if (png) {
        FILE *f = fopen(path.c_str(), "wb");
        if (f) { ok = fwrite(png, 1, len, f) == len; ok = fclose(f) == 0 && ok; }
        mz_free(png);
    }
    say(ok ? "SCREENSHOT " + path.substr(path.rfind('/') + 1) : "COULD NOT SAVE THE SCREENSHOT");
}

bool set_vsync(bool on)
{
    static int state = -1;
    static bool want = false;
    if (state < 0 || on != want) {
        want = on;
        state = SDL_GL_SetSwapInterval(on ? 1 : 0) == 0 ? (on ? 1 : 0) : 0;
    }
    return state == 1;
}

/* test: NBBM_SHOT=file.bmp@frame saves the window content */
void test_shot()
{
    static const char *spec = getenv("NBBM_SHOT");
    if (!spec) return;
    const char *at = strchr(spec, '@');
    size_t want = at ? (size_t)atol(at + 1) : 60;
    if (frame_count != want) return;
    std::string path = at ? std::string(spec, (size_t)(at - spec)) : spec;
    int dw, dh;
    SDL_GL_GetDrawableSize(win, &dw, &dh);
    std::vector<uint8_t> px((size_t)dw * dh * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadPixels(0, 0, dw, dh, GL_BGRA, GL_UNSIGNED_BYTE, px.data());
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    for (int y = 0; y < dh; y++) memcpy((uint8_t *)s->pixels + (size_t)y * s->pitch, &px[(size_t)(dh - 1 - y) * dw * 4], (size_t)dw * 4);
    SDL_SaveBMP(s, path.c_str());
    SDL_FreeSurface(s);
}

/* save or load between two frames (the launcher keys, the state pages, CONTINUE) */
void do_state_action()
{
    int a = state_action;
    state_action = 0;
    if (!a || !core_ready) return;
    if (online_phase()) { say("NOT IN ONLINE PLAY"); return; }
    std::string err, slot = "SLOT " + std::to_string(cfg.state_slot);
    if (a == 3) {
        if (state_save(cfg.state_slot, picture, err)) {
            refresh_slots();
            if (menu_open && mode == GAME) { while (menu.pages.size() > 1) menu.pages.pop_back(); menu.say("SAVED TO " + slot); }
            say("SAVED TO " + slot);
        } else { say("SAVE FAILED: " + err); menu.say("SAVE FAILED: " + err, 6000); }
        return;
    }
    if (!state_load(cfg.state_slot, picture, err)) { say("LOAD FAILED: " + err); menu.say("LOAD FAILED: " + err, 6000); return; }
    running_players = game.inputs()[5] & 2 ? 2 : 4;
    running_sw1 = game.inputs()[4];
    running_sw2 = game.inputs()[5];
    scores_tainted = true;
    core_stopped = false;
    if (audio) SDL_ClearQueuedAudio(audio);
    if (mode == HOME) { mode = GAME; menu_open = false; menu.clear(); }
    else if (menu_open) close_menu();
    say("LOADED " + slot);
}

/* ---------- online play (netplay.h) --------------------------------------------------------------------------
 * The lobby (by address, up to four players) or the exchange of codes (two players) runs in the menu; when every
 * player is there each side starts a session with the addresses. After the handshake every side boots the game
 * alike: power-on state, the host's DIP switches, the default high score table. Each frame the session runs the
 * frames through the hooks below; the sound gets a fixed number of samples per frame (it drives the sound CPU),
 * so every side computes the same machine. Save states, rewind, run-ahead, fast forward and practice are off. */
struct Online {
    bool lobby = false;      /* lobby or code exchange open */
    bool code = false;       /* connecting by codes */
    bool answered = false;   /* host by code: the answer is in */
    bool host = true;
    np_lobby st{};
    size_t depth = 0;        /* menu depth below the waiting page */
    std::string edit;        /* host address while typing */
    int phase = 0;           /* session: 0 none, 1 handshake, 2 playing */
    std::vector<uint8_t> kept[NP_KEPT];
    long kept_frame[NP_KEPT] = {};
    long shown = 0;          /* frames shown in this session */
    FILE *hashlog = nullptr; /* test: NBBM_HASHLOG */
} net;
uint32_t game_id = 0;        /* the main program's hash: every side must run the same */

uint32_t hash32(const std::vector<uint8_t> &v)
{
    uint32_t h = 2166136261u;
    for (uint8_t x : v) h = (h ^ x) * 16777619u;
    return h;
}

int kept_slot(long f) { return (int)(((f % NP_KEPT) + NP_KEPT) % NP_KEPT); }

/* the game's work RAM (e000:0000, 64 KiB): the same on every side and every platform (the states themselves
   differ in layout between the Linux and the Windows game library) */
uint32_t ram_hash()
{
    uint32_t h = 2166136261u;
    for (unsigned a = 0xe0000; a < 0xf0000; a += 2) {
        unsigned w = game.peek(a);
        h = (h ^ (w & 0xff)) * 16777619u;
        h = (h ^ (w >> 8)) * 16777619u;
    }
    return h;
}

bool net_save(long frame, uint32_t *hash)
{
    int k = kept_slot(frame);
    state_keep(net.kept[k]);
    net.kept_frame[k] = frame;
    *hash = ram_hash();
    return true;
}

bool net_load(long frame)
{
    int k = kept_slot(frame);
    return net.kept_frame[k] == frame && state_put_back(net.kept[k]);
}

/* sound samples of frame f at the board's frame rate: the same on every side */
unsigned net_samples(long f)
{
    return (unsigned)(std::floor(48000.0 * (double)(f + 1) / CORE_FRAME_HZ) - std::floor(48000.0 * (double)f / CORE_FRAME_HZ));
}

bool net_advance(const np_input *in, int players, long frame, bool rerun)
{
    uint8_t *ports = game.inputs();
    clear_ports(ports);
    for (int p = 0; p < players; p++) put_player(ports, p, in[p]);
    state_normalize();
    int rc = game.frame();
    if (rc) {
        unsigned cs, ip;
        game.pc(&cs, &ip);
        fprintf(stderr, "GAME STOPPED AT %04X:%04X (STATUS %d)\n", cs, ip, rc);
        core_stopped = true;
        return false;
    }
    static std::vector<int16_t> block;
    unsigned n = net_samples(frame);
    block.resize((size_t)n * 2);
    game.audio(block.data(), n);
    if (!rerun) play_block(block, n, false);
    if (net.hashlog) {   /* the last line of a frame is the real one */
        static std::vector<uint8_t> raw;
        state_keep(raw);
        fprintf(net.hashlog, "%ld %08x %08x\n", frame, ram_hash(), hash32(raw));
        static const char *dump = getenv("NBBM_STATEDUMP");   /* test: from-to:folder, the state after each frame */
        if (dump && frame >= atol(dump) && frame <= atol(strchr(dump, '-') + 1)) {
            std::string path = std::string(strchr(dump, ':') + 1) + "/" + std::to_string(frame) + ".bin";
            if (FILE *f = fopen(path.c_str(), "wb")) { fwrite(raw.data(), 1, raw.size(), f); fclose(f); }
        }
    }
    return true;
}

void online_end(const std::string &why)
{
    if (!net.phase) return;
    np_stats s;
    netplay_stats(&s);
    fprintf(stderr, "online: %ld frames, %u rollbacks (avg %.1f, max %u frames), %ld frames run again, %u stalls, "
            "ping %.1f ms, %ld desyncs%s%s\n", s.frames, s.rollbacks, s.avg_rollback, s.max_rollback, s.rerun, s.stalls,
            s.ping_ms, s.desyncs, why.empty() ? "" : ": ", why.c_str());
    netplay_end();
    net.phase = 0;
    if (net.hashlog) { fclose(net.hashlog); net.hashlog = nullptr; }
    for (auto &k : net.kept) { k.clear(); k.shrink_to_fit(); }
    restart_game(false);
    if (!why.empty()) say("ONLINE: " + upper(why));
}

bool online_begin(const std::string &spec)
{
    np_settings mine{};
    mine.sw1 = (uint8_t)dip_sw1(cfg);
    mine.sw2 = (uint8_t)dip_sw2(cfg);
    np_hooks h{ net_save, net_load, net_advance };
    if (!netplay_begin(spec.c_str(), game_id, cfg.net_delay, &mine, &h)) {
        say("ONLINE: " + upper(netplay_error()));
        menu.say("ONLINE: " + upper(netplay_error()), 8000);
        return false;
    }
    net.phase = 1;
    net.shown = 0;
    if (const char *f = getenv("NBBM_HASHLOG")) net.hashlog = fopen(f, "w");
    mode = GAME;
    menu_open = false;
    menu.clear();
    say("ONLINE: CONNECTING");
    return true;
}

/* every side agreed: boot the game alike on every side */
void online_connected()
{
    np_settings hs;
    netplay_host_settings(&hs);
    keep_scores();
    state_put_back(boot_state);
    running_sw1 = hs.sw1;
    running_sw2 = hs.sw2;
    running_players = hs.sw2 & 2 ? 2 : 4;
    game.set_dips(running_sw1, running_sw2);
    game.set_scores(nullptr);
    game.set_stage(-1);
    scores_tainted = true;
    rewind_reset();
    core_stopped = false;
    ready_wait = -1;
    coin_frames = 0;
    for (long &f : net.kept_frame) f = -1000;
    if (audio) SDL_ClearQueuedAudio(audio);
    memset(picture, 0, sizeof picture);
    net.phase = 2;
    say("ONLINE: YOU ARE PLAYER " + std::to_string(netplay_local_player() + 1) + " OF " + std::to_string(netplay_players()));
}

/* the line for the in-game menu */
std::string online_info()
{
    np_stats s;
    netplay_stats(&s);
    char b[96];
    snprintf(b, sizeof b, "PLAYER %d OF %d, PING %.0f MS", netplay_local_player() + 1, netplay_players(), s.ping_ms);
    return b;
}

/* test: NBBM_NETPLAY_INPUT=1 plays this side's player by itself: a coin and start, then changing moves */
np_input test_input(long f)
{
    np_input in{};
    int p = netplay_local_player();
    if (f >= 1500 + p * 20 && f < 1506 + p * 20) in.buttons |= NP_COIN;
    if (f >= 1700 + p * 20 && f < 1706 + p * 20) in.buttons |= NP_START;
    if (f > 1900) {
        uint32_t r = (uint32_t)(f / 9) * 2654435761u ^ (uint32_t)p * 40503u;
        r ^= r >> 13;
        static const uint8_t moves[] = { 1, 2, 4, 8, 5, 9, 6, 10, 0, 128, 64, 129, 130 };
        in.joy = moves[r % sizeof moves];
    }
    return in;
}

/* every loop pass while the lobby is open */
void online_poll()
{
    if (!net.lobby) return;
    bool had_code = net.code && netplay_code_local();
    if (net.code) netplay_code_poll(&net.st); else netplay_lobby_poll(&net.st);
    if (const char *dir = getenv("NBBM_CODE_DIR")) {   /* test: this side's code to a file, the other's from one */
        static bool put, got;
        std::string mine = std::string(dir) + (net.host ? "/host.code" : "/answer.code");
        std::string theirs = std::string(dir) + "/answer.code";
        if (!put && netplay_code_local()) {
            if (FILE *f = fopen(mine.c_str(), "w")) { fputs(netplay_code_local(), f); fclose(f); put = true; }
        }
        if (net.host && !got)
            if (FILE *f = fopen(theirs.c_str(), "r")) {
                char b[4000];
                size_t n = fread(b, 1, sizeof b - 1, f);
                b[n] = 0;
                fclose(f);
                if (n) { got = true; netplay_code_answer(b); net.answered = true; }
            }
    }
    if (net.code && !had_code && netplay_code_local() && net.st.state == 0) {   /* the code is ready: copy it */
        SDL_SetClipboardText(netplay_code_local());
        menu.say(net.host ? "CODE COPIED. SEND IT TO THE OTHER PLAYER" : "ANSWER CODE COPIED. SEND IT TO THE HOST", 8000);
        return;
    }
    if (net.st.state == 0) return;
    net.lobby = false;
    if (net.code) netplay_code_close(); else netplay_lobby_close(false);
    pop_to(net.depth);
    if (net.st.state < 0) {
        menu.say("ONLINE: " + upper(netplay_error()), 8000);
        if (getenv("NBBM_NETCODE")) { fprintf(stderr, "online: %s\n", netplay_error()); quit = true; }
        return;
    }
    online_begin(net.st.spec);
}

void online_cancel()
{
    if (!net.lobby) return;
    if (net.code) netplay_code_close(); else netplay_lobby_close(true);
    net.lobby = false;
    pop_to(net.depth);
}

/* the host's address: typed on the keyboard (Enter keeps it, Esc or B leaves it), Ctrl+V pastes */
void online_edit_address()
{
    net.edit = cfg.net_host;
    menu.capture([](const SDL_Event *e) {
        if (e->type == SDL_CONTROLLERBUTTONDOWN) return e->cbutton.button == SDL_CONTROLLER_BUTTON_B;
        if (e->type != SDL_KEYDOWN) return false;
        SDL_Keycode k = e->key.keysym.sym;
        bool shift = e->key.keysym.mod & KMOD_SHIFT, ctrl = e->key.keysym.mod & KMOD_CTRL;
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) { cfg.net_host = trim(net.edit); save_all(); return true; }
        if (k == SDLK_ESCAPE) return true;
        if (k == SDLK_BACKSPACE) { if (!net.edit.empty()) net.edit.pop_back(); return false; }
        if (k == SDLK_v && ctrl) {
            if (char *c = SDL_GetClipboardText()) { net.edit += trim(c); SDL_free(c); }
            return false;
        }
        char c = 0;
        if (k == SDLK_COLON || (shift && (k == SDLK_PERIOD || k == SDLK_SEMICOLON))) c = ':';
        else if (k == SDLK_PERIOD || k == SDLK_KP_PERIOD) c = '.';
        else if (k >= SDLK_0 && k <= SDLK_9 && !shift) c = (char)k;
        else if (k >= SDLK_KP_1 && k <= SDLK_KP_9) c = (char)('1' + (k - SDLK_KP_1));
        else if (k == SDLK_KP_0) c = '0';
        else if (k >= SDLK_a && k <= SDLK_z) c = (char)k;
        else if (k == SDLK_MINUS && !shift) c = '-';
        if (c && net.edit.size() < 100) net.edit += c;
        return false;
    }, 120000);
}

std::string clipboard_text()
{
    std::string s;
    if (char *c = SDL_GetClipboardText()) { s = trim(c); SDL_free(c); }
    return s;
}

int online_players() { return net.host && !cfg.net_code ? cfg.net_players : 2; }

void online_start()
{
    if (!core_ready) { menu.say("THE GAME IS NOT READY YET"); return; }
    if (net.host && online_players() > 2 && cfg.players != 4) {
        menu.say("3 OR 4 PLAYERS: SET THE CABINET TO 4 PLAYERS (GAME SETTINGS)", 8000);
        return;
    }
    bool ok = net.host ? netplay_lobby_host(cfg.net_port, online_players(), game_id)
                       : !cfg.net_host.empty() && netplay_lobby_join(cfg.net_host.c_str(), cfg.net_port, game_id);
    if (!ok) {
        menu.say(cfg.net_host.empty() && !net.host ? "ENTER THE HOST'S ADDRESS FIRST" : "ONLINE: " + upper(netplay_error()), 8000);
        return;
    }
    net.lobby = true;
    net.code = false;
    net.st = np_lobby{};
    net.st.player = net.host ? 0 : -1;
    net.depth = menu.pages.size();
    menu.push(net.host ? "HOSTING" : "JOINING", []() {
        std::vector<Row> rows;
        Row pl = neoui::info("PLAYERS", "");
        pl.value = []() {
            return net.st.players ? std::to_string(net.st.joined) + " OF " + std::to_string(net.st.players) : std::string("...");
        };
        rows.push_back(pl);
        Row you = neoui::info("YOU ARE", "");
        you.value = []() { return net.st.player < 0 ? std::string("...") : "PLAYER " + std::to_string(net.st.player + 1); };
        rows.push_back(you);
        if (net.host) {
            char ip[64] = "";
            std::string addr = netplay_local_ip(ip, sizeof ip) ? std::string(ip) : std::string("THIS COMPUTER");
            if (cfg.net_port != 7000) addr += ":" + std::to_string(cfg.net_port);
            rows.push_back(neoui::info("YOUR ADDRESS", addr));
            rows.push_back(neoui::info("", "IN THE INTERNET: YOUR PUBLIC ADDRESS"));
            rows.push_back(neoui::info("", "AND UDP PORT " + std::to_string(cfg.net_port) + " FORWARDED"));
        } else rows.push_back(neoui::info("HOST", upper(cfg.net_host)));
        rows.push_back(neoui::action("CANCEL", []() { online_cancel(); }));
        return rows;
    }, [](int key, int) {
        if (key == neoui::K_BACK) { online_cancel(); return true; }
        return false;
    }, "A:OK  B:CANCEL");
}

/* by codes: the host's code first (copied when ready), the answer back; a joiner starts from the host's code */
void online_code_start()
{
    if (!core_ready) { menu.say("THE GAME IS NOT READY YET"); return; }
    bool ok;
    if (net.host) ok = netplay_code_host(cfg.net_port, game_id, cfg.net_stun.c_str());
    else {
        std::string c = clipboard_text();
        if (const char *dir = getenv("NBBM_CODE_DIR")) {   /* test: the host's code from its file */
            if (FILE *f = fopen((std::string(dir) + "/host.code").c_str(), "r")) {
                char b[4000];
                size_t n = fread(b, 1, sizeof b - 1, f);
                b[n] = 0;
                fclose(f);
                c = trim(b);
            }
        }
        if (c.rfind(NP_CODE_PREFIX, 0) != 0) { menu.say("COPY THE HOST'S CODE FIRST, THEN JOIN", 8000); return; }
        ok = netplay_code_join(cfg.net_port, game_id, cfg.net_stun.c_str(), c.c_str());
    }
    if (!ok) { menu.say("ONLINE: " + upper(netplay_error()), 8000); return; }
    net.lobby = true;
    net.code = true;
    net.answered = false;
    net.st = np_lobby{};
    net.depth = menu.pages.size();
    menu.push(net.host ? "HOSTING BY CODE" : "JOINING BY CODE", []() {
        std::vector<Row> rows;
        Row st = neoui::info("STATUS", "");
        st.value = []() -> std::string {
            if (!netplay_code_local()) return "LOOKING FOR ADDRESSES";
            if (net.st.joined > 1) return "CONNECTING";
            if (net.host && !net.answered) return "WAITING FOR THE ANSWER CODE";
            return "CONNECTING";
        };
        rows.push_back(st);
        rows.push_back(neoui::action(net.host ? "COPY YOUR CODE" : "COPY YOUR ANSWER CODE", []() {
            if (!netplay_code_local()) { menu.say("NOT READY YET"); return; }
            SDL_SetClipboardText(netplay_code_local());
            menu.say("COPIED");
        }, net.host ? "send it to the other player (chat, mail)" : "send it back to the host"));
        if (net.host)
            rows.push_back(neoui::action("PASTE ANSWER CODE", []() {
                std::string c = clipboard_text();
                if (c.rfind(NP_CODE_PREFIX, 0) != 0 || (netplay_code_local() && c == netplay_code_local())) {
                    menu.say("COPY THE OTHER PLAYER'S ANSWER CODE FIRST", 8000);
                    return;
                }
                if (!netplay_code_answer(c.c_str())) { menu.say("ONLINE: " + upper(netplay_error()), 8000); return; }
                net.answered = true;
                menu.say("CONNECTING");
            }, "take the other player's answer code from the clipboard"));
        rows.push_back(neoui::info("", "THE GAME STARTS WHEN BOTH ARE CONNECTED"));
        rows.push_back(neoui::action("CANCEL", []() { online_cancel(); }));
        return rows;
    }, [](int key, int) {
        if (key == neoui::K_BACK) { online_cancel(); return true; }
        return false;
    }, "A:OK  B:CANCEL");
}

void online_page()
{
    menu.push("PLAY ONLINE", []() {
        std::vector<Row> rows;
        rows.push_back(neoui::choice("ROLE", { "HOST", "JOIN" }, []() { return net.host ? 0 : 1; },
                                     [](int v) { net.host = v == 0; },
                                     "host: the others join you. join: the host's address or code"));
        rows.push_back(neoui::choice("CONNECT BY", { "ADDRESS", "CODE" }, []() { return cfg.net_code ? 1 : 0; },
                                     [](int v) { cfg.net_code = v != 0; dirty = true; },
                                     "address: up to 4 players, home network or forwarded port. code: 2 players over the internet"));
        if (net.host && !cfg.net_code)
            rows.push_back(neoui::choice("PLAYERS", { "2", "3", "4" }, []() { return cfg.net_players - 2; },
                                         [](int v) { cfg.net_players = v + 2; dirty = true; },
                                         "3 and 4 players need the 4-player cabinet (game settings)"));
        if (!net.host && !cfg.net_code) {
            Row a = neoui::action("HOST ADDRESS", []() { online_edit_address(); },
                                  "A: type it (Enter keeps it, Ctrl+V pastes). Port 7000 unless given as :port");
            a.value = []() {
                if (menu.capturing()) return upper(net.edit) + "_";
                return cfg.net_host.empty() ? std::string("NOT SET") : upper(cfg.net_host);
            };
            rows.push_back(a);
            rows.push_back(neoui::action("PASTE ADDRESS", []() {
                std::string s = clipboard_text();
                if (!s.empty() && s.size() < 100) { cfg.net_host = s; dirty = true; menu.say("ADDRESS PASTED"); }
                else menu.say("NO ADDRESS IN THE CLIPBOARD");
            }, "take the host's address from the clipboard"));
        }
        rows.push_back(neoui::number("PORT", []() { return std::to_string(cfg.net_port); }, [](int d) {
            cfg.net_port = std::clamp(cfg.net_port + d, 1024, 65535);
            dirty = true;
        }, "UDP port of this computer (7000)"));
        rows.push_back(neoui::number("INPUT DELAY", []() { return std::to_string(cfg.net_delay) + " FRAMES"; }, [](int d) {
            cfg.net_delay = std::clamp(cfg.net_delay + d, 0, 8);
            dirty = true;
        }, "more delay: fewer rollbacks on long distances (2)"));
        if (cfg.net_code)
            rows.push_back(neoui::action(net.host ? "HOST GAME" : "JOIN WITH COPIED CODE", []() { save_all(); online_code_start(); },
                                         net.host ? "makes a code for the other player; you play with your game settings"
                                                  : "copy the host's code first; you play with the host's game settings"));
        else
            rows.push_back(neoui::action(net.host ? "HOST GAME" : "JOIN GAME", []() { save_all(); online_start(); },
                                         "everyone plays with the host's game settings; your gamepad and player 1 keys"));
        return rows;
    });
}

int online_phase() { return net.phase; }
bool online_test() { return getenv("NBBM_NETPLAY") || getenv("NBBM_NETCODE"); }
std::string online_status() { return online_info(); }
void online_leave() { online_end(""); say("ONLINE GAME LEFT"); }

bool rewind_held(const Uint8 *keys) { return hot_held(HK_REWIND, keys); }

/* test: NBBM_STATE_TEST=frame checks that a state put back replays the same frames, that a file round trip
   restores them, and that rewind walks back through the recorded frames; prints the result and quits */
uint64_t state_hash(bool with_picture)
{
    std::vector<uint8_t> raw;
    state_keep(raw);
    uint64_t h = 1469598103934665603ull;
    for (uint8_t x : raw) h = (h ^ x) * 1099511628211ull;
    if (with_picture) for (uint8_t x : picture) h = (h ^ x) * 1099511628211ull;
    return h;
}
void state_test()
{
    const int N = 300;
    std::vector<uint8_t> start;
    state_keep(start);
    int16_t sink[2048 * 2];
    auto frame = [&]() { game.frame(); game.render(picture); game.audio(sink, 800); };
    std::vector<uint64_t> a, b, c, states;
    for (int i = 0; i < N; i++) { frame(); a.push_back(state_hash(true)); states.push_back(state_hash(false)); }
    state_put_back(start);
    for (int i = 0; i < N; i++) { frame(); b.push_back(state_hash(true)); }
    int same = 0;
    for (int i = 0; i < N; i++) same += a[(size_t)i] == b[(size_t)i];
    fprintf(stderr, "state test: replay after put back %d/%d frames identical\n", same, N);

    state_put_back(start);
    std::string err;
    bool saved = state_save(STATE_SLOTS, picture, err);
    for (int i = 0; i < 50; i++) frame();
    bool loaded = saved && state_load(STATE_SLOTS, picture, err);
    if (loaded) for (int i = 0; i < N; i++) { frame(); c.push_back(state_hash(true)); }
    same = 0;
    for (size_t i = 0; i < c.size(); i++) same += a[i] == c[i];
    fprintf(stderr, "state test: file save %s, load %s, %d/%d frames identical %s\n", saved ? "ok" : "failed",
            loaded ? "ok" : "failed", same, N, err.c_str());
    remove(state_slot_path(STATE_SLOTS).c_str());

    state_put_back(start);
    rewind_reset();
    for (int i = 0; i < N; i++) { frame(); rewind_record(); }
    int back = 0, match = 0;
    size_t kept = rewind_bytes();
    for (int i = N - 2; i >= 0 && rewind_step(); i--) { back++; match += state_hash(false) == states[(size_t)i]; }
    fprintf(stderr, "state test: rewind %d frames back, %d states match, %.1f KB for %d frames, state %zu bytes\n",
            back, match, kept / 1024.0, N, state_bytes());
}

/* a pressed launcher key (keyboard or gamepad); rewind and fast forward are held and read every frame */
void hotkey_action(int h)
{
    switch (h) {
    case HK_FULLSCREEN: set_fullscreen(!is_fullscreen()); return;
    case HK_SCREENSHOT: if (core_ready) screenshot_pending = true; return;
    default: break;
    }
    if (mode != GAME) return;
    if (h == HK_MENU) { if (menu_open) close_menu(); else open_game_menu(); return; }
    if (menu_open) return;
    if (h == HK_SAVE) state_action = 3;
    else if (h == HK_LOAD) state_action = 4;
    else if (h == HK_SLOT_PREV || h == HK_SLOT_NEXT) {
        cfg.state_slot = (cfg.state_slot - 1 + (h == HK_SLOT_NEXT ? 1 : -1) + STATE_SLOTS) % STATE_SLOTS + 1;
        dirty = true;
        refresh_slots();
        say("STATE SLOT " + std::to_string(cfg.state_slot) + ": " + slot_desc[(size_t)cfg.state_slot]);
    }
}

/* gamepad launcher keys: a press is the frame a binding goes down (on any gamepad) */
void poll_pad_hotkeys()
{
    static bool was[8][HK_COUNT];
    for (size_t n = 0; n < pads.size() && n < 8; n++)
        for (int h = 0; h < HK_COUNT; h++) {
            bool down = hot_pad_down(pads[n], cfg.hotkeys.pad[h]);
            bool press = down && !was[n][h];
            was[n][h] = down;
            if (press && h != HK_REWIND && h != HK_FAST_FORWARD && !(menu_open && menu.capturing())) hotkey_action(h);
        }
}

void handle_event(const SDL_Event &e)
{
    ImGui_ImplSDL2_ProcessEvent(&e);
    switch (e.type) {
    case SDL_QUIT: if (!update_installing) quit = true; return;
    case SDL_CONTROLLERDEVICEADDED:
        if (SDL_GameController *c = SDL_GameControllerOpen(e.cdevice.which)) {
            for (auto &p : pads) if (!p) { p = c; return; }
            pads.push_back(c);
        }
        return;
    case SDL_CONTROLLERDEVICEREMOVED:
        for (auto &p : pads)
            if (p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) == e.cdevice.which) {
                SDL_GameControllerClose(p);
                p = nullptr;
            }
        return;
    default: break;
    }
    if (menu_open && menu.capturing()) { menu.key_event(&e); return; }
    if (e.type == SDL_CONTROLLERBUTTONDOWN && mode == GAME) {
        /* the other gamepad launcher keys are polled each frame (poll_pad_hotkeys) */
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) { if (menu_open) close_menu(); else open_game_menu(); }
        return;
    }
    if (e.type != SDL_KEYDOWN) return;
    SDL_Scancode sc = e.key.keysym.scancode;
    int h = e.key.repeat ? -1 : hotkey_of_key(sc);
    if (h == HK_FULLSCREEN || h == HK_SCREENSHOT) { hotkey_action(h); return; }
    if (mode == GAME && !menu_open) {
        if (e.key.repeat) return;
        if (sc == SDL_SCANCODE_ESCAPE) open_game_menu();
        else if (h >= 0) hotkey_action(h);
        return;
    }
    if (mode == GAME && h == HK_MENU) { close_menu(); return; }
    if (menu_open) menu.key_event(&e);
}

} // namespace

int main(int argc, char **argv)
{
    /* Linux: a portable AppImage's data and cache follow its HOME. Windows: everything lives in user/ next
       to the program (frontend/platform.c). */
    plat_init();
#ifdef _WIN32
    SDL_SetMainReady();
#endif
    bool play = false;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--play")) play = true;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    cfg = load_settings();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    win = SDL_CreateWindow("Ninja Baseball Bat Man", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           CORE_W * cfg.window_scale, CORE_H * cfg.window_scale,
                           SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                           (cfg.fullscreen && !cfg.exclusive_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    if (cfg.fullscreen) set_fullscreen(true);
    glctx = SDL_GL_CreateContext(win);
    if (!glctx) { fprintf(stderr, "OpenGL 3.3: %s\n", SDL_GetError()); return 1; }
    SDL_GL_MakeCurrent(win, glctx);
    if (!gl_load()) { fprintf(stderr, "OpenGL 3.3: framebuffer functions missing\n"); return 1; }
    GLint samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    window_multisampled = samples > 0;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    neoui::load_font(exe_dir());
    ImGui_ImplSDL2_InitForOpenGL(win, glctx);
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplOpenGL3_Init("#version 330");
    apply_shader_settings();
    open_audio();
    if (!cfg.rom_dir.empty()) start_core();
    if (const char *t = getenv("NBBM_SHADER_CHECK")) { shader_check(atoi(t) > 0 ? atoi(t) : 1); return 0; }

    play_when_ready = play;
    home_page();
    if (cfg.auto_check_updates) start_update(false);

    Uint64 freq = SDL_GetPerformanceFrequency(), due = SDL_GetPerformanceCounter();
    unsigned swaps = 0;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) handle_event(e);
        if (quit) break;
        poll_core();
        online_poll();
        poll_update();
        if (auto_install_pending && cfg.auto_check_updates && cfg.auto_install_updates && !update_job)
            start_update(true, true);
        if (const char *role = getenv("NBBM_NETCODE")) {
            /* test: host or join by code as soon as the game is ready (codes through NBBM_CODE_DIR) */
            static bool started = false;
            if (!started && core_ready) {
                started = true;
                net.host = !strcmp(role, "host");
                if (const char *stun = getenv("NBBM_STUN")) cfg.net_stun = stun;
                if (!net.host) {   /* wait for the host's code */
                    std::string hc = std::string(getenv("NBBM_CODE_DIR")) + "/host.code";
                    for (int i = 0; i < 600 && !file_exists(hc); i++) SDL_Delay(100);
                    SDL_Delay(200);
                }
                online_code_start();
                if (!net.lobby) { fprintf(stderr, "online: %s\n", netplay_error()); quit = true; break; }
            }
        }
        if (const char *spec = getenv("NBBM_NETPLAY")) {
            /* test: start a session with these addresses as soon as the game is ready */
            static bool started = false;
            if (!started && core_ready) { started = true; if (!online_begin(spec)) { quit = true; break; } }
        }
        if (net.phase == 1) {
            int r = netplay_connect();
            if (r > 0) online_connected();
            else if (r < 0) {
                std::string why = netplay_error();
                online_end(why);
                if (online_test()) { fprintf(stderr, "online: %s\n", why.c_str()); quit = true; break; }
            }
        }
        if (mode == HOME && menu.empty()) home_page();
        if (mode == HOME && dirty && !menu.capturing() && pending_preset.empty()) { store_shader(); save_all(); }
        int rate = net.phase ? RATE_ORIGINAL : frame_rate_mode();   /* online: the board's rate on every side */
        bool vsync = set_vsync(rate == RATE_60);
        double hz = refresh_hz() > 0 ? refresh_hz() : 60.0;
        int per = vsync ? std::max(1, (int)std::lround(hz / 60.0)) : 1;   /* swaps per emulated frame */
        double fps = vsync ? hz / per : CORE_FRAME_HZ;
        bool paused = mode == GAME && menu_open;
        bool run = core_ready && !core_stopped && !paused && swaps % (unsigned)per == 0;
        bool playing = mode == GAME && !menu_open;
        if (const char *t = getenv("NBBM_KEYS")) {
            /* test: frame:scancode[,...] presses and releases that key at that frame */
            for (const char *q = t; q && *q;) {
                unsigned long f = strtoul(q, (char **)&q, 10), sc = 0;
                if (*q == ':') sc = strtoul(q + 1, (char **)&q, 10);
                if (frame_count == f && sc > 0 && sc < SDL_NUM_SCANCODES) {
                    SDL_Event k{};
                    k.type = SDL_KEYDOWN;
                    k.key.keysym.scancode = (SDL_Scancode)sc;
                    k.key.keysym.sym = SDL_GetKeyFromScancode((SDL_Scancode)sc);
                    handle_event(k);
                }
                q = strchr(q, ',');
                if (q) q++;
            }
        }
        poll_pad_hotkeys();
        if (core_ready && !net.phase) poll_inputs(playing);
        do_state_action();
        if (const char *t = getenv("NBBM_PRACTICE")) {
            /* test: frame:stage starts practice as the menu does */
            static bool done = false;
            unsigned long f = strtoul(t, nullptr, 10);
            const char *c = strchr(t, ':');
            if (!done && core_ready && frame_count >= f && c) { done = true; practice_start(atoi(c + 1) - 1); }
        }
        if (const char *t = getenv("NBBM_STATE_TEST"))
            if (core_ready && frame_count >= (size_t)atol(t)) { state_test(); quit = true; break; }
        const Uint8 *keys = SDL_GetKeyboardState(nullptr);
        rewinding = playing && !net.phase && cfg.rewind && rewind_held(keys);
        fast_forward = playing && !net.phase && !rewinding && hot_held(HK_FAST_FORWARD, keys);
        status_line = rewinding ? "<< REWIND" : fast_forward ? ">> FAST FORWARD" : "";
        if (net.phase == 2) {
            /* online: this side's player from the player 1 bindings and the first gamepad; the game goes on while
               the menu is open */
            np_input in{};
            if (playing) in = read_player(0, pads.empty() ? nullptr : pads[0], keys);
            if (getenv("NBBM_NETPLAY_INPUT")) in = test_input(net.shown);
            int shown = netplay_frame(&in, true);
            if (shown < 0) {
                std::string why = netplay_error();
                online_end(why.empty() ? "the session ended" : why);
                if (online_test()) quit = true;
            } else if (shown > 0) {
                net.shown += shown;
                game.render(picture);
                if (const char *t = getenv("NBBM_NETPLAY_FRAMES"))
                    if (net.shown >= atol(t)) { online_end(""); quit = true; }
            }
        } else if (run && rewinding) {
            /* back one frame; its picture comes from running that frame and putting the state back */
            static std::vector<uint8_t> spec;
            if (rewind_step()) {
                scores_tainted = true;
                state_keep(spec);
                if (!game.frame()) game.render(picture);
                state_put_back(spec);
            } else status_line = "<< REWIND: NOTHING LEFT";
        } else if (run) {
            int frames = fast_forward ? 4 : 1;
            for (int i = 0; i < frames && !core_stopped; i++) {
                int rc = game.frame();
                if (rc) {
                    unsigned cs, ip;
                    game.pc(&cs, &ip);
                    char b[96];
                    snprintf(b, sizeof b, "GAME STOPPED AT %04X:%04X (STATUS %d)", cs, ip, rc);
                    fprintf(stderr, "%s\n", b);
                    say(b);
                    core_stopped = true;
                    break;
                }
                queue_audio(fps, mode == HOME, i > 0);
                if (cfg.rewind && mode == GAME) rewind_record();
                if (ready_state.empty()) {
                    /* about 400 frames after the score setup the title runs and takes coins */
                    uint8_t t[80];
                    if (ready_wait < 0 && game.scores(t)) ready_wait = 400;
                    if (ready_wait > 0 && --ready_wait == 0) {
                        state_keep(ready_state);
                        ready_sw1 = running_sw1;
                        ready_sw2 = running_sw2;
                        ready_wait = -1;
                    }
                }
            }
            int ahead = playing && !fast_forward ? cfg.run_ahead : 0;
            if (!core_stopped && ahead) {
                /* run-ahead: show the picture of a later frame with the same inputs, then put the state back */
                static std::vector<uint8_t> spec;
                state_keep(spec);
                int rc = 0;
                for (int k = 0; k < ahead && !rc; k++) rc = game.frame();
                if (!rc) game.render(picture);
                state_put_back(spec);
            } else if (!core_stopped) game.render(picture);
        }
        if (core_ready && frame_count % 120 == 0) keep_scores();
        if (screenshot_pending) { screenshot_pending = false; screenshot(); }
        draw_picture(core_ready, fps);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        if (menu_open) { menu.poll(pads); load_pending_preset(); }
        if (menu_open && !menu.empty()) draw_menu();
        if (!menu_open || mode == GAME) draw_toast();
        if (!menu_open) draw_status();
        if (const char *keys = getenv("NBBM_MENU_KEYS")) {
            /* test: at frame NBBM_MENU_AT (default 30) open the in-game menu when playing, then play the menu keys
               (1 up, 2 down, 3 left, 4 right, 5 ok, 6 back) */
            const char *at = getenv("NBBM_MENU_AT");
            if (frame_count == (at ? (size_t)atol(at) : 30)) {
                if (mode == GAME && !menu_open) open_game_menu();
                for (const char *c = keys; *c; c++) if (*c >= '1' && *c <= '9') menu.input(*c - '0');
            }
        }
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        test_shot();
        SDL_GL_SwapWindow(win);
        SDL_ShowCursor(is_fullscreen() ? SDL_DISABLE : SDL_ENABLE);
        frame_count++;
        swaps++;
        if (const char *q = getenv("NBBM_QUIT_AT")) if (frame_count >= (size_t)atol(q)) quit = true;
        if (!vsync) {
            /* online: the side that runs ahead of the others waits a little longer */
            double slow = net.phase == 2 && netplay_frames_ahead() > 0.75f ? 1.02 : 1.0;
            due += (Uint64)(freq / fps * slow);
            Uint64 now = SDL_GetPerformanceCounter();
            if (now > due + freq / 10) due = now;   /* far behind (hang, sleep): start over */
            while ((now = SDL_GetPerformanceCounter()) < due) {
                Uint64 left = (due - now) * 1000 / freq;
                if (left > 2) SDL_Delay((Uint32)(left - 1));
            }
        }
    }
    if (dirty || mode == GAME) { store_shader(); save_all(); }
    keep_scores();
    free_chain();
    if (audio) SDL_CloseAudioDevice(audio);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(glctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
