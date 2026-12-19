// Adapt the local ymfm OPM core to the playback CPU's sample clock.
#include "ymfm_opm.h"
#include <optional>

namespace {
struct Synth : ymfm::ymfm_interface {
    ymfm::ym2151 opm;
    ymfm::ym2151::output_data prev{}, current{};
    uint64_t now=0, deadline[2]{}, phase=0;
    uint32_t rate, clock;
    Synth(unsigned hz,unsigned master):opm(*this),rate(hz),clock(master) {
        opm.reset();
    }
    void ymfm_set_timer(uint32_t timer,int32_t clocks) override {
        deadline[timer]=clocks<0 ? 0 : now+uint64_t(clocks)*4*rate;
    }
    void advance(int *out) {
        uint64_t end=now+clock;
        for(;;) {
            unsigned t=(!deadline[0] || (deadline[1] && deadline[1]<deadline[0]));
            if(!deadline[t] || deadline[t]>end) break;
            now=deadline[t];
            deadline[t]=0;
            m_engine->engine_timer_expired(t);
        }
        now=end;
        // The YM2151 generates one native frame per 64 input clocks.
        const int64_t period=4*64*rate;
        phase+=clock;
        while(phase>=uint64_t(period)) {
            phase-=period;
            prev=current;
            opm.generate(&current);
        }
        for(unsigned i=0;i<2;i++)
            out[i]=prev.data[i]+(current.data[i]-prev.data[i])*int64_t(phase)/period;
    }
};
std::optional<Synth> synth;
}

extern "C" void fm_reset(unsigned hz,unsigned master) {
    synth.emplace(hz,master);
}
extern "C" unsigned fm_write(unsigned reg,unsigned data) {
    synth->opm.write_address(reg);
    synth->opm.write_data(data);
    return synth->opm.read_status()&3;
}
extern "C" unsigned fm_tick(int *out) {
    synth->advance(out);
    return synth->opm.read_status()&3;
}
