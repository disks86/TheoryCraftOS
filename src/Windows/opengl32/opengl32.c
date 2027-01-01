/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* opengl32.dll: OpenGL for Windows programs over the kernel's OpenGL (src/OpenGl). Every GL command is encoded into the calling thread's command buffer by the generated entry
 * points (src/OpenGl/generated/GlEntries.inc) and reaches the kernel through the D3DKMT services of gdi32.dll (CreateContextVirtual with ClientHint OpenGL, Escape,
 * SubmitCommand, Present; src/OpenGl/GlTransport.h); this file adds WGL: contexts (HGLRC = the kernel's context number), making them current on a window's device context,
 * swapping and presenting, pixel formats (gdi32's), wglGetProcAddress over every command the kernel has, the WGL extensions programs look for (ARB_create_context,
 * ARB_pixel_format, EXT_swap_control ...), and font display lists.
 *
 * A frame reaches the window through the kernel when the window is a desktop frame (win32k redirection); otherwise the library reads it back and draws it with SetDIBitsToDevice. */
#include <windows.h>
#include <winternl.h>
#pragma GCC diagnostic ignored "-Wattributes"      /* (this library defines the wgl* functions wingdi.h declares as imports) */
#define GLAPI __declspec(dllexport)
#define EXPORT __declspec(dllexport)
#define APIENTRY WINAPI
#include "../../OpenGl/GlClient.h"
#include "../../OpenGl/GlTransport.h"
#define GL_COMPILE 0x1300
#define GL_UNPACK_ALIGNMENT 0x0CF5
enum { OP_SWAP = 1, OP_FLUSHED = 2 };

/* The D3DKMT services of gdi32.dll (the adapter, the device, the OpenGL context's virtual context, escapes, submissions and presents). */
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDIEnumAdapters2(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDICreateDevice(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDICreateContextVirtual(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDIDestroyContext(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDIEscape(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDIPresent(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDISubmitCommand(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDILock(void *);
__declspec(dllimport) NTSTATUS __cdecl NtGdiDdDDIUnlock(void *);
#define GL_KMT_ENUM_ADAPTERS2 NtGdiDdDDIEnumAdapters2
#define GL_KMT_CREATE_DEVICE NtGdiDdDDICreateDevice
#define GL_KMT_CREATE_CONTEXT_VIRTUAL NtGdiDdDDICreateContextVirtual
#define GL_KMT_DESTROY_CONTEXT NtGdiDdDDIDestroyContext
#define GL_KMT_ESCAPE NtGdiDdDDIEscape
#define GL_KMT_PRESENT NtGdiDdDDIPresent
#define GL_KMT_SUBMIT_COMMAND NtGdiDdDDISubmitCommand
#define GL_KMT_LOCK NtGdiDdDDILock
#define GL_KMT_LOCK_READ_ONLY 1u
#define GL_KMT_UNLOCK NtGdiDdDDIUnlock

static void put32(void *block, UINT at, ULONG v) { memcpy((BYTE *)block + at, &v, 4); }
static void put64(void *block, UINT at, ULONGLONG v) { memcpy((BYTE *)block + at, &v, 8); }
static ULONG get32(const void *block, UINT at) { ULONG v = 0; memcpy(&v, (const BYTE *)block + at, 4); return v; }
static ULONGLONG get64(const void *block, UINT at) { ULONGLONG v = 0; memcpy(&v, (const BYTE *)block + at, 8); return v; }

static CRITICAL_SECTION g_device_lock;
static ULONG g_adapter, g_device;

/* The process's adapter and its D3DKMT device on it: made once, on the first context or escape. */
static int ensure_device(void) {
  if (g_device) return 1;
  EnterCriticalSection(&g_device_lock);
  if (!g_device) {
    BYTE block[16], infos[16 * 20];
    memset(block, 0, sizeof(block));
    memset(infos, 0, sizeof(infos));
    put32(block, 0, 16);
    put64(block, 8, (ULONGLONG)(ULONG_PTR)infos);
    NTSTATUS st = GL_KMT_ENUM_ADAPTERS2(block);
    ULONG adapter = st >= 0 && get32(block, 0) > 0 ? get32(infos, 0) : 0;
    if (adapter) {
      BYTE dev[64];
      memset(dev, 0, sizeof(dev));
      put32(dev, 0, adapter);
      st = GL_KMT_CREATE_DEVICE(dev);
      if (st >= 0 && get32(dev, 12)) {
        g_adapter = adapter;
        g_device = get32(dev, 12);
      }
    }
  }
  LeaveCriticalSection(&g_device_lock);
  return g_device != 0;
}

/* One GL escape (TCOS_GL_OP_*): the driver-private data of D3DKMTEscape is the request structure. */
static NTSTATUS gl_escape(void *request, ULONG size) {
  if (!ensure_device()) return (NTSTATUS)0xC00000BB;
  BYTE block[32];
  memset(block, 0, sizeof(block));
  put32(block, 0, g_adapter);
  put32(block, 4, g_device);
  put64(block, 16, (ULONGLONG)(ULONG_PTR)request);
  put32(block, 24, size);
  return GL_KMT_ESCAPE(block);
}

/* ---- Per thread: the command buffer, the current context and its device context. */
typedef struct ThreadGl {
  GlStream stream;
  GlTrack *track;      /* what the current context has bound (GlClient.h), or NULL: not followed */
  ULONG context;
  HDC dc, read_dc;
  ULONGLONG drawable;
  BYTE escape_buf[sizeof(TcosGlExecute) + GL_STREAM_WORDS * 4];      /* the synchronous stream escape's request */
} ThreadGl;

static DWORD g_tls = TLS_OUT_OF_INDEXES;
static ThreadGl g_fallback;      /* when a thread's own cannot be made: commands then go nowhere */

static ThreadGl *thread_gl(void) {
  if (g_tls == TLS_OUT_OF_INDEXES) return &g_fallback;
  ThreadGl *t = (ThreadGl *)TlsGetValue(g_tls);
  if (!t) {
    t = (ThreadGl *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ThreadGl));
    if (!t) return &g_fallback;
    TlsSetValue(g_tls, t);
  }
  return t;
}

GlStream *gl_stream_current(void) { return &thread_gl()->stream; }

uint64_t gl_stream_submit(const uint32_t *words, uint32_t count) {
  ThreadGl *t = thread_gl();
  if (!t->context || t == &g_fallback || count == 0 || count * 4 > GL_STREAM_WORDS * 4) return 0;
  TcosGlExecute *r = (TcosGlExecute *)t->escape_buf;
  r->op = TCOS_GL_OP_EXECUTE;
  r->context = t->context;
  r->length = count * 4;
  r->reserved = 0;
  r->result = 0;
  memcpy(r->words, words, (SIZE_T)count * 4);
  if (gl_escape(r, (ULONG)(sizeof(TcosGlExecute) + count * 4)) < 0) return 0;
  return r->result;
}

/* A stream nothing waits for: the dxg-worker runs it as a submission of the context (D3DKMTSubmitCommand: the commands and the kept values), and the
 * call returns at once. A context whose bindings are not followed any more (GlTrack.unknown) may have commands in it that write the program's memory when
 * they run - a feedback buffer's - or read it - a persistent mapping's: its streams are all waited for. */
void gl_stream_submit_queued(const uint32_t *words, uint32_t count) {
  ThreadGl *t = thread_gl();
  if (!t->context || t == &g_fallback || count == 0) return;
  if (!t->track || t->track->unknown || !ensure_device()) {
    t->stream.handover = 0;      /* (waited for from here on: in whole buffers, as before) */
    (void)gl_stream_submit(words, count);
    return;
  }
  BYTE block[TCOS_GL_SUBMIT_BYTES] __attribute__((aligned(8)));
  memset(block, 0, sizeof(block));
  put32(block, TCOS_GL_SUBMIT_HCONTEXT, t->context);
  put64(block, TCOS_GL_SUBMIT_PCOMMANDS, (ULONGLONG)(ULONG_PTR)words);
  put32(block, TCOS_GL_SUBMIT_COMMAND_LENGTH, count * 4);
  put64(block, TCOS_GL_SUBMIT_PKEPT, (ULONGLONG)(ULONG_PTR)t->stream.kept);
  put32(block, TCOS_GL_SUBMIT_KEPT_LENGTH, t->stream.kept_used);
  put64(block, TCOS_GL_SUBMIT_KEPT_BASE, (ULONGLONG)(ULONG_PTR)t->stream.kept);
  if (GL_KMT_SUBMIT_COMMAND(block) < 0) (void)gl_stream_submit(words, count);      /* (the queue is full, or no GL: runs here) */
}

/* What each context has bound (GlTrack): kept by the context's number, from when it is first made current - a new context has nothing bound - for as long
 * as the process lives (a slot is not used again: a thread may still hold a deleted context's). A context past the table is not followed. */
#define TRACKED_CONTEXTS 64
static struct { volatile LONG context; GlTrack track; } g_tracks[TRACKED_CONTEXTS];
static GlTrack *track_of(ULONG context) {
  if (!context) return NULL;
  for (int i = 0; i < TRACKED_CONTEXTS; ++i) {
    LONG have = g_tracks[i].context;
    /* (a free slot is taken by whoever puts its context there first) */
    if (!have) have = InterlockedCompareExchange(&g_tracks[i].context, (LONG)context, 0) ? g_tracks[i].context : (LONG)context;
    if (have == (LONG)context) return &g_tracks[i].track;
  }
  return NULL;
}
GlTrack *gl_track_current(void) { return thread_gl()->track; }
void *gl_client_alloc(uint64_t bytes) { return bytes && bytes <= (SIZE_T)-1 ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)bytes) : NULL; }
void gl_client_free(void *memory) {
  if (memory) HeapFree(GetProcessHeap(), 0, memory);
}
/* Two contexts share their objects: a buffer one writes the other's copy of it would not see, so neither copies buffers (GlTrack.maps_off); a texture one
 * gives a new image may be attached to the other's framebuffer object, so neither remembers statuses or follows texture bindings (status_off, tex_off). */
static void tracks_share(ULONG a, ULONG b) {
  GlTrack *first = track_of(a), *second = track_of(b);
  if (first) first->maps_off = first->tex_off = first->status_off = 1;
  if (second) second->maps_off = second->tex_off = second->status_off = 1;
}

#include "../../OpenGl/generated/GlEntries.inc"

/* ---- What is drawn to: a window's client area, or the bitmap selected into a memory device context. The kernel knows a drawable by a number: the HWND, or the HDC with
 * the top bit set for a bitmap. */
#define BITMAP_DRAWABLE 0x8000000000000000ull

static ULONGLONG dc_drawable(HDC dc) {
  if (!dc) return 0;
  HWND window = WindowFromDC(dc);
  if (window) return (ULONGLONG)(ULONG_PTR)window;
  return GetObjectType(dc) == OBJ_MEMDC ? BITMAP_DRAWABLE | (ULONGLONG)(ULONG_PTR)dc : 0;
}

static void drawable_size(HDC dc, ULONGLONG drawable, ULONG *w, ULONG *h) {
  *w = 1;
  *h = 1;
  if (drawable & BITMAP_DRAWABLE) {
    BITMAP bm;
    HGDIOBJ bitmap = GetCurrentObject(dc, OBJ_BITMAP);
    if (bitmap && GetObjectA(bitmap, sizeof(bm), &bm)) {
      if (bm.bmWidth > 0) *w = (ULONG)bm.bmWidth;
      if (bm.bmHeight > 0) *h = (ULONG)bm.bmHeight;
    }
    return;
  }
  RECT rc;
  if (drawable && GetClientRect((HWND)(ULONG_PTR)drawable, &rc)) {
    if (rc.right > rc.left) *w = (ULONG)(rc.right - rc.left);
    if (rc.bottom > rc.top) *h = (ULONG)(rc.bottom - rc.top);
  }
}

/* The surface flags of the DC's pixel format (1 double buffered, 2 depth, 4 stencil, 8 accumulation, 16 alpha). */
static ULONG format_flags(HDC dc) {
  PIXELFORMATDESCRIPTOR pfd;
  int format = GetPixelFormat(dc);
  if (format <= 0 || !DescribePixelFormat(dc, format, sizeof(pfd), &pfd)) return 1 | 2 | 4 | 16;
  ULONG f = 0;
  if (pfd.dwFlags & PFD_DOUBLEBUFFER) f |= 1;
  if (pfd.cDepthBits) f |= 2;
  if (pfd.cStencilBits) f |= 4;
  if (pfd.cAccumBits) f |= 8;
  if (pfd.cAlphaBits) f |= 16;
  /* the accumulation buffer is always offered: programs ask for it in a format that has none */
  return f | 8;
}

/* ---- Contexts */
static ULONG create_context(HDC dc, ULONG share, ULONG major, ULONG minor, ULONG flags) {
  if (dc && GetPixelFormat(dc) <= 0) {
    SetLastError(ERROR_INVALID_PIXEL_FORMAT);
    return 0;
  }
  if (!ensure_device()) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return 0;
  }
  TcosGlCreateData data;
  data.major = major;
  data.minor = minor;
  data.flags = flags;
  data.share = share;      /* (the dxgk context handle of the context it shares objects with) */
  BYTE block[40] __attribute__((aligned(8)));
  memset(block, 0, sizeof(block));
  put32(block, 0, g_device);
  put64(block, 16, (ULONGLONG)(ULONG_PTR)&data);
  put32(block, 24, sizeof(data));
  put32(block, 28, TCOS_GL_CLIENTHINT_OPENGL);
  if (GL_KMT_CREATE_CONTEXT_VIRTUAL(block) < 0 || !get32(block, 32)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return 0;
  }
  const ULONG context = get32(block, 32);
  GlTrack *track = track_of(context);      /* (a core profile context refuses names that were not generated: see GlTrack.strict_names) */
  if (track) track->strict_names = flags & 1;
  if (share) tracks_share(share, context);
  return context;
}

EXPORT HGLRC WINAPI wglCreateContext(HDC dc) { return (HGLRC)(ULONG_PTR)create_context(dc, 0, 3, 3, 0); }
EXPORT HGLRC WINAPI wglCreateLayerContext(HDC dc, int layer) { return layer == 0 ? wglCreateContext(dc) : NULL; }

static BOOL make_current(HDC dc, HDC read_dc, HGLRC rc) {
  ThreadGl *t = thread_gl();
  if (t == &g_fallback) return FALSE;
  gl_stream_flush();
  TcosGlMakeCurrent r;
  memset(&r, 0, sizeof(r));
  r.op = TCOS_GL_OP_MAKE_CURRENT;
  r.context = (ULONG)(ULONG_PTR)rc;
  if (!rc && !t->context) {      /* (releasing when nothing is current: Windows fails that) */
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (rc) {
    const ULONGLONG drawable = dc_drawable(dc);
    if (!drawable || GetPixelFormat(dc) <= 0) {
      SetLastError(drawable ? ERROR_INVALID_PIXEL_FORMAT : ERROR_INVALID_HANDLE);
      return FALSE;
    }
    r.window = drawable;
    ULONG width = 1, height = 1;
    drawable_size(dc, drawable, &width, &height);
    r.width = width;
    r.height = height;
    r.flags = format_flags(dc);
  }
  const NTSTATUS st = gl_escape(&r, sizeof(r));
  if (st < 0) {
    SetLastError(st == (NTSTATUS)0xC0000708 ? ERROR_BUSY : ERROR_INVALID_HANDLE);
    return FALSE;
  }
  t->context = (ULONG)(ULONG_PTR)rc;
  t->track = track_of(t->context);
  t->stream.handover = t->track && !t->track->unknown ? GL_HANDOVER_WORDS : 0;
  t->dc = rc ? dc : NULL;
  t->read_dc = rc ? read_dc : NULL;
  t->drawable = rc ? dc_drawable(dc) : 0;
  return TRUE;
}

EXPORT BOOL WINAPI wglMakeCurrent(HDC dc, HGLRC rc) {
  if (!rc && !dc && !thread_gl()->context) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
  if (!rc && !thread_gl()->context) return TRUE;      /* (with a DC and nothing current: nothing to do) */
  return make_current(dc, dc, rc);
}
static BOOL WINAPI wglMakeContextCurrentARB(HDC draw, HDC read, HGLRC rc) { return make_current(draw, read, rc); }

EXPORT BOOL WINAPI wglDeleteContext(HGLRC rc) {
  if (!rc) return FALSE;
  ThreadGl *t = thread_gl();
  if (t->context == (ULONG)(ULONG_PTR)rc) make_current(NULL, NULL, NULL);
  BYTE block[4];
  memset(block, 0, sizeof(block));
  put32(block, 0, (ULONG)(ULONG_PTR)rc);
  if (GL_KMT_DESTROY_CONTEXT(block) < 0) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

EXPORT HGLRC WINAPI wglGetCurrentContext(void) { return (HGLRC)(ULONG_PTR)thread_gl()->context; }
EXPORT HDC WINAPI wglGetCurrentDC(void) { return thread_gl()->dc; }
static HDC WINAPI wglGetCurrentReadDCARB(void) { return thread_gl()->read_dc; }

EXPORT BOOL WINAPI wglShareLists(HGLRC source, HGLRC target) {
  TcosGlShareLists r;
  memset(&r, 0, sizeof(r));
  r.op = TCOS_GL_OP_SHARE_LISTS;
  r.source = (ULONG)(ULONG_PTR)source;
  r.target = (ULONG)(ULONG_PTR)target;
  tracks_share(r.source, r.target);
  return gl_escape(&r, sizeof(r)) >= 0;
}

EXPORT BOOL WINAPI wglCopyContext(HGLRC source, HGLRC target, UINT mask) {
  if (!source || !target) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  /* (the destination context must not be current on any thread, as Windows requires; the source may be) */
  if (thread_gl()->context == (ULONG)(ULONG_PTR)target) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (mask == 0) return TRUE;
  gl_stream_flush();
  TcosGlCopyContext r;
  memset(&r, 0, sizeof(r));
  r.op = TCOS_GL_OP_COPY_CONTEXT;
  r.source = (ULONG)(ULONG_PTR)source;
  r.target = (ULONG)(ULONG_PTR)target;
  r.mask = mask;
  if (gl_escape(&r, sizeof(r)) < 0) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

/* ---- Presenting */
static void dib_front(HDC dc, ULONG width, ULONG height, const void *pixels) {
  BITMAPINFO bi;
  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = (LONG)width;
  bi.bmiHeader.biHeight = -(LONG)height;      /* top row first */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height, pixels, &bi, DIB_RGB_COLORS);
}

/* The front buffer through D3DKMTLock of its device allocation (rows bottom first in the allocation, B, G, R, A bytes): copied top row first into
 * SetDIBitsToDevice. False when the surface has no device allocation or the lock failed (the caller then reads it through the escape). */
static BOOL blit_front_locked(HDC dc, ULONGLONG drawable) {
  if (!g_device) return FALSE;
  TcosGlSurfaceBuffer r;
  memset(&r, 0, sizeof(r));
  r.op = TCOS_GL_OP_SURFACE_BUFFER;
  r.window = drawable;
  r.back = 0;
  if (gl_escape(&r, sizeof(r)) < 0 || !r.allocation || !r.width || !r.height || r.width > 16384 || r.height > 16384) return FALSE;
  BYTE block[48] __attribute__((aligned(16)));
  memset(block, 0, sizeof(block));
  put32(block, 0, g_device);
  put32(block, 4, r.allocation);
  put32(block, 32, GL_KMT_LOCK_READ_ONLY);
  if (GL_KMT_LOCK(block) < 0) return FALSE;
  const BYTE *locked = (const BYTE *)(UINT_PTR)get64(block, 24);
  BOOL done = FALSE;
  if (locked) {
    const SIZE_T row = (SIZE_T)r.width * 4, bytes = row * r.height;
    BYTE *pixels = (BYTE *)HeapAlloc(GetProcessHeap(), 0, bytes);
    if (pixels) {
      for (ULONG y = 0; y < r.height; ++y) memcpy(pixels + (SIZE_T)y * row, locked + (SIZE_T)(r.height - 1 - y) * row, row);
      dib_front(dc, r.width, r.height, pixels);
      HeapFree(GetProcessHeap(), 0, pixels);
      done = TRUE;
    }
  }
  BYTE unlock_block[16] __attribute__((aligned(16)));
  memset(unlock_block, 0, sizeof(unlock_block));
  ULONG list[2] = {r.allocation, 0};
  put32(unlock_block, 0, g_device);
  put32(unlock_block, 4, 1);
  put64(unlock_block, 8, (ULONGLONG)(ULONG_PTR)list);
  GL_KMT_UNLOCK(unlock_block);
  return done;
}

static void blit_front(HDC dc, ULONGLONG drawable) {
  if (blit_front_locked(dc, drawable)) return;
  TcosGlReadFront r;
  memset(&r, 0, sizeof(r));
  r.op = TCOS_GL_OP_READ_FRONT;
  r.window = drawable;
  if (gl_escape(&r, sizeof(r)) < 0 || !r.width || !r.height) return;
  const SIZE_T bytes = (SIZE_T)r.width * r.height * 4;
  void *pixels = HeapAlloc(GetProcessHeap(), 0, bytes);
  if (!pixels) return;
  r.data = (ULONGLONG)(ULONG_PTR)pixels;
  r.length = (ULONG)bytes;
  if (gl_escape(&r, sizeof(r)) >= 0) dib_front(dc, (ULONG)r.width, (ULONG)r.height, pixels);
  HeapFree(GetProcessHeap(), 0, pixels);
}

static BOOL present(HDC dc, ULONG op) {
  ThreadGl *t = thread_gl();
  gl_stream_flush();
  const ULONGLONG drawable = dc_drawable(dc);
  if (!drawable) return FALSE;
  ULONG width = 1, height = 1;
  drawable_size(dc, drawable, &width, &height);
  if (op == OP_FLUSHED) {
    TcosGlFlushed r;
    memset(&r, 0, sizeof(r));
    r.op = TCOS_GL_OP_FLUSHED;
    r.window = drawable;
    r.width = width;
    r.height = height;
    if (gl_escape(&r, sizeof(r)) < 0) return FALSE;
    if (r.result == 2) return TRUE;      /* (nothing drawn since the last flush) */
    if (r.result == 0) blit_front(dc, drawable);
    return TRUE;
  }
  BYTE block[92] __attribute__((aligned(8)));
  memset(block, 0, sizeof(block));
  put32(block, 0, t->context);
  put64(block, 8, drawable);
  put32(block, TCOS_GL_PRESENT_WIDTH_OFFSET, width);
  put32(block, TCOS_GL_PRESENT_HEIGHT_OFFSET, height);
  put32(block, 88, TCOS_GL_PRESENT_FLIP | TCOS_GL_PRESENT_FLAG);
  if (GL_KMT_PRESENT(block) < 0) return FALSE;
  if (get32(block, TCOS_GL_PRESENT_RESULT_OFFSET) == 0) blit_front(dc, drawable);      /* (a bitmap, or a window the kernel does not draw in) */
  return TRUE;
}

EXPORT BOOL WINAPI wglSwapBuffers(HDC dc) { return present(dc, OP_SWAP); }
EXPORT BOOL WINAPI wglSwapLayerBuffers(HDC dc, UINT planes) { return (planes & WGL_SWAP_MAIN_PLANE) ? wglSwapBuffers(dc) : TRUE; }

EXPORT DWORD WINAPI wglSwapMultipleBuffers(UINT count, const WGLSWAP *swaps) {
  DWORD done = 0;
  for (UINT i = 0; i < count && i < 32; ++i)
    if (wglSwapLayerBuffers(swaps[i].hdc, swaps[i].uiFlags)) done |= 1u << i;
  return done;
}

/* Without a current context GL commands do nothing, and glGetError says so (as Windows' opengl32 does). */
GLAPI GLenum APIENTRY glGetError(void) {
  if (!thread_gl()->context) return 0x0502;      /* GL_INVALID_OPERATION */
  return tcos_glGetError();
}

GLAPI void APIENTRY glFlush(void) {
  tcos_glFlush();
  ThreadGl *t = thread_gl();
  if (t->context && t->dc) present(t->dc, OP_FLUSHED);
}
GLAPI void APIENTRY glFinish(void) {
  tcos_glFinish();
  ThreadGl *t = thread_gl();
  if (t->context && t->dc) present(t->dc, OP_FLUSHED);
}

static int swap_interval = 1;
static BOOL WINAPI wglSwapIntervalEXT(int interval) {
  if (interval < 0) {
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
  swap_interval = interval;      /* (frames are shown as they are swapped: there is no wait for the display) */
  return TRUE;
}
static int WINAPI wglGetSwapIntervalEXT(void) { return swap_interval; }

/* ---- Pixel formats: gdi32's (the display's formats). */
EXPORT int WINAPI wglChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR *pfd) { return ChoosePixelFormat(dc, pfd); }
EXPORT int WINAPI wglDescribePixelFormat(HDC dc, int format, UINT size, PIXELFORMATDESCRIPTOR *pfd) { return DescribePixelFormat(dc, format, size, pfd); }
EXPORT int WINAPI wglGetPixelFormat(HDC dc) { return GetPixelFormat(dc); }
EXPORT BOOL WINAPI wglSetPixelFormat(HDC dc, int format, const PIXELFORMATDESCRIPTOR *pfd) { return SetPixelFormat(dc, format, pfd); }

/* No overlay or underlay planes. */
EXPORT BOOL WINAPI wglDescribeLayerPlane(HDC dc, int format, int plane, UINT size, LAYERPLANEDESCRIPTOR *lpd) { return FALSE; }
EXPORT int WINAPI wglGetLayerPaletteEntries(HDC dc, int plane, int start, int count, COLORREF *colors) { return 0; }
EXPORT int WINAPI wglSetLayerPaletteEntries(HDC dc, int plane, int start, int count, const COLORREF *colors) { return 0; }
EXPORT BOOL WINAPI wglRealizeLayerPalette(HDC dc, int plane, BOOL realize) { return FALSE; }

/* ---- WGL_ARB_create_context, WGL_ARB_pixel_format, WGL_ARB_extensions_string ... */
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_LAYER_PLANE_ARB 0x2093
#define WGL_CONTEXT_FLAGS_ARB 0x2094
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_DEBUG_BIT_ARB 0x1
#define WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB 0x2
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x1
#define WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB 0x2
#define ERROR_INVALID_VERSION_ARB 0x2095
#define ERROR_INVALID_PROFILE_ARB 0x2096

static HGLRC WINAPI wglCreateContextAttribsARB(HDC dc, HGLRC share, const int *attribs) {
  ULONG major = 3, minor = 3, flags = 0;
  int profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB, ctx_flags = 0;
  for (const int *a = attribs; a && a[0]; a += 2) {
    switch (a[0]) {
      case WGL_CONTEXT_MAJOR_VERSION_ARB: major = (ULONG)a[1]; break;
      case WGL_CONTEXT_MINOR_VERSION_ARB: minor = (ULONG)a[1]; break;
      case WGL_CONTEXT_FLAGS_ARB: ctx_flags = a[1]; break;
      case WGL_CONTEXT_PROFILE_MASK_ARB: profile = a[1]; break;
      case WGL_CONTEXT_LAYER_PLANE_ARB: if (a[1] != 0) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; } break;
      default: break;
    }
  }
  /* What the kernel's GL offers: up to 3.3 (the shading language it compiles); a request for more is refused as Windows' drivers do. */
  if (major > 3 || (major == 3 && minor > 3) || major == 0) {
    SetLastError(ERROR_INVALID_VERSION_ARB);
    return NULL;
  }
  if (profile & ~(WGL_CONTEXT_CORE_PROFILE_BIT_ARB | WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB)) {
    SetLastError(ERROR_INVALID_PROFILE_ARB);
    return NULL;
  }
  const BOOL core = (major > 3 || (major == 3 && minor >= 2)) && (profile & WGL_CONTEXT_CORE_PROFILE_BIT_ARB) && !(profile & WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB);
  if (core) flags |= 1;
  if (ctx_flags & WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB) flags |= 2;
  if (ctx_flags & WGL_CONTEXT_DEBUG_BIT_ARB) flags |= 4;
  return (HGLRC)(ULONG_PTR)create_context(dc, (ULONG)(ULONG_PTR)share, major, minor, flags);
}

static const char g_wgl_extensions[] =
    "WGL_ARB_extensions_string WGL_ARB_create_context WGL_ARB_create_context_profile WGL_ARB_pixel_format WGL_ARB_make_current_read WGL_EXT_extensions_string WGL_EXT_swap_control";
static const char *WINAPI wglGetExtensionsStringARB(HDC dc) { return g_wgl_extensions; }
static const char *WINAPI wglGetExtensionsStringEXT(void) { return g_wgl_extensions; }

#define WGL_NUMBER_PIXEL_FORMATS_ARB 0x2000
#define WGL_DRAW_TO_WINDOW_ARB 0x2001
#define WGL_DRAW_TO_BITMAP_ARB 0x2002
#define WGL_ACCELERATION_ARB 0x2003
#define WGL_SUPPORT_GDI_ARB 0x200F
#define WGL_SUPPORT_OPENGL_ARB 0x2010
#define WGL_DOUBLE_BUFFER_ARB 0x2011
#define WGL_STEREO_ARB 0x2012
#define WGL_PIXEL_TYPE_ARB 0x2013
#define WGL_COLOR_BITS_ARB 0x2014
#define WGL_RED_BITS_ARB 0x2015
#define WGL_GREEN_BITS_ARB 0x2017
#define WGL_BLUE_BITS_ARB 0x2019
#define WGL_ALPHA_BITS_ARB 0x201B
#define WGL_ACCUM_BITS_ARB 0x201D
#define WGL_DEPTH_BITS_ARB 0x2022
#define WGL_STENCIL_BITS_ARB 0x2023
#define WGL_AUX_BUFFERS_ARB 0x2024
#define WGL_SWAP_METHOD_ARB 0x2007
#define WGL_SWAP_EXCHANGE_ARB 0x2028
#define WGL_SWAP_COPY_ARB 0x2029
#define WGL_SWAP_UNDEFINED_ARB 0x202A
#define WGL_SAMPLE_BUFFERS_ARB 0x2041
#define WGL_SAMPLES_ARB 0x2042
#define WGL_FULL_ACCELERATION_ARB 0x2027
#define WGL_TYPE_RGBA_ARB 0x202B

static int attribute_of(const PIXELFORMATDESCRIPTOR *p, int count, int attribute, int *out) {
  switch (attribute) {
    case WGL_NUMBER_PIXEL_FORMATS_ARB: *out = count; return 1;
    case WGL_DRAW_TO_WINDOW_ARB: *out = (p->dwFlags & PFD_DRAW_TO_WINDOW) != 0; return 1;
    case WGL_DRAW_TO_BITMAP_ARB: *out = (p->dwFlags & PFD_DRAW_TO_BITMAP) != 0; return 1;
    case WGL_ACCELERATION_ARB: *out = WGL_FULL_ACCELERATION_ARB; return 1;
    case WGL_SUPPORT_GDI_ARB: *out = (p->dwFlags & PFD_SUPPORT_GDI) != 0; return 1;
    case WGL_SUPPORT_OPENGL_ARB: *out = (p->dwFlags & PFD_SUPPORT_OPENGL) != 0; return 1;
    case WGL_DOUBLE_BUFFER_ARB: *out = (p->dwFlags & PFD_DOUBLEBUFFER) != 0; return 1;
    case WGL_STEREO_ARB: *out = 0; return 1;
    case WGL_PIXEL_TYPE_ARB: *out = WGL_TYPE_RGBA_ARB; return 1;
    case WGL_COLOR_BITS_ARB: *out = p->cColorBits; return 1;
    case WGL_RED_BITS_ARB: *out = p->cRedBits; return 1;
    case WGL_GREEN_BITS_ARB: *out = p->cGreenBits; return 1;
    case WGL_BLUE_BITS_ARB: *out = p->cBlueBits; return 1;
    case WGL_ALPHA_BITS_ARB: *out = p->cAlphaBits; return 1;
    case WGL_ACCUM_BITS_ARB: *out = p->cAccumBits; return 1;
    case WGL_DEPTH_BITS_ARB: *out = p->cDepthBits; return 1;
    case WGL_STENCIL_BITS_ARB: *out = p->cStencilBits; return 1;
    case WGL_AUX_BUFFERS_ARB: *out = 0; return 1;
    case WGL_SWAP_METHOD_ARB: *out = (p->dwFlags & PFD_DOUBLEBUFFER) ? WGL_SWAP_EXCHANGE_ARB : WGL_SWAP_UNDEFINED_ARB; return 1;      /* (a swap exchanges the buffers) */
    case WGL_SAMPLE_BUFFERS_ARB: case WGL_SAMPLES_ARB: *out = 0; return 1;
    default: *out = 0; return 0;
  }
}

static BOOL WINAPI wglGetPixelFormatAttribivARB(HDC dc, int format, int layer, UINT n, const int *attributes, int *values) {
  PIXELFORMATDESCRIPTOR p;
  memset(&p, 0, sizeof(p));
  const int count = DescribePixelFormat(dc, 1, sizeof(p), NULL);
  if (n && attributes[0] != WGL_NUMBER_PIXEL_FORMATS_ARB && !DescribePixelFormat(dc, format, sizeof(p), &p)) return FALSE;
  for (UINT i = 0; i < n; ++i) {
    if (attributes[i] != WGL_NUMBER_PIXEL_FORMATS_ARB && format > 0) DescribePixelFormat(dc, format, sizeof(p), &p);
    if (!attribute_of(&p, count, attributes[i], &values[i])) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
  }
  return TRUE;
}

static BOOL WINAPI wglGetPixelFormatAttribfvARB(HDC dc, int format, int layer, UINT n, const int *attributes, float *values) {
  for (UINT i = 0; i < n; ++i) {
    int v = 0;
    if (!wglGetPixelFormatAttribivARB(dc, format, layer, 1, &attributes[i], &v)) return FALSE;
    values[i] = (float)v;
  }
  return TRUE;
}

/* The formats that have every attribute asked for (exact for booleans, at least for sizes), best first: those with the smallest extra sizes. */
static BOOL WINAPI wglChoosePixelFormatARB(HDC dc, const int *int_attributes, const float *float_attributes, UINT max, int *formats, UINT *count) {
  PIXELFORMATDESCRIPTOR p;
  const int n = DescribePixelFormat(dc, 1, sizeof(p), NULL);
  int scores[64], found[64];
  UINT got = 0;
  for (int f = 1; f <= n && f <= 64; ++f) {
    if (!DescribePixelFormat(dc, f, sizeof(p), &p)) continue;
    int ok = 1, score = 0;
    for (const int *a = int_attributes; ok && a && a[0]; a += 2) {
      int v = 0;
      if (!attribute_of(&p, n, a[0], &v)) continue;
      switch (a[0]) {
        case WGL_COLOR_BITS_ARB: case WGL_RED_BITS_ARB: case WGL_GREEN_BITS_ARB: case WGL_BLUE_BITS_ARB: case WGL_ALPHA_BITS_ARB: case WGL_DEPTH_BITS_ARB: case WGL_STENCIL_BITS_ARB: case WGL_ACCUM_BITS_ARB:
        case WGL_AUX_BUFFERS_ARB: case WGL_SAMPLES_ARB: case WGL_SAMPLE_BUFFERS_ARB:
          if (a[0] == WGL_ACCUM_BITS_ARB) break;      /* (accumulation is always there) */
          if (v < a[1]) ok = 0; else score += v - a[1];
          break;
        default: if (v != a[1]) ok = 0; break;
      }
    }
    if (!ok) continue;
    UINT at = got++;
    while (at > 0 && scores[at - 1] > score) { scores[at] = scores[at - 1]; found[at] = found[at - 1]; --at; }
    scores[at] = score;
    found[at] = f;
  }
  for (UINT i = 0; i < got && i < max; ++i) formats[i] = found[i];
  *count = got < max ? got : max;
  return TRUE;
}

/* ---- wglGetProcAddress: every command of the kernel's GL and the WGL extensions, by name. */
typedef struct { const char *name; PROC proc; } ProcEntry;
static const ProcEntry g_procs[] = {
#define GL_PROC(name) {#name, (PROC)(void *)name},
#include "../../OpenGl/generated/GlProcs.inc"
#undef GL_PROC
};
static const ProcEntry g_wgl_procs[] = {
    {"wglChoosePixelFormatARB", (PROC)(void *)wglChoosePixelFormatARB}, {"wglCreateContextAttribsARB", (PROC)(void *)wglCreateContextAttribsARB},
    {"wglGetCurrentReadDCARB", (PROC)(void *)wglGetCurrentReadDCARB}, {"wglGetExtensionsStringARB", (PROC)(void *)wglGetExtensionsStringARB}, {"wglGetExtensionsStringEXT", (PROC)(void *)wglGetExtensionsStringEXT},
    {"wglGetPixelFormatAttribfvARB", (PROC)(void *)wglGetPixelFormatAttribfvARB}, {"wglGetPixelFormatAttribivARB", (PROC)(void *)wglGetPixelFormatAttribivARB},
    {"wglGetSwapIntervalEXT", (PROC)(void *)wglGetSwapIntervalEXT}, {"wglMakeContextCurrentARB", (PROC)(void *)wglMakeContextCurrentARB}, {"wglSwapIntervalEXT", (PROC)(void *)wglSwapIntervalEXT},
};

static int name_compare(const char *a, const char *b) {
  while (*a && *a == *b) { ++a; ++b; }
  return (unsigned char)*a - (unsigned char)*b;
}

EXPORT PROC WINAPI wglGetProcAddress(LPCSTR name) {
  if (!name || (ULONG_PTR)name < 0x10000) return NULL;
  size_t lo = 0, hi = sizeof(g_procs) / sizeof(g_procs[0]);
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    const int c = name_compare(g_procs[mid].name, name);
    if (c == 0) return g_procs[mid].proc;
    if (c < 0) lo = mid + 1; else hi = mid;
  }
  for (size_t i = 0; i < sizeof(g_wgl_procs) / sizeof(g_wgl_procs[0]); ++i)
    if (name_compare(g_wgl_procs[i].name, name) == 0) return g_wgl_procs[i].proc;
  return NULL;
}
EXPORT PROC WINAPI wglGetDefaultProcAddress(LPCSTR name) { return wglGetProcAddress(name); }

/* ---- Font display lists: one list per character, its glyph as a bitmap that moves the raster position by the advance. The glyph comes from GDI's outline service
 * (GGO_BITMAP); when that has nothing, the character is drawn with TextOut into a DIB section and its advance measured with GetTextExtentPoint32. */
typedef struct GlyphBits {
  UINT w, h, pitch;      /* rows of `pitch` bytes, bottom row first (GL's order), one bit a pixel, most significant first */
  int origin_x, origin_y;      /* the bitmap's lower left corner relative to the pen */
  int advance_x, advance_y;
  unsigned char *bits;      /* HeapAlloc'd (null when the glyph is empty) */
} GlyphBits;

static BOOL glyph_by_outline(HDC dc, UINT ch, BOOL wide, GlyphBits *g) {
  static const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
  GLYPHMETRICS gm;
  memset(&gm, 0, sizeof(gm));
  DWORD size = wide ? GetGlyphOutlineW(dc, ch, GGO_BITMAP, &gm, 0, NULL, &identity) : GetGlyphOutlineA(dc, ch, GGO_BITMAP, &gm, 0, NULL, &identity);
  if (size == GDI_ERROR || (size == 0 && gm.gmCellIncX == 0)) return FALSE;
  g->advance_x = gm.gmCellIncX;
  g->advance_y = gm.gmCellIncY;
  g->w = gm.gmBlackBoxX;
  g->h = gm.gmBlackBoxY;
  g->pitch = ((g->w + 31) / 32) * 4;
  g->origin_x = -gm.gmptGlyphOrigin.x;
  g->origin_y = (int)g->h - gm.gmptGlyphOrigin.y;
  g->bits = NULL;
  if (!size || !g->h || (SIZE_T)g->pitch * g->h > size) { g->w = g->h = 0; return TRUE; }
  unsigned char *top_first = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, size);
  g->bits = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)g->pitch * g->h);
  if (!top_first || !g->bits) { HeapFree(GetProcessHeap(), 0, top_first); HeapFree(GetProcessHeap(), 0, g->bits); return FALSE; }
  if (wide) GetGlyphOutlineW(dc, ch, GGO_BITMAP, &gm, size, top_first, &identity);
  else GetGlyphOutlineA(dc, ch, GGO_BITMAP, &gm, size, top_first, &identity);
  for (UINT y = 0; y < g->h; ++y) memcpy(g->bits + (SIZE_T)y * g->pitch, top_first + (SIZE_T)(g->h - 1 - y) * g->pitch, g->pitch);
  HeapFree(GetProcessHeap(), 0, top_first);
  return TRUE;
}

static BOOL glyph_by_drawing(HDC dc, UINT ch, BOOL wide, GlyphBits *g) {
  SIZE extent = {0, 0};
  WCHAR wc = (WCHAR)ch;
  char ac = (char)ch;
  if (!(wide ? GetTextExtentPoint32W(dc, &wc, 1, &extent) : GetTextExtentPoint32A(dc, &ac, 1, &extent)) || extent.cx <= 0 || extent.cy <= 0) return FALSE;
  TEXTMETRICA tm;
  memset(&tm, 0, sizeof(tm));
  GetTextMetricsA(dc, &tm);
  g->advance_x = extent.cx;
  g->advance_y = 0;
  g->w = (UINT)extent.cx;
  g->h = (UINT)extent.cy;
  g->pitch = ((g->w + 31) / 32) * 4;
  g->origin_x = 0;
  g->origin_y = tm.tmDescent;      /* the bitmap's bottom is the cell's: the pen sits on the baseline */
  g->bits = NULL;
  BITMAPINFO bi;
  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = (LONG)g->w;
  bi.bmiHeader.biHeight = (LONG)g->h;      /* bottom row first */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void *pixels = NULL;
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP dib = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &pixels, NULL, 0) : NULL;
  if (!dib || !pixels) { if (dib) DeleteObject(dib); if (mem) DeleteDC(mem); return FALSE; }
  HGDIOBJ old_bitmap = SelectObject(mem, dib);
  HGDIOBJ old_font = SelectObject(mem, GetCurrentObject(dc, OBJ_FONT));
  memset(pixels, 0, (SIZE_T)g->w * g->h * 4);
  SetBkMode(mem, TRANSPARENT);
  SetTextColor(mem, RGB(255, 255, 255));
  if (wide) TextOutW(mem, 0, 0, &wc, 1); else TextOutA(mem, 0, 0, &ac, 1);
  GdiFlush();
  g->bits = (unsigned char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)g->pitch * g->h);
  if (g->bits) {
    const DWORD *p = (const DWORD *)pixels;
    for (UINT y = 0; y < g->h; ++y)
      for (UINT x = 0; x < g->w; ++x)
        if ((p[(SIZE_T)y * g->w + x] & 0xFF00) >= 0x8000) g->bits[(SIZE_T)y * g->pitch + x / 8] |= (unsigned char)(0x80u >> (x % 8));
  }
  SelectObject(mem, old_font);
  SelectObject(mem, old_bitmap);
  DeleteObject(dib);
  DeleteDC(mem);
  return g->bits != NULL;
}

