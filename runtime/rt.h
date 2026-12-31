/* Declarations shared by the runtime's files. */
#ifndef S4R_RT_H
#define S4R_RT_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"
#include "module.h"
/* Not under TinyCC: tcc/runtime/ gets the runtime's headers without common/,
 * and the patches TinyCC compiles use nothing from compat.h */
#ifndef __TINYC__
#include "../common/compat.h"
#endif

#ifdef __MINGW32__
#define RT_PRINTF(a, b) __attribute__((format(gnu_printf, a, b)))
#else
#define RT_PRINTF(a, b) __attribute__((format(printf, a, b)))
#endif

/* guest memory map */
#define STACK_TOP 0x00200000u           /* main thread, grows down */
#define STACK_SIZE 0x00100000u
#define TEB_ADDR 0x7ffde000u
#define PEB_ADDR 0x7ffdf000u
#define REGION_LO 0x40000000u           /* VirtualAlloc and the heaps */
#ifdef RT_IOS
#define REGION_HI 0x60000000u           /* 512 MiB arena fits comfortably in iOS VA space */
#else
#define REGION_HI 0x78000000u
#endif
#define NATIVE_LO 0xfff00000u           /* magic addresses of native functions */
#define NATIVE_SLOT 4u
#define NATIVE_MAX ((0u - NATIVE_LO) / NATIVE_SLOT)
#define RT_RETURN 0xffeffff0u           /* return address of calls the runtime makes */
#define NATIVE_HMODULE 0x7f000000u      /* pseudo handles of native DLLs, 64 KiB apart */

/* Where the game believes it is installed: paths below it map to the game
 * folder (read-only) and the user folder. */
#define GUEST_ROOT "C:\\Settlers3"

/* host path buffer: the data folder (up to 1099 bytes) plus a guest path */
#define VFS_HOST_MAX 2048u

/* main.c */
typedef struct {
    const char *game_dir;
    const char *user_dir;
    bool headless;
    const char *screenshot;     /* BMP file for the last frame */
    unsigned exit_after_ms;     /* tests: leave after this long, 0 never */
    const char *gen_dir;        /* make tcc: the generated sources to compile */
    bool fps;                   /* log the frames shown per second */
    const char *wav;            /* tests: a copy of the sound output */
    int display;                /* the window opens on this display (1 = SDL's first), 0 the primary */
    const char *script;         /* the launcher window's test script */
    bool launched;              /* started by the launcher window: it shows the errors */
    int verbose;                /* -v: 1 debug lines too, 2 trace lines too (the launcher's Log setting) */
    const char *sync_log;       /* --sync-log FILE: a line per tick of the simulation (patches/s4/sync.c) */
    int lan_test;               /* --lan-test N: copy N (1 to 9) of a LAN on 127.0.0.1 (win32/ws2_32.c) */
    char **argv;                /* the command line, for a restart */
} Options;
extern RT_DATA Options opt;
/* The game's exit code that has the launcher start it again (the Patches page in the
 * game); without the launcher, rt_restart starts the program itself. */
#define RT_EXIT_RESTART 75
void rt_restart(void);
/* version.c: the git revision ("+" for changes not committed), the
 * commit's time and the build's in seconds */
extern const char rt_revision[];
extern const long long rt_revision_time, rt_build_time;
/* what the player reads: "v1.0.5 (2601b5e)" in a release, else rt_revision */
extern const char rt_version[];
/* local time or UTC: day, month, year with the separator between them, or year-month-day for 0 */
void rt_date_text(long long seconds, char separator, bool utc, char *out, size_t n);
/* "ReSettlered IV - Windows x86_64 - Build: <rt_version> - <build time> UTC", as the launcher and
 * the game's main menu show it */
const char *rt_build_line(char separator);
_Noreturn void fatal(const char *fmt, ...) RT_PRINTF(1, 2);
void rt_log(const char *fmt, ...) RT_PRINTF(1, 2);
/* as in ReSettlered II: the game's own debug output (DEBUG) and every native call (TRACE)
 * only after -v, as they are many lines and each one is written through at once */
