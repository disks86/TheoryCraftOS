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

/* Direct3D 9 (d3d9.dll: the fixed-function pipeline, a layer on d3d12.dll) on the real kernel: the Direct3D object and what it says of the adapter,
 * a device on a window, clears, vertices that are pixels and vertices that go through the matrices, vertex and index buffers, culling, the
 * primitive types, textures of several formats and the texture stages, blending, the alpha test, depth, state blocks, the program's own vertex and
 * pixel shaders (with each other and with the fixed-function stages), drawing into a texture,
 * Present and Reset. Built for both widths; ends with exit code 42 if every check passed.
 *   x86_64-w64-mingw32-gcc -O1 -o d3d9test.exe tests/windows/d3d9test.c -ld3d9 -luser32 */
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initguid.h>      /* (the interfaces' identifiers, defined here) */
#include <d3d9.h>
#include <d3d12.h>
#include "d3d9test_shaders.h"

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "d3d9test: ok: %s\n" : "d3d9test: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}

#define SIZE 64
static IDirect3D9 *g_d3d;
static IDirect3DDevice9 *g_device;
static DWORD g_pixels[SIZE * SIZE];

typedef struct { float x, y, z, rhw; DWORD colour; } ScreenVertex;                 /* D3DFVF_XYZRHW | D3DFVF_DIFFUSE */
typedef struct { float x, y, z, rhw; DWORD colour; float u, v; } ScreenTexVertex;   /* ... | D3DFVF_TEX1 */
typedef struct { float x, y, z; DWORD colour; } WorldVertex;                        /* D3DFVF_XYZ | D3DFVF_DIFFUSE */
#define FVF_SCREEN (D3DFVF_XYZRHW | D3DFVF_DIFFUSE)
#define FVF_SCREEN_TEX (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)
#define FVF_WORLD (D3DFVF_XYZ | D3DFVF_DIFFUSE)

/* The back buffer's pixels (X8R8G8B8: 0x00RRGGBB with whatever is in the top byte). */
static int read_back(void) {
  IDirect3DSurface9 *back = NULL;
  D3DLOCKED_RECT locked;
  int ok = 0;
  if (FAILED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || !back) return 0;
  if (SUCCEEDED(IDirect3DSurface9_LockRect(back, &locked, NULL, D3DLOCK_READONLY)) && locked.pBits) {
    for (int y = 0; y < SIZE; ++y) memcpy(g_pixels + y * SIZE, (const BYTE *)locked.pBits + (size_t)y * locked.Pitch, SIZE * 4);
    IDirect3DSurface9_UnlockRect(back);
    ok = 1;
  }
  IDirect3DSurface9_Release(back);
  return ok;
}
static DWORD pixel(int x, int y) { return g_pixels[y * SIZE + x] & 0x00FFFFFF; }
static int red(DWORD p) { return (int)((p >> 16) & 255); }
static int green(DWORD p) { return (int)((p >> 8) & 255); }
static int blue(DWORD p) { return (int)(p & 255); }
static void clear(DWORD colour) { IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, colour, 1.0f, 0); }
/* A rectangle of pixels in one colour, as two triangles of vertices that are pixels. */
static void screen_quad(float x0, float y0, float x1, float y1, float z, DWORD colour) {
  const ScreenVertex v[4] = {{x0, y0, z, 1, colour}, {x1, y0, z, 1, colour}, {x0, y1, z, 1, colour}, {x1, y1, z, 1, colour}};
  IDirect3DDevice9_SetFVF(g_device, FVF_SCREEN);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}
static void textured_quad(float x0, float y0, float x1, float y1, DWORD colour) {
  const ScreenTexVertex v[4] = {{x0, y0, 0.5f, 1, colour, 0, 0}, {x1, y0, 0.5f, 1, colour, 1, 0}, {x0, y1, 0.5f, 1, colour, 0, 1}, {x1, y1, 0.5f, 1, colour, 1, 1}};
  IDirect3DDevice9_SetFVF(g_device, FVF_SCREEN_TEX);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}

static void test_object(void) {
  g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
  check(g_d3d != NULL, "Direct3DCreate9");
  if (!g_d3d) return;
  D3DADAPTER_IDENTIFIER9 id;
  D3DDISPLAYMODE mode;
  D3DCAPS9 caps;
  memset(&id, 0, sizeof id);
  memset(&mode, 0, sizeof mode);
  memset(&caps, 0, sizeof caps);
  check(IDirect3D9_GetAdapterCount(g_d3d) == 1 && SUCCEEDED(IDirect3D9_GetAdapterIdentifier(g_d3d, 0, 0, &id)) && id.Description[0] != 0, "one adapter, with a description");
  check(SUCCEEDED(IDirect3D9_GetAdapterDisplayMode(g_d3d, 0, &mode)) && mode.Width >= 320 && mode.Height >= 200 && mode.Format == D3DFMT_X8R8G8B8, "the display mode");
  check(IDirect3D9_GetAdapterModeCount(g_d3d, 0, D3DFMT_X8R8G8B8) >= 1 && SUCCEEDED(IDirect3D9_EnumAdapterModes(g_d3d, 0, D3DFMT_X8R8G8B8, 0, &mode)), "the modes of the adapter");
  check(SUCCEEDED(IDirect3D9_GetDeviceCaps(g_d3d, 0, D3DDEVTYPE_HAL, &caps)) && caps.MaxSimultaneousTextures == 8 && caps.MaxTextureBlendStages == 8 && caps.MaxTextureWidth >= 2048 &&
        caps.VertexShaderVersion == D3DVS_VERSION(3, 0) && caps.PixelShaderVersion == D3DPS_VERSION(3, 0), "the caps: eight texture stages, shaders up to 3.0");
  check(IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8) == D3D_OK &&
        IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT1) == D3D_OK &&
        IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_DXT1) == D3DERR_NOTAVAILABLE &&
        IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_CUBETEXTURE, D3DFMT_A8R8G8B8) == D3D_OK &&
        IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_VOLUMETEXTURE, D3DFMT_DXT5) == D3DERR_NOTAVAILABLE &&
        IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, D3DFMT_D24S8) == D3D_OK,
        "CheckDeviceFormat: a plain format, a depth format, DXT1 textures (not targets), cube textures; no compressed volumes");
}

static HWND g_window;
static int make_device(void) {
  WNDCLASSW cls;
  memset(&cls, 0, sizeof cls);
  cls.lpfnWndProc = DefWindowProcW;
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpszClassName = L"d3d9test";
  RegisterClassW(&cls);
  g_window = CreateWindowExW(0, L"d3d9test", L"d3d9test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 30, 30, 200, 160, NULL, NULL, cls.hInstance, NULL);
  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof pp);
  pp.BackBufferWidth = pp.BackBufferHeight = SIZE;
  pp.BackBufferFormat = D3DFMT_X8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = g_window;
  pp.Windowed = TRUE;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D24S8;
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;      /* (read_back locks the back buffer) */
  const HRESULT hr = g_window ? IDirect3D9_CreateDevice(g_d3d, 0, D3DDEVTYPE_HAL, g_window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &g_device) : E_FAIL;
  check(g_window && hr == D3D_OK && g_device, "a window, and CreateDevice on it");
  if (!g_device) return 0;
  IDirect3D9 *parent = NULL;
  D3DVIEWPORT9 viewport;
  DWORD z = 0, cull = 0;
  memset(&viewport, 0, sizeof viewport);
  IDirect3DDevice9_GetDirect3D(g_device, &parent);
  IDirect3DDevice9_GetViewport(g_device, &viewport);
  IDirect3DDevice9_GetRenderState(g_device, D3DRS_ZENABLE, &z);
  IDirect3DDevice9_GetRenderState(g_device, D3DRS_CULLMODE, &cull);
  check(parent == g_d3d && viewport.Width == SIZE && viewport.Height == SIZE && viewport.MaxZ == 1.0f && z == D3DZB_TRUE && cull == D3DCULL_CCW,
        "the device's parent, its first viewport and render states");
  if (parent) IDirect3D9_Release(parent);
  IDirect3DVertexShader9 *shader = NULL;
  static const DWORD nothing[2] = {0xFFFE0101, 0x0000FFFF};
  check(IDirect3DDevice9_CreateVertexShader(g_device, nothing, &shader) == D3DERR_INVALIDCALL && shader == NULL && IDirect3DDevice9_SetVertexShader(g_device, NULL) == D3D_OK,
        "a vertex shader that writes no position cannot be made, and none can be set");
  /* (what the tests below do not want unless they say so: lighting is not there in any case) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  return 1;
}

static void test_clear_and_pixels(void) {
  check(IDirect3DDevice9_BeginScene(g_device) == D3D_OK && IDirect3DDevice9_BeginScene(g_device) == D3DERR_INVALIDCALL, "BeginScene, once");
  clear(0xFFFF0000);
  check(read_back() && pixel(0, 0) == 0xFF0000 && pixel(63, 63) == 0xFF0000, "Clear, and the back buffer locked to read it");
  /* vertices that are pixels: a rectangle from (16, 16) to (48, 48) covers exactly the pixels 16 .. 47 */
  clear(0xFF000000);
  screen_quad(16, 16, 48, 48, 0.5f, 0xFF00FF00);
  read_back();
  check(pixel(16, 16) == 0x00FF00 && pixel(47, 47) == 0x00FF00 && pixel(32, 32) == 0x00FF00, "a rectangle of pixel positions is filled");
  check(pixel(15, 16) == 0 && pixel(16, 15) == 0 && pixel(48, 47) == 0 && pixel(47, 48) == 0, "... to its edges and no further (Direct3D 9's pixel centres)");
  /* a triangle with a colour a corner */
  const ScreenVertex triangle[3] = {{32, 4, 0.5f, 1, 0xFFFF0000}, {60, 60, 0.5f, 1, 0xFF00FF00}, {4, 60, 0.5f, 1, 0xFF0000FF}};
  clear(0xFF000000);
  IDirect3DDevice9_SetFVF(g_device, FVF_SCREEN);
  check(IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, 1, triangle, sizeof triangle[0]) == D3D_OK, "DrawPrimitiveUP");
  read_back();
  check(red(pixel(32, 12)) > 150 && green(pixel(52, 56)) > 150 && blue(pixel(12, 56)) > 150 && pixel(2, 2) == 0, "a triangle with a colour a corner, shaded between them");
  check(IDirect3DDevice9_EndScene(g_device) == D3D_OK, "EndScene");
}

static void test_transforms(void) {
  /* vertices that go through the matrices: a triangle around the origin, then moved to the right by the world matrix */
  const WorldVertex v[3] = {{0.0f, 0.5f, 0.5f, 0xFFFFFFFF}, {0.5f, -0.5f, 0.5f, 0xFFFFFFFF}, {-0.5f, -0.5f, 0.5f, 0xFFFFFFFF}};
  D3DMATRIX world;
  memset(&world, 0, sizeof world);
  world.m[0][0] = world.m[1][1] = world.m[2][2] = world.m[3][3] = 1.0f;
  clear(0xFF000000);
  IDirect3DDevice9_SetFVF(g_device, FVF_WORLD);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, 1, v, sizeof v[0]);
  read_back();
  check(pixel(32, 36) == 0xFFFFFF && pixel(6, 36) == 0 && pixel(58, 36) == 0 && pixel(32, 8) == 0, "a triangle through identity matrices is in the middle");
  world.m[3][0] = 0.5f;      /* (the translation is the fourth row) */
  clear(0xFF000000);
  IDirect3DDevice9_SetTransform(g_device, D3DTS_WORLD, &world);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, 1, v, sizeof v[0]);
  read_back();
  check(pixel(48, 36) == 0xFFFFFF && pixel(24, 36) == 0, "the world matrix moves it to the right");
  D3DMATRIX got;
  memset(&got, 0, sizeof got);
  IDirect3DDevice9_GetTransform(g_device, D3DTS_WORLD, &got);
  check(got.m[3][0] == 0.5f && got.m[0][0] == 1.0f, "GetTransform gives the matrix back");
  world.m[3][0] = 0.0f;
  IDirect3DDevice9_SetTransform(g_device, D3DTS_WORLD, &world);
}

static void test_buffers_and_culling(void) {
  /* four corners of a square in a vertex buffer, two triangles by an index buffer: both wound clockwise as the screen shows them */
  const WorldVertex corners[4] = {{-0.5f, 0.5f, 0.5f, 0xFF0000FF}, {0.5f, 0.5f, 0.5f, 0xFF0000FF}, {0.5f, -0.5f, 0.5f, 0xFF0000FF}, {-0.5f, -0.5f, 0.5f, 0xFF0000FF}};
  const WORD clockwise[6] = {0, 1, 2, 0, 2, 3}, counter[6] = {0, 2, 1, 0, 3, 2};
  IDirect3DVertexBuffer9 *vb = NULL;
  IDirect3DIndexBuffer9 *ib = NULL;
  void *memory = NULL;
  HRESULT hr = IDirect3DDevice9_CreateVertexBuffer(g_device, sizeof corners, 0, FVF_WORLD, D3DPOOL_MANAGED, &vb, NULL);
  if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateIndexBuffer(g_device, sizeof clockwise, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, NULL);
  if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &memory, 0))) { memcpy(memory, corners, sizeof corners); IDirect3DVertexBuffer9_Unlock(vb); }
  if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &memory, 0))) { memcpy(memory, clockwise, sizeof clockwise); IDirect3DIndexBuffer9_Unlock(ib); }
  D3DVERTEXBUFFER_DESC desc;
  memset(&desc, 0, sizeof desc);
  if (vb) IDirect3DVertexBuffer9_GetDesc(vb, &desc);
  check(SUCCEEDED(hr) && vb && ib && desc.Size == sizeof corners && desc.FVF == FVF_WORLD, "a vertex buffer and an index buffer, filled through Lock");
  if (FAILED(hr)) return;
  IDirect3DDevice9_SetFVF(g_device, FVF_WORLD);
  IDirect3DDevice9_SetStreamSource(g_device, 0, vb, 0, sizeof corners[0]);
  IDirect3DDevice9_SetIndices(g_device, ib);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
  clear(0xFF000000);
  check(IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2) == D3D_OK, "DrawIndexedPrimitive");
  read_back();
  check(pixel(20, 20) == 0x0000FF && pixel(44, 44) == 0x0000FF && pixel(8, 8) == 0, "two clockwise triangles make a square (counter-clockwise ones are what is culled)");
  if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &memory, 0))) { memcpy(memory, counter, sizeof counter); IDirect3DIndexBuffer9_Unlock(ib); }
  clear(0xFF000000);
  IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
  read_back();
  check(pixel(32, 32) == 0, "the same square wound the other way is culled");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CW);
  IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
  read_back();
  check(pixel(32, 32) == 0x0000FF, "... and drawn when clockwise is what is culled");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  /* the other primitive types, from the vertex buffer: a fan of the four corners, and a strip */
  clear(0xFF000000);
  check(IDirect3DDevice9_DrawPrimitive(g_device, D3DPT_TRIANGLEFAN, 0, 2) == D3D_OK, "DrawPrimitive of a triangle fan");
  read_back();
  check(pixel(20, 20) == 0x0000FF && pixel(44, 44) == 0x0000FF && pixel(20, 44) == 0x0000FF && pixel(44, 20) == 0x0000FF, "the fan of four corners is the square");
  IDirect3DVertexBuffer9 *bound = NULL;
  UINT offset = 9, stride = 0;
  IDirect3DDevice9_GetStreamSource(g_device, 0, &bound, &offset, &stride);
  check(bound == vb && offset == 0 && stride == sizeof corners[0], "GetStreamSource gives back what is set");
  if (bound) IDirect3DVertexBuffer9_Release(bound);
  IDirect3DDevice9_SetStreamSource(g_device, 0, NULL, 0, 0);
  IDirect3DDevice9_SetIndices(g_device, NULL);
  check(IDirect3DIndexBuffer9_Release(ib) == 0 && IDirect3DVertexBuffer9_Release(vb) == 0, "the buffers are gone with their last references");
}

static IDirect3DTexture9 *make_texture(D3DFORMAT format, const void *pixels, UINT bytes_a_pixel) {
  IDirect3DTexture9 *texture = NULL;
  D3DLOCKED_RECT locked;
  if (FAILED(IDirect3DDevice9_CreateTexture(g_device, 2, 2, 1, 0, format, D3DPOOL_MANAGED, &texture, NULL)) || !texture) return NULL;
  if (SUCCEEDED(IDirect3DTexture9_LockRect(texture, 0, &locked, NULL, 0)) && locked.pBits) {
    for (UINT y = 0; y < 2; ++y) memcpy((BYTE *)locked.pBits + (size_t)y * locked.Pitch, (const BYTE *)pixels + y * 2 * bytes_a_pixel, 2 * bytes_a_pixel);
    IDirect3DTexture9_UnlockRect(texture, 0);
  }
  return texture;
}

static void test_textures(void) {
  /* 2 x 2: red, green / blue, white with no alpha */
  const DWORD texels[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0x00FFFFFF};
  IDirect3DTexture9 *texture = make_texture(D3DFMT_A8R8G8B8, texels, 4);
  D3DSURFACE_DESC desc;
  memset(&desc, 0, sizeof desc);
  if (texture) IDirect3DTexture9_GetLevelDesc(texture, 0, &desc);
  check(texture && desc.Width == 2 && desc.Height == 2 && desc.Format == D3DFMT_A8R8G8B8 && IDirect3DTexture9_GetLevelCount(texture) == 1, "a texture of 2 x 2, filled through LockRect");
  if (!texture) return;
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)texture);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  if (!(pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF))
    printf("d3d9test: (the four corners are %06lx %06lx %06lx %06lx)\n", (unsigned long)pixel(8, 8), (unsigned long)pixel(56, 8), (unsigned long)pixel(8, 56), (unsigned long)pixel(56, 56));
  check(pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF, "the texture's four texels on a rectangle (point sampling)");
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFF808080);
  read_back();
  check(red(pixel(8, 8)) > 120 && red(pixel(8, 8)) < 136 && green(pixel(8, 8)) == 0, "the first stage's default: the texture times the vertex colour");
  /* the stage's operations: the vertex colour alone, then the two added */
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFF808080);
  read_back();
  check(red(pixel(8, 8)) > 120 && red(pixel(8, 8)) < 136 && green(pixel(8, 8)) > 120, "SELECTARG2: the vertex colour alone");
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_ADD);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFF404040);
  read_back();
  check(red(pixel(8, 8)) == 255 && green(pixel(8, 8)) > 56 && green(pixel(8, 8)) < 72, "ADD: the texture plus the vertex colour");
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  /* the alpha test: the white texel has no alpha */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x80);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  check(pixel(8, 8) == 0xFF0000 && pixel(56, 56) == 0, "the alpha test leaves out the texel that has no alpha");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
  /* blending by the texture's alpha, over white */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHABLENDENABLE, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  check(pixel(8, 8) == 0xFF0000 && pixel(56, 56) == 0, "blending by the source's alpha: the texel with none leaves what was there");
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x80FFFFFF);
  read_back();
  check(red(pixel(32, 32)) > 120 && red(pixel(32, 32)) < 136, "... and half of white over black is grey (no texture: the vertex colour's alpha)");
  /* the back buffer is X8R8G8B8: its alpha is 1 to blending, whatever a clear wrote (Wine's ddraw visual alpha_test) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_DESTALPHA);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_DESTBLEND, D3DBLEND_INVDESTALPHA);
  clear(0x00FF0000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x400000FF);
  read_back();
  check(pixel(32, 32) == 0x0000FF, "DESTALPHA and INVDESTALPHA on a target without alpha are ONE and ZERO");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHABLENDENABLE, FALSE);
  IDirect3DBaseTexture9 *bound = (IDirect3DBaseTexture9 *)1;
  IDirect3DDevice9_GetTexture(g_device, 0, &bound);
  check(bound == NULL && IDirect3DTexture9_Release(texture) == 0, "the texture is unset, and gone with its last reference");

  /* formats that are kept as 32 bits: 5-6-5, and alpha alone */
  const WORD packed[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
  IDirect3DTexture9 *small = make_texture(D3DFMT_R5G6B5, packed, 2);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)small);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  check(small && pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF, "a texture of 16 bits a pixel (R5G6B5)");
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  if (small) IDirect3DTexture9_Release(small);
}