static BOOL use_font_bitmaps(HDC dc, DWORD first, DWORD count, DWORD base, BOOL wide) {
  for (DWORD i = 0; i < count; ++i) {
    GlyphBits g;
    memset(&g, 0, sizeof(g));
    const UINT ch = first + i;
    if (!glyph_by_outline(dc, ch, wide, &g) && !glyph_by_drawing(dc, ch, wide, &g)) memset(&g, 0, sizeof(g));
    glNewList(base + i, GL_COMPILE);
    if (g.bits && g.w && g.h) {
      GLint saved = 4;
      glGetIntegerv(GL_UNPACK_ALIGNMENT, &saved);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);      /* (rows padded to 4 bytes) */
      glBitmap((GLsizei)g.w, (GLsizei)g.h, (GLfloat)g.origin_x, (GLfloat)g.origin_y, (GLfloat)g.advance_x, (GLfloat)g.advance_y, g.bits);
      glPixelStorei(GL_UNPACK_ALIGNMENT, saved);
    } else {
      glBitmap(0, 0, 0, 0, (GLfloat)g.advance_x, (GLfloat)g.advance_y, NULL);
    }
    glEndList();
    if (g.bits) HeapFree(GetProcessHeap(), 0, g.bits);
  }
  return TRUE;
}
EXPORT BOOL WINAPI wglUseFontBitmapsA(HDC dc, DWORD first, DWORD count, DWORD base) { return use_font_bitmaps(dc, first, count, base, FALSE); }
EXPORT BOOL WINAPI wglUseFontBitmapsW(HDC dc, DWORD first, DWORD count, DWORD base) { return use_font_bitmaps(dc, first, count, base, TRUE); }
/* ---- Outline font display lists -----------------------------------------------------------------------------------------------------------------------------
 * wglUseFontOutlines builds one display list a glyph from its TrueType outline (GGO_NATIVE from gdi32: TTPOLYGONHEADER / TTPOLYCURVE records of quadratic
 * curves, in device pixels of the selected font). Coordinates are divided by the font's height (the em square maps to 1.0), as the GLYPHMETRICSFLOAT values
 * are. Curves are subdivided within the chordal deviation; lines become GL_LINE_LOOPs (plus their extrusion lines), polygons a scanline tessellation of the
 * contours by the non-zero winding rule (front face at z = 0, and with extrusion > 0 a back face and side walls at z = -extrusion, each with its normal).
 * Each list advances the modelview matrix by the glyph's cell increment, as Windows' do. Every record read from GDI is bounds-checked, and nothing is
 * drawn until every glyph has been read (a failure makes no lists). */
