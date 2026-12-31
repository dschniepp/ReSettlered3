/* iOS / iPadOS platform bridge (UIKit, Apple Pencil interaction, paths, NSURLSession). */
#ifndef S3R_IOS_BRIDGE_H
#define S3R_IOS_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SDL_Window;
struct SDL_Renderer;
union SDL_Event;

/* Runtime lifecycle & paths (ios_bridge.m) */
void ios_init_runtime(void);
const char *ios_default_game_dir(void);
const char *ios_default_user_dir(void);
void ios_configure_window(struct SDL_Window *window);
void ios_safe_area_insets(struct SDL_Window *window, int *left, int *top, int *right, int *bottom);
void ios_set_keyboard_visible(struct SDL_Window *window, bool visible);
bool ios_is_keyboard_visible(void);
void ios_trigger_haptic(int style); /* 0=light tap, 1=medium right-click, 2=mode toggle */

/* Native HTTPS downloads for map_browser.c (no fork/curl on iOS) */
uint8_t *ios_http_get_memory(const char *url, int timeout_sec, size_t max_bytes, size_t *out_len);
bool ios_http_download_file(const char *url, const char *dest_path, int timeout_sec);

/* iPad Touch & Apple Pencil input + HUD controller (ios_input.c) */
void ios_input_init(void);
void ios_input_cancel(void);
bool ios_input_handle_event(const union SDL_Event *e, struct SDL_Window *window,
                            struct SDL_Renderer *renderer, int mode_w, int mode_h,
                            float pad_x, float pad_y, float lift);
void ios_input_tick(struct SDL_Window *window, int mode_w, int mode_h);
void ios_input_draw_hud(struct SDL_Window *window, struct SDL_Renderer *renderer,
                        int mode_w, int mode_h, float pad_x, float pad_y);
void ios_input_on_pencil_double_tap(void);
void ios_input_on_pencil_squeeze(void);

#endif
