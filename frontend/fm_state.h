/* Save and restore of the FM synthesizer that lives in the launcher (see fm_state.cpp). Without YMFM the
 * functions keep nothing. */
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

void fm_state_save(std::vector<uint8_t> &out);
bool fm_state_load(const uint8_t *p, size_t size);
