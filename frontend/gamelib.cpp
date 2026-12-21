/* Building and opening the game library (see gamelib.h). */
#include "gamelib.h"
#include "platform.h"
#include "romset.h"
#include "savestate.h"
#include "settings.h"

#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>

#ifdef NBBM_WITH_FM
extern "C" {
void fm_reset(unsigned hz, unsigned master);
unsigned fm_write(unsigned reg, unsigned data);
unsigned fm_tick(int *out);
}
#endif

#ifndef NBBM_VERSION
#define NBBM_VERSION "dev"
#endif

namespace nbbm {

namespace {

std::atomic<int> state{ BUILD_IDLE };
std::mutex mx;
std::string step, game_dir;

void set_step(const std::string &s) { std::lock_guard<std::mutex> lk(mx); step = s; }

#ifdef _WIN32
const char *const LIB = "game.dll";
#else
const char *const LIB = "libgame.so";
#endif

/* the translator: next to the program in an AppImage, install or Windows folder, else the source tree of a
   development build */
std::string translator_dir()
{
    const std::string e = exe_dir();
    for (const std::string &c : { e + "/translator", e + "/../share/nbbm-launcher/translator", e + "/../.." })
        if (file_exists(c + "/translate.py") && file_exists(c + "/frontend/core.c")) return c;
    return "";
}

/* MAME's leagueman opcode table (BSD-3-Clause), bundled with the translator or next to the source tree */
std::string table_file(const std::string &tdir)
{
    if (const char *e = getenv("NBBM_TABLE")) return e;
    for (const std::string &c : { tdir + "/irem_cpu.cpp", tdir + "/../irem_cpu.cpp" })
        if (file_exists(c)) return c;
    return "";
}

std::string read_file(const std::string &p);

/* runs argv (no shell) in the game folder, the working folder of the build; its output is appended to the log.
   True on exit status 0. */
bool run(const std::vector<std::string> &args)
{
    std::string line = "$";
    std::vector<const char *> argv;
    for (auto &a : args) { line += " " + a; argv.push_back(a.c_str()); }
    argv.push_back(nullptr);
    const std::string out = game_dir + "/build/step.log";
    plat_proc *p = plat_spawn(argv.data(), out.c_str(), PLAT_NO_WINDOW);
    int code = -1;
    if (p) { if (!plat_wait(p, &code)) code = -1; plat_free(p); }
    std::string text = line + "\n" + read_file(out);
    if (!p) text += std::string("cannot start: ") + plat_spawn_error() + "\n";
    remove(out.c_str());
    if (FILE *log = fopen(game_build_log().c_str(), "ab")) { fwrite(text.data(), 1, text.size(), log); fclose(log); }
    return code == 0;
}

/* the programs the build runs: bundled with the Windows launcher, from the system on Linux */
std::string python_exe()
{
#ifdef _WIN32
    return exe_dir() + "/python/python.exe";
#else
    return "python3";
#endif
}

std::string compiler()
{
#ifdef _WIN32
    return exe_dir() + "/tcc/tcc.exe";
#else
    return "cc";
#endif
}

bool tool_present(const std::string &name)
{
#ifdef _WIN32
    return file_exists(name);
#else
    std::string cmd = "command -v " + name + " >/dev/null 2>&1";
    return system(cmd.c_str()) == 0;
#endif
}

std::string read_file(const std::string &p)
{
    std::string s;
    if (FILE *f = fopen(p.c_str(), "rb")) {
        char b[4096];
        size_t n;
        while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
        fclose(f);
    }
    return s;
}

/* everything that decides the library's content: launcher version, ROM folder, and the translator and runtime
   files it is built from (a changed file rebuilds the game) */
std::string stamp_text(const std::string &rom_dir, const std::string &tdir)
{
    uint64_t h = 1469598103934665603ull;
    std::vector<std::string> files = { "cpu.h", "board.h", "v35.h", "replay.h", "pcm.h", "audio.c", "frontend/core.c",
                                       "frontend/core.h" };
    if (DIR *d = opendir(tdir.c_str())) {
        while (dirent *e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 3 && n.compare(n.size() - 3, 3, ".py") == 0) files.push_back(n);
        }
        closedir(d);
    }
    std::sort(files.begin(), files.end());
    for (auto &f : files) {
        std::string c = f + "\n" + read_file(tdir + "/" + f);
        for (unsigned char x : c) h = (h ^ x) * 1099511628211ull;
    }
    char b[32];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
    return std::string(NBBM_VERSION) + "\n" + rom_dir + "\n" + b + "\n";
}

void build(std::string rom_dir, std::string tdir, std::string table)
{
    auto fail = [](const std::string &why) { set_step(why); state = BUILD_FAILED; };
    remove(game_build_log().c_str());
    set_step("COLLECTING THE ROM FILES");
    std::string e = write_romset(rom_dir, game_dir + "/nbbatman.zip");
    if (!e.empty()) return fail(e);
    /* the environment is inherited by the programs started here. A bundled Capstone binding (AppImage) comes
       before the system's; the Windows Python reads its module path from its ._pth file instead. */
    plat_setenv("PYTHONDONTWRITEBYTECODE", "1");
#ifndef _WIN32
    if (file_exists(tdir + "/../python/capstone")) {
        const char *old = getenv("PYTHONPATH");
        plat_setenv("PYTHONPATH", (tdir + "/../python" + (old && *old ? std::string(":") + old : "")).c_str());
    }
#endif
    const std::string py = python_exe();
    set_step("TRANSLATING THE MAIN PROGRAM");
    if (!run({ py, tdir + "/translate.py", "nbbatman.zip" })) return fail("translating the main program failed (see the log)");
    set_step("TRANSLATING THE SOUND PROGRAM");
    if (!run({ py, tdir + "/translate.py", "nbbatman.zip", table }))
        return fail("translating the sound program failed (see the log)");
    set_step("EXTRACTING THE SAMPLES");
    if (!run({ py, tdir + "/samples.py", "nbbatman.zip" })) return fail("extracting the samples failed (see the log)");
    remove((game_dir + "/nbbatman.zip").c_str());
    std::vector<std::string> cc = { compiler(), "-std=c11", "-w", "-DWITH_SOUND", "-DWITH_PCM" };
#ifdef NBBM_WITH_FM
    cc.push_back("-DWITH_FM");
#endif
    cc.insert(cc.end(), { "-I" + tdir, "-I.", tdir + "/frontend/core.c", "build/sound.c", tdir + "/audio.c" });
    const std::string lib = std::string("build/") + LIB;
#ifdef _WIN32
    /* TinyCC: one relocatable object first, whose symbol table save states read (savestate.cpp), then the DLL
       with every global exported */
    set_step("COMPILING");
    cc.insert(cc.begin() + 1, { "-r", "-DNBBM_FM_IMPORT" });
    cc.insert(cc.end(), { "-o", "build/game.o" });
    if (!run(cc)) return fail("compiling failed (see the log)");
    if (!run({ compiler(), "-shared", "-rdynamic", "build/game.o", "-o", lib + ".tmp" }))
        return fail("linking failed (see the log)");
#else
    /* -O0: the translated main program is one large dispatch function; optimizing it takes minutes, and the
       unoptimized game still runs several times faster than the board */
    set_step("COMPILING (ABOUT 15 SECONDS)");
    cc.insert(cc.begin() + 1, { "-O0", "-fPIC", "-shared" });
    cc.insert(cc.end(), { "-o", lib + ".tmp" });
    if (!run(cc)) return fail("compiling failed (see the log)");
#endif
    if (plat_rename((lib + ".tmp").c_str(), lib.c_str())) return fail("cannot write " + lib);
    if (FILE *f = fopen((game_dir + "/build/stamp").c_str(), "wb")) { fputs(stamp_text(rom_dir, tdir).c_str(), f); fclose(f); }
    set_step("READY");
    state = BUILD_DONE;
}

} // namespace

