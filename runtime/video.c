/* The SDL3 window showing what the game presents through DirectDraw, called from the
 * guest thread; its renderer shares the Direct3D path's SDL_GPU device if there is one. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "mod.h"
#include "patchlist.h"
#include "rt.h"
#ifdef RT_IOS
#include "ios_bridge.h"
#endif

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static int mode_w, mode_h, tex_w, tex_h;

/* the last frame, for the screenshot */
static uint16_t *last_frame;
static int last_w, last_h;
static int frame_w, frame_h;    /* last_frame's own size; a GPU frame changes last_w, last_h only */
static bool last_saved;
static bool cursor_shown = true;  /* applied when the window opens */
/* the last frame when the card drew it, read back only for a screenshot */
static GpuTex *last_gpu;
/* the game's focused text field (display mode pixels, width 0 for none), and how far the frame
 * is drawn higher so Android's screen keyboard leaves the field in sight */
static SDL_Rect text_field;
static float lift;
/* Android: frame pixels left of and above the frame, a camera cutout's strip kept black */
static SDL_FPoint pad;
static bool (*gui_test)(int x, int y);
static void fit_frame(bool again);
static SDL_Texture *gpu_view;           /* last_gpu wrapped for the renderer */
static GpuTex *gpu_view_of;

static bool (*key_hook)(int scancode, uint16_t mod, bool down);
static void (*click_hook)(int button, bool down, int gx, int gy);
static float pan_acc_x, pan_acc_y;
static float pinch_zoom_acc;
static float map_zoom = 1.0f;
static bool in_game_map;
static uint64_t in_game_heartbeat_us;
#define S3_SIDEBAR_W 216
#define S3_MINIMAP_TOP_X 328
#define S3_MINIMAP_BOT_Y 224

static bool is_fixed_hud_xy(int x, int y)
{
    if (x < S3_SIDEBAR_W)
        return true;
    /* Slanted parallelogram minimap overhang in top-left (328,0) -> (216,224) */
    if (y >= 0 && y < S3_MINIMAP_BOT_Y && x < S3_MINIMAP_TOP_X - y / 2)
        return true;
    return false;
}
static char toast_text[128];
static uint64_t toast_until_us;
static char title_suffix[48];
static char hud_stats_text[160];
static char hud_rendered_text[160];
static SDL_Texture *hud_tex;
static uint32_t *hud_rgba;
static int hud_pill_w, hud_pill_h;
static SDL_Texture *epx_tex;
static uint16_t *epx_buf;
static int epx_w, epx_h;
static bool epx_dirty = true;
static SDL_Texture *backdrop_tex;
static bool redraw_pending;
void options_ui_render(SDL_Renderer *renderer, int view_w, int view_h);

#if SDL_VERSION_ATLEAST(3, 4, 0)
#define PIXEL_SCALING SDL_SCALEMODE_PIXELART
#else
#define PIXEL_SCALING SDL_SCALEMODE_NEAREST
#endif

static int active_scale_filter(void)
{
    int f = settings_get(SET_SCALE_FILTER, -1);
    if (f < 0)
        return patch_on(P_SHARP_SCALING) ? SCALE_SHARP_PIXEL : SCALE_NEAREST;
    if (f > SCALE_NEAREST)
        f = SCALE_SHARP_PIXEL;
    return f;
}

static SDL_ScaleMode sdl_scale_mode_for_filter(int filter)
{
    switch (filter) {
    case SCALE_SMOOTH:    return SDL_SCALEMODE_LINEAR;
    case SCALE_NEAREST:   return SDL_SCALEMODE_NEAREST;
    case SCALE_CRISP_EPX: return PIXEL_SCALING;
    default:              return PIXEL_SCALING;
    }
}

/* Fast Scale2x / EPX 2x pixel-art upscaler on RGB565 frames: smooths isometric
 * diagonal edges on zoomed gameplay and classic 4:3 menus without introducing blur. */
static void scale2x_rgb565(const uint16_t *src, int sw, int sh, uint16_t *dst, int dst_pitch_px)
{
    for (int y = 0; y < sh; y++) {
        const uint16_t *r_up = src + (size_t)(y > 0 ? y - 1 : 0) * (size_t)sw;
        const uint16_t *r_md = src + (size_t)y * (size_t)sw;
        const uint16_t *r_dn = src + (size_t)(y + 1 < sh ? y + 1 : sh - 1) * (size_t)sw;
        uint16_t *o0 = dst + (size_t)(y * 2) * (size_t)dst_pitch_px;
        uint16_t *o1 = o0 + (size_t)dst_pitch_px;
        for (int x = 0; x < sw; x++) {
            uint16_t P = r_md[x];
            uint16_t A = r_up[x];
            uint16_t D = r_dn[x];
            uint16_t C = x > 0 ? r_md[x - 1] : P;
            uint16_t B = x + 1 < sw ? r_md[x + 1] : P;
            uint16_t e0 = P, e1 = P, e2 = P, e3 = P;
            if (C != B && A != D) {
                if (C == A) e0 = A;
                if (A == B) e1 = B;
                if (D == C) e2 = C;
                if (B == D) e3 = D;
            }
            o0[x * 2] = e0;
            o0[x * 2 + 1] = e1;
            o1[x * 2] = e2;
            o1[x * 2 + 1] = e3;
        }
    }
}

void video_set_hud_stats(const char *text)
{
    const char *s = text ? text : "";
    if (strcmp(hud_stats_text, s) != 0)
        snprintf(hud_stats_text, sizeof hud_stats_text, "%s", s);
}

void video_apply_hud_bar(void)
{
    video_request_redraw();
}

void video_apply_menu_backdrop(void)
{
    video_request_redraw();
}

void video_set_key_hook(bool (*hook)(int scancode, uint16_t mod, bool down))
{
    key_hook = hook;
}

void video_set_click_hook(void (*hook)(int button, bool down, int gx, int gy))
{
    click_hook = hook;
}

static bool map_zoom_active(void)
{
    return in_game_map && mode_h >= 768 && mode_w > S3_SIDEBAR_W + 64 && map_zoom > 1.001f;
}

static void map_zoom_src_rect(float *sx, float *sy, float *sw, float *sh)
{
    float mw = (float)(mode_w - S3_SIDEBAR_W);
    float mh = (float)mode_h;
    *sw = mw / map_zoom;
    *sh = mh / map_zoom;
    *sx = (float)S3_SIDEBAR_W + (mw - *sw) * 0.5f;
    *sy = (mh - *sh) * 0.5f;
}

static void host_to_guest_xy(int hx, int hy, int *gx, int *gy)
{
    if (!map_zoom_active() || is_fixed_hud_xy(hx, hy)) {
        *gx = hx;
        *gy = hy;
        return;
    }
    float sx, sy, sw, sh;
    map_zoom_src_rect(&sx, &sy, &sw, &sh);
    float mw = (float)(mode_w - S3_SIDEBAR_W);
    float mh = (float)mode_h;
    int x = (int)(sx + ((float)(hx - S3_SIDEBAR_W) * sw / mw) + 0.5f);
    int y = (int)(sy + ((float)hy * sh / mh) + 0.5f);
    if (x < S3_SIDEBAR_W) x = S3_SIDEBAR_W;
    if (x >= mode_w) x = mode_w - 1;
    if (y < 0) y = 0;
    if (y >= mode_h) y = mode_h - 1;
    *gx = x;
    *gy = y;
}

static void guest_to_host_xy(int gx, int gy, float *hx, float *hy)
{
    if (!map_zoom_active() || is_fixed_hud_xy(gx, gy)) {
        *hx = (float)gx;
        *hy = (float)gy;
        return;
    }
    float sx, sy, sw, sh;
    map_zoom_src_rect(&sx, &sy, &sw, &sh);
    float mw = (float)(mode_w - S3_SIDEBAR_W);
    float mh = (float)mode_h;
    *hx = (float)S3_SIDEBAR_W + ((float)gx - sx) * mw / sw;
    *hy = ((float)gy - sy) * mh / sh;
}

void video_set_map_zoom(float zoom)
{
    if (zoom < 1.0f) zoom = 1.0f;
    if (zoom > 2.5f) zoom = 2.5f;
    if (zoom < 1.01f) zoom = 1.0f;
    if (zoom == map_zoom)
        return;
    map_zoom = zoom;
    video_request_redraw();
}

float video_get_map_zoom(void)
{
    return map_zoom;
}

void video_set_in_game_map(bool active)
{
    if (active)
        in_game_heartbeat_us = host_time_us();
    else
        in_game_heartbeat_us = 0;
    if (in_game_map == active)
        return;
    in_game_map = active;
    if (!active) {
        pan_acc_x = pan_acc_y = 0.0f;
        hud_stats_text[0] = 0;
        if (map_zoom != 1.0f) {
            map_zoom = 1.0f;
            pinch_zoom_acc = 0.0f;
        }
    }
}

bool video_take_pinch_zoom(float *delta)
{
    if (pinch_zoom_acc == 0.0f)
        return false;
    *delta = pinch_zoom_acc;
    pinch_zoom_acc = 0.0f;
    return true;
}

void video_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(toast_text, sizeof toast_text, fmt, ap);
    va_end(ap);
    toast_until_us = host_time_us() + 2200000ULL;
    rt_log("hud: %s", toast_text);
}

void video_set_title_suffix(const char *suffix)
{
    snprintf(title_suffix, sizeof title_suffix, "%s", suffix ? suffix : "");
    if (!window)
        return;
    char buf[128];
    if (title_suffix[0])
        snprintf(buf, sizeof buf, "The Settlers III %s", title_suffix);
    else
        snprintf(buf, sizeof buf, "The Settlers III");
    SDL_SetWindowTitle(window, buf);
}