static void test_depth(void) {
  clear(0xFF000000);
  screen_quad(8, 8, 56, 56, 0.2f, 0xFFFF0000);
  screen_quad(8, 8, 56, 56, 0.8f, 0xFF00FF00);
  read_back();
  check(pixel(32, 32) == 0xFF0000, "the depth test: the nearer red rectangle stays in front of the green one drawn after it");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_FALSE);
  screen_quad(8, 8, 56, 56, 0.8f, 0xFF00FF00);
  read_back();
  check(pixel(32, 32) == 0x00FF00, "without the depth test the green one is drawn over it");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
  /* a scissor rectangle */
  const RECT left = {0, 0, 32, SIZE};
  clear(0xFF000000);
  IDirect3DDevice9_SetScissorRect(g_device, &left);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SCISSORTESTENABLE, TRUE);
  screen_quad(0, 0, 64, 64, 0.5f, 0xFF0000FF);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SCISSORTESTENABLE, FALSE);
  read_back();
  check(pixel(8, 32) == 0x0000FF && pixel(56, 32) == 0, "a scissor rectangle keeps the draw to the left half");
}

static void test_state_blocks(void) {
  IDirect3DStateBlock9 *block = NULL;
  DWORD value = 0;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_DESTCOLOR);
  check(IDirect3DDevice9_CreateStateBlock(g_device, D3DSBT_ALL, &block) == D3D_OK && block, "CreateStateBlock");
  if (!block) return;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_ZERO);
  IDirect3DDevice9_SetFVF(g_device, FVF_WORLD);
  check(IDirect3DStateBlock9_Apply(block) == D3D_OK && SUCCEEDED(IDirect3DDevice9_GetRenderState(g_device, D3DRS_SRCBLEND, &value)) && value == D3DBLEND_DESTCOLOR,
        "applying the block sets a render state back");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_SRCCOLOR);
  IDirect3DStateBlock9_Capture(block);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_ONE);
  IDirect3DStateBlock9_Apply(block);
  IDirect3DDevice9_GetRenderState(g_device, D3DRS_SRCBLEND, &value);
  check(value == D3DBLEND_SRCCOLOR, "Capture takes what is set now");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_ONE);
  check(IDirect3DStateBlock9_Release(block) == 0, "the block is gone with its last reference");
}

/* ---- the program's own shaders (compiled ahead from tests/data/d3d9: d3d9test_shaders.h) --------------------------------------------------------------- */

typedef struct { float x, y, z; DWORD colour; float u, v; } ShaderVertex;      /* D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1 */
#define FVF_SHADER (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)
static int near_colour(DWORD p, int r, int g, int b) {
  const int ok = red(p) >= r - 3 && red(p) <= r + 3 && green(p) >= g - 3 && green(p) <= g + 3 && blue(p) >= b - 3 && blue(p) <= b + 3;
  if (!ok) printf("d3d9test: (a pixel is %06lx, wanted about %02x%02x%02x)\n", (unsigned long)p, r, g, b);
  return ok;
}
/* The whole of clip space as two triangles, texture coordinates from the top left. */
static void shader_quad(DWORD colour) {
  const ShaderVertex v[4] = {{-1, 1, 0.5f, colour, 0, 0}, {1, 1, 0.5f, colour, 1, 0}, {-1, -1, 0.5f, colour, 0, 1}, {1, -1, 0.5f, colour, 1, 1}};
  IDirect3DDevice9_SetFVF(g_device, FVF_SHADER);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}
/* vs_basic's constants: the matrix (a column a register) that halves x, and k. */
static void basic_constants(float kx, float ky, float kz, float kw) {
  const float c[5][4] = {{0.5f, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}, {kx, ky, kz, kw}};
  IDirect3DDevice9_SetVertexShaderConstantF(g_device, 0, &c[0][0], 5);
}
static void test_shaders(void) {
  D3DCAPS9 caps;
  memset(&caps, 0, sizeof caps);
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  check(caps.VertexShaderVersion >= D3DVS_VERSION(2, 0) && caps.PixelShaderVersion >= D3DPS_VERSION(2, 0) && caps.MaxVertexShaderConst >= 256, "the caps have vertex and pixel shaders");

  IDirect3DVertexShader9 *vs = NULL, *vs11 = NULL, *vs30 = NULL, *wrong_vs = (IDirect3DVertexShader9 *)1;
  IDirect3DPixelShader9 *ps_math = NULL, *ps_math30 = NULL, *ps_tex = NULL, *wrong_ps = (IDirect3DPixelShader9 *)1;
  check(IDirect3DDevice9_CreateVertexShader(g_device, g_vs_basic_vs_2_0, &vs) == D3D_OK && vs, "CreateVertexShader (vs_2_0)");
  check(IDirect3DDevice9_CreateVertexShader(g_device, g_vs_basic_vs_1_1, &vs11) == D3D_OK && vs11 &&
        IDirect3DDevice9_CreateVertexShader(g_device, g_vs_basic_vs_3_0, &vs30) == D3D_OK && vs30, "... and vs_1_1 and vs_3_0");
  check(IDirect3DDevice9_CreatePixelShader(g_device, g_ps_math_ps_2_0, &ps_math) == D3D_OK && ps_math &&
        IDirect3DDevice9_CreatePixelShader(g_device, g_ps_math_ps_3_0, &ps_math30) == D3D_OK && ps_math30 &&
        IDirect3DDevice9_CreatePixelShader(g_device, g_ps_tex_ps_2_0, &ps_tex) == D3D_OK && ps_tex, "CreatePixelShader (ps_2_0, ps_3_0, one that samples)");
  if (!vs || !vs11 || !vs30 || !ps_math || !ps_math30 || !ps_tex) return;
  /* ps_1_1: tex t0; texm3x3pad t1, t0; texm3x3pad t2, t0; an instruction code that is not there (0x4B) */
  static const DWORD bump[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000049, 0xB00F0001, 0xB0E40000, 0x00000049, 0xB00F0002, 0xB0E40000, 0x0000004B, 0xB00F0003, 0xB0E40000,
                               0x0000FFFF};
  check(FAILED(IDirect3DDevice9_CreateVertexShader(g_device, g_ps_math_ps_2_0, &wrong_vs)) && wrong_vs == NULL &&
        FAILED(IDirect3DDevice9_CreatePixelShader(g_device, g_vs_basic_vs_2_0, &wrong_ps)) && wrong_ps == NULL &&
        FAILED(IDirect3DDevice9_CreatePixelShader(g_device, bump, &wrong_ps)) && FAILED(IDirect3DDevice9_CreateVertexShader(g_device, NULL, &wrong_vs)),
        "a shader of the other stage, one with an instruction that is not there and no shader at all are refused");
  DWORD code[256];
  UINT size = 0;
  IDirect3DDevice9 *owner = NULL;
  check(IDirect3DVertexShader9_GetFunction(vs, NULL, &size) == D3D_OK && size == sizeof g_vs_basic_vs_2_0 && size <= sizeof code &&
        IDirect3DVertexShader9_GetFunction(vs, code, &size) == D3D_OK && memcmp(code, g_vs_basic_vs_2_0, size) == 0 &&
        IDirect3DVertexShader9_GetDevice(vs, &owner) == D3D_OK && owner == g_device, "GetFunction gives the shader's tokens back, GetDevice the device");
  if (owner) IDirect3DDevice9_Release(owner);

  /* constants are kept whatever is set */
  const float k[2][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}};
  float got[2][4];
  const BOOL flags[2] = {TRUE, FALSE};
  BOOL got_flags[2] = {FALSE, TRUE};
  const int counts[4] = {3, 0, 1, 0};
  int got_counts[4] = {0, 0, 0, 0};
  memset(got, 0, sizeof got);
  check(IDirect3DDevice9_SetVertexShaderConstantF(g_device, 254, &k[0][0], 2) == D3D_OK && IDirect3DDevice9_GetVertexShaderConstantF(g_device, 254, &got[0][0], 2) == D3D_OK &&
        memcmp(k, got, sizeof k) == 0 && FAILED(IDirect3DDevice9_SetVertexShaderConstantF(g_device, 255, &k[0][0], 2)), "the vertex shader's 256 float constants");
  memset(got, 0, sizeof got);
  check(IDirect3DDevice9_SetPixelShaderConstantF(g_device, 30, &k[0][0], 2) == D3D_OK && IDirect3DDevice9_GetPixelShaderConstantF(g_device, 30, &got[0][0], 2) == D3D_OK &&
        memcmp(k, got, sizeof k) == 0, "the pixel shader's float constants");
  check(IDirect3DDevice9_SetVertexShaderConstantB(g_device, 3, flags, 2) == D3D_OK && IDirect3DDevice9_GetVertexShaderConstantB(g_device, 3, got_flags, 2) == D3D_OK &&
        got_flags[0] && !got_flags[1] && IDirect3DDevice9_SetPixelShaderConstantI(g_device, 1, counts, 1) == D3D_OK &&
        IDirect3DDevice9_GetPixelShaderConstantI(g_device, 1, got_counts, 1) == D3D_OK && got_counts[0] == 3 && got_counts[2] == 1, "bool and integer constants");

  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  /* the vertex shader with the fixed-function pixel stage: x halved, the colour scaled and biased */
  IDirect3DVertexShader9 *set = NULL;
  check(IDirect3DDevice9_SetVertexShader(g_device, vs) == D3D_OK && IDirect3DDevice9_GetVertexShader(g_device, &set) == D3D_OK && set == vs, "SetVertexShader, GetVertexShader");
  if (set) IDirect3DVertexShader9_Release(set);
  basic_constants(1.0f, 0.5f, 0.0f, 0.25f);
  clear(0xFF000000);
  shader_quad(0xFF808080);
  read_back();
  check(near_colour(pixel(32, 32), 191, 128, 64) && pixel(6, 32) == 0 && pixel(58, 32) == 0 && near_colour(pixel(20, 4), 191, 128, 64) && near_colour(pixel(44, 60), 191, 128, 64),
        "a vertex shader moves the vertices and works out their colour (the pixels by the fixed-function stage)");
  IDirect3DDevice9_SetVertexShader(g_device, vs11);
  clear(0xFF000000);
  shader_quad(0xFF808080);
  read_back();
  check(near_colour(pixel(32, 32), 191, 128, 64) && pixel(6, 32) == 0, "... and the same shader as vs_1_1");

  /* the same from a vertex buffer through a declaration, drawn by indices */
  static const D3DVERTEXELEMENT9 elements[4] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0}, {0, 12, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                                                {0, 16, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
  const ShaderVertex corners[4] = {{-1, 1, 0.5f, 0xFFFFFFFF, 0, 0}, {1, 1, 0.5f, 0xFFFFFFFF, 1, 0}, {-1, -1, 0.5f, 0xFFFFFFFF, 0, 1}, {1, -1, 0.5f, 0xFFFFFFFF, 1, 1}};
  const WORD order[6] = {0, 1, 2, 2, 1, 3};
  IDirect3DVertexDeclaration9 *declaration = NULL;
  IDirect3DVertexBuffer9 *vb = NULL;
  IDirect3DIndexBuffer9 *ib = NULL;
  void *memory = NULL;
  IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &declaration);
  IDirect3DDevice9_CreateVertexBuffer(g_device, sizeof corners, 0, 0, D3DPOOL_MANAGED, &vb, NULL);
  IDirect3DDevice9_CreateIndexBuffer(g_device, sizeof order, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, NULL);
  if (vb && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &memory, 0))) { memcpy(memory, corners, sizeof corners); IDirect3DVertexBuffer9_Unlock(vb); }
  if (ib && SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &memory, 0))) { memcpy(memory, order, sizeof order); IDirect3DIndexBuffer9_Unlock(ib); }
  if (declaration && vb && ib) {
    /* ... with a pixel shader: its constants follow the vertex shader's in what a draw is given, and it takes one branch or the other by one */
    const float one[4] = {1, 0, 0, 0}, none[4] = {0, 0, 0, 0}, weights[4] = {0, 0, 0, 0};
    IDirect3DDevice9_SetVertexShader(g_device, vs);
    IDirect3DDevice9_SetPixelShader(g_device, (IDirect3DPixelShader9 *)ps_math);
    IDirect3DDevice9_SetVertexDeclaration(g_device, declaration);
    IDirect3DDevice9_SetStreamSource(g_device, 0, vb, 0, sizeof corners[0]);
    IDirect3DDevice9_SetIndices(g_device, ib);
    basic_constants(0.5f, 0.5f, 0.0f, 0.25f);      /* (white becomes 0.75 0.75 0.25) */
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, one, 1);
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 1, weights, 1);
    clear(0xFF000000);
    const HRESULT drawn = IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
    read_back();
    check(drawn == D3D_OK && near_colour(pixel(32, 32), 255, 255, 128) && pixel(6, 32) == 0, "a vertex and a pixel shader, from a vertex buffer through a declaration: twice the colour");
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, none, 1);
    clear(0xFF000000);
    IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
    read_back();
    check(near_colour(pixel(32, 32), 64, 191, 191), "a constant of the pixel shader's takes its other branch: red and blue change places");
    /* Shader Model 3: outputs and inputs by what they are */
    IDirect3DDevice9_SetVertexShader(g_device, vs30);
    IDirect3DDevice9_SetPixelShader(g_device, ps_math30);
    clear(0xFF000000);
    IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
    read_back();
    check(near_colour(pixel(32, 32), 64, 191, 191) && pixel(6, 32) == 0, "the same two as vs_3_0 and ps_3_0");
  } else check(0, "a declaration, a vertex buffer and an index buffer for the shaders");

  /* a pixel shader that samples: the vertex shader doubles the texture coordinates, so the 2 x 2 texture is there four times */
  const DWORD texels[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0x00FFFFFF};
  const float tint[4] = {1, 1, 1, 1}, half[4] = {0.5f, 1, 1, 1};
  IDirect3DTexture9 *texture = make_texture(D3DFMT_A8R8G8B8, texels, 4);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)texture);
  IDirect3DDevice9_SetVertexShader(g_device, vs);
  IDirect3DDevice9_SetPixelShader(g_device, ps_tex);
  const float all[5][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}};      /* (the colour stays white; the coordinates are doubled and moved by one) */
  IDirect3DDevice9_SetVertexShaderConstantF(g_device, 0, &all[0][0], 5);
  IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, tint, 1);
  clear(0xFF202020);
  shader_quad(0xFFFFFFFF);
  read_back();
  check(texture && pixel(8, 8) == 0xFF0000 && pixel(24, 8) == 0x00FF00 && pixel(40, 8) == 0xFF0000 && pixel(8, 24) == 0x0000FF && pixel(40, 56) == 0x0000FF,
        "a pixel shader samples the texture, at coordinates the vertex shader made");
  check(pixel(24, 24) == 0x202020 && pixel(56, 56) == 0x202020, "... and leaves a pixel out (texkill)");
  /* the fixed-function vertex stage with the pixel shader: vertices that are pixels already */
  IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, half, 1);
  clear(0xFF202020);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);      /* (XYZRHW: the vertex shader that is set is passed by) */
  read_back();
  check(near_colour(pixel(8, 8), 128, 0, 0) && near_colour(pixel(56, 8), 0, 255, 0) && near_colour(pixel(8, 56), 0, 0, 255) && pixel(56, 56) == 0x202020,
        "a pixel shader after the fixed-function vertex stage, with its constant as the tint");

  /* pixel shaders 1.x, written as tokens: stage 0's texture times the vertex colour; in 1.4 the texture times a constant, less the colour */
  static const DWORD ps11[] = {0xFFFF0101, 0x00000042, 0xB00F0000,                              /* ps_1_1; tex t0 */
                               0x00000005, 0x800F0000, 0xB0E40000, 0x90E40000, 0x0000FFFF};      /* mul r0, t0, v0 */
  static const DWORD ps11x2[] = {0xFFFF0101, 0x00000042, 0xB00F0000,                             /* ps_1_1; tex t0 */
                                 0x00000005, 0x811F0000, 0xB0E40000, 0x90E40000, 0x0000FFFF};    /* mul_x2_sat r0, t0, v0 */
  static const DWORD ps14[] = {0xFFFF0104, 0x00000042, 0x800F0000, 0xB0E40000,                   /* ps_1_4; texld r0, t0 */
                               0x00000004, 0x800F0000, 0x80E40000, 0xA0E40000, 0x91E40000,       /* mad r0, r0, c0, -v0 */
                               0x0000FFFF};
  IDirect3DPixelShader9 *old = NULL, *doubled = NULL, *newer = NULL;
  check(IDirect3DDevice9_CreatePixelShader(g_device, ps11, &old) == D3D_OK && old && IDirect3DDevice9_CreatePixelShader(g_device, ps11x2, &doubled) == D3D_OK && doubled &&
        IDirect3DDevice9_CreatePixelShader(g_device, ps14, &newer) == D3D_OK && newer, "CreatePixelShader (ps_1_1 and ps_1_4)");
  if (old && doubled && newer) {
    IDirect3DDevice9_SetPixelShader(g_device, old);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFF808080);
    read_back();
    check(near_colour(pixel(8, 8), 128, 0, 0) && near_colour(pixel(56, 8), 0, 128, 0) && near_colour(pixel(8, 56), 0, 0, 128) && near_colour(pixel(56, 56), 128, 128, 128),
          "a pixel shader 1.1: the stage's texture times the vertex colour");
    IDirect3DDevice9_SetPixelShader(g_device, doubled);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFF404040);
    read_back();
    check(near_colour(pixel(8, 8), 128, 0, 0) && near_colour(pixel(56, 56), 128, 128, 128), "... with the result doubled (_x2)");
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFFC0C0C0);
    read_back();
    check(near_colour(pixel(8, 8), 255, 0, 0) && near_colour(pixel(56, 56), 255, 255, 255), "... and kept below 1 (_sat)");
    /* the same through the program's vertex shader, which doubles the coordinates */
    IDirect3DDevice9_SetPixelShader(g_device, old);
    clear(0xFF202020);
    shader_quad(0xFFFFFFFF);
    read_back();
    check(pixel(8, 8) == 0xFF0000 && pixel(24, 8) == 0x00FF00 && pixel(40, 8) == 0xFF0000 && pixel(8, 24) == 0x0000FF, "a pixel shader 1.1 after a vertex shader 2.0");
    IDirect3DDevice9_SetPixelShader(g_device, newer);
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, half, 1);      /* (0.5 1 1 1) */
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFF004000);
    read_back();
    check(near_colour(pixel(8, 8), 128, 0, 0) && near_colour(pixel(56, 8), 0, 191, 0) && near_colour(pixel(56, 56), 128, 191, 255),
          "a pixel shader 1.4: texld, a constant and a negated colour");

    /* what Direct3D 9 does after a pixel shader: the alpha test (the white texel has no alpha) ... */
    IDirect3DDevice9_SetPixelShader(g_device, old);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x80);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
    read_back();
    check(pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(56, 56) == 0x202020, "the alpha test after a pixel shader leaves out the texel with no alpha");
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_LESS);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
    read_back();
    check(pixel(8, 8) == 0x202020 && pixel(56, 8) == 0x202020 && pixel(56, 56) == 0xFFFFFF, "... and with the test turned round, all the others");
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
    /* ... and fog, by the depth of the pixel (the rectangle is at 0.5): linear between 0 and 1, then exponential */
    const float fog_start = 0.0f, fog_end = 1.0f, fog_density = 2.0f;
    DWORD bits;
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGCOLOR, 0x000000FF);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
    memcpy(&bits, &fog_start, 4);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGSTART, bits);
    memcpy(&bits, &fog_end, 4);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGEND, bits);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
    read_back();
    check(near_colour(pixel(8, 8), 128, 0, 128) && near_colour(pixel(56, 8), 0, 128, 128) && near_colour(pixel(8, 56), 0, 0, 255),
          "linear fog by the pixel's depth after a pixel shader: half the colour, half the fog's");
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_EXP);
    memcpy(&bits, &fog_density, 4);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGDENSITY, bits);
    clear(0xFF202020);
    textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
    read_back();
    check(near_colour(pixel(8, 8), 94, 0, 161), "exponential fog: e ^ -(density * depth) of the colour");
    /* fog by the factor a vertex shader gives (vs_1_1: mov oPos, v0; mov oFog, c0.x; mov oD0, c1), with a pixel shader that passes the colour on */
    static const DWORD fog_vs[] = {0xFFFE0101, 0x0000001F, 0x80000000, 0x900F0000, 0x00000001, 0xC00F0000, 0x90E40000,
                                   0x00000001, 0xC0010001, 0xA0000000, 0x00000001, 0xD00F0000, 0xA0E40001, 0x0000FFFF};
    static const DWORD pass_ps[] = {0xFFFF0101, 0x00000001, 0x800F0000, 0x90E40000, 0x0000FFFF};      /* ps_1_1: mov r0, v0 */
    const float fog_constants[2][4] = {{0.25f, 0, 0, 0}, {0, 1, 0, 1}};
    IDirect3DVertexShader9 *fog_shader = NULL;
    IDirect3DPixelShader9 *pass = NULL;
    IDirect3DDevice9_CreateVertexShader(g_device, fog_vs, &fog_shader);
    IDirect3DDevice9_CreatePixelShader(g_device, pass_ps, &pass);
    if (fog_shader && pass) {
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_NONE);
      IDirect3DDevice9_SetVertexShader(g_device, fog_shader);
      IDirect3DDevice9_SetPixelShader(g_device, pass);
      IDirect3DDevice9_SetVertexShaderConstantF(g_device, 0, &fog_constants[0][0], 2);
      clear(0xFF202020);
      shader_quad(0xFFFFFFFF);
      read_back();
      check(near_colour(pixel(32, 32), 0, 64, 191), "fog by the vertex shader's factor: a quarter of the colour");
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, FALSE);
      clear(0xFF202020);
      shader_quad(0xFFFFFFFF);
      read_back();
      check(near_colour(pixel(32, 32), 0, 255, 0), "... and with fog switched off, the colour itself");
      IDirect3DDevice9_SetVertexShader(g_device, vs);
      IDirect3DDevice9_SetVertexShaderConstantF(g_device, 0, &all[0][0], 5);
    } else check(0, "a vertex shader that writes a fog factor, and a pixel shader 1.1 for it");
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, FALSE);
    if (fog_shader) IDirect3DVertexShader9_Release(fog_shader);
    if (pass) IDirect3DPixelShader9_Release(pass);

    /* projected coordinates of a pixel shader 1.1 to 1.3 (D3DTTFF_PROJECTED): the program's vertex shader puts (.6, .2, .4, .5) in oT0; with the flag the
     * stage divides the first two by the fourth, so the lookup is at (.6, .2) without it (the right half of the texture, green) and at
     * (1.2, 0.4) = (0.2, 0.4) with it (the left half, red) */
    static const DWORD vs_ot[] = {0xFFFE0101, 0x0000001F, 0x80000000, 0x900F0000, 0x0000001F, 0x80000005, 0x900F0001,
                                  0x00000001, 0xC00F0000, 0x90E40000, 0x00000001, 0xE00F0000, 0x90E40001, 0x0000FFFF};
    static const DWORD ps_coords[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000001, 0x800F0000, 0xB0E40000, 0x0000FFFF};
    const D3DVERTEXELEMENT9 elements[3] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0}, {0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
    const struct { float x, y, z, w, u, v, s, t; } corners[4] = {{-1, -1, 0.5f, 1, 0.6f, 0.2f, 0.4f, 0.5f}, {-1, 1, 0.5f, 1, 0.6f, 0.2f, 0.4f, 0.5f},
                                                                   {1, -1, 0.5f, 1, 0.6f, 0.2f, 0.4f, 0.5f}, {1, 1, 0.5f, 1, 0.6f, 0.2f, 0.4f, 0.5f}};
    IDirect3DVertexShader9 *ot_shader = NULL, *old_vs = NULL;
    IDirect3DPixelShader9 *coord_shader = NULL;
    IDirect3DVertexDeclaration9 *ot_decl = NULL;
    IDirect3DDevice9_GetVertexShader(g_device, &old_vs);
    IDirect3DDevice9_CreateVertexShader(g_device, vs_ot, &ot_shader);
    IDirect3DDevice9_CreatePixelShader(g_device, ps_coords, &coord_shader);
    IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &ot_decl);
    if (ot_shader && coord_shader && ot_decl) {
      IDirect3DDevice9_SetVertexShader(g_device, ot_shader);
      IDirect3DDevice9_SetPixelShader(g_device, coord_shader);
      IDirect3DDevice9_SetVertexDeclaration(g_device, ot_decl);
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
      clear(0xFF202020);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, corners, sizeof corners[0]);
      read_back();
      const int plain = near_colour(pixel(32, 32), 0, 255, 0);
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT4 | D3DTTFF_PROJECTED);
      clear(0xFF202020);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, corners, sizeof corners[0]);
      read_back();
      check(plain && near_colour(pixel(32, 32), 255, 0, 0), "a pixel shader 1.1 divides projected coordinates by their fourth number (D3DTTFF_PROJECTED)");
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    } else check(0, "the projected coordinate shaders");
    IDirect3DDevice9_SetVertexShader(g_device, old_vs ? old_vs : vs);
    IDirect3DDevice9_SetVertexDeclaration(g_device, NULL);
    if (old_vs) IDirect3DVertexShader9_Release(old_vs);
    if (ot_shader) IDirect3DVertexShader9_Release(ot_shader);
    if (coord_shader) IDirect3DPixelShader9_Release(coord_shader);
    if (ot_decl) IDirect3DVertexDeclaration9_Release(ot_decl);
  }
  IDirect3DDevice9_SetPixelShader(g_device, ps_tex);
  IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, half, 1);
  if (old) IDirect3DPixelShader9_Release(old);
  if (doubled) IDirect3DPixelShader9_Release(doubled);
  if (newer) IDirect3DPixelShader9_Release(newer);

  /* a state block keeps the shaders and their constants */
  IDirect3DStateBlock9 *block = NULL;
  IDirect3DPixelShader9 *now = NULL;
  float tint_now[4] = {0, 0, 0, 0};
  IDirect3DDevice9_CreateStateBlock(g_device, D3DSBT_ALL, &block);
  IDirect3DDevice9_SetPixelShader(g_device, NULL);
  IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, tint, 1);
  if (block) IDirect3DStateBlock9_Apply(block);
  IDirect3DDevice9_GetPixelShader(g_device, &now);
  IDirect3DDevice9_GetPixelShaderConstantF(g_device, 0, tint_now, 1);
  check(block && now == ps_tex && tint_now[0] == 0.5f, "a state block sets the pixel shader and its constants back");
  if (now) IDirect3DPixelShader9_Release(now);
  if (block) IDirect3DStateBlock9_Release(block);

  /* back to the fixed-function pipeline: it draws as before */
  IDirect3DDevice9_SetVertexShader(g_device, NULL);
  IDirect3DDevice9_SetPixelShader(g_device, NULL);
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  IDirect3DDevice9_SetStreamSource(g_device, 0, NULL, 0, 0);
  IDirect3DDevice9_SetIndices(g_device, NULL);
  IDirect3DDevice9_SetVertexDeclaration(g_device, NULL);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0xFF00FF00);
  read_back();
  check(pixel(32, 32) == 0x00FF00, "with no shaders set the fixed-function pipeline draws again");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
  int gone = 1;
  if (declaration) gone = gone && IDirect3DVertexDeclaration9_Release(declaration) == 0;
  if (vb) gone = gone && IDirect3DVertexBuffer9_Release(vb) == 0;
  if (ib) gone = gone && IDirect3DIndexBuffer9_Release(ib) == 0;
  if (texture) gone = gone && IDirect3DTexture9_Release(texture) == 0;
  gone = gone && IDirect3DVertexShader9_Release(vs) == 0 && IDirect3DVertexShader9_Release(vs11) == 0 && IDirect3DVertexShader9_Release(vs30) == 0;
  gone = gone && IDirect3DPixelShader9_Release(ps_math) == 0 && IDirect3DPixelShader9_Release(ps_math30) == 0 && IDirect3DPixelShader9_Release(ps_tex) == 0;
  check(gone, "the shaders and what they drew from are gone with their last references");
}

