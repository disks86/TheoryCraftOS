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

/* Test of gdiplus.dll on TheoryCraftOS (src/Windows/gdiplus): startup, bitmaps and LockBits, solid brushes, pens, and GDI+ drawing
 * on bitmap-backed and HDC-backed Graphics (fills, strokes, clipping, clearing, alpha compositing, images). Prints "Test failed" lines
 * so that scripts/winetest.sh counts them: build as build/winetests/gdiplus_own.exe
 * (x86_64-w64-mingw32-gcc -O1 -Wall -o build/winetests/gdiplus_own.exe tests/windows/gdiplustest.c -lgdiplus) and run
 * `scripts/winetest.sh gdiplus own`. */
#include <windows.h>
#include <gdiplus.h>
#include <stdio.h>
#include <string.h>

static int g_checks, g_failed;
#define check(cond, msg) do { ++g_checks; if (!(cond)) { ++g_failed; printf("gdiplustest.c:%d: Test failed: %s\n", __LINE__, msg); } } while (0)
#define check_status(st, expected, msg) do { ++g_checks; const GpStatus s_ = (st); if (s_ != (expected)) { ++g_failed; \
  printf("gdiplustest.c:%d: Test failed: %s (status %d, expected %d)\n", __LINE__, msg, (int)s_, (int)(expected)); } } while (0)
#define check_argb(bmp, x, y, expected, msg) do { ++g_checks; ARGB c_ = 0; GdipBitmapGetPixel((bmp), (x), (y), &c_); \
  if (c_ != (ARGB)(expected)) { ++g_failed; printf("gdiplustest.c:%d: Test failed: %s at (%d,%d): got %08lx, expected %08lx\n", \
  __LINE__, msg, (int)(x), (int)(y), (unsigned long)c_, (unsigned long)(ARGB)(expected)); } } while (0)

static void test_startup(void) {
  ULONG_PTR token = 0;
  GdiplusStartupInput in;
  GpPen *pen = NULL;
  GpSolidFill *brush = NULL;
  memset(&in, 0, sizeof(in));
  in.GdiplusVersion = 2;
  GdipDisposeImage(NULL);      /* initializes nothing: the DLL starts uninitialized */
  check_status(GdipCreatePen1(0xFFFFFFFF, 1.0f, UnitPixel, &pen), GdiplusNotInitialized, "pen creation before startup");
  check(pen == NULL, "no pen before startup");
  in.GdiplusVersion = 4;
  check_status(GdiplusStartup(&token, &in, NULL), UnsupportedGdiplusVersion, "version 4 is refused");
  check(token == 0, "no token for an unsupported version");
  in.GdiplusVersion = 2;
  check_status(GdiplusStartup(&token, &in, NULL), Ok, "GdiplusStartup version 2");
  check(token != 0, "startup returns a token");
  check_status(GdipCreatePen1(0xFFFFFFFF, 1.0f, UnitPixel, &pen), Ok, "pen creation after startup");
  check(pen != NULL, "a pen is returned");
  if (pen) GdipDeletePen(pen);
  GdiplusShutdown(token);
  pen = NULL;
  check_status(GdipCreateSolidFill(0xFF000000, &brush), GdiplusNotInitialized, "brush creation after shutdown");
  check(brush == NULL, "no brush after shutdown");
  /* start again for the rest of the tests */
  in.GdiplusVersion = 2;
  check_status(GdiplusStartup(&token, &in, NULL), Ok, "GdiplusStartup again");
  void *mem = GdipAlloc(128);
  check(mem != NULL, "GdipAlloc returns memory");
  if (mem) { memset(mem, 0xA5, 128); check(((unsigned char *)mem)[127] == 0xA5, "allocated memory is writable"); GdipFree(mem); }
  GdipFree(NULL);
}

