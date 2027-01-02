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

/* Glide 2.x (glide2x.dll, over d3d9.dll -> d3d12.dll -> Dxgkrnl) on the real kernel: the library and its version, the
 * queried Voodoo2 hardware, a 640x480 window, a colour clear read back by grLfbReadRegion, a flat-coloured triangle, a
 * textured quad from a 2x2 RGB565 mipmap with grTexCombineFunction DECAL, the LFB lock, and a clean close. Built for
 * x86-64 (the 32-bit library exports the decorated stdcall names, so this test calls the 64-bit one by name); ends with
 * exit code 42 if every check passed. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int FxU32;
typedef unsigned short FxU16;
typedef unsigned char FxU8;
typedef int FxBool;
typedef float FxF32;

typedef struct { FxU32 sow, tow, oow; } GrTmuVertex;
typedef struct {
  float x, y, z, r, g, b, ooz, a, oow;
  struct { float sow, tow, oow; } tmuvtx[2];
} GrVertex;

typedef struct {
  FxU32 smallLod, largeLod, aspectRatio, format;
  void *data;
} GrTexInfo;

typedef int (*GrSstWinOpen_fn)(FxU32 hwnd, int resolution, int refresh, int colorFormat, int origin, int nColBuffers, int nAuxBuffers);
typedef void (*void0)(void);
typedef FxBool (*bool_hw_fn)(void *);
typedef void (*void_u32)(FxU32);
typedef void (*void4)(int, int, int, int, int);
typedef void (*void_comb)(int, int, int, int, int);
typedef void (*void_texcomb)(int, int);
typedef void (*void_texcomb2)(int, int, int, int, int, int, int);
typedef void (*void_texsource)(int, FxU32, FxU32, GrTexInfo *);
typedef void (*void_download)(int, FxU32, FxU32, GrTexInfo *);
typedef void (*void_clear)(FxU32, FxU32, FxU16);
typedef void (*void_triangle)(const GrVertex *, const GrVertex *, const GrVertex *);
typedef FxBool (*lfb_read)(int, FxU32, FxU32, FxU32, FxU32, FxU32, void *);
typedef void (*void_swap)(int);

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "glidetest: ok: %s\n" : "glidetest: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}

static void *sym(HMODULE dll, const char *name) {
  void *p = (void *)GetProcAddress(dll, name);
  if (!p) printf("glidetest: missing export %s\n", name);
  return p;
}
static int near565(unsigned short p, int r, int g, int b) {
  int rr = ((p >> 11) & 31) * 255 / 31, gg = ((p >> 5) & 63) * 255 / 63, bb = (p & 31) * 255 / 31;
  return rr >= r - 8 && rr <= r + 8 && gg >= g - 8 && gg <= g + 8 && bb >= b - 8 && bb <= b + 8;
}

int main(void) {
  HMODULE dll = LoadLibraryA("glide2x.dll");
  check(dll != NULL, "LoadLibrary glide2x.dll");
  if (!dll) return 1;
  void0 grGlideInit = (void0)sym(dll, "grGlideInit");
  void0 grGlideShutdown = (void0)sym(dll, "grGlideShutdown");
  void (*grGlideGetVersion)(char[80]) = (void (*)(char[80]))sym(dll, "grGlideGetVersion");
  bool_hw_fn grSstQueryBoards = (bool_hw_fn)sym(dll, "grSstQueryBoards");
  GrSstWinOpen_fn grSstWinOpen = (GrSstWinOpen_fn)sym(dll, "grSstWinOpen");
  void0 grSstWinClose = (void0)sym(dll, "grSstWinClose");
  void_clear grBufferClear = (void_clear)sym(dll, "grBufferClear");
  void_triangle grDrawTriangle = (void_triangle)sym(dll, "grDrawTriangle");
  lfb_read grLfbReadRegion = (lfb_read)sym(dll, "grLfbReadRegion");
  void_comb grColorCombine = (void_comb)sym(dll, "grColorCombine");
  void_comb grAlphaCombine = (void_comb)sym(dll, "grAlphaCombine");
  void_texcomb grTexCombineFunction = (void_texcomb)sym(dll, "grTexCombineFunction");
  void_texsource grTexSource = (void_texsource)sym(dll, "grTexSource");
  void_download grTexDownloadMipMap = (void_download)sym(dll, "grTexDownloadMipMap");
  void (*grTexFilterMode)(int, int, int) = (void (*)(int, int, int))sym(dll, "grTexFilterMode");
  void (*grTexClampMode)(int, int, int) = (void (*)(int, int, int))sym(dll, "grTexClampMode");
  void (*grColorMask)(int, int) = (void (*)(int, int))sym(dll, "grColorMask");
  void (*grClipWindow)(FxU32, FxU32, FxU32, FxU32) = (void (*)(FxU32, FxU32, FxU32, FxU32))sym(dll, "grClipWindow");
  void (*grFogMode)(int) = (void (*)(int))sym(dll, "grFogMode");
  int (*grLfbLock)(int, int, int, int, int, void *) = (int (*)(int, int, int, int, int, void *))sym(dll, "grLfbLock");
  int (*grLfbUnlock)(int, int) = (int (*)(int, int))sym(dll, "grLfbUnlock");
  void_swap grBufferSwap = (void_swap)sym(dll, "grBufferSwap");
  if (!grGlideInit || !grGlideGetVersion || !grSstWinOpen || !grSstWinClose || !grBufferClear || !grDrawTriangle || !grLfbReadRegion || !grColorCombine ||
      !grAlphaCombine || !grTexCombineFunction || !grTexSource || !grTexDownloadMipMap || !grTexFilterMode || !grTexClampMode || !grColorMask ||
      !grClipWindow || !grFogMode || !grBufferSwap || !grGlideShutdown) {
    return 1;
  }
  char version[80];
  memset(version, 0, sizeof version);
  grGlideInit();
  grGlideGetVersion(version);
  check(strncmp(version, "2.43", 4) == 0, "grGlideGetVersion 2.43");
  WNDCLASSW wc;
  memset(&wc, 0, sizeof wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = L"GlideTest";
  RegisterClassW(&wc);
  HWND window = CreateWindowExW(0, L"GlideTest", L"Glide test", WS_OVERLAPPEDWINDOW, 0, 0, 640, 480, NULL, NULL, wc.hInstance, NULL);
  check(window != NULL, "window");
  check(!grSstQueryBoards(NULL), "grSstQueryBoards refuses a NULL configuration");
  /* grSstQueryHardware needs the whole GrHwConfiguration; pass a generous buffer through the real structure's first words. */
  unsigned char hwbuf[512];
  memset(hwbuf, 0, sizeof hwbuf);
  int ok = ((bool_hw_fn)sym(dll, "grSstQueryHardware"))(hwbuf);
  check(ok && *(int *)hwbuf == 1, "grSstQueryHardware reports one Voodoo2 board");
  check(grSstWinOpen((FxU32)(UINT_PTR)window, 7 /* GR_RESOLUTION_640x480 */, 0 /* 60Hz */, 0, 0 /* upper left */, 2, 0), "grSstWinOpen 640x480");
  grFogMode(0);
  grColorMask(1, 1);
  grClipWindow(0, 0, 640, 480);
  grBufferClear(0x00FF0000u, 0xFF, 0);
  unsigned short pixel = 0;
  check(grLfbReadRegion(1 /* back buffer */, 10, 10, 1, 1, 2, &pixel) && near565(pixel, 255, 0, 0), "clear red reads back through grLfbReadRegion");
  /* Flat green triangle over the whole screen with the iterated colour. */
  grColorCombine(1 /* LOCAL */, 0 /* NONE */, 0 /* ITERATED */, 0 /* ITERATED */, 0);
  grAlphaCombine(1, 0, 0, 2 /* constant */, 0);
  GrVertex v[3];
  memset(v, 0, sizeof v);
  v[0].x = 0; v[0].y = 0; v[1].x = 640; v[1].y = 0; v[2].x = 320; v[2].y = 480;
  for (int i = 0; i < 3; ++i) { v[i].r = 0; v[i].g = 255; v[i].b = 0; v[i].a = 255; v[i].oow = 1.0f; v[i].ooz = 0; v[i].tmuvtx[0].oow = 1.0f; }
  grDrawTriangle(&v[0], &v[1], &v[2]);
  pixel = 0;
  check(grLfbReadRegion(1, 320, 100, 1, 1, 2, &pixel) && near565(pixel, 0, 255, 0), "triangle with GR_COMBINE_FUNCTION_LOCAL reads back green");
  /* 2x2 RGB565 texture: red, green / blue, white. */
  static unsigned short texels[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
  GrTexInfo info;
  memset(&info, 0, sizeof info);
  info.smallLod = 7;      /* GR_LOD_2 */
  info.largeLod = 7;
  info.aspectRatio = 3;      /* GR_ASPECT_1x1 */
  info.format = 0xA;      /* GR_TEXFMT_RGB_565 */
  info.data = texels;
  grTexDownloadMipMap(0, 0, 3 /* BOTH */, &info);
  grTexSource(0, 0, 3, &info);
  grTexClampMode(0, 0 /* clamp */, 0);
  grTexFilterMode(0, 0 /* point */, 0);
  grTexCombineFunction(0, 1 /* DECAL */);
  grColorCombine(3 /* SCALE_OTHER */, 8 /* ONE */, 0, 1 /* TEXTURE */, 0);
  grAlphaCombine(3, 8, 0, 2, 0);
  /* Textured full-screen quad with texture coordinates 0..256. */
  GrVertex q[4];
  memset(q, 0, sizeof q);
  float xs[4] = {0, 640, 0, 640}, ys[4] = {0, 0, 480, 480}, ss[4] = {0, 256, 0, 256}, ts[4] = {0, 0, 256, 256};
  for (int i = 0; i < 4; ++i) {
    q[i].x = xs[i]; q[i].y = ys[i]; q[i].r = 255; q[i].g = 255; q[i].b = 255; q[i].a = 255; q[i].oow = 1.0f;
    q[i].tmuvtx[0].sow = ss[i]; q[i].tmuvtx[0].tow = ts[i]; q[i].tmuvtx[0].oow = 1.0f;
  }
  grDrawTriangle(&q[0], &q[1], &q[3]);
  grDrawTriangle(&q[0], &q[3], &q[2]);
  pixel = 0;
  check(grLfbReadRegion(1, 80, 60, 1, 1, 2, &pixel) && near565(pixel, 255, 0, 0), "textured quad top-left texel is red");
  pixel = 0;
  check(grLfbReadRegion(1, 560, 60, 1, 1, 2, &pixel) && near565(pixel, 0, 255, 0), "textured quad top-right texel is green");
  pixel = 0;
  check(grLfbReadRegion(1, 80, 420, 1, 1, 2, &pixel) && near565(pixel, 0, 0, 255), "textured quad bottom-left texel is blue");
  /* The LFB lock's read snapshot. */
  unsigned char lfb[64];
  memset(lfb, 0, sizeof lfb);
  struct { FxU32 size; void *lfbPtr; FxU32 strideInBytes; FxU32 writeMode; FxU32 origin; } lfbInfo;
  memset(&lfbInfo, 0, sizeof lfbInfo);
  lfbInfo.size = sizeof lfbInfo;
  int locked = grLfbLock(0 /* read */, 1 /* back */, 0xFF /* ANY */, 0 /* upper left */, 0, &lfbInfo);
  check(locked, "grLfbLock read-only");
  if (locked) check(lfbInfo.lfbPtr != NULL && lfbInfo.writeMode == 0, "grLfbLock returns a 565 snapshot") ;
  if (locked) check(grLfbUnlock(0, 1), "grLfbUnlock");
  grBufferSwap(0);
  grSstWinClose();
  grGlideShutdown();
  FreeLibrary(dll);
  DestroyWindow(window);
  printf("glidetest: %d checks, %d failed\n", g_passed, g_failed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
