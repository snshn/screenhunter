/* See LICENSE for license details. */
#include "screenhunter.h"

#ifdef SH_BACKEND_MACOS

#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *progname;
    int verbose;
    uint64_t window_id;
    CGPoint saved_cursor;
    int has_saved_cursor;
    CGPoint last_cursor;
    double origin_x;
    double origin_y;
    double scale_x;
    double scale_y;
} MacOSContext;

static int cgimage_to_rgba(CGImageRef cgimg, SHImage *out)
{
    size_t width, height, bytes_per_row, pixel_count;
    uint8_t *pixels = NULL;
    CGColorSpaceRef cs = NULL;
    CGContextRef ctx = NULL;

    memset(out, 0, sizeof(*out));
    if (!cgimg) {
        return -1;
    }

    width = CGImageGetWidth(cgimg);
    height = CGImageGetHeight(cgimg);
    if (width == 0 || height == 0 || width > SIZE_MAX / height) {
        return -1;
    }
    pixel_count = width * height;
    if (pixel_count > SIZE_MAX / 4U) {
        return -1;
    }

    bytes_per_row = width * 4U;
    pixels = malloc(pixel_count * 4U);
    if (!pixels) {
        return -1;
    }

    cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) {
        cs = CGColorSpaceCreateDeviceRGB();
    }
    if (!cs) {
        free(pixels);
        return -1;
    }

    /* Non-premultiplied RGBA order: R, G, B, X */
    ctx = CGBitmapContextCreate(
        pixels, width, height, 8, bytes_per_row, cs,
        (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big
    );
    CGColorSpaceRelease(cs);
    if (!ctx) {
        free(pixels);
        return -1;
    }

    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
    CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)width, (CGFloat)height), cgimg);
    CGContextRelease(ctx);

    for (size_t i = 0; i < pixel_count; i++) {
        pixels[i * 4U + 3U] = 255;
    }

    out->width = (unsigned int)width;
    out->height = (unsigned int)height;
    out->has_alpha = 0;
    out->pixels = pixels;
    return 0;
}

static int macos_available(void)
{
    return 1;
}

static int macos_init(SHBackend *self, const SHOptions *opts, const char *progname)
{
    MacOSContext *ctx;
    CGEventRef ev;

    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }
    ctx->progname = progname ? progname : "screenhunter";
    ctx->verbose = opts->verbose;
    ctx->window_id = opts->window_id;
    ctx->scale_x = 1.0;
    ctx->scale_y = 1.0;

    if (!CGPreflightScreenCaptureAccess()) {
        fprintf(stderr,
                "%s: macOS Screen Recording permission is required "
                "(System Settings -> Privacy & Security -> Screen & System Audio Recording)\n",
                ctx->progname);
        /* Still allow attempt in case the user grants permission on prompt */
        CGRequestScreenCaptureAccess();
    }

    if (!opts->just_scan && !AXIsProcessTrusted()) {
        fprintf(stderr,
                "%s: warning: macOS Accessibility permission is not granted; "
                "synthetic clicks may be ignored "
                "(System Settings -> Privacy & Security -> Accessibility)\n",
                ctx->progname);
    }

    ev = CGEventCreate(NULL);
    if (ev) {
        ctx->saved_cursor = CGEventGetLocation(ev);
        ctx->last_cursor = ctx->saved_cursor;
        ctx->has_saved_cursor = 1;
        CFRelease(ev);
    }

    self->ctx = ctx;
    return 0;
}

