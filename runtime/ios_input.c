/* Native iPadOS Multi-Touch & Apple Pencil input controller + translucent Touch HUD.
 *
 * Designed so Settlers III plays effortlessly with:
 *   1. Apple Pencil (hover preview, crisp tap/double-tap, drag box-select,
 *      long-press right-click, Pencil Gen 2 double-tap & Pencil Pro squeeze to
 *      toggle Order/Right-Click mode, plus simultaneous left-hand 2-finger pan/zoom
 *      or left-thumb RMB-hold chord).
 *   2. Pure Multi-Touch (1-finger tap / double-tap / drag box-select / long-press RMB,
 *      2-finger 1:1 map pan + pinch-to-zoom, 2-finger quick tap = instant RMB,
 *      1-finger vertical scroll in menus and Options -> Maps).
 *   3. Hardware Mouse / Trackpad / Magic Keyboard (passes straight through SDL mouse/key
 *      events untouched; touch HUD can be collapsed to a tiny corner tab).
 */
#include "cpu.h"
#ifdef RT_IOS

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "host.h"
#include "ios_bridge.h"
#include "patchlist.h"
#include "rt.h"

#define S3_SIDEBAR_W 216
#define LONG_PRESS_US 350000ULL
#define TWO_FINGER_TAP_US 260000ULL
#define TAP_DRAG_SLOP 12.0f
#define PEN_DRAG_SLOP 9.0f
#define MENU_SCROLL_SLOP 14.0f
#define MAX_TOUCHES 8

typedef struct {
    bool active;
    SDL_FingerID id;
    float sx, sy;       /* start in mode coords */
    float x, y;         /* current in mode coords */
    uint64_t down_us;
} TouchPt;

typedef struct {
    bool active;
    float x, y;
    uint64_t start_us;
    bool is_rmb;
} Ripple;

/* Touch HUD pill definitions */
enum {
    HUD_RMB = 0,
    HUD_SPEED,
    HUD_PAUSE,
    HUD_OPT,
    HUD_KBD,
    HUD_TOGGLE,
    HUD_COUNT
};

typedef struct {
    SDL_FRect rect;
    bool visible;
    const char *label;
} HudBtn;

static HudBtn hud_btns[HUD_COUNT];
static bool hud_collapsed;

/* Right-click mode state */
static bool rmb_sticky;
static bool rmb_hold_active;
static SDL_FingerID rmb_hold_finger;
static bool rmb_used_as_chord;
static bool hud_tap_active;
static SDL_FingerID hud_tap_finger;
static int hud_tap_btn = -1;

/* Active non-HUD touches */
static TouchPt touches[MAX_TOUCHES];

/* 1-finger state machine */
enum {
    G1_NONE = 0,
    G1_OPTIONS,         /* interacting with Options UI */
    G1_MENU_PENDING,    /* tap vs vertical scroll in S3 menus / Options Maps */
    G1_MENU_SCROLL,     /* scrolling list via wheel deltas */
    G1_SIDEBAR,         /* direct left-click/drag on S3 sidebar */
    G1_MAP_PENDING,     /* deciding between tap, box-select drag, long-press RMB, or 2-finger pan */
    G1_MAP_BOX,         /* left-mouse held for box-select */
    G1_MAP_RMB_DONE     /* long-press RMB already fired; ignore until lift */
};
static int g1_state;
static SDL_FingerID g1_id;
static float g1_sx, g1_sy, g1_x, g1_y;
static float g1_scroll_acc;
static uint64_t g1_down_us;

/* 2-finger gesture state */
static bool g2_active;
static SDL_FingerID g2_id0, g2_id1;
static float g2_mid_x, g2_mid_y;
static float g2_start_mid_x, g2_start_mid_y;
static float g2_prev_dist, g2_start_dist;
static uint64_t g2_start_us;
static bool g2_moved;

/* Apple Pencil state */
enum {
    PEN_NONE = 0,
    PEN_OPTIONS,
    PEN_MENU_PENDING,
    PEN_MENU_SCROLL,
    PEN_SIDEBAR,
    PEN_MAP_PENDING,
    PEN_MAP_BOX,
    PEN_MAP_RMB_DONE
};
static int pen_state;
static bool pen_in_prox;
static float pen_sx, pen_sy, pen_x, pen_y;
static float pen_scroll_acc;
static uint64_t pen_down_us;
static bool pen_button_rmb;

/* Visual tap / long-press feedback */
static Ripple ripples[4];
static int ripple_next;

static int clamp_i(int v, int n)
{
    return v < 0 ? 0 : v >= n ? n - 1 : v;
}