/* ---- the fixed-function pipeline's fog, and its alpha test all ways round ------------------------------------------------------------------------- */

static void set_float_state(D3DRENDERSTATETYPE state, float value) {
  DWORD bits;
  memcpy(&bits, &value, 4);
  IDirect3DDevice9_SetRenderState(g_device, state, bits);
}
/* A white rectangle over the middle of the target, through the matrices, at a depth. */
static void world_quad(float z) {
  const WorldVertex v[4] = {{-0.5f, 0.5f, z, 0xFFFFFFFF}, {0.5f, 0.5f, z, 0xFFFFFFFF}, {-0.5f, -0.5f, z, 0xFFFFFFFF}, {0.5f, -0.5f, z, 0xFFFFFFFF}};
  IDirect3DDevice9_SetFVF(g_device, FVF_WORLD);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}
/* A white rectangle of vertices that are pixels over the whole target, with a depth, a 1 / w and a second colour. */
static void fog_quad(float z, float rhw, DWORD specular) {
  const struct { float x, y, z, rhw; DWORD colour, specular; } v[4] = {{0, 0, z, rhw, 0xFFFFFFFF, specular}, {64, 0, z, rhw, 0xFFFFFFFF, specular},
                                                                        {0, 64, z, rhw, 0xFFFFFFFF, specular}, {64, 64, z, rhw, 0xFFFFFFFF, specular}};
  IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR);
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}
static void test_fog(void) {
  D3DCAPS9 caps;
  memset(&caps, 0, sizeof caps);
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  check((caps.RasterCaps & D3DPRASTERCAPS_FOGTABLE) && (caps.RasterCaps & D3DPRASTERCAPS_FOGVERTEX), "the caps have fog by the pixel and by the vertex");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  /* the alpha test with the functions that keep the lower alphas (the rectangle's alpha is 0x40) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x80);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_LESS);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x40FFFFFF);
  read_back();
  const int less = pixel(32, 32) == 0xFFFFFF;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_GREATER);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x40FFFFFF);
  read_back();
  const int greater = pixel(32, 32) == 0;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x40);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_EQUAL);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x40FFFFFF);
  read_back();
  const int equal = pixel(32, 32) == 0xFFFFFF;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_NEVER);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0x40FFFFFF);
  read_back();
  check(less && greater && equal && pixel(32, 32) == 0, "the alpha test: less, greater, equal and never");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_ALWAYS);

  /* fog by the pixel's depth (a table mode): vertices that are pixels, at 0.5 */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGCOLOR, 0x000000FF);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
  set_float_state(D3DRS_FOGSTART, 0.0f);
  set_float_state(D3DRS_FOGEND, 1.0f);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0xFFFFFFFF);
  read_back();
  check(near_colour(pixel(32, 32), 128, 128, 255), "linear fog by the pixel's depth: half white, half the fog's blue");
  set_float_state(D3DRS_FOGSTART, 0.25f);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.25f, 0xFFFF0000);
  read_back();
  check(near_colour(pixel(32, 32), 255, 0, 0), "... and none before the fog starts");
  /* start = end by the pixel: no fog before end, all of it from there on (Windows, Wine's d3d9 fog_special_test) */
  set_float_state(D3DRS_FOGSTART, 0.5f);
  set_float_state(D3DRS_FOGEND, 0.5f);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.25f, 0xFFFF0000);
  read_back();
  const int step_before = near_colour(pixel(32, 32), 255, 0, 0);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.75f, 0xFFFF0000);
  read_back();
  check(step_before && near_colour(pixel(32, 32), 0, 0, 255), "linear fog by the pixel with start = end: none before end, all after it");
  set_float_state(D3DRS_FOGSTART, 0.25f);
  set_float_state(D3DRS_FOGEND, 1.0f);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_EXP2);
  set_float_state(D3DRS_FOGDENSITY, 2.0f);
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0xFFFFFFFF);
  read_back();
  check(near_colour(pixel(32, 32), 94, 94, 255), "exponential squared fog: e ^ -(density * depth) ^ 2 of the colour");
  /* A perspective projection: fog by the pixel's depth goes by w then, the depth before the projection. The rectangle is 2 away; its z in the
   * target is 0.95, which is before the fog starts, and its w is 2, half way through it. */
  D3DMATRIX perspective, identity;
  memset(&perspective, 0, sizeof perspective);
  memset(&identity, 0, sizeof identity);
  identity.m[0][0] = identity.m[1][1] = identity.m[2][2] = identity.m[3][3] = 1.0f;
  perspective.m[0][0] = perspective.m[1][1] = perspective.m[2][2] = 1.0f;
  perspective.m[2][3] = 1.0f;       /* w is the depth */
  perspective.m[3][2] = -0.1f;      /* z is the depth less 0.1 */
  IDirect3DDevice9_SetTransform(g_device, D3DTS_PROJECTION, &perspective);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
  set_float_state(D3DRS_FOGSTART, 1.0f);
  set_float_state(D3DRS_FOGEND, 3.0f);
  clear(0xFF000000);
  world_quad(2.0f);
  read_back();
  check((caps.RasterCaps & D3DPRASTERCAPS_WFOG) && near_colour(pixel(32, 32), 128, 128, 255) && pixel(8, 32) == 0,
        "with a perspective projection fog by the pixel goes by w: half way between start and end");
  /* ... after a pixel shader of the program's too (ps_1_1: mov r0, v0) */
  static const DWORD pass_ps[] = {0xFFFF0101, 0x00000001, 0x800F0000, 0x90E40000, 0x0000FFFF};
  IDirect3DPixelShader9 *pass = NULL;
  IDirect3DDevice9_CreatePixelShader(g_device, pass_ps, &pass);
  IDirect3DDevice9_SetPixelShader(g_device, pass);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_EXP);
  set_float_state(D3DRS_FOGDENSITY, 0.5f);
  clear(0xFF000000);
  world_quad(2.0f);
  read_back();
  check(pass && near_colour(pixel(32, 32), 94, 94, 255), "... and after a pixel shader: exponential fog of the depth 2");
  IDirect3DDevice9_SetPixelShader(g_device, NULL);
  if (pass) IDirect3DPixelShader9_Release(pass);
  /* vertices that are pixels already bring their w, as 1 / w: here 2, half way through the fog again, whatever their z */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
  clear(0xFF000000);
  fog_quad(0.25f, 0.5f, 0);
  read_back();
  check(near_colour(pixel(32, 32), 128, 128, 255) && near_colour(pixel(2, 2), 128, 128, 255) && near_colour(pixel(61, 61), 128, 128, 255),
        "vertices that are pixels have fog by the w they bring under a perspective projection");
  clear(0xFF000000);
  fog_quad(0.25f, 0.0f, 0);
  read_back();
  check(near_colour(pixel(32, 32), 255, 255, 255), "... and a 1 / w of 0 counts as 1, which is where this fog starts");
  /* ... and without one fog goes by their z */
  IDirect3DDevice9_SetTransform(g_device, D3DTS_PROJECTION, &identity);
  set_float_state(D3DRS_FOGSTART, 0.0f);
  set_float_state(D3DRS_FOGEND, 1.0f);
  clear(0xFF000000);
  fog_quad(0.25f, 0.5f, 0);
  read_back();
  check(near_colour(pixel(32, 32), 191, 191, 255), "vertices that are pixels have fog by their z where the projection is not a perspective");
  set_float_state(D3DRS_FOGDENSITY, 2.0f);
  /* fog by the vertex: the depth in view space, here the vertices' z (identity matrices) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_NONE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR);
  set_float_state(D3DRS_FOGSTART, 0.0f);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(near_colour(pixel(32, 32), 191, 191, 255) && pixel(4, 32) == 0, "linear fog by the vertex: three quarters of the colour at a quarter of the way");
  /* start = end by the vertex: everything is fog, whatever its depth (Windows, Wine's d3d9 fog_test) */
  set_float_state(D3DRS_FOGSTART, 0.5f);
  set_float_state(D3DRS_FOGEND, 0.5f);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(near_colour(pixel(32, 32), 0, 0, 255), "linear fog by the vertex with start = end: all fog before end too");
  set_float_state(D3DRS_FOGSTART, 0.0f);
  set_float_state(D3DRS_FOGEND, 1.0f);
  D3DMATRIX view;
  memset(&view, 0, sizeof view);
  view.m[0][0] = view.m[1][1] = view.m[2][2] = view.m[3][3] = 1.0f;
  view.m[3][2] = 0.25f;      /* (the view moves everything a quarter further away; the depth the rasterizer sees is 0.5 then) */
  IDirect3DDevice9_SetTransform(g_device, D3DTS_VIEW, &view);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(near_colour(pixel(32, 32), 128, 128, 255), "... and it is the depth after the view matrix");
  view.m[3][2] = 0.0f;
  IDirect3DDevice9_SetTransform(g_device, D3DTS_VIEW, &view);
  /* range fog: by the distance from the eye - the corners are at (+-0.5, +-0.5, 0.25), three quarters away, and so is the middle between them */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_RANGEFOGENABLE, TRUE);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check((caps.RasterCaps & D3DPRASTERCAPS_FOGRANGE) && near_colour(pixel(32, 32), 64, 64, 255) && pixel(4, 32) == 0,
        "range fog by the vertex: the distance from the eye, not the depth");
  /* ... which fog by the pixel does not have */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(near_colour(pixel(32, 32), 191, 191, 255), "range fog does nothing to fog by the pixel");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGTABLEMODE, D3DFOG_NONE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_RANGEFOGENABLE, FALSE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGVERTEXMODE, D3DFOG_EXP);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(near_colour(pixel(32, 32), 155, 155, 255), "exponential fog by the vertex");
  /* vertices that are pixels already bring their fog factor: the alpha of their second colour, whatever the mode */
  clear(0xFF000000);
  fog_quad(0.5f, 1.0f, 0x40FFFFFF);
  read_back();
  check(near_colour(pixel(32, 32), 64, 64, 255), "vertices that are pixels bring their fog factor in the second colour's alpha");
  /* ... and so do the others where fog by the vertex has no mode */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
  {
    const struct { float x, y, z; DWORD colour, specular; } v[4] = {{-0.5f, 0.5f, 0.25f, 0xFFFFFFFF, 0x80000000}, {0.5f, 0.5f, 0.25f, 0xFFFFFFFF, 0x80000000},
                                                                    {-0.5f, -0.5f, 0.25f, 0xFFFFFFFF, 0x80000000}, {0.5f, -0.5f, 0.25f, 0xFFFFFFFF, 0x80000000}};
    clear(0xFF000000);
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_SPECULAR);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
    read_back();
    check(near_colour(pixel(32, 32), 128, 128, 255) && pixel(4, 32) == 0, "fog by the vertex without a mode is the factor the vertices bring");
  }
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGVERTEXMODE, D3DFOG_EXP);
  /* vertices without a second colour bring none; and with fog off there is none */
  clear(0xFF000000);
  screen_quad(0, 0, 64, 64, 0.5f, 0xFFFFFFFF);
  read_back();
  const int untouched = pixel(32, 32) == 0xFFFFFF;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, FALSE);
  clear(0xFF000000);
  world_quad(0.25f);
  read_back();
  check(untouched && pixel(32, 32) == 0xFFFFFF, "no fog by the vertex on vertices without a second colour, and none at all with fog switched off");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
}