#define FONT_GL_LINE_LOOP 0x0002
#define FONT_GL_TRIANGLES 0x0004
#define FONT_GL_QUADS 0x0007

typedef struct { double x, y; } FontPt;

typedef struct FontContour {
  FontPt *pts;
  int n, cap;
} FontContour;

typedef struct FontGlyph {
  FontContour *contours;
  int n, cap;
} FontGlyph;

static int font_contour_push(FontContour *c, FontPt p) {
  if (c->n > 0) {
    const FontPt *l = &c->pts[c->n - 1];
    const double dx = l->x - p.x, dy = l->y - p.y;
    if (dx * dx + dy * dy < 1e-24) return 1;      /* (the same point again) */
  }
  if (c->n == c->cap) {
    const int grown = c->cap ? c->cap * 2 : 16;
    if (grown < c->cap || grown > (1 << 22)) return 0;
    FontPt *fresh = (FontPt *)HeapReAlloc(GetProcessHeap(), 0, c->pts, (SIZE_T)grown * sizeof(FontPt));
    if (!fresh) return 0;
    c->pts = fresh;
    c->cap = grown;
  }
  c->pts[c->n++] = p;
  return 1;
}

static double font_fixed(FIXED f) { return (double)f.value + (double)f.fract / 65536.0; }

