/* iOS / iPadOS native UIKit & Foundation bridge for ReSettlered III:
 * - Resolves game_data (App Bundle or Files-accessible Documents/game_data)
 *   and user_dir (Documents/ReSettlered3, visible in the iPad Files app)
 * - Keeps screen awake during play & configures AVAudioSession for game audio
 * - Attaches UIPencilInteraction (Apple Pencil Gen 2 double-tap + Pro squeeze)
 * - Defers system screen-edge gestures so map scrolling near edges works cleanly
 * - Queries pixel-accurate UIView safe area insets for rounded corners / home bar
 * - Provides NSURLSession HTTPS fetches for the in-game Community Map Browser */
#import <TargetConditionals.h>
#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#include <SDL3/SDL.h>
#include <string.h>
#include <sys/stat.h>

#include "ios_bridge.h"

/* Avoid pulling rt.h into ObjC (Mach headers declare thread_create/thread_suspend). */
extern void rt_log(const char *fmt, ...);

static char g_game_dir[1024];
static char g_user_dir[1024];

@interface S3RPencilDelegate : NSObject <UIPencilInteractionDelegate>
@end

@implementation S3RPencilDelegate

- (void)pencilInteractionDidTap:(UIPencilInteraction *)interaction
{
    (void)interaction;
    ios_input_on_pencil_double_tap();
}

#if defined(__IPHONE_17_5) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_17_5
- (void)pencilInteraction:(UIPencilInteraction *)interaction
          didReceiveSqueeze:(UIPencilInteractionSqueeze *)squeeze API_AVAILABLE(ios(17.5))
{
    (void)interaction;
    if (squeeze.phase == UIPencilInteractionPhaseEnded) {
        ios_input_on_pencil_squeeze();
    }
}
#endif

@end

static S3RPencilDelegate *g_pencil_delegate;
static UIImpactFeedbackGenerator *g_haptic_light;
static UIImpactFeedbackGenerator *g_haptic_medium;
static UISelectionFeedbackGenerator *g_haptic_select;
static bool g_edge_swizzled;

static UIRectEdge s3r_deferred_edges(id self, SEL _cmd)
{
    (void)self;
    (void)_cmd;
    return UIRectEdgeAll;
}

static BOOL s3r_home_hidden(id self, SEL _cmd)
{
    (void)self;
    (void)_cmd;
    return YES;
}

