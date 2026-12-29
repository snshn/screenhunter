/* See LICENSE for license details. */
#include "screenhunter.h"

#ifdef SH_BACKEND_WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002U
#endif

typedef BOOL (WINAPI *SetDpiCtxFn)(DPI_AWARENESS_CONTEXT);

typedef struct {
    const char *progname;
    HWND target_hwnd;
    int origin_x;
    int origin_y;
    POINT saved_cursor;
    int has_saved_cursor;
} Win32Context;

static void enable_dpi_awareness(void)
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (user32) {
        /* Cast via void(*)(void) to avoid -Wpedantic object/function cast warning */
        FARPROC raw = GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (raw) {
            SetDpiCtxFn fn;
            memcpy(&fn, &raw, sizeof(fn));
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
                return;
            }
        }
    }
    SetProcessDPIAware();
}

static int win32_available(void)
{
    return 1;
}

static int win32_init(SHBackend *self, const SHOptions *opts, const char *progname)
{
    Win32Context *ctx;

    enable_dpi_awareness();

    ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }
    ctx->progname = progname ? progname : "screenhunter";

    if (opts->window_id != 0) {
        ctx->target_hwnd = (HWND)(uintptr_t)opts->window_id;
        if (!IsWindow(ctx->target_hwnd)) {
            fprintf(stderr, "%s: invalid Win32 window handle 0x%llx\n",
                    ctx->progname, (unsigned long long)opts->window_id);
            free(ctx);
            return -1;
        }
    }

    if (GetCursorPos(&ctx->saved_cursor)) {
        ctx->has_saved_cursor = 1;
    }

    self->ctx = ctx;
    return 0;
}

static int win32_capture(SHBackend *self, SHImage *out)
{
    Win32Context *ctx = (Win32Context *)self->ctx;
    HDC src_dc = NULL;
    HDC mem_dc = NULL;
    HBITMAP bmp = NULL;
    HGDIOBJ old_obj = NULL;
    int cap_x = 0, cap_y = 0, cap_w = 0, cap_h = 0;
    BITMAPINFO bmi;
    uint8_t *bgra = NULL;
    uint8_t *rgba = NULL;
    size_t pixel_count;
    int ok = 0;

    sh_image_free(out);

    if (ctx->target_hwnd) {
        RECT rc;
        if (!GetWindowRect(ctx->target_hwnd, &rc)) {
            fprintf(stderr, "%s: GetWindowRect failed (error %lu)\n",
                    ctx->progname, (unsigned long)GetLastError());
            return -1;
        }
        cap_x = (int)rc.left;
        cap_y = (int)rc.top;
        cap_w = (int)(rc.right - rc.left);
        cap_h = (int)(rc.bottom - rc.top);
        src_dc = GetWindowDC(ctx->target_hwnd);
    } else {
        cap_x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        cap_y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        cap_w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        cap_h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        src_dc = GetDC(NULL);
    }

    if (!src_dc || cap_w <= 0 || cap_h <= 0) {
        fprintf(stderr, "%s: unable to acquire Win32 DC or screen dimensions\n",
                ctx->progname);
        goto cleanup;
    }

    pixel_count = (size_t)cap_w * (size_t)cap_h;
    if ((size_t)cap_w > SIZE_MAX / (size_t)cap_h || pixel_count > SIZE_MAX / 4U) {
        goto cleanup;
    }

    mem_dc = CreateCompatibleDC(src_dc);
    bmp = CreateCompatibleBitmap(src_dc, cap_w, cap_h);
    if (!mem_dc || !bmp) {
        fprintf(stderr, "%s: failed to create Win32 compatible bitmap\n",
                ctx->progname);
        goto cleanup;
    }

    old_obj = SelectObject(mem_dc, bmp);

    if (ctx->target_hwnd) {
        if (!PrintWindow(ctx->target_hwnd, mem_dc, PW_RENDERFULLCONTENT)) {
            if (!BitBlt(mem_dc, 0, 0, cap_w, cap_h, src_dc, 0, 0, SRCCOPY | CAPTUREBLT)) {
                fprintf(stderr, "%s: window capture failed (error %lu)\n",
                        ctx->progname, (unsigned long)GetLastError());
                goto cleanup;
            }
        }
    } else {
        if (!BitBlt(mem_dc, 0, 0, cap_w, cap_h, src_dc, cap_x, cap_y, SRCCOPY | CAPTUREBLT)) {
            fprintf(stderr, "%s: BitBlt failed (error %lu)\n",
                    ctx->progname, (unsigned long)GetLastError());
            goto cleanup;
        }
    }

    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)cap_w;
    bmi.bmiHeader.biHeight = -(LONG)cap_h; /* top-down DIB */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    bgra = malloc(pixel_count * 4U);
    rgba = malloc(pixel_count * 4U);
    if (!bgra || !rgba) {
        fprintf(stderr, "%s: out of memory allocating Win32 capture buffer\n",
                ctx->progname);
        goto cleanup;
    }

    if (GetDIBits(mem_dc, bmp, 0, (UINT)cap_h, bgra, &bmi, DIB_RGB_COLORS) == 0) {
        fprintf(stderr, "%s: GetDIBits failed (error %lu)\n",
                ctx->progname, (unsigned long)GetLastError());
        goto cleanup;
    }

    for (size_t i = 0; i < pixel_count; i++) {
        rgba[i * 4U + 0] = bgra[i * 4U + 2];
        rgba[i * 4U + 1] = bgra[i * 4U + 1];
        rgba[i * 4U + 2] = bgra[i * 4U + 0];
        rgba[i * 4U + 3] = 255;
    }

    ctx->origin_x = cap_x;
    ctx->origin_y = cap_y;
    out->width = (unsigned int)cap_w;
    out->height = (unsigned int)cap_h;
    out->has_alpha = 0;
    out->pixels = rgba;
    rgba = NULL;
    ok = 1;