void video_toggle_fullscreen(void)
{
    if (!window)
        return;
    bool fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!fs) {
        SDL_SetWindowFullscreenMode(window, NULL); /* borderless desktop fullscreen */
        SDL_SetWindowFullscreen(window, true);
        video_toast("Fullscreen");
    } else {
        SDL_SetWindowFullscreen(window, false);
        video_toast("Windowed");
    }
}

bool video_take_pan(float *dx, float *dy)
{
    if (pan_acc_x == 0.0f && pan_acc_y == 0.0f)
        return false;
    *dx = pan_acc_x;
    *dy = pan_acc_y;
    pan_acc_x = pan_acc_y = 0.0f;
    return true;
}

/* The largest whole multiple of the mode that fits 80% of the desktop:
 * an 800x600 menu would be tiny on a modern screen at 1:1. */
static int window_scale(SDL_DisplayID display, int w, int h)
{
    const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(display);
    int scale = 1;
    while (dm && (scale + 1) * w <= dm->w * 4 / 5 && (scale + 1) * h <= dm->h * 4 / 5)
        scale++;
    return scale;
}

/* --display N, for a test window on another monitor than the one being played on */
static SDL_DisplayID window_display(void)
{
    if (!opt.display)
        return SDL_GetPrimaryDisplay();
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    if (!ids || opt.display < 1 || opt.display > n)
        fatal("--display %d: there are %d displays", opt.display, n);
    SDL_DisplayID id = ids[opt.display - 1];
    SDL_free(ids);
    SDL_Rect r;
    SDL_GetDisplayBounds(id, &r);
    rt_log("window on display %d, \"%s\", %dx%d at %d,%d", opt.display, SDL_GetDisplayName(id), r.w, r.h, r.x,
           r.y);
    return id;
}

void video_window_icon(SDL_Window *w)
{
    (void)w;
}

/* the size chosen in the panel; the runtime's DirectDraw takes modes up to 4096 lines and columns */
static bool chosen_size(int *w, int *h)
{
    int cw = settings_get(SET_DISPLAY_WIDTH, 0), ch = settings_get(SET_DISPLAY_HEIGHT, 0);
    if (cw < 640 || ch < 480 || cw > 4096 || ch > 4096)
        return false;
    *w = cw, *h = ch;
    return true;
}

/* The chosen display_mode; unset, the window keeps the size it opened with. A chosen size
 * holds for the 800x600 menus too, scaled into it, so the screen and the window stay put. */
void video_host_to_guest_xy(int hx, int hy, int *gx, int *gy)
{
    host_to_guest_xy(hx, hy, gx, gy);
}

void video_add_pan_delta(float dx, float dy)
{
    pan_acc_x += dx;
    pan_acc_y += dy;
}

void video_add_zoom_delta(float delta)
{
    pinch_zoom_acc += delta;
}

bool video_is_in_game_map(void)
{
    return in_game_map;
}

void video_dispatch_click_hook(int button, bool down, int gx, int gy)
{
    if (click_hook && button >= 0)
        click_hook(button, down, gx, gy);
}

bool video_dispatch_key_hook(int scancode, uint16_t mod, bool down)
{
    return key_hook && key_hook(scancode, mod, down);
}

static void show_as_chosen(int w, int h)
{
#if defined(__ANDROID__) || defined(RT_IOS)
    (void)w;
    (void)h;
    return;
#endif
    int how = settings_get(SET_DISPLAY_MODE, -1);
    if (how < 0) {
        /* When switching between 4:3 menus (800x600) and widescreen gameplay (Wx768)
         * in windowed mode, adapt the window aspect ratio cleanly if not fullscreen. */
        if (window && !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) {
            SDL_DisplayID d = SDL_GetDisplayForWindow(window);
            int s = window_scale(d, w, h);
            int tw = w * s, th = h * s;
            const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(d);
            if (dm && tw > dm->w * 9 / 10) {
                tw = dm->w * 9 / 10;
                th = tw * h / w;
            }
            if (dm && th > dm->h * 9 / 10) {
                th = dm->h * 9 / 10;
                tw = th * w / h;
            }
            SDL_SetWindowSize(window, tw, th);
        }
        return;
    }
    bool chosen = chosen_size(&w, &h);
    SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (!chosen && how == DISPLAY_FULLSCREEN) {
        /* no size chosen: the monitor's own mode, not the 4:3 mode the game ships */
        int dw, dh;
        if (video_desktop_size(&dw, &dh))
            w = dw, h = dh;
    }
    if (how == DISPLAY_WINDOW) {
        SDL_SetWindowFullscreen(window, false);
        int s = window_scale(display, w, h);
        SDL_SetWindowSize(window, w * s, h * s);
        return;
    }
    SDL_DisplayMode m;
    /* NULL is the desktop's own mode: borderless over the whole screen */
    bool exclusive = how == DISPLAY_FULLSCREEN && SDL_GetClosestFullscreenDisplayMode(display, w, h, 0.0f, false, &m);
    if (!SDL_SetWindowFullscreenMode(window, exclusive ? &m : NULL) || !SDL_SetWindowFullscreen(window, true))
        rt_log("display mode %d for %dx%d: %s", how, w, h, SDL_GetError());
}

void video_show_as_chosen(void)
{
    if (window)
        show_as_chosen(mode_w, mode_h);
}

void video_mode_size(int *w, int *h)
{
    *w = mode_w;
    *h = mode_h;
}

#ifdef __ANDROID__
/* the window's pixels beside a camera cutout, which a frame fills */
static bool screen_room(int *w, int *h)
{
    int l, t, r, b;
    if (!window || !SDL_GetWindowSizeInPixels(window, w, h))
        return false;
    android_cutout(&l, &t, &r, &b);
    *w -= l + r, *h -= t + b;
    return *w > 0 && *h > 0;
}

/* Android has one screen mode and no window: the panel offers that room's own size and smaller
 * ones of its shape down to the GUI's 600 lines, all filling it. Widths are kept to a multiple of
 * 4 (as desktop modes are) and rounded down, so the room's own size stays 1:1. */
static int screen_sizes(int (*sizes)[2], int max)
{
    static const int heights[] = {600, 720, 900, 1080, 1200, 1440, 1600, 2160};
    const int count = (int)(sizeof heights / sizeof *heights);
    int rw, rh, n = 0;
    if (!screen_room(&rw, &rh))
        return 0;
    for (int i = 0; i <= count && n < max; i++) {
        int h = i < count ? heights[i] : rh;
        if (i < count ? h >= rh && h != 600 : h <= 600)
            continue;
        int w = (int)((int64_t)rw * h / rh) & ~3;
        if (w < 800)
            w = 800;
        if (w > 4096)
            h = h * 4096 / w, w = 4096;
        sizes[n][0] = w, sizes[n][1] = h, n++;
    }
    return n;
}
#endif

/* The monitor's own mode: the size a game runs at when the player chose none; on Android the
 * screen beside a camera cutout. False before SDL opened, as in a headless run; the caller then
 * keeps the game's 1280x1024. */
bool video_desktop_size(int *w, int *h)
{
#ifdef __ANDROID__
    int s[16][2], n = screen_sizes(s, 16);
    if (n) {
        *w = s[n - 1][0], *h = s[n - 1][1];
        return true;
    }
#endif
#ifdef RT_IOS
    if (window) {
        int ow = 0, oh = 0;
        if (SDL_GetWindowSizeInPixels(window, &ow, &oh) && ow > 0 && oh > 0) {
            int l = 0, t = 0, r = 0, b = 0;
            ios_safe_area_insets(window, &l, &t, &r, &b);
            ow -= (l + r);
            if (ow < oh) {
                int tmp = ow; ow = oh; oh = tmp;
            }
            if (ow > 0 && oh > 0) {
                *w = ow;
                *h = oh;
                return true;
            }
        }
    }
#endif
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (opt.headless || !SDL_InitSubSystem(SDL_INIT_VIDEO))
            return false;
    }
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(window ? SDL_GetDisplayForWindow(window) : window_display());
    if (!m)
        return false;
    *w = m->w;
    *h = m->h;
#ifdef RT_IOS
    if (*w < *h) {
        int tmp = *w; *w = *h; *h = tmp;
    }
#endif
    return true;
}

/* The size a game runs at: the one chosen in the panel, else the monitor's own mode. On Android
 * the panel's row nearest the chosen height, so a size saved before, or on another screen, fills
 * this one too. */
bool video_game_size(int *w, int *h)
{
    if (!chosen_size(w, h))
        return video_desktop_size(w, h);
#ifdef __ANDROID__
    int s[16][2], n = screen_sizes(s, 16), best = 0;
    for (int i = 1; i < n; i++)
        if (abs(s[i][1] - *h) < abs(s[best][1] - *h))
            best = i;
    if (n)
        *w = s[best][0], *h = s[best][1];
#endif
    return true;
}

bool video_has_window_modes(void)
{
#if defined(__ANDROID__) || defined(RT_IOS)
    return false;
#else
    return true;
#endif
}

void video_gui_test(bool (*on_gui)(int x, int y)) { gui_test = on_gui; }

bool video_on_gui(int x, int y) { return gui_test && gui_test(x, y); }

static int (*speed_source)(void);

void video_speed_source(int (*speed)(void)) { speed_source = speed; }

int video_game_speed(void) { return speed_source ? speed_source() : -1; }

