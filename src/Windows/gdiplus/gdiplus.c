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

/* gdiplus.dll for TheoryCraftOS: GDI+, the drawing and imaging API Windows programs use through gdiplus.h (and the System.Drawing classes of .NET).
 *
 * This part covers startup, GpBitmap (from a caller's pixels or allocated; get/set pixel, LockBits/UnlockBits, format conversion, clone),
 * GpSolidFill brushes, GpPen (colour, width, caps, joins, dashes), GpGraphics over a bitmap or an HDC, clipping and clearing, the quality properties,
 * GpMatrix and the world transform, page units and page scaling, GpPath with lines/arcs/pies/ellipses/rectangles/polygons/Beziers/cardinal
 * curves and the path iterator, GpRegion (combine, transform, scans, HRGN and region data), fill/draw/widen path, fill region,
 * and the common drawing primitives: lines, rectangles, ellipses, polygons, filled rectangles/ellipses/polygons and images (with nearest/bilinear scaling).
 * The pixels are composited by this DLL's own software rasteriser; an HDC-backed Graphics reads the target rectangle through BitBlt into a temporary
 * 32-bit DIB, composites there and BitBlts the rectangle back. GDI+ coordinates follow Windows: PixelOffsetModeNone (the default) puts pixel centres
 * on integer coordinates, so fractional rectangles anti-alias with half-covered edge pixels.
 *
 * Text and fonts (GpFontFamily, GpFont, GpStringFormat, collections, DrawString, MeasureString, driver strings) use the kernel font service
 * (NtTcosFont) for face metrics, advances and rasterised glyph coverage.
 * Not here yet (exports left as stubs that return NotImplemented): image file codecs and streams, HBITMAP/HICON/HBITMAP conversions,
 * hatch/gradient/texture brushes and text/image attributes.
 * Formats other than 24bppRGB, 32bppRGB, 32bppARGB and 32bppPARGB are refused with NotImplemented. Built freestanding over kernel32.dll and
 * gdi32.dll with the OS's mingw compiler. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#undef DECLSPEC_IMPORT
#define DECLSPEC_IMPORT
#define EXPORT __declspec(dllexport)
#define WINGDIPAPI __stdcall

#include "../tcos_chkstk.h"
#include "../tcos_memory.h"

/* ---- GDI+ types and constants (the ABI values of gdiplus.h/gdiplusenums.h) ---- */
typedef int32_t INT32;
typedef uint32_t UINT32;
typedef uint8_t BYTE;
typedef float REAL;
typedef uint32_t ARGB;
typedef int32_t GpStatus;
typedef int32_t PixelFormat;

enum {
  GP_OK = 0,
  GP_GENERIC_ERROR = 1,
  GP_INVALID_PARAMETER = 2,
  GP_OUT_OF_MEMORY = 3,
  GP_OBJECT_BUSY = 4,
  GP_INSUFFICIENT_BUFFER = 5,
  GP_NOT_IMPLEMENTED = 6,
  GP_WIN32_ERROR = 7,
  GP_WRONG_STATE = 8,
  GP_ABORTED = 9,
  GP_FILE_NOT_FOUND = 10,
  GP_VALUE_OVERFLOW = 11,
  GP_ACCESS_DENIED = 12,
  GP_UNKNOWN_IMAGE_FORMAT = 13,
  GP_UNSUPPORTED_GDI_PLUS_VERSION = 17,
  GP_GDI_PLUS_NOT_INITIALIZED = 18
};

#define PF_24BPP_RGB   ((PixelFormat)(8  | (24 << 8) | 0x00020000))
#define PF_32BPP_RGB   ((PixelFormat)(9  | (32 << 8) | 0x00020000))
#define PF_32BPP_ARGB  ((PixelFormat)(10 | (32 << 8) | 0x00040000 | 0x00020000 | 0x00200000))
#define PF_32BPP_PARGB ((PixelFormat)(11 | (32 << 8) | 0x00040000 | 0x00080000 | 0x00020000))

enum {
  PF_GRAY16 = (4 | (16 << 8) | 0x00100000),
  PF_RGB555 = (5 | (16 << 8) | 0x00020000),
  PF_RGB565 = (6 | (16 << 8) | 0x00020000),
  PF_ARGB1555 = (7 | (16 << 8) | 0x00040000 | 0x00020000),
  PF_RGB48 = (12 | (48 << 8) | 0x00100000),
  PF_ARGB64 = (13 | (64 << 8) | 0x00040000 | 0x00200000 | 0x00100000),
  PF_PARGB64 = (14 | (64 << 8) | 0x00040000 | 0x00080000 | 0x00020000 | 0x00100000),
  PF_CMYK32 = (15 | (32 << 8) | 0x00020000),
  PF_INDEXED1 = (1 | (1 << 8) | 0x00010000 | 0x00020000),
  PF_INDEXED4 = (2 | (4 << 8) | 0x00010000 | 0x00020000),
  PF_INDEXED8 = (3 | (8 << 8) | 0x00010000 | 0x00020000)
};

typedef struct { REAL X, Y; } GpPointF;
typedef struct { INT32 X, Y; } GpPoint;
typedef struct { REAL X, Y, Width, Height; } GpRectF;
typedef struct { INT32 X, Y, Width, Height; } GpRect;

typedef struct BitmapData {
  UINT32 Width, Height;
  INT32 Stride;
  INT32 PixelFormat;
  void *Scan0;
  UINT_PTR Reserved;
} BitmapData;

