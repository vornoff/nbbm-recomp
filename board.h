#ifndef M92_BOARD_H
#define M92_BOARD_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Register layout and timing references:
 * https://github.com/mamedev/mame/blob/master/src/mame/irem/m92.cpp
 * https://github.com/mamedev/mame/blob/master/src/mame/irem/m92_v.cpp
 * Single machine instance, unsigned 20-bit bus, little-endian word accesses.
 */
uint8_t rom[1048576];
static uint8_t board_ram[65536], board_vram[65536], board_ports[256];
static uint8_t object_ram[4096], color_ram[8192], objects[2048], colors[16384];
static uint8_t dma_regs[16], video_regs[2];
static unsigned board_bank, board_frames, board_line, board_phase, dma_wait;
static unsigned irq_base, irq_mask = 255, irq_pending, irq_init, irq_config;
static unsigned irq_service, irq_auto;
static uint8_t board_inputs[9] = {255,255,255,255,0x9f,255,255,255,0};

static unsigned board_word(const uint8_t *p) {
    return p[0] | p[1] << 8;
}

static uint8_t *board_memory(unsigned a) {
    if (a < 0xe0000) return board_vram + (a & 65535);
    if (a < 0xf0000) return board_ram + (a & 65535);
    if (a < 0xf8000 || a >= 0xf9000) return NULL;
    unsigned ctrl = board_word(video_regs), offset = a & 2047;
    if (a < 0xf8800) {
        if (dma_regs[2] & 1) return objects + offset;
        return object_ram + (ctrl & 1) * 2048 + offset;
    }
    if (dma_regs[2] & 2) return colors + ((ctrl >> 8) & 7) * 2048 + offset;
    return color_ram + ((ctrl >> 1) & 3) * 2048 + offset;
}

uint8_t read8(unsigned a) {
    a &= 0xfffff;
    if (a < 0xa0000) return rom[a];
    if (a < 0xc0000) return rom[0x80000 + board_bank * 0x20000 + (a & 0x1ffff)];
    if (a < 0xd0000) return rom[a & 65535];
    if (a >= 0xffff0) return rom[a & 0x7ffff];
    uint8_t *p = board_memory(a);
    return p ? *p : 255;
}

static void board_dma(void) {
    unsigned ctrl = board_word(video_regs);
    memcpy(colors + (dma_regs[5] & 7) * 2048, color_ram + ((ctrl >> 4) & 3) * 2048, 2048);
    memset(objects, 0, sizeof objects);
    unsigned limit = (255 & -dma_regs[0]) * 8;
    unsigned used = 0, sort = dma_regs[4] & 1;
    const uint8_t *src = object_ram + ((ctrl >> 3) & 1) * 2048;
    for (unsigned pass = 0; pass < (sort ? 8u : 1u); ++pass) {
        for (unsigned i = 0; i < 2048 && used < limit;) {
            unsigned attr = board_word(src + i), layer = attr >> 13;
            unsigned step = 8u << ((attr >> 11) & 3);
            if ((!sort || pass == layer) && (layer != 7 || (dma_regs[4] & 8))) {
                memcpy(objects + used, src + i, 8);
                used += step;
            }
            i += step;
        }
    }
    /* Approximate 13.33 MHz DMA relative to a 9 MHz CPU. */
    dma_wait = (1024 + limit / 2) * 27 / 40;
}

void write8(unsigned a, unsigned value) {
    a &= 0xfffff;
    if (a < 0xd0000) return;
    if (a >= 0xf9000 && a < 0xf9010) {
        dma_regs[a & 15] = value;
        if (a == 0xf9008) board_dma();
    } else if (a == 0xf9800 || a == 0xf9801) {
        video_regs[a & 1] = value;
    } else {
        uint8_t *p = board_memory(a);
        if (p) *p = value;
    }
}

static unsigned board_in(unsigned port) {
    if (port == 2) return (board_inputs[2] & 127) | (dma_wait ? 0 : 128);
    if (port < sizeof board_inputs) return board_inputs[port];
    if (port == 0x40) return irq_pending;
    if (port == 0x42) return irq_mask;
    return 255;
}

unsigned input(unsigned port, int bytes) {
    return board_in(port) | (bytes == 2 ? board_in(port + 1) << 8 : 0);
}