static bool pt_in_frect(float x, float y, SDL_FRect r)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static void spawn_ripple(float mx, float my, bool is_rmb)
{
    Ripple *r = &ripples[ripple_next++ & 3];
    r->active = true;
    r->x = mx;
    r->y = my;
    r->start_us = host_time_us();
    r->is_rmb = is_rmb;
    video_request_redraw();
}

static bool rmb_effective(void)
{
    return rmb_sticky || rmb_hold_active || pen_button_rmb;
}

static void send_guest_move(int mx, int my)
{
    int gx, gy;
    video_host_to_guest_xy(mx, my, &gx, &gy);
    window_mouse_move(gx, gy);
}

static void send_guest_button(int button, bool down, int mx, int my)
{
    int gx, gy;
    video_host_to_guest_xy(mx, my, &gx, &gy);
    window_mouse_move(gx, gy);
    window_mouse_button(button, down);
    video_dispatch_click_hook(button, down, gx, gy);
}

static void send_guest_click(int button, int mx, int my)
{
    send_guest_button(button, true, mx, my);
    send_guest_button(button, false, mx, my);
    spawn_ripple((float)mx, (float)my, button == 1);
}

static void send_hotkey(int scancode, int vk, uint8_t pc_sc)
{
    if (video_dispatch_key_hook(scancode, 0, true)) {
        video_dispatch_key_hook(scancode, 0, false);
        return;
    }
    window_key(vk, pc_sc, false, true, false);
    window_key(vk, pc_sc, false, false, false);
}

static void layout_hud(int mode_w, int mode_h)
{
    memset(hud_btns, 0, sizeof hud_btns);
    if (mode_w <= 0 || mode_h <= 0)
        return;

    bool in_game = video_is_in_game_map();
    bool opt_open = options_ui_is_open();
    /* Keep clear of top-right compact stats HUD (y=6..24) when shown */
    float y = (in_game && patch_on(P_HUD_BAR)) ? 30.0f : 8.0f;
    float h = 30.0f;
    float gap = 5.0f;
    float right = (float)mode_w - 8.0f;

    /* Collapse/expand chevron always lives at far top-right */
    float tw = 26.0f;
    hud_btns[HUD_TOGGLE] = (HudBtn){{right - tw, y, tw, h}, !opt_open, hud_collapsed ? "<" : ">"};
    right -= tw + gap;

    if (hud_collapsed || opt_open)
        return;

    /* Keyboard toggle */
    float kw = 34.0f;
    hud_btns[HUD_KBD] = (HudBtn){{right - kw, y, kw, h}, true, "Kb"};
    right -= kw + gap;

    /* Options modal button */
    float ow = 40.0f;
    hud_btns[HUD_OPT] = (HudBtn){{right - ow, y, ow, h}, true, "Opt"};
    right -= ow + gap;

    if (in_game) {
        /* Pause (P) */
        float pw = 32.0f;
        hud_btns[HUD_PAUSE] = (HudBtn){{right - pw, y, pw, h}, true, "||"};
        right -= pw + gap;

        /* Fast-forward (F12) */
        float sw = 34.0f;
        hud_btns[HUD_SPEED] = (HudBtn){{right - sw, y, sw, h}, true, "2x"};
        right -= sw + gap;

        /* RMB Hold / Tap-toggle pill: placed BOTH in top bar AND generous size
         * so it's easy to thumb-hold or quick-tap in combat. */
        float rw = 52.0f;
        hud_btns[HUD_RMB] = (HudBtn){{right - rw, y, rw, h}, true, rmb_effective() ? "RMB*" : "RMB"};
    }
}

static int hit_hud(float mx, float my, int mode_w, int mode_h)
{
    layout_hud(mode_w, mode_h);
    for (int i = 0; i < HUD_COUNT; i++) {
        if (hud_btns[i].visible && pt_in_frect(mx, my, hud_btns[i].rect))
            return i;
    }
    return -1;
}

static void trigger_hud_action(int btn, SDL_Window *window)
{
    switch (btn) {
    case HUD_TOGGLE:
        hud_collapsed = !hud_collapsed;
        ios_trigger_haptic(2);
        video_request_redraw();
        break;
    case HUD_OPT:
        options_ui_toggle();
        ios_trigger_haptic(0);
        break;
    case HUD_KBD:
        ios_set_keyboard_visible(window, !ios_is_keyboard_visible());
        ios_trigger_haptic(0);
        video_request_redraw();
        break;
    case HUD_PAUSE:
        send_hotkey(SDL_SCANCODE_P, 'P', 0x19);
        ios_trigger_haptic(0);
        break;
    case HUD_SPEED:
        send_hotkey(SDL_SCANCODE_F12, 0x7b, 0x58);
        ios_trigger_haptic(0);
        break;
    case HUD_RMB:
        rmb_sticky = !rmb_sticky;
        ios_trigger_haptic(2);
        video_toast(rmb_sticky ? "Order Mode (Right-Click)" : "Select Mode (Left-Click)");
        video_request_redraw();
        break;
    default:
        break;
    }
}