/* A rectangle over the middle of the target that faces the camera, with normals; `colour` 0 for vertices without a colour. */
static void lit_quad(float z, DWORD colour) {
  const struct { float x, y, z, nx, ny, nz; DWORD colour; } v[4] = {{-0.5f, 0.5f, z, 0, 0, -1, colour}, {0.5f, 0.5f, z, 0, 0, -1, colour},
                                                                    {-0.5f, -0.5f, z, 0, 0, -1, colour}, {0.5f, -0.5f, z, 0, 0, -1, colour}};
  const struct { float x, y, z, nx, ny, nz; } plain[4] = {{-0.5f, 0.5f, z, 0, 0, -1}, {0.5f, 0.5f, z, 0, 0, -1}, {-0.5f, -0.5f, z, 0, 0, -1}, {0.5f, -0.5f, z, 0, 0, -1}};
  IDirect3DDevice9_SetFVF(g_device, colour ? D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE : D3DFVF_XYZ | D3DFVF_NORMAL);
  if (colour) IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
  else IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, plain, sizeof plain[0]);
}
static void test_lighting(void) {
  D3DCAPS9 caps;
  D3DMATERIAL9 material;
  D3DLIGHT9 light, back;
  BOOL on = FALSE;
  memset(&caps, 0, sizeof caps);
  memset(&material, 0, sizeof material);
  memset(&light, 0, sizeof light);
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  /* the lights are kept: what is set comes back, and a light that is switched on without being set is a white one along z */
  light.Type = D3DLIGHT_DIRECTIONAL;
  light.Diffuse.r = light.Diffuse.g = light.Diffuse.b = 1.0f;
  light.Direction.z = 1.0f;
  const HRESULT set = IDirect3DDevice9_SetLight(g_device, 0, &light);
  memset(&back, 0x55, sizeof back);
  check(caps.MaxActiveLights >= 8 && set == D3D_OK && IDirect3DDevice9_GetLight(g_device, 0, &back) == D3D_OK && memcmp(&back, &light, sizeof light) == 0 &&
            IDirect3DDevice9_GetLightEnable(g_device, 0, &on) == D3D_OK && !on && IDirect3DDevice9_GetLight(g_device, 5, &back) == D3DERR_INVALIDCALL,
        "a light that is set comes back, switched off; one that was not set is not there");
  IDirect3DDevice9_LightEnable(g_device, 5, TRUE);
  check(IDirect3DDevice9_GetLight(g_device, 5, &back) == D3D_OK && back.Type == D3DLIGHT_DIRECTIONAL && back.Diffuse.r == 1.0f && back.Direction.z == 1.0f &&
            IDirect3DDevice9_GetLightEnable(g_device, 5, &on) == D3D_OK && on,
        "switching on a light nobody set makes a white one that shines along z");
  IDirect3DDevice9_LightEnable(g_device, 5, FALSE);

  /* lighting on, nothing shines, no material: black; with the global ambient on the material's ambient colour, that */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, TRUE);
  IDirect3DDevice9_SetMaterial(g_device, &material);
  clear(0xFF202020);
  world_quad(0.25f);
  read_back();
  const int black = pixel(32, 32) == 0 && pixel(4, 32) == 0x202020;
  material.Ambient.r = 1.0f, material.Ambient.g = 0.5f, material.Ambient.b = 0.25f;
  IDirect3DDevice9_SetMaterial(g_device, &material);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_AMBIENT, 0x00808080);
  clear(0xFF202020);
  world_quad(0.25f);
  read_back();
  check(black && near_colour(pixel(32, 32), 128, 64, 32), "lit vertices that nothing shines on are black, or the ambient light on the material");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_AMBIENT, 0);

  /* a directional light straight at the rectangle: the material's diffuse colour; turned 60 degrees away, half of it; from behind, none */
  memset(&material, 0, sizeof material);
  material.Diffuse.r = 1.0f, material.Diffuse.g = 0.5f, material.Diffuse.b = 0.25f, material.Diffuse.a = 1.0f;
  IDirect3DDevice9_SetMaterial(g_device, &material);
  IDirect3DDevice9_LightEnable(g_device, 0, TRUE);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  check(near_colour(pixel(32, 32), 255, 128, 64) && pixel(4, 32) == 0, "a directional light on the material's diffuse colour");
  light.Direction.y = -1.7320508f, light.Direction.z = 1.0f;      /* (not of length 1: the light's direction is brought to it) */
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  const int half = near_colour(pixel(32, 32), 128, 64, 32);
  light.Direction.y = 0.0f, light.Direction.z = -1.0f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  check(half && pixel(32, 32) == 0, "the light by the angle it falls at: half at 60 degrees, none from behind");
  light.Direction.z = 1.0f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);

  /* the diffuse colour is the vertex's where it has one; D3DRS_COLORVERTEX off or the source set to the material: the material's again */
  clear(0xFF000000);
  lit_quad(0.25f, 0xFF00FF00);
  read_back();
  const int from_vertex = near_colour(pixel(32, 32), 0, 255, 0);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_COLORVERTEX, FALSE);
  clear(0xFF000000);
  lit_quad(0.25f, 0xFF00FF00);
  read_back();
  const int from_material = near_colour(pixel(32, 32), 255, 128, 64);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_COLORVERTEX, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_MATERIAL);
  clear(0xFF000000);
  lit_quad(0.25f, 0xFF00FF00);
  read_back();
  check(from_vertex && from_material && near_colour(pixel(32, 32), 255, 128, 64), "the diffuse colour comes from the vertex or the material, as the states say");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1);

  /* the world matrix turns the normals with the rectangle: turned to face away from the light, it is dark */
  D3DMATRIX turned, identity;
  memset(&turned, 0, sizeof turned);
  memset(&identity, 0, sizeof identity);
  identity.m[0][0] = identity.m[1][1] = identity.m[2][2] = identity.m[3][3] = 1.0f;
  turned.m[0][0] = -1.0f, turned.m[1][1] = 1.0f, turned.m[2][2] = -1.0f, turned.m[3][3] = 1.0f;      /* half a turn about y */
  turned.m[3][2] = 0.5f;                                                                              /* ... and back to where it was */
  IDirect3DDevice9_SetTransform(g_device, D3DTS_WORLD, &turned);
  clear(0xFF202020);
  lit_quad(0.25f, 0);
  read_back();
  check(pixel(32, 32) == 0 && pixel(4, 32) == 0x202020, "the world matrix turns the normals: the rectangle's back is dark");
  IDirect3DDevice9_SetTransform(g_device, D3DTS_WORLD, &identity);

  /* a point light on the axis, 2 in front of the rectangle: its corners are sqrt(4.5) away, the light falls at them at 2 / sqrt(4.5), and
   * it is divided by a quarter of the distance squared - 0.838 of the material's white */
  material.Diffuse.g = material.Diffuse.b = 1.0f;
  IDirect3DDevice9_SetMaterial(g_device, &material);
  memset(&light, 0, sizeof light);
  light.Type = D3DLIGHT_POINT;
  light.Diffuse.r = light.Diffuse.g = light.Diffuse.b = 1.0f;
  light.Position.z = -1.75f;
  light.Range = 10.0f;
  light.Attenuation2 = 0.25f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  const int point = near_colour(pixel(32, 32), 214, 214, 214);
  light.Range = 2.0f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  check(point && pixel(32, 32) == 0, "a point light by its distance, and none beyond its range");

  /* a spotlight from the same place along z: the corners are 19.5 degrees off its axis - inside a wide cone, outside a narrow one */
  light.Type = D3DLIGHT_SPOT;
  light.Range = 10.0f;
  light.Direction.z = 1.0f;
  light.Theta = 1.0f, light.Phi = 1.2f, light.Falloff = 1.0f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  const int wide = near_colour(pixel(32, 32), 214, 214, 214);
  light.Theta = 0.2f, light.Phi = 0.4f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  clear(0xFF000000);
  lit_quad(0.25f, 0);
  read_back();
  check(wide && pixel(32, 32) == 0, "a spotlight lights what is inside its cone");

  /* the specular colour: the light and the camera straight in front, so all of the material's specular colour - added after the stages */
  memset(&material, 0, sizeof material);
  material.Specular.r = 0.5f, material.Specular.g = 1.0f, material.Specular.b = 0.25f;
  material.Power = 8.0f;
  IDirect3DDevice9_SetMaterial(g_device, &material);
  memset(&light, 0, sizeof light);
  light.Type = D3DLIGHT_DIRECTIONAL;
  light.Specular.r = light.Specular.g = light.Specular.b = 1.0f;
  light.Direction.z = 1.0f;
  IDirect3DDevice9_SetLight(g_device, 0, &light);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LOCALVIEWER, FALSE);
  clear(0xFF202020);
  lit_quad(0.25f, 0);
  read_back();
  const int without = pixel(32, 32) == 0;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SPECULARENABLE, TRUE);
  clear(0xFF202020);
  lit_quad(0.25f, 0);
  read_back();
  check(without && near_colour(pixel(32, 32), 128, 255, 64), "the specular colour, where D3DRS_SPECULARENABLE asks for it");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LOCALVIEWER, TRUE);
  IDirect3DDevice9_LightEnable(g_device, 0, FALSE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);

  /* without lighting the specular colour is the vertex's second colour */
  {
    const struct { float x, y, z; DWORD colour, specular; } v[4] = {{-0.5f, 0.5f, 0.25f, 0xFF400000, 0x00004080}, {0.5f, 0.5f, 0.25f, 0xFF400000, 0x00004080},
                                                                    {-0.5f, -0.5f, 0.25f, 0xFF400000, 0x00004080}, {0.5f, -0.5f, 0.25f, 0xFF400000, 0x00004080}};
    clear(0xFF000000);
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_SPECULAR);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
    read_back();
    const int added = near_colour(pixel(32, 32), 64, 64, 128);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_SPECULARENABLE, FALSE);
    clear(0xFF000000);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
    read_back();
    check(added && near_colour(pixel(32, 32), 64, 0, 0), "unlit vertices bring their specular colour, which is added where it is asked for");
  }
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
}

/* A rectangle over the whole target, through the matrices, with two sets of texture coordinates: the first runs 0 .. 1 with the picture, the
 * second runs against it across. `sets` 0: positions alone. */
static void mapped_quad(int sets) {
  const struct { float x, y, z, u, v, u1, v1; } v[4] = {{-1, 1, 0.5f, 0, 0, 1, 0}, {1, 1, 0.5f, 1, 0, 0, 0}, {-1, -1, 0.5f, 0, 1, 1, 1}, {1, -1, 0.5f, 1, 1, 0, 1}};
  const struct { float x, y, z, u, v; } one[4] = {{-1, 1, 0.5f, 0, 0}, {1, 1, 0.5f, 1, 0}, {-1, -1, 0.5f, 0, 1}, {1, -1, 0.5f, 1, 1}};
  const struct { float x, y, z; } none[4] = {{-1, 1, 0.5f}, {1, 1, 0.5f}, {-1, -1, 0.5f}, {1, -1, 0.5f}};
  if (sets == 2) {
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZ | D3DFVF_TEX2);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
  } else if (sets == 1) {
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZ | D3DFVF_TEX1);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, one, sizeof one[0]);
  } else {
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZ);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, none, sizeof none[0]);
  }
}
/* The texture's four texels in the four quarters of the target: red, green / blue, white. */
static int four_texels(void) {
  const int ok = pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF;
  if (!ok) printf("d3d9test: (the four corners are %06lx %06lx %06lx %06lx)\n", (unsigned long)pixel(8, 8), (unsigned long)pixel(56, 8), (unsigned long)pixel(8, 56), (unsigned long)pixel(56, 56));
  return ok;
}
static void test_texture_coordinates(void) {
  const DWORD texels[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
  IDirect3DTexture9 *texture = make_texture(D3DFMT_A8R8G8B8, texels, 4);
  D3DCAPS9 caps;
  D3DMATRIX identity, m;
  memset(&caps, 0, sizeof caps);
  memset(&identity, 0, sizeof identity);
  identity.m[0][0] = identity.m[1][1] = identity.m[2][2] = identity.m[3][3] = 1.0f;
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  if (!texture) {
    check(0, "a texture for the texture coordinates");
    return;
  }
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)texture);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  check((caps.VertexProcessingCaps & D3DVTXPCAPS_TEXGEN) && four_texels(), "a textured rectangle through the matrices");

  /* a texture matrix on two numbers: they are (u, v, 1, 0), so the third row moves them - by half a texture, which swaps the texels across */
  m = identity;
  m.m[2][0] = 0.5f;
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &m);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  const int ignored = four_texels();      /* (the stage does not ask for the matrix yet) */
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  check(ignored && pixel(8, 8) == 0x00FF00 && pixel(56, 8) == 0xFF0000 && pixel(8, 56) == 0xFFFFFF && pixel(56, 56) == 0x0000FF,
        "a texture matrix moves the coordinates where the stage asks for it, two numbers by its third row");
  m = identity;
  m.m[3][0] = 0.5f;      /* (the fourth row does nothing to two numbers) */
  m.m[0][0] = 2.0f;      /* twice across: the texture is there two times */
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &m);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  check(pixel(8, 8) == 0xFF0000 && pixel(24, 8) == 0x00FF00 && pixel(40, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF,
        "a texture matrix that scales, and its fourth row left out for two numbers");
  /* vertices that are pixels already keep their coordinates */
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  check(four_texels(), "vertices that are pixels are not put through the texture matrix");

  /* projected: three numbers, divided by the third in the pixel stage - (2u, 2v, 2) is the picture as it was; not divided, it is there twice */
  m = identity;
  m.m[0][0] = m.m[1][1] = m.m[2][2] = 2.0f;
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &m);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT3);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  const int twice = pixel(8, 8) == 0xFF0000 && pixel(24, 8) == 0x00FF00 && pixel(8, 24) == 0x0000FF && pixel(40, 40) == 0xFF0000;
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT3 | D3DTTFF_PROJECTED);
  clear(0xFF000000);
  mapped_quad(1);
  read_back();
  check((caps.TextureCaps & D3DPTEXTURECAPS_PROJECTED) && twice && four_texels(), "projected coordinates are divided by the last of them");
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &identity);

  /* the stage reads the set its state names: the second runs against the picture across */
  clear(0xFF000000);
  mapped_quad(2);
  read_back();
  const int first = four_texels();
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXCOORDINDEX, 1);
  clear(0xFF000000);
  mapped_quad(2);
  read_back();
  check(first && pixel(8, 8) == 0x00FF00 && pixel(56, 8) == 0xFF0000 && pixel(8, 56) == 0xFFFFFF && pixel(56, 56) == 0x0000FF, "a stage reads the set of coordinates its state names");

  /* generated coordinates: the position in view space, -1 .. 1, brought to 0 .. 1 by the matrix (three numbers: its fourth row moves them) */
  m = identity;
  m.m[0][0] = 0.5f, m.m[1][1] = -0.5f;
  m.m[3][0] = m.m[3][1] = 0.5f;
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &m);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEPOSITION);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
  clear(0xFF000000);
  mapped_quad(0);
  read_back();
  check(four_texels(), "coordinates generated from the position in view space");
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXCOORDINDEX, 0);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
  IDirect3DDevice9_SetTransform(g_device, D3DTS_TEXTURE0, &identity);
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  IDirect3DTexture9_Release(texture);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
}

/* ---- the texture stages ------------------------------------------------------------------------------------------------------------------------------ */