#ifdef WITH_SOUND
#ifdef WITH_PCM
void audio_event(int command);
#endif
int sound_run(int reset,int command);
void sound_reply(unsigned v) { board_inputs[8]=v; irq_pending|=8; }
#endif
static void board_out(unsigned port, unsigned value) {
    if (port >= sizeof board_ports) return;
    board_ports[port] = value;
#ifdef WITH_SOUND
    if(port==0xc0 && !value && sound_run(1,-1)) exit(4);
    if(port==0 && board_ports[0xc0] && sound_run(0,value)) exit(4);
#ifdef WITH_PCM
    if(port==0xc0 && !value) audio_event(-1);
    if(port==0 && board_ports[0xc0]) audio_event(value);
#endif
#endif
    if (port == 0x20) board_bank = (value >> 1) & 3;
    if (port == 0x40) {
        if (value & 16) {
            irq_init = 2;
            irq_config = value;
            irq_auto = irq_pending = irq_service = irq_mask = 0;
        } else if (value & 32) {
            if (value & 64) irq_service &= ~(1u << (value & 7));
            else irq_service &= irq_service - 1;
        }
    } else if (port == 0x42) {
        switch (irq_init) {
        case 2:
            irq_base = value & 248;
            irq_init = (irq_config & 2) ? ((irq_config & 1) ? 4 : 0) : 3;
            break;
        case 3: irq_init = (irq_config & 1) ? 4 : 0; break;
        case 4: irq_auto = value & 2; irq_init = 0; break;
        default: irq_mask = value;
        }
    }
}

void output(unsigned port, unsigned value, int bytes) {
    board_out(port, value & 255);
    if (bytes == 2) board_out(port + 1, (value >> 8) & 255);
}

/* A raster IRQ can select a different tilemap on every line. Capture the
 * visible tile row before the next interrupt and present only completed frames.
 * Each map row occupies 256 or 512 bytes and is aligned to its own size. */
typedef struct {
    uint8_t tiles[512];
    uint16_t dx;
    uint8_t row, ctrl;
} TileLine;

typedef struct {
    TileLine lines[240][3];
    uint16_t control[240];
    uint8_t sprites[sizeof objects], palette[sizeof colors];
} VideoFrame;

static VideoFrame video_frames[2];
static VideoFrame *completed=&video_frames[0], *drawing=&video_frames[1];

static void capture_line(unsigned line) {
    if (line < 8 || line >= 248) return;
    unsigned y = line - 8;
    drawing->control[y] = board_word(video_regs);
    for (unsigned layer = 0; layer < 3; layer++) {
        TileLine *dst = &drawing->lines[y][layer];
        unsigned ctrl = dst->ctrl = board_ports[0x98 + 2 * layer];
        if (ctrl & 16) continue;
        const uint8_t *scroll = board_ports + 0x80 + layer * 8;
        unsigned v = (line + 128 + board_word(scroll)) & 511;
        unsigned dx = (ctrl & 64)
            ? board_word(board_vram + 0xf400 + layer * 1024 + v * 2)
            : board_word(scroll + 4);
        unsigned stride = (ctrl & 4) ? 512 : 256;
        unsigned base = ((ctrl & 3) * 0x4000 + (v / 8) * stride) & 65535;
        dst->dx = dx + 80 - layer * 2 + ((ctrl & 4) ? 256 : 0);
        dst->row = v & 7;
        memcpy(dst->tiles, board_vram + base, stride);
    }
}

static void complete_frame(void) {
    memcpy(drawing->sprites, objects, sizeof objects);
    memcpy(drawing->palette, colors, sizeof colors);
    VideoFrame *old = completed;
    completed = drawing;
    drawing = old;
}

/* Estimate four clocks per instruction. Deliver events on block boundaries. */
int tick(unsigned instructions) {
    unsigned clocks = instructions * 4;
    if (dma_wait && clocks >= dma_wait) {
        dma_wait = 0;
        irq_pending |= 2;
    } else if (dma_wait) dma_wait -= clocks;
    board_phase += clocks * 20;
    while (board_phase >= 424 * 27) {
        board_phase -= 424 * 27;
        board_line = (board_line + 1) % 262;
        /* Changes made by a raster handler apply to subsequent lines. */
        capture_line(board_line);
        if (board_line == 248) {
            complete_frame();
            ++board_frames;
            irq_pending |= 1;
        }
        if (board_line + 128 == (board_word(board_ports + 0x9e) & 511))
            irq_pending |= 4;
    }
    if (enabled && !irq_init) {
        for (unsigned i = 0; i < 8; ++i) {
            unsigned bit = 1u << i;
            if (irq_service & bit) break;
            if (irq_pending & ~irq_mask & bit) {
                irq_pending &= ~bit;
                if (!irq_auto) irq_service |= bit;
                return (int)(irq_base + i);
            }
        }
    }
    return -1;
}

/* Graphics input contains four tile planes followed by four sprite planes.
 */