static bool map_window_to_mode(SDL_Renderer *renderer, float wx, float wy,
                               int mode_w, int mode_h, float pad_x, float pad_y, float lift,
                               float *out_mx, float *out_my)
{
    float rx = wx, ry = wy;
    if (renderer)
        SDL_RenderCoordinatesFromWindow(renderer, wx, wy, &rx, &ry);
    *out_mx = (float)clamp_i((int)(rx - pad_x + 0.5f), mode_w);
    *out_my = (float)clamp_i((int)(ry + lift - pad_y + 0.5f), mode_h);
    return true;
}

static TouchPt *find_touch(SDL_FingerID id)
{
    for (int i = 0; i < MAX_TOUCHES; i++)
        if (touches[i].active && touches[i].id == id)
            return &touches[i];
    return NULL;
}

static TouchPt *add_touch(SDL_FingerID id, float mx, float my)
{
    TouchPt *t = find_touch(id);
    if (!t) {
        for (int i = 0; i < MAX_TOUCHES; i++)
            if (!touches[i].active) {
                t = &touches[i];
                break;
            }
    }
    if (!t)
        return NULL;
    t->active = true;
    t->id = id;
    t->sx = t->x = mx;
    t->sy = t->y = my;
    t->down_us = host_time_us();
    return t;
}

static void remove_touch(SDL_FingerID id)
{
    TouchPt *t = find_touch(id);
    if (t)
        t->active = false;
}

static int active_touch_count(TouchPt **t0, TouchPt **t1)
{
    int n = 0;
    if (t0) *t0 = NULL;
    if (t1) *t1 = NULL;
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (touches[i].active) {
            if (n == 0 && t0) *t0 = &touches[i];
            if (n == 1 && t1) *t1 = &touches[i];
            n++;
        }
    }
    return n;
}

static void cancel_g1(void)
{
    if (g1_state == G1_MAP_BOX || g1_state == G1_SIDEBAR) {
        send_guest_button(0, false, (int)g1_x, (int)g1_y);
    } else if (g1_state == G1_OPTIONS) {
        options_ui_handle_mouse_button(0, false, (int)g1_x, (int)g1_y, 800, 600);
    }
    g1_state = G1_NONE;
}

static void start_g2(TouchPt *a, TouchPt *b)
{
    /* Abort any pending 1-finger gesture cleanly so 2-finger pan never starts a box-select */
    if (g1_state == G1_MAP_BOX) {
        /* Release LMB at start point to cancel any micro-box */
        send_guest_button(0, false, (int)g1_sx, (int)g1_sy);
    }
    g1_state = G1_NONE;

    g2_active = true;
    g2_id0 = a->id;
    g2_id1 = b->id;
    g2_mid_x = g2_start_mid_x = 0.5f * (a->x + b->x);
    g2_mid_y = g2_start_mid_y = 0.5f * (a->y + b->y);
    float dx = b->x - a->x, dy = b->y - a->y;
    g2_prev_dist = g2_start_dist = sqrtf(dx * dx + dy * dy);
    g2_start_us = host_time_us();
    g2_moved = false;
}

/* ---- Apple Pencil UIPencilInteraction callbacks (from ios_bridge.m) ---- */

void ios_input_on_pencil_double_tap(void)
{
    if (!video_is_in_game_map() || options_ui_is_open())
        return;
    rmb_sticky = !rmb_sticky;
    ios_trigger_haptic(2);
    video_toast(rmb_sticky ? "Pencil: Order Mode (Right-Click)" : "Pencil: Select Mode (Left-Click)");
    video_request_redraw();
}

void ios_input_on_pencil_squeeze(void)
{
    ios_input_on_pencil_double_tap();
}

void ios_input_init(void)
{
    ios_input_cancel();
    hud_collapsed = false;
    rmb_sticky = false;
}

void ios_input_cancel(void)
{
    cancel_g1();
    if (pen_state == PEN_MAP_BOX || pen_state == PEN_SIDEBAR)
        send_guest_button(0, false, (int)pen_x, (int)pen_y);
    pen_state = PEN_NONE;
    pen_button_rmb = false;
    g2_active = false;
    rmb_hold_active = false;
    hud_tap_active = false;
    hud_tap_btn = -1;
    memset(touches, 0, sizeof touches);
}