/* A texture of one colour. */
static IDirect3DTexture9 *solid_texture(DWORD colour) {
  const DWORD texels[4] = {colour, colour, colour, colour};
  return make_texture(D3DFMT_A8R8G8B8, texels, 4);
}
static void stage(DWORD n, DWORD colour_op, DWORD colour1, DWORD colour2, DWORD alpha_op, DWORD alpha1, DWORD alpha2) {
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_COLOROP, colour_op);
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_COLORARG1, colour1);
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_COLORARG2, colour2);
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_ALPHAOP, alpha_op);
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_ALPHAARG1, alpha1);
  IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_ALPHAARG2, alpha2);
}
/* The stages as a device starts with them, and no textures. */
static void reset_stages(void) {
  for (DWORD n = 0; n < 8; ++n) {
    stage(n, n == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE, D3DTA_TEXTURE, D3DTA_CURRENT, n == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE, D3DTA_TEXTURE, D3DTA_CURRENT);
    IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_COLORARG0, D3DTA_CURRENT);
    IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_ALPHAARG0, D3DTA_CURRENT);
    IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_RESULTARG, D3DTA_CURRENT);
    IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_TEXCOORDINDEX, n);
    IDirect3DDevice9_SetTexture(g_device, n, NULL);
  }
}
/* The whole picture in one diffuse and one specular colour, through the stages as they are set; the pixel in its middle. */
static DWORD staged_pixel(DWORD diffuse, DWORD specular) {
  typedef struct { float x, y, z, rhw; DWORD diffuse, specular; float u, v; } Vertex;
  const Vertex v[4] = {{0, 0, 0.5f, 1, diffuse, specular, 0, 0}, {64, 0, 0.5f, 1, diffuse, specular, 1, 0}, {0, 64, 0.5f, 1, diffuse, specular, 0, 1},
                       {64, 64, 0.5f, 1, diffuse, specular, 1, 1}};
  clear(0xFF000000);
  IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1);
  const HRESULT hr = IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
  if (FAILED(hr)) printf("d3d9test: (the draw failed: %08lx)\n", (unsigned long)hr);
  read_back();
  return pixel(32, 32);
}
static void test_stages(void) {
  D3DCAPS9 caps;
  IDirect3DTexture9 *grey = solid_texture(0xFF808080), *dim = solid_texture(0xFF202020), *red_one = solid_texture(0xFFFF0000), *step = solid_texture(0xFF101010);
  IDirect3DTexture9 *green_one = solid_texture(0xFF00FF00), *white = solid_texture(0xFFFFFFFF), *bright = solid_texture(0xFFC0C0C0), *thin = solid_texture(0x40FF3000);
  IDirect3DTexture9 *way = solid_texture(0xFFFF8080);
  const DWORD texels[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
  IDirect3DTexture9 *four = make_texture(D3DFMT_A8R8G8B8, texels, 4);
  memset(&caps, 0, sizeof caps);
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  if (!grey || !dim || !red_one || !step || !green_one || !white || !bright || !thin || !way || !four) {
    check(0, "textures for the texture stages");
    return;
  }
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  check(caps.MaxTextureBlendStages == 8 && caps.MaxSimultaneousTextures == 8 && (caps.TextureOpCaps & D3DTEXOPCAPS_LERP) && (caps.TextureOpCaps & D3DTEXOPCAPS_DOTPRODUCT3) &&
        (caps.PrimitiveMiscCaps & D3DPMISCCAPS_TSSARGTEMP), "the device says it has eight texture stages and their operations");

  /* three stages, each with its texture: grey, plus a little, times red */
  reset_stages();
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)grey);
  IDirect3DDevice9_SetTexture(g_device, 1, (IDirect3DBaseTexture9 *)dim);
  IDirect3DDevice9_SetTexture(g_device, 2, (IDirect3DBaseTexture9 *)red_one);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
  stage(1, D3DTOP_ADD, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  stage(2, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  check(near_colour(staged_pixel(0xFF000000, 0), 0xA0, 0, 0), "three texture stages, one after the other");
  /* ... and the stage in the middle with no texture passes on what it is given */
  IDirect3DDevice9_SetTexture(g_device, 1, NULL);
  check(near_colour(staged_pixel(0xFF000000, 0), 0x80, 0, 0), "a stage with no texture passes on what it is given, and the next goes on");
  /* ... and switched off, it ends the stages */
  IDirect3DDevice9_SetTexture(g_device, 1, (IDirect3DBaseTexture9 *)dim);
  IDirect3DDevice9_SetTextureStageState(g_device, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
  check(near_colour(staged_pixel(0xFF000000, 0), 0x80, 0x80, 0x80), "a stage that is switched off ends the stages");

  /* eight stages, each adding a sixteenth */
  reset_stages();
  for (DWORD n = 0; n < 8; ++n) {
    IDirect3DDevice9_SetTexture(g_device, n, (IDirect3DBaseTexture9 *)step);
    stage(n, D3DTOP_ADD, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  }
  check(near_colour(staged_pixel(0xFF000000, 0), 0x80, 0x80, 0x80), "eight texture stages add up");
  /* the last of them reads the set of coordinates its state names: the first set, or its own, which these vertices have not (0, 0) */
  IDirect3DDevice9_SetTexture(g_device, 7, (IDirect3DBaseTexture9 *)four);
  stage(7, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  staged_pixel(0xFF000000, 0);
  const int own = pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0xFF0000 && pixel(56, 56) == 0xFF0000;
  IDirect3DDevice9_SetTextureStageState(g_device, 7, D3DTSS_TEXCOORDINDEX, 0);
  staged_pixel(0xFF000000, 0);
  check(own && four_texels(), "the eighth stage has coordinates of its own, or reads the set its state names");

  /* the arguments: the texture factor, the specular colour, a stage's constant, 1 - an argument, an argument's alpha */
  reset_stages();
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0x40204060);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  check(near_colour(staged_pixel(0xFFFFFFFF, 0), 0x20, 0x40, 0x60), "the texture factor as a stage's argument");
  stage(0, D3DTOP_SELECTARG1, D3DTA_SPECULAR, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  check(near_colour(staged_pixel(0xFFFFFFFF, 0x00336699), 0x33, 0x66, 0x99), "the specular colour as a stage's argument");
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_CONSTANT, 0xFF102030);
  stage(0, D3DTOP_SELECTARG1, D3DTA_CONSTANT, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  check((caps.PrimitiveMiscCaps & D3DPMISCCAPS_PERSTAGECONSTANT) && near_colour(staged_pixel(0xFFFFFFFF, 0), 0x10, 0x20, 0x30), "a stage's own constant as its argument");
  /* the constants of stages that are not used (white) are not what a sampling stage reads: a shader that reads no constants has its state and fill
   * registers where they would be */
  for (DWORD n = 1; n < 8; ++n) IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_CONSTANT, 0xFFFFFFFF);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)dim);
  stage(0, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  const int unused_constants = near_colour(staged_pixel(0xFFFFFFFF, 0), 0x20, 0x20, 0x20);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)thin);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
  check(unused_constants && near_colour(staged_pixel(0xFFFFFFFF, 0), 0x40, 0x40, 0x40), "the constants of later stages do not change what a stage samples");
  for (DWORD n = 1; n < 8; ++n) IDirect3DDevice9_SetTextureStageState(g_device, n, D3DTSS_CONSTANT, 0);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)thin);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  const int complement = near_colour(staged_pixel(0xFFFFFFFF, 0), 0x00, 0xCF, 0xFF);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  const int replicate = near_colour(staged_pixel(0xFFFFFFFF, 0), 0x40, 0x40, 0x40);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE | D3DTA_COMPLEMENT, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  check(complement && replicate && near_colour(staged_pixel(0xFFFFFFFF, 0), 0xBF, 0xBF, 0xBF), "an argument's complement and its alpha in all components");

  /* the operations: on a light grey texture (c0) and a dark grey diffuse colour (40) */
  reset_stages();
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)bright);
  static const struct { DWORD op; int value; const char *what; } operations[] = {
      {D3DTOP_MODULATE, 0x30, "modulate"}, {D3DTOP_MODULATE2X, 0x60, "modulate twice"}, {D3DTOP_MODULATE4X, 0xC1, "modulate four times"}, {D3DTOP_ADD, 0xFF, "add"},
      {D3DTOP_ADDSIGNED, 0x80, "add signed"}, {D3DTOP_ADDSIGNED2X, 0xFF, "add signed twice"}, {D3DTOP_SUBTRACT, 0x80, "subtract"}, {D3DTOP_ADDSMOOTH, 0xD0, "add smooth"}};
  int all = 1;
  for (unsigned i = 0; i < sizeof operations / sizeof operations[0]; ++i) {
    stage(0, operations[i].op, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
    const int ok = near_colour(staged_pixel(0xFF404040, 0), operations[i].value, operations[i].value, operations[i].value);
    if (!ok) printf("d3d9test: (the operation: %s)\n", operations[i].what);
    all = all && ok;
  }
  check(all, "the operations that multiply, add and subtract");
  /* blends: a red texture over a blue diffuse colour, by the factor's alpha, the diffuse colour's, the texture's, and what the stage was given */
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)red_one);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0x40FFFFFF);
  stage(0, D3DTOP_BLENDFACTORALPHA, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  const int by_factor = near_colour(staged_pixel(0xFF0000FF, 0), 0x40, 0, 0xBF);
  stage(0, D3DTOP_BLENDDIFFUSEALPHA, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  const int by_diffuse = near_colour(staged_pixel(0xC00000FF, 0), 0xC0, 0, 0x3F);
  stage(0, D3DTOP_BLENDCURRENTALPHA, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  const int by_current = near_colour(staged_pixel(0x800000FF, 0), 0x80, 0, 0x7F);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)thin);      /* (alpha 40, colour ff3000) */
  stage(0, D3DTOP_BLENDTEXTUREALPHA, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  const int by_texture = near_colour(staged_pixel(0xFF0000FF, 0), 0x40, 0x0C, 0xBF);
  stage(0, D3DTOP_BLENDTEXTUREALPHAPM, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  check(by_factor && by_diffuse && by_current && by_texture && near_colour(staged_pixel(0xFF000080, 0), 0xFF, 0x30, 0x60), "the operations that blend by an alpha");
  /* three arguments: the factor's part of white and the rest of the diffuse colour; the diffuse colour plus texture times factor */
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)white);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0xFF804020);
  stage(0, D3DTOP_LERP, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG0, D3DTA_TFACTOR);
  const int lerp = near_colour(staged_pixel(0xFF000000, 0), 0x80, 0x40, 0x20);
  stage(0, D3DTOP_MULTIPLYADD, D3DTA_TEXTURE, D3DTA_TFACTOR, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG0, D3DTA_DIFFUSE);
  check(lerp && near_colour(staged_pixel(0xFF101010, 0), 0x90, 0x50, 0x30), "the operations of three arguments");
  /* the dot product of two colours as vectors (each component less a half), times four, in every component */
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)way);      /* (ff8080: half along x) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0xFFC08080);
  stage(0, D3DTOP_DOTPRODUCT3, D3DTA_TEXTURE, D3DTA_TFACTOR, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE);
  check(near_colour(staged_pixel(0xFF000000, 0), 0x81, 0x81, 0x81), "the dot product of two colours");

  /* the temporary register: green is put by, red goes on, and the last stage adds the two */
  reset_stages();
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)green_one);
  IDirect3DDevice9_SetTexture(g_device, 1, (IDirect3DBaseTexture9 *)red_one);
  stage(0, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
  IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_RESULTARG, D3DTA_TEMP);
  stage(1, D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  const int kept = near_colour(staged_pixel(0xFF000040, 0), 0xFF, 0, 0);
  stage(2, D3DTOP_ADD, D3DTA_CURRENT, D3DTA_TEMP, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT);
  check(kept && near_colour(staged_pixel(0xFF000040, 0), 0xFF, 0xFF, 0), "a stage's result put by in the temporary register");

  /* the alpha goes through the stages by their own operations: a quarter, plus a quarter - which the alpha test sees */
  reset_stages();
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0x40FFFFFF);
  stage(0, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_CURRENT);
  stage(1, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT, D3DTOP_ADD, D3DTA_CURRENT, D3DTA_TFACTOR);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, TRUE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x78);
  const int drawn = staged_pixel(0xFF00FF00, 0) == 0x00FF00;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x88);
  const int left_out = staged_pixel(0xFF00FF00, 0) == 0x000000;
  IDirect3DDevice9_SetTextureStageState(g_device, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);      /* (one stage: a quarter) */
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHAREF, 0x48);
  const int one_stage = staged_pixel(0xFF00FF00, 0) == 0x000000;
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
  check(drawn && left_out && one_stage, "the alpha goes through the stages by their alpha operations");

  /* more set-ups of the stages than the device keeps shaders and pipelines for: eighty, each a different choice of which of seven stages add a
   * sixteenth - and the first of them again */
  reset_stages();
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0xFF101010);
  stage(0, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
  int many = 1;
  for (unsigned i = 1; i <= 81 && many; ++i) {
    const unsigned choice = i <= 80 ? i : 1;
    int added = 0;
    for (DWORD n = 1; n < 8; ++n) {
      const int adds = (choice >> (n - 1) & 1) != 0;
      added += adds;
      stage(n, adds ? D3DTOP_ADD : D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_TFACTOR, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT);
    }
    many = near_colour(staged_pixel(0xFF000000, 0), added * 0x10, added * 0x10, added * 0x10);
  }
  check(many, "more set-ups of the stages than the device keeps, one after the other");

  /* the specular colour is added after all the stages */
  reset_stages();
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)grey);
  IDirect3DDevice9_SetTexture(g_device, 1, (IDirect3DBaseTexture9 *)dim);
  stage(1, D3DTOP_ADD, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_CURRENT);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SPECULARENABLE, TRUE);
  check(near_colour(staged_pixel(0xFF808080, 0x00100000), 0x70, 0x60, 0x60), "the specular colour is added after the stages");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_SPECULARENABLE, FALSE);

  /* D3DTOP_PREMODULATE: the stage passes on its first argument, and the stage after multiplies the D3DTA_CURRENT it reads by its own texture */
  reset_stages();
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)grey);
  IDirect3DDevice9_SetTexture(g_device, 1, (IDirect3DBaseTexture9 *)bright);      /* 0xc0 */
  stage(0, D3DTOP_PREMODULATE, D3DTA_DIFFUSE, D3DTA_CURRENT, D3DTOP_PREMODULATE, D3DTA_DIFFUSE, D3DTA_CURRENT);
  stage(1, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT);
  DWORD passes = 0;
  const int premul_cap = (caps.TextureOpCaps & D3DTEXOPCAPS_PREMODULATE) != 0;
  const HRESULT premul_valid = IDirect3DDevice9_ValidateDevice(g_device, &passes);
  const DWORD premul_pixel = staged_pixel(0xFF404040, 0);
  if (!premul_cap || premul_valid != D3D_OK || passes != 1 || !near_colour(premul_pixel, 0x30, 0x30, 0x30))
    printf("d3d9test: (PREMODULATE: pixel %06lx, caps %d, ValidateDevice %08lx passes %lu)\n", (unsigned long)premul_pixel, premul_cap, (unsigned long)premul_valid, (unsigned long)passes);
  check(premul_cap && premul_valid == D3D_OK && passes == 1 && near_colour(premul_pixel, 0x30, 0x30, 0x30),
        "D3DTOP_PREMODULATE: the stage passes on its first argument, and the next stage multiplies the current colour by its texture");

  reset_stages();
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_TEXTUREFACTOR, 0xFFFFFFFF);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_CCW);
  IDirect3DTexture9_Release(grey); IDirect3DTexture9_Release(dim); IDirect3DTexture9_Release(red_one); IDirect3DTexture9_Release(step); IDirect3DTexture9_Release(green_one);
  IDirect3DTexture9_Release(white); IDirect3DTexture9_Release(bright); IDirect3DTexture9_Release(thin); IDirect3DTexture9_Release(way); IDirect3DTexture9_Release(four);
}

static void test_render_to_texture(void) {
  IDirect3DTexture9 *target = NULL;
  IDirect3DSurface9 *surface = NULL, *back = NULL, *depth = NULL;
  HRESULT hr = IDirect3DDevice9_CreateTexture(g_device, 16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &target, NULL);
  if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(target, 0, &surface);
  if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTarget(g_device, 0, &back);
  if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetDepthStencilSurface(g_device, &depth);
  check(SUCCEEDED(hr) && target && surface && back && depth, "a texture to draw into, its surface, and the device's own target and depth buffer");
  if (FAILED(hr)) return;
  /* into the texture: all blue, with a red rectangle in its left half; no depth buffer (it has another size) */
  IDirect3DDevice9_SetDepthStencilSurface(g_device, NULL);
  check(IDirect3DDevice9_SetRenderTarget(g_device, 0, surface) == D3D_OK, "SetRenderTarget");
  D3DVIEWPORT9 viewport;
  memset(&viewport, 0, sizeof viewport);
  IDirect3DDevice9_GetViewport(g_device, &viewport);
  check(viewport.Width == 16 && viewport.Height == 16, "the viewport is the new target's size");
  IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
  screen_quad(0, 0, 8, 16, 0.5f, 0xFFFF0000);
  /* back to the back buffer, with the texture on a rectangle */
  IDirect3DDevice9_SetRenderTarget(g_device, 0, back);
  IDirect3DDevice9_SetDepthStencilSurface(g_device, depth);
  IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)target);
  clear(0xFF000000);
  textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
  read_back();
  check(pixel(8, 32) == 0xFF0000 && pixel(56, 32) == 0x0000FF, "what was drawn into the texture is sampled from it");
  /* the texture's pixels fetched into a surface in memory */
  IDirect3DSurface9 *memory = NULL;
  D3DLOCKED_RECT locked;
  DWORD first = 0, last = 0;
  if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, 16, 16, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, NULL)) && memory &&
      SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(g_device, surface, memory)) && SUCCEEDED(IDirect3DSurface9_LockRect(memory, &locked, NULL, D3DLOCK_READONLY))) {
    first = *(const DWORD *)locked.pBits;
    last = ((const DWORD *)((const BYTE *)locked.pBits + 15 * locked.Pitch))[15];
    IDirect3DSurface9_UnlockRect(memory);
  }
  check(first == 0xFFFF0000 && last == 0xFF0000FF, "GetRenderTargetData into a surface in memory");
  if (memory) IDirect3DSurface9_Release(memory);
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  IDirect3DSurface9_Release(depth);
  IDirect3DSurface9_Release(back);
  IDirect3DSurface9_Release(surface);
  IDirect3DTexture9_Release(target);
}

/* A pixel of a multisampled target: the whole of it resolved into an ordinary target of its size, then fetched through GetRenderTargetData. */
static DWORD resolved_pixel(IDirect3DSurface9 *target, int x, int y) {
  D3DSURFACE_DESC desc;
  IDirect3DSurface9 *single = NULL, *memory = NULL;
  DWORD p = 0xDEADBEEF;
  if (FAILED(IDirect3DSurface9_GetDesc(target, &desc))) return p;
  if (SUCCEEDED(IDirect3DDevice9_CreateRenderTarget(g_device, desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &single, NULL)) && single &&
      SUCCEEDED(IDirect3DDevice9_StretchRect(g_device, target, NULL, single, NULL, D3DTEXF_NONE)) &&
      SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &memory, NULL)) && memory &&
      SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(g_device, single, memory))) {
    D3DLOCKED_RECT locked;
    if (SUCCEEDED(IDirect3DSurface9_LockRect(memory, &locked, NULL, D3DLOCK_READONLY)) && locked.pBits) {
      p = ((const DWORD *)((const BYTE *)locked.pBits + (size_t)y * locked.Pitch))[x];
      IDirect3DSurface9_UnlockRect(memory);
    }
  }
  if (memory) IDirect3DSurface9_Release(memory);
  if (single) IDirect3DSurface9_Release(single);
  return p;
}

static void test_multisample(void) {
  /* CheckDeviceMultiSampleType: the maskable types the adapter has samples of, one quality level each (the standard pattern); NONMASKABLE has one level
   * for each sample count; 16 bits of depth and compressed formats have none; 15 samples is a type Windows does not have. */
  DWORD levels = 0;
  HRESULT hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, D3DMULTISAMPLE_NONE, &levels);
  check(hr == D3D_OK && levels == 1, "CheckDeviceMultiSampleType: NONE, one quality level");
  levels = 0;
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, D3DMULTISAMPLE_4_SAMPLES, &levels);
  check(hr == D3D_OK && levels == 1, "... 4 samples, one quality level");
  levels = 0;
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_D24S8, TRUE, D3DMULTISAMPLE_2_SAMPLES, &levels);
  check(hr == D3D_OK && levels == 1, "... 2 samples of D24S8");
  levels = 0;
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_8_SAMPLES, &levels);
  check(hr == D3D_OK && levels == 1, "... 8 samples of A8R8G8B8");
  levels = 99;
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, D3DMULTISAMPLE_15_SAMPLES, &levels);
  check(hr == D3DERR_NOTAVAILABLE && levels == 1, "... 15 samples is not there (one quality level said)");
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_UNKNOWN, TRUE, D3DMULTISAMPLE_NONE, &levels);
  check(hr == D3DERR_INVALIDCALL, "... an unknown format is refused");
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, (D3DMULTISAMPLE_TYPE)17, &levels);
  check(hr == D3DERR_INVALIDCALL, "... a type past 16 is refused");
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_DXT5, TRUE, D3DMULTISAMPLE_4_SAMPLES, &levels);
  check(hr == D3DERR_NOTAVAILABLE, "... DXT5 has no samples");
  levels = 0;
  hr = IDirect3D9_CheckDeviceMultiSampleType(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, D3DMULTISAMPLE_NONMASKABLE, &levels);
  check(hr == D3D_OK && levels >= 1, "... NONMASKABLE: one quality level for each sample count");

  /* targets and depth buffers */
  IDirect3DSurface9 *ms = NULL, *bad = NULL, *memory = NULL, *ms_depth = NULL, *other_depth = NULL, *source = NULL, *back = NULL;
  D3DSURFACE_DESC desc;
  memset(&desc, 0, sizeof desc);
  hr = IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &ms, NULL);
  if (SUCCEEDED(hr) && ms) IDirect3DSurface9_GetDesc(ms, &desc);
  check(hr == D3D_OK && ms && desc.Width == SIZE && desc.Height == SIZE && desc.MultiSampleType == D3DMULTISAMPLE_4_SAMPLES && desc.MultiSampleQuality == 0,
        "CreateRenderTarget: 4 samples, quality 0");
  check(IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 1, FALSE, &bad, NULL) == D3DERR_INVALIDCALL,
        "... quality 1 is refused");
  check(IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0, TRUE, &bad, NULL) == D3DERR_INVALIDCALL,
        "... a lockable multisampled target is refused");
  check(IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, (D3DMULTISAMPLE_TYPE)3, 0, FALSE, &bad, NULL) == D3DERR_INVALIDCALL,
        "... a sample count the adapter does not have is refused");
  check(IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_DXT5, D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &bad, NULL) == D3DERR_INVALIDCALL,
        "... a compressed multisampled target is refused");
  if (ms) {
    D3DLOCKED_RECT locked;
    HDC dc = NULL;
    check(IDirect3DSurface9_LockRect(ms, &locked, NULL, 0) == D3DERR_INVALIDCALL && IDirect3DSurface9_GetDC(ms, &dc) == D3DERR_INVALIDCALL,
          "... it cannot be locked nor have its DC");
    if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, NULL)) && memory) {
      check(IDirect3DDevice9_GetRenderTargetData(g_device, ms, memory) == D3DERR_INVALIDCALL, "... nor fetched with GetRenderTargetData");
      check(IDirect3DDevice9_UpdateSurface(g_device, memory, NULL, ms, NULL) == D3DERR_INVALIDCALL, "... nor written with UpdateSurface");
    }
  }
  check(IDirect3DDevice9_CreateDepthStencilSurface(g_device, SIZE, SIZE, D3DFMT_D24S8, D3DMULTISAMPLE_4_SAMPLES, 0, TRUE, &ms_depth, NULL) == D3D_OK && ms_depth,
        "CreateDepthStencilSurface: 4 samples of D24S8");
  check(IDirect3DDevice9_CreateDepthStencilSurface(g_device, SIZE, SIZE, D3DFMT_D16, D3DMULTISAMPLE_4_SAMPLES, 0, TRUE, &bad, NULL) == D3DERR_INVALIDCALL,
        "... D16 has no samples");

  if (ms && ms_depth) {
    IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    check(IDirect3DDevice9_SetRenderTarget(g_device, 0, ms) == D3D_OK && IDirect3DDevice9_SetDepthStencilSurface(g_device, ms_depth) == D3D_OK &&
          IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFFFF0000, 1.0f, 0) == D3D_OK,
          "a multisampled target and depth buffer are set and cleared");
    /* coverage: a green quad over half of pixel 8 and pixel 48, red elsewhere; the whole of a pixel in the middle is green, the covered edge pixels are
     * a blend of the two (the samples the triangle covers are green, the rest red), every sample in the same colour where the quad covers all or none */
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_BeginScene(g_device);
    screen_quad(8.25f, 0, 48.25f, SIZE, 0.5f, 0xFF00FF00);
    IDirect3DDevice9_EndScene(g_device);
    const DWORD outside = resolved_pixel(ms, 0, 32) & 0xFFFFFF, inside = resolved_pixel(ms, 32, 32) & 0xFFFFFF, edge = resolved_pixel(ms, 8, 32) & 0xFFFFFF;
    check(outside == 0xFF0000 && inside == 0x00FF00, "resolved pixels: red outside the quad, green inside it");
    check(red(edge) > 0 && green(edge) > 0, "... an edge pixel mixes the samples the triangle covers and those it does not");
    /* depth: three quads one over another at different depths; the nearest (green, 0.2) wins */
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
    IDirect3DDevice9_BeginScene(g_device);
    screen_quad(0, 0, SIZE, SIZE, 0.9f, 0xFF0000FF);
    screen_quad(0, 0, SIZE, SIZE, 0.2f, 0xFF00FF00);
    screen_quad(0, 0, SIZE, SIZE, 0.8f, 0xFFFF0000);
    IDirect3DDevice9_EndScene(g_device);
    check((resolved_pixel(ms, 32, 32) & 0xFFFFFF) == 0x00FF00, "a multisampled depth buffer keeps the nearest of three quads");
    /* a single-sampled source into a multisampled target through StretchRect */
    if (SUCCEEDED(IDirect3DDevice9_CreateRenderTarget(g_device, SIZE, SIZE, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &source, NULL)) && source) {
      IDirect3DDevice9_ColorFill(g_device, source, NULL, 0xFF0000FF);
      check(IDirect3DDevice9_StretchRect(g_device, source, NULL, ms, NULL, D3DTEXF_NONE) == D3D_OK && (resolved_pixel(ms, 32, 32) & 0xFFFFFF) == 0x0000FF,
            "StretchRect from a single-sampled target into a multisampled one");
    }
    /* a depth buffer with another sample type than the target is refused */
    if (SUCCEEDED(IDirect3DDevice9_CreateDepthStencilSurface(g_device, SIZE, SIZE, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &other_depth, NULL)) && other_depth) {
      check(IDirect3DDevice9_SetDepthStencilSurface(g_device, other_depth) == D3D_OK &&
            IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_ZBUFFER, 0, 1.0f, 0) == D3DERR_INVALIDCALL,
            "Clear of a single-sampled depth buffer against a multisampled target is refused");
    }
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    if (back) IDirect3DDevice9_SetRenderTarget(g_device, 0, back);
  }
  if (other_depth) IDirect3DSurface9_Release(other_depth);
  if (source) IDirect3DSurface9_Release(source);
  if (back) IDirect3DSurface9_Release(back);
  if (ms_depth) IDirect3DSurface9_Release(ms_depth);
  if (memory) IDirect3DSurface9_Release(memory);
  if (bad) IDirect3DSurface9_Release(bad);
  if (ms) IDirect3DSurface9_Release(ms);
}