int video_display_modes(int (*sizes)[2], int max)
{
#ifdef __ANDROID__
    int on_screen = screen_sizes(sizes, max);
    if (on_screen)
        return on_screen;
#endif
    static const int game_modes[][2] = {{800, 600}, {1024, 768}, {1280, 1024}};
    int n = 0;
    for (int i = 0; i < 3 && n < max; i++, n++)
        sizes[n][0] = game_modes[i][0], sizes[n][1] = game_modes[i][1];
    int count = 0;
    SDL_DisplayMode **modes = NULL;
    if (SDL_WasInit(SDL_INIT_VIDEO))
        modes = SDL_GetFullscreenDisplayModes(window ? SDL_GetDisplayForWindow(window) : window_display(), &count);
    for (int i = 0; modes && i < count && n < max; i++) {
        int w = modes[i]->w, h = modes[i]->h, k = 0;
        while (k < n && (sizes[k][0] != w || sizes[k][1] != h))
            k++;
        if (k == n && w >= 800 && h >= 600 && w <= 4096 && h <= 4096)
            sizes[n][0] = w, sizes[n][1] = h, n++;
    }
    SDL_free(modes);
    /* smallest first, by area, then width */
    for (int i = 1; i < n; i++)
        for (int k = i; k > 0 && (long)sizes[k][0] * sizes[k][1] < (long)sizes[k - 1][0] * sizes[k - 1][1]; k--) {
            int t0 = sizes[k][0], t1 = sizes[k][1];
            sizes[k][0] = sizes[k - 1][0], sizes[k][1] = sizes[k - 1][1];
            sizes[k - 1][0] = t0, sizes[k - 1][1] = t1;
        }
    return n;
}

void video_set_mode(int w, int h)
{
    mode_w = w;
    mode_h = h;
    /* Switching display mode (e.g. exiting gameplay back to 800x600 menus) leaves the live map. */
    video_set_in_game_map(false);
    video_set_hud_stats("");
    if (opt.headless)
        return;
    if (!window) {
        SDL_SetHint(SDL_HINT_APP_NAME, "ReSettlered III");
        SDL_SetHint(SDL_HINT_APP_ID, "resettlered3");
#ifdef RT_IOS
        /* Use native SDL_EVENT_FINGER_* and SDL_EVENT_PEN_* instead of synthetic mouse events,
         * keeping real hardware mice/trackpads separate and Apple Pencil hover crisp. */
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#endif
        if (!SDL_Init(SDL_INIT_VIDEO))
            fatal("SDL_Init: %s", SDL_GetError());
        SDL_DisplayID display = window_display();
        int s = window_scale(display, w, h);
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetStringProperty(p, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "The Settlers III");
        SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w * s);
        SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h * s);
#ifdef __ANDROID__
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#elif defined(RT_IOS)
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);
#else
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
#endif
        window = SDL_CreateWindowWithProperties(p);
        SDL_DestroyProperties(p);
        if (!window)
            fatal("SDL window: %s", SDL_GetError());
#ifdef RT_IOS
        ios_configure_window(window);
        ios_input_init();
#endif
#if !defined(__ANDROID__) && !defined(RT_IOS)
        video_window_icon(window);
#endif
        /* Settlers III is pure 2D DirectDraw: use SDL's native 2D renderer directly. */
        renderer = SDL_CreateRenderer(window, NULL);
        if (!renderer)
            fatal("SDL renderer: %s", SDL_GetError());
        const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(display);
        const char *name = SDL_GetDisplayName(display);
        char hz[24] = "";
        if (dm && dm->refresh_rate > 0)
            snprintf(hz, sizeof hz, " at %.0f Hz", (double)dm->refresh_rate);
        if (dm)
            rt_log("screen: %s, %dx%d%s, scale %.2f; renderer %s", name ? name : "unnamed", dm->w, dm->h, hz,
                   (double)SDL_GetDisplayContentScale(display), SDL_GetRendererName(renderer));
        video_apply_vsync();
        video_show_cursor(cursor_shown);
        if (title_suffix[0])
            video_set_title_suffix(title_suffix);
        /* WM_CHAR for typed text (player names, chat); on Android/iOS only while a field has the
         * focus (video_text_field), as the screen keyboard covers the game */
#if !defined(__ANDROID__) && !defined(RT_IOS)
        SDL_StartTextInput(window);
#endif
    }
    show_as_chosen(w, h);
    fit_frame(true);
    rt_log("display mode %dx%d", w, h);
}

/* --fps: frames shown per five seconds, for comparing builds */
static void count_frame(int w, int h)
{
    if (!opt.fps)
        return;
    static uint64_t since;
    static int frames;
    uint64_t now = SDL_GetTicks();
    if (!since)
        since = now;
    if (++frames, now - since >= 5000) {
        rt_log("fps %.1f (%dx%d)", frames * 1000.0 / (double)(now - since), w, h);
        since = now;
        frames = 0;
    }
}

/* Show frame rate: once a second, how many frames the game presented, their
 * spacing with the longest gap, and what presenting took, for the corner of
 * the window. SDL's 8x8 font, so the units are the labels in every language. */
static struct {
    uint64_t start, last, gap_max, present, present_max;
    int frames, shown;          /* shown: the setting, read once a second */
    char line[2][96];
} stats = {.shown = -1};

static void stats_frame(int w, int h, bool gpu)
{
    uint64_t now = host_time_us();
    if (!stats.start)
        stats.start = now;
    if (stats.last && now - stats.last > stats.gap_max)
        stats.gap_max = now - stats.last;
    stats.last = now;
    stats.frames++;
    if (now - stats.start < 1000000)
        return;
    double secs = (double)(now - stats.start) / 1e6;
    const SDL_DisplayMode *dm = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : NULL;
    snprintf(stats.line[0], sizeof stats.line[0], "%3.0f fps  frame %4.1f ms  longest %5.1f ms",
             stats.frames / secs, secs * 1000 / stats.frames, (double)stats.gap_max / 1000);
    snprintf(stats.line[1], sizeof stats.line[1], "%dx%d %s  display %.0f Hz  present %4.1f (%4.1f) ms", w, h,
             gpu ? "gpu" : "software", dm ? dm->refresh_rate : 0.0, (double)stats.present / stats.frames / 1000,
             (double)stats.present_max / 1000);
    stats.start = now;
    stats.frames = 0;
    stats.gap_max = stats.present = stats.present_max = 0;
    stats.shown = settings_get(SET_SHOW_FPS, 0);
}

/* the lines over the frame, in screen pixels of a readable size */
static void stats_draw(void)
{
    if (stats.shown < 0)
        stats.shown = settings_get(SET_SHOW_FPS, 0);
    if (!stats.shown || !stats.line[0][0])
        return;
    /* the text goes into the game's logical picture, which SDL scales into the window */
    int ow, oh, lw, lh;
    SDL_RendererLogicalPresentation mode;
    SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode);
    float f = mode != SDL_LOGICAL_PRESENTATION_DISABLED && lw > 0 && lh > 0
                  ? SDL_min((float)ow / (float)lw, (float)oh / (float)lh) : 1.f;
    float s = (oh >= 1400 ? 3.f : oh >= 700 ? 2.f : 1.f) / f;
    SDL_SetRenderScale(renderer, s, s);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 160);
    float x = pad.x / s, y = pad.y / s;
    SDL_FRect box = {x, y, 4 + 8.f * (float)SDL_max(strlen(stats.line[0]), strlen(stats.line[1])), 24};
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 255, 255, 160, 255);
    SDL_RenderDebugText(renderer, x + 2, y + 2, stats.line[0]);
    SDL_RenderDebugText(renderer, x + 2, y + 13, stats.line[1]);
    SDL_SetRenderScale(renderer, 1, 1);
}

/* The frame keeps its aspect and fills the window, with bars if needed. On Android a frame that
 * would reach under a camera cutout moves beside it: the logical size takes in the cutout's strip,
 * which stays black. Fitted again when the size, the window or the cutout (a turned phone) changes. */
static void fit_frame(bool again)
{
    static int fitted[8];
    int cut[4] = {0}, ow = 0, oh = 0;
#ifdef __ANDROID__
    android_cutout(&cut[0], &cut[1], &cut[2], &cut[3]);
    SDL_GetWindowSizeInPixels(window, &ow, &oh);
#elif defined(RT_IOS)
    ios_safe_area_insets(window, &cut[0], &cut[1], &cut[2], &cut[3]);
    /* Keep iPad landscape edge-to-edge vertically (home indicator auto-hides); preserve
     * horizontal notch/Dynamic Island safe areas if present. */
    cut[1] = 0;
    cut[3] = 0;
    SDL_GetWindowSizeInPixels(window, &ow, &oh);
#endif
    int now[8] = {mode_w, mode_h, ow, oh, cut[0], cut[1], cut[2], cut[3]};
    if (!again && !memcmp(now, fitted, sizeof now))
        return;
    memcpy(fitted, now, sizeof now);
    pad = (SDL_FPoint){0, 0};
    int lw = mode_w, lh = mode_h, rw = ow - cut[0] - cut[2], rh = oh - cut[1] - cut[3];
    if (mode_w > 0 && mode_h > 0 && rw > 0 && rh > 0 && (cut[0] | cut[1] | cut[2] | cut[3])) {
        /* where plain letterboxing would put the frame */
        float s = SDL_min((float)ow / (float)mode_w, (float)oh / (float)mode_h);
        float x0 = ((float)ow - (float)mode_w * s) / 2, y0 = ((float)oh - (float)mode_h * s) / 2;
        if (x0 < (float)cut[0] || x0 < (float)cut[2] || y0 < (float)cut[1] || y0 < (float)cut[3]) {
            float f = SDL_min((float)rw / (float)mode_w, (float)rh / (float)mode_h);
            pad = (SDL_FPoint){(float)cut[0] / f, (float)cut[1] / f};
            lw += (int)SDL_ceilf((float)(cut[0] + cut[2]) / f);
            lh += (int)SDL_ceilf((float)(cut[1] + cut[3]) / f);
        }
    }
    SDL_SetRenderLogicalPresentation(renderer, lw, lh, SDL_LOGICAL_PRESENTATION_LETTERBOX);
}

