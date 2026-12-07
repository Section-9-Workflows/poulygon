// SPDX-License-Identifier: MIT
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native.h"

#define MESH_VERTICES (4u * 1024u * 1024u)
#define INPUT_EVENTS 1024u
struct input_event { uint16_t kind, code; int32_t value; };
struct facet_mesh { uint32_t base, count; int used; struct facet_mesh *next; };
struct mesh_vertex { float position[3]; uint8_t color[4]; int8_t normal[4]; };
struct facet {
    HWND window;
    HDC dc;
    HGLRC context;
    GLuint meshes;
    struct facet_mesh *blocks;
    int closed, focused, captured, screenshot;
    uint8_t keys[96], text[4096];
    uint32_t text_count, event_read, event_write;
    WCHAR surrogate;
    struct input_event events[INPUT_EVENTS];
    PFNGLGENBUFFERSPROC gen_buffers;
    PFNGLDELETEBUFFERSPROC delete_buffers;
    PFNGLBINDBUFFERPROC bind_buffer;
    PFNGLBUFFERDATAPROC buffer_data;
    PFNGLBUFFERSUBDATAPROC buffer_sub_data;
};
/* The window and input live on the application's render thread. */
static _Thread_local struct facet *active;

static double milliseconds(void)
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (double)now.QuadPart * 1000.0 / (double)frequency.QuadPart;
}
static void event(struct facet *f, uint16_t kind, uint16_t code, int value)
{
    if (kind == 1 && code < sizeof(f->keys) * 8u) {
        if (value) f->keys[code / 8] |= (uint8_t)(1u << (code % 8));
        else f->keys[code / 8] &= (uint8_t)~(1u << (code % 8));
    }
    if (f->event_write - f->event_read >= INPUT_EVENTS) {
        /* Preserve the current key state; tell the reader to resynchronize. */
        f->event_read = f->event_write;
        f->events[f->event_write++ % INPUT_EVENTS] = (struct input_event){0, 3, 0};
        f->events[f->event_write++ % INPUT_EVENTS] = (struct input_event){0, 0, 0};
    }
    f->events[f->event_write++ % INPUT_EVENTS] = (struct input_event){kind, code, value};
}
static uint16_t key_code(LPARAM param)
{
    unsigned scan = (unsigned)(param >> 16) & 0xff;
    if (!(param & (1L << 24))) return (uint16_t)scan;
    switch (scan) {
    case 0x1c: return 96; case 0x1d: return 97; case 0x35: return 98;
    case 0x38: return 100; case 0x47: return 102; case 0x48: return 103;
    case 0x49: return 104; case 0x4b: return 105; case 0x4d: return 106;
    case 0x4f: return 107; case 0x50: return 108; case 0x51: return 109;
    case 0x52: return 110; case 0x53: return 111; default: return 0;
    }
}
static void capture(struct facet *f, int enabled)
{
    if (enabled == f->captured) return;
    f->captured = enabled;
    if (enabled) { SetCapture(f->window); ShowCursor(FALSE); }
    else { ReleaseCapture(); ShowCursor(TRUE); ClipCursor(NULL); }
}
static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l)
{
    struct facet *f = (struct facet *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        f = ((CREATESTRUCTW *)l)->lpCreateParams;
        f->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)f);
    }
    if (!f) return DefWindowProcW(window, message, w, l);
    switch (message) {
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; }
        break;
    case WM_CLOSE: f->closed = 1; return 0;
    case WM_SETFOCUS: f->focused = 1; SetCursor(NULL); return 0;
    case WM_KILLFOCUS:
        f->focused = 0;
        capture(f, 0);
        for (unsigned i = 0; i < sizeof(f->keys) * 8u; ++i)
            if (f->keys[i / 8] & (1u << (i % 8))) event(f, 1, (uint16_t)i, 0);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        if (message == WM_KEYDOWN && w == VK_F12 && !(l & (1L << 30))) f->screenshot = 1;
        uint16_t code = key_code(l);
        if (code) event(f, 1, code, message == WM_KEYDOWN || message == WM_SYSKEYDOWN);
        if (message == WM_SYSKEYDOWN && w == VK_F4) return DefWindowProcW(window, message, w, l);
        return 0;
    }
    case WM_CHAR: {
        WCHAR chars[2]; int count = 1;
        if (w >= 0xd800 && w <= 0xdbff) { f->surrogate = (WCHAR)w; return 0; }
        if (w >= 0xdc00 && w <= 0xdfff && f->surrogate) {
            chars[0] = f->surrogate; chars[1] = (WCHAR)w; count = 2;
        } else chars[0] = (WCHAR)w;
        f->surrogate = 0;
        char bytes[8];
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chars, count, bytes, sizeof(bytes), NULL, NULL);
        if (n > 0 && f->text_count + (unsigned)n <= sizeof(f->text)) {
            memcpy(f->text + f->text_count, bytes, (size_t)n); f->text_count += (unsigned)n;
        }
        return 0;
    }
    case WM_LBUTTONDOWN: capture(f, 1); event(f, 1, 272, 1); return 0;
    case WM_LBUTTONUP: event(f, 1, 272, 0); return 0;
    case WM_RBUTTONDOWN: event(f, 1, 273, 1); return 0;
    case WM_RBUTTONUP: event(f, 1, 273, 0); return 0;
    case WM_MOUSEWHEEL: event(f, 2, 8, GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA); return 0;
    case WM_INPUT: {
        RAWINPUT input; UINT size = sizeof(input);
        if (f->focused && f->captured && GetRawInputData((HRAWINPUT)l, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) == sizeof(input)
            && input.header.dwType == RIM_TYPEMOUSE && !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
            if (input.data.mouse.lLastX) event(f, 2, 0, input.data.mouse.lLastX);
            if (input.data.mouse.lLastY) event(f, 2, 1, input.data.mouse.lLastY);
        }
        break;
    }
    }
    return DefWindowProcW(window, message, w, l);
}
static void pump(struct facet *f)
{
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) f->closed = 1;
        TranslateMessage(&message); DispatchMessageW(&message);
    }
}
static PROC gl_proc(const char *name)
{
    PROC proc = wglGetProcAddress(name);
    if ((uintptr_t)proc <= 3 || proc == (PROC)(intptr_t)-1) return NULL;
    return proc;
}
static int has_extension(const char *extensions, const char *name)
{
    if (!extensions) return 0;
    size_t length = strlen(name);
    for (const char *p = extensions; (p = strstr(p, name)); p += length)
        if ((p == extensions || p[-1] == ' ') && (p[length] == ' ' || !p[length])) return 1;
    return 0;
}
static int multisample_format(HDC dc)
{
    PFNWGLGETEXTENSIONSSTRINGARBPROC extensions = (PFNWGLGETEXTENSIONSSTRINGARBPROC)gl_proc("wglGetExtensionsStringARB");
    PFNWGLCHOOSEPIXELFORMATARBPROC choose = (PFNWGLCHOOSEPIXELFORMATARBPROC)gl_proc("wglChoosePixelFormatARB");
    if (!extensions || !choose) return 0;
    const char *supported = extensions(dc);
    if (!has_extension(supported, "WGL_ARB_pixel_format") || !has_extension(supported, "WGL_ARB_multisample")) return 0;
    for (int samples = 4; samples >= 2; samples /= 2) {
        const int attributes[] = {
            WGL_DRAW_TO_WINDOW_ARB, TRUE, WGL_SUPPORT_OPENGL_ARB, TRUE,
            WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
            WGL_DOUBLE_BUFFER_ARB, TRUE, WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB,
            WGL_COLOR_BITS_ARB, 24, WGL_DEPTH_BITS_ARB, 24,
            WGL_SAMPLE_BUFFERS_ARB, 1, WGL_SAMPLES_ARB, samples, 0
        };
        int format = 0; UINT count = 0;
        if (choose(dc, attributes, NULL, 1, &format, &count) && count) return format;
    }
    return 0;
}
static int open_window(struct facet *f, const WNDCLASSW *wc, uint32_t width, uint32_t height,
                       int format, PIXELFORMATDESCRIPTOR *pfd)
{
    f->window = CreateWindowW(wc->lpszClassName, L"Poulygon", WS_POPUP, 0, 0,
        (int)width, (int)height, NULL, NULL, wc->hInstance, f);
    if (!f->window) return 0;
    f->dc = GetDC(f->window);
    if (!f->dc) return 0;
    if (!format) format = ChoosePixelFormat(f->dc, pfd);
    if (!format || !DescribePixelFormat(f->dc, format, sizeof(*pfd), pfd)) return 0;
    if (pfd->dwFlags & PFD_GENERIC_FORMAT) {
        fprintf(stderr, "Poulygon requires a hardware OpenGL driver\n"); return 0;
    }
    if (!SetPixelFormat(f->dc, format, pfd)) return 0;
    f->context = wglCreateContext(f->dc);
    return f->context && wglMakeCurrent(f->dc, f->context);
}
struct facet *facet_open(uint32_t *width, uint32_t *height)
{
    if (active) return NULL;
    struct facet *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    WNDCLASSW wc = {0};
    wc.style = CS_OWNDC; wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"PoulygonWindow";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) goto fail;
    *width = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
    *height = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    PIXELFORMATDESCRIPTOR pfd = {0};
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24;
    if (!open_window(f, &wc, *width, *height, 0, &pfd)) goto fail;
    /* WGL extensions need a current context; a window's pixel format is immutable. */
    int format = multisample_format(f->dc);
    if (format) {
        wglMakeCurrent(NULL, NULL); wglDeleteContext(f->context); f->context = NULL;
        ReleaseDC(f->window, f->dc); f->dc = NULL;
        DestroyWindow(f->window); f->window = NULL;
        if (!open_window(f, &wc, *width, *height, format, &pfd)) goto fail;
    }