void ios_init_runtime(void)
{
    @autoreleasepool {
        /* Resolve Documents directory (exposed in iPad Files app via Info.plist) */
        NSArray<NSString *> *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString *docDir = docs.firstObject ?: NSTemporaryDirectory();

        NSString *userDir = [docDir stringByAppendingPathComponent:@"ReSettlered3"];
        [[NSFileManager defaultManager] createDirectoryAtPath:userDir
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
        snprintf(g_user_dir, sizeof g_user_dir, "%s", userDir.fileSystemRepresentation);

        /* Prefer Documents/game_data if the user dropped a custom copy via Files app,
         * otherwise fall back to the bundled game_data inside ReSettlered III.app. */
        NSFileManager *fm = [NSFileManager defaultManager];
        NSString *docGame = [docDir stringByAppendingPathComponent:@"game_data"];
        NSString *docExe = [docGame stringByAppendingPathComponent:@"S3.EXE"];
        NSString *bundleGame = [[NSBundle mainBundle].resourcePath stringByAppendingPathComponent:@"game_data"];
        NSString *bundleExe = [bundleGame stringByAppendingPathComponent:@"S3.EXE"];

        if ([fm fileExistsAtPath:docExe]) {
            snprintf(g_game_dir, sizeof g_game_dir, "%s", docGame.fileSystemRepresentation);
        } else if ([fm fileExistsAtPath:bundleExe]) {
            snprintf(g_game_dir, sizeof g_game_dir, "%s", bundleGame.fileSystemRepresentation);
        } else {
            /* Create Documents/game_data so the folder is immediately visible in Files app */
            [fm createDirectoryAtPath:docGame withIntermediateDirectories:YES attributes:nil error:nil];
            snprintf(g_game_dir, sizeof g_game_dir, "%s", docGame.fileSystemRepresentation);
        }

        /* Keep display awake during gameplay & cutscenes */
        dispatch_async(dispatch_get_main_queue(), ^{
            [UIApplication sharedApplication].idleTimerDisabled = YES;
        });

        /* Play audio reliably (respecting AirPods/speakers, ignoring silent switch) */
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;
        [session setCategory:AVAudioSessionCategoryPlayback
                 withOptions:AVAudioSessionCategoryOptionMixWithOthers
                       error:&err];
        [session setActive:YES error:&err];
    }
}

const char *ios_default_game_dir(void)
{
    if (!g_game_dir[0])
        ios_init_runtime();
    return g_game_dir;
}

const char *ios_default_user_dir(void)
{
    if (!g_user_dir[0])
        ios_init_runtime();
    return g_user_dir;
}

static UIWindow *uikit_window_for_sdl(SDL_Window *window)
{
    if (!window)
        return nil;
    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    if (!props)
        return nil;
    return (__bridge UIWindow *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
}

void ios_configure_window(SDL_Window *window)
{
    @autoreleasepool {
        UIWindow *uiWin = uikit_window_for_sdl(window);
        if (!uiWin)
            return;
        UIViewController *vc = uiWin.rootViewController;
        UIView *view = vc ? vc.view : uiWin;

        if (vc && !g_edge_swizzled) {
            Class cls = [vc class];
            class_replaceMethod(cls, @selector(preferredScreenEdgesDeferringSystemGestures),
                                (IMP)s3r_deferred_edges, "Q@:");
            class_replaceMethod(cls, @selector(prefersHomeIndicatorAutoHidden),
                                (IMP)s3r_home_hidden, "B@:");
            g_edge_swizzled = true;
        }
        if (vc) {
            [vc setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
            [vc setNeedsUpdateOfHomeIndicatorAutoHidden];
        }

        if (view) {
            view.multipleTouchEnabled = YES;
            /* Attach Apple Pencil Gen 2 double-tap & Apple Pencil Pro squeeze handler */
            if (!g_pencil_delegate) {
                g_pencil_delegate = [[S3RPencilDelegate alloc] init];
            }
            bool has_pencil = false;
            for (id<UIInteraction> inter in view.interactions) {
                if ([inter isKindOfClass:[UIPencilInteraction class]]) {
                    ((UIPencilInteraction *)inter).delegate = g_pencil_delegate;
                    has_pencil = true;
                }
            }
            if (!has_pencil) {
                UIPencilInteraction *pencil = [[UIPencilInteraction alloc] init];
                pencil.delegate = g_pencil_delegate;
                pencil.enabled = YES;
                [view addInteraction:pencil];
            }
        }

        /* Prepare haptic generators (mostly silent on iPad, active on iPhone/Pencil Pro) */
        if (!g_haptic_light) {
            g_haptic_light = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
            g_haptic_medium = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium];
            g_haptic_select = [[UISelectionFeedbackGenerator alloc] init];
            [g_haptic_light prepare];
            [g_haptic_medium prepare];
            [g_haptic_select prepare];
        }
        rt_log("iOS UIKit window configured (Apple Pencil interaction + edge-gesture deferral)");
    }
}

void ios_safe_area_insets(SDL_Window *window, int *left, int *top, int *right, int *bottom)
{
    *left = *top = *right = *bottom = 0;
    @autoreleasepool {
        UIWindow *uiWin = uikit_window_for_sdl(window);
        if (!uiWin)
            return;
        UIEdgeInsets ins = uiWin.safeAreaInsets;
        CGFloat scale = uiWin.screen ? uiWin.screen.scale : [UIScreen mainScreen].scale;
        if (scale <= 0.0)
            scale = 1.0;
        *left = (int)(ins.left * scale + 0.5);
        *top = (int)(ins.top * scale + 0.5);
        *right = (int)(ins.right * scale + 0.5);
        *bottom = (int)(ins.bottom * scale + 0.5);
    }
}

static bool g_kbd_shown;

void ios_set_keyboard_visible(SDL_Window *window, bool visible)
{
    if (!window)
        return;
    if (visible) {
        SDL_StartTextInput(window);
        g_kbd_shown = true;
    } else {
        SDL_StopTextInput(window);
        g_kbd_shown = false;
    }
}

bool ios_is_keyboard_visible(void)
{
    return g_kbd_shown;
}

void ios_trigger_haptic(int style)
{
    @autoreleasepool {
        if (style == 0 && g_haptic_light) {
            [g_haptic_light impactOccurred];
            [g_haptic_light prepare];
        } else if (style == 1 && g_haptic_medium) {
            [g_haptic_medium impactOccurred];
            [g_haptic_medium prepare];
        } else if (g_haptic_select) {
            [g_haptic_select selectionChanged];
            [g_haptic_select prepare];
        }
    }
}

uint8_t *ios_http_get_memory(const char *url, int timeout_sec, size_t max_bytes, size_t *out_len)
{
    *out_len = 0;
    if (!url || !*url)
        return NULL;
    @autoreleasepool {
        NSURL *nsurl = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
        if (!nsurl)
            return NULL;
        NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:nsurl
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:(NSTimeInterval)(timeout_sec > 0 ? timeout_sec : 20)];
        [req setValue:@"ReSettlered3-MapBrowser/1.0" forHTTPHeaderField:@"User-Agent"];

        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSData *resultData = nil;
        __block NSInteger statusCode = 0;

        NSURLSessionDataTask *task = [[NSURLSession sharedSession]
            dataTaskWithRequest:req
              completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
                  if (!err && data) {
                      if ([resp isKindOfClass:[NSHTTPURLResponse class]])
                          statusCode = ((NSHTTPURLResponse *)resp).statusCode;
                      else
                          statusCode = 200;
                      resultData = data;
                  }
                  dispatch_semaphore_signal(sem);
              }];
        [task resume];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);

        if (!resultData || statusCode < 200 || statusCode >= 300)
            return NULL;
        size_t len = (size_t)resultData.length;
        if (len > max_bytes)
            len = max_bytes;
        uint8_t *buf = malloc(len + 1);
        if (!buf)
            return NULL;
        memcpy(buf, resultData.bytes, len);
        buf[len] = 0;
        *out_len = len;
        return buf;
    }
}

bool ios_http_download_file(const char *url, const char *dest_path, int timeout_sec)
{
    if (!url || !dest_path)
        return false;
    size_t len = 0;
    uint8_t *data = ios_http_get_memory(url, timeout_sec, 64 * 1024 * 1024, &len);
    if (!data || len < 4096) {
        free(data);
        return false;
    }
    char tmp_path[2048];
    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", dest_path);
    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        free(data);
        return false;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    free(data);
    if (!ok) {
        remove(tmp_path);
        return false;
    }
    if (rename(tmp_path, dest_path) != 0) {
        remove(tmp_path);
        return false;
    }
    return true;
}

#endif /* TARGET_OS_IPHONE */