static void test_bitmaps(void) {
  GpBitmap *bm = (GpBitmap *)0x1;
  GpStatus st;
  UINT w = 0, h = 0;
  PixelFormat fmt = 0;
  ImageType type = 0;
  REAL res = 0.0f;
  ARGB color = 0;

  st = GdipCreateBitmapFromScan0(0, 10, 0, PixelFormat32bppARGB, NULL, &bm);
  check_status(st, InvalidParameter, "zero width bitmap");
  check(bm == NULL, "zero width clears the out pointer");
  bm = (GpBitmap *)0x1;
  st = GdipCreateBitmapFromScan0(10, -3, 0, PixelFormat32bppARGB, NULL, &bm);
  check_status(st, InvalidParameter, "negative height bitmap");
  check(bm == NULL, "negative height clears the out pointer");
  bm = (GpBitmap *)0x1;
  BYTE scratch[1024];
  st = GdipCreateBitmapFromScan0(4, 4, 10, PixelFormat32bppARGB, scratch, &bm);
  check_status(st, InvalidParameter, "non-multiple-of-four stride with scan0");
  check(bm == NULL, "bad stride clears the out pointer");
  bm = (GpBitmap *)0x55;
  st = GdipCreateBitmapFromScan0(4, 4, 0, PixelFormat32bppARGB, scratch, &bm);
  check_status(st, InvalidParameter, "zero stride with scan0");
  check(bm == (GpBitmap *)0x55, "zero stride leaves the out pointer alone");
  st = GdipCreateBitmapFromScan0(4, 4, 0, PixelFormat16bppRGB565, NULL, &bm);
  check_status(st, NotImplemented, "unsupported pixel format is refused, not faked");
  check(bm == NULL, "unsupported format clears the out pointer");

  /* 32bppARGB allocated bitmap */
  st = GdipCreateBitmapFromScan0(16, 16, 0, PixelFormat32bppARGB, NULL, &bm);
  check_status(st, Ok, "create 16x16 ARGB bitmap");
  check(bm != NULL, "bitmap object");
  GdipGetImageWidth((GpImage *)bm, &w);
  GdipGetImageHeight((GpImage *)bm, &h);
  GdipGetImagePixelFormat((GpImage *)bm, &fmt);
  GdipGetImageType((GpImage *)bm, &type);
  GdipGetImageHorizontalResolution((GpImage *)bm, &res);
  check(w == 16 && h == 16, "bitmap dimensions");
  check(fmt == PixelFormat32bppARGB, "bitmap pixel format");
  check(type == ImageTypeBitmap, "bitmap image type");
  check(res > 0.0f, "default bitmap resolution");
  GdipBitmapSetResolution(bm, 300.0f, 150.0f);
  GdipGetImageHorizontalResolution((GpImage *)bm, &res);
  check(res > 299.0f && res < 301.0f, "bitmap resolution can be set");
  check_status(GdipBitmapSetResolution(bm, 0.0f, 96.0f), InvalidParameter, "zero resolution refused");

  GdipBitmapSetPixel(bm, 2, 3, 0xFFC30000);
  GdipBitmapGetPixel(bm, 2, 3, &color);
  check(color == 0xFFC30000, "SetPixel/GetPixel ARGB");
  GdipBitmapGetPixel(bm, 0, 0, &color);
  check(color == 0, "new bitmap pixels are transparent black");
  check_status(GdipBitmapGetPixel(bm, 16, 0, &color), InvalidParameter, "GetPixel out of bounds");
  check_status(GdipBitmapSetPixel(bm, -1, 0, 0), InvalidParameter, "SetPixel out of bounds");

  /* clone */
  GpBitmap *clone = NULL;
  check_status(GdipCloneBitmapAreaI(1, 1, 3, 3, PixelFormat32bppARGB, bm, &clone), Ok, "clone area");
  check(clone != NULL, "clone exists");
  check_argb(clone, 1, 2, 0xFFC30000, "clone copies the pixel");
  GpImage *cloned_image = NULL;
  check_status(GdipCloneImage((GpImage *)bm, &cloned_image), Ok, "GdipCloneImage");
  check(cloned_image != NULL, "cloned image exists");
  GdipDisposeImage(cloned_image);
  GdipDisposeImage((GpImage *)clone);

  /* LockBits direct pointer */
  GpRect rect = { 2, 3, 4, 2 };
  BitmapData bd;
  memset(&bd, 0, sizeof(bd));
  st = GdipBitmapLockBits(bm, &rect, ImageLockModeRead | ImageLockModeWrite, PixelFormat32bppARGB, &bd);
  check_status(st, Ok, "LockBits direct");
  check(bd.Width == 4 && bd.Height == 2 && bd.PixelFormat == PixelFormat32bppARGB, "lock data dimensions/format");
  check(bd.Scan0 != NULL && bd.Stride == 64, "direct lock points into the bitmap's rows");
  check(*(DWORD *)bd.Scan0 == 0xFFC30000, "direct lock sees the pixel");
  BitmapData bd2;
  check_status(GdipBitmapLockBits(bm, NULL, ImageLockModeRead, PixelFormat32bppARGB, &bd2), WrongState, "second lock is WrongState");
  check_status(GdipBitmapUnlockBits(bm, &bd), Ok, "UnlockBits");
  /* Read + format conversion */
  memset(&bd, 0, sizeof(bd));
  rect.X = 2; rect.Y = 3; rect.Width = 1; rect.Height = 1;
  st = GdipBitmapLockBits(bm, &rect, ImageLockModeRead, PixelFormat24bppRGB, &bd);
  check_status(st, Ok, "LockBits with format conversion");
  check(bd.Scan0 != NULL && bd.Stride == 4 && bd.PixelFormat == PixelFormat24bppRGB, "converted lock stride");
  {
    BYTE *p = (BYTE *)bd.Scan0;
    check(p[0] == 0x00 && p[1] == 0x00 && p[2] == 0xC3, "24bpp conversion puts red in byte 2");
  }
  check_status(GdipBitmapUnlockBits(bm, &bd), Ok, "unlock read-only lock");
  /* Write + conversion back */
  memset(&bd, 0, sizeof(bd));
  rect.X = 0; rect.Y = 0; rect.Width = 2; rect.Height = 1;
  st = GdipBitmapLockBits(bm, &rect, ImageLockModeWrite, PixelFormat24bppRGB, &bd);
  check_status(st, Ok, "LockBits write conversion");
  if (st == Ok) {
    BYTE *p = (BYTE *)bd.Scan0;
    p[0] = 0x11; p[1] = 0x22; p[2] = 0x33;
    p[3] = 0x44; p[4] = 0x55; p[5] = 0x66;
    check_status(GdipBitmapUnlockBits(bm, &bd), Ok, "unlock write lock");
  }
  check_argb(bm, 0, 0, 0xFF332211, "write-back pixel 0");
  check_argb(bm, 1, 0, 0xFF665544, "write-back pixel 1");
  /* UserInputBuf read/write */
  BYTE userbuf[8];
  memset(userbuf, 0, sizeof(userbuf));
  memset(&bd, 0, sizeof(bd));
  bd.Scan0 = userbuf; bd.Stride = 8;
  rect.X = 0; rect.Y = 0; rect.Width = 2; rect.Height = 1;
  st = GdipBitmapLockBits(bm, &rect, ImageLockModeRead | ImageLockModeUserInputBuf, PixelFormat32bppARGB, &bd);
  check_status(st, Ok, "UserInputBuf lock");
  check(bd.Scan0 == userbuf && bd.Stride == 8, "UserInputBuf keeps the caller's pointer and stride");
  check(((DWORD *)userbuf)[0] == 0xFF332211 && ((DWORD *)userbuf)[1] == 0xFF665544, "UserInputBuf read copies pixels out");
  check_status(GdipBitmapUnlockBits(bm, &bd), Ok, "unlock UserInputBuf");
  memset(&bd, 0, sizeof(bd));
  bd.Scan0 = userbuf; bd.Stride = 8;
  st = GdipBitmapLockBits(bm, &rect, ImageLockModeWrite | ImageLockModeUserInputBuf, PixelFormat32bppARGB, &bd);
  check_status(st, Ok, "UserInputBuf write lock");
  ((DWORD *)userbuf)[0] = 0xFF010203;
  check_status(GdipBitmapUnlockBits(bm, &bd), Ok, "unlock UserInputBuf write");
  check_argb(bm, 0, 0, 0xFF010203, "UserInputBuf write copies back");

  GdipDisposeImage((GpImage *)bm);

  /* caller-owned scan0 and 24bpp raw bytes */
  BYTE pixels[2 * 8];
  memset(pixels, 0, sizeof(pixels));
  GpBitmap *raw = NULL;
  st = GdipCreateBitmapFromScan0(2, 2, 8, PixelFormat24bppRGB, pixels, &raw);
  check_status(st, Ok, "24bpp bitmap over caller pixels");
  GdipBitmapSetPixel(raw, 1, 0, 0xFFFF8040);
  check(pixels[3] == 0x40 && pixels[4] == 0x80 && pixels[5] == 0xFF, "24bpp writes into the caller's buffer");
  check_argb(raw, 1, 0, 0xFFFF8040, "24bpp read back");
  check_status(GdipBitmapGetPixel(raw, 0, 1, &color), Ok, "24bpp GetPixel at another row");
  GdipDisposeImage((GpImage *)raw);

  /* 32bppPARGB round-trip through GetPixel */
  GpBitmap *pargb = NULL;
  st = GdipCreateBitmapFromScan0(2, 2, 0, PixelFormat32bppPARGB, NULL, &pargb);
  check_status(st, Ok, "PARGB bitmap");
  GdipBitmapSetPixel(pargb, 0, 0, 0x80FF0000);
  GdipBitmapGetPixel(pargb, 0, 0, &color);
  check((color & 0xFF000000) == 0x80000000 && ((color >> 16) & 0xFF) >= 0xFE, "PARGB round-trip keeps alpha and red");
  GpBitmap *conv = NULL;
  check_status(GdipCloneBitmapAreaI(0, 0, 2, 2, PixelFormat32bppARGB, pargb, &conv), Ok, "clone PARGB to ARGB");
  GdipDisposeImage((GpImage *)conv);
  GdipDisposeImage((GpImage *)pargb);

  /* graphics context keeps the image alive after DisposeImage */
  GpBitmap *owned = NULL;
  check_status(GdipCreateBitmapFromScan0(4, 4, 0, PixelFormat32bppARGB, NULL, &owned), Ok, "bitmap for ownership test");
  GpGraphics *g = NULL;
  check_status(GdipGetImageGraphicsContext((GpImage *)owned, &g), Ok, "graphics from bitmap");
  GdipDisposeImage((GpImage *)owned);
  if (g) {
    GpSolidFill *white = NULL;
    GdipCreateSolidFill(0xFFFFFFFF, &white);
    check_status(GdipFillRectangleI(g, (GpBrush *)white, 0, 0, 2, 2), Ok, "drawing after disposing the image");
    GdipDeleteBrush((GpBrush *)white);
    GdipDeleteGraphics(g);
  }
}

