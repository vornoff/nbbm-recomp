/* The launcher's FM synthesis (fm.cpp, YMFM's YM2151) with save and restore for save states, rewind and
 * run-ahead. fm.cpp is compiled here as part of this file, so its synthesizer (in an unnamed namespace) can be
 * reached without changing it. The game library calls fm_reset, fm_write and fm_tick, exported by the launcher. */
#include "../fm.cpp"
#include "fm_state.h"

void fm_state_save(std::vector<uint8_t> &out)
{
    out.clear();
    out.push_back(synth ? 1 : 0);
    if (!synth) return;
    std::vector<uint8_t> chip;
    ymfm::ymfm_saved_state st(chip, true);
    synth->opm.save_restore(st);
    auto put = [&out](const void *p, size_t n) { out.insert(out.end(), (const uint8_t *)p, (const uint8_t *)p + n); };
    put(&synth->rate, sizeof synth->rate);
    put(&synth->clock, sizeof synth->clock);
    put(&synth->prev, sizeof synth->prev);
    put(&synth->current, sizeof synth->current);
    put(&synth->now, sizeof synth->now);
    put(synth->deadline, sizeof synth->deadline);
    put(&synth->phase, sizeof synth->phase);
    uint32_t n = (uint32_t)chip.size();
    put(&n, sizeof n);
    put(chip.data(), chip.size());
}

bool fm_state_load(const uint8_t *p, size_t size)
{
    const uint8_t *end = p + size;
    if (size < 1) return false;
    if (!*p++) { synth.reset(); return true; }
    auto get = [&p, end](void *d, size_t n) {
        if ((size_t)(end - p) < n) return false;
        memcpy(d, p, n);
        p += n;
        return true;
    };
    uint32_t rate, clock, n;
    if (!get(&rate, sizeof rate) || !get(&clock, sizeof clock)) return false;
    synth.emplace(rate, clock);
    bool ok = get(&synth->prev, sizeof synth->prev) && get(&synth->current, sizeof synth->current) &&
              get(&synth->now, sizeof synth->now) && get(synth->deadline, sizeof synth->deadline) &&
              get(&synth->phase, sizeof synth->phase) && get(&n, sizeof n) && (size_t)(end - p) == n;
    if (!ok) return false;
    std::vector<uint8_t> chip(p, end);
    ymfm::ymfm_saved_state st(chip, false);
    synth->opm.save_restore(st);
    return true;
}