static void test_present_and_reset(void) {
  clear(0xFF2040C0);
  check(IDirect3DDevice9_Present(g_device, NULL, NULL, NULL, NULL) == D3D_OK, "Present");
  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof pp);
  pp.BackBufferWidth = 96;
  pp.BackBufferHeight = 48;
  pp.BackBufferFormat = D3DFMT_X8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = g_window;
  pp.Windowed = TRUE;
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
  IDirect3DSurface9 *back = NULL;
  D3DSURFACE_DESC desc;
  DWORD z = 9;
  memset(&desc, 0, sizeof desc);
  HRESULT hr = IDirect3DDevice9_Reset(g_device, &pp);
  if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back) IDirect3DSurface9_GetDesc(back, &desc);
  IDirect3DDevice9_GetRenderState(g_device, D3DRS_ZENABLE, &z);
  check(hr == D3D_OK && desc.Width == 96 && desc.Height == 48 && z == D3DZB_FALSE, "Reset: a back buffer of the new size, the states as a new device has them (no depth buffer now)");
  if (back) IDirect3DSurface9_Release(back);
  check(IDirect3DDevice9_GetDepthStencilSurface(g_device, &back) == D3DERR_NOTFOUND, "... and no depth buffer to get");
  /* a multisampled swap chain with its own depth buffer: Reset, Clear, Present resolves the back buffer for the display */
  memset(&pp, 0, sizeof pp);
  pp.BackBufferWidth = SIZE;
  pp.BackBufferHeight = SIZE;
  pp.BackBufferFormat = D3DFMT_X8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = g_window;
  pp.Windowed = TRUE;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D24S8;
  pp.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES;
  pp.MultiSampleQuality = 0;
  memset(&desc, 0, sizeof desc);
  hr = IDirect3DDevice9_Reset(g_device, &pp);
  back = NULL;
  if (SUCCEEDED(hr) && SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back) IDirect3DSurface9_GetDesc(back, &desc);
  check(hr == D3D_OK && desc.Width == SIZE && desc.Height == SIZE && desc.MultiSampleType == D3DMULTISAMPLE_4_SAMPLES && desc.MultiSampleQuality == 0,
        "Reset: a 4-sample back buffer and auto depth buffer");
  check(IDirect3DDevice9_Clear(g_device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF00FF00, 1.0f, 0) == D3D_OK &&
        IDirect3DDevice9_Present(g_device, NULL, NULL, NULL, NULL) == D3D_OK,
        "... cleared and presented (the back buffer resolved for the display)");
  if (back) IDirect3DSurface9_Release(back);
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
  check(IDirect3DDevice9_Reset(g_device, &pp) == D3DERR_INVALIDCALL && IDirect3DDevice9_TestCooperativeLevel(g_device) == D3DERR_DEVICENOTRESET,
        "... a lockable multisampled back buffer is refused and leaves the device not reset");
}

/* ---- cube and volume textures ------------------------------------------------------------------------------------------------------------------------------------------ */

typedef struct { float x, y, z, rhw; DWORD colour; float u, v, w; } ScreenTex3Vertex;      /* D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0) */
/* A quad over the middle of the target whose texture coordinates are (u, v, w) at every corner; the pixel in its middle. */
static DWORD lookup_quad(float u, float v, float w) {
  const ScreenTex3Vertex q[4] = {{16, 16, 0.5f, 1, 0xFFFFFFFF, u, v, w}, {48, 16, 0.5f, 1, 0xFFFFFFFF, u, v, w}, {16, 48, 0.5f, 1, 0xFFFFFFFF, u, v, w}, {48, 48, 0.5f, 1, 0xFFFFFFFF, u, v, w}};
  clear(0xFF000000);
  IDirect3DDevice9_BeginScene(g_device);
  IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0));
  IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
  IDirect3DDevice9_EndScene(g_device);
  return read_back() ? pixel(32, 32) : 0xDEADBEEF;
}

static void test_cube_and_volume(void) {
  IDirect3DPixelShader9 *ps_cube = NULL, *ps_volume = NULL;
  DWORD z_enable = TRUE;
  IDirect3DDevice9_GetRenderState(g_device, D3DRS_ZENABLE, &z_enable);
  check(IDirect3DDevice9_CreatePixelShader(g_device, g_ps_cube_ps_2_0, &ps_cube) == D3D_OK && ps_cube &&
        IDirect3DDevice9_CreatePixelShader(g_device, g_ps_volume_ps_2_0, &ps_volume) == D3D_OK && ps_volume, "CreatePixelShader of shaders with dcl_cube and dcl_volume");
  if (!ps_cube || !ps_volume) goto done;
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, FALSE);

  /* A cube of 4 x 4 faces with all its levels, each face its own colour (face by face, through LockRect of each face's top level and through its surfaces' LockRect). */
  {
    static const DWORD faces[6] = {0xFFFF0000u, 0xFF00FFFFu, 0xFF00FF00u, 0xFFFF00FFu, 0xFF0000FFu, 0xFFFFFF00u};      /* +X red, -X cyan, +Y green, -Y magenta, +Z blue, -Z yellow */
    IDirect3DCubeTexture9 *cube = NULL;
    HRESULT hr = IDirect3DDevice9_CreateCubeTexture(g_device, 4, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cube, NULL);
    check(hr == D3D_OK && cube && IDirect3DCubeTexture9_GetLevelCount(cube) == 3 && IDirect3DCubeTexture9_GetType(cube) == D3DRTYPE_CUBETEXTURE, "CreateCubeTexture: a cube of three levels");
    if (cube) {
      int locked_all = 1;
      for (UINT f = 0; f < 6; ++f) {
        D3DLOCKED_RECT locked;
        if (f % 2 == 0) {
          if (FAILED(IDirect3DCubeTexture9_LockRect(cube, (D3DCUBEMAP_FACES)f, 0, &locked, NULL, 0)) || !locked.pBits) { locked_all = 0; continue; }
          for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) ((DWORD *)((BYTE *)locked.pBits + y * locked.Pitch))[x] = faces[f];
          IDirect3DCubeTexture9_UnlockRect(cube, (D3DCUBEMAP_FACES)f, 0);
        } else {
          IDirect3DSurface9 *surface = NULL;
          D3DSURFACE_DESC desc;
          if (FAILED(IDirect3DCubeTexture9_GetCubeMapSurface(cube, (D3DCUBEMAP_FACES)f, 0, &surface)) || !surface || FAILED(IDirect3DSurface9_GetDesc(surface, &desc)) || desc.Width != 4 ||
              FAILED(IDirect3DSurface9_LockRect(surface, &locked, NULL, 0)) || !locked.pBits) { locked_all = 0; if (surface) IDirect3DSurface9_Release(surface); continue; }
          for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) ((DWORD *)((BYTE *)locked.pBits + y * locked.Pitch))[x] = faces[f];
          IDirect3DSurface9_UnlockRect(surface);
          IDirect3DSurface9_Release(surface);
        }
        /* (a smaller level too: kept by the program, the kernel samples the first) */
        if (SUCCEEDED(IDirect3DCubeTexture9_LockRect(cube, (D3DCUBEMAP_FACES)f, 1, &locked, NULL, 0)) && locked.pBits) {
          for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) ((DWORD *)((BYTE *)locked.pBits + y * locked.Pitch))[x] = 0xFF000000u;
          IDirect3DCubeTexture9_UnlockRect(cube, (D3DCUBEMAP_FACES)f, 1);
        } else locked_all = 0;
      }
      check(locked_all, "LockRect and UnlockRect of each face and level, and a face's surface");
      IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)cube);
      IDirect3DDevice9_SetPixelShader(g_device, ps_cube);
      static const float directions[6][3] = {{1, 0.2f, 0.1f}, {-1, 0.1f, 0.2f}, {0.2f, 1, 0.1f}, {0.1f, -1, 0.2f}, {0.2f, 0.1f, 1}, {0.1f, 0.2f, -1}};
      int good = 0;
      for (int f = 0; f < 6; ++f) {
        const DWORD got = lookup_quad(directions[f][0], directions[f][1], directions[f][2]);
        if (got == (faces[f] & 0xFFFFFF)) ++good;
        else printf("d3d9test: (cube face %d: got %06lx, wanted %06lx)\n", f, (unsigned long)got, (unsigned long)(faces[f] & 0xFFFFFF));
      }
      check(good == 6, "a cube map sampled by direction from a program's pixel shader: each of the six faces");
      IDirect3DBaseTexture9 *bound = NULL;
      IDirect3DDevice9_GetTexture(g_device, 0, &bound);
      check(bound == (IDirect3DBaseTexture9 *)cube, "GetTexture gives back the cube");
      if (bound) IDirect3DBaseTexture9_Release(bound);
      /* ... and from the fixed function's stages (SELECTARG1 of the texture: a cube sampler there too) */
      IDirect3DDevice9_SetPixelShader(g_device, NULL);
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      int fixed_good = 0;
      for (int f = 0; f < 6; ++f)
        if (lookup_quad(directions[f][0], directions[f][1], directions[f][2]) == (faces[f] & 0xFFFFFF)) ++fixed_good;
      const DWORD along_z = lookup_quad(0, 0, 1), along_minus_x = lookup_quad(-1, 0, 0);
      if (along_z != 0x0000FF || along_minus_x != 0x00FFFF) printf("d3d9test: (cube along +z %06lx, along -x %06lx)\n", (unsigned long)along_z, (unsigned long)along_minus_x);
      check(fixed_good == 6 && along_z == 0x0000FF && along_minus_x == 0x00FFFF,
            "a cube map sampled by direction from the fixed-function stages: each of the six faces, and along the axes");
      IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      IDirect3DDevice9_SetPixelShader(g_device, ps_cube);
      IDirect3DDevice9_SetTexture(g_device, 0, NULL);
      const DWORD blank = lookup_quad(1, 0, 0);
      check(blank == 0xFFFFFF, "a cube sampler with no texture set samples white");
      IDirect3DCubeTexture9_Release(cube);
    }
  }

  /* A volume of 2 x 2 x 4, filled through LockBox, sampled at the middle of each slice. */
  {
    static const DWORD colours[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u};
    IDirect3DVolumeTexture9 *volume = NULL;
    HRESULT hr = IDirect3DDevice9_CreateVolumeTexture(g_device, 2, 2, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &volume, NULL);
    D3DVOLUME_DESC desc;
    memset(&desc, 0, sizeof desc);
    if (volume) IDirect3DVolumeTexture9_GetLevelDesc(volume, 0, &desc);
    check(hr == D3D_OK && volume && desc.Depth == 4 && desc.Width == 2 && IDirect3DVolumeTexture9_GetType(volume) == D3DRTYPE_VOLUMETEXTURE, "CreateVolumeTexture and its level's description");
    if (volume) {
      D3DLOCKED_BOX box;
      int filled = SUCCEEDED(IDirect3DVolumeTexture9_LockBox(volume, 0, &box, NULL, 0)) && box.pBits;
      if (filled) {
        for (int z = 0; z < 4; ++z) for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) ((DWORD *)((BYTE *)box.pBits + z * box.SlicePitch + y * box.RowPitch))[x] = colours[z];
        IDirect3DVolumeTexture9_UnlockBox(volume, 0);
      }
      check(filled, "LockBox and UnlockBox");
      IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)volume);
      IDirect3DDevice9_SetPixelShader(g_device, ps_volume);
      int good = 0;
      for (int z = 0; z < 4; ++z) {
        const DWORD got = lookup_quad(0.5f, 0.5f, (z + 0.5f) / 4);
        if (got == (colours[z] & 0xFFFFFF)) ++good;
        else printf("d3d9test: (volume slice %d: got %06lx)\n", z, (unsigned long)got);
      }
      check(good == 4, "a volume texture sampled at the middle of each slice");
      IDirect3DDevice9_SetTexture(g_device, 0, NULL);
      IDirect3DVolumeTexture9_Release(volume);
    }
  }
done:
  IDirect3DDevice9_SetPixelShader(g_device, NULL);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, z_enable);
  if (ps_cube) IDirect3DPixelShader9_Release(ps_cube);
  if (ps_volume) IDirect3DPixelShader9_Release(ps_volume);
}

/* ---- compressed textures ----------------------------------------------------------------------------------------------------------------------------------------------- */

/* An 8 x 8 texture of four blocks (red, green / blue, white): DXT1 is the colour block alone, DXT3 and DXT5 an alpha block of opaque before it. */
static void fill_blocks(BYTE *rows, INT pitch, D3DFORMAT format) {
  static const WORD colours[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
  const UINT size = format == D3DFMT_DXT1 ? 8 : 16;
  for (int b = 0; b < 4; ++b) {
    BYTE *block = rows + (b / 2) * pitch + (b % 2) * size;
    memset(block, 0, size);
    BYTE *colour = block + size - 8;
    if (format == D3DFMT_DXT3) memset(block, 0xFF, 8);
    if (format == D3DFMT_DXT5) { block[0] = 255; block[1] = 255; }      /* (both alphas 255: every index is opaque) */
    colour[0] = (BYTE)colours[b]; colour[1] = (BYTE)(colours[b] >> 8); colour[2] = (BYTE)colours[b]; colour[3] = (BYTE)(colours[b] >> 8);
  }
}
static void test_compressed(void) {
  const D3DFORMAT formats[3] = {D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5};
  const char *names[3] = {"DXT1", "DXT3", "DXT5"};
  for (int i = 0; i < 3; ++i) {
    char what[160];
    IDirect3DTexture9 *texture = NULL;
    const HRESULT ok = IDirect3D9_CheckDeviceFormat(g_d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, formats[i]);
    HRESULT hr = IDirect3DDevice9_CreateTexture(g_device, 8, 8, 1, 0, formats[i], D3DPOOL_MANAGED, &texture, NULL);
    D3DLOCKED_RECT locked;
    int filled = SUCCEEDED(hr) && texture && SUCCEEDED(IDirect3DTexture9_LockRect(texture, 0, &locked, NULL, 0)) && locked.pBits && locked.Pitch == (formats[i] == D3DFMT_DXT1 ? 16 : 32);
    if (filled) { fill_blocks(locked.pBits, locked.Pitch, formats[i]); IDirect3DTexture9_UnlockRect(texture, 0); }
    snprintf(what, sizeof what, "a %s texture of 8 x 8 (CheckDeviceFormat, CreateTexture, LockRect with a pitch of a row of blocks)", names[i]);
    check(ok == D3D_OK && filled, what);
    if (filled) {
      IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)texture);
      clear(0xFF000000);
      textured_quad(0, 0, 64, 64, 0xFFFFFFFF);
      read_back();
      snprintf(what, sizeof what, "the %s texture's four blocks on a rectangle", names[i]);
      if (!(pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF))
        printf("d3d9test: (the four corners are %06lx %06lx %06lx %06lx)\n", (unsigned long)pixel(8, 8), (unsigned long)pixel(56, 8), (unsigned long)pixel(8, 56), (unsigned long)pixel(56, 56));
      check(pixel(8, 8) == 0xFF0000 && pixel(56, 8) == 0x00FF00 && pixel(8, 56) == 0x0000FF && pixel(56, 56) == 0xFFFFFF, what);
      IDirect3DDevice9_SetTexture(g_device, 0, NULL);
    }
    if (texture) IDirect3DTexture9_Release(texture);
  }
  IDirect3DSurface9 *target = NULL;
  check(FAILED(IDirect3DDevice9_CreateRenderTarget(g_device, 8, 8, D3DFMT_DXT1, D3DMULTISAMPLE_NONE, 0, FALSE, &target, NULL)) && !target, "a DXT1 render target is refused");
}

/* ---- vertex declaration types and instancing ---------------------------------------------------------------------------------------------------------------------------- */

/* A depth texture as a shadow map: a lookup compares its third coordinate with the depths drawn into the texture - 1 where the coordinate is no farther,
 * 0 where it is - in all four channels, through a pixel shader 2.0 (texld and the projected texldp) and a pixel shader 1.1 (tex). */