static void test_brushes_and_pens(void) {
  GpSolidFill *brush = NULL, *brush2 = NULL;
  ARGB color = 0;
  GpBrushType btype = 0;
  GpPen *pen = NULL, *pen2 = NULL;
  GpPenType ptype = 0;
  REAL f = 0.0f;
  GpUnit unit = 0;
  GpLineCap cap = 0;
  GpLineJoin join = 0;
  GpDashStyle dstyle = 0;

  check_status(GdipCreateSolidFill(0xFF112233, &brush), Ok, "create solid fill");
  GdipGetSolidFillColor(brush, &color);
  check(color == 0xFF112233, "solid fill color");
  GdipGetBrushType((GpBrush *)brush, &btype);
  check(btype == BrushTypeSolidColor, "brush type is solid");
  check_status(GdipSetSolidFillColor(brush, 0x80445566), Ok, "set solid fill color");
  GdipGetSolidFillColor(brush, &color);
  check(color == 0x80445566, "changed solid fill color");
  check_status(GdipCloneBrush((GpBrush *)brush, (GpBrush **)&brush2), Ok, "clone brush");
  check(brush2 != NULL && (GpBrush *)brush2 != (GpBrush *)brush, "clone is a distinct object");
  GdipSetSolidFillColor(brush2, 0xFF999999);
  GdipGetSolidFillColor(brush, &color);
  check(color == 0x80445566, "clone is independent");

  check_status(GdipCreatePen1(0xDEADBEEF, 4.5f, UnitWorld, &pen), Ok, "create pen 1");
  GdipGetPenColor(pen, &color);
  check(color == 0xDEADBEEF, "pen color 0xdeadbeef");
  GdipGetPenWidth(pen, &f);
  check(f > 4.4f && f < 4.6f, "pen width");
  GdipGetPenUnit(pen, &unit);
  check(unit == UnitWorld, "pen unit");
  GdipGetPenFillType(pen, &ptype);
  check(ptype == PenTypeSolidColor, "pen fill type");
  check_status(GdipClonePen(pen, &pen2), Ok, "clone pen");
  GdipSetPenWidth(pen2, 2.0f);
  GdipGetPenWidth(pen, &f);
  check(f > 4.4f, "pen clone is independent");

  GpBrush *fill = NULL;
  check_status(GdipGetPenBrushFill(pen, &fill), Ok, "get pen brush fill");
  check(fill != NULL && (GpBrush *)fill != (GpBrush *)brush, "pen brush fill is a clone");
  GdipSetSolidFillColor((GpSolidFill *)fill, 0xFFFFFFFF);
  GpBrush *fill2 = NULL;
  GdipGetPenBrushFill(pen, &fill2);
  GdipGetSolidFillColor((GpSolidFill *)fill2, &color);
  check(color == 0xDEADBEEF, "changing the returned brush does not change the pen");
  GdipDeleteBrush(fill);
  GdipDeleteBrush(fill2);
  check_status(GdipSetPenBrushFill(pen, (GpBrush *)brush), Ok, "set pen brush fill");
  GdipGetPenColor(pen, &color);
  check(color == 0x80445566, "pen color follows the brush");
  GdipSetSolidFillColor(brush2, 0xFF010101);
  check_status(GdipSetPenBrushFill(pen, (GpBrush *)brush2), Ok, "set pen brush fill 2");
  GdipSetSolidFillColor(brush2, 0xFF020202);
  GdipGetPenColor(pen, &color);
  check(color == 0xFF010101, "pen keeps a copy of the brush color");
  check_status(GdipSetPenBrushFill(pen, NULL), InvalidParameter, "NULL brush fill refused");
  check_status(GdipSetPenColor(pen, 0xFFABCDEF), Ok, "set pen color");
  GdipGetPenColor(pen, &color);
  check(color == 0xFFABCDEF, "changed pen color");

  /* caps, joins, dashes */
  check_status(GdipSetPenStartCap(pen, LineCapRound), Ok, "set start cap");
  check_status(GdipSetPenEndCap(pen, LineCapSquare), Ok, "set end cap");
  check_status(GdipSetPenDashCap197819(pen, DashCapRound), Ok, "set dash cap");
  GdipGetPenStartCap(pen, &cap); check(cap == LineCapRound, "get start cap");
  GdipGetPenEndCap(pen, &cap); check(cap == LineCapSquare, "get end cap");
  check_status(GdipSetPenLineJoin(pen, LineJoinBevel), Ok, "set line join");
  GdipGetPenLineJoin(pen, &join); check(join == LineJoinBevel, "get line join");
  check_status(GdipSetPenMiterLimit(pen, 4.0f), Ok, "set miter limit");
  check_status(GdipSetPenMiterLimit(pen, 0.5f), InvalidParameter, "miter limit below 1 refused");
  GdipGetPenMiterLimit(pen, &f); check(f > 3.9f && f < 4.1f, "miter limit value");

  REAL dashes[3] = { 2.0f, 3.0f, 2.5f };
  REAL out[4] = { 0, 0, 0, 0 };
  GdipGetPenDashStyle(pen, &dstyle); check(dstyle == DashStyleSolid, "default dash style is solid");
  check_status(GdipSetPenDashArray(pen, dashes, 2), Ok, "set custom dash array");
  GdipGetPenDashStyle(pen, &dstyle); check(dstyle == DashStyleCustom, "dash array sets DashStyleCustom");
  check_status(GdipGetPenDashArray(pen, out, 1), Ok, "get fewer dashes than stored");
  check(out[0] > 1.9f && out[0] < 2.1f && out[1] == 0.0f, "get dash copies only the requested count");
  check_status(GdipGetPenDashArray(pen, out, 3), InvalidParameter, "get more dashes than stored");
  check_status(GdipSetPenDashStyle(pen, DashStyleSolid), Ok, "back to solid");
  check_status(GdipGetPenDashArray(pen, out, 2), InvalidParameter, "get array on a non-custom pen");
  check_status(GdipGetPenDashArray(pen, out, 0), Ok, "get zero elements is always Ok");
  GdipSetPenDashStyle(pen, DashStyleDot);
  REAL bad[2] = { 1.0f, 0.0f };
  check_status(GdipSetPenDashArray(pen, bad, 2), InvalidParameter, "zero dash value refused");
  check_status(GdipSetPenDashArray(pen, dashes, 0), InvalidParameter, "zero dash count refused");
  GdipGetPenDashStyle(pen, &dstyle); check(dstyle == DashStyleDot, "failed dash array leaves the style alone");
  GdipSetPenDashStyle(pen, DashStyleCustom);
  GdipGetPenDashArray(pen, out, 2);
  check(out[0] > 1.9f && out[1] > 2.9f, "custom array survives a style change");
  check_status(GdipSetPenDashOffset(pen, 1.5f), Ok, "set dash offset");
  GdipGetPenDashOffset(pen, &f); check(f > 1.4f && f < 1.6f, "dash offset");
  {
    INT dcount = 0;
    GdipGetPenDashCount(pen, &dcount);
    check(dcount == 2, "dash count");
  }

  GdipDeletePen(pen);
  GdipDeletePen(pen2);
  GdipDeleteBrush((GpBrush *)brush);
  GdipDeleteBrush((GpBrush *)brush2);
  check_status(GdipDeletePen(NULL), InvalidParameter, "delete NULL pen");
  check_status(GdipDeleteBrush(NULL), InvalidParameter, "delete NULL brush");
}