std::string game_build_log() { return cache_dir() + "/translate.log"; }

void game_build_start(const std::string &rom_dir)
{
    if (state == BUILD_RUNNING) return;
    game_dir = cache_dir() + "/game";
    if (!make_dirs(game_dir + "/build") || chdir(game_dir.c_str())) {
        set_step("cannot create " + game_dir);
        state = BUILD_FAILED;
        return;
    }
    std::string tdir = translator_dir(), table = table_file(tdir);
    if (!tdir.empty() && file_exists(game_dir + "/build/" + LIB) &&
        read_file(game_dir + "/build/stamp") == stamp_text(rom_dir, tdir)) {
        state = BUILD_DONE;
        return;
    }
    std::string missing = tdir.empty() ? "the translator files" : table.empty() ? "irem_cpu.cpp (the sound opcode table)"
                        : !tool_present(python_exe()) ? python_exe() : !tool_present(compiler()) ? "a C compiler (" + compiler() + ")" : "";
    if (!missing.empty()) {
        set_step("needs " + missing);
        state = BUILD_FAILED;
        return;
    }
    state = BUILD_RUNNING;
    std::thread(build, rom_dir, tdir, table).detach();
}

BuildState game_build_state() { return (BuildState)state.load(); }
std::string game_build_step() { std::lock_guard<std::mutex> lk(mx); return step; }

std::vector<uint8_t> game_code()
{
    std::string s = read_file(game_dir + "/build/rom");
    return std::vector<uint8_t>(s.begin(), s.end());
}

bool game_open(GameApi &api, std::string &error)
{
    const std::string path = game_dir + "/build/" + LIB;
    void *h = plat_dlopen(path.c_str());
    if (!h) { error = plat_dlerror(); return false; }
#define SYM(field, name) api.field = reinterpret_cast<decltype(api.field)>(plat_dlsym(h, name))
    SYM(open, "core_open");
    SYM(frame, "core_frame");
    SYM(render, "core_render");
    SYM(inputs, "core_inputs");
    SYM(pc, "core_pc");
    SYM(audio_load, "core_audio_load");
    SYM(audio, "core_audio");
    SYM(set_dips, "core_set_dips");
    SYM(set_scores, "core_set_scores");
    SYM(scores, "core_scores");
    SYM(set_stage, "core_set_stage");
    SYM(peek, "core_peek");
#undef SYM
    if (!api.open || !api.frame || !api.render || !api.inputs || !api.pc || !api.audio_load || !api.audio ||
        !api.set_dips || !api.set_scores || !api.scores || !api.set_stage || !api.peek) {
        error = std::string(LIB) + " lacks the core functions";
        return false;
    }
#if defined(_WIN32) && defined(NBBM_WITH_FM)
    auto set_fm = reinterpret_cast<void (*)(void (*)(unsigned, unsigned), unsigned (*)(unsigned, unsigned),
                                            unsigned (*)(int *))>(plat_dlsym(h, "core_set_fm"));
    if (!set_fm) { error = "game.dll lacks core_set_fm"; return false; }
    set_fm(fm_reset, fm_write, fm_tick);
#endif
    return state_attach(h, path, error);
}

} // namespace nbbm