cleanup:
    free(bgra);
    free(rgba);
    if (old_obj && mem_dc) {
        SelectObject(mem_dc, old_obj);
    }
    if (bmp) {
        DeleteObject(bmp);
    }
    if (mem_dc) {
        DeleteDC(mem_dc);
    }
    if (src_dc) {
        ReleaseDC(ctx->target_hwnd, src_dc);
    }
    return ok ? 0 : -1;
}

static int win32_move(SHBackend *self, int x, int y)
{
    Win32Context *ctx = (Win32Context *)self->ctx;
    int screen_x = ctx->origin_x + x;
    int screen_y = ctx->origin_y + y;
    int virt_x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int virt_y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int virt_w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int virt_h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT inp;

    if (virt_w <= 1 || virt_h <= 1) {
        return SetCursorPos(screen_x, screen_y) ? 0 : -1;
    }

    memset(&inp, 0, sizeof(inp));
    inp.type = INPUT_MOUSE;
    inp.mi.dx = (LONG)(((int64_t)(screen_x - virt_x) * 65535LL + (virt_w / 2)) /
                       (int64_t)(virt_w - 1));
    inp.mi.dy = (LONG)(((int64_t)(screen_y - virt_y) * 65535LL + (virt_h / 2)) /
                       (int64_t)(virt_h - 1));
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

    return (SendInput(1, &inp, (int)sizeof(INPUT)) == 1) ? 0 : -1;
}

static int win32_click(SHBackend *self, SHButton button, unsigned int hold_ms)
{
    INPUT down_inp, up_inp;
    DWORD down_flag, up_flag;

    (void)self;
    if (button == SH_BUTTON_RIGHT) {
        down_flag = MOUSEEVENTF_RIGHTDOWN;
        up_flag = MOUSEEVENTF_RIGHTUP;
    } else if (button == SH_BUTTON_MIDDLE) {
        down_flag = MOUSEEVENTF_MIDDLEDOWN;
        up_flag = MOUSEEVENTF_MIDDLEUP;
    } else {
        down_flag = MOUSEEVENTF_LEFTDOWN;
        up_flag = MOUSEEVENTF_LEFTUP;
    }

    memset(&down_inp, 0, sizeof(down_inp));
    down_inp.type = INPUT_MOUSE;
    down_inp.mi.dwFlags = down_flag;

    memset(&up_inp, 0, sizeof(up_inp));
    up_inp.type = INPUT_MOUSE;
    up_inp.mi.dwFlags = up_flag;

    if (SendInput(1, &down_inp, (int)sizeof(INPUT)) != 1) {
        return -1;
    }
    sh_msleep(hold_ms);
    if (SendInput(1, &up_inp, (int)sizeof(INPUT)) != 1) {
        return -1;
    }
    return 0;
}

static int win32_restore_cursor(SHBackend *self)
{
    Win32Context *ctx = (Win32Context *)self->ctx;

    if (!ctx->has_saved_cursor) {
        return 0;
    }
    return SetCursorPos((int)ctx->saved_cursor.x, (int)ctx->saved_cursor.y) ? 0 : -1;
}

static void win32_shutdown(SHBackend *self)
{
    Win32Context *ctx = (Win32Context *)self->ctx;
    free(ctx);
    self->ctx = NULL;
}

static SHBackend g_win32_backend = {
    "win32",
    win32_available,
    win32_init,
    win32_capture,
    win32_move,
    win32_click,
    win32_restore_cursor,
    win32_shutdown,
    NULL
};

SHBackend *sh_backend_win32(void)
{
    return &g_win32_backend;
}

#endif /* SH_BACKEND_WIN32 */