static void test_graphics_bitmap(void) {
  GpBitmap *bm = NULL;
  GpGraphics *g = NULL;
  GpSolidFill *brush = NULL;
  GpPen *pen = NULL;
  GpStatus st;
  REAL f = 0.0f;

  st = GdipCreateBitmapFromScan0(16, 16, 0, PixelFormat32bppARGB, NULL, &bm);
  check_status(st, Ok, "bitmap for graphics");
  st = GdipGetImageGraphicsContext((GpImage *)bm, &g);
  check_status(st, Ok, "graphics from bitmap");
  GdipGetDpiX(g, &f);
  check(f > 95.0f && f < 97.0f, "default bitmap graphics DPI is 96");
  {
    SmoothingMode sm = (SmoothingMode)99;
    GdipGetSmoothingMode(g, &sm);
    check(sm == SmoothingModeDefault, "default smoothing mode");
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    GdipGetSmoothingMode(g, &sm);
    check(sm == SmoothingModeAntiAlias, "smoothing mode set/get");
    GdipSetSmoothingMode(g, SmoothingModeNone);
  }

  /* clear and opaque fill */
  check_status(GdipGraphicsClear(g, 0xFF000000), Ok, "clear black");
  check_argb(bm, 0, 0, 0xFF000000, "clear fills pixel 0");
  check_argb(bm, 15, 15, 0xFF000000, "clear fills pixel 15");
  check_status(GdipCreateSolidFill(0xFFFFFFFF, &brush), Ok, "white brush");
  check_status(GdipFillRectangleI(g, (GpBrush *)brush, 2, 2, 4, 4), Ok, "fill white rectangle");
  check_argb(bm, 2, 2, 0xFFFFFFFF, "fill top-left pixel");
  check_argb(bm, 5, 5, 0xFFFFFFFF, "fill bottom-right pixel");
  check_argb(bm, 1, 2, 0xFF000000, "outside fill left");
  check_argb(bm, 6, 2, 0xFF000000, "outside fill right");
  check_argb(bm, 2, 6, 0xFF000000, "outside fill below");

  /* alpha compositing and SourceCopy */
  GpSolidFill *half = NULL;
  GdipCreateSolidFill(0x80FFFFFF, &half);
  GdipSetSolidFillColor(brush, 0xFFFFFFFF);
  GdipFillRectangleI(g, (GpBrush *)brush, 2, 2, 4, 4);   /* restore a white area */
  GdipSetSolidFillColor(brush, 0xFF000000);
  GdipFillRectangleI(g, (GpBrush *)brush, 8, 8, 4, 4);   /* black area */
  GdipFillRectangleI(g, (GpBrush *)half, 8, 8, 4, 4);    /* half white over black */
  check_argb(bm, 9, 9, 0xFF808080, "SourceOver half white over black");
  GpSolidFill *blue = NULL;
  GdipCreateSolidFill(0xFF0000FF, &blue);
  GdipFillRectangleI(g, (GpBrush *)blue, 12, 12, 4, 4);
  GdipSetCompositingMode(g, CompositingModeSourceCopy);
  check_status(GdipFillRectangleI(g, (GpBrush *)half, 12, 12, 4, 4), Ok, "SourceCopy fill");
  check_argb(bm, 13, 13, 0x80FFFFFF, "SourceCopy replaces including alpha");
  GdipSetCompositingMode(g, CompositingModeSourceOver);

  /* clip region */
  GpRect clipr;
  GdipSetClipRectI(g, 2, 2, 4, 4, CombineModeReplace);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 2 && clipr.Y == 2 && clipr.Width == 4 && clipr.Height == 4, "clip bounds after SetClipRectI");
  GdipGetVisibleClipBoundsI(g, &clipr);
  check(clipr.X == 2 && clipr.Y == 2 && clipr.Width == 4 && clipr.Height == 4, "visible clip bounds in the bitmap");
  GdipSetSolidFillColor(brush, 0xFFFF0000);
  GdipFillRectangleI(g, (GpBrush *)brush, 0, 0, 16, 16);
  check_argb(bm, 2, 2, 0xFFFF0000, "clipped fill inside");
  check_argb(bm, 5, 5, 0xFFFF0000, "clipped fill inside 2");
  check_argb(bm, 6, 6, 0xFF000000, "clipped fill outside");
  GdipSetClipRectI(g, 4, 4, 4, 4, CombineModeIntersect);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 4 && clipr.Y == 4 && clipr.Width == 2 && clipr.Height == 2, "intersected clip bounds");
  GdipSetClipRectI(g, 10, 10, 2, 2, CombineModeUnion);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 4 && clipr.Y == 4 && clipr.Width == 8 && clipr.Height == 8, "unioned clip bounding box");
  GdipSetClipRectI(g, 10, 10, 2, 2, CombineModeExclude);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 4 && clipr.Y == 4 && clipr.Width == 2 && clipr.Height == 2, "excluded rect removed from clip");
  GdipSetClipRectI(g, 3, 3, 1, 1, CombineModeXor);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 3 && clipr.Y == 3 && clipr.Width == 3 && clipr.Height == 3, "xor adds the outside part");
  check_status(GdipResetClip(g), Ok, "reset clip");
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 0 && clipr.Y == 0 && clipr.Width == 16 && clipr.Height == 16, "reset clip covers the bitmap");
  GdipSetClipRectI(g, 4, 4, -2, 3, CombineModeReplace);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.Width == 0 || clipr.Height == 0, "negative clip rectangle is empty");
  GdipGraphicsClear(g, 0xFF000000);
  check_argb(bm, 4, 4, 0xFFFF0000, "empty clip leaves clear ineffective");
  GdipResetClip(g);

  /* clipping clears to the clip only */
  GdipGraphicsClear(g, 0xFF202020);
  GdipSetClipRectI(g, 1, 1, 2, 2, CombineModeReplace);
  GdipGraphicsClear(g, 0xFF00FF00);
  check_argb(bm, 1, 1, 0xFF00FF00, "clear inside clip");
  check_argb(bm, 2, 2, 0xFF00FF00, "clear inside clip 2");
  check_argb(bm, 3, 3, 0xFF202020, "clear outside clip");
  GdipResetClip(g);

  /* anti-aliased fractional fill */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
  GdipSetSolidFillColor(brush, 0xFFFFFFFF);
  GdipFillRectangleI(g, (GpBrush *)brush, 2, 2, 4, 4);
  {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, 2, 3, &c);
    check((c & 0xFF000000) == 0xFF000000 && ((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "AA left edge is half covered");
    GdipBitmapGetPixel(bm, 3, 3, &c);
    check(c == 0xFFFFFFFF, "AA interior is fully covered");
    GdipBitmapGetPixel(bm, 6, 3, &c);
    check(((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "AA right edge is half covered");
  }
  /* PixelOffsetModeHalf puts pixel centres on half-integers */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);
  GdipFillRectangle(g, (GpBrush *)brush, 1.5f, 1.5f, 3.0f, 3.0f);
  {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, 1, 2, &c);
    check(((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "PixelOffsetModeHalf left edge is half covered");
    GdipBitmapGetPixel(bm, 2, 2, &c);
    check(c == 0xFFFFFFFF, "PixelOffsetModeHalf interior is fully covered");
    GdipBitmapGetPixel(bm, 4, 2, &c);
    check(((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "PixelOffsetModeHalf right edge is half covered");
    GdipBitmapGetPixel(bm, 0, 2, &c);
    check(c == 0xFF000000, "PixelOffsetModeHalf leaves the pixel before the edge");
  }
  GdipSetPixelOffsetMode(g, PixelOffsetModeDefault);

  /* lines */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSmoothingMode(g, SmoothingModeNone);
  check_status(GdipCreatePen1(0xFFFFFFFF, 1.0f, UnitPixel, &pen), Ok, "white pen 1px");
  check_status(GdipDrawLineI(g, pen, 2, 5, 10, 5), Ok, "draw horizontal line");
  check_argb(bm, 2, 5, 0xFFFFFFFF, "line start pixel");
  check_argb(bm, 6, 5, 0xFFFFFFFF, "line middle pixel");
  check_argb(bm, 10, 5, 0xFFFFFFFF, "line end pixel");
  check_argb(bm, 6, 4, 0xFF000000, "above the line is untouched");
  check_argb(bm, 6, 6, 0xFF000000, "below the line is untouched");
  check_argb(bm, 11, 5, 0xFF000000, "past the line end is untouched");
  check_status(GdipDrawLineI(NULL, pen, 0, 0, 1, 1), InvalidParameter, "draw line with NULL graphics");
  check_status(GdipDrawLineI(g, NULL, 0, 0, 1, 1), InvalidParameter, "draw line with NULL pen");
  check_status(GdipDrawLineI(g, pen, 0, 0, 0, 0), Ok, "zero-length line is Ok");
  /* AA line at a half coordinate covers two rows with half coverage */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
  GdipDrawLine(g, pen, 0.0f, 2.5f, 8.0f, 2.5f);
  {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, 4, 2, &c);
    check(((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "AA line row above is half covered");
    GdipBitmapGetPixel(bm, 4, 3, &c);
    check(((c >> 16) & 0xFF) >= 0x7C && ((c >> 16) & 0xFF) <= 0x84, "AA line row below is half covered");
    GdipBitmapGetPixel(bm, 4, 1, &c);
    check(c == 0xFF000000, "AA line leaves the row above untouched");
  }

  /* rectangle outline, ellipse, polygon */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSmoothingMode(g, SmoothingModeNone);
  GdipDrawRectangleI(g, pen, 2, 2, 6, 6);
  check_argb(bm, 4, 2, 0xFFFFFFFF, "rectangle top edge");
  check_argb(bm, 2, 4, 0xFFFFFFFF, "rectangle left edge");
  check_argb(bm, 8, 4, 0xFFFFFFFF, "rectangle right edge");
  check_argb(bm, 4, 8, 0xFFFFFFFF, "rectangle bottom edge");
  check_argb(bm, 4, 4, 0xFF000000, "rectangle interior untouched");
  check_status(GdipDrawRectanglesI(g, pen, (GpRect[]){{1, 1, 2, 2}, {10, 10, 2, 2}}, 2), Ok, "draw two rectangles");
  check_argb(bm, 1, 1, 0xFFFFFFFF, "first rectangle drawn");
  check_argb(bm, 10, 10, 0xFFFFFFFF, "second rectangle drawn");
  check_status(GdipDrawRectanglesI(g, pen, NULL, 2), InvalidParameter, "rectangles with NULL list");
  check_status(GdipDrawRectanglesI(g, pen, (GpRect[]){{0, 0, 1, 1}}, 0), InvalidParameter, "rectangles with zero count");

  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSolidFillColor(brush, 0xFFFFFFFF);
  GdipFillEllipseI(g, (GpBrush *)brush, 2, 2, 10, 10);
  check_argb(bm, 6, 6, 0xFFFFFFFF, "ellipse centre");
  check_argb(bm, 2, 2, 0xFF000000, "ellipse corner untouched");
  GdipGraphicsClear(g, 0xFF000000);
  GdipFillPolygonI(g, (GpBrush *)brush, (GpPoint[]){{2, 2}, {12, 2}, {2, 12}}, 3, FillModeAlternate);
  check_argb(bm, 3, 3, 0xFFFFFFFF, "polygon interior");
  check_argb(bm, 10, 10, 0xFF000000, "polygon exterior");
  GdipGraphicsClear(g, 0xFF000000);
  GdipFillPolygon2I(g, (GpBrush *)brush, (GpPoint[]){{4, 4}, {10, 4}, {7, 10}}, 3);
  check_argb(bm, 7, 6, 0xFFFFFFFF, "FillPolygon2 interior");
  GdipGraphicsClear(g, 0xFF000000);
  GdipDrawPolygonI(g, pen, (GpPoint[]){{2, 2}, {12, 2}, {12, 12}}, 3);
  check_argb(bm, 7, 2, 0xFFFFFFFF, "polygon top edge drawn");
  check_argb(bm, 3, 8, 0xFF000000, "polygon interior untouched by outline");

  /* dashed line */
  GdipGraphicsClear(g, 0xFF000000);
  REAL dash[2] = { 2.0f, 2.0f };
  GdipSetPenDashArray(pen, dash, 2);
  GdipDrawLineI(g, pen, 0, 5, 16, 5);
  check_argb(bm, 1, 5, 0xFFFFFFFF, "dash on");
  check_argb(bm, 3, 5, 0xFF000000, "dash gap");
  check_argb(bm, 5, 5, 0xFFFFFFFF, "second dash on");
  check_argb(bm, 7, 5, 0xFF000000, "second dash gap");
  GdipSetPenDashStyle(pen, DashStyleSolid);
  /* round cap extends the end */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetPenWidth(pen, 4.0f);
  GdipSetPenStartCap(pen, LineCapRound);
  GdipSetPenEndCap(pen, LineCapRound);
  GdipDrawLine(g, pen, 4.0f, 8.0f, 12.0f, 8.0f);
  check_argb(bm, 6, 8, 0xFFFFFFFF, "thick line centre");
  check_argb(bm, 6, 6, 0xFFFFFFFF, "thick line upper edge");
  check_argb(bm, 3, 8, 0xFFFFFFFF, "round cap extends the start");
  check_argb(bm, 13, 8, 0xFFFFFFFF, "round cap extends the end");
  check_argb(bm, 1, 8, 0xFF000000, "beyond round cap is untouched");

  /* save/restore state */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
  GdipSetClipRectI(g, 2, 2, 6, 6, CombineModeReplace);
  GraphicsState state = 0;
  check_status(GdipSaveGraphics(g, &state), Ok, "save graphics state");
  check(state != 0, "saved state token");
  GdipSetSmoothingMode(g, SmoothingModeNone);
  GdipSetClipRectI(g, 0, 0, 2, 2, CombineModeReplace);
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 0 && clipr.Y == 0 && clipr.Width == 2 && clipr.Height == 2, "clip changed after save");
  check_status(GdipRestoreGraphics(g, state), Ok, "restore graphics state");
  GdipGetClipBoundsI(g, &clipr);
  check(clipr.X == 2 && clipr.Y == 2 && clipr.Width == 6 && clipr.Height == 6, "clip restored");
  {
    SmoothingMode sm = (SmoothingMode)99;
    GdipGetSmoothingMode(g, &sm);
    check(sm == SmoothingModeAntiAlias, "smoothing restored");
  }
  check_status(GdipRestoreGraphics(g, state), InvalidParameter, "restoring a used state is InvalidParameter");
  GdipResetClip(g);

  /* 24bpp clear writes into the caller's buffer */
  BYTE pixels[2 * 8];
  memset(pixels, 0, sizeof(pixels));
  GpBitmap *raw = NULL;
  check_status(GdipCreateBitmapFromScan0(2, 2, 8, PixelFormat24bppRGB, pixels, &raw), Ok, "24bpp bitmap for clear");
  GpGraphics *rg = NULL;
  check_status(GdipGetImageGraphicsContext((GpImage *)raw, &rg), Ok, "graphics on 24bpp bitmap");
  GdipGraphicsClear(rg, 0xFF686868);
  check(pixels[0] == 0x68 && pixels[1] == 0x68 && pixels[2] == 0x68, "clear fills a 24bpp caller buffer");
  GdipDeleteGraphics(rg);
  GdipDisposeImage((GpImage *)raw);

  GdipDeletePen(pen);
  GdipDeleteBrush((GpBrush *)half);
  GdipDeleteBrush((GpBrush *)blue);
  GdipDeleteBrush((GpBrush *)brush);
  GdipDeleteGraphics(g);
  GdipDisposeImage((GpImage *)bm);
}

static void test_graphics_hdc(void) {
  HDC screen = GetDC(NULL);
  check(screen != NULL, "screen DC");
  HDC mem = CreateCompatibleDC(screen);
  check(mem != NULL, "memory DC");
  BITMAPINFO bi;
  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = 16;
  bi.bmiHeader.biHeight = -16;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void *bits = NULL;
  HBITMAP dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
  check(dib != NULL && bits != NULL, "16x16 DIB section");
  if (mem) SelectObject(mem, dib);
  if (screen) ReleaseDC(NULL, screen);
  PatBlt(mem, 0, 0, 16, 16, WHITENESS);
  check(GetPixel(mem, 0, 0) == RGB(255, 255, 255), "DIB starts white");

  GpGraphics *g = NULL;
  check_status(GdipCreateFromHDC(NULL, &g), OutOfMemory, "CreateFromHDC(NULL) is OutOfMemory");
  check(g == NULL, "no graphics for NULL DC");
  check_status(GdipCreateFromHDC(mem, NULL), InvalidParameter, "CreateFromHDC with NULL out");
  check_status(GdipCreateFromHDC(mem, &g), Ok, "graphics from memory DC");
  check(g != NULL, "HDC graphics object");
  GpRect r;
  GdipGetVisibleClipBoundsI(g, &r);
  check(r.X == 0 && r.Y == 0 && r.Width == 16 && r.Height == 16, "visible clip bounds of a 16x16 memory DC");
  REAL dpi = 0;
  GdipGetDpiX(g, &dpi);
  check(dpi > 0.0f, "HDC graphics DPI");

  GpSolidFill *red = NULL, *blue = NULL, *green = NULL;
  GdipCreateSolidFill(0xFFFF0000, &red);
  GdipCreateSolidFill(0xFF0000FF, &blue);
  GdipCreateSolidFill(0xFF00FF00, &green);
  check_status(GdipFillRectangleI(g, (GpBrush *)red, 2, 2, 4, 4), Ok, "fill rectangle on HDC");
  check(GetPixel(mem, 3, 3) == RGB(255, 0, 0), "HDC fill draws red");
  check(GetPixel(mem, 1, 1) == RGB(255, 255, 255), "HDC fill leaves outside white");

  GdipSetClipRectI(g, 8, 8, 4, 4, CombineModeReplace);
  GdipFillRectangleI(g, (GpBrush *)blue, 0, 0, 16, 16);
  check(GetPixel(mem, 9, 9) == RGB(0, 0, 255), "HDC clipped fill inside");
  check(GetPixel(mem, 7, 7) == RGB(255, 255, 255), "HDC clipped fill outside");
  GdipResetClip(g);

  GpPen *pen = NULL;
  GdipCreatePen1(0xFF000000, 1.0f, UnitPixel, &pen);
  GdipSetSmoothingMode(g, SmoothingModeNone);
  check_status(GdipDrawLineI(g, pen, 1, 12, 14, 12), Ok, "draw line on HDC");
  check(GetPixel(mem, 7, 12) == RGB(0, 0, 0), "HDC line drawn");
  check(GetPixel(mem, 7, 11) == RGB(255, 255, 255), "HDC line leaves the row above");

  /* Clear respects the clip and reaches the DIB bits */
  GdipSetClipRectI(g, 8, 8, 4, 4, CombineModeReplace);
  GdipGraphicsClear(g, 0xFF00FF00);
  check(GetPixel(mem, 9, 9) == RGB(0, 255, 0), "HDC clear inside clip");
  check(GetPixel(mem, 2, 2) == RGB(255, 0, 0), "HDC clear leaves outside clip");
  GdipResetClip(g);
  GdipGraphicsClear(g, 0xFF00FF00);
  check(GetPixel(mem, 0, 0) == RGB(0, 255, 0), "HDC clear fills the surface");
  check(((DWORD *)bits)[0] == 0xFF00FF00, "HDC clear writes alpha 0xff into the DIB");

  GdipDeletePen(pen);
  GdipDeleteBrush((GpBrush *)red);
  GdipDeleteBrush((GpBrush *)blue);
  GdipDeleteBrush((GpBrush *)green);
  GdipDeleteGraphics(g);
  DeleteObject(dib);
  DeleteDC(mem);
}

static void test_images(void) {
  GpBitmap *src = NULL, *dst = NULL;
  GpGraphics *g = NULL;
  GpStatus st;
  st = GdipCreateBitmapFromScan0(2, 2, 0, PixelFormat32bppARGB, NULL, &src);
  check_status(st, Ok, "source image");
  GdipBitmapSetPixel(src, 0, 0, 0xFFFF0000);
  GdipBitmapSetPixel(src, 1, 0, 0xFF00FF00);
  GdipBitmapSetPixel(src, 0, 1, 0xFF0000FF);
  GdipBitmapSetPixel(src, 1, 1, 0xFFFFFFFF);
  st = GdipCreateBitmapFromScan0(16, 16, 0, PixelFormat32bppARGB, NULL, &dst);
  check_status(st, Ok, "destination image");
  st = GdipGetImageGraphicsContext((GpImage *)dst, &g);
  check_status(st, Ok, "destination graphics");
  GdipSetInterpolationMode(g, InterpolationModeNearestNeighbor);
  GdipGraphicsClear(g, 0x00000000);
  check_status(GdipDrawImageRectI(g, (GpImage *)src, 0, 0, 2, 2), Ok, "draw 2x2 image 1:1");
  check_argb(dst, 0, 0, 0xFFFF0000, "image pixel 0,0");
  check_argb(dst, 1, 0, 0xFF00FF00, "image pixel 1,0");
  check_argb(dst, 0, 1, 0xFF0000FF, "image pixel 0,1");
  check_argb(dst, 1, 1, 0xFFFFFFFF, "image pixel 1,1");
  check_argb(dst, 2, 0, 0x00000000, "image does not spill right");

  GdipGraphicsClear(g, 0x00000000);
  check_status(GdipDrawImageRectI(g, (GpImage *)src, 0, 0, 4, 4), Ok, "draw image scaled 2x nearest");
  check_argb(dst, 0, 0, 0xFFFF0000, "scaled top-left quadrant");
  check_argb(dst, 1, 0, 0xFFFF0000, "scaled top-left quadrant pixel 2");
  check_argb(dst, 2, 0, 0xFF00FF00, "scaled top-right quadrant");
  check_argb(dst, 0, 2, 0xFF0000FF, "scaled bottom-left quadrant");
  check_argb(dst, 2, 2, 0xFFFFFFFF, "scaled bottom-right quadrant");
  check_argb(dst, 4, 0, 0x00000000, "scaled image does not spill");

  GdipGraphicsClear(g, 0x00000000);
  check_status(GdipDrawImageRectRectI(g, (GpImage *)src, 4, 4, 2, 2, 1, 0, 1, 2, UnitPixel, NULL, NULL, NULL), Ok, "draw sub-rectangle");
  check_argb(dst, 4, 4, 0xFF00FF00, "sub-rect top pixel");
  check_argb(dst, 4, 5, 0xFFFFFFFF, "sub-rect bottom pixel");
  check_argb(dst, 5, 4, 0xFF00FF00, "sub-rect covers the second destination column");
  check_argb(dst, 5, 5, 0xFFFFFFFF, "sub-rect covers the second destination column 2");
  check_argb(dst, 6, 4, 0x00000000, "sub-rect does not spill");

  GdipGraphicsClear(g, 0x00000000);
  check_status(GdipDrawImageI(g, (GpImage *)src, 4, 4), Ok, "DrawImage at native DPI");
  check_argb(dst, 4, 4, 0xFFFF0000, "DrawImage top-left");
  check_argb(dst, 5, 5, 0xFFFFFFFF, "DrawImage bottom-right");
  check_status(GdipDrawImagePointRectI(g, (GpImage *)src, 8, 8, 0, 0, 1, 1, UnitPixel), Ok, "DrawImagePointRect");
  check_argb(dst, 8, 8, 0xFFFF0000, "DrawImagePointRect pixel");
  check_status(GdipDrawImageRectRectI(g, (GpImage *)src, 0, 0, 1, 1, 0, 0, 1, 1, UnitPixel, (GpImageAttributes *)0x1, NULL, NULL),
               NotImplemented, "image attributes are not faked");
  check_status(GdipDrawImageRectI(g, NULL, 0, 0, 1, 1), InvalidParameter, "drawing a NULL image");
  check_status(GdipDrawImageRectI(g, (GpImage *)src, 0, 0, 0, 1), Ok, "zero-size destination is a no-op");

  /* alpha image over an opaque background */
  GpBitmap *alpha = NULL, *target = NULL;
  GdipCreateBitmapFromScan0(1, 1, 0, PixelFormat32bppARGB, NULL, &alpha);
  GdipBitmapSetPixel(alpha, 0, 0, 0x80FF0000);
  GdipCreateBitmapFromScan0(1, 1, 0, PixelFormat32bppARGB, NULL, &target);
  GpGraphics *tg = NULL;
  GdipGetImageGraphicsContext((GpImage *)target, &tg);
  GdipSetInterpolationMode(tg, InterpolationModeNearestNeighbor);
  GdipGraphicsClear(tg, 0xFF0000FF);
  GdipDrawImageRectI(tg, (GpImage *)alpha, 0, 0, 1, 1);
  {
    ARGB c = 0;
    GdipBitmapGetPixel(target, 0, 0, &c);
    const int rr = (int)((c >> 16) & 0xFF), bb = (int)(c & 0xFF);
    check((c >> 24) == 0xFF && rr >= 126 && rr <= 129 && bb >= 125 && bb <= 129, "alpha image blends over an opaque destination");
  }
  GdipDeleteGraphics(tg);
  GdipDisposeImage((GpImage *)alpha);
  GdipDisposeImage((GpImage *)target);

  /* drawing an image into itself */
  GdipGraphicsClear(g, 0x00000000);
  GdipDrawImageRectI(g, (GpImage *)src, 0, 0, 2, 2);
  check_status(GdipDrawImageRectI(g, (GpImage *)src, 0, 0, 2, 2), Ok, "draw image into the same bitmap");
  check_argb(src, 1, 1, 0xFFFFFFFF, "self-draw keeps the pixels");

  GdipDeleteGraphics(g);
  GdipDisposeImage((GpImage *)src);
  GdipDisposeImage((GpImage *)dst);
}

int main(void) {
  test_startup();
  test_bitmaps();
  test_brushes_and_pens();
  test_graphics_bitmap();
  test_graphics_hdc();
  test_images();
  printf("gdiplustest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