#define LOAD(member, type, name) f->member = (type)gl_proc(name); if (!f->member) goto fail
    LOAD(gen_buffers, PFNGLGENBUFFERSPROC, "glGenBuffers");
    LOAD(delete_buffers, PFNGLDELETEBUFFERSPROC, "glDeleteBuffers");
    LOAD(bind_buffer, PFNGLBINDBUFFERPROC, "glBindBuffer");
    LOAD(buffer_data, PFNGLBUFFERDATAPROC, "glBufferData");
    LOAD(buffer_sub_data, PFNGLBUFFERSUBDATAPROC, "glBufferSubData");
#undef LOAD
    typedef BOOL (WINAPI *swap_interval_fn)(int);
    swap_interval_fn swap_interval = (swap_interval_fn)gl_proc("wglSwapIntervalEXT");
    if (swap_interval) swap_interval(1);
    f->gen_buffers(1, &f->meshes);
    f->bind_buffer(GL_ARRAY_BUFFER, f->meshes);
    f->buffer_data(GL_ARRAY_BUFFER, (GLsizeiptr)MESH_VERTICES * sizeof(struct mesh_vertex), NULL, GL_DYNAMIC_DRAW);
    f->bind_buffer(GL_ARRAY_BUFFER, 0);
    if (glGetError() != GL_NO_ERROR) goto fail;
    f->blocks = calloc(1, sizeof(*f->blocks));
    if (!f->blocks) goto fail;
    f->blocks->count = MESH_VERTICES;
    glViewport(0, 0, (GLsizei)*width, (GLsizei)*height);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
    glEnable(GL_MULTISAMPLE);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    const GLfloat ambient[] = {0.32f, 0.38f, 0.48f, 1.0f};
    const GLfloat sunlight[] = {0.80f, 0.68f, 0.50f, 1.0f};
    const GLfloat direction[] = {0.35f, 0.85f, 0.40f, 0.0f};
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, sunlight);
    glLightfv(GL_LIGHT0, GL_POSITION, direction);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    glEnable(GL_COLOR_MATERIAL); glEnable(GL_LIGHT0); glEnable(GL_NORMALIZE);
    glClearColor(0.02f, 0.025f, 0.04f, 1.0f);
    RAWINPUTDEVICE mouse = {1, 2, 0, f->window};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) goto fail;
    GLint samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    char info[512];
    int length = snprintf(info, sizeof(info),
        "OpenGL: %.100s / %.100s / %.100s; %ux%u\nOpenGL quality: %d samples; directional terrain lighting\n",
        glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION), *width, *height, samples);
    /* Share the Rust host's redirected stderr without relying on C stdio setup. */
    if (length > 0) {
        DWORD written;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), info,
            (DWORD)((size_t)length < sizeof(info) ? (size_t)length : sizeof(info) - 1), &written, NULL);
    }
    ShowWindow(f->window, SW_SHOW); UpdateWindow(f->window);
    active = f;
    return f;
