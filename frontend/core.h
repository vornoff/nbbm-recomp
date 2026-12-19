/* The game library's interface (libgame.so, built on the player's machine by frontend/gamelib.cpp): the
 * statically translated V33 program with the board model, the V35 sound program and the PCM/FM playback,
 * without any window code (frontend/core.c). */
#ifndef NBBM_CORE_H
#define NBBM_CORE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { CORE_W = 320, CORE_H = 240 };
/* Frame rate of the board model: dot clock 26.666 MHz / 4, 424 dots per line, 262 lines (board.h tick()).
   A model value until the timing model (PLAN phase 0.3) confirms it against the board. */
#define CORE_FRAME_HZ (26666666.0 / 4.0 / (424.0 * 262.0))

/* main program (two interleaved 512 KiB pairs, 1 MiB, as translate.load builds it) and the graphics file path */
int core_open(const uint8_t *code, unsigned size, const char *gfx_path, int four_players);
/* runs until the board completes a frame; 0 ok, 2 missing entry, 3 unsupported instruction, 4 sound stop */
int core_frame(void);
int core_render(uint8_t *rgb24);            /* 320 x 240 RGB, 0 ok */
uint8_t *core_inputs(void);                  /* board input ports, active low (controls_poll writes them) */
void core_pc(unsigned *cs, unsigned *ip);
int core_audio_load(void);                   /* PCM bank from build/samples in the working folder */
void core_audio(int16_t *stereo, unsigned frames);   /* 48 kHz */

/* Cabinet DIP switches, raw and active low as the board reads them (port 4 = SW1, port 5 = SW2; defaults 9f
   and ff). The game reads them when it boots, so set them before the first frame or after a restart. */
void core_set_dips(unsigned sw1, unsigned sw2);
/* High score table: 80 bytes, 10 rows of 8, at work RAM e000:25d4. core_set_scores gives the table to put
   in when the game has just copied its defaults from the ROM (PC 0000:2e44); NULL forgets it. core_scores
   copies the live table: 0 not initialized yet, 1 valid, 2 valid and equal to the ROM defaults. */
void core_set_scores(const uint8_t *table);
int core_scores(uint8_t *table);
/* Practice: the next game start begins at stage index 0..6 (stage 1..7) instead of 0; -1 cancels. */
void core_set_stage(int index);
/* a word of guest memory at a 20-bit address (for tests) */
unsigned core_peek(unsigned address);
/* Windows build only (NBBM_FM_IMPORT): the launcher's FM synthesis, handed over before core_open */
void core_set_fm(void (*reset)(unsigned, unsigned), unsigned (*write)(unsigned, unsigned), unsigned (*tick)(int *));

#ifdef __cplusplus
}
#endif
#endif
