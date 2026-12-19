/* V35 bus with optional playback or timer instrumentation. */
#ifdef PCM_PLAYBACK
#include "pcm.h"
#endif
static uint8_t sound_rom[0x20000], sound_ram[0x4000], latch;
static int pending, servicing;
#ifdef TEST_V35_TIMER
static uint8_t test_status, test_register;
static unsigned test_writes;
#endif
void sound_reply(unsigned value);

static uint8_t read8(unsigned a) {
    a &= 0xfffff;
    if(a<sizeof sound_rom) return sound_rom[a];
    if(a>=0xffff0) return sound_rom[a-0xe0000];
    if(a>=0xa0000 && a<0xa4000) return sound_ram[a-0xa0000];
#ifdef TEST_V35_TIMER
    if(a==0xa8042) return test_status;
#endif
#ifdef PCM_PLAYBACK
    if(a>=0xa8000 && a<0xa8044) return chip_read(a);
#endif
    if(a==0xa8044) return latch;
    return 0;
}
static void write8(unsigned a,unsigned v) {
    a &= 0xfffff;
    if(a>=0xa0000 && a<0xa4000) sound_ram[a-0xa0000]=v;
#ifdef TEST_V35_TIMER
    if(a==0xa8040) test_register=v;
    if(a==0xa8042) {
        ++test_writes;
        if(test_register==0x14) test_status &= ~((v>>4)&3);
    }
#endif
#ifdef PCM_PLAYBACK
    if(a>=0xa8000 && a<0xa8044) chip_write(a,v);
#endif
    if(a==0xa8044) pending=0;
    if(a==0xa8046) sound_reply(v);
}
