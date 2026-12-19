#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#if defined(EXTENSION)
#define STATE extern
#elif defined(PROBE) && !defined(V35)
#define STATE
#else
#define STATE static
#endif
STATE int enabled;
#ifdef V35
#include "v35.h"
#elif defined(EXTENSION)
uint8_t read8(unsigned);
void write8(unsigned,unsigned);
unsigned input(unsigned,int);
void output(unsigned,unsigned,int);
#else
#include "board.h"
#endif

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error Little-endian host required
#endif
#define PAIR(k) union { uint16_t k##x; struct { uint8_t k##l,k##h; }; }
STATE struct registers { PAIR(a); PAIR(b); PAIR(c); PAIR(d); uint16_t si,di,bp,sp,cs,ss,ds,es,ip; } r;
STATE unsigned cf,zf,sf,of,pf,af,df;
static unsigned long long steps;

static unsigned addr(unsigned seg,unsigned off) { return (seg<<4)+(uint16_t)off; }
static unsigned rd(unsigned a,int n) {
    unsigned v=read8(a);
    return n==1?v:v|(read8(a+1)<<8);
}
static void wr(unsigned a,unsigned v,int n) {
    write8(a,v&255);
    if(n==2) write8(a+1,(v>>8)&255);
}
/* V33 packed decimal operations use a private cursor for each string. */
static inline void decimal_string(int subtract,int store) {
    cf=0;
    zf=1;
    for(unsigned i=0;i<(r.cl+1u)/2;i++) {
        unsigned dest=addr(r.es,r.di+i);
        unsigned x=read8(dest), y=read8(addr(r.ds,r.si+i));
        int a=10*(x>>4)+(x&15), b=10*(y>>4)+(y&15);
        int delta=b+(int)cf;
        int result=subtract?a-delta:a+delta;
        cf=subtract?result<0:result>=100;
        unsigned digits=(result+200)%100;
        if(digits) zf=0;
        if(store) write8(dest,(digits/10)*16+digits%10);
    }
}
static void push(unsigned v) { r.sp-=2; wr(addr(r.ss,r.sp),v,2); }
static unsigned pop(void) { unsigned v=rd(addr(r.ss,r.sp),2); r.sp+=2; return v; }
static unsigned flags(void) {
    return 0xf002|cf|pf<<2|af<<4|zf<<6|sf<<7|enabled<<9|df<<10|of<<11;
}
static void restore(unsigned v) {
    cf=v&1; pf=v>>2&1; af=v>>4&1; zf=v>>6&1; sf=v>>7&1;
    enabled=v>>9&1; df=v>>10&1; of=v>>11&1;
}
static void interrupt(unsigned v) {
    push(flags()); push(r.cs); push(r.ip); enabled=0;
    r.ip=rd(4*v,2); r.cs=rd(4*v+2,2);
}
static unsigned status(unsigned v,unsigned bits) {
    v&=(1u<<bits)-1;
    zf=!v; sf=v>>(bits-1); pf=!__builtin_parity(v&255);
    return v;
}
static unsigned logic(unsigned v,unsigned bits) {
    cf=of=0; return status(v,bits);
}
static unsigned mathop(unsigned a,unsigned b,unsigned carry,int sub,unsigned bits) {
    unsigned mask=(1u<<bits)-1;
    a&=mask; b&=mask;
    unsigned v=sub?a-b-carry:a+b+carry;
    cf=v>mask;
    of=!!(((a^b)^(sub?0:mask))&(a^v)&(1u<<(bits-1)));
    af=!!((a^b^v)&16);
    return status(v,bits);
}
enum shift_kind { SHL,SHR,SAR,ROL,ROR,RCL,RCR };
static unsigned shift(unsigned v,unsigned count,unsigned bits,enum shift_kind kind) {
    unsigned high=1u<<(bits-1), mask=2*high-1, prev=v;
    if(!count) return v;
    while(count--) {
        unsigned c=cf;
        if(kind==SHL || kind==ROL || kind==RCL) {
            cf=!!(v&high);
            v=((v<<1)&mask)|(kind==ROL?cf:kind==RCL?c:0);
        } else {
            cf=v&1;
            v=(v>>1)|(kind==SAR?v&high:kind==ROR?cf*high:kind==RCR?c*high:0);
        }
    }
    of=!!((prev^v)&high);
    return kind<=SAR?status(v,bits):v;
}
static int product(unsigned b,unsigned bits,int sign,int divide) {
    int64_t a=bits==8?r.al:r.ax;
    int64_t d=bits==8?r.ax:((uint32_t)r.dx<<16)|r.ax;
    int64_t y=b;
    if(sign) {
        a=bits==8?(int8_t)a:(int16_t)a;
        y=bits==8?(int8_t)y:(int16_t)y;
        d=bits==8?(int16_t)d:(int32_t)d;
    }
    int64_t lo=sign?-(1LL<<(bits-1)):0, hi=(1LL<<(bits-sign))-1;
    if(divide && (!y || d/y<lo || d/y>hi)) return 0;
    int64_t v=divide?d/y:a*y, h=divide?d%y:v>>bits;
    if(!divide) cf=of=v<lo||v>hi;
    if(bits==8) { r.al=v; r.ah=h; } else { r.ax=v; r.dx=h; }
    return 1;
}
#ifndef EXTENSION
static int dispatch(void);
#ifdef V35
int sound_run(int reset,int command) {
    static int loaded;
    if(!loaded) {
        FILE *f=fopen("build/sound.rom","rb");
        if(!f || fread(sound_rom,1,sizeof sound_rom,f)!=sizeof sound_rom) return -1;
        fclose(f);
        loaded=1;
    }
    if(reset) {
        r.cs=0xffff; r.ip=0; enabled=df=servicing=pending=0;
        return 0;
    }
    if(command>=0) { latch=command; pending=1; }
    for(int k=0;k<8;k++) {
        if(enabled && !servicing && pending) {
            interrupt(25);
            servicing=1;
        }
        if(dispatch()) {
            fprintf(stderr,"V35 stop at %04x:%04x\n",r.cs,r.ip);
            return -1;
        }
        steps++;
    }
    return 0;
}
#else
#ifdef PROBE
#include "probe.h"
#endif
#include "replay.h"
#ifdef RECORD_SITES
static uint8_t executed[0x80000];
#endif
#ifdef DISPLAY
#include "display.h"
#endif
int main(int argc,char **argv) {
    FILE *f=fopen("build/rom","rb");
    if(!f || fread(rom,1,sizeof rom,f)!=sizeof rom) return 1;
    fclose(f);
    unsigned long long limit=argc>1?strtoull(argv[1],0,0):20000000;
    if(rom[0x7fff0]!=0xea) return 1;
    r.cs=board_word(rom+0x7fff3); r.ip=board_word(rom+0x7fff1);
#ifdef DISPLAY
    if(display_open(argc>3)) { fprintf(stderr,"%s\n",SDL_GetError()); return 1; }
    if(argc==1) limit=UINT64_MAX;
    unsigned shown=0;
#endif
    if(argc>3 && replay_open(argv[3])) return 1;
    unsigned interval=argc>4?strtoul(argv[4],NULL,10):0;
    unsigned captured=0;
    int rc=0;
    while(steps<limit) {
#ifdef WITH_SOUND
        if(board_ports[0xc0] && steps%8==0 && sound_run(0,-1)) return 4;
#endif
#ifdef DISPLAY
        if(shown!=board_frames) {
            shown=board_frames;
            int state=display_frame(argc>3);
            if(state<0) return 1;
            if(state>0) break;
        }
#endif
        if(interval && captured!=board_frames && !(board_frames%interval)) {
            char path[80];
            captured=board_frames;
            snprintf(path,sizeof path,"build/frame-%06u.ppm",captured);
            if(board_dump("build/gfx",path)) return 1;
        }
        if(replay && board_frames==next_frame && replay_events()) return 1;
        int vector=tick(1);
        if(vector>=0) interrupt(vector);
#ifdef RECORD_SITES
        unsigned pc=addr(r.cs,r.ip);
        if(pc<sizeof executed) executed[pc]=1;
#endif
        rc=dispatch();
#ifdef PROBE
        if(rc==2) rc=probe();
#endif
        if(rc) break;
        ++steps;
    }
    printf("steps=%llu frames=%u pc=%04x:%04x sp=%04x ax=%04x status=%d\n",
           steps,board_frames,r.cs,r.ip,r.sp,r.ax,rc);
    if(rc==2) fprintf(stderr,"Missing entry %04x:%04x\n",r.cs,r.ip);
    if(rc==3) fprintf(stderr,"Unsupported instruction at %04x:%04x\n",r.cs,r.ip);
#ifdef RECORD_SITES
    if(argc>5) {
        FILE *out=fopen(argv[5],"wb");
        if(!out) return 1;
        size_t written=fwrite(executed,1,sizeof executed,out);
        if(fclose(out) || written!=sizeof executed) return 1;
    }
#endif
    if(argc>2 && board_dump("build/gfx",argv[2])) return 1;
    return rc;
}
#endif
#endif