/* ---- Finger Touch Handler ---- */

static bool handle_finger_event(const SDL_Event *e, SDL_Window *window, SDL_Renderer *renderer,
                                int mode_w, int mode_h, float pad_x, float pad_y, float lift)
{
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window, &ww, &wh);
    if (ww <= 0 || wh <= 0)
        return true;

    float mx = 0.0f, my = 0.0f;
    map_window_to_mode(renderer, e->tfinger.x * (float)ww, e->tfinger.y * (float)wh,
                       mode_w, mode_h, pad_x, pad_y, lift, &mx, &my);
    SDL_FingerID fid = e->tfinger.fingerID;

    if (e->type == SDL_EVENT_FINGER_DOWN) {
        /* 1. Check Touch HUD pills first */
        int btn = hit_hud(mx, my, mode_w, mode_h);
        if (btn == HUD_RMB && !rmb_hold_active) {
            rmb_hold_active = true;
            rmb_hold_finger = fid;
            rmb_used_as_chord = false;
            ios_trigger_haptic(0);
            video_request_redraw();
            return true;
        }
        if (btn >= 0 && !hud_tap_active) {
            hud_tap_active = true;
            hud_tap_finger = fid;
            hud_tap_btn = btn;
            video_request_redraw();
            return true;
        }

        /* 2. Add to active non-HUD touch set */
        TouchPt *tp = add_touch(fid, mx, my);
        if (!tp)
            return true;

        TouchPt *t0 = NULL, *t1 = NULL;
        int n = active_touch_count(&t0, &t1);

        /* 3. Options UI modal: single-finger tap / slider drag / Maps vertical scroll */
        if (options_ui_is_open()) {
            if (n == 1) {
                g1_id = fid;
                g1_sx = g1_x = mx;
                g1_sy = g1_y = my;
                g1_scroll_acc = 0.0f;
                g1_down_us = tp->down_us;
                g1_state = G1_OPTIONS;
                options_ui_handle_mouse_move((int)mx, (int)my, mode_w, mode_h);
                options_ui_handle_mouse_button(0, true, (int)mx, (int)my, mode_w, mode_h);
            }
            return true;
        }

        /* 4. Two fingers in gameplay -> pan + pinch zoom (or 2-finger quick tap = RMB) */
        if (n >= 2 && video_is_in_game_map() && t0 && t1) {
            start_g2(t0, t1);
            return true;
        }

        /* 5. Single finger in S3 menus or in-game */
        if (n == 1) {
            g1_id = fid;
            g1_sx = g1_x = mx;
            g1_sy = g1_y = my;
            g1_scroll_acc = 0.0f;
            g1_down_us = tp->down_us;

            if (!video_is_in_game_map()) {
                /* Menus / briefings / cutscenes: pending tap vs vertical list scroll */
                g1_state = G1_MENU_PENDING;
                send_guest_move((int)mx, (int)my);
            } else if ((int)mx < S3_SIDEBAR_W) {
                /* Left 216px sidebar: immediate crisp LMB down/drag */
                g1_state = G1_SIDEBAR;
                send_guest_button(0, true, (int)mx, (int)my);
            } else if (rmb_effective()) {
                /* Right-click mode or RMB thumb held: instant Right-Click on map */
                if (rmb_hold_active)
                    rmb_used_as_chord = true;
                g1_state = G1_MAP_RMB_DONE;
                send_guest_click(1, (int)mx, (int)my);
                ios_trigger_haptic(0);
            } else {
                /* Normal map touch: wait briefly for tap vs box-drag vs long-press RMB */
                g1_state = G1_MAP_PENDING;
                send_guest_move((int)mx, (int)my);
            }
        }
        return true;
    }

    if (e->type == SDL_EVENT_FINGER_MOTION) {
        if (rmb_hold_active && fid == rmb_hold_finger)
            return true;
        if (hud_tap_active && fid == hud_tap_finger)
            return true;

        TouchPt *tp = find_touch(fid);
        if (!tp)
            return true;
        float prev_y = tp->y;
        tp->x = mx;
        tp->y = my;

        if (g2_active && (fid == g2_id0 || fid == g2_id1)) {
            TouchPt *a = find_touch(g2_id0);
            TouchPt *b = find_touch(g2_id1);
            if (a && b) {
                float mid_x = 0.5f * (a->x + b->x);
                float mid_y = 0.5f * (a->y + b->y);
                float dx = mid_x - g2_mid_x;
                float dy = mid_y - g2_mid_y;
                g2_mid_x = mid_x;
                g2_mid_y = mid_y;

                float dist = hypotf(b->x - a->x, b->y - a->y);
                float ddist = dist - g2_prev_dist;
                if (g2_prev_dist > 25.0f && dist > 25.0f && fabsf(ddist) > 0.5f) {
                    if (patch_on(P_MAP_ZOOM))
                        video_add_zoom_delta(ddist / g2_prev_dist);
                }
                g2_prev_dist = dist;

                if (hypotf(mid_x - g2_start_mid_x, mid_y - g2_start_mid_y) > 12.0f ||
                    fabsf(dist - g2_start_dist) > 18.0f) {
                    g2_moved = true;
                }
                if (g2_moved && patch_on(P_TWO_FINGER_PAN)) {
                    /* Natural direct manipulation: dragging fingers right drags world right
                     * (camera pans left). Scale matches patches/s3_qol.c's 40.0f/zdiv. */
                    video_add_pan_delta(-dx / 40.0f, -dy / 40.0f);
                }
            }
            return true;
        }

        if (fid != g1_id || g1_state == G1_NONE)
            return true;

        g1_x = mx;
        g1_y = my;

        if (g1_state == G1_OPTIONS) {
            options_ui_handle_mouse_move((int)mx, (int)my, mode_w, mode_h);
            /* Smooth finger scrolling in Options Maps tab */
            float dy = my - prev_y;
            g1_scroll_acc += dy;
            if (fabsf(g1_scroll_acc) >= 18.0f) {
                float steps = g1_scroll_acc / 26.0f;
                g1_scroll_acc -= steps * 26.0f;
                options_ui_handle_wheel(steps);
            }
            return true;
        }

        if (g1_state == G1_MENU_PENDING) {
            if (fabsf(my - g1_sy) > MENU_SCROLL_SLOP && fabsf(my - g1_sy) > fabsf(mx - g1_sx)) {
                g1_state = G1_MENU_SCROLL;
                g1_scroll_acc = my - g1_sy;
            } else {
                send_guest_move((int)mx, (int)my);
            }
            return true;
        }

        if (g1_state == G1_MENU_SCROLL) {
            g1_scroll_acc += (my - prev_y);
            int notches = (int)(g1_scroll_acc / 22.0f);
            if (notches != 0) {
                g1_scroll_acc -= (float)notches * 22.0f;
                window_wheel_delta(notches * 120);
            }
            return true;
        }

        if (g1_state == G1_SIDEBAR) {
            send_guest_move((int)mx, (int)my);
            return true;
        }

        if (g1_state == G1_MAP_PENDING) {
            float dist = hypotf(mx - g1_sx, my - g1_sy);
            if (dist > TAP_DRAG_SLOP) {
                /* Transition cleanly into LMB box-select from start point */
                g1_state = G1_MAP_BOX;
                send_guest_button(0, true, (int)g1_sx, (int)g1_sy);
                send_guest_move((int)mx, (int)my);
            }
            return true;
        }

        if (g1_state == G1_MAP_BOX) {
            send_guest_move((int)mx, (int)my);
            return true;
        }
        return true;
    }

    if (e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
        bool canceled = (e->type == SDL_EVENT_FINGER_CANCELED);

        if (rmb_hold_active && fid == rmb_hold_finger) {
            rmb_hold_active = false;
            if (!canceled && !rmb_used_as_chord && hit_hud(mx, my, mode_w, mode_h) == HUD_RMB) {
                trigger_hud_action(HUD_RMB, window);
            }
            video_request_redraw();
            return true;
        }

        if (hud_tap_active && fid == hud_tap_finger) {
            int btn = hud_tap_btn;
            hud_tap_active = false;
            hud_tap_btn = -1;
            if (!canceled && hit_hud(mx, my, mode_w, mode_h) == btn)
                trigger_hud_action(btn, window);
            video_request_redraw();
            return true;
        }

        remove_touch(fid);

        if (g2_active && (fid == g2_id0 || fid == g2_id1)) {
            /* 2-finger quick tap -> instant Right-Click at midpoint! */
            if (!canceled && !g2_moved && (host_time_us() - g2_start_us) <= TWO_FINGER_TAP_US &&
                (int)g2_start_mid_x >= S3_SIDEBAR_W) {
                send_guest_click(1, (int)g2_start_mid_x, (int)g2_start_mid_y);
                ios_trigger_haptic(1);
                g2_moved = true; /* don't fire twice when second finger lifts */
            }
            if (active_touch_count(NULL, NULL) == 0)
                g2_active = false;
            return true;
        }

        if (fid != g1_id || g1_state == G1_NONE)
            return true;

        int st = g1_state;
        g1_state = G1_NONE;

        if (st == G1_OPTIONS) {
            options_ui_handle_mouse_button(0, false, (int)mx, (int)my, mode_w, mode_h);
        } else if (st == G1_SIDEBAR || st == G1_MAP_BOX) {
            send_guest_button(0, false, (int)mx, (int)my);
        } else if (!canceled && (st == G1_MENU_PENDING || st == G1_MAP_PENDING)) {
            send_guest_click(0, (int)mx, (int)my);
        }
        return true;
    }

    return false;
}