/* Android: the frame goes up until the focused field, half its height again below it, ends
 * above the screen keyboard; never so far that the field leaves the top */
static void update_lift(void)
{
    lift = 0;
#ifdef __ANDROID__
    float covered = android_keyboard_cover();
    int ww, wh;
    float x, top;
    if (text_field.w <= 0 || covered <= 0 || !SDL_GetWindowSize(window, &ww, &wh) ||
        !SDL_RenderCoordinatesFromWindow(renderer, 0, (float)wh * (1 - covered), &x, &top))
        return;
    float bottom = (float)(text_field.y + text_field.h + text_field.h / 2);
    lift = SDL_clamp(bottom - (top - pad.y), 0, (float)text_field.y);
#endif
}

static void ensure_backdrop_tex(void)
{
    if (backdrop_tex || !renderer)
        return;
    const int bw = 256, bh = 256;
    backdrop_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, bw, bh);
    if (!backdrop_tex)
        return;
    SDL_SetTextureScaleMode(backdrop_tex, SDL_SCALEMODE_LINEAR);
    uint32_t *px = malloc((size_t)bw * bh * 4);
    if (!px)
        return;
    for (int y = 0; y < bh; y++) {
        float ny = ((float)y / (float)(bh - 1)) * 2.0f - 1.0f;
        for (int x = 0; x < bw; x++) {
            float nx = ((float)x / (float)(bw - 1)) * 2.0f - 1.0f;
            /* Chiseled slate stone grain + smooth radial vignette */
            uint32_t u = (uint32_t)(x + y) >> 1;
            uint32_t v = (uint32_t)(x - y + 512) >> 2;
            uint32_t h1 = (u * 374761393u + v * 668265263u);
            h1 = (h1 ^ (h1 >> 13)) * 1274126177u;
            int n = (int)((h1 >> 24) & 0x1f) - 16;
            float r2 = nx * nx * 0.85f + ny * ny * 0.55f;
            float vig = 1.0f - 0.55f * (r2 > 1.0f ? 1.0f : r2);
            int r = (int)((24.0f + n * 0.35f) * vig);
            int g = (int)((36.0f + n * 0.40f) * vig);
            int b = (int)((50.0f + n * 0.48f) * vig);
            if (r < 4) r = 4; if (r > 255) r = 255;
            if (g < 6) g = 6; if (g > 255) g = 255;
            if (b < 10) b = 10; if (b > 255) b = 255;
            px[(size_t)y * bw + x] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | (255u << 24);
        }
    }
    SDL_UpdateTexture(backdrop_tex, NULL, px, bw * 4);
    free(px);
}

static void draw_menu_backdrop(void)
{
    if (in_game_map || !patch_on(P_MENU_BACKDROP) || mode_w <= 0 || mode_h <= 0)
        return;
    int ow = 0, oh = 0;
    SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
    if (ow <= 0 || oh <= 0)
        return;
    /* Only paint atmospheric wings when the window is noticeably wider than the 4:3 menu */
    if ((int64_t)ow * mode_h <= (int64_t)oh * mode_w + (int64_t)oh * 24)
        return;

    ensure_backdrop_tex();
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    if (backdrop_tex) {
        SDL_FRect full = {0, 0, (float)ow, (float)oh};
        SDL_RenderTexture(renderer, backdrop_tex, NULL, &full);
    }
    float s = SDL_min((float)ow / (float)mode_w, (float)oh / (float)mode_h);
    float fw = (float)mode_w * s;
    float fh = (float)mode_h * s;
    float fx = ((float)ow - fw) * 0.5f;
    float fy = ((float)oh - fh) * 0.5f;

    /* Subtle dark drop shadow + antique gold frame around the 4:3 menu plaque */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 140);
    SDL_FRect sh = {fx - 8.0f, fy - 4.0f, fw + 16.0f, fh + 12.0f};
    SDL_RenderFillRect(renderer, &sh);
    SDL_SetRenderDrawColor(renderer, 186, 152, 64, 210);
    SDL_FRect g1 = {fx - 3.0f, fy - 3.0f, fw + 6.0f, fh + 6.0f};
    SDL_RenderRect(renderer, &g1);
    SDL_SetRenderDrawColor(renderer, 96, 74, 26, 200);
    SDL_FRect g2 = {fx - 5.0f, fy - 5.0f, fw + 10.0f, fh + 10.0f};
    SDL_RenderRect(renderer, &g2);

    fit_frame(true);
}

static void draw_frame(SDL_Texture *t)
{
    fit_frame(false);
    update_lift();
    SDL_FRect at = {pad.x, pad.y - lift, (float)mode_w, (float)mode_h};
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if (!t)
        return;
    draw_menu_backdrop();

    bool use_epx = (t == texture && active_scale_filter() == SCALE_CRISP_EPX && epx_tex && epx_w == tex_w * 2 && epx_h == tex_h * 2);
    if (t == texture && map_zoom_active()) {
        /* 1. Zoomed map viewport (EPX 2x texture when Crisp 2x is selected) */
        float sx, sy, sw, sh;
        map_zoom_src_rect(&sx, &sy, &sw, &sh);
        SDL_FRect mp_src = use_epx ? (SDL_FRect){sx * 2.0f, sy * 2.0f, sw * 2.0f, sh * 2.0f}
                                   : (SDL_FRect){sx, sy, sw, sh};
        SDL_FRect mp_dst = {pad.x + (float)S3_SIDEBAR_W, pad.y - lift, (float)(mode_w - S3_SIDEBAR_W), (float)mode_h};
        SDL_RenderTexture(renderer, use_epx ? epx_tex : t, &mp_src, &mp_dst);
        /* 2. Fixed 1:1 sidebar (0..216) */
        SDL_FRect sb_src = {0.0f, 0.0f, (float)S3_SIDEBAR_W, (float)tex_h};
        SDL_FRect sb_dst = {pad.x, pad.y - lift, (float)S3_SIDEBAR_W, (float)mode_h};
        SDL_RenderTexture(renderer, t, &sb_src, &sb_dst);
        /* 3. Fixed 1:1 slanted parallelogram minimap overhang triangle (216,0)-(328,0)-(216,224) */
        float tw = 0.0f, th = 0.0f;
        if (SDL_GetTextureSize(t, &tw, &th) && tw > 0.0f && th > 0.0f) {
            SDL_FColor white = {1.0f, 1.0f, 1.0f, 1.0f};
            float ox = pad.x, oy = pad.y - lift;
            SDL_Vertex verts[3] = {
                {{ox + (float)S3_SIDEBAR_W, oy}, white, {(float)S3_SIDEBAR_W / tw, 0.0f}},
                {{ox + (float)S3_MINIMAP_TOP_X, oy}, white, {(float)S3_MINIMAP_TOP_X / tw, 0.0f}},
                {{ox + (float)S3_SIDEBAR_W, oy + (float)S3_MINIMAP_BOT_Y}, white, {(float)S3_SIDEBAR_W / tw, (float)S3_MINIMAP_BOT_Y / th}},
            };
            SDL_RenderGeometry(renderer, t, verts, 3, NULL, 0);
        }
        return;
    }
    if (use_epx) {
        SDL_FRect part = {0, 0, (float)epx_w, (float)epx_h};
        SDL_RenderTexture(renderer, epx_tex, &part, &at);
        return;
    }
    SDL_FRect part = {0, 0, (float)tex_w, (float)tex_h};
    SDL_RenderTexture(renderer, t, t == texture ? &part : NULL, &at);
}

#ifdef __ANDROID__
/* the speed button by the frame's top right corner, in window pixels; not while a field types */
static void draw_hud(void)
{
    int speed = patch_on(P_SPEED_BUTTON) && text_field.w <= 0 ? video_game_speed() : -1;
    float x, y, d = SDL_GetWindowPixelDensity(window);
    if (speed < 0 || !SDL_RenderCoordinatesToWindow(renderer, pad.x + (float)mode_w, pad.y, &x, &y)) {
        android_hud_draw(window, renderer, -1, 0, 0);
        return;
    }
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    android_hud_draw(window, renderer, speed, x * d, y * d);
    fit_frame(true);
}
#endif

static void hud_bar_rasterize(void)
{
    if (!hud_stats_text[0])
        return;
    const int scale = 2;
    const int font_px = 11 * scale;
    int tw = gdi_measure_text(hud_stats_text, font_px, false);
    int pw = (tw / scale) + 14;
    int ph = 18;
    if (pw < 80) pw = 80;
    if (pw > 420) pw = 420;
    int rw = pw * scale, rh = ph * scale;

    if (hud_pill_w != pw || hud_pill_h != ph || !hud_rgba) {
        free(hud_rgba);
        hud_rgba = malloc((size_t)rw * (size_t)rh * 4);
        if (hud_tex) {
            SDL_DestroyTexture(hud_tex);
            hud_tex = NULL;
        }
        hud_pill_w = pw;
        hud_pill_h = ph;
    }
    if (!hud_rgba)
        return;

    /* Subtle translucent dark pill with a thin muted border */
    uint32_t bg = 12u | (18u << 8) | (26u << 16) | (156u << 24);
    uint32_t rim_col = 148u | (134u << 8) | (86u << 16) | (168u << 24);
    for (int y = 0; y < rh; y++) {
        uint32_t *row = hud_rgba + (size_t)y * (size_t)rw;
        for (int x = 0; x < rw; x++) {
            bool rim = (x < 2 || y < 2 || x >= rw - 2 || y >= rh - 2);
            row[x] = rim ? rim_col : bg;
        }
    }
    int tx = (rw - tw) / 2;
    int ty = (rh - font_px) / 2 - 1;
    uint32_t shadow = (180u << 24) | (6u << 16) | (8u << 8) | 12u;
    uint32_t text_col = (240u << 24) | (236u << 16) | (226u << 8) | 186u;
    gdi_draw_text_rgba(hud_rgba, rw, rh, tx + 1, ty + 1, hud_stats_text, font_px, false, shadow);
    gdi_draw_text_rgba(hud_rgba, rw, rh, tx, ty, hud_stats_text, font_px, false, text_col);
    snprintf(hud_rendered_text, sizeof hud_rendered_text, "%s", hud_stats_text);
}