static int font_flat_enough(const FontPt *p, int n, double tol) {
  /* (the greatest distance of the control points from the chord p[0]..p[n-1], squared: the curve stays within it of the chord, near enough) */
  const double dx = p[n - 1].x - p[0].x, dy = p[n - 1].y - p[0].y;
  const double len2 = dx * dx + dy * dy;
  const double tol2 = tol * tol;
  for (int i = 1; i < n - 1; ++i) {
    const double vx = p[i].x - p[0].x, vy = p[i].y - p[0].y;
    double d2;
    if (len2 < 1e-24) d2 = vx * vx + vy * vy;
    else {
      double t = (vx * dx + vy * dy) / len2;
      if (t < 0) t = 0;
      if (t > 1) t = 1;
      const double ex = vx - t * dx, ey = vy - t * dy;
      d2 = ex * ex + ey * ey;
    }
    if (d2 > tol2) return 0;
  }
  return 1;
}

static int font_quad(FontContour *c, FontPt a, FontPt b, FontPt d, double tol, int depth) {
  const FontPt curve[3] = {a, b, d};
  if (depth >= 16 || font_flat_enough(curve, 3, tol)) return font_contour_push(c, d);
  const FontPt ab = {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5}, bd = {(b.x + d.x) * 0.5, (b.y + d.y) * 0.5};
  const FontPt mid = {(ab.x + bd.x) * 0.5, (ab.y + bd.y) * 0.5};
  if (!font_quad(c, a, ab, mid, tol, depth + 1)) return 0;
  return font_quad(c, mid, bd, d, tol, depth + 1);
}