fail:
    fprintf(stderr, "Windows display initialization failed (%lu)\n", GetLastError());
    facet_close(f); return NULL;
}
int facet_close(struct facet *f)
{
    if (!f) return 0;
    capture(f, 0);
    if (f->context) {
        if (f->meshes && f->delete_buffers) f->delete_buffers(1, &f->meshes);
        wglMakeCurrent(NULL, NULL); wglDeleteContext(f->context);
    }
    if (f->dc) ReleaseDC(f->window, f->dc);
    if (f->window) DestroyWindow(f->window);
    while (f->blocks) { struct facet_mesh *next = f->blocks->next; free(f->blocks); f->blocks = next; }
    if (active == f) active = NULL;
    free(f); return 0;
}
uint32_t facet_vertex_capacity(void) { return 1024u * 1024u; }
uint32_t facet_indexed_capacity(void) { return 4u * 1024u * 1024u; }
int facet_read_input(struct facet *f, unsigned char *bytes, uint32_t capacity)
{
    pump(f);
    uint32_t n = capacity < f->text_count ? capacity : f->text_count;
    memcpy(bytes, f->text, n); f->text_count -= n;
    memmove(f->text, f->text + n, f->text_count);
    return (int)n;
}
int facet_mesh_create(struct facet *f, const struct facet_quad *quads, uint32_t count,
                      const float offset[3], struct facet_mesh **out, uint32_t *base)
{
    if (!count || count > MESH_VERTICES / 4u) return -EINVAL;
    struct facet_mesh *block = f->blocks;
    uint32_t needed = count * 4u;
    while (block && (block->used || block->count < needed)) block = block->next;
    if (!block) return -ENOSPC;
    struct mesh_vertex *vertices = malloc((size_t)needed * sizeof(*vertices));
    if (!vertices) return -ENOMEM;
    for (uint32_t q = 0; q < count; ++q) {
        double a[3], b[3], normal[3];
        for (unsigned k = 0; k < 3; ++k) {
            a[k] = (double)quads[q].points[1][k] - quads[q].points[0][k];
            b[k] = (double)quads[q].points[2][k] - quads[q].points[0][k];
        }
        for (unsigned k = 0; k < 3; ++k)
            normal[k] = a[(k + 1) % 3] * b[(k + 2) % 3] - a[(k + 2) % 3] * b[(k + 1) % 3];
        double length = hypot(hypot(normal[0], normal[1]), normal[2]);
        if (!isfinite(length)) { free(vertices); return -EINVAL; }
        for (unsigned v = 0; v < 4; ++v) {
            struct mesh_vertex *vertex = &vertices[q * 4u + v];
            for (unsigned k = 0; k < 3; ++k) {
                vertex->position[k] = quads[q].points[v][k] + offset[k];
                if (!isfinite(vertex->position[k])) { free(vertices); return -EINVAL; }
                vertex->normal[k] = length > 0.0 ? (int8_t)lround(normal[k] / length * 127.0) : 0;
            }
            vertex->normal[3] = 0;
            memcpy(vertex->color, quads[q].color, 4);
        }
    }
    struct facet_mesh *remaining = NULL;
    if (block->count > needed) {
        remaining = calloc(1, sizeof(*remaining));
        if (!remaining) { free(vertices); return -ENOMEM; }
        remaining->base = block->base + needed;
        remaining->count = block->count - needed;
        remaining->next = block->next;
    }
    f->bind_buffer(GL_ARRAY_BUFFER, f->meshes);
    f->buffer_sub_data(GL_ARRAY_BUFFER, (GLintptr)block->base * sizeof(*vertices), (GLsizeiptr)needed * sizeof(*vertices), vertices);
    f->bind_buffer(GL_ARRAY_BUFFER, 0);
    free(vertices);
    if (glGetError() != GL_NO_ERROR) { free(remaining); return -EIO; }
    if (remaining) block->next = remaining;
    block->count = needed; block->used = 1;
    *out = block; *base = block->base;
    return 0;
}
void facet_mesh_destroy(struct facet *f, struct facet_mesh *mesh)
{
    mesh->used = 0;
    for (struct facet_mesh *block = f->blocks; block && block->next;) {
        if (!block->used && !block->next->used) {
            struct facet_mesh *next = block->next;
            block->count += next->count; block->next = next->next; free(next);
        } else block = block->next;
    }
}
/* Read the rendered buffer: desktop capture can return an old fullscreen image. */
static void screenshot(struct facet *f)
{
    GLint viewport[4], alignment, buffer;
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[2] <= 0 || viewport[3] <= 0 || viewport[2] > 16384 || viewport[3] > 16384) return;
    size_t row = (size_t)viewport[2] * 3u;
    unsigned char *pixels = malloc(row * (size_t)viewport[3]);
    if (!pixels) return;
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_READ_BUFFER, &buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(viewport[0], viewport[1], viewport[2], viewport[3], GL_RGB, GL_UNSIGNED_BYTE, pixels);
    GLenum error = glGetError();
    glReadBuffer((GLenum)buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    FILE *file = error == GL_NO_ERROR ? fopen("poulygon-frame.tmp", "wb") : NULL;
    if (file) {
        int ok = fprintf(file, "P6\n%d %d\n255\n", viewport[2], viewport[3]) > 0;
        for (int y = viewport[3] - 1; y >= 0 && ok; --y)
            ok = fwrite(pixels + (size_t)y * row, 1, row, file) == row;
        if (fclose(file)) ok = 0;
        if (ok && MoveFileExW(L"poulygon-frame.tmp", L"poulygon-frame.ppm", MOVEFILE_REPLACE_EXISTING))
            fprintf(stderr, "Saved rendered frame to poulygon-frame.ppm\n");
        else fprintf(stderr, "Could not save rendered frame\n");
    } else fprintf(stderr, "Could not capture rendered frame (GL error %u)\n", (unsigned)error);
    free(pixels);
    (void)f;
}

