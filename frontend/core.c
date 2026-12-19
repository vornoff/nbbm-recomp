/* The translated program and the board in one translation unit, as the viewer builds it, with the
 * command line main() of cpu.h renamed so the launcher supplies its own. */
#define main m92_cli_main
#include "build/main.c"
#undef main
#include "frontend/core.h"

int audio_load(void);
void audio_render(int16_t *out, unsigned count);
int playback_run(int reset, int command);

static char gfx_file[1024];

/* Windows: a DLL cannot link to the launcher's FM synthesis (fm.cpp lives in the launcher); the launcher hands
   the three functions over before core_open. The pointers are no machine state (leading underscore). */
#ifdef NBBM_FM_IMPORT
static void (*_fm_reset)(unsigned, unsigned);
static unsigned (*_fm_write)(unsigned, unsigned);
static unsigned (*_fm_tick)(int *);
void fm_reset(unsigned hz, unsigned master) { _fm_reset(hz, master); }
unsigned fm_write(unsigned reg, unsigned data) { return _fm_write(reg, data); }
unsigned fm_tick(int *out) { return _fm_tick(out); }
void core_set_fm(void (*reset)(unsigned, unsigned), unsigned (*write)(unsigned, unsigned), unsigned (*tick)(int *))
{
    _fm_reset = reset;
    _fm_write = write;
    _fm_tick = tick;
}
#endif

/* An exported variable in the initialized data, so save states can locate that section in a Windows DLL
   (frontend/savestate.cpp); constant. */
int core_data_anchor = 1;

/* Launcher hooks (frontend/core.h). Evidence: analysis/rea-evidence.md and analysis/verify-cabinet.c (DIP
   decoding at 0000:0478, score defaults copied by 0000:fbf2 and checked at 0000:2e44, the initial stage word
   SS:2546 stored at 0000:3078 and read after 0000:307f). score_ready and stage_override belong to the
   machine state; the table to put back does not (a leading underscore keeps it out of save states). */
enum { SCORE_RAM = 0x25d4, SCORE_ROM = 0xfb8f, SCORE_BYTES = 80 };
static uint8_t _score_table[SCORE_BYTES];
static int _score_have;
static int score_ready;
static int stage_override = -1;

void core_set_dips(unsigned sw1, unsigned sw2) { board_inputs[4] = (uint8_t)sw1; board_inputs[5] = (uint8_t)sw2; }
void core_set_scores(const uint8_t *table)
{
    _score_have = table != NULL;
    if (table) memcpy(_score_table, table, SCORE_BYTES);
}
int core_scores(uint8_t *table)
{
    if (!score_ready) return 0;
    memcpy(table, board_ram + SCORE_RAM, SCORE_BYTES);
    return memcmp(table, rom + SCORE_ROM, SCORE_BYTES) ? 1 : 2;
}
unsigned core_peek(unsigned address) { return rd(address & 0xfffff, 2); }
void core_set_stage(int index) { stage_override = index >= 0 && index <= 6 ? index : -1; }

static void hooks(void)
{
    if (r.ss != 0xe000) return;
    if (r.ip == 0x2e44) {
        /* the defaults were copied just before: put the saved table in only over an untouched copy */
        if (_score_have && !memcmp(board_ram + SCORE_RAM, rom + SCORE_ROM, SCORE_BYTES))
            memcpy(board_ram + SCORE_RAM, _score_table, SCORE_BYTES);
        score_ready = 1;
    } else if (r.ip == 0x307f && stage_override >= 0) {
        /* after the game stored stage 0 at 3078: replace the starting stage once */
        wr(0xe2546, (unsigned)stage_override, 2);
        stage_override = -1;
    }
}

int core_open(const uint8_t *code, unsigned size, const char *gfx_path, int four_players)
{
    if (size != sizeof rom || code[0x7fff0] != 0xea) return -1;
    memcpy(rom, code, sizeof rom);
    snprintf(gfx_file, sizeof gfx_file, "%s", gfx_path);
    r.cs = board_word(rom + 0x7fff3);
    r.ip = board_word(rom + 0x7fff1);
    /* Cabinet mode is latched at boot (controls.h). */
    if (four_players) board_inputs[5] &= ~2;
    /* Load the sound program now: both V35 copies load it on their first run, and a state put back after
       that run (run-ahead, rewind) must not find their ROM empty again. The reset is the one the main program
       does itself when it starts the sound CPU. */
    sound_run(1, -1);
    return 0;
}

int core_frame(void)
{
    unsigned frame = board_frames;
    while (board_frames == frame) {
        if (board_ports[0xc0] && steps % 8 == 0 && sound_run(0, -1)) return 4;
        int vector = tick(1);
        if (vector >= 0) interrupt(vector);
        if (!r.cs) hooks();
        int rc = dispatch();
        if (rc) return rc;
        ++steps;
    }
    return 0;
}

int core_render(uint8_t *rgb24) { return board_render(gfx_file, rgb24); }
uint8_t *core_inputs(void) { return board_inputs; }
void core_pc(unsigned *cs, unsigned *ip) { *cs = r.cs; *ip = r.ip; }
int core_audio_load(void)
{
    if (audio_load()) return -1;
    /* the playback copy's program, for the same reason as in core_open; it stays idle until the main
       program resets the sound CPU */
    return playback_run(1, -1) ? -1 : 0;
}
void core_audio(int16_t *stereo, unsigned frames) { audio_render(stereo, frames); }