static int font_cubic(FontContour *c, FontPt a, FontPt b, FontPt d, FontPt e, double tol, int depth) {
  const FontPt curve[4] = {a, b, d, e};
  if (depth >= 16 || font_flat_enough(curve, 4, tol)) return font_contour_push(c, e);
  const FontPt ab = {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
  const FontPt bc = {(b.x + d.x) * 0.5, (b.y + d.y) * 0.5};
  const FontPt cd = {(d.x + e.x) * 0.5, (d.y + e.y) * 0.5};
  const FontPt abc = {(ab.x + bc.x) * 0.5, (ab.y + bc.y) * 0.5};
  const FontPt bcd = {(bc.x + cd.x) * 0.5, (bc.y + cd.y) * 0.5};
  const FontPt mid = {(abc.x + bcd.x) * 0.5, (abc.y + bcd.y) * 0.5};
  if (!font_cubic(c, a, ab, abc, mid, tol, depth + 1)) return 0;
  return font_cubic(c, mid, bcd, cd, e, tol, depth + 1);
}

static void font_free_glyph(FontGlyph *g) {
  for (int i = 0; i < g->n; ++i) if (g->contours[i].pts) HeapFree(GetProcessHeap(), 0, g->contours[i].pts);
  if (g->contours) HeapFree(GetProcessHeap(), 0, g->contours);
  g->contours = NULL;
  g->n = g->cap = 0;
}

static int font_add_contour(FontGlyph *g, FontContour *c) {
  if (c->n >= 3) {
    const double dx = c->pts[0].x - c->pts[c->n - 1].x, dy = c->pts[0].y - c->pts[c->n - 1].y;
    if (dx * dx + dy * dy < 1e-24) --c->n;      /* (the closing point repeated) */
    if (c->n >= 2) {
      if (g->n == g->cap) {
        const int grown = g->cap ? g->cap * 2 : 8;
        if (grown < g->cap || grown > 65536) return 0;
        FontContour *fresh = (FontContour *)HeapReAlloc(GetProcessHeap(), 0, g->contours, (SIZE_T)grown * sizeof(FontContour));
        if (!fresh) return 0;
        g->contours = fresh;
        g->cap = grown;
      }
      g->contours[g->n++] = *c;
      c->pts = NULL;
      c->n = c->cap = 0;
      return 1;
    }
  }
  if (c->pts) HeapFree(GetProcessHeap(), 0, c->pts);
  c->pts = NULL;
  c->n = c->cap = 0;
  return 1;
}

/* Reads the GGO_NATIVE buffer of one glyph into its contours, divided by `em`. False if the records are damaged or memory ran out. */
static int font_parse_outline(const unsigned char *buf, DWORD size, double em, double tol, FontGlyph *out) {
  DWORD off = 0;
  while (off + 16 <= size) {
    TTPOLYGONHEADER head;
    memcpy(&head, buf + off, 16);
    if (head.dwType != TT_POLYGON_TYPE || head.cb < 16 || head.cb > size - off) return 0;
    const DWORD poly_end = off + head.cb;
    FontContour c = {NULL, 0, 0};
    FontPt prev = {font_fixed(head.pfxStart.x) / em, font_fixed(head.pfxStart.y) / em};
    if (!font_contour_push(&c, prev)) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
    DWORD at = off + 16;
    while (at + 4 <= poly_end) {
      WORD type, count;
      memcpy(&type, buf + at, 2);
      memcpy(&count, buf + at + 2, 2);
      if (count == 0 || (DWORD)count > 65535u) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
      const DWORD curve_bytes = 4 + (DWORD)count * 8;
      if (curve_bytes < 4 || curve_bytes > poly_end - at) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
      POINTFX pts[256];
      const POINTFX *apfx = pts;
      POINTFX *allocated = NULL;
      if (count > 256) {
        allocated = (POINTFX *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)count * sizeof(POINTFX));
        if (!allocated) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
        apfx = allocated;
      }
      for (WORD i = 0; i < count; ++i) memcpy((void *)&apfx[i], buf + at + 4 + (DWORD)i * 8, 8);
      int ok = 1;
      if (type == TT_PRIM_LINE) {
        for (WORD i = 0; i < count && ok; ++i) {
          const FontPt q = {font_fixed(apfx[i].x) / em, font_fixed(apfx[i].y) / em};
          ok = font_contour_push(&c, q);
          prev = q;
        }
      } else if (type == TT_PRIM_QSPLINE) {
        for (WORD i = 0; i + 1 < count && i + 1 < count && ok; ++i) {
          const FontPt ctrl = {font_fixed(apfx[i].x) / em, font_fixed(apfx[i].y) / em};
          FontPt end = {font_fixed(apfx[i + 1].x) / em, font_fixed(apfx[i + 1].y) / em};
          if (i + 2 < count) end = (FontPt){(ctrl.x + end.x) * 0.5, (ctrl.y + end.y) * 0.5};
          ok = font_quad(&c, prev, ctrl, end, tol, 0);
          prev = end;
        }
        if (count == 1 && ok) {
          const FontPt q = {font_fixed(apfx[0].x) / em, font_fixed(apfx[0].y) / em};
          ok = font_contour_push(&c, q);
          prev = q;
        }
      } else if (type == TT_PRIM_CSPLINE) {
        if (count % 3 != 0) ok = 0;
        for (WORD i = 0; i + 2 < count && ok; i += 3) {
          FontPt b = {font_fixed(apfx[i].x) / em, font_fixed(apfx[i].y) / em};
          FontPt d = {font_fixed(apfx[i + 1].x) / em, font_fixed(apfx[i + 1].y) / em};
          FontPt e = {font_fixed(apfx[i + 2].x) / em, font_fixed(apfx[i + 2].y) / em};
          if (font_flat_enough((const FontPt[4]){prev, b, d, e}, 4, tol)) {
            ok = font_contour_push(&c, e);
          } else {
            const FontPt ab = {(prev.x + b.x) * 0.5, (prev.y + b.y) * 0.5};
            const FontPt bc = {(b.x + d.x) * 0.5, (b.y + d.y) * 0.5};
            const FontPt cd = {(d.x + e.x) * 0.5, (d.y + e.y) * 0.5};
            const FontPt abc = {(ab.x + bc.x) * 0.5, (ab.y + bc.y) * 0.5};
            const FontPt bcd = {(bc.x + cd.x) * 0.5, (bc.y + cd.y) * 0.5};
            const FontPt mid = {(abc.x + bcd.x) * 0.5, (abc.y + bcd.y) * 0.5};
            ok = font_cubic(&c, prev, ab, abc, mid, tol, 0) && font_cubic(&c, mid, bcd, cd, e, tol, 0);
          }
          prev = e;
        }
      } else {
        ok = 0;
      }
      if (allocated) HeapFree(GetProcessHeap(), 0, allocated);
      if (!ok) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
      at += curve_bytes;
    }
    if (at != poly_end || !font_add_contour(out, &c)) { if (c.pts) HeapFree(GetProcessHeap(), 0, c.pts); return 0; }
    off = poly_end;
  }
  return off == size;
}