typedef struct GdiplusStartupInput {
  UINT32 GdiplusVersion;
  void *DebugEventCallback;
  BOOL SuppressBackgroundThread;
  BOOL SuppressExternalCodecs;
} GdiplusStartupInput;
typedef struct GdiplusStartupOutput {
  void *NotificationHook;
  void *NotificationUnhook;
} GdiplusStartupOutput;
typedef UINT_PTR GraphicsState;

typedef enum { PixelOffsetModeDefault = 0, PixelOffsetModeHighSpeed = 1, PixelOffsetModeHighQuality = 2, PixelOffsetModeNone = 3, PixelOffsetModeHalf = 4 } PixelOffsetMode;
typedef enum { SmoothingModeDefault = 0, SmoothingModeHighSpeed = 1, SmoothingModeHighQuality = 2, SmoothingModeNone = 3, SmoothingModeAntiAlias = 4, SmoothingModeAntiAlias8x8 = 5 } SmoothingMode;
typedef enum { InterpolationModeDefault = 0, InterpolationModeLowQuality = 1, InterpolationModeHighQuality = 2, InterpolationModeBilinear = 3, InterpolationModeBicubic = 4, InterpolationModeNearestNeighbor = 5, InterpolationModeHighQualityBilinear = 6, InterpolationModeHighQualityBicubic = 7 } InterpolationMode;
typedef enum { CompositingModeSourceOver = 0, CompositingModeSourceCopy = 1 } CompositingMode;
typedef enum { CompositingQualityDefault = 0, CompositingQualityHighSpeed = 1, CompositingQualityHighQuality = 2 } CompositingQuality;
typedef enum { CombineModeReplace = 0, CombineModeIntersect = 1, CombineModeUnion = 2, CombineModeXor = 3, CombineModeExclude = 4, CombineModeComplement = 5 } CombineMode;
typedef enum { FillModeAlternate = 0, FillModeWinding = 1 } GpFillMode;
typedef enum { UnitWorld = 0, UnitDisplay = 1, UnitPixel = 2, UnitPoint = 3, UnitInch = 4, UnitDocument = 5, UnitMillimeter = 6 } GpUnit;
typedef enum { FlushIntentionFlush = 0, FlushIntentionSync = 1 } GpFlushIntention;
typedef enum { ImageTypeUnknown = 0, ImageTypeBitmap = 1, ImageTypeMetafile = 2 } GpImageType;
typedef enum { BrushTypeSolidColor = 0, BrushTypeHatchFill = 1, BrushTypeTextureFill = 2, BrushTypePathGradient = 3, BrushTypeLinearGradient = 4 } GpBrushType;
typedef enum { PenTypeSolidColor = 0 } GpPenType;
typedef enum { LineCapFlat = 0, LineCapSquare = 1, LineCapRound = 2, LineCapTriangle = 3 } GpLineCap;
typedef enum { LineJoinMiter = 0, LineJoinBevel = 1, LineJoinRound = 2, LineJoinMiterClipped = 3 } GpLineJoin;
typedef enum { DashCapFlat = 0, DashCapRound = 2, DashCapTriangle = 3 } GpDashCap;
typedef enum { DashStyleSolid = 0, DashStyleDash = 1, DashStyleDot = 2, DashStyleDashDot = 3, DashStyleDashDotDot = 4, DashStyleCustom = 5 } GpDashStyle;
typedef enum { ImageLockModeRead = 1, ImageLockModeWrite = 2, ImageLockModeUserInputBuf = 4 } ImageLockMode;

typedef struct GpImage { int kind; } GpImage;
typedef struct GpBitmap GpBitmap;
typedef struct GpBrush GpBrush;
typedef struct GpBrush GpSolidFill;
typedef struct GpPen GpPen;
typedef struct GpGraphics GpGraphics;

/* ---- startup and the heap ---- */
static int g_gdiplus_initialized;
static UINT_PTR g_startup_token;

static void *mem_alloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
static void mem_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static void *mem_grow(void *p, SIZE_T n) { return p ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n) : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }

EXPORT void *WINAPI GdipAlloc(SIZE_T size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1); }
EXPORT void WINAPI GdipFree(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
/* (the halftone palette GDI+ hands out is GDI's; the caller deletes it with DeleteObject or GdipDeletePalette) */
EXPORT HPALETTE WINAPI GdipCreateHalftonePalette(void) { return CreateHalftonePalette(NULL); }

static GpStatus check_initialized(void) { return g_gdiplus_initialized ? GP_OK : GP_GDI_PLUS_NOT_INITIALIZED; }

EXPORT GpStatus WINAPI GdiplusStartup(UINT_PTR *token, const GdiplusStartupInput *input, GdiplusStartupOutput *output) {
  if (!token || !input) return GP_INVALID_PARAMETER;
  *token = 0;
  if (input->GdiplusVersion != 1 && input->GdiplusVersion != 2) return GP_UNSUPPORTED_GDI_PLUS_VERSION;
  if (output) { output->NotificationHook = NULL; output->NotificationUnhook = NULL; }
  if (!g_startup_token) g_startup_token = (UINT_PTR)0x47444950;      /* ('GDIP') */
  g_gdiplus_initialized = 1;
  *token = g_startup_token;
  return GP_OK;
}
EXPORT void WINAPI GdiplusShutdown(UINT_PTR token) {
  if (token && token == g_startup_token) g_gdiplus_initialized = 0;
}
EXPORT GpStatus WINAPI GdiplusNotificationHook(UINT_PTR *token) {
  if (!token) return GP_INVALID_PARAMETER;
  if (!g_gdiplus_initialized) return GP_GDI_PLUS_NOT_INITIALIZED;
  *token = g_startup_token;
  return GP_OK;
}
EXPORT void WINAPI GdiplusNotificationUnhook(UINT_PTR token) { (void)token; }

/* ---- pixel formats and bitmaps ---- */
typedef struct GpBitmap {
  int kind;                    /* 1: bitmap, the GpImage header */
  UINT32 width, height;
  INT32 stride;
  INT32 format;
  BYTE *scan0;
  BOOL owns_scan0;
  REAL res_x, res_y;
  int refs;
  /* LockBits state: one lock at a time, as on Windows (a second lock is WrongState). */
  BOOL locked;
  BitmapData lock_bd;
  GpRect lock_rect;
  UINT32 lock_mode;
  INT32 lock_format;
  BYTE *lock_direct;           /* nonzero when the lock points straight into the bitmap */
  BYTE *lock_buf;              /* temporary conversion buffer, or NULL */
  INT32 lock_buf_stride;
  BOOL lock_buf_write;         /* copy back on unlock */
} GpBitmap;

/* A solid brush. Every other brush type is not implemented (creation returns NotImplemented). */
typedef struct GpBrush {
  GpBrushType type;
  ARGB color;
} GpBrush;

static int format_bpp(INT32 f) { return f == PF_24BPP_RGB ? 24 : 32; }
static BOOL format_supported(INT32 f) { return f == PF_24BPP_RGB || f == PF_32BPP_RGB || f == PF_32BPP_ARGB || f == PF_32BPP_PARGB; }
static BOOL format_known(INT32 f) {
  switch (f) {
    case PF_24BPP_RGB: case PF_32BPP_RGB: case PF_32BPP_ARGB: case PF_32BPP_PARGB:
    case PF_GRAY16: case PF_RGB555: case PF_RGB565: case PF_ARGB1555: case PF_RGB48:
    case PF_ARGB64: case PF_PARGB64: case PF_CMYK32: case PF_INDEXED1: case PF_INDEXED4: case PF_INDEXED8: return TRUE;
    default: return FALSE;
  }
}
static UINT32 row_bytes(UINT32 width, INT32 format) {
  const UINT32 bpp = (UINT32)format_bpp(format);
  return (UINT32)(((UINT64)width * bpp + 31) / 32) * 4;
}
static BYTE *bitmap_row(GpBitmap *b, UINT32 y) { return b->scan0 + (size_t)(INT32)y * (size_t)b->stride; }

/* straight (non-premultiplied) ARGB at a pixel, as 0xAARRGGBB */
static ARGB bitmap_get_argb(GpBitmap *b, UINT32 x, UINT32 y) {
  BYTE *p = bitmap_row(b, y) + (size_t)x * (format_bpp(b->format) / 8);
  if (b->format == PF_24BPP_RGB) return 0xFF000000u | ((UINT32)p[2] << 16) | ((UINT32)p[1] << 8) | p[0];
  UINT32 v = (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
  if (b->format == PF_32BPP_RGB) return 0xFF000000u | (v & 0x00FFFFFFu);
  if (b->format == PF_32BPP_PARGB) {
    const UINT32 a = v >> 24;
    if (!a) return 0;
    UINT32 r = (v >> 16) & 255, g = (v >> 8) & 255, bl = v & 255;
    r = r * 255 / a; if (r > 255) r = 255;
    g = g * 255 / a; if (g > 255) g = 255;
    bl = bl * 255 / a; if (bl > 255) bl = 255;
    return (a << 24) | (r << 16) | (g << 8) | bl;
  }
  return v;
}
static void bitmap_set_argb(GpBitmap *b, UINT32 x, UINT32 y, ARGB c) {
  BYTE *p = bitmap_row(b, y) + (size_t)x * (format_bpp(b->format) / 8);
  UINT32 r = (c >> 16) & 255, g = (c >> 8) & 255, bl = c & 255, a = c >> 24;
  if (b->format == PF_24BPP_RGB) { p[0] = (BYTE)bl; p[1] = (BYTE)g; p[2] = (BYTE)r; return; }
  if (b->format == PF_32BPP_RGB) { p[0] = (BYTE)bl; p[1] = (BYTE)g; p[2] = (BYTE)r; p[3] = 0; return; }
  if (b->format == PF_32BPP_PARGB) { r = (r * a + 127) / 255; g = (g * a + 127) / 255; bl = (bl * a + 127) / 255; }
  p[0] = (BYTE)bl; p[1] = (BYTE)g; p[2] = (BYTE)r; p[3] = (BYTE)a;
}
/* converts one pixel from format `from` (straight ARGB input here) - used by lockbits conversions */
static ARGB argb_to_format_value(ARGB c, INT32 format) {
  switch (format) {
    case PF_32BPP_ARGB: return c;
    case PF_32BPP_PARGB: {
      UINT32 a = c >> 24, r = (c >> 16) & 255, g = (c >> 8) & 255, bl = c & 255;
      r = (r * a + 127) / 255; g = (g * a + 127) / 255; bl = (bl * a + 127) / 255;
      return (a << 24) | (r << 16) | (g << 8) | bl;
    }
    case PF_32BPP_RGB: return 0xFF000000u | (c & 0x00FFFFFFu);
    default: return c | 0xFF000000u;
  }
}
static ARGB format_value_to_argb(ARGB v, INT32 format) {
  switch (format) {
    case PF_32BPP_ARGB: return v;
    case PF_32BPP_PARGB: {
      UINT32 a = v >> 24;
      if (!a) return 0;
      UINT32 r = (v >> 16) & 255, g = (v >> 8) & 255, bl = v & 255;
      r = r * 255 / a; if (r > 255) r = 255;
      g = g * 255 / a; if (g > 255) g = 255;
      bl = bl * 255 / a; if (bl > 255) bl = 255;
      return (a << 24) | (r << 16) | (g << 8) | bl;
    }
    case PF_32BPP_RGB: return 0xFF000000u | (v & 0x00FFFFFFu);
    default: return v | 0xFF000000u;
  }
}

static GpBitmap *bitmap_new(UINT32 width, UINT32 height, INT32 stride, INT32 format, BYTE *scan0, BOOL owns) {
  GpBitmap *b = mem_alloc(sizeof(*b));
  if (!b) return NULL;
  b->kind = 1;
  b->width = width; b->height = height; b->stride = stride; b->format = format;
  b->scan0 = scan0; b->owns_scan0 = owns;
  b->res_x = b->res_y = 96.0f;
  b->refs = 1;
  return b;
}
static void bitmap_free(GpBitmap *b) {
  if (!b) return;
  if (b->lock_buf) mem_free(b->lock_buf);
  if (b->owns_scan0) mem_free(b->scan0);
  mem_free(b);
}
static void bitmap_release(GpBitmap *b) {
  if (!b) return;
  if (--b->refs <= 0) bitmap_free(b);
}

EXPORT GpStatus WINAPI GdipCreateBitmapFromScan0(INT32 width, INT32 height, INT32 stride, PixelFormat format, BYTE *scan0, GpBitmap **bitmap) {
  if (!bitmap) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (width <= 0 || height <= 0) { *bitmap = NULL; return GP_INVALID_PARAMETER; }
  if (!format_known(format)) { *bitmap = NULL; return GP_INVALID_PARAMETER; }
  if (!format_supported(format)) { *bitmap = NULL; return GP_NOT_IMPLEMENTED; }
  if ((UINT64)width > 0x3FFFFFFFu || (UINT64)height > 0x3FFFFFFFu) { *bitmap = NULL; return GP_OUT_OF_MEMORY; }
  INT32 use_stride = stride;
  BYTE *pixels = NULL;
  BOOL owns = FALSE;
  if (scan0) {
    if (stride == 0) return GP_INVALID_PARAMETER;       /* Windows leaves the caller's out pointer alone here */
    if (stride % 4 != 0) { *bitmap = NULL; return GP_INVALID_PARAMETER; }
    pixels = scan0;
  } else {
    use_stride = (INT32)row_bytes((UINT32)width, format);
    const size_t total = (size_t)use_stride * (size_t)height;
    if (total / (size_t)height != (size_t)use_stride) { *bitmap = NULL; return GP_OUT_OF_MEMORY; }
    pixels = mem_alloc(total);
    if (!pixels) { *bitmap = NULL; return GP_OUT_OF_MEMORY; }
    owns = TRUE;
  }
  GpBitmap *b = bitmap_new((UINT32)width, (UINT32)height, use_stride, format, pixels, owns);
  if (!b) { if (owns) mem_free(pixels); *bitmap = NULL; return GP_OUT_OF_MEMORY; }
  *bitmap = b;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipDisposeImage(GpImage *image) {
  if (!image) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  bitmap_release(b);
  return GP_OK;
}

static GpStatus clone_bitmap_rect(GpBitmap *src, INT32 x, INT32 y, INT32 w, INT32 h, INT32 format, GpBitmap **out) {
  if (!src || !out || src->kind != 1) return GP_INVALID_PARAMETER;
  if (w <= 0 || h <= 0 || x < 0 || y < 0 || (UINT64)x + (UINT64)w > src->width || (UINT64)y + (UINT64)h > src->height) return GP_INVALID_PARAMETER;
  if (format == 0) format = src->format;      /* PixelFormatDontCare */
  if (!format_known(format)) return GP_INVALID_PARAMETER;
  if (!format_supported(format)) return GP_NOT_IMPLEMENTED;
  GpBitmap *dst = NULL;
  GpStatus st = GdipCreateBitmapFromScan0(w, h, 0, format, NULL, &dst);
  if (st != GP_OK) return st;
  for (INT32 j = 0; j < h; ++j)
    for (INT32 i = 0; i < w; ++i)
      bitmap_set_argb(dst, (UINT32)i, (UINT32)j, bitmap_get_argb(src, (UINT32)(x + i), (UINT32)(y + j)));
  dst->res_x = src->res_x; dst->res_y = src->res_y;
  *out = dst;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneBitmapAreaI(INT32 x, INT32 y, INT32 w, INT32 h, PixelFormat format, GpBitmap *src, GpBitmap **dst) {
  if (!dst) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  return clone_bitmap_rect(src, x, y, w, h, format, dst);
}
EXPORT GpStatus WINAPI GdipCloneBitmapArea(REAL x, REAL y, REAL w, REAL h, PixelFormat format, GpBitmap *src, GpBitmap **dst) {
  if (!dst) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  return clone_bitmap_rect(src, (INT32)x, (INT32)y, (INT32)w, (INT32)h, format, dst);
}
EXPORT GpStatus WINAPI GdipCloneImage(GpImage *image, GpImage **clone) {
  if (!clone) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!image) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  GpBitmap *c = NULL;
  st = clone_bitmap_rect(b, 0, 0, (INT32)b->width, (INT32)b->height, b->format, &c);
  if (st != GP_OK) return st;
  *clone = (GpImage *)c;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipGetImageWidth(GpImage *image, UINT32 *width) {
  if (!image || !width) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *width = b->width; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageHeight(GpImage *image, UINT32 *height) {
  if (!image || !height) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *height = b->height; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImagePixelFormat(GpImage *image, PixelFormat *format) {
  if (!image || !format) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *format = b->format; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageType(GpImage *image, GpImageType *type) {
  if (!image || !type) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *type = ImageTypeBitmap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageRawFormat(GpImage *image, GUID *format) {
  if (!image || !format) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  /* ImageFormatMemoryBmp {b96b3caa-0728-11d3-9d7b-0000f81ef32e} */
  static const GUID mem = { 0xb96b3caa, 0x0728, 0x11d3, { 0x9d, 0x7b, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
  *format = mem;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageFlags(GpImage *image, UINT32 *flags) {
  if (!image || !flags) return GP_INVALID_PARAMETER;
  *flags = 0; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageHorizontalResolution(GpImage *image, REAL *res) {
  if (!image || !res) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *res = b->res_x; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageVerticalResolution(GpImage *image, REAL *res) {
  if (!image || !res) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *res = b->res_y; return GP_OK;
}
EXPORT GpStatus WINAPI GdipBitmapSetResolution(GpBitmap *bitmap, REAL xres, REAL yres) {
  if (!bitmap || bitmap->kind != 1) return GP_INVALID_PARAMETER;
  if (!(xres > 0.0f) || !(yres > 0.0f)) return GP_INVALID_PARAMETER;
  bitmap->res_x = xres; bitmap->res_y = yres;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageBounds(GpImage *image, GpRectF *rect, GpUnit *unit) {
  if (!image || !rect || !unit) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  rect->X = 0.0f; rect->Y = 0.0f; rect->Width = (REAL)b->width; rect->Height = (REAL)b->height;
  *unit = UnitPixel;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetImageDimension(GpImage *image, REAL *width, REAL *height) {
  if (!image || !width || !height) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  *width = (REAL)b->width; *height = (REAL)b->height;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipBitmapGetPixel(GpBitmap *bitmap, INT32 x, INT32 y, ARGB *color) {
  if (!bitmap || bitmap->kind != 1 || !color) return GP_INVALID_PARAMETER;
  if (x < 0 || y < 0 || (UINT32)x >= bitmap->width || (UINT32)y >= bitmap->height) return GP_INVALID_PARAMETER;
  *color = bitmap_get_argb(bitmap, (UINT32)x, (UINT32)y);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipBitmapSetPixel(GpBitmap *bitmap, INT32 x, INT32 y, ARGB color) {
  if (!bitmap || bitmap->kind != 1) return GP_INVALID_PARAMETER;
  if (x < 0 || y < 0 || (UINT32)x >= bitmap->width || (UINT32)y >= bitmap->height) return GP_INVALID_PARAMETER;
  bitmap_set_argb(bitmap, (UINT32)x, (UINT32)y, color);
  return GP_OK;
}

/* LockBits / UnlockBits. The lock returns either the bitmap's own pixels (same format, not UserInputBuf) or a temporary converted buffer;
 * UserInputBuf uses the caller's Scan0/Stride (or the buffer Windows allocates when Scan0 is NULL, which we do not see as ours, so we
 * treat NULL Scan0 as InvalidParameter). Read copies into the buffer on lock; Write/ReadWrite copies back on unlock. */
EXPORT GpStatus WINAPI GdipBitmapLockBits(GpBitmap *bitmap, const GpRect *rect, UINT32 flags, PixelFormat format, BitmapData *data) {
  if (!bitmap || bitmap->kind != 1 || !data) return GP_INVALID_PARAMETER;
  if (bitmap->locked) return GP_WRONG_STATE;
  if (flags & ~(UINT32)(ImageLockModeRead | ImageLockModeWrite | ImageLockModeUserInputBuf)) return GP_INVALID_PARAMETER;
  if (!format_known(format)) return GP_INVALID_PARAMETER;
  if (!format_supported(format)) return GP_NOT_IMPLEMENTED;
  GpRect r;
  if (rect) r = *rect;
  else { r.X = 0; r.Y = 0; r.Width = (INT32)bitmap->width; r.Height = (INT32)bitmap->height; }
  if (r.X < 0 || r.Y < 0 || r.Width <= 0 || r.Height <= 0 ||
      (UINT64)r.X + (UINT64)r.Width > bitmap->width || (UINT64)r.Y + (UINT64)r.Height > bitmap->height) return GP_INVALID_PARAMETER;

  const BOOL userbuf = (flags & ImageLockModeUserInputBuf) != 0;
  const BOOL want_read = (flags & ImageLockModeRead) != 0;
  const BOOL want_write = (flags & ImageLockModeWrite) != 0;
  void *in_scan0 = data->Scan0;
  INT32 in_stride = data->Stride;
  memset(data, 0, sizeof(*data));
  data->Width = (UINT32)r.Width;
  data->Height = (UINT32)r.Height;
  data->PixelFormat = format;
  data->Reserved = 0;

  bitmap->locked = TRUE;
  bitmap->lock_bd = *data;
  bitmap->lock_rect = r;
  bitmap->lock_mode = flags;
  bitmap->lock_format = format;
  bitmap->lock_buf = NULL;
  bitmap->lock_direct = NULL;
  bitmap->lock_buf_stride = 0;
  bitmap->lock_buf_write = FALSE;

  if (!userbuf && format == bitmap->format) {
    /* Direct pointer into the caller's (or our) scan0. */
    BYTE *p = bitmap->scan0 + (size_t)(INT32)r.Y * (size_t)bitmap->stride + (size_t)(INT32)r.X * (format_bpp(bitmap->format) / 8);
    data->Stride = bitmap->stride;
    data->Scan0 = p;
    bitmap->lock_direct = p;
    bitmap->lock_bd = *data;
    return GP_OK;
  }

  INT32 stride;
  BYTE *buf;
  if (userbuf) {
    if (!in_scan0) {
      bitmap->locked = FALSE;
      return GP_INVALID_PARAMETER;
    }
    stride = in_stride;
    if (stride == 0 || stride % 4 != 0) { bitmap->locked = FALSE; return GP_INVALID_PARAMETER; }
    buf = (BYTE *)in_scan0;
    bitmap->lock_buf = NULL;
    data->Scan0 = buf;
    data->Stride = stride;
  } else {
    stride = (INT32)row_bytes((UINT32)r.Width, format);
    buf = mem_alloc((size_t)stride * (size_t)r.Height);
    if (!buf) { bitmap->locked = FALSE; return GP_OUT_OF_MEMORY; }
    bitmap->lock_buf = buf;
    bitmap->lock_buf_stride = stride;
    bitmap->lock_buf_write = want_write;
  }
  if (userbuf) bitmap->lock_buf_write = want_write;
  if (want_read) {
    for (INT32 j = 0; j < r.Height; ++j) {
      BYTE *dstrow = buf + (size_t)j * (size_t)stride;
      for (INT32 i = 0; i < r.Width; ++i) {
        ARGB c = bitmap_get_argb(bitmap, (UINT32)(r.X + i), (UINT32)(r.Y + j));
        if (format == PF_24BPP_RGB) {
          dstrow[i * 3 + 0] = (BYTE)(c & 255);
          dstrow[i * 3 + 1] = (BYTE)((c >> 8) & 255);
          dstrow[i * 3 + 2] = (BYTE)((c >> 16) & 255);
        } else {
          ARGB v = argb_to_format_value(c, format);
          dstrow[i * 4 + 0] = (BYTE)(v & 255);
          dstrow[i * 4 + 1] = (BYTE)((v >> 8) & 255);
          dstrow[i * 4 + 2] = (BYTE)((v >> 16) & 255);
          dstrow[i * 4 + 3] = (BYTE)(v >> 24);
        }
      }
    }
  }
  data->Stride = stride;
  data->Scan0 = buf;
  bitmap->lock_bd = *data;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipBitmapUnlockBits(GpBitmap *bitmap, BitmapData *data) {
  if (!bitmap || bitmap->kind != 1 || !data) return GP_INVALID_PARAMETER;
  if (!bitmap->locked) return GP_INVALID_PARAMETER;
  if (data->Scan0 != bitmap->lock_bd.Scan0 || data->Width != bitmap->lock_bd.Width || data->Height != bitmap->lock_bd.Height) return GP_INVALID_PARAMETER;
  const GpRect r = bitmap->lock_rect;
  const INT32 format = bitmap->lock_format;
  const INT32 stride = data->Stride;
  BYTE *buf = (BYTE *)data->Scan0;
  if (bitmap->lock_buf_write && buf) {
    for (INT32 j = 0; j < r.Height; ++j) {
      const BYTE *srcrow = buf + (size_t)j * (size_t)stride;
      for (INT32 i = 0; i < r.Width; ++i) {
        ARGB c;
        if (format == PF_24BPP_RGB) c = 0xFF000000u | ((UINT32)srcrow[i * 3 + 2] << 16) | ((UINT32)srcrow[i * 3 + 1] << 8) | srcrow[i * 3];
        else {
          ARGB v = (UINT32)srcrow[i * 4] | ((UINT32)srcrow[i * 4 + 1] << 8) | ((UINT32)srcrow[i * 4 + 2] << 16) | ((UINT32)srcrow[i * 4 + 3] << 24);
          c = format_value_to_argb(v, format);
        }
        bitmap_set_argb(bitmap, (UINT32)(r.X + i), (UINT32)(r.Y + j), c);
      }
    }
  }
  if (bitmap->lock_buf) { mem_free(bitmap->lock_buf); bitmap->lock_buf = NULL; }
  bitmap->locked = FALSE;
  bitmap->lock_direct = NULL;
  return GP_OK;
}

/* ---- solid brushes ---- */
EXPORT GpStatus WINAPI GdipCreateSolidFill(ARGB color, GpSolidFill **brush) {
  if (!brush) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  GpBrush *b = mem_alloc(sizeof(*b));
  if (!b) { *brush = NULL; return GP_OUT_OF_MEMORY; }
  b->type = BrushTypeSolidColor;
  b->color = color;
  *brush = b;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeleteBrush(GpBrush *brush) {
  if (!brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  mem_free(brush);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneBrush(GpBrush *brush, GpBrush **clone) {
  if (!clone) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  GpBrush *b = mem_alloc(sizeof(*b));
  if (!b) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  *b = *brush;
  *clone = b;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetBrushType(GpBrush *brush, GpBrushType *type) {
  if (!brush || !type) return GP_INVALID_PARAMETER;
  *type = brush->type;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetSolidFillColor(GpSolidFill *brush, ARGB *color) {
  if (!brush || !color) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_INVALID_PARAMETER;
  *color = brush->color;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetSolidFillColor(GpSolidFill *brush, ARGB color) {
  if (!brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_INVALID_PARAMETER;
  brush->color = color;
  return GP_OK;
}

/* ---- pens ---- */
typedef struct GpPen {
  GpBrush *brush;              /* owned; always a solid fill in this implementation */
  REAL width;
  GpUnit unit;
  GpLineCap start_cap, end_cap;
  GpDashCap dash_cap;
  GpLineJoin line_join;
  REAL miter_limit;
  GpDashStyle dash_style;
  REAL dash_offset;
  REAL *dash_array;
  INT32 dash_count;
  INT32 alignment;
} GpPen;

static BOOL valid_unit(GpUnit u) { return (INT32)u >= UnitWorld && (INT32)u <= UnitMillimeter; }
static GpPen *pen_alloc(ARGB color, REAL width, GpUnit unit) {
  GpPen *p = mem_alloc(sizeof(*p));
  if (!p) return NULL;
  p->brush = mem_alloc(sizeof(*p->brush));
  if (!p->brush) { mem_free(p); return NULL; }
  p->brush->type = BrushTypeSolidColor;
  p->brush->color = color;
  p->width = width;
  p->unit = unit;
  p->start_cap = p->end_cap = LineCapFlat;
  p->dash_cap = DashCapFlat;
  p->line_join = LineJoinMiter;
  p->miter_limit = 10.0f;
  p->dash_style = DashStyleSolid;
  p->dash_offset = 0.0f;
  p->dash_array = NULL;
  p->dash_count = 0;
  p->alignment = 0;
  return p;
}
static void pen_free(GpPen *p) {
  if (!p) return;
  if (p->brush) mem_free(p->brush);
  if (p->dash_array) mem_free(p->dash_array);
  mem_free(p);
}

EXPORT GpStatus WINAPI GdipCreatePen1(ARGB color, REAL width, GpUnit unit, GpPen **pen) {
  if (!pen) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!valid_unit(unit) || width < 0.0f) { *pen = NULL; return GP_INVALID_PARAMETER; }
  GpPen *p = pen_alloc(color, width, unit);
  if (!p) { *pen = NULL; return GP_OUT_OF_MEMORY; }
  *pen = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreatePen2(GpBrush *brush, REAL width, GpUnit unit, GpPen **pen) {
  if (!pen) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!brush || !valid_unit(unit) || width < 0.0f) { if (pen) *pen = NULL; return GP_INVALID_PARAMETER; }
  if (brush->type != BrushTypeSolidColor) { *pen = NULL; return GP_NOT_IMPLEMENTED; }
  GpPen *p = pen_alloc(brush->color, width, unit);
  if (!p) { *pen = NULL; return GP_OUT_OF_MEMORY; }
  *pen = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipClonePen(GpPen *pen, GpPen **clone) {
  if (!clone) return GP_INVALID_PARAMETER;
  if (!pen) return GP_INVALID_PARAMETER;
  GpPen *p = pen_alloc(pen->brush->color, pen->width, pen->unit);
  if (!p) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  p->start_cap = pen->start_cap; p->end_cap = pen->end_cap; p->dash_cap = pen->dash_cap;
  p->line_join = pen->line_join; p->miter_limit = pen->miter_limit;
  p->dash_style = pen->dash_style; p->dash_offset = pen->dash_offset; p->alignment = pen->alignment;
  if (pen->dash_count > 0 && pen->dash_array) {
    p->dash_array = mem_alloc((size_t)pen->dash_count * sizeof(REAL));
    if (!p->dash_array) { pen_free(p); *clone = NULL; return GP_OUT_OF_MEMORY; }
    memcpy(p->dash_array, pen->dash_array, (size_t)pen->dash_count * sizeof(REAL));
    p->dash_count = pen->dash_count;
  }
  *clone = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeletePen(GpPen *pen) {
  if (!pen) return GP_INVALID_PARAMETER;
  pen_free(pen);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenColor(GpPen *pen, ARGB *color) {
  if (!pen || !color) return GP_INVALID_PARAMETER;
  *color = pen->brush->color; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenColor(GpPen *pen, ARGB color) {
  if (!pen) return GP_INVALID_PARAMETER;
  pen->brush->color = color; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenWidth(GpPen *pen, REAL *width) {
  if (!pen || !width) return GP_INVALID_PARAMETER;
  *width = pen->width; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenWidth(GpPen *pen, REAL width) {
  if (!pen || !(width >= 0.0f)) return GP_INVALID_PARAMETER;
  pen->width = width; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenUnit(GpPen *pen, GpUnit *unit) {
  if (!pen || !unit) return GP_INVALID_PARAMETER;
  *unit = pen->unit; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenUnit(GpPen *pen, GpUnit unit) {
  if (!pen || !valid_unit(unit)) return GP_INVALID_PARAMETER;
  pen->unit = unit; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenFillType(GpPen *pen, GpPenType *type) {
  if (!pen || !type) return GP_INVALID_PARAMETER;
  *type = PenTypeSolidColor; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenBrushFill(GpPen *pen, GpBrush **brush) {
  if (!pen || !brush) return GP_INVALID_PARAMETER;
  GpBrush *b = mem_alloc(sizeof(*b));
  if (!b) { *brush = NULL; return GP_OUT_OF_MEMORY; }
  *b = *pen->brush;
  *brush = b;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenBrushFill(GpPen *pen, GpBrush *brush) {
  if (!pen || !brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  pen->brush->color = brush->color;
  pen->brush->type = brush->type;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenLineCap197819(GpPen *pen, GpLineCap start, GpLineCap end, GpDashCap dash) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)start < LineCapFlat || (INT32)start > LineCapTriangle) return GP_INVALID_PARAMETER;
  if ((INT32)end < LineCapFlat || (INT32)end > LineCapTriangle) return GP_INVALID_PARAMETER;
  if ((INT32)dash != DashCapFlat && (INT32)dash != DashCapRound && (INT32)dash != DashCapTriangle) return GP_INVALID_PARAMETER;
  pen->start_cap = start; pen->end_cap = end; pen->dash_cap = dash;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenStartCap(GpPen *pen, GpLineCap cap) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)cap < LineCapFlat || (INT32)cap > LineCapTriangle) return GP_INVALID_PARAMETER;
  pen->start_cap = cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenEndCap(GpPen *pen, GpLineCap cap) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)cap < LineCapFlat || (INT32)cap > LineCapTriangle) return GP_INVALID_PARAMETER;
  pen->end_cap = cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenDashCap197819(GpPen *pen, GpDashCap cap) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)cap != DashCapFlat && (INT32)cap != DashCapRound && (INT32)cap != DashCapTriangle) return GP_INVALID_PARAMETER;
  pen->dash_cap = cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenStartCap(GpPen *pen, GpLineCap *cap) {
  if (!pen || !cap) return GP_INVALID_PARAMETER;
  *cap = pen->start_cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenEndCap(GpPen *pen, GpLineCap *cap) {
  if (!pen || !cap) return GP_INVALID_PARAMETER;
  *cap = pen->end_cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenDashCap197819(GpPen *pen, GpDashCap *cap) {
  if (!pen || !cap) return GP_INVALID_PARAMETER;
  *cap = pen->dash_cap; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenLineJoin(GpPen *pen, GpLineJoin join) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)join < LineJoinMiter || (INT32)join > LineJoinMiterClipped) return GP_INVALID_PARAMETER;
  pen->line_join = join; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenLineJoin(GpPen *pen, GpLineJoin *join) {
  if (!pen || !join) return GP_INVALID_PARAMETER;
  *join = pen->line_join; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenMiterLimit(GpPen *pen, REAL limit) {
  if (!pen || !(limit >= 1.0f)) return GP_INVALID_PARAMETER;
  pen->miter_limit = limit; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenMiterLimit(GpPen *pen, REAL *limit) {
  if (!pen || !limit) return GP_INVALID_PARAMETER;
  *limit = pen->miter_limit; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenMode(GpPen *pen, INT32 mode) {
  if (!pen) return GP_INVALID_PARAMETER;
  if (mode != 0) return GP_INVALID_PARAMETER;
  pen->alignment = mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenMode(GpPen *pen, INT32 *mode) {
  if (!pen || !mode) return GP_INVALID_PARAMETER;
  *mode = pen->alignment; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenDashStyle(GpPen *pen, GpDashStyle *style) {
  if (!pen || !style) return GP_INVALID_PARAMETER;
  *style = pen->dash_style; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenDashStyle(GpPen *pen, GpDashStyle style) {
  if (!pen) return GP_INVALID_PARAMETER;
  if ((INT32)style < DashStyleSolid || (INT32)style > DashStyleCustom) return GP_INVALID_PARAMETER;
  pen->dash_style = style; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenDashOffset(GpPen *pen, REAL *offset) {
  if (!pen || !offset) return GP_INVALID_PARAMETER;
  *offset = pen->dash_offset; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenDashOffset(GpPen *pen, REAL offset) {
  if (!pen) return GP_INVALID_PARAMETER;
  pen->dash_offset = offset; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenDashCount(GpPen *pen, INT32 *count) {
  if (!pen || !count) return GP_INVALID_PARAMETER;
  *count = pen->dash_count; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPenDashArray(GpPen *pen, const REAL *dash, INT32 count) {
  if (!pen) return GP_INVALID_PARAMETER;
  if (!dash || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) if (!(dash[i] > 0.0f)) return GP_INVALID_PARAMETER;
  REAL *copy = mem_alloc((size_t)count * sizeof(REAL));
  if (!copy) return GP_OUT_OF_MEMORY;
  memcpy(copy, dash, (size_t)count * sizeof(REAL));
  if (pen->dash_array) mem_free(pen->dash_array);
  pen->dash_array = copy;
  pen->dash_count = count;
  pen->dash_style = DashStyleCustom;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPenDashArray(GpPen *pen, REAL *dash, INT32 count) {
  if (!pen) return GP_INVALID_PARAMETER;
  if (count <= 0) return GP_OK;
  if (!dash) return GP_INVALID_PARAMETER;
  if (pen->dash_style != DashStyleCustom) return GP_INVALID_PARAMETER;
  if (count > pen->dash_count) return GP_INVALID_PARAMETER;
  memcpy(dash, pen->dash_array, (size_t)count * sizeof(REAL));
  return GP_OK;
}

/* Geometry: matrix.inc and path.inc define GpMatrix/GpPath; region.inc needs GpMatrix and GpPath;
 * graphics.inc defines GpGraphics and the transforms region.inc calls; raster.inc draws into it. */
#include "matrix.inc"
#include "path.inc"
static void graphics_world_to_device(GpGraphics *g, GpMatrix *out);
#include "region.inc"
#include "graphics.inc"
#include "raster.inc"
#include "text.inc"

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
  (void)module; (void)reason; (void)reserved;
  return TRUE;
}
