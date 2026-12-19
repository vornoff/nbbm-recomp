/* Low byte of each word on the V35 sound bus. */
enum { PCM_HZ=48000, MASTER_HZ=14318181 };
#ifdef WITH_FM
void fm_reset(unsigned hz,unsigned master);
unsigned fm_write(unsigned reg,unsigned data);
unsigned fm_tick(int *out);
#endif
static uint8_t samples[0x80000];
typedef struct {
    uint8_t reg[8];
    unsigned position, phase;
    int playing;
} Voice;
static struct {
    Voice voice[4];
    uint8_t selected, status;
    int stereo[2];
#ifndef WITH_FM
    uint8_t ym[256];
    uint64_t phase;
#endif
} chip;

static int sample_available(unsigned pos) {
    return pos<sizeof samples && samples[pos]!=0;
}

static uint8_t chip_read(unsigned a) {
    if(a==0xa8042) return chip.status;
    if((a&15)==14) return chip.voice[(a-0xa8000)>>4].playing;
    return 0;
}

static void chip_write(unsigned a,uint8_t v) {
    if(a&1) return;
    if(a<0xa8040) {
        Voice *voice=&chip.voice[(a-0xa8000)>>4];
        unsigned reg=(a>>1)&7;
        voice->reg[reg]=v;
        if(reg==6) {
            voice->position=(voice->reg[0]+256u*voice->reg[1])*16;
            voice->phase=0;
            voice->playing=(v&2) && sample_available(voice->position);
        }
    } else if(a==0xa8040) chip.selected=v;
    else if(a==0xa8042) {
#ifdef WITH_FM
        chip.status=fm_write(chip.selected,v);
#else
        if(chip.selected==0x14) {
            if(v&16) chip.status=0;
            if(!(v&1)) chip.phase=0;
        }
        chip.ym[chip.selected]=v;
#endif
    }
}

static int timer_tick(void) {
#ifdef WITH_FM
    chip.status=fm_tick(chip.stereo);
    return chip.status;
#else
    if(!(chip.ym[0x14]&1)) return 0;
    unsigned latch_a=4u*chip.ym[0x10]+(chip.ym[0x11]&3);
    uint64_t period=4ULL*PCM_HZ*64*(1024-latch_a);
    chip.phase+=MASTER_HZ;
    if(chip.phase<period) return 0;
    chip.phase%=period;
    if(chip.ym[0x14]&4) chip.status=1;
    return chip.status;
#endif
}

static int16_t mix_sample(void) {
    int sum=0;
    for(unsigned i=0;i<4;i++) {
        Voice *v=&chip.voice[i];
        if(!v->playing) continue;
        int volume=v->reg[5];
        sum+=((int)samples[v->position]-128)*(volume*256/(volume+10));
        unsigned period=16u*PCM_HZ*(256-v->reg[4]);
        v->phase+=MASTER_HZ;
        while(v->phase>=period) {
            v->phase-=period;
            if(!sample_available(++v->position)) {
                v->playing=0;
                break;
            }
        }
    }
    return sum/4;
}
