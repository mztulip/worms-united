/* linux_main.c - SDL 1.2 Linux front end for Worms United, tailored for 320x240 RGB565
 * resistive-touch devices (Lark FreeBird / S3C2412) and desktop Linux.
 *
 * Layout on 320x240:
 *   y =   0..199 : 320x200 game screen (1:1 native VGA, RGB565)
 *   y = 200..239 : 320x40 two-layer on-screen touch control bar
 *
 * Usage:
 *   worms_linux --game-dir DIR [--user-dir DIR] [--no-intro] [--no-music]
 *               [--no-audio] [--audio-rate HZ] [--no-touchbar] [--verbose N]
 */
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL/SDL.h>

#include "../../game/game.h"
#include "../../rt/host.h"

extern FILE *g_logfile;
extern int rt_no_cd_audio;

#define SCREEN_W 320
#define GAME_H   200
#define BAR_H    40
#define SCREEN_H (GAME_H + BAR_H)

/* ---- RGB565 helpers ----------------------------------------------------------------------------------- */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint16_t rgb32_to_565(uint32_t c)
{
    return (uint16_t)((((c >> 16) & 0xF8u) << 8) | (((c >> 8) & 0xFCu) << 3) | ((c & 0xF8u) >> 3));
}

/* ---- minimal 5x7 bitmap font (uppercase, digits, symbols needed for touch bar) ------------------------ */
typedef struct Glyph {
    char ch;
    uint8_t rows[7];
} Glyph;