typedef struct FontEdge {
  double x0, y0, x1, y1;
  int dir;
} FontEdge;

typedef struct FontCross {
  double x;
  int edge;
} FontCross;

/* Scanline tessellation of a glyph's contours by the non-zero winding rule. Calls `emit` with each triangle (front, counter-clockwise about +z). */
typedef int (*FontTriangleFn)(void *ctx, FontPt a, FontPt b, FontPt d, int front);
static int font_triangulate(const FontGlyph *g, FontTriangleFn emit, void *ctx) {
  int total = 0;
  for (int i = 0; i < g->n; ++i) total += g->contours[i].n;
  if (total < 3 || total > (1 << 20)) return 1;
  FontEdge *edges = (FontEdge *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)total * sizeof(FontEdge));
  double *ys = (double *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)total * sizeof(double));
  if (!edges || !ys) {
    if (edges) HeapFree(GetProcessHeap(), 0, edges);
    if (ys) HeapFree(GetProcessHeap(), 0, ys);
    return 0;
  }
  int ne = 0, ny = 0;
  for (int i = 0; i < g->n; ++i) {
    const FontContour *c = &g->contours[i];
    for (int j = 0; j < c->n; ++j) {
      const FontPt a = c->pts[j], b = c->pts[(j + 1) % c->n];
      ys[ny++] = a.y;
      if (a.y == b.y) continue;
      FontEdge e;
      if (a.y < b.y) { e.x0 = a.x; e.y0 = a.y; e.x1 = b.x; e.y1 = b.y; e.dir = 1; }
      else { e.x0 = b.x; e.y0 = b.y; e.x1 = a.x; e.y1 = a.y; e.dir = -1; }
      edges[ne++] = e;
    }
  }
  /* sort the y coordinates (insertion sort: a glyph has at most a few hundred points) */
  for (int i = 1; i < ny; ++i) {
    const double v = ys[i];
    int j = i - 1;
    while (j >= 0 && ys[j] > v) { ys[j + 1] = ys[j]; --j; }
    ys[j + 1] = v;
  }
  int ok = 1;
  FontCross *cross = NULL;
  int ccap = 0;
  for (int k = 0; k + 1 < ny && ok; ++k) {
    const double y0 = ys[k], y1 = ys[k + 1];
    if (!(y1 > y0)) continue;
    const double mid = (y0 + y1) * 0.5;
    int nc = 0;
    for (int e = 0; e < ne; ++e) {
      if (!(edges[e].y0 <= mid && mid < edges[e].y1)) continue;
      if (nc == ccap) {
        const int grown = ccap ? ccap * 2 : 64;
        if (grown < ccap || grown > 65536) { ok = 0; break; }
        FontCross *fresh = (FontCross *)HeapReAlloc(GetProcessHeap(), 0, cross, (SIZE_T)grown * sizeof(FontCross));
        if (!fresh) { ok = 0; break; }
        cross = fresh;
        ccap = grown;
      }
      const FontEdge *ed = &edges[e];
      const double t = (mid - ed->y0) / (ed->y1 - ed->y0);
      cross[nc].x = ed->x0 + (ed->x1 - ed->x0) * t;
      cross[nc].edge = e;
      ++nc;
    }
    /* sort the crossings by x */
    for (int i = 1; i < nc; ++i) {
      const FontCross v = cross[i];
      int j = i - 1;
      while (j >= 0 && cross[j].x > v.x) { cross[j + 1] = cross[j]; --j; }
      cross[j + 1] = v;
    }
    int wind = 0, left = -1;
    for (int i = 0; i < nc && ok; ++i) {
      const int before = wind;
      wind += edges[cross[i].edge].dir;
      if (before == 0 && wind != 0) {
        left = i;
      } else if (before != 0 && wind == 0 && left >= 0) {
        const FontEdge *el = &edges[cross[left].edge], *er = &edges[cross[i].edge];
        const double xl0 = el->x0 + (el->x1 - el->x0) * (y0 - el->y0) / (el->y1 - el->y0);
        const double xl1 = el->x0 + (el->x1 - el->x0) * (y1 - el->y0) / (el->y1 - el->y0);
        const double xr0 = er->x0 + (er->x1 - er->x0) * (y0 - er->y0) / (er->y1 - er->y0);
        const double xr1 = er->x0 + (er->x1 - er->x0) * (y1 - er->y0) / (er->y1 - er->y0);
        if (xl0 < xr0 || xl1 < xr1) {
          const FontPt a = {xl0, y0}, b = {xr0, y0}, c = {xr1, y1}, d = {xl1, y1};
          if (!emit(ctx, a, b, c, 1) || !emit(ctx, a, c, d, 1)) { ok = 0; break; }
        }
        left = -1;
      }
    }
  }
  if (cross) HeapFree(GetProcessHeap(), 0, cross);
  HeapFree(GetProcessHeap(), 0, edges);
  HeapFree(GetProcessHeap(), 0, ys);
  return ok;
}