#define DEBUG(...) do { if (opt.verbose >= 1) rt_log(__VA_ARGS__); } while (0)
#define TRACE(...) do { if (opt.verbose >= 2) rt_log(__VA_ARGS__); } while (0)
/* The guest call stack (shadow stack) for error messages. */
void print_backtrace(void);

/* mem.c */
void mem_init(void);
void mem_commit(uint32_t base, uint32_t size);
/* VirtualAlloc-style regions at 64 KiB granularity; 0 when full */
uint32_t region_alloc(uint32_t want_base, uint32_t size);
bool region_free(uint32_t base);
/* the heaps HeapCreate hands out; 0 is the process heap */
uint32_t heap_create(void);
uint32_t heap_alloc(uint32_t heap, uint32_t size, bool zero);
bool heap_free(uint32_t heap, uint32_t p);
uint32_t heap_realloc(uint32_t heap, uint32_t p, uint32_t size, bool zero);
uint32_t heap_size(uint32_t heap, uint32_t p);
/* HEAP_REALLOC_IN_PLACE_ONLY: false when the block cannot grow */
bool heap_resize(uint32_t p, uint32_t size);
uint32_t process_heap(void);
/* runtime allocations in guest memory that live as long as the process, or until freed */
uint32_t guest_alloc(uint32_t size);
void guest_free(uint32_t p);
uint32_t guest_strdup(const char *s);
/* guest string helpers (bounded by the 4 GiB space) */
const char *gstr(uint32_t p);
void gstrcpy(uint32_t dst, const char *src);

/* loader.c */
typedef struct {
    const ModuleInfo *info;
    void *pe;                   /* PEFile *, opaque here */
    uint8_t *raw;
    size_t raw_size;
} LoadedModule;
extern LoadedModule loaded[];
extern size_t nloaded;
void load_modules(void);
/* HMODULE of a module by file name (case-insensitive, with or without
 * ".dll"), or 0 */
uint32_t module_by_name(const char *name);
const char *module_name_at(uint32_t addr);
/* an export of a translated module, or 0 */
uint32_t module_export(uint32_t hmodule, const char *name, uint16_t ordinal);
/* what GetProcAddress needs for any DLL: translated export, native
 * function, or a stub that stops with the name when called */
uint32_t resolve_import(const char *dll, const char *name, uint16_t ordinal);
/* FindResource and LoadResource in one: data and size of a module's resource, 0 if
 * missing; type and name are ids below 0x10000 or guest strings, name 0 the first. */
uint32_t module_resource(uint32_t hmodule, uint32_t type, uint32_t name, uint32_t *size);
void run_dll_mains(void);
void teb_init(uint32_t teb, uint32_t stack_lo, uint32_t stack_hi, uint32_t thread_id);

/* thread.c: cooperative guest threads */
void threads_init(uint32_t main_teb);
uint32_t thread_current_id(void);
/* Blocks the running thread until ready(ctx) holds or the deadline (host_time_us, 0
 * none) passes, letting the others run; with neither it gives way once. True if ready. */
bool thread_wait(uint64_t deadline_us, bool (*ready)(void *ctx), void *ctx);
void thread_yield(void);
int thread_create(uint32_t start, uint32_t param, uint32_t stack_size, bool suspended, uint32_t *id_out);
_Noreturn void thread_exit(uint32_t code);
int thread_by_id(uint32_t id);
int thread_suspend(int index, int delta);
/* settings.c, mod.c */
void settings_load(void);
void settings_override(const char *key_value);
/* the launcher window: a setting as text (the game folder), and writing
 * settings.ini */
const char *settings_get_str(const char *key);
void settings_set(const char *key, int value);
void settings_set_str(const char *key, const char *text);
void discord_init(void);
void discord_scene(unsigned language, const char *type, const char *path);
void discord_set_enabled(bool enabled);
void mods_init(void);
/* a patch replaces the game function at addr (MOD_REPLACE) */
bool mod_replaced(uint32_t addr);
uint32_t module_load_library(const char *name);
bool module_is_loaded(uint32_t base);
_Noreturn void run_entry(void);