static const Glyph FONT5X7[] = {
    {'<', {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}},
    {'>', {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}},
    {'^', {0x04, 0x0E, 0x15, 0x04, 0x04, 0x04, 0x00}},
    {'v', {0x00, 0x04, 0x04, 0x04, 0x15, 0x0E, 0x04}},
    {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
};

static const uint8_t *find_glyph(char ch)
{
    size_t i;
    for (i = 0; i < sizeof FONT5X7 / sizeof FONT5X7[0]; i++) {
        if (FONT5X7[i].ch == ch) return FONT5X7[i].rows;
    }
    return NULL;
}

static void draw_text_5x7(uint16_t *fb, int stride, int x, int y, const char *s, uint16_t col)
{
    while (*s) {
        const uint8_t *g = find_glyph(*s++);
        if (g != NULL) {
            int r, c;
            for (r = 0; r < 7; r++) {
                uint8_t bits = g[r];
                uint16_t *row = fb + (y + r) * stride + x;
                for (c = 0; c < 5; c++) {
                    if (bits & (0x10u >> c)) row[c] = col;
                }
            }
        }
        x += 6;
    }
}

static void fill_rect(uint16_t *fb, int stride, int x, int y, int w, int h, uint16_t col)
{
    int r, c;
    for (r = 0; r < h; r++) {
        uint16_t *row = fb + (y + r) * stride + x;
        for (c = 0; c < w; c++) row[c] = col;
    }
}

static void draw_rect_border(uint16_t *fb, int stride, int x, int y, int w, int h, uint16_t col)
{
    int i;
    for (i = 0; i < w; i++) {
        fb[y * stride + x + i] = col;
        fb[(y + h - 1) * stride + x + i] = col;
    }
    for (i = 0; i < h; i++) {
        fb[(y + i) * stride + x] = col;
        fb[(y + i) * stride + x + w - 1] = col;
    }
}

/* ---- shared state ------------------------------------------------------------------------------------- */
static volatile int g_quit;
static volatile int g_game_done;
static int g_game_rc;
static int g_use_touchbar = 1;
static int g_audio_rate = 22050;
static int g_audio_enabled = 1;

/* frame buffer (written by game thread, blitted by main thread) */
static pthread_mutex_t g_fb_lock = PTHREAD_MUTEX_INITIALIZER;
static uint16_t g_game_fb[SCREEN_W * GAME_H];
static int g_fb_dirty;

/* audio ring buffer (interleaved stereo int16_t: 2 samples per frame) */
#define AUDIO_RING_FRAMES 8192u
#define AUDIO_RING_MASK   (AUDIO_RING_FRAMES - 1u)
static pthread_mutex_t g_aud_lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t g_aud_ring[AUDIO_RING_FRAMES * 2u];
static uint32_t g_aud_rd, g_aud_wr;

static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

/* ---- host_* callbacks required by wormscore ----------------------------------------------------------- */
int host_audio_rate(void)
{
    return g_audio_enabled ? g_audio_rate : 0;
}

void host_audio_push(const int16_t *frames, size_t count)
{
    size_t i;
    if (!g_audio_enabled || count == 0) return;
    pthread_mutex_lock(&g_aud_lock);
    for (i = 0; i < count; i++) {
        uint32_t used = g_aud_wr - g_aud_rd;
        if (used >= AUDIO_RING_FRAMES) {
            /* drop oldest sample if audio device lags */
            g_aud_rd++;
        }
        {
            uint32_t idx = (g_aud_wr & AUDIO_RING_MASK) * 2u;
            g_aud_ring[idx] = frames[i * 2u];
            g_aud_ring[idx + 1u] = frames[i * 2u + 1u];
            g_aud_wr++;
        }
    }
    pthread_mutex_unlock(&g_aud_lock);
}

static void sdl_audio_cb(void *userdata, Uint8 *stream, int len)
{
    int16_t *out = (int16_t *)stream;
    int frames = len / 4;
    int i;
    (void)userdata;
    pthread_mutex_lock(&g_aud_lock);
    for (i = 0; i < frames; i++) {
        if (g_aud_rd != g_aud_wr) {
            uint32_t idx = (g_aud_rd & AUDIO_RING_MASK) * 2u;
            out[i * 2] = g_aud_ring[idx];
            out[i * 2 + 1] = g_aud_ring[idx + 1u];
            g_aud_rd++;
        } else {
            out[i * 2] = 0;
            out[i * 2 + 1] = 0;
        }
    }
    pthread_mutex_unlock(&g_aud_lock);
}

void host_present(const uint8_t *pixels, int w, int h, const uint32_t *palette)
{
    static int logged_visible = 0;
    uint16_t pal565[256];
    int i, y, x;
    int copy_w = w < SCREEN_W ? w : SCREEN_W;
    int copy_h = h < GAME_H ? h : GAME_H;
    int off_x = (SCREEN_W - copy_w) / 2;
    int off_y = (GAME_H - copy_h) / 2;

    for (i = 0; i < 256; i++) pal565[i] = rgb32_to_565(palette[i]);

    pthread_mutex_lock(&g_fb_lock);
    if (copy_w == SCREEN_W && copy_h == GAME_H) {
        uint32_t *dst32 = (uint32_t *)g_game_fb;
        const uint8_t *src = pixels;
        int n2 = (SCREEN_W * GAME_H) / 2;
        for (i = 0; i < n2; i++) {
            uint32_t p0 = pal565[src[0]];
            uint32_t p1 = pal565[src[1]];
            dst32[i] = p0 | (p1 << 16);
            src += 2;
        }
    } else {
        memset(g_game_fb, 0, sizeof g_game_fb);
        for (y = 0; y < copy_h; y++) {
            const uint8_t *src = pixels + y * w;
            uint16_t *dst = g_game_fb + (off_y + y) * SCREEN_W + off_x;
            for (x = 0; x < copy_w; x++) dst[x] = pal565[src[x]];
        }
    }
    g_fb_dirty = 1;
    pthread_mutex_unlock(&g_fb_lock);

    if (!logged_visible && g_game_fb[SCREEN_W * 100 + 160] != 0) {
        logged_visible = 1;
        fprintf(stderr, "[worms_linux] first visible frame (%dx%d)\n", w, h);
    }
}

void host_present_rgb(const uint32_t *pixels, int w, int h, int scale)
{
    int y, x;
    (void)scale;
    pthread_mutex_lock(&g_fb_lock);
    for (y = 0; y < GAME_H; y++) {
        int sy = y * h / GAME_H;
        const uint32_t *src = pixels + sy * w;
        uint16_t *dst = g_game_fb + y * SCREEN_W;
        for (x = 0; x < SCREEN_W; x++) {
            int sx = x * w / SCREEN_W;
            dst[x] = rgb32_to_565(src[sx]);
        }
    }
    g_fb_dirty = 1;
    pthread_mutex_unlock(&g_fb_lock);
}

const uint8_t *host_game_pack(size_t *size)
{
    if (size != NULL) *size = 0;
    return NULL;
}

void host_fatal(const char *text)
{
    fprintf(stderr, "FATAL: %s\n", text);
    g_quit = 1;
    pthread_exit(NULL);
}

int host_should_quit(void)
{
    return g_quit;
}

/* ---- touch bar definition (320x40 at y = 200..239) ---------------------------------------------------- */
typedef enum BtnKind {
    BTN_KEY,     /* sends PC/AT scancode */
    BTN_RMB,     /* sends Right Mouse Button */
    BTN_LAYER,   /* switches active touchbar layer */
} BtnKind;

typedef struct TouchBtn {
    int x, w;
    const char *label;
    BtnKind kind;
    uint32_t code;
    uint8_t r, g, b; /* base fill colour */
} TouchBtn;

static const TouchBtn LAYER0_BTNS[] = {
    {  0, 38, "<",    BTN_KEY,   0xE04B,  42,  62,  82},
    { 38, 38, ">",    BTN_KEY,   0xE04D,  42,  62,  82},
    { 76, 36, "^",    BTN_KEY,   0xE048,  48,  72,  62},
    {112, 36, "v",    BTN_KEY,   0xE050,  48,  72,  62},
    {148, 40, "JMP",  BTN_KEY,   0x1C,    68,  68,  42},
    {188, 54, "FIRE", BTN_KEY,   0x39,   140,  42,  42},
    {242, 40, "WPN",  BTN_RMB,   0,       96,  56, 110},
    {282, 38, "2/2",  BTN_LAYER, 1,       55,  55,  55},
};

static const TouchBtn LAYER1_BTNS[] = {
    {  0, 42, "ESC",  BTN_KEY,   0x01,   110,  48,  48},
    { 42, 42, "BCK",  BTN_KEY,   0x0E,    68,  68,  42},
    { 84, 40, "TAB",  BTN_KEY,   0x0F,    42,  68,  82},
    {124, 32, "1",    BTN_KEY,   0x02,    52,  60,  72},
    {156, 32, "2",    BTN_KEY,   0x03,    52,  60,  72},
    {188, 32, "3",    BTN_KEY,   0x04,    52,  60,  72},
    {220, 32, "4",    BTN_KEY,   0x05,    52,  60,  72},
    {252, 32, "5",    BTN_KEY,   0x06,    52,  60,  72},
    {284, 36, "1/2",  BTN_LAYER, 0,       55,  55,  55},
};

static int g_layer = 0;
static int g_active_btn = -1;
static int g_bar_dirty = 1;
static int g_mouse_buttons_mask = 0;

static void get_layer(int layer, const TouchBtn **btns, int *count)
{
    if (layer == 0) {
        *btns = LAYER0_BTNS;
        *count = (int)(sizeof LAYER0_BTNS / sizeof LAYER0_BTNS[0]);
    } else {
        *btns = LAYER1_BTNS;
        *count = (int)(sizeof LAYER1_BTNS / sizeof LAYER1_BTNS[0]);
    }
}

static void draw_touchbar(SDL_Surface *surf)
{
    const TouchBtn *btns;
    int count, i;
    uint16_t *fb;
    int stride;

    if (!g_use_touchbar || surf->h < SCREEN_H) return;
    get_layer(g_layer, &btns, &count);

    if (SDL_MUSTLOCK(surf)) SDL_LockSurface(surf);
    fb = (uint16_t *)surf->pixels;
    stride = surf->pitch / 2;

    fill_rect(fb, stride, 0, GAME_H, SCREEN_W, BAR_H, rgb565(20, 20, 24));
    for (i = 0; i < count; i++) {
        const TouchBtn *b = &btns[i];
        int pressed = (i == g_active_btn);
        uint16_t bg = pressed ? rgb565(220, 200, 80) : rgb565(b->r, b->g, b->b);
        uint16_t fg = pressed ? rgb565(16, 16, 16) : rgb565(245, 245, 245);
        uint16_t bd = pressed ? rgb565(255, 255, 255) : rgb565(120, 128, 138);
        int text_w = (int)strlen(b->label) * 6 - 1;
        int tx = b->x + (b->w - text_w) / 2;
        int ty = GAME_H + (BAR_H - 7) / 2;
        fill_rect(fb, stride, b->x + 1, GAME_H + 2, b->w - 2, BAR_H - 4, bg);
        draw_rect_border(fb, stride, b->x + 1, GAME_H + 2, b->w - 2, BAR_H - 4, bd);
        draw_text_5x7(fb, stride, tx, ty, b->label, fg);
    }

    if (SDL_MUSTLOCK(surf)) SDL_UnlockSurface(surf);
    g_bar_dirty = 0;
}

static void release_active_btn(void)
{
    const TouchBtn *btns;
    int count;
    if (g_active_btn < 0) return;
    get_layer(g_layer, &btns, &count);
    if (g_active_btn < count) {
        const TouchBtn *b = &btns[g_active_btn];
        if (b->kind == BTN_KEY) {
            rt_key_event(b->code, 0);
        } else if (b->kind == BTN_RMB) {
            g_mouse_buttons_mask &= ~2;
            rt_mouse_buttons(g_mouse_buttons_mask);
        }
    }
    g_active_btn = -1;
    g_bar_dirty = 1;
}

static void press_touchbar_at(int x)
{
    const TouchBtn *btns;
    int count, i, hit = -1;
    get_layer(g_layer, &btns, &count);
    for (i = 0; i < count; i++) {
        if (x >= btns[i].x && x < btns[i].x + btns[i].w) {
            hit = i;
            break;
        }
    }
    if (hit == g_active_btn) return;
    release_active_btn();
    if (hit < 0) return;

    if (btns[hit].kind == BTN_LAYER) {
        g_layer = (int)btns[hit].code;
        g_bar_dirty = 1;
        return;
    }
    g_active_btn = hit;
    g_bar_dirty = 1;
    if (btns[hit].kind == BTN_KEY) {
        rt_key_event(btns[hit].code, 1);
    } else if (btns[hit].kind == BTN_RMB) {
        g_mouse_buttons_mask |= 2;
        rt_mouse_buttons(g_mouse_buttons_mask);
    }
}

/* ---- SDLK -> PC/AT Set 1 scancode --------------------------------------------------------------------- */
static uint32_t sdlk_to_scancode(SDLKey k)
{
    switch (k) {
    case SDLK_ESCAPE:    return 0x01;
    case SDLK_1:         return 0x02;
    case SDLK_2:         return 0x03;
    case SDLK_3:         return 0x04;
    case SDLK_4:         return 0x05;
    case SDLK_5:         return 0x06;
    case SDLK_6:         return 0x07;
    case SDLK_7:         return 0x08;
    case SDLK_8:         return 0x09;
    case SDLK_9:         return 0x0A;
    case SDLK_0:         return 0x0B;
    case SDLK_MINUS:     return 0x0C;
    case SDLK_EQUALS:    return 0x0D;
    case SDLK_BACKSPACE: return 0x0E;
    case SDLK_TAB:       return 0x0F;
    case SDLK_q:         return 0x10;
    case SDLK_w:         return 0x11;
    case SDLK_e:         return 0x12;
    case SDLK_r:         return 0x13;
    case SDLK_t:         return 0x14;
    case SDLK_y:         return 0x15;
    case SDLK_u:         return 0x16;
    case SDLK_i:         return 0x17;
    case SDLK_o:         return 0x18;
    case SDLK_p:         return 0x19;
    case SDLK_RETURN:    return 0x1C;
    case SDLK_LCTRL:     return 0x1D;
    case SDLK_a:         return 0x1E;
    case SDLK_s:         return 0x1F;
    case SDLK_d:         return 0x20;
    case SDLK_f:         return 0x21;
    case SDLK_g:         return 0x22;
    case SDLK_h:         return 0x23;
    case SDLK_j:         return 0x24;
    case SDLK_k:         return 0x25;
    case SDLK_l:         return 0x26;
    case SDLK_LSHIFT:    return 0x2A;
    case SDLK_z:         return 0x2C;
    case SDLK_x:         return 0x2D;
    case SDLK_c:         return 0x2E;
    case SDLK_v:         return 0x2F;
    case SDLK_b:         return 0x30;
    case SDLK_n:         return 0x31;
    case SDLK_m:         return 0x32;
    case SDLK_RSHIFT:    return 0x36;
    case SDLK_LALT:      return 0x38;
    case SDLK_SPACE:     return 0x39;
    case SDLK_F1:        return 0x3B;
    case SDLK_F2:        return 0x3C;
    case SDLK_F3:        return 0x3D;
    case SDLK_F4:        return 0x3E;
    case SDLK_F5:        return 0x3F;
    case SDLK_F6:        return 0x40;
    case SDLK_F7:        return 0x41;
    case SDLK_F8:        return 0x42;
    case SDLK_F9:        return 0x43;
    case SDLK_F10:       return 0x44;
    case SDLK_F11:       return 0x57;
    case SDLK_F12:       return 0x58;
    case SDLK_UP:        return 0xE048;
    case SDLK_PAGEUP:    return 0xE049;
    case SDLK_LEFT:      return 0xE04B;
    case SDLK_RIGHT:     return 0xE04D;
    case SDLK_END:       return 0xE04F;
    case SDLK_DOWN:      return 0xE050;
    case SDLK_PAGEDOWN:  return 0xE051;
    case SDLK_INSERT:    return 0xE052;
    case SDLK_DELETE:    return 0xE053;
    case SDLK_HOME:      return 0xE047;
    default:             return 0;
    }
}

/* ---- game thread -------------------------------------------------------------------------------------- */
static void *game_thread_fn(void *arg)
{
    const GameOptions *opt = (const GameOptions *)arg;
    g_game_rc = game_main(opt);
    g_game_done = 1;
    return NULL;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s --game-dir DIR [options]\n"
            "  --game-dir DIR    folder with WORMS.GOG, BIN/ and DATA/\n"
            "  --user-dir DIR    writable save folder (default: ./Save)\n"
            "  --no-intro        skip introduction FMV videos\n"
            "  --no-music        disable OGG CD audio (recommended on no-FPU ARM)\n"
            "  --no-audio        disable all sound output\n"
            "  --audio-rate HZ   audio sample rate (default: 22050)\n"
            "  --no-touchbar     run 320x200 without bottom touch control bar\n"
            "  --verbose N       log verbosity 0..2\n",
            prog);
}