static bool hud_bar_visible(void)
{
    if (!in_game_map)
        return false;
    /* Auto-clear if the in-game tick stopped (e.g. returned to an 800x600 menu or cutscene). */
    if (in_game_heartbeat_us && (host_time_us() - in_game_heartbeat_us) > 1000000ULL) {
        video_set_in_game_map(false);
        return false;
    }
    return patch_on(P_HUD_BAR) && hud_stats_text[0] != 0;
}

static void hud_bar_draw(void)
{
    if (!hud_bar_visible() || !renderer || mode_w <= 0)
        return;
    bool need_upload = false;
    if (strcmp(hud_rendered_text, hud_stats_text) != 0 || !hud_rgba) {
        hud_bar_rasterize();
        need_upload = true;
    }
    if (!hud_rgba || hud_pill_w <= 0)
        return;
    if (!hud_tex) {
        hud_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                    hud_pill_w * 2, hud_pill_h * 2);
        if (!hud_tex)
            return;
        SDL_SetTextureScaleMode(hud_tex, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureBlendMode(hud_tex, SDL_BLENDMODE_BLEND);
        need_upload = true;
    }
    if (need_upload)
        SDL_UpdateTexture(hud_tex, NULL, hud_rgba, hud_pill_w * 2 * 4);
    SDL_FRect dst = {
        pad.x + (float)(mode_w - hud_pill_w - 8),
        pad.y + 6.0f,
        (float)hud_pill_w,
        (float)hud_pill_h,
    };
    SDL_RenderTexture(renderer, hud_tex, NULL, &dst);
}

static void hud_bar_composite_rgb565(uint16_t *frame, int w, int h)
{
    if (!hud_bar_visible() || !frame || w <= 0 || h <= 0)
        return;
    if (strcmp(hud_rendered_text, hud_stats_text) != 0 || !hud_rgba)
        hud_bar_rasterize();
    if (!hud_rgba || hud_pill_w <= 0 || hud_pill_h <= 0)
        return;
    int rx = w - hud_pill_w - 8;
    int ry = 6;
    int rw = hud_pill_w, rh = hud_pill_h;
    int sw = rw * 2;
    for (int y = 0; y < rh; y++) {
        int dy = ry + y;
        if (dy < 0 || dy >= h) continue;
        uint16_t *row = frame + (size_t)dy * (size_t)w;
        for (int x = 0; x < rw; x++) {
            int dx = rx + x;
            if (dx < 0 || dx >= w) continue;
            uint32_t c00 = hud_rgba[(size_t)(y * 2) * sw + x * 2];
            uint32_t c10 = hud_rgba[(size_t)(y * 2) * sw + x * 2 + 1];
            uint32_t c01 = hud_rgba[(size_t)(y * 2 + 1) * sw + x * 2];
            uint32_t c11 = hud_rgba[(size_t)(y * 2 + 1) * sw + x * 2 + 1];
            int sr = (int)((c00 & 0xff) + (c10 & 0xff) + (c01 & 0xff) + (c11 & 0xff)) / 4;
            int sg = (int)(((c00 >> 8) & 0xff) + ((c10 >> 8) & 0xff) + ((c01 >> 8) & 0xff) + ((c11 >> 8) & 0xff)) / 4;
            int sb = (int)(((c00 >> 16) & 0xff) + ((c10 >> 16) & 0xff) + ((c01 >> 16) & 0xff) + ((c11 >> 16) & 0xff)) / 4;
            int sa = (int)(((c00 >> 24) & 0xff) + ((c10 >> 24) & 0xff) + ((c01 >> 24) & 0xff) + ((c11 >> 24) & 0xff)) / 4;
            uint16_t p = row[dx];
            int dr = (p >> 11 & 31) * 255 / 31;
            int dg = (p >> 5 & 63) * 255 / 63;
            int db = (p & 31) * 255 / 31;
            int or_ = (sr * sa + dr * (255 - sa) + 127) / 255;
            int og_ = (sg * sa + dg * (255 - sa) + 127) / 255;
            int ob_ = (sb * sa + db * (255 - sa) + 127) / 255;
            row[dx] = (uint16_t)(((or_ * 31 + 127) / 255) << 11 |
                                 ((og_ * 63 + 127) / 255) << 5 |
                                 ((ob_ * 31 + 127) / 255));
        }
    }
}

static void toast_draw(void)
{
    if (!toast_text[0] || host_time_us() > toast_until_us)
        return;
    int ow, oh, lw, lh;
    SDL_RendererLogicalPresentation mode;
    SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode);
    float f = mode != SDL_LOGICAL_PRESENTATION_DISABLED && lw > 0 && lh > 0
                  ? SDL_min((float)ow / (float)lw, (float)oh / (float)lh) : 1.f;
    float s = (oh >= 1400 ? 3.f : oh >= 700 ? 2.f : 1.f) / f;
    float tw = 8.f * (float)strlen(toast_text) + 12.f;
    float th = 16.f;
    float top_off = hud_bar_visible() ? 28.f : 6.f;
    float x = (pad.x + (float)mode_w) / s - tw - 6.f;
    float y = (pad.y + top_off) / s;
    SDL_SetRenderScale(renderer, s, s);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 16, 16, 20, 200);
    SDL_FRect box = {x, y, tw, th};
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 255, 224, 128, 255);
    SDL_RenderRect(renderer, &box);
    SDL_RenderDebugText(renderer, x + 6.f, y + 4.f, toast_text);
    SDL_SetRenderScale(renderer, 1, 1);
}

static void present(void)
{
    redraw_pending = false;
#ifdef __ANDROID__
    draw_hud();
#endif
    hud_bar_draw();
    stats_draw();
    toast_draw();
#ifdef RT_IOS
    ios_input_draw_hud(window, renderer, mode_w, mode_h, pad.x, pad.y);
#endif
    options_ui_render(renderer, mode_w, mode_h);
    uint64_t t0 = host_time_us();
    SDL_RenderPresent(renderer);
    uint64_t took = host_time_us() - t0;
    stats.present += took;
    if (took > stats.present_max)
        stats.present_max = took;
}

static void update_epx_texture(int w, int h)
{
    if (!renderer || !last_frame || w <= 0 || h <= 0)
        return;
    if (active_scale_filter() != SCALE_CRISP_EPX)
        return;
    int ew = w * 2, eh = h * 2;
    if (!epx_dirty && epx_tex && epx_w == ew && epx_h == eh)
        return;
    if (!epx_tex || epx_w != ew || epx_h != eh) {
        if (epx_tex)
            SDL_DestroyTexture(epx_tex);
        free(epx_buf);
        int tex_ew = (ew + 127) & ~127;
        epx_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, tex_ew, eh);
        if (!epx_tex)
            return;
        SDL_SetTextureScaleMode(epx_tex, PIXEL_SCALING);
        epx_buf = malloc((size_t)ew * (size_t)eh * 2);
        epx_w = ew;
        epx_h = eh;
    }
    if (!epx_buf)
        return;
    scale2x_rgb565(last_frame, w, h, epx_buf, ew);
    void *px;
    int pitch;
    if (SDL_LockTexture(epx_tex, NULL, &px, &pitch)) {
        for (int y = 0; y < eh; y++)
            memcpy((uint8_t *)px + (size_t)y * (size_t)pitch, epx_buf + (size_t)y * (size_t)ew, (size_t)ew * 2);
        SDL_UnlockTexture(epx_tex);
        epx_dirty = false;
    }
}

void video_request_redraw(void)
{
    redraw_pending = true;
}

void video_redraw(void)
{
    redraw_pending = false;
    if (!window)
        return;
    if (!options_ui_is_open()) {
        if (cursor_shown)
            SDL_ShowCursor();
        else
            SDL_HideCursor();
    }
    if (!renderer)
        return;
    SDL_Texture *t = last_gpu ? gpu_view : texture;
    if (t) {
        if (t == texture && active_scale_filter() == SCALE_CRISP_EPX && last_frame)
            update_epx_texture(tex_w, tex_h);
        draw_frame(t);
        present();
    }
}

void video_apply_scaling(void)
{
    epx_dirty = true;
    if (texture) {
        SDL_SetTextureScaleMode(texture, sdl_scale_mode_for_filter(active_scale_filter()));
        video_request_redraw();
    }
}

void video_apply_show_fps(void)
{
    stats.shown = settings_get(SET_SHOW_FPS, 0);
    video_request_redraw();
}

void video_present_gpu(GpuTex *t, int w, int h)
{
    last_gpu = t;
    last_w = w;
    last_h = h;
    last_saved = false;
    count_frame(w, h);
    stats_frame(w, h, true);
    gpu_flush();
    if (renderer) {
        if (gpu_view_of != t) {
            if (gpu_view)
                SDL_DestroyTexture(gpu_view);
            SDL_PropertiesID props = SDL_CreateProperties();
            SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, gpu_tex_handle(t));
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
            gpu_view = SDL_CreateTextureWithProperties(renderer, props);
            SDL_DestroyProperties(props);
            if (!gpu_view)
                fatal("showing a GPU frame: %s", SDL_GetError());
            SDL_SetTextureScaleMode(gpu_view, PIXEL_SCALING);
            gpu_view_of = t;
        }
        draw_frame(gpu_view);
        present();
    }
    video_pump();
}