/* vfs.c: guest paths to host paths */
const char *vfs_cwd(void);
/* the host file for a guest path: user folder first, then game folder */
bool vfs_lookup(const char *guest, char *host, size_t n);
/* the same in the game folder only, past what the user folder holds */
bool vfs_lookup_game(const char *guest, char *host, size_t n);
/* where a guest path is written: always the user folder; false without one
 * or outside the game's root */
bool vfs_write_path(const char *guest, char *host, size_t n);
uint32_t vfs_attributes(const char *guest);
bool vfs_chdir(const char *guest);
/* names in the directory of a wildcard pattern, user and game folder
 * merged; the directory part of the pattern goes to guest_dir */
size_t vfs_find(const char *guest_pattern, char ***names, char *guest_dir, size_t dirn);
/* before writing: copy a game file into the user folder; host is the copy */
bool vfs_copy_up(const char *guest, char *host, size_t n);
bool vfs_mkdir(const char *guest);
bool vfs_delete(const char *guest);

/* dispatch.c */
GuestFn find_function(uint32_t addr);
/* the start of the translated function at or below addr, 0 if none */
uint32_t function_before(uint32_t addr);
/* --profile MS:FILE (profile.c): from MS milliseconds on, sample which
 * function runs; the report goes to FILE at exit */
void profile_start(unsigned from_ms, const char *path);
/* Calls guest code at target with its arguments pushed. False when a catch resumed an
 * outer frame: the caller returns at once, leaving cpu.last_ret, so the frames unwind. */
bool guest_call(uint32_t target);

/* win32/native.c */
typedef void (*NativeFn)(void);
typedef struct {
    const char *dll, *name;
    NativeFn fn;
} NativeExport;
/* the magic address for dll!name: always succeeds; calling an address
 * whose function is not implemented stops with its name */
uint32_t native_address(const char *dll, const char *name, uint16_t ordinal);
void native_call(uint32_t addr);
bool is_native(uint32_t addr);
const char *native_name(uint32_t addr);

/* Arguments of a stdcall or cdecl native function: ARG(0) is the first. */
#define ARG(n) RD(ESP + 4 + 4 * (n))
/* return from a stdcall function with nargs dword arguments */
#define RET_STD(nargs, val) do { EAX = (uint32_t)(val); cpu.last_ret = RD(ESP); ESP += 4 + 4 * (nargs); } while (0)
#define RET_CDECL(val) do { EAX = (uint32_t)(val); cpu.last_ret = RD(ESP); ESP += 4; } while (0)

/* win32/: the native DLLs */
extern const NativeExport winmm_exports[];
extern const NativeExport version_exports[];
extern const NativeExport advapi32_exports[];
extern const NativeExport seh_exports[];
extern const NativeExport user32_exports[];
extern const NativeExport window_exports[];
extern const NativeExport ddraw_exports[];
extern const NativeExport d3d_exports[];
extern const NativeExport gdi32_exports[];
extern const NativeExport dsound_exports[];
extern const NativeExport dinput_exports[];
void dinput_mouse_delta(int dx, int dy);
extern const NativeExport ole32_exports[];
extern const NativeExport oleaut32_exports[];
extern const NativeExport rpcrt4_exports[];
extern const NativeExport shell32_exports[];
extern const NativeExport ws2_32_exports[];
extern const NativeExport dplay_exports[];
uint32_t dplay_create_dp4(uint32_t iid);
uint32_t dplay_create_lobby2(uint32_t iid);
void dplay_poll(void);
bool dplay_in_session(void);
bool shell_open_path(const char *path);
/* a device-dependent bitmap from a DIB in guest memory (BITMAPINFOHEADER,
 * colors, bits), as LoadBitmapA makes of a resource */
uint32_t gdi_bitmap_from_dib(uint32_t bitmapinfo);
/* a DC drawing into RGB565 pixels (IDirectDrawSurface7::GetDC), and its
 * release: false if hdc is not a DC of those pixels */
uint32_t gdi_surface_dc(uint32_t pixels, uint32_t pitch, int w, int h, bool keyed);
bool gdi_release_surface_dc(uint32_t hdc, uint32_t pixels);
void gdi_draw_text_rgba(uint32_t *rgba, int w, int h, int x, int y,
                        const char *text, int px_size, bool bold, uint32_t argb);