typedef struct { int reverse; double z; } FontEmitCtx;

static int font_emit_triangle(void *ctx, FontPt a, FontPt b, FontPt d, int front) {
  (void)front;
  FontEmitCtx *c = (FontEmitCtx *)ctx;
  if (!c->reverse) {
    glVertex3d(a.x, a.y, c->z);
    glVertex3d(b.x, b.y, c->z);
    glVertex3d(d.x, d.y, c->z);
  } else {
    glVertex3d(a.x, a.y, c->z);
    glVertex3d(d.x, d.y, c->z);
    glVertex3d(b.x, b.y, c->z);
  }
  return 1;
}

/* 1 / sqrt(x): a positive start above the root (doubling) and Newton's method, which then falls to it. */
static double font_rsqrt(double x) {
  if (!(x > 0.0)) return 0.0;
  double g = 1.0;
  int k = 0;
  while (g * g < x && k++ < 1024) g *= 2.0;
  for (int i = 0; i < 24; ++i) g = 0.5 * (g + x / g);
  return 1.0 / g;
}

static void font_emit_glyph(const FontGlyph *g, int polygon, double extrusion) {
  if (polygon) {
    glNormal3d(0.0, 0.0, 1.0);
    glBegin(FONT_GL_TRIANGLES);
    FontEmitCtx front = {0, 0.0};
    (void)font_triangulate(g, font_emit_triangle, &front);
    glEnd();
    if (extrusion > 0.0) {
      glNormal3d(0.0, 0.0, -1.0);
      glBegin(FONT_GL_TRIANGLES);
      FontEmitCtx back = {1, -extrusion};
      (void)font_triangulate(g, font_emit_triangle, &back);
      glEnd();
      glBegin(FONT_GL_QUADS);
      for (int i = 0; i < g->n; ++i) {
        const FontContour *c = &g->contours[i];
        double area2 = 0.0;
        for (int j = 0; j < c->n; ++j) {
          const FontPt a = c->pts[j], b = c->pts[(j + 1) % c->n];
          area2 += a.x * b.y - b.x * a.y;
        }
        const int ccw = area2 > 0.0;
        for (int j = 0; j < c->n; ++j) {
          const FontPt a = c->pts[j], b = c->pts[(j + 1) % c->n];
          const double dx = b.x - a.x, dy = b.y - a.y;
          if (dx * dx + dy * dy < 1e-24) continue;
          const double inv = font_rsqrt(dx * dx + dy * dy);
          const double nx = (ccw ? dy : -dy) * inv, ny = (ccw ? -dx : dx) * inv;
          glNormal3d(nx, ny, 0.0);
          if (ccw) {
            glVertex3d(a.x, a.y, 0.0);
            glVertex3d(a.x, a.y, -extrusion);
            glVertex3d(b.x, b.y, -extrusion);
            glVertex3d(b.x, b.y, 0.0);
          } else {
            glVertex3d(a.x, a.y, 0.0);
            glVertex3d(b.x, b.y, 0.0);
            glVertex3d(b.x, b.y, -extrusion);
            glVertex3d(a.x, a.y, -extrusion);
          }
        }
      }
      glEnd();
    }
    return;
  }
  for (int i = 0; i < g->n; ++i) {
    const FontContour *c = &g->contours[i];
    glBegin(FONT_GL_LINE_LOOP);
    for (int j = 0; j < c->n; ++j) glVertex3d(c->pts[j].x, c->pts[j].y, 0.0);
    glEnd();
    if (extrusion > 0.0) {
      glBegin(FONT_GL_LINE_LOOP);
      for (int j = 0; j < c->n; ++j) glVertex3d(c->pts[j].x, c->pts[j].y, -extrusion);
      glEnd();
      glBegin(0x0001 /* GL_LINES */);
      for (int j = 0; j < c->n; ++j) {
        glVertex3d(c->pts[j].x, c->pts[j].y, 0.0);
        glVertex3d(c->pts[j].x, c->pts[j].y, -extrusion);
      }
      glEnd();
    }
  }
}