/* gpu.c: a texture goes away; forget it if it was the frame shown */
void video_gpu_freed(GpuTex *t)
{
    if (gpu_view_of == t) {
        SDL_DestroyTexture(gpu_view);
        gpu_view = NULL;
        gpu_view_of = NULL;
    }
    if (last_gpu == t && !last_saved && opt.screenshot) {
        /* keep the picture for a screenshot at exit */
        uint16_t *f = realloc(last_frame, (size_t)last_w * last_h * 2);
        if (f) {
            last_frame = f;
            frame_w = last_w;
            frame_h = last_h;
            gpu_download_rgb565(t, last_frame);
        }
    }
    if (last_gpu == t)
        last_gpu = NULL;
}

static void present_rgb565_host(const uint16_t *src_pixels, int pitch_bytes, int w, int h)
{
    last_gpu = NULL;
    if (!last_frame || frame_w != w || frame_h != h) {
        free(last_frame);
        last_frame = malloc((size_t)w * h * 2);
        if (!last_frame)
            fatal("out of memory for a %dx%d frame", w, h);
        frame_w = w;
        frame_h = h;
    }
    last_w = w;
    last_h = h;
    last_saved = false;
    count_frame(w, h);
    stats_frame(w, h, false);
    for (int y = 0; y < h; y++)
        memcpy(last_frame + (size_t)y * w, (const uint8_t *)src_pixels + (size_t)y * (size_t)pitch_bytes,
               (size_t)w * 2);
    if (!renderer)
        return;
    if (!texture || tex_w != w || tex_h != h) {
        if (texture)
            SDL_DestroyTexture(texture);
        /* rows of a multiple of 256 bytes, for the reason at gpu.c's row_align */
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, (w + 127) & ~127, h);
        if (!texture)
            fatal("SDL texture: %s", SDL_GetError());
        SDL_SetTextureScaleMode(texture, sdl_scale_mode_for_filter(active_scale_filter()));
        tex_w = w;
        tex_h = h;
    }
    void *px;
    int to;
    if (!SDL_LockTexture(texture, NULL, &px, &to))
        fatal("SDL texture: %s", SDL_GetError());
    for (int y = 0; y < h; y++) {
        const uint16_t *in = last_frame + (size_t)y * w;
        uint16_t *out = (uint16_t *)((uint8_t *)px + (size_t)y * to);
        memcpy(out, in, (size_t)w * 2);
        /* scaling blends the last column with its neighbour */
        if (w & 127)
            out[w] = in[w - 1];
    }
    SDL_UnlockTexture(texture);
    epx_dirty = true;
    update_epx_texture(w, h);
    draw_frame(texture);
    present();
}

void video_present_rgb565(uint32_t pixels, int pitch, int w, int h)
{
    present_rgb565_host((const uint16_t *)MEM_PTR(pixels), pitch, w, h);
    video_pump();
}

void video_present_host_rgb565(const uint16_t *pixels, int w, int h)
{
    present_rgb565_host(pixels, w * 2, w, h);
}

/* Scripted clicks: press at the given time, release 100 ms later, so
 * the game sees the button down for a few frames as with a real click. */
typedef struct {
    unsigned ms;
    int x, y, stage;            /* 0 waiting, 1 pressed, 2 done */
} Click;

#define MAX_CLICKS 32
static Click clicks[MAX_CLICKS];
static int nclicks;

/* Scripted typing (--type MS:TEXT): each character as key down, WM_CHAR
 * and key up; '|' is Enter */
typedef struct {
    unsigned ms;
    char text[64];
    bool done;
} Typing;

static Typing typings[MAX_CLICKS];
static int ntypings;

void video_add_typing(unsigned ms, const char *text)
{
    if (ntypings == MAX_CLICKS)
        fatal("more than %d --type options", MAX_CLICKS);
    typings[ntypings].ms = ms;
    snprintf(typings[ntypings].text, sizeof typings[ntypings].text, "%s", text);
    ntypings++;
}

static void run_typings(void)
{
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < ntypings; i++) {
        Typing *t = &typings[i];
        if (t->done || now < t->ms)
            continue;
        t->done = true;
        rt_log("--type %u:%s", t->ms, t->text);
        for (const char *c = t->text; *c; c++) {
            if (*c == '|') {
                window_key(0x0d, 0x1c, false, true, false);
                window_char('\r');
                window_key(0x0d, 0x1c, false, false, false);
                continue;
            }
            int vk = *c >= 'a' && *c <= 'z' ? *c - 'a' + 'A' : (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ? *c : 0;
            if (vk)
                window_key(vk, 0, false, true, false);
            window_char((uint8_t)*c);
            if (vk)
                window_key(vk, 0, false, false, false);
        }
    }
}

void video_add_click(unsigned ms, int x, int y)
{
    if (nclicks == MAX_CLICKS)
        fatal("more than %d --click options", MAX_CLICKS);
    clicks[nclicks++] = (Click){ms, x, y, 0};
}

/* Scripted right-button drags (--drag MS:X,Y:DX,DY): press at X,Y, move by DX,DY every
 * 16 ms for a second from wherever the game put the pointer, then release. */
typedef struct {
    unsigned ms;
    int x, y, dx, dy, stage;    /* 0 waiting, 1 held, 2 done */
    uint64_t last;
} Drag;

static Drag drags[MAX_CLICKS];
static int ndrags;

void video_add_drag(unsigned ms, int x, int y, int dx, int dy)
{
    if (ndrags == MAX_CLICKS)
        fatal("more than %d --drag options", MAX_CLICKS);
    drags[ndrags++] = (Drag){ms, x, y, dx, dy, 0, 0};
}

static void run_drags(void)
{
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < ndrags; i++) {
        Drag *d = &drags[i];
        if (d->stage == 0 && now >= d->ms) {
            rt_log("--drag %u:%d,%d:%d,%d", d->ms, d->x, d->y, d->dx, d->dy);
            window_mouse_move(d->x, d->y);
            window_mouse_button(1, true);
            d->stage = 1;
            d->last = now;
        } else if (d->stage == 1 && now >= d->ms + 1000) {
            window_mouse_button(1, false);
            d->stage = 2;
        } else if (d->stage == 1 && now >= d->last + 16) {
            int cx, cy;
            window_cursor(&cx, &cy);
            dinput_mouse_delta(d->dx, d->dy);
            window_mouse_move(cx + d->dx, cy + d->dy);
            d->last = now;
        }
    }
}

/* --wheel MS:X,Y:N: the pointer to X,Y, then N notches of the wheel */
typedef struct {
    unsigned ms;
    int x, y, notches;
    bool done;
} Wheel;

static Wheel wheels[MAX_CLICKS];
static int nwheels;

void video_add_wheel(unsigned ms, int x, int y, int notches)
{
    if (nwheels == MAX_CLICKS)
        fatal("more than %d --wheel options", MAX_CLICKS);
    wheels[nwheels++] = (Wheel){ms, x, y, notches, false};
}

static void run_wheels(void)
{
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < nwheels; i++) {
        Wheel *w = &wheels[i];
        if (!w->done && now >= w->ms) {
            rt_log("--wheel %u:%d,%d:%d", w->ms, w->x, w->y, w->notches);
            if (options_ui_is_open()) {
                options_ui_handle_wheel((float)w->notches);
            } else {
                window_mouse_move(w->x, w->y);
                window_mouse_wheel(w->notches);
            }
            w->done = true;
        }
    }
}

typedef struct {
    unsigned ms;
    float dx, dy;
    bool done;
} ScriptPan;

static ScriptPan pans[MAX_CLICKS];
static int npans;

void video_add_pan(unsigned ms, float dx, float dy)
{
    if (npans == MAX_CLICKS)
        fatal("more than %d --pan options", MAX_CLICKS);
    pans[npans++] = (ScriptPan){ms, dx, dy, false};
}

static void run_pans(void)
{
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < npans; i++) {
        ScriptPan *p = &pans[i];
        if (!p->done && now >= p->ms) {
            rt_log("--pan %u:%.2f,%.2f", p->ms, (double)p->dx, (double)p->dy);
            pan_acc_x += p->dx;
            pan_acc_y += p->dy;
            p->done = true;
        }
    }
}

static void run_clicks(void)
{
    run_drags();
    run_wheels();
    run_pans();
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < nclicks; i++) {
        Click *c = &clicks[i];
        if (c->stage == 0 && now >= c->ms) {
            rt_log("--click %u:%d,%d", c->ms, c->x, c->y);
            if (options_ui_is_open()) {
                options_ui_handle_mouse_move(c->x, c->y, mode_w, mode_h);
                options_ui_handle_mouse_button(0, true, c->x, c->y, mode_w, mode_h);
            } else {
                window_mouse_move(c->x, c->y);
                window_mouse_button(0, true);
            }
            c->stage = 1;
        } else if (c->stage == 1 && now >= c->ms + 100) {
            if (options_ui_is_open())
                options_ui_handle_mouse_button(0, false, c->x, c->y, mode_w, mode_h);
            else
                window_mouse_button(0, false);
            c->stage = 2;
        }
    }
}

/* SDL key to Windows virtual key: letters by the layout (the key typing 'z' is VK_Z),
 * the rest by position; *ext marks the keys Windows flags as extended. */