void facet_lighting(struct facet *f, const float ambient[3], const float diffuse[3], const float direction[3])
{
    (void)f;
    GLfloat a[4] = {ambient[0], ambient[1], ambient[2], 1.0f};
    GLfloat d[4] = {diffuse[0], diffuse[1], diffuse[2], 1.0f};
    GLfloat p[4] = {direction[0], direction[1], direction[2], 0.0f};
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, a);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, d);
    glLightfv(GL_LIGHT0, GL_POSITION, p);
}

int facet_scene(struct facet *f, const struct facet_vertex *vertices, uint32_t count,
                const struct facet_index_batch *batches, uint32_t batch_count, const float matrix[16],
                struct facet_metrics *metrics)
{
    pump(f);
    if (f->closed) return 0;
    if (count > facet_indexed_capacity() || count % 3u) return -EINVAL;
    for (unsigned i = 0; i < 16; ++i) if (!isfinite(matrix[i])) return -EINVAL;
    double start = milliseconds();
    memset(metrics, 0, sizeof(*metrics));
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glMatrixMode(GL_PROJECTION); glLoadMatrixf(matrix);
    f->bind_buffer(GL_ARRAY_BUFFER, f->meshes);
    glEnable(GL_LIGHTING); glEnableClientState(GL_NORMAL_ARRAY);
    for (uint32_t b = 0; b < batch_count; ++b) {
        if (batches[b].base > MESH_VERTICES - 65536u || batches[b].count > 0x3fffffu || batches[b].count % 3u) return -EINVAL;
        uintptr_t offset = (uintptr_t)batches[b].base * sizeof(struct mesh_vertex);
        glVertexPointer(3, GL_FLOAT, sizeof(struct mesh_vertex), (void *)offset);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct mesh_vertex), (void *)(offset + offsetof(struct mesh_vertex, color)));
        glNormalPointer(GL_BYTE, sizeof(struct mesh_vertex), (void *)(offset + offsetof(struct mesh_vertex, normal)));
        glDrawElements(GL_TRIANGLES, (GLsizei)batches[b].count, GL_UNSIGNED_SHORT, batches[b].indices);
        ++metrics->draws;
        metrics->index_upload_bytes += batches[b].count * sizeof(uint16_t);
    }
    f->bind_buffer(GL_ARRAY_BUFFER, 0);
    glDisable(GL_LIGHTING); glDisableClientState(GL_NORMAL_ARRAY);
    if (count) {
        glLoadIdentity();
        glVertexPointer(4, GL_FLOAT, sizeof(*vertices), vertices->position);
        glColorPointer(4, GL_FLOAT, sizeof(*vertices), vertices->color);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)count); ++metrics->draws;
    }
    if (glGetError() != GL_NO_ERROR) return -EIO;
    metrics->submit_ms = milliseconds() - start;
    start = milliseconds();
    if (f->screenshot) { f->screenshot = 0; screenshot(f); }
    if (!SwapBuffers(f->dc)) return -EIO;
    metrics->present_ms = milliseconds() - start;
    if (IsIconic(f->window)) Sleep(50);
    return 1;
}
int facet_frame(struct facet *f, const struct facet_vertex *vertices, uint32_t count, struct facet_metrics *metrics)
{
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return facet_scene(f, vertices, count, NULL, 0, identity, metrics);
}
double facet_cpu_seconds(void)
{
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    uint64_t ticks = ((uint64_t)kernel.dwHighDateTime << 32) + kernel.dwLowDateTime;
    ticks += ((uint64_t)user.dwHighDateTime << 32) + user.dwLowDateTime;
    return (double)ticks / 10000000.0;
}
int facet_input_open(const char *path) { (void)path; return active ? 1 : -ENODEV; }
int facet_input_read(int fd, struct input_event *out)
{
    (void)fd;
    if (!active) return -ENODEV;
    pump(active);
    if (active->event_read == active->event_write) return 0;
    *out = active->events[active->event_read++ % INPUT_EVENTS]; return 1;
}
int facet_input_keys(int fd, uint8_t *keys, uint32_t size)
{
    (void)fd;
    if (!active || size != sizeof(active->keys)) return -EINVAL;
    memcpy(keys, active->keys, size); return 0;
}
void facet_input_close(int fd) { (void)fd; }