static BOOL use_font_outlines(HDC dc, DWORD first, DWORD count, DWORD base, FLOAT deviation, FLOAT extrusion, int format, LPGLYPHMETRICSFLOAT gm_out, BOOL wide) {
  if (!dc || !GetCurrentObject(dc, OBJ_FONT)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (format != WGL_FONT_LINES && format != WGL_FONT_POLYGONS) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!(deviation >= 0.0f) || !(extrusion >= 0.0f)) {      /* (also refuses a NaN) */
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (count == 0) return TRUE;
  TEXTMETRICW tm;
  memset(&tm, 0, sizeof(tm));
  if (!GetTextMetricsW(dc, &tm)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  double em = tm.tmHeight < 0 ? -(double)tm.tmHeight : (double)tm.tmHeight;
  if (!(em >= 1.0)) em = 1.0;      /* (the em square maps to 1.0) */
  const double tol = deviation > 0.0f ? (double)deviation : 1.0 / em;      /* (one design unit) */
  static const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
  FontGlyph *glyphs = (FontGlyph *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)count * sizeof(FontGlyph));
  GLYPHMETRICS *metrics = (GLYPHMETRICS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)count * sizeof(GLYPHMETRICS));
  if (!glyphs || !metrics) {
    if (glyphs) HeapFree(GetProcessHeap(), 0, glyphs);
    if (metrics) HeapFree(GetProcessHeap(), 0, metrics);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  int ok = 1;
  DWORD error = 0;
  for (DWORD i = 0; i < count && ok; ++i) {
    const UINT ch = first + i;
    GLYPHMETRICS gm;
    memset(&gm, 0, sizeof(gm));
    DWORD needed = wide ? GetGlyphOutlineW(dc, ch, GGO_NATIVE, &gm, 0, NULL, &identity)
                        : GetGlyphOutlineA(dc, ch, GGO_NATIVE, &gm, 0, NULL, &identity);
    if (needed == GDI_ERROR) {
      ok = 0;
      error = ERROR_GEN_FAILURE;
      break;
    }
    if (needed) {
      unsigned char *buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, needed);
      if (!buf) {
        ok = 0;
        error = ERROR_NOT_ENOUGH_MEMORY;
        break;
      }
      const DWORD got = wide ? GetGlyphOutlineW(dc, ch, GGO_NATIVE, &gm, needed, buf, &identity)
                             : GetGlyphOutlineA(dc, ch, GGO_NATIVE, &gm, needed, buf, &identity);
      if (got == GDI_ERROR || got > needed || !font_parse_outline(buf, got, em, tol, &glyphs[i])) {
        HeapFree(GetProcessHeap(), 0, buf);
        ok = 0;
        error = got == GDI_ERROR ? ERROR_GEN_FAILURE : ERROR_INVALID_DATA;
        break;
      }
      HeapFree(GetProcessHeap(), 0, buf);
    }
    metrics[i] = gm;
  }
  if (ok) {
    for (DWORD i = 0; i < count; ++i) {
      glNewList(base + i, GL_COMPILE);
      font_emit_glyph(&glyphs[i], format == WGL_FONT_POLYGONS, (double)extrusion);
      glTranslated((double)metrics[i].gmCellIncX / em, (double)metrics[i].gmCellIncY / em, 0.0);
      glEndList();
    }
    if (gm_out) {
      for (DWORD i = 0; i < count; ++i) {
        gm_out[i].gmfBlackBoxX = (FLOAT)((double)metrics[i].gmBlackBoxX / em);
        gm_out[i].gmfBlackBoxY = (FLOAT)((double)metrics[i].gmBlackBoxY / em);
        gm_out[i].gmfptGlyphOrigin.x = (FLOAT)((double)metrics[i].gmptGlyphOrigin.x / em);
        gm_out[i].gmfptGlyphOrigin.y = (FLOAT)((double)metrics[i].gmptGlyphOrigin.y / em);
        gm_out[i].gmfCellIncX = (FLOAT)((double)metrics[i].gmCellIncX / em);
        gm_out[i].gmfCellIncY = (FLOAT)((double)metrics[i].gmCellIncY / em);
      }
    }
  }
  for (DWORD i = 0; i < count; ++i) font_free_glyph(&glyphs[i]);
  HeapFree(GetProcessHeap(), 0, glyphs);
  HeapFree(GetProcessHeap(), 0, metrics);
  if (!ok) {
    SetLastError(error);
    return FALSE;
  }
  return TRUE;
}

EXPORT BOOL WINAPI wglUseFontOutlinesA(HDC dc, DWORD first, DWORD count, DWORD base, FLOAT deviation, FLOAT extrusion, int format, LPGLYPHMETRICSFLOAT gm) {
  return use_font_outlines(dc, first, count, base, deviation, extrusion, format, gm, FALSE);
}
EXPORT BOOL WINAPI wglUseFontOutlinesW(HDC dc, DWORD first, DWORD count, DWORD base, FLOAT deviation, FLOAT extrusion, int format, LPGLYPHMETRICSFLOAT gm) {
  return use_font_outlines(dc, first, count, base, deviation, extrusion, format, gm, TRUE);
}
/* (the debug runtime's entry point: nothing to debug in the retail runtime, answers 0 as Windows' does) */
EXPORT GLint WINAPI glDebugEntry(GLint unknown1, GLint unknown2) {
  (void)unknown1;
  (void)unknown2;
  return 0;
}
