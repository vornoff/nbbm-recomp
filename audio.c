/* A second V35 instance consumes commands without feeding replies to the V33. */
#include <string.h>
#define PCM_PLAYBACK
#define V35_COMPAT
#define sound_run playback_run
#define sound_reply playback_reply
#include "build/sound.c"
#undef sound_run
#undef sound_reply

void playback_reply(unsigned value) { (void)value; }

static int ready, running;

int audio_load(void) {
    FILE *f=fopen("build/samples","rb");
    if(!f) return -1;
    ready=fread(samples,1,sizeof samples,f)==sizeof samples && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    return ready ? 0 : -1;
}

#ifdef TEST_PITCH
static unsigned pitch_visits;
#endif

static int settle(void) {
    for(unsigned n=0;n<200000;n++) {
        if(r.cs==0x40 && r.ip==0x4e2 && enabled && !servicing && !pending && !chip.status)
            return 0;
#ifdef TEST_PITCH
        if(r.cs==0x40 && r.ip==0xf20) ++pitch_visits;
#endif
        if(dispatch()) break;
    }
    return -1;
}

static void mute(void) {
    fprintf(stderr,"Audio suspended at V35 %04x:%04x\n",r.cs,r.ip);
    running=0;
}

static void deliver(unsigned vector) {
    uint16_t sp=r.sp;
    interrupt(vector);
    servicing=1;
    if(settle() || r.sp!=sp) mute();
}

void audio_event(int command) {
    if(!ready) return;
    if(command<0) {
        memset(&chip,0,sizeof chip);
#ifdef WITH_FM
        fm_reset(PCM_HZ,MASTER_HZ);
#endif
        memset(sound_ram,0,sizeof sound_ram);
        memset(&r,0,sizeof r);
        restore(0);
        latch=0;
        running=1;
        if(playback_run(1,-1) || settle()) mute();
    } else if(running) {
        latch=command;
        pending=1;
        deliver(25);
    }
}

void audio_render(int16_t *out,unsigned count) {
    for(unsigned i=0;i<count;i++) {
        if(running && timer_tick()) deliver(24);
        int pcm=running ? mix_sample() : 0;
        for(unsigned ch=0;ch<2;ch++) {
            int value=running ? pcm+chip.stereo[ch]/2 : 0;
            *out++=value>32767 ? 32767 : value< -32768 ? -32768 : value;
        }
    }
}