int main(int argc, char **argv)
{
    GameOptions opt;
    int i, win_h;
    SDL_Surface *surf;
    pthread_t gthread;
    /* game-area touch tracking */
    int touch_in_game = 0;
    int touch_last_x = 0, touch_last_y = 0, touch_moved = 0;
    uint32_t tap_release_tick = 0;

    memset(&opt, 0, sizeof opt);
    opt.user_dir = "./Save";
    g_logfile = stderr;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            opt.game_dir = argv[++i];
        } else if (strcmp(argv[i], "--user-dir") == 0 && i + 1 < argc) {
            opt.user_dir = argv[++i];
        } else if (strcmp(argv[i], "--no-intro") == 0) {
            opt.no_intro = 1;
        } else if (strcmp(argv[i], "--no-music") == 0) {
            rt_no_cd_audio = 1;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            g_audio_enabled = 0;
        } else if (strcmp(argv[i], "--audio-rate") == 0 && i + 1 < argc) {
            g_audio_rate = atoi(argv[++i]);
            if (g_audio_rate < 8000 || g_audio_rate > 48000) g_audio_rate = 22050;
        } else if (strcmp(argv[i], "--no-touchbar") == 0) {
            g_use_touchbar = 0;
        } else if (strcmp(argv[i], "--verbose") == 0 && i + 1 < argc) {
            opt.verbose = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (opt.game_dir == NULL) {
        print_usage(argv[0]);
        return 1;
    }

    {
        const char *err = game_check_dir(opt.game_dir);
        if (err != NULL) {
            fprintf(stderr, "Error: %s\n", err);
            return 1;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (SDL_Init(SDL_INIT_VIDEO | (g_audio_enabled ? SDL_INIT_AUDIO : 0)) < 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    win_h = g_use_touchbar ? SCREEN_H : GAME_H;
    surf = SDL_SetVideoMode(SCREEN_W, win_h, 16, SDL_SWSURFACE);
    if (surf == NULL) {
        fprintf(stderr, "SDL_SetVideoMode(%dx%d, 16) failed: %s\n", SCREEN_W, win_h, SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_WM_SetCaption("Worms United", "Worms");
    SDL_ShowCursor(SDL_DISABLE);

    if (g_audio_enabled) {
        SDL_AudioSpec want, have;
        memset(&want, 0, sizeof want);
        want.freq = g_audio_rate;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        want.callback = sdl_audio_cb;
        if (SDL_OpenAudio(&want, &have) < 0) {
            fprintf(stderr, "Warning: SDL_OpenAudio failed (%s), continuing without audio\n", SDL_GetError());
            g_audio_enabled = 0;
        } else {
            g_audio_rate = have.freq;
            SDL_PauseAudio(0);
        }
    }

    if (pthread_create(&gthread, NULL, game_thread_fn, &opt) != 0) {
        fprintf(stderr, "Failed to start game thread\n");
        SDL_Quit();
        return 1;
    }

    while (!g_quit && !g_game_done) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                g_quit = 1;
                break;

            case SDL_KEYDOWN:
            case SDL_KEYUP: {
                int down = (ev.type == SDL_KEYDOWN);
                if (down && ((ev.key.keysym.mod & KMOD_CTRL) && ev.key.keysym.sym == SDLK_q)) {
                    g_quit = 1;
                    break;
                }
                if (down && ((ev.key.keysym.mod & KMOD_ALT) && ev.key.keysym.sym == SDLK_F4)) {
                    g_quit = 1;
                    break;
                }
                {
                    uint32_t sc = sdlk_to_scancode(ev.key.keysym.sym);
                    if (sc != 0) rt_key_event(sc, down);
                }
                break;
            }

            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    int mx = ev.button.x;
                    int my = ev.button.y;
                    if (g_use_touchbar && my >= GAME_H) {
                        touch_in_game = 0;
                        press_touchbar_at(mx);
                    } else {
                        touch_in_game = 1;
                        touch_last_x = mx;
                        touch_last_y = my;
                        touch_moved = 0;
                        if (!rt_mouse_relative()) {
                            int fx = mx * 65535 / (SCREEN_W - 1);
                            int fy = my * 65535 / (GAME_H - 1);
                            rt_mouse_move(fx, fy);
                            g_mouse_buttons_mask |= 1;
                            rt_mouse_buttons(g_mouse_buttons_mask);
                        }
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    g_mouse_buttons_mask |= 2;
                    rt_mouse_buttons(g_mouse_buttons_mask);
                }
                break;

            case SDL_MOUSEMOTION: {
                int mx = ev.motion.x;
                int my = ev.motion.y;
                if (g_active_btn >= 0) {
                    if (g_use_touchbar && my >= GAME_H) {
                        press_touchbar_at(mx);
                    } else {
                        release_active_btn();
                    }
                } else if (touch_in_game && (ev.motion.state & SDL_BUTTON(1))) {
                    int dx = mx - touch_last_x;
                    int dy = my - touch_last_y;
                    touch_last_x = mx;
                    touch_last_y = my;
                    touch_moved += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                    if (rt_mouse_relative()) {
                        rt_mouse_motion(dx * 2, dy * 2);
                    } else {
                        int fx = mx * 65535 / (SCREEN_W - 1);
                        int fy = (my < GAME_H ? my : GAME_H - 1) * 65535 / (GAME_H - 1);
                        rt_mouse_move(fx, fy);
                    }
                }
                break;
            }

            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    if (g_active_btn >= 0) {
                        release_active_btn();
                    } else if (touch_in_game) {
                        if (rt_mouse_relative()) {
                            /* short tap without drag -> brief LMB click */
                            if (touch_moved <= 8) {
                                g_mouse_buttons_mask |= 1;
                                rt_mouse_buttons(g_mouse_buttons_mask);
                                tap_release_tick = SDL_GetTicks() + 60u;
                            }
                        } else {
                            g_mouse_buttons_mask &= ~1;
                            rt_mouse_buttons(g_mouse_buttons_mask);
                        }
                        touch_in_game = 0;
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    g_mouse_buttons_mask &= ~2;
                    rt_mouse_buttons(g_mouse_buttons_mask);
                }
                break;

            default:
                break;
            }
        }

        if (tap_release_tick != 0 && (int32_t)(SDL_GetTicks() - tap_release_tick) >= 0) {
            tap_release_tick = 0;
            g_mouse_buttons_mask &= ~1;
            rt_mouse_buttons(g_mouse_buttons_mask);
        }

        {
            int need_flip = 0;
            pthread_mutex_lock(&g_fb_lock);
            if (g_fb_dirty) {
                int y;
                if (SDL_MUSTLOCK(surf)) SDL_LockSurface(surf);
                for (y = 0; y < GAME_H; y++) {
                    memcpy((uint8_t *)surf->pixels + y * surf->pitch,
                           g_game_fb + y * SCREEN_W, SCREEN_W * 2);
                }
                if (SDL_MUSTLOCK(surf)) SDL_UnlockSurface(surf);
                g_fb_dirty = 0;
                need_flip = 1;
            }
            pthread_mutex_unlock(&g_fb_lock);

            if (g_bar_dirty) {
                draw_touchbar(surf);
                need_flip = 1;
            }
            if (need_flip) {
                SDL_Flip(surf);
            }
        }

        SDL_Delay(33);
    }

    g_quit = 1;
    pthread_join(gthread, NULL);
    if (g_audio_enabled) SDL_CloseAudio();
    SDL_Quit();
    return g_game_rc;
}