int gdi_measure_text(const char *text, int px_size, bool bold);
/* a DirectDraw surface made for Direct3D rendering (DDSCAPS_3DDEVICE) */
bool ddraw_is_3d_surface(uint32_t obj);
bool ddraw_is_texture(uint32_t obj);
struct GpuTex *ddraw_gpu_target(uint32_t obj);
struct GpuTex *ddraw_gpu_texture(uint32_t obj);
bool ddraw_load(uint32_t dst, int dx, int dy, uint32_t src, uint32_t rect);
bool ddraw_gpu_outline(uint32_t obj, uint32_t rect, uint16_t color);
/* a rectangle of a surface kept aside, and put back into it later (once) */
void ddraw_keep_rect(uint32_t obj, int x, int y, int w, int h);
void ddraw_put_back_rect(void);
/* opaque host pixels (R, G, B, A bytes) onto a surface, for what the runtime draws into the game's
 * frame; on the card they are uploaded again only when changed */
void ddraw_overlay(uint32_t obj, int x, int y, int w, int h, const uint32_t *rgba, bool changed);
/* post a message to the active top-level window (input from the host) */
void window_post(uint32_t msg, uint32_t wp, uint32_t lp);
void window_post_hwnd(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
/* host mouse input in display mode pixels; button 0 left, 1 right, 2 middle */
void window_mouse_move(int x, int y);
bool window_mouse_down(int button);
/* host key state by Windows virtual key code */
void window_key_state(int vk, bool down);
void window_key(int vk, int scancode, bool extended, bool down, bool repeat);
void window_char(uint8_t c);
/* the arrow keys held, for the game's scrolling at the screen border */
void window_scroll_keys(void);
/* DirectDraw exclusive fullscreen: the window covers the screen and shows;
 * false when a window procedure left through an exception */
bool window_cover_screen(uint32_t hwnd, int w, int h);
void window_mouse_button(int button, bool down);
/* wheel notches, positive away from the player; or the delta, 120 a notch */
void window_mouse_wheel(int notches);
void window_wheel_delta(int delta);
void window_cursor(int *x, int *y);
extern const NativeExport dbghelp_exports[];

/* win32/com.c */
/* the vtable of iface (built once): methods is NULL-terminated, in the
 * interface's order; each entry is the native "iface::method" */
uint32_t com_vtable(const char *dll, const char *iface, const char *const *methods);
/* a new object: +0 the vtable, +4 index, the caller's host-side handle */
uint32_t com_new(uint32_t vtable, uint32_t index);
void com_free(uint32_t obj);
#define COM_INDEX(obj) RD((obj) + 4)
bool guid_is(uint32_t guid, const uint8_t want[16]);

/* audio.c */
#define AUDIO_RATE 48000
bool audio_open(void (*mix)(float *out, int frames));
void audio_lock(void);
void audio_unlock(void);
void audio_set_muted(bool muted);
void dsound_ensure_audio(void);
float dsound_master_gain(void);
void dsound_set_sfx_volume(int percent);
int dsound_get_sfx_volume(void);
void winmm_mix_music(float *out, int frames);
void winmm_poll(void);
void winmm_set_music_volume(int percent);
int winmm_get_music_volume(void);
bool mci_media_open(const char *alias, const char *guest_path, bool is_video);
bool mci_media_play(const char *alias, uint32_t notify_hwnd);
void mci_media_stop(const char *alias);
void mci_media_close(const char *alias);
bool mci_media_is_playing(const char *alias);
void mci_media_tick(void);
void mci_media_mix(float *out, int frames);
void mci_media_set_volume(int percent);
int mci_media_get_volume(void);

/* gpu.c: the graphics card through SDL_GPU */
typedef struct GpuTex GpuTex;
typedef struct {
    bool blend;                 /* SRCALPHA / INVSRCALPHA */
    bool linear, wrap;          /* sampler: linear filter, wrapping addresses */
    bool flat, specular;        /* flat shading, add the specular colour */
    int scissor[4];             /* x, y, width, height in target pixels */
} GpuState;
struct SDL_GPUDevice *gpu_device(void);      /* NULL without a usable card */
/* whether GfxEngine's Direct3D path draws on the card: software_render
 * off and a card SDL_GPU can use (patches/s4/render.c asks too) */
bool render_on_gpu(void);
GpuTex *gpu_tex_new(int w, int h);
void gpu_tex_free(GpuTex *t);
struct SDL_GPUTexture *gpu_tex_handle(GpuTex *t);
void gpu_tex_upload(GpuTex *t, const uint32_t *rgba, int x, int y, int w, int h);
/* D3DTLVERTEX triangle list (32 bytes a vertex); tex NULL draws white */
void gpu_draw_tl(GpuTex *target, GpuTex *tex, const void *vertices, uint32_t n, const GpuState *st);
void gpu_fill(GpuTex *target, int x0, int y0, int x1, int y1, uint32_t bgra);
void gpu_blit(GpuTex *target, int dx0, int dy0, int dx1, int dy1, GpuTex *src, int sx0, int sy0, int sx1, int sy1,
              bool keyed);
void gpu_flush(void);
void gpu_download_rgb565(GpuTex *t, uint16_t *out);

/* video.c */
void video_set_mode(int w, int h);
/* the sizes the rebuilt graphics panel offers, smallest first: the game's three and the
 * monitor's own from 800x600 on; returns how many */
int video_display_modes(int (*sizes)[2], int max);
/* the display mode the panel chose, at once; the current display mode's size */
void video_show_as_chosen(void);
bool video_desktop_size(int *w, int *h);
void video_mode_size(int *w, int *h);
/* the size a game runs at: the one chosen, else the monitor's own; false when there is none */
bool video_game_size(int *w, int *h);
/* false where fullscreen, borderless and window mean nothing (Android) */
bool video_has_window_modes(void);
/* patches/s4/panel.c tells whether a point of the frame lies on the game's GUI, where a touch
 * drag holds the left button instead of scrolling the map */
void video_gui_test(bool (*on_gui)(int x, int y));
bool video_on_gui(int x, int y);
/* patches/s4/speed.c tells the game's speed value (1 to 3 by the number pad), -1 while no map
 * runs, for Android's speed button */
void video_speed_source(int (*speed)(void));
int video_game_speed(void);
/* show a frame of RGB565 pixels from guest memory or host memory */
void video_present_rgb565(uint32_t pixels, int pitch, int w, int h);
void video_present_host_rgb565(const uint16_t *pixels, int w, int h);
/* show a frame the card drew (the Direct3D path) */
void video_present_gpu(GpuTex *t, int w, int h);
void video_gpu_freed(GpuTex *t);
/* window events into USER32's queue; called while the game reads it */
void video_pump(void);
void video_show_cursor(bool show);
/* the launcher's Patches page in the game's window until it is left (patches/s4/menu.c) */
void video_game_menu(void);
/* Cross-platform primary shortcut modifier: Cmd on macOS, Ctrl on Linux/Windows */
#ifdef __APPLE__
#define HOST_MOD_DOWN(mod) (((mod) & SDL_KMOD_GUI) != 0)
#define HOST_MOD_NAME "Cmd"
#else
#define HOST_MOD_DOWN(mod) (((mod) & SDL_KMOD_CTRL) != 0)
#define HOST_MOD_NAME "Ctrl"
#endif

void video_apply_vsync(void);
void video_apply_scaling(void);
void video_apply_show_fps(void);
void video_apply_hud_bar(void);
void video_apply_menu_backdrop(void);
void video_set_hud_stats(const char *text);
void video_redraw(void);
void video_request_redraw(void);
void video_host_to_guest_xy(int hx, int hy, int *gx, int *gy);
void video_add_pan_delta(float dx, float dy);
void video_add_zoom_delta(float delta);
bool video_is_in_game_map(void);
void video_dispatch_click_hook(int button, bool down, int gx, int gy);
bool video_dispatch_key_hook(int scancode, uint16_t mod, bool down);
void widescreen_refresh(void);
/* In-game / main-menu Options modal overlay (options_ui.c) */
void options_ui_open(void);
void options_ui_close(void);
void options_ui_toggle(void);
bool options_ui_is_open(void);
bool options_ui_handle_key(int scancode, uint16_t mod, bool down);
bool options_ui_handle_text(const char *text);
bool options_ui_handle_wheel(float wy);
bool options_ui_handle_mouse_move(int x, int y, int view_w, int view_h);
bool options_ui_handle_mouse_button(int button, bool down, int x, int y, int view_w, int view_h);
void options_ui_tick(void);
void options_ui_composite_rgb565(uint16_t *frame, int w, int h);
/* In-game Community Map Browser (map_browser.c) */
typedef struct {
    char path[256];
    char name[128];
    uint32_t size;
    int players;
    bool installed;
    bool removable;
    bool downloading;
} MapBrowserItem;
void map_browser_ensure_loaded(void);
void map_browser_refresh(void);
void map_browser_install(int index);
void map_browser_remove(int index);
void map_browser_install_starter(void);
uint32_t map_browser_generation(void);
int map_browser_snapshot(MapBrowserItem *out, int max_out, bool *loading, bool *offline,
                         char *status, size_t status_sz);
/* Focus notification hook for auto-pause (patches/s3_qol.c) */
void qol_on_focus(bool focused);
/* Language resolution helper (win32/advapi32.c) */
int advapi32_detect_language(void);
/* SetCursorPos: the host pointer to a display mode pixel */
void video_warp_mouse(int x, int y);
/* ClipCursor(NULL) after a 1x1 drag pin: return the host pointer only if it drifted */
void video_unpin_mouse(int x, int y);
/* the game's focused text field in display mode pixels, a width of 0 for none, every frame
 * (patches/s4/textfield.c); Android shows its keyboard for it */
void video_text_field(int x, int y, int w, int h);
/* --screenshot: the last frame as a BMP file (at exit and on a stop) */
void video_save_screenshot(void);
/* the system's per-user folder of ReSettlered IV, no trailing separator (%APPDATA%,
 * ~/.local/share, ~/Library/Application Support) */
char *video_pref_path(void);
/* the logo as a window's icon (video.c; the launcher's window too) */
struct SDL_Window;
void video_window_icon(struct SDL_Window *w);
/* --click MS:X,Y: a scripted left click for tests, in display mode pixels */
void video_add_click(unsigned ms, int x, int y);
void video_add_drag(unsigned ms, int x, int y, int dx, int dy);
void video_add_wheel(unsigned ms, int x, int y, int notches);
/* --pan MS:DX,DY: scripted 2D touchpad pan for tests */
void video_add_pan(unsigned ms, float dx, float dy);
/* --type MS:TEXT: scripted typing for tests, '|' is Enter */
void video_add_typing(unsigned ms, const char *text);
/* two-finger touchpad pan accumulator consumed by patches/s3_qol.c */
bool video_take_pan(float *dx, float *dy);
/* pinch-to-zoom / Cmd+wheel zoom delta accumulator consumed by patches/s3_qol.c */
bool video_take_pinch_zoom(float *delta);
/* smooth map zoom (1.0..2.5) with fixed 216px sidebar & inverse mouse mapping */
void video_set_map_zoom(float zoom);
float video_get_map_zoom(void);
void video_set_in_game_map(bool active);
/* temporary top-right HUD status banner */
void video_toast(const char *fmt, ...) RT_PRINTF(1, 2);
/* toggle borderless fullscreen cleanly */
void video_toggle_fullscreen(void);
/* optional key hook (returns true if consumed) */
void video_set_key_hook(bool (*hook)(int scancode, uint16_t mod, bool down));
/* optional map click notification hook (guest display pixels) */
void video_set_click_hook(void (*hook)(int button, bool down, int gx, int gy));
/* optional window title suffix (e.g. "[2x]") */
void video_set_title_suffix(const char *suffix);
/* S3 modernization building hotkeys (patches/s3_modern.c) */
bool s3_modern_handle_key(int scancode, uint16_t mod, bool down);

/* win32/kernel32.c */
extern const NativeExport kernel32_exports[];
void kernel32_init(void);
void win_thread_exited(int index, uint32_t code);
bool win_object_ready(uint32_t h);
void win_object_take(uint32_t h);
void win_set_event(uint32_t h);
uint32_t win_last_error(void);
void win_set_last_error(uint32_t e);
/* TEB of the running guest thread */
uint32_t current_teb(void);

#endif