static void test_depth_texture_lookup(void) {
  static const DWORD lookup_ps[] = {
      0xFFFF0200,                                                      /* ps_2_0 */
      0x0200001F, 0x80000000, 0xB00F0000,                              /* dcl t0 */
      0x0200001F, 0x90000000, 0xA00F0800,                              /* dcl_2d s0 */
      0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800,                  /* texld r0, t0, s0 */
      0x02000001, 0x800F0800, 0x80E40000,                              /* mov oC0, r0 */
      0x0000FFFF};
  static const DWORD projected_ps[] = {
      0xFFFF0200,                                                      /* ps_2_0 */
      0x0200001F, 0x80000000, 0xB00F0000,                              /* dcl t0 */
      0x0200001F, 0x90000000, 0xA00F0800,                              /* dcl_2d s0 */
      0x03010042, 0x800F0000, 0xB0E40000, 0xA0E40800,                  /* texldp r0, t0, s0 */
      0x02000001, 0x800F0800, 0x80E40000,                              /* mov oC0, r0 */
      0x0000FFFF};
  static const DWORD stage_ps[] = {
      0xFFFF0101,                                                      /* ps_1_1 */
      0x00000042, 0xB00F0000,                                          /* tex t0 */
      0x00000001, 0x800F0000, 0xB0E40000,                              /* mov r0, t0 */
      0x0000FFFF};
  IDirect3D9 *d3d = NULL;
  IDirect3DDevice9_GetDirect3D(g_device, &d3d);
  const HRESULT available = d3d ? IDirect3D9_CheckDeviceFormat(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, D3DFMT_D24X8) : E_FAIL;
  if (d3d) IDirect3D9_Release(d3d);
  IDirect3DTexture9 *shadow = NULL;
  IDirect3DSurface9 *shadow_surface = NULL, *old_depth = NULL;
  IDirect3DPixelShader9 *lookup = NULL, *projected = NULL, *stage = NULL;
  check(available == D3D_OK && IDirect3DDevice9_CreateTexture(g_device, SIZE, SIZE, 1, D3DUSAGE_DEPTHSTENCIL, D3DFMT_D24X8, D3DPOOL_DEFAULT, &shadow, NULL) == D3D_OK && shadow &&
        IDirect3DTexture9_GetSurfaceLevel(shadow, 0, &shadow_surface) == D3D_OK && shadow_surface, "a depth texture (D3DFMT_D24X8, D3DUSAGE_DEPTHSTENCIL) and its level");
  IDirect3DDevice9_CreatePixelShader(g_device, lookup_ps, &lookup);
  IDirect3DDevice9_CreatePixelShader(g_device, projected_ps, &projected);
  IDirect3DDevice9_CreatePixelShader(g_device, stage_ps, &stage);
  if (shadow && shadow_surface && lookup && projected && stage) {
    typedef struct { float x, y, z, rhw; DWORD colour; } Flat;
    typedef struct { float x, y, z, rhw; float u, v, r, q; } Looked;
    /* the depths: 1 everywhere, 0.5 in the left half */
    IDirect3DDevice9_GetDepthStencilSurface(g_device, &old_depth);
    IDirect3DDevice9_SetDepthStencilSurface(g_device, shadow_surface);
    IDirect3DDevice9_SetVertexShader(g_device, NULL);
    IDirect3DDevice9_SetPixelShader(g_device, NULL);
    IDirect3DDevice9_SetTexture(g_device, 0, NULL);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZWRITEENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_ALWAYS);
    clear(0xFF000000);
    const Flat half[4] = {{0, 0, 0.5f, 1, 0xFF404040}, {SIZE / 2, 0, 0.5f, 1, 0xFF404040}, {0, SIZE, 0.5f, 1, 0xFF404040}, {SIZE / 2, SIZE, 0.5f, 1, 0xFF404040}};
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, half, sizeof half[0]);
    IDirect3DDevice9_SetDepthStencilSurface(g_device, old_depth);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    /* the lookups: the whole target reads the whole texture; the third coordinate 0.75 in the top half and 0.25 in the bottom half */
    IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)shadow);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
    IDirect3DPixelShader9 *shaders[3] = {lookup, projected, stage};
    static const char *const names[3] = {"a depth texture's lookup compares the third coordinate with the depths (texld)", "... divided by the fourth first (texldp)",
                                         "... and in a pixel shader 1.1 (tex)"};
    for (int k = 0; k < 3; ++k) {
      const float q = k == 1 ? 2.0f : 1.0f;      /* (texldp: every coordinate is twice what it means) */
      Looked quad[8];
      for (int band = 0; band < 2; ++band) {
        const float y0 = band ? SIZE / 2.0f : 0.0f, y1 = y0 + SIZE / 2.0f, r = band ? 0.25f : 0.75f;
        const Looked corners[4] = {{0, y0, 0, 1, 0, y0 / SIZE * q, r * q, q}, {SIZE, y0, 0, 1, q, y0 / SIZE * q, r * q, q},
                                   {0, y1, 0, 1, 0, y1 / SIZE * q, r * q, q}, {SIZE, y1, 0, 1, q, y1 / SIZE * q, r * q, q}};
        memcpy(quad + band * 4, corners, sizeof corners);
      }
      IDirect3DDevice9_SetPixelShader(g_device, shaders[k]);
      clear(0xFF000080);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad + 4, sizeof quad[0]);
      read_back();
      /* (0.75 against 0.5 on the left: farther, 0; against 1 on the right: 1; 0.25 is nearer than both) */
      check(pixel(8, 8) == 0x000000 && pixel(56, 8) == 0xFFFFFF && pixel(8, 56) == 0xFFFFFF && pixel(56, 56) == 0xFFFFFF, names[k]);
    }
    IDirect3DDevice9_SetPixelShader(g_device, NULL);
    IDirect3DDevice9_SetTexture(g_device, 0, NULL);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
  } else {
    check(0, "the depth texture's shaders");
  }
  if (old_depth) IDirect3DSurface9_Release(old_depth);
  if (lookup) IDirect3DPixelShader9_Release(lookup);
  if (projected) IDirect3DPixelShader9_Release(projected);
  if (stage) IDirect3DPixelShader9_Release(stage);
  if (shadow_surface) IDirect3DSurface9_Release(shadow_surface);
  if (shadow) IDirect3DTexture9_Release(shadow);
}

/* The shadow-map depth formats of Direct3D 9 (INTZ, DF24, DF16): a depth texture of one is made with D3DUSAGE_DEPTHSTENCIL and looked up with
 * comparison, as a depth texture of D24X8 is. */
static void test_shadow_formats(void) {
  static const DWORD lookup_ps[] = {
      0xFFFF0200,                                                      /* ps_2_0 */
      0x0200001F, 0x80000000, 0xB00F0000,                              /* dcl t0 */
      0x0200001F, 0x90000000, 0xA00F0800,                              /* dcl_2d s0 */
      0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800,                  /* texld r0, t0, s0 */
      0x02000001, 0x800F0800, 0x80E40000,                              /* mov oC0, r0 */
      0x0000FFFF};
  const D3DFORMAT formats[3] = {MAKEFOURCC('I', 'N', 'T', 'Z'), MAKEFOURCC('D', 'F', '2', '4'), MAKEFOURCC('D', 'F', '1', '6')};
  const char *const names[3] = {"INTZ", "DF24", "DF16"};
  typedef struct { float x, y, z, rhw; DWORD colour; } Flat;
  typedef struct { float x, y, z, rhw; float u, v, r, q; } Looked;
  IDirect3DPixelShader9 *lookup = NULL;
  IDirect3D9 *d3d = NULL;
  IDirect3DDevice9_CreatePixelShader(g_device, lookup_ps, &lookup);
  IDirect3DDevice9_GetDirect3D(g_device, &d3d);
  if (!lookup || !d3d) {
    check(0, "a pixel shader for the shadow-map depth formats");
    if (lookup) IDirect3DPixelShader9_Release(lookup);
    if (d3d) IDirect3D9_Release(d3d);
    return;
  }
  for (int i = 0; i < 3; ++i) {
    char what[160];
    const HRESULT available = IDirect3D9_CheckDeviceFormat(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, formats[i]);
    IDirect3DTexture9 *shadow = NULL;
    IDirect3DSurface9 *surface = NULL;
    HRESULT hr = IDirect3DDevice9_CreateTexture(g_device, SIZE, SIZE, 1, D3DUSAGE_DEPTHSTENCIL, formats[i], D3DPOOL_DEFAULT, &shadow, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(shadow, 0, &surface);
    snprintf(what, sizeof what, "a %s shadow-map depth texture (CheckDeviceFormat, CreateTexture, its level)", names[i]);
    check(available == D3D_OK && SUCCEEDED(hr) && surface, what);
    if (SUCCEEDED(hr) && surface) {
      IDirect3DSurface9 *old_depth = NULL;
      IDirect3DDevice9_GetDepthStencilSurface(g_device, &old_depth);
      IDirect3DDevice9_SetDepthStencilSurface(g_device, surface);
      IDirect3DDevice9_SetVertexShader(g_device, NULL);
      IDirect3DDevice9_SetPixelShader(g_device, NULL);
      IDirect3DDevice9_SetTexture(g_device, 0, NULL);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZWRITEENABLE, TRUE);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_ALWAYS);
      clear(0xFF000000);
      const Flat half[4] = {{0, 0, 0.5f, 1, 0xFF404040}, {SIZE / 2.0f, 0, 0.5f, 1, 0xFF404040}, {0, SIZE, 0.5f, 1, 0xFF404040}, {SIZE / 2.0f, SIZE, 0.5f, 1, 0xFF404040}};
      IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, half, sizeof half[0]);
      IDirect3DDevice9_SetDepthStencilSurface(g_device, old_depth);
      if (old_depth) IDirect3DSurface9_Release(old_depth);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_FALSE);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
      IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)shadow);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
      IDirect3DDevice9_SetPixelShader(g_device, lookup);
      Looked quad[8];
      for (int band = 0; band < 2; ++band) {
        const float y0 = band ? SIZE / 2.0f : 0.0f, y1 = y0 + SIZE / 2.0f, r = band ? 0.25f : 0.75f;
        const Looked corners[4] = {{0, y0, 0, 1, 0, y0 / SIZE, r, 1}, {SIZE, y0, 0, 1, 1, y0 / SIZE, r, 1},
                                   {0, y1, 0, 1, 0, y1 / SIZE, r, 1}, {SIZE, y1, 0, 1, 1, y1 / SIZE, r, 1}};
        memcpy(quad + band * 4, corners, sizeof corners);
      }
      clear(0xFF000080);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad + 4, sizeof quad[0]);
      read_back();
      snprintf(what, sizeof what, "a lookup in a %s shadow-map depth texture compares its third coordinate with the depths", names[i]);
      check(pixel(8, 8) == 0x000000 && pixel(56, 8) == 0xFFFFFF && pixel(8, 56) == 0xFFFFFF && pixel(56, 56) == 0xFFFFFF, what);
      IDirect3DDevice9_SetPixelShader(g_device, NULL);
      IDirect3DDevice9_SetTexture(g_device, 0, NULL);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
      IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
      IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
    }
    if (surface) IDirect3DSurface9_Release(surface);
    if (shadow) IDirect3DTexture9_Release(shadow);
  }
  IDirect3DPixelShader9_Release(lookup);
  IDirect3D9_Release(d3d);
}

/* What Shader Model 3 has more in a pixel shader: vPos and vFace, loops (rep by a constant of the shader's own and by one of the device's, left with breakc),
 * and a lookup at a level the shader names (texldl). */
static void test_pixel_shader_3_more(void) {
  static const DWORD position_ps[] = {
      0xFFFF0300,                                                      /* ps_3_0 */
      0x05000051, 0xA00F0001, 0, 0, 0, 0x3F800000,                     /* def c1, 0, 0, 0, 1 */
      0x0200001F, 0x80000000, 0x90031000,                              /* dcl vPos.xy */
      0x02000001, 0x800F0000, 0xA0E40001,                              /* mov r0, c1 */
      0x03000005, 0x80030000, 0x90E41000, 0xA0000000,                  /* mul r0.xy, vPos, c0.x */
      0x02000001, 0x800F0800, 0x80E40000,                              /* mov oC0, r0 */
      0x0000FFFF};
  static const DWORD face_ps[] = {
      0xFFFF0300,
      0x05000051, 0xA00F0001, 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000,      /* def c1, 1, 1, 1, 1 */
      0x05000051, 0xA00F0002, 0, 0, 0, 0x3F800000,                                 /* def c2, 0, 0, 0, 1 */
      0x0200001F, 0x80000000, 0x900F1001,                              /* dcl vFace */
      0x04000058, 0x800F0000, 0x90001001, 0xA0E40001, 0xA0E40002,      /* cmp r0, vFace.x, c1, c2 */
      0x02000001, 0x800F0800, 0x80E40000,
      0x0000FFFF};
  static const DWORD loop_ps[] = {
      0xFFFF0300,
      0x05000051, 0xA00F0001, 0, 0, 0, 0x3F800000,                     /* def c1, 0, 0, 0, 1 */
      0x05000030, 0xF00F0001, 2, 0, 0, 0,                              /* defi i1, 2, 0, 0, 0 */
      0x02000001, 0x800F0000, 0xA0E40001,                              /* mov r0, c1 */
      0x01000026, 0xF0E40000,                                          /* rep i0 (the device's: 3) */
      0x03000002, 0x80010000, 0x80000000, 0xA0000000,                  /*   add r0.x, r0.x, c0.x */
      0x00000027,                                                      /* endrep */
      0x01000026, 0xF0E40001,                                          /* rep i1 */
      0x03000002, 0x80020000, 0x80550000, 0xA0000000,                  /*   add r0.y, r0.y, c0.x */
      0x00000027,
      0x01000026, 0xF0E40002,                                          /* rep i2 (the device's: 10) */
      0x0203002D, 0x80AA0000, 0xA0550000,                              /*   breakc_ge r0.z, c0.y */
      0x03000002, 0x80040000, 0x80AA0000, 0xA0000000,                  /*   add r0.z, r0.z, c0.x */
      0x00000027,
      0x02000001, 0x800F0800, 0x80E40000,
      0x0000FFFF};
  static const DWORD level_ps[] = {
      0xFFFF0300,
      0x0200001F, 0x80000005, 0x900F0000,                              /* dcl_texcoord v0 */
      0x0200001F, 0x90000000, 0xA00F0800,                              /* dcl_2d s0 */
      0x0300005F, 0x800F0000, 0x90E40000, 0xA0E40800,                  /* texldl r0, v0, s0 */
      0x02000001, 0x800F0800, 0x80E40000,
      0x0000FFFF};
  typedef struct { float x, y, z, rhw; DWORD colour; } Flat;
  typedef struct { float x, y, z, rhw; float u, v, r, q; } Looked;
  IDirect3DPixelShader9 *position = NULL, *face = NULL, *loop = NULL, *level = NULL;
  IDirect3DTexture9 *levels = NULL;
  check(IDirect3DDevice9_CreatePixelShader(g_device, position_ps, &position) == D3D_OK && position && IDirect3DDevice9_CreatePixelShader(g_device, face_ps, &face) == D3D_OK && face &&
        IDirect3DDevice9_CreatePixelShader(g_device, loop_ps, &loop) == D3D_OK && loop && IDirect3DDevice9_CreatePixelShader(g_device, level_ps, &level) == D3D_OK && level,
        "CreatePixelShader of ps_3_0 shaders with vPos, vFace, rep / breakc and texldl");
  check(IDirect3DDevice9_CreateTexture(g_device, 4, 4, 2, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &levels, NULL) == D3D_OK && levels, "a texture of two levels");
  if (position && face && loop && level && levels) {
    for (UINT n = 0; n < 2; ++n) {      /* level 0 red, level 1 green */
      D3DLOCKED_RECT lock;
      if (IDirect3DTexture9_LockRect(levels, n, &lock, NULL, 0) != D3D_OK) continue;
      for (UINT y = 0; y < 4u >> n; ++y)
        for (UINT x = 0; x < 4u >> n; ++x) ((DWORD *)((BYTE *)lock.pBits + y * (UINT)lock.Pitch))[x] = n ? 0xFF00FF00 : 0xFFFF0000;
      IDirect3DTexture9_UnlockRect(levels, n);
    }
    const Flat front[4] = {{0, 0, 0.5f, 1, 0xFFFFFFFF}, {SIZE, 0, 0.5f, 1, 0xFFFFFFFF}, {0, SIZE, 0.5f, 1, 0xFFFFFFFF}, {SIZE, SIZE, 0.5f, 1, 0xFFFFFFFF}};
    const Flat back[4] = {front[1], front[0], front[3], front[2]};
    IDirect3DDevice9_SetVertexShader(g_device, NULL);
    IDirect3DDevice9_SetTexture(g_device, 0, NULL);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    /* vPos: the pixel's place, here as a fraction of the target */
    const float scale[4] = {1.0f / SIZE, 0, 0, 0};
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, scale, 1);
    IDirect3DDevice9_SetPixelShader(g_device, position);
    clear(0xFF000080);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, front, sizeof front[0]);
    read_back();
    check(near_colour(pixel(8, 8), 32, 32, 0) && near_colour(pixel(56, 24), 223, 96, 0) && near_colour(pixel(0, 63), 0, 251, 0), "vPos is the pixel's place in whole pixels");
    /* vFace: above 0 for the clockwise face, below for the other */
    IDirect3DDevice9_SetPixelShader(g_device, face);
    clear(0xFF000080);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, front, sizeof front[0]);
    read_back();
    const DWORD front_colour = pixel(32, 32);
    clear(0xFF000080);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, back, sizeof back[0]);
    read_back();
    check(front_colour == 0xFFFFFF && pixel(32, 32) == 0x000000, "vFace is positive for a front face and negative for a back face");
    /* loops: 3 rounds of the device's i0, 2 of the shader's own i1, and one of 10 left when its sum reaches a half */
    const float step[4] = {0.25f, 0.5f, 0, 0};
    const int three[4] = {3, 0, 0, 0}, ten[4] = {10, 0, 0, 0}, wrong[4] = {7, 0, 0, 0};
    int got[4] = {0, 0, 0, 0};
    IDirect3DDevice9_SetPixelShaderConstantF(g_device, 0, step, 1);
    check(IDirect3DDevice9_SetPixelShaderConstantI(g_device, 0, three, 1) == D3D_OK && IDirect3DDevice9_SetPixelShaderConstantI(g_device, 1, wrong, 1) == D3D_OK &&
          IDirect3DDevice9_SetPixelShaderConstantI(g_device, 2, ten, 1) == D3D_OK && IDirect3DDevice9_GetPixelShaderConstantI(g_device, 2, got, 1) == D3D_OK && got[0] == 10,
          "SetPixelShaderConstantI and GetPixelShaderConstantI");
    IDirect3DDevice9_SetPixelShader(g_device, loop);
    clear(0xFF000080);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, front, sizeof front[0]);
    read_back();
    check(near_colour(pixel(32, 32), 191, 128, 128), "rep runs by the device's integer constant, by the shader's own over the device's, and until breakc");
    /* texldl: the level the coordinate's fourth number says */
    IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)levels);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
    IDirect3DDevice9_SetPixelShader(g_device, level);
    DWORD seen[2] = {0, 0};
    for (int n = 0; n < 2; ++n) {
      const Looked quad[4] = {{0, 0, 0, 1, 0, 0, 0, (float)n}, {SIZE, 0, 0, 1, 1, 0, 0, (float)n}, {0, SIZE, 0, 1, 0, 1, 0, (float)n}, {SIZE, SIZE, 0, 1, 1, 1, 0, (float)n}};
      clear(0xFF000080);
      IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
      read_back();
      seen[n] = pixel(32, 32);
    }
    check(seen[0] == 0xFF0000 && seen[1] == 0x00FF00, "texldl reads the level its coordinate names");
    IDirect3DDevice9_SetPixelShader(g_device, NULL);
    IDirect3DDevice9_SetTexture(g_device, 0, NULL);
    IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, D3DZB_TRUE);
  }
  if (position) IDirect3DPixelShader9_Release(position);
  if (face) IDirect3DPixelShader9_Release(face);
  if (loop) IDirect3DPixelShader9_Release(loop);
  if (level) IDirect3DPixelShader9_Release(level);
  if (levels) IDirect3DTexture9_Release(levels);
}

