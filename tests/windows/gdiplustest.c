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
GpStatus WINAPI GdipMeasureCharacterRanges(GpGraphics *, const WCHAR *, INT, const GpFont *, const RectF *, const GpStringFormat *, INT, GpRegion **);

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

static int nearf(REAL a, REAL b) { REAL d = a - b; if (d < 0.0f) d = -d; return d < 0.02f; }

static void test_matrix_path_region_transforms(void) {
  GpStatus st;
  GpMatrix *m = NULL, *m2 = NULL;
  REAL el[6];
  GpPointF pts[4];
  GpPointF vp[2];
  BOOL b = FALSE;

  /* ---- Matrix ---- */
  st = GdipCreateMatrix(&m);
  check_status(st, Ok, "create identity matrix");
  check(m != NULL, "matrix object");
  GdipGetMatrixElements(m, el);
  check(el[0] == 1.0f && el[1] == 0.0f && el[2] == 0.0f && el[3] == 1.0f && el[4] == 0.0f && el[5] == 0.0f, "identity elements");
  GdipIsMatrixIdentity(m, &b);
  check(b, "IsMatrixIdentity");
  GdipIsMatrixInvertible(m, &b);
  check(b, "identity invertible");
  GdipTranslateMatrix(m, 30.0f, 20.0f, MatrixOrderAppend);
  GdipGetMatrixElements(m, el);
  check(el[4] == 30.0f && el[5] == 20.0f, "translate append");
  GdipScaleMatrix(m, 2.0f, 3.0f, MatrixOrderAppend);
  GdipGetMatrixElements(m, el);
  check(el[0] == 2.0f && el[3] == 3.0f && el[4] == 60.0f && el[5] == 60.0f, "scale append");
  pts[0].X = 4.0f; pts[0].Y = 5.0f;
  GdipTransformMatrixPoints(m, pts, 1);
  check(nearf(pts[0].X, 68.0f) && nearf(pts[0].Y, 75.0f), "transform matrix point");
  GdipInvertMatrix(m);
  GdipTransformMatrixPoints(m, pts, 1);
  check(nearf(pts[0].X, 4.0f) && nearf(pts[0].Y, 5.0f), "invert matrix");
  GdipInvertMatrix(m);
  vp[0].X = 4.0f; vp[0].Y = 5.0f;
  GdipVectorTransformMatrixPoints(m, vp, 1);
  check(nearf(vp[0].X, 8.0f) && nearf(vp[0].Y, 15.0f), "vector transform ignores translation");

  /* CreateMatrix2 / CreateMatrix3 / multiply / rotate / shear / equality */
  check_status(GdipCreateMatrix2(1.0f, -2.0f, 30.0f, 40.0f, -500.0f, 600.0f, &m2), Ok, "CreateMatrix2");
  GdipTranslateMatrix(m2, 30.0f, 20.0f, MatrixOrderAppend);
  GdipGetMatrixElements(m2, el);
  check(el[0] == 1.0f && el[1] == -2.0f && el[2] == 30.0f && el[3] == 40.0f && el[4] == -470.0f && el[5] == 620.0f, "base matrix translate append");
  GdipCreateMatrix2(1.0f, -2.0f, 30.0f, 40.0f, -500.0f, 600.0f, &m2);
  GdipTranslateMatrix(m2, 30.0f, 20.0f, MatrixOrderPrepend);
  GdipGetMatrixElements(m2, el);
  check(el[4] == 130.0f && el[5] == 1340.0f, "base matrix translate prepend");
  GdipRotateMatrix(m2, 90.0f, MatrixOrderAppend);
  GdipSetMatrixElements(m2, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
  GdipGetMatrixElements(m2, el);
  check(el[0] == 1.0f && el[3] == 1.0f && el[4] == 0.0f, "reset matrix");
  GdipShearMatrix(m2, 1.0f, 0.0f, MatrixOrderAppend);
  GdipGetMatrixElements(m2, el);
  check(nearf(el[2], 1.0f), "shear matrix");
  GdipDeleteMatrix(m);
  m = NULL;
  GdipCloneMatrix(m2, &m);
  GdipIsMatrixEqual(m, m2, &b);
  check(b, "clone matrix equal");
  GdipSetMatrixElements(m, 1, 0, 0, 1, 5, 6);
  GdipGetMatrixElements(m, el);
  check(el[4] == 5.0f && el[5] == 6.0f, "set matrix elements");
  GdipMultiplyMatrix(m, m2, MatrixOrderAppend);
  GdipIsMatrixEqual(m, m2, &b);
  check(!b, "multiplied matrix differs");

  GpRectF mr = { 10.0f, 20.0f, 30.0f, 40.0f };
  GpPointF mp[3] = { { 0.0f, 0.0f }, { 100.0f, 10.0f }, { 20.0f, 80.0f } };
  GpMatrix *m3 = NULL;
  GpRectF r2 = { 10.0f, 20.0f, 30.0f, 40.0f };
  check_status(GdipCreateMatrix3(&r2, mp, &m3), Ok, "CreateMatrix3");
  GpPointF q = { 10.0f, 20.0f };
  GdipTransformMatrixPoints(m3, &q, 1);
  check(nearf(q.X, 0.0f) && nearf(q.Y, 0.0f), "CreateMatrix3 maps top-left to p0");
  GdipDeleteMatrix(m3);
  (void)mr;
  GpPoint mpi[3] = { { 0, 0 }, { 100, 10 }, { 20, 80 } };
  check_status(GdipCreateMatrix3I(NULL, mpi, &m3), InvalidParameter, "CreateMatrix3I rejects NULL rect");
  GdipDeleteMatrix(m2);

  /* ---- GraphicsPath creation, curves, flatten, flattening, reverse, bounds ---- */
  ULONG_PTR token;
  GdiplusStartupInput sin;
  memset(&sin, 0, sizeof(sin));
  sin.GdiplusVersion = 2;
  GdiplusStartup(&token, &sin, NULL);

  GpPath *path = NULL, *clone = NULL, *flat = NULL;
  check_status(GdipCreatePath(FillModeWinding, &path), Ok, "create path");
  GpFillMode fm;
  GdipGetPathFillMode(path, &fm);
  check(fm == FillModeWinding, "path fill mode");
  check_status(GdipSetPathFillMode(path, FillModeAlternate), Ok, "set fill mode");
  check_status(GdipAddPathRectangle(path, 0.0f, 0.0f, 10.0f, 5.0f), Ok, "add rectangle path");
  INT32 pc = 0;
  GdipGetPointCount(path, &pc);
  check(pc == 4, "rectangle path has 4 points");
  BYTE types[64];
  GdipGetPathTypes(path, types, 64);
  check((types[0] & PathPointTypePathTypeMask) == PathPointTypeStart && (types[3] & PathPointTypeCloseSubpath) != 0, "rectangle path types");
  GpRectF bounds;
  GdipGetPathWorldBounds(path, &bounds, NULL, NULL);
  check(bounds.X == 0.0f && bounds.Y == 0.0f && bounds.Width == 10.0f && bounds.Height == 5.0f, "rectangle path bounds");
  GdipAddPathEllipse(path, 20.0f, 0.0f, 10.0f, 10.0f);
  GdipGetPointCount(path, &pc);
  check(pc > 4, "ellipse appends Bezier points");
  GpPath *arcp = NULL;
  GdipCreatePath(FillModeAlternate, &arcp);
  GdipAddPathArc(arcp, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, 90.0f);
  GdipGetPointCount(arcp, &pc);
  check(pc == 4, "quarter arc is start plus one cubic");
  GdipDeletePath(arcp);
  GpPath *curvep = NULL;
  GdipCreatePath(FillModeAlternate, &curvep);
  GpPointF cpts[4] = { { 0, 0 }, { 10, 10 }, { 10, 20 }, { 30, 10 } };
  check_status(GdipAddPathCurve2(curvep, cpts, 4, 1.0f), Ok, "add cardinal curve");
  GdipGetPointCount(curvep, &pc);
  check(pc == 10, "cardinal curve has start plus 3 cubics");
  GdipDeletePath(curvep);

  check_status(GdipClonePath(path, &clone), Ok, "clone path");
  GdipFlattenPath(clone, NULL, 0.25f);
  GdipGetPointCount(clone, &pc);
  check(pc > 8, "flattened path has line points");
  GdipGetPathTypes(clone, types, 64);
  check((types[1] & PathPointTypePathTypeMask) == PathPointTypeLine, "flattened path types are lines");
  GdipDeletePath(clone);
  check_status(GdipClonePath(path, &clone), Ok, "clone path for reverse");
  GdipResetPath(clone);
  GdipAddPathRectangle(clone, 0.0f, 0.0f, 10.0f, 5.0f);
  GdipReversePath(clone);
  GpPointF rpts[4];
  GdipGetPathPoints(clone, rpts, 4);
  check(rpts[0].X == 0.0f && rpts[0].Y == 5.0f && rpts[1].X == 10.0f && rpts[1].Y == 5.0f, "reverse path starts at the old end");
  GdipDeletePath(clone);
  GdipCreatePath(FillModeAlternate, &flat);
  GpPointF pp[6] = { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 }, { 0, 0 }, { 5, 5 } };
  BYTE tt[6] = { PathPointTypeStart, PathPointTypeLine, PathPointTypeLine, (BYTE)(PathPointTypeLine | PathPointTypeCloseSubpath), PathPointTypeStart, PathPointTypeLine };
  GpPath *made = NULL;
  check_status(GdipCreatePath2(pp, tt, 6, FillModeAlternate, &made), Ok, "CreatePath2 valid");
  GdipGetPointCount(made, &pc);
  check(pc == 6, "CreatePath2 keeps complete path");
  GdipDeletePath(made);
  BYTE bad[3] = { PathPointTypeStart, PathPointTypeBezier, PathPointTypeBezier };
  check_status(GdipCreatePath2(pp, bad, 3, FillModeAlternate, &made), Ok, "CreatePath2 incomplete Bezier returns Ok");
  GdipGetPointCount(made, &pc);
  check(pc == 0, "CreatePath2 drops incomplete Bezier path");
  GdipDeletePath(made);

  /* path iterator */
  GpPathIterator *iter = NULL;
  check_status(GdipCreatePathIter(&iter, path), Ok, "create path iterator");
  INT32 nsub = 0, hascurve = 0, res = 0, sp0 = -1, sp1 = -1;
  GdipPathIterGetCount(iter, &pc);
  check(pc > 4, "iterator count matches path");
  GdipPathIterHasCurve(iter, &b);
  check(b, "iterator sees curves");
  GdipPathIterGetSubpathCount(iter, &nsub);
  check(nsub >= 1, "iterator subpath count");
  GdipPathIterNextSubpath(iter, &res, &sp0, &sp1, &b);
  check(res == 4 && sp0 == 0 && sp1 == 3, "iterator first subpath");
  GdipPathIterIsValid(iter, &hascurve);
  check(hascurve, "iterator is valid");
  GdipDeletePathIter(iter);
  (void)flat;

  /* path transform + world bounds */
  GpPointF tp[4] = { { 0, 0 }, { 10, 0 }, { 10, 5 }, { 0, 5 } };
  GpPath *rectp = NULL;
  GdipCreatePath(FillModeAlternate, &rectp);
  GdipAddPathPolygon(rectp, tp, 4);
  GpMatrix *tm = NULL;
  GdipCreateMatrix2(2.0f, 0.0f, 0.0f, 3.0f, 5.0f, 7.0f, &tm);
  GpRectF wb;
  GdipGetPathWorldBounds(rectp, &wb, tm, NULL);
  check(nearf(wb.X, 5.0f) && nearf(wb.Y, 7.0f) && nearf(wb.Width, 20.0f) && nearf(wb.Height, 15.0f), "world bounds with matrix");
  GdipTransformPath(rectp, tm);
  GdipGetPathWorldBounds(rectp, &wb, NULL, NULL);
  check(nearf(wb.X, 5.0f) && nearf(wb.Width, 20.0f), "TransformPath changes points");
  GdipDeleteMatrix(tm);
  GdipDeletePath(rectp);

  /* ---- Region ---- */
  GpRegion *reg = NULL, *reg2 = NULL;
  check_status(GdipCreateRegion(&reg), Ok, "create region");
  GdipIsInfiniteRegion(reg, NULL, &b);
  check(b, "new region is infinite");
  GdipIsEmptyRegion(reg, NULL, &b);
  check(!b, "new region is not empty");
  GdipSetEmpty(reg);
  GdipIsEmptyRegion(reg, NULL, &b);
  check(b, "SetEmpty");
  GdipSetInfinite(reg);
  GdipIsInfiniteRegion(reg, NULL, &b);
  check(b, "SetInfinite");
  GpRectF rr = { 10.0f, 20.0f, 30.0f, 40.0f };
  check_status(GdipCombineRegionRect(reg, &rr, CombineModeReplace), Ok, "combine region rect replace");
  GdipGetRegionBounds(reg, NULL, &bounds);
  check(bounds.X == 10.0f && bounds.Y == 20.0f && bounds.Width == 30.0f && bounds.Height == 40.0f, "region rect bounds");
  check_status(GdipCloneRegion(reg, &reg2), Ok, "clone region");
  GdipIsEqualRegion(reg, reg2, NULL, &b);
  check(b, "cloned region equal");
  GpRectF r2r = { 25.0f, 20.0f, 30.0f, 40.0f };
  check_status(GdipCombineRegionRect(reg2, &r2r, CombineModeUnion), Ok, "union region rect");
  GdipGetRegionBounds(reg2, NULL, &bounds);
  check(bounds.X == 10.0f && bounds.Width == 45.0f, "union bounds");
  GdipIsEqualRegion(reg, reg2, NULL, &b);
  check(!b, "different regions not equal");
  GpRectF cut = { 5.0f, 20.0f, 20.0f, 40.0f };
  GdipCombineRegionRect(reg2, &cut, CombineModeExclude);
  GdipGetRegionBounds(reg2, NULL, &bounds);
  check(bounds.X == 25.0f && bounds.Width == 30.0f, "exclude bounds");
  GdipIsVisibleRegionPoint(reg, 15.0f, 30.0f, NULL, &b);
  check(b, "region point inside");
  GdipIsVisibleRegionPoint(reg, 50.0f, 30.0f, NULL, &b);
  check(!b, "region point outside");
  GdipIsVisibleRegionRect(reg, 15.0f, 25.0f, 5.0f, 5.0f, NULL, &b);
  check(b, "region rect inside");

  /* region data round trip for a rect */
  UINT rdata_size = 0, needed = 0;
  GdipGetRegionDataSize(reg, &rdata_size);
  check(rdata_size == 36, "region data size of a rect");
  BYTE rdata[256];
  check_status(GdipGetRegionData(reg, rdata, 4, &needed), InsufficientBuffer, "small buffer insufficient");
  check(needed == 4, "insufficient buffer reports needed size");
  check_status(GdipGetRegionData(reg, rdata, sizeof(rdata), &needed), Ok, "get region data");
  check(needed == 36, "region data needed");
  GpRegion *parsed = NULL;
  check_status(GdipCreateRegionRgnData(rdata, 36, &parsed), Ok, "parse region data");
  GdipGetRegionBounds(parsed, NULL, &bounds);
  check(bounds.X == 10.0f && bounds.Y == 20.0f && bounds.Width == 30.0f && bounds.Height == 40.0f, "region data round trip bounds");
  GdipDeleteRegion(parsed);

  /* region scans and HRGN */
  UINT scount = 0;
  GdipGetRegionScansCount(reg, &scount, NULL);
  check(scount >= 1, "region has scan rects");
  GpRectF scans[16];
  INT sc = 16;
  GdipGetRegionScans(reg, scans, &sc, NULL);
  check(sc == (INT)scount && scans[0].X == 10.0f && scans[0].Y == 20.0f, "region scans rect");
  HRGN hr = NULL;
  check_status(GdipGetRegionHRgn(reg, NULL, &hr), Ok, "GetRegionHRgn");
  check(hr != NULL, "HRGN created");
  RECT hb;
  GetRgnBox(hr, &hb);
  check(hb.left == 10 && hb.top == 20 && hb.right == 40 && hb.bottom == 60, "HRGN bounds");
  DeleteObject(hr);
  GpRegion *hrreg = NULL;
  check_status(GdipCreateRegionHrgn((HRGN)CreateRectRgn(5, 5, 15, 25), &hrreg), Ok, "CreateRegionHrgn");
  GdipGetRegionBounds(hrreg, NULL, &bounds);
  check(bounds.X == 5.0f && bounds.Y == 5.0f && bounds.Width == 10.0f && bounds.Height == 20.0f, "CreateRegionHrgn bounds");
  GdipDeleteRegion(hrreg);

  /* region path + transform + translate */
  GpPath *rp = NULL;
  GdipCreatePath(FillModeAlternate, &rp);
  GdipAddPathRectangle(rp, 0.0f, 0.0f, 10.0f, 10.0f);
  GpRegion *pr = NULL;
  check_status(GdipCreateRegionPath(rp, &pr), Ok, "CreateRegionPath");
  GdipGetRegionBounds(pr, NULL, &bounds);
  check(bounds.Width == 10.0f && bounds.Height == 10.0f, "region path bounds");
  GdipTranslateRegion(pr, 5.0f, 3.0f);
  GdipGetRegionBounds(pr, NULL, &bounds);
  check(bounds.X == 5.0f && bounds.Y == 3.0f, "region translate");
  GpMatrix *rm = NULL;
  GdipCreateMatrix2(2.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, &rm);
  GdipTransformRegion(pr, rm);
  GdipGetRegionBounds(pr, NULL, &bounds);
  check(bounds.X == 10.0f && bounds.Y == 6.0f && bounds.Width == 20.0f && bounds.Height == 20.0f, "region transform");
  GdipDeleteMatrix(rm);
  GdipDeleteRegion(pr);
  GdipDeletePath(rp);

  /* ---- Graphics: world transform, page units and scaling, clipping, visibility ---- */
  GpBitmap *bm = NULL;
  GdipCreateBitmapFromScan0(64, 64, 0, PixelFormat32bppARGB, NULL, &bm);
  GpGraphics *g = NULL;
  check_status(GdipGetImageGraphicsContext((GpImage *)bm, &g), Ok, "graphics for transforms");
  GdipSetSmoothingMode(g, SmoothingModeNone);
  GpBrush *brush = NULL;
  GdipCreateSolidFill(0xFFFF0000, (GpSolidFill **)&brush);
  GdipGraphicsClear(g, 0xFF000000);
  GdipTranslateWorldTransform(g, 10.0f, 5.0f, MatrixOrderAppend);
  GdipFillRectangle(g, brush, 0.0f, 0.0f, 4.0f, 4.0f);
  check_argb(bm, 10, 5, 0xFFFF0000, "world translate fill inside");
  check_argb(bm, 13, 8, 0xFFFF0000, "world translate fill corner");
  check_argb(bm, 9, 5, 0xFF000000, "world translate fill outside");
  GdipGetWorldTransform(g, m);
  GdipGetMatrixElements(m, el);
  check(el[4] == 10.0f && el[5] == 5.0f, "GetWorldTransform");
  GdipSetWorldTransform(g, m);
  GdipResetWorldTransform(g);
  GdipGetWorldTransform(g, m);
  GdipGetMatrixElements(m, el);
  check(el[4] == 0.0f && el[5] == 0.0f, "ResetWorldTransform");

  /* page scale and explicit units */
  GdipGraphicsClear(g, 0xFF000000);
  GpUnit pu;
  REAL ps = 0.0f;
  GdipGetPageUnit(g, &pu);
  GdipGetPageScale(g, &ps);
  check(pu == UnitDisplay && ps == 1.0f, "default page unit and scale");
  check_status(GdipSetPageUnit(g, UnitPixel), Ok, "set page unit pixel");
  check_status(GdipSetPageScale(g, 2.0f), Ok, "set page scale 2");
  GdipFillRectangle(g, brush, 0.0f, 0.0f, 4.0f, 4.0f);
  check_argb(bm, 7, 7, 0xFFFF0000, "page scale fill inside");
  check_argb(bm, 8, 8, 0xFF000000, "page scale fill boundary");
  GdipResetPageTransform(g);
  GdipGetPageUnit(g, &pu);
  GdipGetPageScale(g, &ps);
  check(pu == UnitDisplay && ps == 1.0f, "ResetPageTransform");
  check_status(GdipSetPageUnit(g, UnitPoint), Ok, "set page unit point");
  GdipGraphicsClear(g, 0xFF000000);
  GdipFillRectangle(g, brush, 0.0f, 0.0f, 18.0f, 18.0f); /* 18 pt = 24 px at 96 dpi */
  check_argb(bm, 23, 23, 0xFFFF0000, "point unit maps to 24 pixels");
  check_argb(bm, 24, 24, 0xFF000000, "point unit boundary");
  GdipResetPageTransform(g);

  /* TransformPoints between spaces */
  GdipSetPageUnit(g, UnitPixel);
  GdipSetPageScale(g, 2.0f);
  GdipScaleWorldTransform(g, 3.0f, 1.0f, MatrixOrderAppend); /* device x = 6x */
  GpPointF tpt = { 2.0f, 4.0f };
  check_status(GdipTransformPoints(g, CoordinateSpaceDevice, CoordinateSpaceWorld, &tpt, 1), Ok, "TransformPoints world to device");
  check(nearf(tpt.X, 12.0f) && nearf(tpt.Y, 8.0f), "TransformPoints result");
  check_status(GdipTransformPoints(g, CoordinateSpaceWorld, CoordinateSpaceDevice, &tpt, 1), Ok, "TransformPoints device to world");
  check(nearf(tpt.X, 2.0f) && nearf(tpt.Y, 4.0f), "TransformPoints round trip");
  GpPoint pi = { 2, 4 };
  check_status(GdipTransformPointsI(g, CoordinateSpaceDevice, CoordinateSpaceWorld, &pi, 1), Ok, "TransformPointsI");
  check(pi.X == 12 && pi.Y == 8, "TransformPointsI result");
  GdipResetWorldTransform(g);
  GdipResetPageTransform(g);

  /* clip in world coordinates + clip path + GetClip */
  GdipGraphicsClear(g, 0xFF000000);
  GdipTranslateWorldTransform(g, 10.0f, 10.0f, MatrixOrderAppend);
  check_status(GdipSetClipRect(g, 0.0f, 0.0f, 10.0f, 10.0f, CombineModeReplace), Ok, "clip rect under translate");
  GdipGetClipBounds(g, &bounds);
  check(nearf(bounds.X, 0.0f) && nearf(bounds.Y, 0.0f) && nearf(bounds.Width, 10.0f), "GetClipBounds returns world coords");
  GdipFillRectangle(g, brush, -20.0f, -20.0f, 60.0f, 60.0f);
  check_argb(bm, 10, 10, 0xFFFF0000, "translated clip inside");
  check_argb(bm, 19, 19, 0xFFFF0000, "translated clip corner inside");
  check_argb(bm, 20, 20, 0xFF000000, "translated clip outside");
  GdipResetWorldTransform(g);
  check_status(GdipSetClipPath(g, path, CombineModeReplace), Ok, "SetClipPath");
  GdipResetClip(g);
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetClipRect(g, 4.0f, 4.0f, 8.0f, 8.0f, CombineModeReplace);
  GdipGetClip(g, reg);
  GdipGetRegionBounds(reg, NULL, &bounds);
  check(bounds.X == 4.0f && bounds.Y == 4.0f && bounds.Width == 8.0f && bounds.Height == 8.0f, "GetClip region bounds");
  GdipSetClipRegion(g, reg, CombineModeReplace);
  GdipResetClip(g);

  /* visibility */
  GdipSetClipRect(g, 4.0f, 4.0f, 8.0f, 8.0f, CombineModeReplace);
  GdipIsVisiblePoint(g, 5.0f, 5.0f, &b);
  check(b, "visible point inside clip");
  GdipIsVisiblePoint(g, 20.0f, 20.0f, &b);
  check(!b, "visible point outside clip");
  GdipIsVisiblePoint(g, 20.0f, 20.0f, &b);
  GdipIsVisibleRect(g, 5.0f, 5.0f, 4.0f, 4.0f, &b);
  check(b, "visible rect inside clip");
  GdipIsVisibleRect(g, 30.0f, 30.0f, 4.0f, 4.0f, &b);
  check(!b, "visible rect outside clip");
  GdipSetClipRect(g, 0.0f, 0.0f, 64.0f, 64.0f, CombineModeReplace);
  GdipIsVisiblePathPoint(path, 5.0f, 2.0f, g, &b);
  check(b, "visible path point inside");
  GdipIsVisiblePathPoint(path, 40.0f, 2.0f, g, &b);
  check(!b, "visible path point outside");

  /* save/restore world and clip */
  GdipResetClip(g);
  GdipResetWorldTransform(g);
  GdipTranslateWorldTransform(g, 5.0f, 5.0f, MatrixOrderAppend);
  GraphicsState gs = 0;
  check_status(GdipSaveGraphics(g, &gs), Ok, "save graphics with transform");
  GdipResetWorldTransform(g);
  GdipTranslateWorldTransform(g, 20.0f, 20.0f, MatrixOrderAppend);
  GdipSetClipRect(g, 0.0f, 0.0f, 2.0f, 2.0f, CombineModeReplace);
  check_status(GdipRestoreGraphics(g, gs), Ok, "restore graphics with transform");
  GdipGetWorldTransform(g, m);
  GdipGetMatrixElements(m, el);
  check(el[4] == 5.0f && el[5] == 5.0f, "restore world transform");
  GdipGetClipBounds(g, &bounds);
  check(bounds.Width == 64.0f && bounds.Height == 64.0f, "restore clip");
  GdipResetWorldTransform(g);

  /* ---- FillPath, DrawPath, FillRegion, WidenPath ---- */
  GdipGraphicsClear(g, 0xFF000000);
  GpPath *fp = NULL;
  GdipCreatePath(FillModeAlternate, &fp);
  GdipAddPathRectangle(fp, 2.0f, 2.0f, 6.0f, 4.0f);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFF00FF00);
  check_status(GdipFillPath(g, brush, fp), Ok, "FillPath");
  check_argb(bm, 3, 3, 0xFF00FF00, "FillPath inside");
  check_argb(bm, 9, 9, 0xFF000000, "FillPath outside");

  GdipTranslateWorldTransform(g, 20.0f, 20.0f, MatrixOrderAppend);
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFF0000FF);
  GdipFillPath(g, brush, fp);
  check_argb(bm, 23, 23, 0xFF0000FF, "FillPath under world translate");
  check_argb(bm, 3, 3, 0xFF000000, "FillPath transformed leaves old pixel");
  GdipResetWorldTransform(g);

  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFFFF0000);
  GpPath *linep = NULL;
  GdipCreatePath(FillModeAlternate, &linep);
  GdipAddPathLine(linep, 1.0f, 8.0f, 15.0f, 8.0f);
  GpPen *pen = NULL;
  GdipCreatePen1(0xFFFF0000, 2.0f, UnitPixel, &pen);
  check_status(GdipDrawPath(g, pen, linep), Ok, "DrawPath");
  check_argb(bm, 8, 8, 0xFFFF0000, "DrawPath line pixel");
  check_argb(bm, 8, 4, 0xFF000000, "DrawPath line leaves other row");
  GdipDeletePen(pen);
  GdipDeletePath(linep);

  /* FillRegion and region path clipping */
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFF00FFFF);
  GdipSetEmpty(reg);
  GpRectF fr = { 4.0f, 4.0f, 8.0f, 8.0f };
  GdipCombineRegionRect(reg, &fr, CombineModeReplace);
  check_status(GdipFillRegion(g, brush, reg), Ok, "FillRegion");
  check_argb(bm, 5, 5, 0xFF00FFFF, "FillRegion inside");
  check_argb(bm, 15, 15, 0xFF000000, "FillRegion outside");
  GdipGraphicsClear(g, 0xFF000000);
  GdipSetClipRegion(g, reg, CombineModeReplace);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFFFF00FF);
  GdipFillRectangle(g, brush, 0.0f, 0.0f, 32.0f, 32.0f);
  check_argb(bm, 5, 5, 0xFFFF00FF, "SetClipRegion inside");
  check_argb(bm, 15, 15, 0xFF000000, "SetClipRegion outside");
  GdipResetClip(g);

  /* path fill modes alternate vs winding with nested rectangles */
  GdipGraphicsClear(g, 0xFF000000);
  GpPath *alt = NULL, *wind = NULL;
  GdipCreatePath(FillModeAlternate, &alt);
  GdipAddPathRectangle(alt, 2.0f, 2.0f, 10.0f, 10.0f);
  GdipAddPathRectangle(alt, 5.0f, 5.0f, 4.0f, 4.0f);
  GdipCreatePath(FillModeWinding, &wind);
  GdipAddPathRectangle(wind, 2.0f, 2.0f, 10.0f, 10.0f);
  GdipAddPathRectangle(wind, 5.0f, 5.0f, 4.0f, 4.0f);
  GdipSetSolidFillColor((GpSolidFill *)brush, 0xFFFFFFFF);
  GdipFillPath(g, brush, alt);
  check_argb(bm, 3, 3, 0xFFFFFFFF, "alternate outer filled");
  check_argb(bm, 6, 6, 0xFF000000, "alternate hole stays empty");
  GdipGraphicsClear(g, 0xFF000000);
  GdipFillPath(g, brush, wind);
  check_argb(bm, 6, 6, 0xFFFFFFFF, "winding hole is filled");
  GdipDeletePath(alt);
  GdipDeletePath(wind);

  /* WidenPath */
  GpPath *wp = NULL;
  GdipCreatePath(FillModeAlternate, &wp);
  GdipAddPathLine(wp, 2.0f, 20.0f, 30.0f, 20.0f);
  GpPen *wpen = NULL;
  GdipCreatePen1(0xFF000000, 4.0f, UnitPixel, &wpen);
  check_status(GdipWidenPath(wp, wpen, NULL, 0.25f), Ok, "WidenPath");
  GdipGetPointCount(wp, &pc);
  check(pc >= 4, "WidenPath produces outline points");
  GpFillMode wfm;
  GdipGetPathFillMode(wp, &wfm);
  check(wfm == FillModeWinding, "WidenPath uses winding fill");
  GdipDeletePen(wpen);
  GdipDeletePath(wp);

  GdipDeletePath(fp);
  GdipDeletePath(path);
  GdipDeleteRegion(reg);
  GdipDeleteRegion(reg2);
  GdipDeleteBrush(brush);
  GdipDeleteMatrix(m);
  GdipDeleteGraphics(g);
  GdipDisposeImage((GpImage *)bm);
  GdiplusShutdown(token);
}