static int virtual_key(const SDL_KeyboardEvent *k, bool *ext)
{
    *ext = false;
    SDL_Keycode kc = k->key;
    if (kc >= 'a' && kc <= 'z')
        return (int)(kc - 'a' + 'A');
    SDL_Scancode s = k->scancode;
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z)
        return 'A' + (s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9)
        return '1' + (s - SDL_SCANCODE_1);
    if (s == SDL_SCANCODE_0)
        return '0';
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12)
        return 0x70 + (s - SDL_SCANCODE_F1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9)
        return 0x61 + (s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_RETURN: return 0x0d;
    case SDL_SCANCODE_KP_ENTER: *ext = true; return 0x0d;
    case SDL_SCANCODE_ESCAPE: return 0x1b;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_RCTRL: *ext = true; return 0x11;
    case SDL_SCANCODE_LCTRL: return 0x11;
    case SDL_SCANCODE_RALT: *ext = true; return 0x12;
    case SDL_SCANCODE_LALT: return 0x12;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6a;
    case SDL_SCANCODE_KP_PLUS: return 0x6b;
    case SDL_SCANCODE_KP_MINUS: return 0x6d;
    case SDL_SCANCODE_KP_PERIOD: return 0x6e;
    case SDL_SCANCODE_KP_DIVIDE: *ext = true; return 0x6f;
    case SDL_SCANCODE_PAGEUP: *ext = true; return 0x21;
    case SDL_SCANCODE_PAGEDOWN: *ext = true; return 0x22;
    case SDL_SCANCODE_END: *ext = true; return 0x23;
    case SDL_SCANCODE_HOME: *ext = true; return 0x24;
    case SDL_SCANCODE_LEFT: *ext = true; return 0x25;
    case SDL_SCANCODE_UP: *ext = true; return 0x26;
    case SDL_SCANCODE_RIGHT: *ext = true; return 0x27;
    case SDL_SCANCODE_DOWN: *ext = true; return 0x28;
    case SDL_SCANCODE_INSERT: *ext = true; return 0x2d;
    case SDL_SCANCODE_DELETE: *ext = true; return 0x2e;
    default: return 0;
    }
}

/* the PC (set 1) scan code Windows reports in lParam, for the keys games
 * look at; 0 for the rest */
static int pc_scancode(SDL_Scancode s)
{
    static const struct { SDL_Scancode s; uint8_t pc; } map[] = {
        {SDL_SCANCODE_ESCAPE, 0x01}, {SDL_SCANCODE_RETURN, 0x1c}, {SDL_SCANCODE_SPACE, 0x39},
        {SDL_SCANCODE_BACKSPACE, 0x0e}, {SDL_SCANCODE_TAB, 0x0f}, {SDL_SCANCODE_LSHIFT, 0x2a},
        {SDL_SCANCODE_RSHIFT, 0x36}, {SDL_SCANCODE_LCTRL, 0x1d}, {SDL_SCANCODE_RCTRL, 0x1d},
        {SDL_SCANCODE_LALT, 0x38}, {SDL_SCANCODE_RALT, 0x38}, {SDL_SCANCODE_UP, 0x48},
        {SDL_SCANCODE_DOWN, 0x50}, {SDL_SCANCODE_LEFT, 0x4b}, {SDL_SCANCODE_RIGHT, 0x4d},
        {SDL_SCANCODE_F1, 0x3b}, {SDL_SCANCODE_F2, 0x3c}, {SDL_SCANCODE_F3, 0x3d}, {SDL_SCANCODE_F4, 0x3e},
        {SDL_SCANCODE_F5, 0x3f}, {SDL_SCANCODE_F6, 0x40}, {SDL_SCANCODE_F7, 0x41}, {SDL_SCANCODE_F8, 0x42},
        {SDL_SCANCODE_F9, 0x43}, {SDL_SCANCODE_F10, 0x44}, {SDL_SCANCODE_F11, 0x57}, {SDL_SCANCODE_F12, 0x58},
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].s == s)
            return map[i].pc;
    return 0;
}

/* UTF-8 text from SDL as WM_CHAR in Windows-1252, the game's code page;
 * characters outside it are dropped */
static void post_text(const char *t)
{
    static const uint16_t high[32] = {
        0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
        0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e,
        0x0178,
    };
    while (*t) {
        Uint32 cp = SDL_StepUTF8(&t, NULL);
        if (cp == '\b')
            continue;
        if (cp < 0x80 || (cp >= 0xa0 && cp <= 0xff)) {
            window_char((uint8_t)cp);
            continue;
        }
        for (int i = 0; i < 32; i++)
            if (high[i] && high[i] == cp)
                window_char((uint8_t)(0x80 + i));
    }
}

static int clamp_i(int v, int n) { return v < 0 ? 0 : v >= n ? n - 1 : v; }

/* the game pumps its queue every frame, so a test run ends there */
static void end_test_run(void)
{
    if (opt.exit_after_ms && SDL_GetTicks() >= opt.exit_after_ms) {
        rt_log("--exit-after %u reached", opt.exit_after_ms);
        exit(0);
    }
}

void video_game_menu(void)
{
}

void video_apply_vsync(void)
{
    int on = settings_get(SET_VSYNC, 1) != 0;
    if (renderer && !SDL_SetRenderVSync(renderer, on))
        rt_log("vsync %s: %s", on ? "on" : "off", SDL_GetError());
}

void video_show_cursor(bool show)
{
    cursor_shown = show;
    if (!window)
        return;
    if (options_ui_is_open() || show)
        SDL_ShowCursor();
    else
        SDL_HideCursor();
}

/* SDL reports the warp as the motion Windows sends after SetCursorPos. Only with
 * the input focus: Windows would take the pointer from whatever the player switched to. */
static bool warp_ignore;
static int warp_target_x, warp_target_y;
static uint64_t warp_until_us;
static int last_host_mx, last_host_my;
static float di_rel_x, di_rel_y;

void video_warp_mouse(int x, int y)
{
    if (!window || !(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS))
        return;
    float hx, hy, wx, wy;
    guest_to_host_xy(x, y, &hx, &hy);
    if (SDL_RenderCoordinatesToWindow(renderer, hx + pad.x + 0.5f, hy + pad.y + 0.5f, &wx, &wy)) {
        warp_ignore = true;
        warp_target_x = (int)(hx + 0.5f);
        warp_target_y = (int)(hy + 0.5f);
        warp_until_us = host_time_us() + 100000;
        SDL_WarpMouseInWindow(window, wx, wy);
    }
}

void video_unpin_mouse(int x, int y)
{
    float hx, hy;
    guest_to_host_xy(x, y, &hx, &hy);
    if (abs(last_host_mx - (int)(hx + 0.5f)) > 2 || abs(last_host_my - (int)(hy + 0.5f)) > 2)
        video_warp_mouse(x, y);
}

void video_text_field(int x, int y, int w, int h)
{
    bool had = text_field.w > 0;
    if (had != (w > 0))
        DEBUG("text field %s at %d,%d %dx%d", w > 0 ? "focused" : "left", x, y, w, h);
    text_field = (SDL_Rect){x, y, w, h};
#if defined(__ANDROID__) || defined(RT_IOS)
    if (window && had != (w > 0)) {
#ifdef RT_IOS
        ios_set_keyboard_visible(window, w > 0);
#else
        if (w > 0)
            SDL_StartTextInput(window);
        else
            SDL_StopTextInput(window);
#endif
    }
#endif
}

void video_pump(void)
{
    end_test_run();
    dplay_poll();
    winmm_poll();
    mci_media_tick();
    options_ui_tick();
#ifdef RT_IOS
    ios_input_tick(window, mode_w, mode_h);
#endif
    run_clicks();
    run_typings();
    window_scroll_keys();
    if (!window)
        return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
#ifdef __ANDROID__
        /* Keep SDL's touch mouse for launcher pages, including the in-game menu. */
        if ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
             e.button.which == SDL_TOUCH_MOUSEID))
            continue;
#endif
#ifdef RT_IOS
        if (ios_input_handle_event(&e, window, renderer, mode_w, mode_h, pad.x, pad.y, lift))
            continue;
        if ((e.type == SDL_EVENT_MOUSE_MOTION &&
             (e.motion.which == SDL_TOUCH_MOUSEID || e.motion.which == SDL_PEN_MOUSEID)) ||
            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
             (e.button.which == SDL_TOUCH_MOUSEID || e.button.which == SDL_PEN_MOUSEID)))
            continue;