/* ---- Apple Pencil Handler (SDL_EVENT_PEN_*) ---- */

static bool handle_pen_event(const SDL_Event *e, SDL_Window *window, SDL_Renderer *renderer,
                             int mode_w, int mode_h, float pad_x, float pad_y, float lift)
{
    if (e->type == SDL_EVENT_PEN_PROXIMITY_IN) {
        pen_in_prox = true;
        return true;
    }
    if (e->type == SDL_EVENT_PEN_PROXIMITY_OUT) {
        pen_in_prox = false;
        pen_button_rmb = false;
        return true;
    }
    if (e->type == SDL_EVENT_PEN_AXIS)
        return true;

    if (e->type == SDL_EVENT_PEN_BUTTON_DOWN || e->type == SDL_EVENT_PEN_BUTTON_UP) {
        bool down = (e->type == SDL_EVENT_PEN_BUTTON_DOWN);
        pen_button_rmb = down;
        video_request_redraw();
        return true;
    }

    float raw_x = 0.0f, raw_y = 0.0f;
    if (e->type == SDL_EVENT_PEN_MOTION) {
        raw_x = e->pmotion.x;
        raw_y = e->pmotion.y;
    } else if (e->type == SDL_EVENT_PEN_DOWN || e->type == SDL_EVENT_PEN_UP) {
        raw_x = e->ptouch.x;
        raw_y = e->ptouch.y;
    } else {
        return false;
    }

    float mx = 0.0f, my = 0.0f;
    map_window_to_mode(renderer, raw_x, raw_y, mode_w, mode_h, pad_x, pad_y, lift, &mx, &my);

    if (e->type == SDL_EVENT_PEN_MOTION) {
        float prev_y = pen_y;
        pen_x = mx;
        pen_y = my;

        /* Apple Pencil hover (not touching display): update cursor & Options UI hover cleanly */
        if (pen_state == PEN_NONE) {
            if (options_ui_is_open()) {
                options_ui_handle_mouse_move((int)mx, (int)my, mode_w, mode_h);
            } else {
                send_guest_move((int)mx, (int)my);
            }
            return true;
        }

        if (pen_state == PEN_OPTIONS) {
            options_ui_handle_mouse_move((int)mx, (int)my, mode_w, mode_h);
            float dy = my - prev_y;
            pen_scroll_acc += dy;
            if (fabsf(pen_scroll_acc) >= 18.0f) {
                float steps = pen_scroll_acc / 26.0f;
                pen_scroll_acc -= steps * 26.0f;
                options_ui_handle_wheel(steps);
            }
            return true;
        }

        if (pen_state == PEN_MENU_PENDING) {
            if (fabsf(my - pen_sy) > MENU_SCROLL_SLOP && fabsf(my - pen_sy) > fabsf(mx - pen_sx)) {
                pen_state = PEN_MENU_SCROLL;
                pen_scroll_acc = my - pen_sy;
            } else {
                send_guest_move((int)mx, (int)my);
            }
            return true;
        }

        if (pen_state == PEN_MENU_SCROLL) {
            pen_scroll_acc += (my - prev_y);
            int notches = (int)(pen_scroll_acc / 22.0f);
            if (notches != 0) {
                pen_scroll_acc -= (float)notches * 22.0f;
                window_wheel_delta(notches * 120);
            }
            return true;
        }

        if (pen_state == PEN_SIDEBAR) {
            send_guest_move((int)mx, (int)my);
            return true;
        }

        if (pen_state == PEN_MAP_PENDING) {
            if (hypotf(mx - pen_sx, my - pen_sy) > PEN_DRAG_SLOP) {
                pen_state = PEN_MAP_BOX;
                send_guest_button(0, true, (int)pen_sx, (int)pen_sy);
                send_guest_move((int)mx, (int)my);
            }
            return true;
        }

        if (pen_state == PEN_MAP_BOX) {
            send_guest_move((int)mx, (int)my);
            return true;
        }
        return true;
    }

    if (e->type == SDL_EVENT_PEN_DOWN) {
        pen_sx = pen_x = mx;
        pen_sy = pen_y = my;
        pen_scroll_acc = 0.0f;
        pen_down_us = host_time_us();

        /* Tap on Touch HUD dock with Pencil */
        int btn = hit_hud(mx, my, mode_w, mode_h);
        if (btn >= 0) {
            trigger_hud_action(btn, window);
            pen_state = PEN_MAP_RMB_DONE;
            return true;
        }

        if (options_ui_is_open()) {
            pen_state = PEN_OPTIONS;
            options_ui_handle_mouse_move((int)mx, (int)my, mode_w, mode_h);
            options_ui_handle_mouse_button(0, true, (int)mx, (int)my, mode_w, mode_h);
            return true;
        }

        if (!video_is_in_game_map()) {
            pen_state = PEN_MENU_PENDING;
            send_guest_move((int)mx, (int)my);
            return true;
        }

        if ((int)mx < S3_SIDEBAR_W) {
            pen_state = PEN_SIDEBAR;
            send_guest_button(0, true, (int)mx, (int)my);
            return true;
        }

        bool eraser = e->ptouch.eraser;
        if (eraser || rmb_effective()) {
            if (rmb_hold_active)
                rmb_used_as_chord = true;
            pen_state = PEN_MAP_RMB_DONE;
            send_guest_click(1, (int)mx, (int)my);
            ios_trigger_haptic(0);
            return true;
        }

        pen_state = PEN_MAP_PENDING;
        send_guest_move((int)mx, (int)my);
        return true;
    }

    if (e->type == SDL_EVENT_PEN_UP) {
        int st = pen_state;
        pen_state = PEN_NONE;
        if (st == PEN_OPTIONS) {
            options_ui_handle_mouse_button(0, false, (int)mx, (int)my, mode_w, mode_h);
        } else if (st == PEN_SIDEBAR || st == PEN_MAP_BOX) {
            send_guest_button(0, false, (int)mx, (int)my);
        } else if (st == PEN_MENU_PENDING || st == PEN_MAP_PENDING) {
            send_guest_click(0, (int)mx, (int)my);
        }
        return true;
    }

    return false;
}