static void test_fonts_and_text(void) {
  ULONG_PTR token = 0;
  GdiplusStartupInput in;
  memset(&in, 0, sizeof(in));
  in.GdiplusVersion = 2;
  check_status(GdiplusStartup(&token, &in, NULL), Ok, "startup for font tests");

  GpFontFamily *fam = NULL, *fam2 = NULL, *generic = NULL;
  GpFont *font = NULL, *font2 = NULL;
  GpStringFormat *fmt = NULL, *fmt2 = NULL, *typographic = NULL, *defaultfmt = NULL;

  /* ---- FontFamily ---- */
  check_status(GdipCreateFontFamilyFromName(L"ThisFontShouldNotExist", NULL, &fam), FontFamilyNotFound, "missing family");
  check_status(GdipCreateFontFamilyFromName(L"Tahoma", NULL, &fam), Ok, "Tahoma family");
  WCHAR fname[LF_FACESIZE];
  memset(fname, 0, sizeof(fname));
  check_status(GdipGetFamilyName(fam, fname, LANG_NEUTRAL), Ok, "Tahoma family name call");
  check(lstrcmpiW(fname, L"Tahoma") == 0, "Tahoma family name");
  check_status(GdipCloneFontFamily(fam, &fam2), Ok, "clone family");
  check(fam2 == fam, "clone returns the same family instance");
  check_status(GdipDeleteFontFamily(fam2), Ok, "delete cloned family");
  BOOL available = FALSE;
  check_status(GdipIsStyleAvailable(fam, FontStyleRegular, &available), Ok, "regular style query");
  check(available, "regular style is available");
  check_status(GdipIsStyleAvailable(fam, FontStyleBold | FontStyleItalic, &available), Ok, "bold italic style query");
  check(available, "bold italic style is available");
  UINT16 em = 0, asc = 0, desc = 0, spacing = 0;
  check_status(GdipGetEmHeight(fam, FontStyleRegular, &em), Ok, "em height");
  check_status(GdipGetCellAscent(fam, FontStyleRegular, &asc), Ok, "cell ascent");
  check_status(GdipGetCellDescent(fam, FontStyleRegular, &desc), Ok, "cell descent");
  check_status(GdipGetLineSpacing(fam, FontStyleRegular, &spacing), Ok, "line spacing");
  check(em > 0 && asc > 0 && desc > 0 && spacing > 0, "family metrics are nonzero");
  check_status(GdipGetGenericFontFamilySansSerif(&generic), Ok, "generic sans family");
  check(generic != NULL && generic != fam, "generic sans is a family");
  GdipDeleteFontFamily(generic); generic = NULL;
  check_status(GdipGetGenericFontFamilySerif(&generic), Ok, "generic serif family");
  GdipDeleteFontFamily(generic); generic = NULL;
  check_status(GdipGetGenericFontFamilyMonospace(&generic), Ok, "generic mono family");
  GdipDeleteFontFamily(generic); generic = NULL;

  GpFontCollection *collection = NULL;
  check_status(GdipNewInstalledFontCollection(&collection), Ok, "installed collection");
  INT fcount = 0, flist = 0;
  check_status(GdipGetFontCollectionFamilyCount(collection, &fcount), Ok, "collection count");
  check(fcount > 0, "installed collection has families");
  GpFontFamily *listed = NULL;
  check_status(GdipGetFontCollectionFamilyList(collection, 1, &listed, &flist), Ok, "collection list");
  check(flist == 1 && listed != NULL, "collection returns a family");

  /* ---- Font ---- */
  check_status(GdipCreateFont(fam, 24.0f, FontStyleRegular, UnitPixel, &font), Ok, "create font");
  REAL fsize = 0.0f;
  GpUnit funit = UnitWorld;
  INT fstyle = -1;
  check_status(GdipGetFontSize(font, &fsize), Ok, "font size");
  check(fsize == 24.0f, "font size stored");
  check_status(GdipGetFontUnit(font, &funit), Ok, "font unit");
  check(funit == UnitPixel, "font unit stored");
  check_status(GdipGetFontStyle(font, &fstyle), Ok, "font style");
  check(fstyle == FontStyleRegular, "font style stored");
  check_status(GdipGetFamily(font, &fam2), Ok, "get family from font");
  check(fam2 == fam, "font returns same family");
  GdipDeleteFontFamily(fam2); fam2 = NULL;
  REAL h1 = 0.0f;
  check_status(GdipGetFontHeightGivenDPI(font, 96.0f, &h1), Ok, "font height given dpi");
  check(h1 > 24.0f, "font height includes line spacing");
  check_status(GdipCloneFont(font, &font2), Ok, "clone font");
  GdipDeleteFont(font2); font2 = NULL;
  LOGFONTW lf;
  memset(&lf, 0, sizeof(lf));
  check_status(GdipCreateFontFromLogfontW(NULL, &lf, &font2), Ok, "create font from empty logfont uses fallback");
  if (font2) {
    memset(fname, 0, sizeof(fname));
    GpFontFamily *lfam = NULL;
    GdipGetFamily(font2, &lfam);
    GdipGetFamilyName(lfam, fname, 0);
    check(fname[0] != 0, "fallback LOGFONT font has a family name");
    GdipDeleteFontFamily(lfam);
    GdipDeleteFont(font2); font2 = NULL;
  }
  GpFont *pointfont = NULL;
  check_status(GdipCreateFont(fam, 18.0f, FontStyleBold, UnitPoint, &pointfont), Ok, "create point font");
  REAL ph96 = 0.0f;
  GdipGetFontHeightGivenDPI(pointfont, 96.0f, &ph96);
  check(ph96 > 24.0f, "point font height at 96 dpi");
  check_status(GdipCreateFont(fam, -1.0f, FontStyleRegular, UnitPixel, &font2), InvalidParameter, "negative font size refused");
  GdipDeleteFont(pointfont);

  /* ---- StringFormat ---- */
  check_status(GdipCreateStringFormat(0, LANG_NEUTRAL, &fmt), Ok, "create string format");
  INT sflags = -1, sn = 0, tabs_count = 0, range_count = 0;
  StringAlignment align = StringAlignmentCenter, line_align = StringAlignmentCenter;
  StringTrimming trim = StringTrimmingWord;
  StringDigitSubstitute digitsub = StringDigitSubstituteNone;
  LANGID langid = LANG_RUSSIAN;
  check_status(GdipGetStringFormatFlags(fmt, &sflags), Ok, "get format flags");
  check(sflags == 0, "fresh format flags are zero");
  check_status(GdipGetStringFormatAlign(fmt, &align), Ok, "get format align");
  check(align == StringAlignmentNear, "default align near");
  check_status(GdipGetStringFormatLineAlign(fmt, &line_align), Ok, "get format line align");
  check(line_align == StringAlignmentNear, "default line align near");
  check_status(GdipGetStringFormatTrimming(fmt, &trim), Ok, "get format trimming");
  check(trim == StringTrimmingCharacter, "default trimming character");
  check_status(GdipGetStringFormatHotkeyPrefix(fmt, &sn), Ok, "get format hotkey");
  check(sn == HotkeyPrefixNone, "default hotkey none");
  check_status(GdipGetStringFormatDigitSubstitution(fmt, &langid, &digitsub), Ok, "get digit substitution");
  check(langid == LANG_NEUTRAL && digitsub == StringDigitSubstituteUser, "default digit substitution");
  check_status(GdipSetStringFormatFlags(fmt, 0xdeadbeef), Ok, "set arbitrary format flags");
  check_status(GdipGetStringFormatFlags(fmt, &sflags), Ok, "get arbitrary format flags");
  check(sflags == (INT)0xdeadbeef, "format flags preserved");
  check_status(GdipSetStringFormatAlign(fmt, StringAlignmentCenter), Ok, "set format align");
  check_status(GdipGetStringFormatAlign(fmt, &align), Ok, "get format align");
  check(align == StringAlignmentCenter, "format align set");
  check_status(GdipSetStringFormatLineAlign(fmt, StringAlignmentFar), Ok, "set format line align");
  check_status(GdipSetStringFormatTrimming(fmt, StringTrimmingWord), Ok, "set format trimming");
  check_status(GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixShow), Ok, "set hotkey");
  check_status(GdipGetStringFormatHotkeyPrefix(fmt, &sn), Ok, "get hotkey");
  check(sn == HotkeyPrefixShow, "hotkey prefix set");
  check_status(GdipSetStringFormatDigitSubstitution(fmt, LANG_CHINESE, StringDigitSubstituteNational), Ok, "set digit substitution");
  check_status(GdipGetStringFormatDigitSubstitution(fmt, &langid, &digitsub), Ok, "get digit substitution");
  check(langid == LANG_CHINESE && digitsub == StringDigitSubstituteNational, "digit substitution set");
  check_status(GdipSetStringFormatFlags(fmt, 0), Ok, "format flags back to zero");
  REAL tabs[2] = { 5.0f, 12.0f }, got_tabs[2] = { 0.0f, 0.0f }, first_tab = -1.0f;
  check_status(GdipSetStringFormatTabStops(fmt, 3.0f, 2, tabs), Ok, "set tab stops");
  check_status(GdipGetStringFormatTabStopCount(fmt, &tabs_count), Ok, "tab stop count");
  check(tabs_count == 2, "two tab stops stored");
  check_status(GdipGetStringFormatTabStops(fmt, 2, &first_tab, got_tabs), Ok, "get tab stops");
  check(first_tab == 3.0f && got_tabs[0] == 5.0f && got_tabs[1] == 12.0f, "tab stops values");
  CharacterRange ranges_one[1] = { { 1, 2 } };
  check_status(GdipSetStringFormatMeasurableCharacterRanges(fmt, 1, ranges_one), Ok, "set measurable ranges");
  check_status(GdipGetStringFormatMeasurableCharacterRangeCount(fmt, &range_count), Ok, "range count");
  check(range_count == 1, "one measurable range");
  check_status(GdipCloneStringFormat(fmt, &fmt2), Ok, "clone string format");
  GdipDeleteStringFormat(fmt2); fmt2 = NULL;
  check_status(GdipStringFormatGetGenericTypographic(&typographic), Ok, "generic typographic");
  check_status(GdipStringFormatGetGenericDefault(&defaultfmt), Ok, "generic default");
  INT tflags = 0;
  GdipGetStringFormatFlags(typographic, &tflags);
  check(tflags == (StringFormatFlagsNoFitBlackBox | StringFormatFlagsLineLimit | StringFormatFlagsNoClip), "generic typographic flags");
  check(typographic != defaultfmt, "generic formats are distinct");
  GdipDeleteStringFormat(typographic);
  GdipDeleteStringFormat(defaultfmt);

  /* ---- bitmap graphics and text ---- */
  GpBitmap *bm = NULL;
  GpGraphics *g = NULL;
  GpSolidFill *brush = NULL;
  check_status(GdipCreateBitmapFromScan0(180, 80, 0, PixelFormat32bppARGB, NULL, &bm), Ok, "text test bitmap");
  check_status(GdipGetImageGraphicsContext((GpImage *)bm, &g), Ok, "text test graphics");
  check_status(GdipCreateSolidFill(0xFFFFFFFF, &brush), Ok, "text test brush");
  GdipGraphicsClear(g, 0xFF000000);

  RectF rc = { 0.0f, 0.0f, 200.0f, 60.0f };
  RectF bounds = { 0, 0, 0, 0 };
  INT chars = 0, lines = 0;
  check_status(GdipMeasureString(g, L"Hello", -1, font, &rc, fmt, &bounds, &chars, &lines), Ok, "MeasureString Hello");
  check(bounds.Width > 0.0f && bounds.Height > 0.0f, "measured text has size");
  check(chars == 5 && lines == 1, "measured text fits on one line");
  RectF rc_empty = { 0.0f, 0.0f, 0.0f, 0.0f };
  check_status(GdipMeasureString(g, L"Hello", -1, font, &rc_empty, NULL, &bounds, &chars, &lines), Ok, "MeasureString empty rect");
  check(bounds.Width > 0.0f && bounds.Height > 0.0f, "empty rect measures natural size");
  check_status(GdipMeasureString(g, L"AB\nCD", -1, font, &rc_empty, NULL, &bounds, &chars, &lines), Ok, "MeasureString newline");
  check(lines == 2 && chars == 5, "newline creates two lines and five characters");
  check_status(GdipMeasureString(NULL, L"Hello", 5, font, &rc, NULL, &bounds, &chars, &lines), InvalidParameter, "MeasureString NULL graphics");
  check_status(GdipMeasureString(g, NULL, 5, font, &rc, NULL, &bounds, &chars, &lines), InvalidParameter, "MeasureString NULL text");
  check_status(GdipMeasureString(g, L"Hello", 5, NULL, &rc, NULL, &bounds, &chars, &lines), InvalidParameter, "MeasureString NULL font");
  check_status(GdipMeasureString(g, L"Hello", 5, font, NULL, NULL, &bounds, &chars, &lines), InvalidParameter, "MeasureString NULL rect");
  check_status(GdipMeasureString(g, L"Hello", 5, font, &rc, NULL, NULL, &chars, &lines), InvalidParameter, "MeasureString NULL bounds");

  check_status(GdipDrawString(g, L"Hello", 5, font, &rc, fmt, brush), Ok, "DrawString Hello");
  int drawn = 0, leftdrawn = 0, rightdrawn = 0;
  for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, x, y, &c);
    if (c != 0xFF000000) ++drawn;
  }
  check(drawn > 20, "DrawString puts glyph pixels on the bitmap");
  check_status(GdipDrawString(NULL, L"Hello", 5, font, &rc, fmt, brush), InvalidParameter, "DrawString NULL graphics");
  check_status(GdipDrawString(g, NULL, 5, font, &rc, fmt, brush), InvalidParameter, "DrawString NULL text");
  check_status(GdipDrawString(g, L"Hello", 5, NULL, &rc, fmt, brush), InvalidParameter, "DrawString NULL font");
  check_status(GdipDrawString(g, L"Hello", 5, font, NULL, fmt, brush), InvalidParameter, "DrawString NULL rect");
  check_status(GdipDrawString(g, L"Hello", 5, font, &rc, fmt, NULL), InvalidParameter, "DrawString NULL brush");

  /* world translation moves the drawn text */
  GdipGraphicsClear(g, 0xFF000000);
  GdipResetWorldTransform(g);
  GdipTranslateWorldTransform(g, 60.0f, 0.0f, MatrixOrderAppend);
  check_status(GdipDrawString(g, L"Hello", 5, font, &rc, fmt, brush), Ok, "DrawString translated");
  for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, x, y, &c);
    if (c != 0xFF000000) { if (x < 30) ++leftdrawn; else if (x >= 60) ++rightdrawn; }
  }
  check(leftdrawn == 0 && rightdrawn > 10, "world translation moves text right");
  GdipResetWorldTransform(g);

  /* text rendering hint and save/restore */
  TextRenderingHint hint = TextRenderingHintClearTypeGridFit;
  check_status(GdipGetTextRenderingHint(g, &hint), Ok, "get default text hint");
  check(hint == TextRenderingHintSystemDefault, "default text hint is system default");
  check_status(GdipSetTextRenderingHint(g, TextRenderingHintAntiAliasGridFit), Ok, "set text hint");
  check_status(GdipGetTextRenderingHint(g, &hint), Ok, "get text hint");
  check(hint == TextRenderingHintAntiAliasGridFit, "text hint set");
  check_status(GdipSetTextRenderingHint(g, TextRenderingHintClearTypeGridFit + 1), InvalidParameter, "invalid text hint refused");
  GraphicsState gs = 0;
  GdipSaveGraphics(g, &gs);
  GdipSetTextRenderingHint(g, TextRenderingHintClearTypeGridFit);
  GdipRestoreGraphics(g, gs);
  GdipGetTextRenderingHint(g, &hint);
  check(hint == TextRenderingHintAntiAliasGridFit, "text hint restored by graphics state");

  /* TextRenderingHint actually changes the rendered pixels */
  {
    unsigned long long h_mono = 0, h_aa = 0, h_ct = 0;
    int mono_partial = 0, aa_partial = 0, ct_colored = 0, drawn_mono = 0, drawn_aa = 0, drawn_ct = 0;
    for (int pass = 0; pass < 3; ++pass) {
      const TextRenderingHint rh = pass == 0 ? TextRenderingHintSingleBitPerPixelGridFit :
                                   pass == 1 ? TextRenderingHintAntiAlias : TextRenderingHintClearTypeGridFit;
      GdipGraphicsClear(g, 0xFF000000);
      GdipSetTextRenderingHint(g, rh);
      check_status(GdipDrawString(g, L"Wg", 2, font, &rc, fmt, brush), Ok, "DrawString with text hint");
      for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
        ARGB c = 0;
        GdipBitmapGetPixel(bm, x, y, &c);
        const int r = (int)((c >> 16) & 255), gg = (int)((c >> 8) & 255), b = (int)(c & 255);
        const int any = c != 0xFF000000;
        if (any) {
          if (pass == 0) { ++drawn_mono; h_mono = h_mono * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u; if (c != 0xFFFFFFFF) ++mono_partial; }
          if (pass == 1) { ++drawn_aa; h_aa = h_aa * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u; if (c != 0xFFFFFFFF) ++aa_partial; }
          if (pass == 2) { ++drawn_ct; h_ct = h_ct * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u; if (r != gg || gg != b) ++ct_colored; }
        }
      }
    }
    check(drawn_mono > 10 && drawn_aa > 10 && drawn_ct > 10, "all text hints draw glyphs");
    check(mono_partial == 0, "single bit per pixel hint has no partial coverage");
    check(aa_partial > 0, "anti-alias hint has partial coverage");
    check(ct_colored > 0, "ClearType hint has subpixel colour");
    check(h_mono != h_aa && h_aa != h_ct && h_mono != h_ct, "text rendering hints produce different pixels");
    GdipSetTextRenderingHint(g, TextRenderingHintSystemDefault);
  }

  /* Right-to-left reading order aligns near to the right edge */
  {
    GdipSetStringFormatAlign(fmt, StringAlignmentNear);
    GdipSetStringFormatLineAlign(fmt, StringAlignmentNear);
    GdipSetStringFormatFlags(fmt, 0);
    GdipGraphicsClear(g, 0xFF000000);
    GdipDrawString(g, L"AB", 2, font, &rc, fmt, brush);
    int ltr_min = 999;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000 && x < ltr_min) ltr_min = x;
    }
    GdipSetStringFormatFlags(fmt, StringFormatFlagsDirectionRightToLeft);
    GdipGraphicsClear(g, 0xFF000000);
    check_status(GdipDrawString(g, L"AB", 2, font, &rc, fmt, brush), Ok, "DrawString right-to-left");
    int rtl_min = 999;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000 && x < rtl_min) rtl_min = x;
    }
    check(rtl_min > ltr_min + 30, "right-to-left moves text to the right edge");
    GdipSetStringFormatFlags(fmt, 0);
  }

  /* Vertical layout rotates glyphs and measures a tall column */
  {
    GdipSetStringFormatFlags(fmt, StringFormatFlagsDirectionVertical);
    RectF vrc = { 0.0f, 0.0f, 180.0f, 75.0f };
    RectF vb = { 0, 0, 0, 0 };
    INT vchars = 0, vlines = 0;
    check_status(GdipMeasureString(g, L"Hello", -1, font, &vrc, fmt, &vb, &vchars, &vlines), Ok, "MeasureString vertical");
    check(vchars == 5 && vlines == 1, "vertical text keeps five glyphs on one column");
    check(vb.Height > vb.Width, "vertical bounds are taller than wide");
    GdipGraphicsClear(g, 0xFF000000);
    check_status(GdipDrawString(g, L"Hello", -1, font, &vrc, fmt, brush), Ok, "DrawString vertical");
    int vx0 = 999, vy0 = 999, vx1 = -1, vy1 = -1;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) {
        if (x < vx0) vx0 = x;
        if (x > vx1) vx1 = x;
        if (y < vy0) vy0 = y;
        if (y > vy1) vy1 = y;
      }
    }
    check(vx1 >= vx0 && vy1 >= vy0 && (vy1 - vy0) > (vx1 - vx0), "vertical glyph pixels form a tall column");
    /* Rotated glyphs swap the width and height of the horizontal run. */
    RectF hrc2 = { 0.0f, 0.0f, 180.0f, 75.0f };
    GdipSetStringFormatFlags(fmt, 0);
    GdipGraphicsClear(g, 0xFF000000);
    GdipDrawString(g, L"Wg", 2, font, &hrc2, fmt, brush);
    int hx0 = 999, hy0 = 999, hx1 = -1, hy1 = -1;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) {
        if (x < hx0) hx0 = x;
        if (x > hx1) hx1 = x;
        if (y < hy0) hy0 = y;
        if (y > hy1) hy1 = y;
      }
    }
    GdipSetStringFormatFlags(fmt, StringFormatFlagsDirectionVertical);
    GdipGraphicsClear(g, 0xFF000000);
    GdipDrawString(g, L"Wg", 2, font, &hrc2, fmt, brush);
    int vvx0 = 999, vvy0 = 999, vvx1 = -1, vvy1 = -1;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) {
        if (x < vvx0) vvx0 = x;
        if (x > vvx1) vvx1 = x;
        if (y < vvy0) vvy0 = y;
        if (y > vvy1) vvy1 = y;
      }
    }
    check((hx1 - hx0) > (hy1 - hy0), "horizontal Wg is wider than tall");
    check((vvy1 - vvy0) > (vvx1 - vvx0), "vertical Wg is taller than wide (glyphs rotated)");
    /* DirectionRightToLeft changes vertical column order. */
    unsigned long long v_ltr = 0, v_rtl = 0;
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatFlags(fmt, StringFormatFlagsDirectionVertical);
    GdipDrawString(g, L"A\nB", -1, font, &vrc, fmt, brush);
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) v_ltr = v_ltr * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u;
    }
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatFlags(fmt, StringFormatFlagsDirectionVertical | StringFormatFlagsDirectionRightToLeft);
    GdipDrawString(g, L"A\nB", -1, font, &vrc, fmt, brush);
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) v_rtl = v_rtl * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u;
    }
    check(v_ltr != 0 && v_rtl != 0 && v_ltr != v_rtl, "vertical right-to-left reverses column order");
    GdipSetStringFormatFlags(fmt, 0);
  }

  /* Hotkey prefix hides the marker, shows an underline, and handles && */
  {
    RectF hrc = { 0, 0, 0, 0 }, hb = { 0, 0, 0, 0 };
    INT hc = 0, hl = 0;
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixNone);
    GdipMeasureString(g, L"&File", -1, font, &hrc, fmt, &hb, &hc, &hl);
    const REAL w_none = hb.Width;
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixHide);
    GdipMeasureString(g, L"&File", -1, font, &hrc, fmt, &hb, &hc, &hl);
    const REAL w_hide = hb.Width;
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixShow);
    GdipMeasureString(g, L"&File", -1, font, &hrc, fmt, &hb, &hc, &hl);
    const REAL w_show = hb.Width;
    check(w_hide < w_none, "hotkey marker is removed from measured width");
    check(w_show > w_hide - 0.01f && w_show < w_hide + 0.01f, "show and hide remove the same marker");
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixHide);
    GdipDrawString(g, L"A&B", -1, font, &rc, fmt, brush);
    int hide_drawn = 0;
    unsigned long long hide_hash = 0;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) { ++hide_drawn; hide_hash = hide_hash * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u; }
    }
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixShow);
    GdipDrawString(g, L"A&B", -1, font, &rc, fmt, brush);
    int show_drawn = 0;
    unsigned long long show_hash = 0;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) { ++show_drawn; show_hash = show_hash * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u; }
    }
    check(hide_drawn > 10 && show_drawn > hide_drawn, "show hotkey adds an underline");
    check(show_hash != hide_hash, "show and hide hotkey render differently");
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixHide);
    GdipDrawString(g, L"&&A", -1, font, &rc, fmt, brush);
    unsigned long long hh = 0;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) hh = hh * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u;
    }
    GdipGraphicsClear(g, 0xFF000000);
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixShow);
    GdipDrawString(g, L"&&A", -1, font, &rc, fmt, brush);
    unsigned long long sh = 0;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) sh = sh * 131u + (unsigned)c + (unsigned)x * 17u + (unsigned)y * 31u;
    }
    check(hh != 0 && hh == sh, "double ampersand prints one ampersand without underline");
    GdipSetStringFormatHotkeyPrefix(fmt, HotkeyPrefixNone);
  }

  /* Ellipsis trimming respects the layout rectangle */
  {
    RectF trc = { 0.0f, 0.0f, 60.0f, 60.0f };
    RectF tb = { 0, 0, 0, 0 };
    INT tc = 0, tl = 0;
    GdipSetStringFormatFlags(fmt, StringFormatFlagsNoWrap);
    GdipSetStringFormatTrimming(fmt, StringTrimmingEllipsisCharacter);
    check_status(GdipMeasureString(g, L"Hello world", -1, font, &trc, fmt, &tb, &tc, &tl), Ok, "MeasureString ellipsis character");
    check(tb.Width <= trc.Width + 0.01f, "ellipsis character fits the rectangle");
    check(tc > 0 && tc < 11, "ellipsis character trims characters");
    GdipGraphicsClear(g, 0xFF000000);
    check_status(GdipDrawString(g, L"Hello world", -1, font, &trc, fmt, brush), Ok, "DrawString ellipsis character");
    int ell_drawn = 0;
    for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
      ARGB c = 0; GdipBitmapGetPixel(bm, x, y, &c);
      if (c != 0xFF000000) { if (x < 62) ++ell_drawn; }
    }
    check(ell_drawn > 5, "ellipsis text draws inside the rectangle");
    RectF trc2 = { 0.0f, 0.0f, 95.0f, 60.0f };
    INT cc = 0, wc = 0;
    GdipSetStringFormatTrimming(fmt, StringTrimmingEllipsisCharacter);
    GdipMeasureString(g, L"Hello world", -1, font, &trc2, fmt, &tb, &cc, &tl);
    GdipSetStringFormatTrimming(fmt, StringTrimmingEllipsisWord);
    GdipMeasureString(g, L"Hello world", -1, font, &trc2, fmt, &tb, &wc, &tl);
    check(cc > 0 && wc > 0 && wc < cc, "ellipsis word trims at a word boundary");
    GdipSetStringFormatTrimming(fmt, StringTrimmingEllipsisPath);
    RectF prc = { 0.0f, 0.0f, 80.0f, 60.0f };
    INT pc = 0;
    check_status(GdipMeasureString(g, L"C:\\folder\\filename.txt", -1, font, &prc, fmt, &tb, &pc, &tl), Ok, "MeasureString ellipsis path");
    check(tb.Width <= prc.Width + 0.01f, "ellipsis path fits the rectangle");
    check(pc > 0 && pc < 21, "ellipsis path keeps prefix and suffix");
    GdipSetStringFormatFlags(fmt, 0);
    GdipSetStringFormatTrimming(fmt, StringTrimmingCharacter);
  }

  /* character ranges */
  GpRegion *range_region = NULL;
  GdipCreateRegion(&range_region);
  GdipSetEmpty(range_region);
  check_status(GdipMeasureCharacterRanges(g, L"Hello", 5, font, &rc, fmt, 1, &range_region), Ok, "MeasureCharacterRanges");
  BOOL empty = TRUE;
  GdipIsEmptyRegion(range_region, g, &empty);
  check(!empty, "character range region is not empty");
  GdipDeleteRegion(range_region);

  /* driver strings */
  GdipGraphicsClear(g, 0xFF000000);
  UINT16 dtext[2] = { 'H', 'i' };
  PointF positions[2] = { { 5.0f, 25.0f }, { 22.0f, 25.0f } };
  RectF dbounds = { 0, 0, 0, 0 };
  check_status(GdipMeasureDriverString(g, dtext, 2, font, positions, DriverStringOptionsCmapLookup | DriverStringOptionsRealizedAdvance, NULL, &dbounds), Ok, "MeasureDriverString");
  check(dbounds.Width > 0.0f && dbounds.Height > 0.0f && dbounds.Y < 25.0f, "driver string bounds are above the baseline");
  check_status(GdipDrawDriverString(g, dtext, 2, font, brush, positions, DriverStringOptionsCmapLookup | DriverStringOptionsRealizedAdvance, NULL), Ok, "DrawDriverString");
  drawn = 0;
  for (int y = 0; y < 80; ++y) for (int x = 0; x < 180; ++x) {
    ARGB c = 0;
    GdipBitmapGetPixel(bm, x, y, &c);
    if (c != 0xFF000000) ++drawn;
  }
  check(drawn > 10, "DrawDriverString draws glyph pixels");

  /* text outlines into a path */
  GpPath *text_path = NULL;
  check_status(GdipCreatePath(FillModeWinding, &text_path), Ok, "create text outline path");
  RectF path_rc = { 0.0f, 0.0f, 120.0f, 40.0f };
  check_status(GdipAddPathString(text_path, L"Hi", -1, fam, FontStyleRegular, 24.0f, &path_rc, NULL), Ok, "AddPathString");
  INT tpc = 0;
  GdipGetPointCount(text_path, &tpc);
  check(tpc > 4, "AddPathString adds glyph outline points");
  RectF pb = { 0, 0, 0, 0 };
  GdipGetPathWorldBounds(text_path, &pb, NULL, NULL);
  check(pb.Width > 0.0f && pb.Height > 0.0f, "text outline path has bounds");
  GdipDeletePath(text_path);
  GpRect path_rci = { 0, 0, 120, 40 };
  check_status(GdipCreatePath(FillModeAlternate, &text_path), Ok, "create integer text outline path");
  check_status(GdipAddPathStringI(text_path, L"Hi", -1, fam, FontStyleRegular, 24.0f, &path_rci, NULL), Ok, "AddPathStringI");
  tpc = 0;
  GdipGetPointCount(text_path, &tpc);
  check(tpc > 4, "AddPathStringI adds glyph outline points");
  GdipDeletePath(text_path);

  /* private font collections */
  GpFontCollection *priv = NULL;
  check_status(GdipNewPrivateFontCollection(&priv), Ok, "new private collection");
  INT pcount = -1;
  check_status(GdipGetFontCollectionFamilyCount(priv, &pcount), Ok, "private collection count");
  check(pcount == 0, "new private collection is empty");
  check_status(GdipPrivateAddMemoryFont(priv, NULL, 0), InvalidParameter, "private add refuses empty data");
  check_status(GdipDeletePrivateFontCollection(&priv), Ok, "delete private collection");
  check(priv == NULL, "private collection pointer cleared");

  GdipDeleteBrush(brush);
  GdipDeleteGraphics(g);
  GdipDisposeImage((GpImage *)bm);
  GdipDeleteStringFormat(fmt);
  GdipDeleteFont(font);
  GdipDeleteFontFamily(fam);
  GdiplusShutdown(token);
}

int main(void) {
  test_startup();
  test_bitmaps();
  test_brushes_and_pens();
  test_graphics_bitmap();
  test_graphics_hdc();
  test_images();
  test_matrix_path_region_transforms();
  test_fonts_and_text();
  printf("gdiplustest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
