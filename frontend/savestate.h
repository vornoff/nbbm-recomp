/* Save states, rewind and run-ahead for the game library.
 *
 * The machine state is everything the translated program, the board model, both V35 programs and the PCM
 * player keep in static storage, plus the FM synthesizer in the launcher. The library's own symbol table
 * names these variables: state_attach() collects every writable data object of libgame.so except the ones
 * that never change while playing (program, graphics and sample ROMs, caches) or are rebuilt every frame
 * (the captured video lines and the render buffers). A state is taken between two frames.
 *
 * Files carry a layout hash (names and sizes of the variables): a state of another translation is refused
 * instead of misread. Rewind keeps every frame as the XOR difference to the frame before, zero runs left out,
 * within a memory budget, like Neo Geo Launcher's. */
#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace nbbm {

enum { STATE_SLOTS = 10 };

bool state_attach(void *lib, const std::string &lib_path, std::string &error);
size_t state_bytes();
/* Puts the FM synthesizer through a save and restore. YMFM does not save a few counters (when it re-examines
   which channels are active); online play does this before every frame on every side, so a side that put a state
   back computes the same as one that did not. */
void state_normalize();
std::string state_name_at(size_t offset);
void state_names(FILE *f);                           /* tests: "offset name" per variable */           /* tests: the variable at a state offset */
void state_keep(std::vector<uint8_t> &raw);              /* the state in memory, for run-ahead and restart */
bool state_put_back(const std::vector<uint8_t> &raw);

std::string state_slot_path(int slot);                   /* slot 1..STATE_SLOTS */
/* picture: the 320x240 RGB frame shown at the time, kept with the state so a load shows it at once */
bool state_save(int slot, const uint8_t *picture, std::string &error);
bool state_load(int slot, uint8_t *picture, std::string &error);
bool state_info(int slot, time_t &when);                 /* false: empty or unusable */
int state_latest();                                      /* the newest usable slot, 0 if none */

void rewind_reset();
bool rewind_record();                                    /* after a frame */
bool rewind_step();                                      /* back one frame; false when nothing is left */
double rewind_seconds(double fps);
size_t rewind_bytes();

} // namespace nbbm