#endif
        switch (e.type) {
#ifdef RT_IOS
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            ios_input_cancel();
            audio_set_muted(true);
            qol_on_focus(false);
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            audio_set_muted(false);
            qol_on_focus(true);
            fit_frame(true);
            redraw_pending = true;
            break;
#endif
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            fit_frame(false);
            redraw_pending = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
#ifdef __ANDROID__
            android_cancel_touch();
            android_hud_cancel();
#elif defined(RT_IOS)
            ios_input_cancel();
#endif
            di_rel_x = di_rel_y = 0.0f;
            if (patch_on(P_MUTE_UNFOCUSED))
                audio_set_muted(true);
            qol_on_focus(false);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (patch_on(P_MUTE_UNFOCUSED))
                audio_set_muted(false);
            qol_on_focus(true);
            break;
        case SDL_EVENT_QUIT:
            /* the game decides what closing means, as with Alt+F4 */
            window_post(0x10, 0, 0);    /* WM_CLOSE */
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            bool ext;
#ifdef __ANDROID__
            if (e.key.scancode == SDL_SCANCODE_AC_BACK)
                e.key.scancode = SDL_SCANCODE_ESCAPE;
#endif
            bool down = e.type == SDL_EVENT_KEY_DOWN;
            bool hmod = HOST_MOD_DOWN(e.key.mod);
            bool cmd = (e.key.mod & SDL_KMOD_GUI) != 0;
            bool alt = (e.key.mod & SDL_KMOD_ALT) != 0;
            if (down && !e.key.repeat) {
                /* macOS (Cmd) & Linux (Ctrl) desktop window shortcuts */
                if ((hmod && e.key.scancode == SDL_SCANCODE_F) ||
                    (alt && (e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER))) {
                    video_toggle_fullscreen();
                    break;
                }
                if (hmod && e.key.scancode == SDL_SCANCODE_Q) {
                    window_post(0x10, 0, 0); /* WM_CLOSE */
                    break;
                }
                if (cmd && e.key.scancode == SDL_SCANCODE_M) {
                    SDL_MinimizeWindow(window);
                    break;
                }
                if (hmod && e.key.scancode == SDL_SCANCODE_COMMA) {
                    options_ui_toggle();
                    break;
                }
            }
            if (options_ui_handle_key((int)e.key.scancode, e.key.mod, down))
                break;
            if (key_hook && key_hook((int)e.key.scancode, e.key.mod, down))
                break;
            /* Do not leak macOS Cmd+<key> shortcuts as raw in-game letter keys,
             * while preserving Ctrl+1..9 control groups on Linux/non-Apple. */
            if (cmd)
                break;
            int vk = virtual_key(&e.key, &ext);
            if (vk)
                window_key(vk, pc_scancode(e.key.scancode), ext, down, e.key.repeat);
            /* Windows also sends WM_CHAR for Backspace, Tab, Enter and Escape, which SDL leaves out
             * of its text: the game's fields delete, take or drop what was typed with them. With
             * Alt it would be WM_SYSCHAR. */
            if (down && !alt && (vk == 0x08 || vk == 0x09 || vk == 0x0d || vk == 0x1b))
                window_char((uint8_t)vk);
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            if (options_ui_handle_text(e.text.text))
                break;
            post_text(e.text.text);
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            SDL_ConvertEventToRenderCoordinates(renderer, &e);
            int mx = clamp_i((int)(e.motion.x - pad.x), mode_w);
            int my = clamp_i((int)(e.motion.y + lift - pad.y), mode_h);
            last_host_mx = mx;
            last_host_my = my;
            if (options_ui_handle_mouse_move(mx, my, mode_w, mode_h))
                break;
            bool from_warp = false;
            if (warp_ignore) {
                if (host_time_us() > warp_until_us) {
                    warp_ignore = false;
                } else if (abs(mx - warp_target_x) <= 2 && abs(my - warp_target_y) <= 2) {
                    warp_ignore = false;
                    from_warp = true;
                    di_rel_x = di_rel_y = 0.0f;
                }
            }
            if (!from_warp) {
                float zscale = map_zoom_active() ? (1.0f / map_zoom) : 1.0f;
                di_rel_x += e.motion.xrel * zscale;
                di_rel_y += e.motion.yrel * zscale;
                int dx = (int)di_rel_x, dy = (int)di_rel_y;
                di_rel_x -= (float)dx;
                di_rel_y -= (float)dy;
                if (dx || dy)
                    dinput_mouse_delta(dx, dy);
            }
            int gx, gy;
            host_to_guest_xy(mx, my, &gx, &gy);
            window_mouse_move(gx, gy);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            /* SDL numbers left, middle, right; Windows left, right, middle */
            int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1
                    : e.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
            SDL_ConvertEventToRenderCoordinates(renderer, &e);
            int mx = clamp_i((int)(e.button.x - pad.x), mode_w);
            int my = clamp_i((int)(e.button.y + lift - pad.y), mode_h);
            last_host_mx = mx;
            last_host_my = my;
            di_rel_x = di_rel_y = 0.0f;
            bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (options_ui_handle_mouse_button(b, down, mx, my, mode_w, mode_h))
                break;
            int gx, gy;
            host_to_guest_xy(mx, my, &gx, &gy);
            window_mouse_move(gx, gy);
            window_mouse_button(b, down);
            if (click_hook && b >= 0)
                click_hook(b, down, gx, gy);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            if (options_ui_is_open()) {
                options_ui_handle_wheel(e.wheel.y);
                break;
            }
            SDL_Keymod mods = SDL_GetModState();
            bool zoom_mod = (mods & (SDL_KMOD_GUI | SDL_KMOD_CTRL)) != 0;
            if (in_game_map && patch_on(P_MAP_ZOOM) && (zoom_mod || !patch_on(P_TWO_FINGER_PAN))) {
                float wy = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
                pinch_zoom_acc += wy * 0.12f;
                break;
            }
            if (in_game_map && patch_on(P_TWO_FINGER_PAN)) {
                /* SDL3 wheel x is positive right, y is positive up (away from user);
                 * on macOS Natural Scrolling, dragging fingers right yields x < 0 (viewport left)
                 * and dragging fingers up yields y < 0 (viewport down -> +dy). */
                pan_acc_x += e.wheel.x;
                pan_acc_y -= e.wheel.y;
            }
            if (!in_game_map) {
                /* Forward smooth fractional wheel deltas to Win32 WM_MOUSEWHEEL for
                 * S3's scrollable lists and text boxes, preserving OS scroll direction. */
                static float wheel_acc;
                wheel_acc += e.wheel.y * 120.0f;
                int delta = (int)wheel_acc;
                if (delta) {
                    wheel_acc -= (float)delta;
                    window_wheel_delta(delta);
                }
            }
            break;
        }
#if SDL_VERSION_ATLEAST(3, 4, 0)
        case SDL_EVENT_PINCH_UPDATE:
            if (!options_ui_is_open() && in_game_map && patch_on(P_MAP_ZOOM) && e.pinch.scale > 0.0f)
                pinch_zoom_acc += (e.pinch.scale - 1.0f);
            break;
#endif
        default:
            break;
        }
    }
    if (redraw_pending) {
        redraw_pending = false;
        video_redraw();
    }
}

char *video_pref_path(void)
{
    char *p = SDL_GetPrefPath("", "ReSettlered3");
    if (!p)
        fatal("no folder for user data: %s; give one with --user-dir", SDL_GetError());
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\'))
        p[--n] = 0;
    return p;
}

/* 24-bit bottom-up BMP: no library needed, and every viewer opens it */
void video_save_screenshot(void)
{
    /* a stop calls this, and exit() then again */
    if (!opt.screenshot || last_saved || (!last_frame && !last_gpu))
        return;
    if (last_gpu) {
        uint16_t *f = realloc(last_frame, (size_t)last_w * last_h * 2);
        if (!f)
            return;
        last_frame = f;
        frame_w = last_w;
        frame_h = last_h;
        gpu_download_rgb565(last_gpu, last_frame);
    }
    last_saved = true;
    FILE *f = fopen(opt.screenshot, "wb");
    if (!f) {
        rt_log("cannot write the screenshot %s", opt.screenshot);
        return;
    }
    uint32_t row = ((uint32_t)last_w * 3 + 3) & ~3u, size = 54 + row * (uint32_t)last_h;
    uint8_t hdr[54] = {'B', 'M'};
    uint32_t v[] = {size, 0, 54, 40, (uint32_t)last_w, (uint32_t)last_h};
    memcpy(hdr + 2, &v[0], 4);
    memcpy(hdr + 10, &v[2], 4);
    memcpy(hdr + 14, &v[3], 4);
    memcpy(hdr + 18, &v[4], 4);
    memcpy(hdr + 22, &v[5], 4);
    hdr[26] = 1;    /* planes */
    hdr[28] = 24;   /* bits per pixel */
    fwrite(hdr, 1, sizeof hdr, f);
    uint16_t *shot_buf = last_frame;
    uint16_t *overlay_copy = NULL;
    if (options_ui_is_open() || hud_bar_visible() || (map_zoom_active() && last_w == mode_w && last_h == mode_h)) {
        overlay_copy = malloc((size_t)last_w * (size_t)last_h * 2);
        if (overlay_copy) {
            memcpy(overlay_copy, last_frame, (size_t)last_w * (size_t)last_h * 2);
            if (map_zoom_active() && last_w == mode_w && last_h == mode_h) {
                float sx, sy, sw, sh;
                map_zoom_src_rect(&sx, &sy, &sw, &sh);
                float mw = (float)(last_w - S3_SIDEBAR_W);
                float mh = (float)last_h;
                for (int y = 0; y < last_h; y++) {
                    int src_y = (int)(sy + ((float)y * sh / mh));
                    if (src_y < 0) src_y = 0;
                    if (src_y >= last_h) src_y = last_h - 1;
                    for (int x = S3_SIDEBAR_W; x < last_w; x++) {
                        if (is_fixed_hud_xy(x, y))
                            continue;
                        int src_x = (int)(sx + ((float)(x - S3_SIDEBAR_W) * sw / mw));
                        if (src_x < S3_SIDEBAR_W) src_x = S3_SIDEBAR_W;
                        if (src_x >= last_w) src_x = last_w - 1;
                        overlay_copy[(size_t)y * last_w + x] = last_frame[(size_t)src_y * last_w + src_x];
                    }
                }
            }
            if (hud_bar_visible())
                hud_bar_composite_rgb565(overlay_copy, last_w, last_h);
            if (options_ui_is_open())
                options_ui_composite_rgb565(overlay_copy, last_w, last_h);
            shot_buf = overlay_copy;
        }
    }
    uint8_t *line = calloc(1, row);
    for (int y = last_h - 1; y >= 0; y--) {
        for (int x = 0; x < last_w; x++) {
            uint16_t p = shot_buf[(size_t)y * last_w + x];
            uint8_t r = (uint8_t)((p >> 11) & 31), g = (uint8_t)((p >> 5) & 63), b = (uint8_t)(p & 31);
            line[3 * x] = (uint8_t)(b << 3 | b >> 2);
            line[3 * x + 1] = (uint8_t)(g << 2 | g >> 4);
            line[3 * x + 2] = (uint8_t)(r << 3 | r >> 2);
        }
        fwrite(line, 1, row, f);
    }
    free(line);
    free(overlay_copy);
    fclose(f);
    rt_log("screenshot %dx%d written to %s", last_w, last_h, opt.screenshot);
}