/* Every D3DDECLTYPE through a vertex shader that shows its value v as v * 0.5 + 0.5; then instancing (SetStreamSourceFreq) with instance data of two step rates. */
static void test_declaration_types_and_instancing(void) {
  static const DWORD show_vs[] = {
      0xFFFE0101,                                                      /* vs_1_1 */
      0x0000001F, 0x80000000, 0x900F0000,                              /* dcl_position v0 */
      0x0000001F, 0x8000000A, 0x900F0001,                              /* dcl_color v1 */
      0x00000051, 0xA00F0000, 0x3F000000, 0x3F000000, 0x3F000000, 0x3F000000,   /* def c0, 0.5, 0.5, 0.5, 0.5 */
      0x00000001, 0xC00F0000, 0x90E40000,                              /* mov oPos, v0 */
      0x00000004, 0xD00F0000, 0x90E40001, 0xA0E40000, 0xA0E40000,      /* mad oD0, v1, c0, c0 */
      0x0000FFFF};
  static const DWORD offset_vs[] = {
      0xFFFE0101,                                                      /* vs_1_1 */
      0x0000001F, 0x80000000, 0x900F0000,                              /* dcl_position v0 */
      0x0000001F, 0x8000000A, 0x900F0001,                              /* dcl_color v1 */
      0x0000001F, 0x80000005, 0x900F0002,                              /* dcl_texcoord v2 */
      0x00000002, 0xC0030000, 0x90E40000, 0x90E40002,                  /* add oPos.xy, v0, v2 */
      0x00000001, 0xC00C0000, 0x90E40000,                              /* mov oPos.zw, v0 */
      0x00000001, 0xD00F0000, 0x90E40001,                              /* mov oD0, v1 */
      0x0000FFFF};
  IDirect3DVertexShader9 *show = NULL, *offset = NULL;
  check(IDirect3DDevice9_CreateVertexShader(g_device, show_vs, &show) == D3D_OK && IDirect3DDevice9_CreateVertexShader(g_device, offset_vs, &offset) == D3D_OK,
        "the vertex shaders of the declaration types");
  if (!show || !offset) return;
  D3DCAPS9 caps;
  memset(&caps, 0, sizeof caps);
  IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
  const DWORD all_types = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N | D3DDTCAPS_USHORT2N | D3DDTCAPS_USHORT4N | D3DDTCAPS_UDEC3 | D3DDTCAPS_DEC3N |
                          D3DDTCAPS_FLOAT16_2 | D3DDTCAPS_FLOAT16_4;
  check((caps.DeclTypes & all_types) == all_types, "the caps have every declaration type, UDEC3 and DEC3N too");
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
  IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
  IDirect3DDevice9_SetPixelShader(g_device, NULL);
  IDirect3DDevice9_SetTexture(g_device, 0, NULL);
  /* (each case: the type, its bytes, and the colour it shows; the vertex is a float3 position and then the element) */
#define W32(v) (BYTE)((v) & 255), (BYTE)(((v) >> 8) & 255), (BYTE)(((v) >> 16) & 255), (BYTE)(((unsigned)(v) >> 24) & 255)
#define W16(v) (BYTE)((v) & 255), (BYTE)(((v) >> 8) & 255)
  static const struct { BYTE type; BYTE bytes[16]; int r, g, b; const char *name; } cases[] = {
    {D3DDECLTYPE_FLOAT1, {W32(0xBF000000u)}, 64, 128, 128, "FLOAT1 (y, z 0)"},
    {D3DDECLTYPE_FLOAT2, {W32(0x3F800000u), W32(0xBF800000u)}, 255, 0, 128, "FLOAT2"},
    {D3DDECLTYPE_FLOAT3, {W32(0x3F000000u), W32(0), W32(0xBF000000u)}, 191, 128, 64, "FLOAT3"},
    {D3DDECLTYPE_FLOAT4, {W32(0), W32(0x3F800000u), W32(0), W32(0)}, 128, 255, 128, "FLOAT4"},
    {D3DDECLTYPE_D3DCOLOR, {0x00, 0x80, 0xFF, 0xFF}, 255, 191, 128, "D3DCOLOR (blue first)"},
    {D3DDECLTYPE_UBYTE4, {1, 0, 3, 0}, 255, 128, 255, "UBYTE4 (as they are: 1, 0, 3)"},
    {D3DDECLTYPE_SHORT2, {W16(0xFFFF), W16(1)}, 0, 255, 128, "SHORT2 (-1, 1)"},
    {D3DDECLTYPE_SHORT4, {W16(0), W16(0xFFFF), W16(1), W16(0)}, 128, 0, 255, "SHORT4"},
    {D3DDECLTYPE_UBYTE4N, {255, 0, 128, 0}, 255, 128, 192, "UBYTE4N"},
    {D3DDECLTYPE_SHORT2N, {W16(0x8000), W16(16384)}, 0, 191, 128, "SHORT2N (-32768 is -1)"},
    {D3DDECLTYPE_SHORT4N, {W16(32767), W16(0x8001), W16(0), W16(0)}, 255, 0, 128, "SHORT4N"},
    {D3DDECLTYPE_USHORT2N, {W16(65535), W16(0)}, 255, 128, 128, "USHORT2N"},
    {D3DDECLTYPE_USHORT4N, {W16(0), W16(32768), W16(65535), W16(0)}, 128, 191, 255, "USHORT4N"},
    {D3DDECLTYPE_UDEC3, {W32(1u | 0u << 10 | 3u << 20 | 3u << 30)}, 255, 128, 255, "UDEC3 (1, 0, 3 as they are; the top bits are not read)"},
    {D3DDECLTYPE_DEC3N, {W32(511u | 0x201u << 10 | 0u << 20 | 1u << 30)}, 255, 0, 128, "DEC3N (511 is 1, -511 is -1)"},
    {D3DDECLTYPE_FLOAT16_2, {W16(0x3800), W16(0xBC00)}, 191, 0, 128, "FLOAT16_2"},
    {D3DDECLTYPE_FLOAT16_4, {W16(0), W16(0x3C00), W16(0xB800), W16(0)}, 128, 255, 64, "FLOAT16_4"},
  };
  int types_ok = 0, buffers_ok = 0;
  for (UINT i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
    const D3DVERTEXELEMENT9 elements[3] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0}, {0, 12, cases[i].type, 0, D3DDECLUSAGE_COLOR, 0}, D3DDECL_END()};
    IDirect3DVertexDeclaration9 *declaration = NULL;
    if (FAILED(IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &declaration)) || !declaration) { printf("d3d9test: (%s: no declaration)\n", cases[i].name); continue; }
    BYTE vertices[3][28];
    const float corners[3][3] = {{-1, -1, 0.5f}, {-1, 3, 0.5f}, {3, -1, 0.5f}};
    for (int v = 0; v < 3; ++v) { memcpy(vertices[v], corners[v], 12); memcpy(vertices[v] + 12, cases[i].bytes, 16); }
    IDirect3DDevice9_SetVertexShader(g_device, show);
    IDirect3DDevice9_SetVertexDeclaration(g_device, declaration);
    clear(0xFF000000);
    IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, 1, vertices, 28);
    read_back();
    if (near_colour(pixel(32, 32), cases[i].r, cases[i].g, cases[i].b)) ++types_ok;
    else printf("d3d9test: (%s)\n", cases[i].name);
    /* (the same vertices from a vertex buffer: the draw may bind the buffer as it is instead of decoding it) */
    IDirect3DVertexBuffer9 *buffer = NULL;
    void *memory = NULL;
    if (SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(g_device, sizeof vertices, 0, 0, D3DPOOL_DEFAULT, &buffer, NULL)) && buffer &&
        SUCCEEDED(IDirect3DVertexBuffer9_Lock(buffer, 0, 0, &memory, 0)) && memory) {
      memcpy(memory, vertices, sizeof vertices);
      IDirect3DVertexBuffer9_Unlock(buffer);
      IDirect3DDevice9_SetStreamSource(g_device, 0, buffer, 0, 28);
      clear(0xFF000000);
      IDirect3DDevice9_DrawPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 1);
      read_back();
      if (near_colour(pixel(32, 32), cases[i].r, cases[i].g, cases[i].b)) ++buffers_ok;
      else printf("d3d9test: (%s from a vertex buffer)\n", cases[i].name);
      IDirect3DDevice9_SetStreamSource(g_device, 0, NULL, 0, 0);
    }
    if (buffer) IDirect3DVertexBuffer9_Release(buffer);
    IDirect3DVertexDeclaration9_Release(declaration);
  }
  check(types_ok == (int)(sizeof cases / sizeof cases[0]), "every declaration type reaches the vertex shader as Direct3D 9 reads it (UDEC3, DEC3N, the normalised ones, half floats)");
  check(buffers_ok == (int)(sizeof cases / sizeof cases[0]), "... and the same from a vertex buffer");
  {
    /* A buffer written between two draws: the first draw has what the buffer held when it was drawn, the second what it holds now. And an indexed draw
     * with a base vertex and a first index, 16-bit and 32-bit indices. */
    const D3DVERTEXELEMENT9 elements[3] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0}, {0, 12, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}, D3DDECL_END()};
    typedef struct { float x, y, z; DWORD colour; } Corner;
    const Corner whole[3] = {{-1, -1, 0.5f, 0xFFFF0000}, {-1, 3, 0.5f, 0xFFFF0000}, {3, -1, 0.5f, 0xFFFF0000}};
    const Corner right[3] = {{0, -1, 0.5f, 0xFF00FF00}, {0, 3, 0.5f, 0xFF00FF00}, {4, -1, 0.5f, 0xFF00FF00}};
    IDirect3DVertexDeclaration9 *declaration = NULL;
    IDirect3DVertexBuffer9 *buffer = NULL;
    IDirect3DIndexBuffer9 *short_indices = NULL, *long_indices = NULL;
    void *memory = NULL;
    IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &declaration);
    IDirect3DDevice9_CreateVertexBuffer(g_device, 8 * sizeof(Corner), 0, 0, D3DPOOL_DEFAULT, &buffer, NULL);
    IDirect3DDevice9_CreateIndexBuffer(g_device, 8 * 2, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &short_indices, NULL);
    IDirect3DDevice9_CreateIndexBuffer(g_device, 8 * 4, 0, D3DFMT_INDEX32, D3DPOOL_DEFAULT, &long_indices, NULL);
    if (declaration && buffer && short_indices && long_indices && SUCCEEDED(IDirect3DVertexBuffer9_Lock(buffer, 0, 0, &memory, 0)) && memory) {
      memset(memory, 0, 8 * sizeof(Corner));
      memcpy(memory, whole, sizeof whole);
      IDirect3DVertexBuffer9_Unlock(buffer);
      IDirect3DDevice9_SetVertexShader(g_device, show);
      IDirect3DDevice9_SetVertexDeclaration(g_device, declaration);
      IDirect3DDevice9_SetStreamSource(g_device, 0, buffer, 0, sizeof(Corner));
      clear(0xFF000000);
      IDirect3DDevice9_DrawPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 1);
      memory = NULL;
      if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(buffer, 0, sizeof right, &memory, 0)) && memory) {
        memcpy(memory, right, sizeof right);
        IDirect3DVertexBuffer9_Unlock(buffer);
      }
      IDirect3DDevice9_DrawPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 1);
      read_back();
      check(near_colour(pixel(8, 32), 255, 128, 128) && near_colour(pixel(56, 32), 128, 255, 128), "a vertex buffer written between two draws: each draw has what it held then");
      /* (vertices 5 .. 7 hold the whole triangle; the indices 1, 2, 3 from the second index on with a base of 4 name them) */
      memory = NULL;
      if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(buffer, 5 * sizeof(Corner), sizeof whole, &memory, 0)) && memory) {
        memcpy(memory, whole, sizeof whole);
        IDirect3DVertexBuffer9_Unlock(buffer);
      }
      const WORD short_values[8] = {0, 0, 1, 2, 3, 0, 0, 0};
      const DWORD long_values[8] = {0, 0, 1, 2, 3, 0, 0, 0};
      memory = NULL;
      if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(short_indices, 0, 0, &memory, 0)) && memory) { memcpy(memory, short_values, sizeof short_values); IDirect3DIndexBuffer9_Unlock(short_indices); }
      memory = NULL;
      if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(long_indices, 0, 0, &memory, 0)) && memory) { memcpy(memory, long_values, sizeof long_values); IDirect3DIndexBuffer9_Unlock(long_indices); }
      int indexed_ok = 1;
      for (int wide = 0; wide < 2; ++wide) {
        IDirect3DDevice9_SetIndices(g_device, wide ? long_indices : short_indices);
        clear(0xFF000000);
        const HRESULT hr = IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 4, 1, 3, 2, 1);
        read_back();
        if (hr != D3D_OK || !near_colour(pixel(8, 32), 255, 128, 128) || !near_colour(pixel(56, 8), 255, 128, 128)) indexed_ok = 0;
      }
      check(indexed_ok, "an indexed draw from buffers with a base vertex and a first index, 16-bit and 32-bit indices");
      IDirect3DDevice9_SetIndices(g_device, NULL);
      IDirect3DDevice9_SetStreamSource(g_device, 0, NULL, 0, 0);
    } else {
      check(0, "the buffers of the draws between writes");
    }
    if (buffer) IDirect3DVertexBuffer9_Release(buffer);
    if (short_indices) IDirect3DIndexBuffer9_Release(short_indices);
    if (long_indices) IDirect3DIndexBuffer9_Release(long_indices);
    if (declaration) IDirect3DVertexDeclaration9_Release(declaration);
  }

  /* Stream frequencies: what SetStreamSourceFreq refuses, and what GetStreamSourceFreq gives back. */
  UINT freq = 0;
  check(IDirect3DDevice9_GetStreamSourceFreq(g_device, 1, &freq) == D3D_OK && freq == 1 &&
        IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, 0) == D3DERR_INVALIDCALL &&
        IDirect3DDevice9_SetStreamSourceFreq(g_device, 0, D3DSTREAMSOURCE_INSTANCEDATA | 1) == D3DERR_INVALIDCALL &&
        IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, D3DSTREAMSOURCE_INSTANCEDATA | D3DSTREAMSOURCE_INDEXEDDATA | 1) == D3DERR_INVALIDCALL &&
        IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, 2) == D3D_OK && IDirect3DDevice9_GetStreamSourceFreq(g_device, 1, &freq) == D3D_OK && freq == 2 &&
        IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, D3DSTREAMSOURCE_INSTANCEDATA | 0) == D3D_OK && IDirect3DDevice9_GetStreamSourceFreq(g_device, 1, &freq) == D3D_OK &&
        freq == D3DSTREAMSOURCE_INSTANCEDATA && IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, 1) == D3D_OK,
        "SetStreamSourceFreq refuses 0, instance data on stream 0 and both flags; GetStreamSourceFreq gives back what was set");

  /* Instancing: a triangle over the top left quarter (stream 0) moved by an offset (stream 2, a new one every second instance) and coloured by a colour (stream 1, every
   * instance): stream 0's frequency says how many instances an indexed draw makes. */
  {
    const float quarter[3][3] = {{-1, 1, 0.5f}, {0, 1, 0.5f}, {-1, 0, 0.5f}};
    const DWORD colours[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    const float moves[4][2] = {{0, 0}, {1, 0}, {0, -1}, {1, -1}};
    const WORD indices[3] = {0, 1, 2};
    const D3DVERTEXELEMENT9 elements[4] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0}, {1, 0, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                                           {2, 0, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0}, D3DDECL_END()};
    IDirect3DVertexDeclaration9 *declaration = NULL;
    IDirect3DVertexBuffer9 *vb[3] = {NULL, NULL, NULL};
    IDirect3DIndexBuffer9 *ib = NULL;
    const void *data[3] = {quarter, colours, moves};
    const UINT sizes[3] = {sizeof quarter, sizeof colours, sizeof moves}, strides[3] = {12, 4, 8};
    void *memory = NULL;
    IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &declaration);
    for (int s = 0; s < 3; ++s) {
      IDirect3DDevice9_CreateVertexBuffer(g_device, sizes[s], 0, 0, D3DPOOL_MANAGED, &vb[s], NULL);
      if (vb[s] && SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb[s], 0, 0, &memory, 0))) { memcpy(memory, data[s], sizes[s]); IDirect3DVertexBuffer9_Unlock(vb[s]); }
    }
    IDirect3DDevice9_CreateIndexBuffer(g_device, sizeof indices, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, NULL);
    if (ib && SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &memory, 0))) { memcpy(memory, indices, sizeof indices); IDirect3DIndexBuffer9_Unlock(ib); }
    if (declaration && vb[0] && vb[1] && vb[2] && ib) {
      IDirect3DDevice9_SetVertexShader(g_device, offset);
      IDirect3DDevice9_SetVertexDeclaration(g_device, declaration);
      for (int s = 0; s < 3; ++s) IDirect3DDevice9_SetStreamSource(g_device, s, vb[s], 0, strides[s]);
      IDirect3DDevice9_SetIndices(g_device, ib);
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 0, D3DSTREAMSOURCE_INDEXEDDATA | 4);
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 2, D3DSTREAMSOURCE_INSTANCEDATA | 2);
      clear(0xFF000000);
      HRESULT hr = IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
      read_back();
      /* instances 0 and 1 at the first place (the second's green over the first's red), 2 and 3 at the second (white over blue) */
      check(hr == D3D_OK && pixel(4, 4) == 0x00FF00 && pixel(36, 4) == 0xFFFFFF && pixel(4, 36) == 0 && pixel(36, 36) == 0,
            "an indexed draw of four instances: instance data of divider 1 and 2");
      if (!(pixel(4, 4) == 0x00FF00 && pixel(36, 4) == 0xFFFFFF)) printf("d3d9test: (instancing: %06lx %06lx %06lx %06lx)\n", (unsigned long)pixel(4, 4), (unsigned long)pixel(36, 4), (unsigned long)pixel(4, 36), (unsigned long)pixel(36, 36));
      /* a draw without indices makes one instance, the instance data's first element */
      clear(0xFF000000);
      hr = IDirect3DDevice9_DrawPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 1);
      read_back();
      check(hr == D3D_OK && pixel(4, 4) == 0xFF0000 && pixel(36, 4) == 0, "a draw without indices: one instance");
      /* dividers 1 and 1: four places; then stream 0's count 0: nothing */
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 2, D3DSTREAMSOURCE_INSTANCEDATA | 1);
      clear(0xFF000000);
      IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
      read_back();
      check(pixel(4, 4) == 0xFF0000 && pixel(36, 4) == 0x00FF00 && pixel(4, 36) == 0x0000FF && pixel(36, 36) == 0xFFFFFF, "four instances at four places, each its colour");
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 0, D3DSTREAMSOURCE_INDEXEDDATA | 0);
      clear(0xFF000000);
      IDirect3DDevice9_DrawIndexedPrimitive(g_device, D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
      read_back();
      check(pixel(4, 4) == 0 && pixel(36, 4) == 0, "stream 0's count of 0 draws no instance");
      /* a state block keeps the frequencies */
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 0, D3DSTREAMSOURCE_INDEXEDDATA | 3);
      IDirect3DStateBlock9 *block = NULL;
      IDirect3DDevice9_CreateStateBlock(g_device, D3DSBT_ALL, &block);
      IDirect3DDevice9_SetStreamSourceFreq(g_device, 0, 1);
      if (block) IDirect3DStateBlock9_Apply(block);
      check(block && IDirect3DDevice9_GetStreamSourceFreq(g_device, 0, &freq) == D3D_OK && freq == (D3DSTREAMSOURCE_INDEXEDDATA | 3), "a state block keeps the stream frequencies");
      if (block) IDirect3DStateBlock9_Release(block);
      for (int s = 0; s < 3; ++s) { IDirect3DDevice9_SetStreamSourceFreq(g_device, s, 1); IDirect3DDevice9_SetStreamSource(g_device, s, NULL, 0, 0); }
      IDirect3DDevice9_SetIndices(g_device, NULL);
    } else {
      check(0, "the instancing buffers and declaration");
    }
    for (int s = 0; s < 3; ++s) if (vb[s]) IDirect3DVertexBuffer9_Release(vb[s]);
    if (ib) IDirect3DIndexBuffer9_Release(ib);
    if (declaration) IDirect3DVertexDeclaration9_Release(declaration);
  }
#undef W32
#undef W16
  IDirect3DDevice9_SetVertexShader(g_device, NULL);
  IDirect3DDevice9_SetVertexDeclaration(g_device, NULL);
  IDirect3DVertexShader9_Release(show);
  IDirect3DVertexShader9_Release(offset);
}

#include "d3d9test_api.inc"

int main(void) {
  test_object();
  if (g_d3d && make_device()) {
    test_clear_and_pixels();
    test_transforms();
    test_buffers_and_culling();
    test_textures();
    test_depth();
    test_state_blocks();
    test_shaders();
    test_fog();
    test_lighting();
    test_texture_coordinates();
    test_stages();
    test_render_to_texture();
    test_cube_and_volume();
    test_compressed();
    test_declaration_types_and_instancing();
    test_depth_texture_lookup();
    test_shadow_formats();
    test_pixel_shader_3_more();
    test_api();
    test_multisample();
    test_present_and_reset();
    check(IDirect3DDevice9_Release(g_device) == 0, "the device is gone with its last reference");
  }
  if (g_d3d) IDirect3D9_Release(g_d3d);
  if (g_window) DestroyWindow(g_window);
  if (g_failed == 0) printf("d3d9test: all %d checks passed\n", g_passed);
  else printf("d3d9test: %d of %d checks FAILED\n", g_failed, g_passed + g_failed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