static unsigned board_pen(const uint8_t *base, unsigned stride, unsigned offset, unsigned x) {
    unsigned pen = 0;
    for (unsigned i = 0; i < 4; ++i)
        pen |= ((base[offset + i * stride] >> (7 - (x & 7))) & 1u) << i;
    return pen;
}

static void board_tiles(const uint8_t *gfx, uint16_t *pixels, uint8_t *priority) {
    for (unsigned y = 0; y < 240; ++y) {
        unsigned high = (completed->control[y] >> 7) & 0x180;
        for (int layer = 2; layer >= 0; --layer) {
            const TileLine *line = &completed->lines[y][layer];
            if (line->ctrl & 16) continue;
            unsigned mask = (line->ctrl & 4) ? 1023 : 511;
            for (unsigned x = 0; x < 320; ++x) {
                unsigned u = (x + line->dx) & mask;
                const uint8_t *entry = line->tiles + (u / 8) * 4;
                unsigned tile = board_word(entry);
                unsigned attr = board_word(entry + 2);
                unsigned row = line->row ^ ((attr & 1024) ? 7 : 0);
                unsigned col = (u & 7) ^ ((attr & 512) ? 7 : 0);
                unsigned pen = board_pen(gfx, 0x80000, tile * 8 + row, col);
                if (!pen && layer != 2) continue;
                unsigned p = y * 320 + x;
                pixels[p] = (high | (attr & 127)) * 16 + pen;
                priority[p] = (attr & 256) || ((attr & 128) && pen >= 8);
            }
        }
    }
}

static void board_sprites(const uint8_t *gfx, uint16_t *pixels, uint8_t *priority) {
    for (unsigned i = 0; i < sizeof objects;) {
        const uint8_t *obj = completed->sprites + i;
        unsigned shape = board_word(obj), tile = board_word(obj + 2);
        unsigned attr = board_word(obj + 4), left = board_word(obj + 6) - 96u;
        unsigned width = 16u << ((shape >> 11) & 3);
        unsigned height = 16u << ((shape >> 9) & 3);
        unsigned top = 376u - (shape & 511) - height;
        i += width / 2;
        for (unsigned y = 0; y < height; ++y) {
            if (top + y >= 240) continue;
            unsigned ctrl = completed->control[top+y];
            if (ctrl & 128) continue;
            unsigned color = (attr & ((ctrl & 8192) ? 127 : 255)) | ((ctrl >> 7) & 256);
            unsigned front = (ctrl & 8192) && (attr & 128);
            unsigned v = (attr & 512) ? height - 1 - y : y;
            for (unsigned x = 0; x < width; ++x) {
                unsigned sx = (left + x) & 511;
                if (sx >= 320) continue;
                unsigned p = (top + y) * 320 + sx;
                if (priority[p] == 2) continue;
                unsigned u = (attr & 256) ? width - 1 - x : x;
                unsigned code = (tile + 8 * (u / 16) + v / 16) & 32767;
                unsigned row = code * 32 + (v & 15) + (u & 8) * 2;
                unsigned pen = board_pen(gfx, 0x100000, row, u);
                if (!pen) continue;
                if (!priority[p] || front) pixels[p] = color * 16 + pen;
                priority[p] = 2;
            }
        }
    }
}

static int board_render(const char *gfx_path, uint8_t *out) {
    static uint8_t gfx[0x600000], priority[320 * 240];
    static uint16_t pixels[320 * 240];
    static int loaded;
    if (!loaded) {
        FILE *f = fopen(gfx_path, "rb");
        if (!f) return -1;
        size_t n = fread(gfx, 1, sizeof gfx, f);
        if (fclose(f) || n != sizeof gfx) return -1;
        loaded = 1;
    }
    memset(pixels, 0, sizeof pixels);
    memset(priority, 0, sizeof priority);
    board_tiles(gfx, pixels, priority);
    board_sprites(gfx + 0x200000, pixels, priority);
    for (unsigned p = 0; p < 320 * 240; ++p) {
        unsigned rgb = board_word(completed->palette + 2 * pixels[p]);
        for (unsigned shift = 0; shift < 15; shift += 5)
            *out++ = ((rgb >> shift) & 31) * 255 / 31;
    }
    return 0;
}

int board_dump(const char *gfx_path, const char *ppm_path) {
    static uint8_t rgb[320 * 240 * 3];
    if (board_render(gfx_path, rgb)) return -1;
    FILE *f = fopen(ppm_path, "wb");
    if (!f) return -1;
    fputs("P6\n320 240\n255\n", f);
    size_t n = fwrite(rgb, 1, sizeof rgb, f);
    return fclose(f) || n != sizeof rgb ? -1 : 0;
}
#endif