static int macos_capture(SHBackend *self, SHImage *out)
{
    MacOSContext *ctx = (MacOSContext *)self->ctx;

    sh_image_free(out);

    @autoreleasepool {
        if (@available(macOS 14.0, *)) {
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            __block SCShareableContent *content = nil;
            __block NSError *contentErr = nil;

            [SCShareableContent
                getShareableContentExcludingDesktopWindows:NO
                                       onScreenWindowsOnly:YES
                                         completionHandler:^(SCShareableContent *sc, NSError *err) {
                content = sc;
                contentErr = err;
                dispatch_semaphore_signal(sem);
            }];

            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC)) != 0 ||
                !content) {
                fprintf(stderr, "%s: ScreenCaptureKit failed to enumerate displays/windows: %s\n",
                        ctx->progname,
                        contentErr ? [[contentErr localizedDescription] UTF8String] : "timed out");
                return -1;
            }

            SCContentFilter *filter = nil;
            CGRect frame = CGRectZero;

            if (ctx->window_id != 0) {
                SCWindow *targetWin = nil;
                for (SCWindow *w in content.windows) {
                    if ((uint64_t)w.windowID == ctx->window_id) {
                        targetWin = w;
                        break;
                    }
                }
                if (!targetWin) {
                    fprintf(stderr, "%s: macOS window ID %llu not found or not on screen\n",
                            ctx->progname, (unsigned long long)ctx->window_id);
                    return -1;
                }
                filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:targetWin];
                frame = targetWin.frame;
            } else {
                CGDirectDisplayID mainID = CGMainDisplayID();
                SCDisplay *targetDisp = nil;
                for (SCDisplay *d in content.displays) {
                    if (d.displayID == mainID) {
                        targetDisp = d;
                        break;
                    }
                }
                if (!targetDisp && content.displays.count > 0) {
                    targetDisp = content.displays[0];
                }
                if (!targetDisp) {
                    fprintf(stderr, "%s: no capturable macOS display found\n", ctx->progname);
                    return -1;
                }
                filter = [[SCContentFilter alloc] initWithDisplay:targetDisp excludingWindows:@[]];
                frame = targetDisp.frame;
            }

            CGFloat scale = filter.pointPixelScale;
            if (scale <= 0.0) {
                scale = 1.0;
            }

            SCStreamConfiguration *cfg = [[SCStreamConfiguration alloc] init];
            cfg.width = (size_t)llround(frame.size.width * scale);
            cfg.height = (size_t)llround(frame.size.height * scale);
            cfg.showsCursor = NO;
            cfg.capturesAudio = NO;

            __block CGImageRef captured = NULL;
            __block NSError *capErr = nil;

            [SCScreenshotManager
                captureImageWithFilter:filter
                         configuration:cfg
                     completionHandler:^(CGImageRef image, NSError *err) {
                if (image) {
                    captured = CGImageRetain(image);
                }
                capErr = err;
                dispatch_semaphore_signal(sem);
            }];

            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC)) != 0 ||
                !captured) {
                fprintf(stderr, "%s: ScreenCaptureKit screenshot failed: %s\n",
                        ctx->progname,
                        capErr ? [[capErr localizedDescription] UTF8String] : "timed out");
                return -1;
            }

            int rc = cgimage_to_rgba(captured, out);
            CGImageRelease(captured);
            if (rc != 0) {
                fprintf(stderr, "%s: failed to decode captured macOS CGImage\n", ctx->progname);
                return -1;
            }

            ctx->origin_x = (double)frame.origin.x;
            ctx->origin_y = (double)frame.origin.y;
            ctx->scale_x = (frame.size.width > 0.0)
                ? ((double)out->width / (double)frame.size.width) : 1.0;
            ctx->scale_y = (frame.size.height > 0.0)
                ? ((double)out->height / (double)frame.size.height) : 1.0;
            return 0;
        } else {
            fprintf(stderr, "%s: macOS 14.0+ (ScreenCaptureKit) is required\n",
                    ctx->progname);
            return -1;
        }
    }
}

static int macos_move(SHBackend *self, int x, int y)
{
    MacOSContext *ctx = (MacOSContext *)self->ctx;
    double px = ctx->origin_x + ((double)x / ctx->scale_x);
    double py = ctx->origin_y + ((double)y / ctx->scale_y);
    CGPoint pt = CGPointMake((CGFloat)px, (CGFloat)py);
    CGEventRef move_ev;

    CGWarpMouseCursorPosition(pt);
    CGAssociateMouseAndMouseCursorPosition(true);

    move_ev = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, pt, kCGMouseButtonLeft);
    if (move_ev) {
        CGEventPost(kCGHIDEventTap, move_ev);
        CFRelease(move_ev);
    }

    ctx->last_cursor = pt;
    return 0;
}

static int macos_click(SHBackend *self, SHButton button, unsigned int hold_ms)
{
    MacOSContext *ctx = (MacOSContext *)self->ctx;
    CGEventType down_type, up_type;
    CGMouseButton cg_btn;
    CGEventRef down_ev, up_ev;

    if (button == SH_BUTTON_RIGHT) {
        down_type = kCGEventRightMouseDown;
        up_type = kCGEventRightMouseUp;
        cg_btn = kCGMouseButtonRight;
    } else if (button == SH_BUTTON_MIDDLE) {
        down_type = kCGEventOtherMouseDown;
        up_type = kCGEventOtherMouseUp;
        cg_btn = kCGMouseButtonCenter;
    } else {
        down_type = kCGEventLeftMouseDown;
        up_type = kCGEventLeftMouseUp;
        cg_btn = kCGMouseButtonLeft;
    }

    down_ev = CGEventCreateMouseEvent(NULL, down_type, ctx->last_cursor, cg_btn);
    up_ev = CGEventCreateMouseEvent(NULL, up_type, ctx->last_cursor, cg_btn);
    if (!down_ev || !up_ev) {
        if (down_ev) CFRelease(down_ev);
        if (up_ev) CFRelease(up_ev);
        return -1;
    }

    CGEventPost(kCGHIDEventTap, down_ev);
    CFRelease(down_ev);

    sh_msleep(hold_ms);

    CGEventPost(kCGHIDEventTap, up_ev);
    CFRelease(up_ev);
    return 0;
}

static int macos_restore_cursor(SHBackend *self)
{
    MacOSContext *ctx = (MacOSContext *)self->ctx;

    if (!ctx->has_saved_cursor) {
        return 0;
    }
    CGWarpMouseCursorPosition(ctx->saved_cursor);
    CGAssociateMouseAndMouseCursorPosition(true);
    return 0;
}

static void macos_shutdown(SHBackend *self)
{
    MacOSContext *ctx = (MacOSContext *)self->ctx;
    free(ctx);
    self->ctx = NULL;
}

static SHBackend g_macos_backend = {
    "macos",
    macos_available,
    macos_init,
    macos_capture,
    macos_move,
    macos_click,
    macos_restore_cursor,
    macos_shutdown,
    NULL
};

SHBackend *sh_backend_macos(void)
{
    return &g_macos_backend;
}

#endif /* SH_BACKEND_MACOS */