bool ios_input_handle_event(const SDL_Event *e, SDL_Window *window, SDL_Renderer *renderer,
                            int mode_w, int mode_h, float pad_x, float pad_y, float lift)
{
    switch (e->type) {
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        return handle_finger_event(e, window, renderer, mode_w, mode_h, pad_x, pad_y, lift);
    case SDL_EVENT_PEN_PROXIMITY_IN:
    case SDL_EVENT_PEN_PROXIMITY_OUT:
    case SDL_EVENT_PEN_DOWN:
    case SDL_EVENT_PEN_UP:
    case SDL_EVENT_PEN_MOTION:
    case SDL_EVENT_PEN_BUTTON_DOWN:
    case SDL_EVENT_PEN_BUTTON_UP:
    case SDL_EVENT_PEN_AXIS:
        return handle_pen_event(e, window, renderer, mode_w, mode_h, pad_x, pad_y, lift);
    default:
        return false;
    }
}

void ios_input_tick(SDL_Window *window, int mode_w, int mode_h)
{
    (void)window;
    (void)mode_w;
    (void)mode_h;
    uint64_t now = host_time_us();

    /* Long-press stationary finger on map -> Right-Click */
    if (g1_state == G1_MAP_PENDING && (now - g1_down_us) >= LONG_PRESS_US) {
        g1_state = G1_MAP_RMB_DONE;
        send_guest_click(1, (int)g1_x, (int)g1_y);
        ios_trigger_haptic(1);
    }

    /* Long-press stationary Apple Pencil on map -> Right-Click */
    if (pen_state == PEN_MAP_PENDING && (now - pen_down_us) >= LONG_PRESS_US) {
        pen_state = PEN_MAP_RMB_DONE;
        send_guest_click(1, (int)pen_x, (int)pen_y);
        ios_trigger_haptic(1);
    }
}

/* ---- Translucent iPad Touch HUD & Tap/Long-Press Visual Feedback ---- */

static void draw_ring(SDL_Renderer *renderer, float cx, float cy, float radius,
                      Uint8 r, Uint8 g, Uint8 b, Uint8 a, float arc_frac)
{
    const int segs = 28;
    int draw_segs = (int)(segs * arc_frac);
    if (draw_segs < 2)
        return;
    SDL_SetRenderDrawColor(renderer, r, g, b, a);
    float prev_x = cx + radius;
    float prev_y = cy;
    for (int i = 1; i <= draw_segs; i++) {
        float ang = (float)i * (6.2831853f / (float)segs) - 1.5707963f;
        float nx = cx + cosf(ang) * radius;
        float ny = cy + sinf(ang) * radius;
        if (i == 1) {
            prev_x = cx + cosf(-1.5707963f) * radius;
            prev_y = cy + sinf(-1.5707963f) * radius;
        }
        SDL_RenderLine(renderer, prev_x, prev_y, nx, ny);
        prev_x = nx;
        prev_y = ny;
    }
}

void ios_input_draw_hud(SDL_Window *window, SDL_Renderer *renderer,
                        int mode_w, int mode_h, float pad_x, float pad_y)
{
    (void)window;
    if (!renderer || mode_w <= 0 || mode_h <= 0)
        return;

    layout_hud(mode_w, mode_h);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    /* 1. Draw translucent Touch Action Dock pills */
    for (int i = 0; i < HUD_COUNT; i++) {
        if (!hud_btns[i].visible)
            continue;
        SDL_FRect r = hud_btns[i].rect;
        r.x += pad_x;
        r.y += pad_y;

        bool active = false;
        if (i == HUD_RMB)
            active = rmb_effective();
        else if (i == HUD_KBD)
            active = ios_is_keyboard_visible();
        else if (hud_tap_active && hud_tap_btn == i)
            active = true;

        if (active && i == HUD_RMB) {
            SDL_SetRenderDrawColor(renderer, 168, 92, 24, 210);
            SDL_RenderFillRect(renderer, &r);
            SDL_SetRenderDrawColor(renderer, 255, 214, 110, 245);
            SDL_RenderRect(renderer, &r);
        } else if (active) {
            SDL_SetRenderDrawColor(renderer, 46, 74, 102, 200);
            SDL_RenderFillRect(renderer, &r);
            SDL_SetRenderDrawColor(renderer, 224, 194, 106, 235);
            SDL_RenderRect(renderer, &r);
        } else {
            SDL_SetRenderDrawColor(renderer, 16, 24, 34, 164);
            SDL_RenderFillRect(renderer, &r);
            SDL_SetRenderDrawColor(renderer, 152, 136, 86, 175);
            SDL_RenderRect(renderer, &r);
        }

        const char *lbl = hud_btns[i].label;
        float tw = 8.0f * (float)strlen(lbl);
        float tx = r.x + (r.w - tw) * 0.5f;
        float ty = r.y + (r.h - 8.0f) * 0.5f;
        if (active && i == HUD_RMB)
            SDL_SetRenderDrawColor(renderer, 255, 248, 220, 255);
        else
            SDL_SetRenderDrawColor(renderer, 236, 228, 192, 240);
        SDL_RenderDebugText(renderer, tx, ty, lbl);
    }

    /* 2. Draw long-press radial ring while charging Right-Click */
    uint64_t now = host_time_us();
    if (g1_state == G1_MAP_PENDING && (now - g1_down_us) > 90000ULL) {
        float frac = (float)(now - g1_down_us - 90000ULL) / (float)(LONG_PRESS_US - 90000ULL);
        if (frac > 1.0f) frac = 1.0f;
        draw_ring(renderer, g1_x + pad_x, g1_y + pad_y, 20.0f, 255, 196, 84, 220, frac);
        draw_ring(renderer, g1_x + pad_x, g1_y + pad_y, 21.0f, 255, 196, 84, 180, frac);
    }
    if (pen_state == PEN_MAP_PENDING && (now - pen_down_us) > 90000ULL) {
        float frac = (float)(now - pen_down_us - 90000ULL) / (float)(LONG_PRESS_US - 90000ULL);
        if (frac > 1.0f) frac = 1.0f;
        draw_ring(renderer, pen_x + pad_x, pen_y + pad_y, 16.0f, 255, 196, 84, 220, frac);
        draw_ring(renderer, pen_x + pad_x, pen_y + pad_y, 17.0f, 255, 196, 84, 180, frac);
    }

    /* 3. Subtle expanding ripple feedback on map taps */
    for (int i = 0; i < 4; i++) {
        Ripple *rp = &ripples[i];
        if (!rp->active)
            continue;
        uint64_t age = now - rp->start_us;
        if (age >= 240000ULL) {
            rp->active = false;
            continue;
        }
        float t = (float)age / 240000.0f;
        float rad = 6.0f + t * 18.0f;
        Uint8 alpha = (Uint8)((1.0f - t) * 210.0f);
        if (rp->is_rmb)
            draw_ring(renderer, rp->x + pad_x, rp->y + pad_y, rad, 255, 148, 64, alpha, 1.0f);
        else
            draw_ring(renderer, rp->x + pad_x, rp->y + pad_y, rad, 240, 222, 138, alpha, 1.0f);
    }
}

#else
typedef int s3r_ios_input_unused_t;
#endif /* RT_IOS */
