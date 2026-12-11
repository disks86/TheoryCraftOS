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

/* Direct3D 11 (d3d11.dll, a layer on d3d12.dll) on the real kernel: a device and its other faces, buffers, a triangle drawn into a texture and read
 * back, constant buffers changed between draws and one a stage, colours as bytes in the vertices, a sampled texture and its update, depth, blending,
 * indexed draws, the state a program reads back, and a swap chain on a window. Built for both widths; ends with exit code 42 if every check passed.
 * dxfixtures.h (the shaders, tests/data/dxbc) is made by the script that builds it (tests/wow64_qemu.sh, as tests/emulated_dx.sh makes it).
 *   x86_64-w64-mingw32-gcc -O1 -I <folder of dxfixtures.h> -o d3d11test.exe tests/windows/d3d11test.c -ld3d11 -ldxgi -luuid -ldxguid -luser32 */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include <math.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11_4.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi1_3.h>
#include "dxfixtures.h"
#include "vertex_formats.h"

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "d3d11test: ok: %s\n" : "d3d11test: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}

#define SIZE 64
static ID3D11Device *g_device;
static ID3D11DeviceContext *g_context;
static ID3D11Texture2D *g_target, *g_staging;
static ID3D11RenderTargetView *g_target_view;
static ID3D11VertexShader *g_vs;
static ID3D11PixelShader *g_ps_color, *g_ps_tex, *g_ps_cbuf;
static ID3D11InputLayout *g_layout_floats, *g_layout_bytes;
static ID3D11Buffer *g_matrix;
static ID3D11RasterizerState *g_no_cull;
static UINT32 g_pixels[SIZE * SIZE];

typedef struct { float x, y, z, r, g, b, a; } VertexF;
typedef struct { float x, y, z; BYTE r, g, b, a; } VertexB;

static ID3D11Buffer *make_buffer(UINT bind, D3D11_USAGE usage, UINT cpu, const void *data, UINT bytes) {
  D3D11_BUFFER_DESC desc = {bytes, usage, bind, cpu, 0, 0};
  D3D11_SUBRESOURCE_DATA initial = {data, 0, 0};
  ID3D11Buffer *buffer = NULL;
  ID3D11Device_CreateBuffer(g_device, &desc, data ? &initial : NULL, &buffer);
  return buffer;
}
static void set_matrix(float sx, float sy, float tx, float ty) {
  /* (the shader multiplies a row vector by the matrix, which is kept column by column: the translation is the fourth value of the first two columns) */
  const float m[16] = {sx, 0, 0, tx, 0, sy, 0, ty, 0, 0, 1, 0, 0, 0, 0, 1};
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)g_matrix, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    memcpy(mapped.pData, m, sizeof m);
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)g_matrix, 0);
  }
}
/* The render target's pixels (B8G8R8A8), by way of a staging texture. */
static int read_target(void) {
  D3D11_MAPPED_SUBRESOURCE mapped;
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)g_staging, (ID3D11Resource *)g_target);
  if (FAILED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)g_staging, 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) return 0;
  for (int y = 0; y < SIZE; ++y) memcpy(g_pixels + y * SIZE, (const BYTE *)mapped.pData + (size_t)y * mapped.RowPitch, SIZE * 4);
  ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)g_staging, 0);
  return 1;
}
static UINT32 pixel(int x, int y) { return g_pixels[y * SIZE + x]; }
static int red(UINT32 p) { return (int)((p >> 16) & 255); }
static int green(UINT32 p) { return (int)((p >> 8) & 255); }
static int blue(UINT32 p) { return (int)(p & 255); }
static void clear(float r, float g, float b) {
  const float colour[4] = {r, g, b, 1};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, g_target_view, colour);
}
/* The state every scene starts from: the target, a viewport of all of it, the vertex shader with its matrix, no culling. */
static void begin(ID3D11DepthStencilView *depth) {
  D3D11_VIEWPORT viewport = {0, 0, SIZE, SIZE, 0, 1};
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, depth);
  ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
  ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
  ID3D11DeviceContext_VSSetShader(g_context, g_vs, NULL, 0);
  ID3D11DeviceContext_VSSetConstantBuffers(g_context, 0, 1, &g_matrix);
  ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ID3D11DeviceContext_OMSetBlendState(g_context, NULL, NULL, 0xFFFFFFFFu);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, NULL, 0);
  set_matrix(1, 1, 0, 0);
}
static void bind_floats(ID3D11Buffer *vertices) {
  const UINT stride = sizeof(VertexF), offset = 0;
  ID3D11DeviceContext_IASetInputLayout(g_context, g_layout_floats);
  ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &vertices, &stride, &offset);
}
/* A triangle that covers the middle of the target, in one colour, at depth z. */
static ID3D11Buffer *triangle(float z, float r, float g, float b) {
  const VertexF v[3] = {{-0.8f, -0.8f, z, r, g, b, 1}, {0.8f, -0.8f, z, r, g, b, 1}, {0.0f, 0.8f, z, r, g, b, 1}};
  return make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
}

static void test_device(void) {
  D3D_FEATURE_LEVEL level = 0;
  const D3D_FEATURE_LEVEL wanted[2] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  /* (11_1 where the adapter has it - the CPU renderer -, else 11_0: test_feature_level_11_1) */
  check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, wanted, 2, D3D11_SDK_VERSION, NULL, &level, NULL) == S_FALSE &&
            (level == D3D_FEATURE_LEVEL_11_0 || level == D3D_FEATURE_LEVEL_11_1),
        "D3D11CreateDevice with nothing asked for says which level there would be");
  const D3D_FEATURE_LEVEL would = level;
  const HRESULT made = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, wanted, 2, D3D11_SDK_VERSION, &g_device, &level, &g_context);
  check(made == S_OK && g_device && g_context && level == would, "D3D11CreateDevice: a device and its context, at that feature level");
  if (!g_device || !g_context) return;
  check(ID3D11Device_GetFeatureLevel(g_device) == would && ID3D11DeviceContext_GetType(g_context) == D3D11_DEVICE_CONTEXT_IMMEDIATE, "the level and the context's type");
  ID3D11DeviceContext *again = NULL;
  ID3D11Device_GetImmediateContext(g_device, &again);
  check(again == g_context, "GetImmediateContext is the same context");
  if (again) ID3D11DeviceContext_Release(again);
  ID3D11Device *owner = NULL;
  ID3D11DeviceContext_GetDevice(g_context, &owner);
  check(owner == g_device, "the context's device");
  if (owner) ID3D11Device_Release(owner);
  IDXGIDevice *dxgi = NULL;
  IDXGIAdapter *adapter = NULL;
  DXGI_ADAPTER_DESC description;
  memset(&description, 0, sizeof description);
  check(SUCCEEDED(ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice, (void **)&dxgi)) && dxgi && SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) && adapter &&
        SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &description)) && description.Description[0] != 0, "the device as an IDXGIDevice, and its adapter");
  IDXGIFactory *factory = NULL;
  check(adapter && SUCCEEDED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory, (void **)&factory)) && factory, "... and the adapter's factory");
  if (factory) IDXGIFactory_Release(factory);
  if (adapter) IDXGIAdapter_Release(adapter);
  if (dxgi) IDXGIDevice_Release(dxgi);
  UINT support = 0, levels = 0;
  check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, &support)) && (support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) &&
        SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, 1, &levels)) && levels == 1, "CheckFormatSupport and CheckMultisampleQualityLevels");
  ID3D11Counter *counter = NULL;
  const D3D11_COUNTER_DESC counter_desc = {D3D11_COUNTER_DEVICE_DEPENDENT_0, 0};
  D3D11_COUNTER_INFO counter_info = {1, 1, 0};
  ID3D11Device_CheckCounterInfo(g_device, &counter_info);
  check(counter_info.LastDeviceDependentCounter == 0 && counter_info.NumSimultaneousCounters == 0 && counter_info.NumDetectableParallelUnits == 1 &&
        ID3D11Device_CreateCounter(g_device, &counter_desc, &counter) == DXGI_ERROR_UNSUPPORTED && counter == NULL,
        "the device has no counters of the driver's: CheckCounterInfo says none, CreateCounter answers DXGI_ERROR_UNSUPPORTED (and leaves the stack whole)");

  /* what ANGLE (Chrome's GL) asks of a device: DXGI 1.2 and 1.3, event queries for its fences, timestamps */
  IDXGIDevice2 *dxgi2 = NULL;
  check(SUCCEEDED(ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice2, (void **)&dxgi2)) && dxgi2, "the device as an IDXGIDevice2");
  if (dxgi2) {
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    check(SUCCEEDED(IDXGIDevice2_EnqueueSetEvent(dxgi2, done)) && WaitForSingleObject(done, 0) == WAIT_OBJECT_0, "EnqueueSetEvent sets the event once the work is done");
    CloseHandle(done);
    IDXGIDevice2_Release(dxgi2);
  }
  ID3D11Query *query = NULL;
  const D3D11_QUERY_DESC event_desc = {D3D11_QUERY_EVENT, 0};
  BOOL finished = FALSE;
  check(SUCCEEDED(ID3D11Device_CreateQuery(g_device, &event_desc, &query)) && query && ID3D11Query_GetDataSize(query) == sizeof(BOOL), "an event query");
  if (query) {
    check(ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)query, &finished, sizeof finished, 0) == DXGI_ERROR_INVALID_CALL, "... has no answer before End");
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)query);
    check(ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)query, &finished, sizeof finished, 0) == S_OK && finished, "... and is done after it");
    ID3D11Query_Release(query);
  }
  ID3D11Query *disjoint = NULL, *stamp = NULL;
  const D3D11_QUERY_DESC disjoint_desc = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stamp_desc = {D3D11_QUERY_TIMESTAMP, 0};
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency = {0, TRUE};
  UINT64 when = 0;
  check(SUCCEEDED(ID3D11Device_CreateQuery(g_device, &disjoint_desc, &disjoint)) && SUCCEEDED(ID3D11Device_CreateQuery(g_device, &stamp_desc, &stamp)), "timestamp queries");
  if (disjoint && stamp) {
    ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)disjoint);
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)stamp);
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)disjoint);
    check(ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)stamp, &when, sizeof when, 0) == S_OK && when != 0 &&
          ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)disjoint, &frequency, sizeof frequency, 0) == S_OK && frequency.Frequency != 0 && !frequency.Disjoint,
          "... a time and the counter's frequency");
  }
  if (disjoint) ID3D11Query_Release(disjoint);
  if (stamp) ID3D11Query_Release(stamp);
}

static void test_buffers(void) {
  const float numbers[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  ID3D11Buffer *buffer = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, numbers, sizeof numbers);
  ID3D11Buffer *staging = make_buffer(0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, NULL, sizeof numbers);
  D3D11_BUFFER_DESC desc;
  memset(&desc, 0, sizeof desc);
  if (buffer) ID3D11Buffer_GetDesc(buffer, &desc);
  check(buffer && staging && desc.ByteWidth == sizeof numbers && desc.Usage == D3D11_USAGE_DYNAMIC, "CreateBuffer and GetDesc");
  if (!buffer || !staging) return;
  D3D11_MAPPED_SUBRESOURCE mapped;
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)buffer);
  check(SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData && memcmp(mapped.pData, numbers, sizeof numbers) == 0,
        "a buffer's first contents, copied to a staging buffer and read");
  ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
  const float two[2] = {70, 80};
  const D3D11_BOX box = {8, 0, 0, 16, 1, 1};
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)staging, 0, &box, two, 0, 0);
  int updated = 0;
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) {
    const float *f = mapped.pData;
    updated = f[1] == 2 && f[2] == 70 && f[3] == 80 && f[4] == 5;
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
  }
  check(updated, "UpdateSubresource of a part of a buffer");
  ID3D11Buffer_Release(staging);
  ID3D11Buffer_Release(buffer);
}

static int make_scene(void) {
  D3D11_TEXTURE2D_DESC target = {SIZE, SIZE, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_TEXTURE2D_DESC staging = {SIZE, SIZE, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  const D3D11_INPUT_ELEMENT_DESC floats[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  const D3D11_INPUT_ELEMENT_DESC bytes[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                             {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  D3D11_RASTERIZER_DESC raster = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &target, NULL, &g_target);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(g_device, &staging, NULL, &g_staging);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)g_target, NULL, &g_target_view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_dxbc, sizeof dx_vs_dxbc, NULL, &g_vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_color_dxbc, sizeof dx_ps_color_dxbc, NULL, &g_ps_color);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_tex_dxbc, sizeof dx_ps_tex_dxbc, NULL, &g_ps_tex);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_cbuf_dxbc, sizeof dx_ps_cbuf_dxbc, NULL, &g_ps_cbuf);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g_device, floats, 2, dx_vs_dxbc, sizeof dx_vs_dxbc, &g_layout_floats);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g_device, bytes, 2, dx_vs_dxbc, sizeof dx_vs_dxbc, &g_layout_bytes);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRasterizerState(g_device, &raster, &g_no_cull);
  g_matrix = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, NULL, 64);
  check(SUCCEEDED(hr) && g_matrix, "a render target and its view, a staging texture, the shaders, two input layouts, a rasterizer state, a constant buffer");
  return SUCCEEDED(hr) && g_matrix;
}

static void test_triangle(void) {
  const VertexF v[3] = {{-0.8f, -0.8f, 0.5f, 1, 0, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 0, 1, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  check(read_target(), "CopyResource to a staging texture and Map");
  int coloured = 0, top = 0, base = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) coloured += (g_pixels[i] & 0xFFFFFF) != 0;
  for (int x = 0; x < SIZE; ++x) { top += (pixel(x, 10) & 0xFFFFFF) != 0; base += (pixel(x, 54) & 0xFFFFFF) != 0; }
  if (!(pixel(0, 0) == 0xFF000000u && coloured > 600 && coloured < 2000))
    printf("d3d11test: (%d coloured pixels, the corner is %08x, the middle %08x)\n", coloured, (unsigned)pixel(0, 0), (unsigned)pixel(32, 32));
  check(pixel(0, 0) == 0xFF000000u && coloured > 600 && coloured < 2000 && (pixel(32, 32) & 0xFFFFFF) != 0, "a triangle in the middle of a black target");
  check(top > 0 && top < base, "its apex is at the top");

  /* the matrix changes between two draws of one list: each draw has the constants it was drawn with */
  clear(0, 0, 0);
  set_matrix(0.4f, 0.4f, -0.5f, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  set_matrix(0.4f, 0.4f, 0.5f, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check((pixel(16, 36) & 0xFFFFFF) != 0 && (pixel(48, 36) & 0xFFFFFF) != 0 && pixel(32, 36) == 0xFF000000u, "a constant buffer changed between two draws: a small triangle on each side");
  if (vertices) ID3D11Buffer_Release(vertices);
}

static void test_byte_colours(void) {
  const VertexB v[3] = {{-0.8f, -0.8f, 0.5f, 255, 0, 0, 255}, {0.8f, -0.8f, 0.5f, 255, 0, 0, 255}, {0.0f, 0.8f, 0.5f, 255, 0, 0, 255}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, v, sizeof v);
  const UINT stride = sizeof(VertexB), offset = 0;
  begin(NULL);
  clear(0, 0, 0);
  ID3D11DeviceContext_IASetInputLayout(g_context, g_layout_bytes);
  ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &vertices, &stride, &offset);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(pixel(32, 40) == 0xFFFF0000u, "colours as four bytes in the vertices: red");
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (vertices && SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)vertices, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    VertexB *w = mapped.pData;
    memcpy(w, v, sizeof v);
    for (int i = 0; i < 3; ++i) { w[i].r = 0; w[i].b = 255; }
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)vertices, 0);
  }
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(pixel(32, 40) == 0xFF0000FFu, "... and blue after the buffer was written again");
  if (vertices) ID3D11Buffer_Release(vertices);
}

/* A buffer written again between two draws of one list (no readback between them, so both are in the list together): each draw has the vertices it was
 * drawn with. Map with WRITE_DISCARD on a buffer whose colours are four bytes (the runtime draws from a converted copy), then UpdateSubresource and a
 * buffer-to-buffer copy on one of floats. */
static void test_rewrite_in_one_list(void) {
  const VertexB left[3] = {{-0.9f, -0.5f, 0.5f, 255, 0, 0, 255}, {-0.1f, -0.5f, 0.5f, 255, 0, 0, 255}, {-0.5f, 0.5f, 0.5f, 255, 0, 0, 255}};
  ID3D11Buffer *bytes = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, left, sizeof left);
  const UINT stride_b = sizeof(VertexB), offset = 0;
  begin(NULL);
  clear(0, 0, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_IASetInputLayout(g_context, g_layout_bytes);
  ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &bytes, &stride_b, &offset);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  D3D11_MAPPED_SUBRESOURCE mapped;
  int wrote = bytes && SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)bytes, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
  if (wrote) {
    VertexB *w = mapped.pData;
    for (int i = 0; i < 3; ++i) { w[i] = left[i]; w[i].x += 1.0f; w[i].r = 0; w[i].b = 255; }      /* the right half, blue */
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)bytes, 0);
  }
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(wrote && pixel(16, 32) == 0xFFFF0000u && pixel(48, 32) == 0xFF0000FFu, "Map(WRITE_DISCARD) between two draws of one list: the first keeps its vertices (red left, blue right)");
  if (bytes) ID3D11Buffer_Release(bytes);

  const VertexF top[3] = {{-0.5f, 0.1f, 0.5f, 0, 1, 0, 1}, {0.5f, 0.1f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.9f, 0.5f, 0, 1, 0, 1}};
  VertexF bottom[3];
  for (int i = 0; i < 3; ++i) { bottom[i] = top[i]; bottom[i].y -= 1.0f; bottom[i].g = 0; bottom[i].r = 1; }
  ID3D11Buffer *floats = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, top, sizeof top);
  ID3D11Buffer *source = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, top, sizeof top);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(floats);
  ID3D11DeviceContext_Draw(g_context, 3, 0);                                                     /* green, top */
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)floats, 0, NULL, bottom, 0, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);                                                     /* red, bottom */
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)source, 0, NULL, top, 0, 0);
  VertexF moved[3];
  for (int i = 0; i < 3; ++i) { moved[i] = top[i]; moved[i].y -= 1.0f; moved[i].x -= 0.5f; moved[i].g = 0; moved[i].b = 1; }      /* lower left, blue */
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)source, 0, NULL, moved, 0, 0);
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)floats, (ID3D11Resource *)source);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(green(pixel(32, 16)) == 255 && red(pixel(32, 16)) == 0 && red(pixel(34, 52)) == 255 && blue(pixel(14, 50)) == 255,
        "UpdateSubresource and CopyResource between draws of one list: each draw has the vertices it was drawn with");
  if (floats) ID3D11Buffer_Release(floats);
  if (source) ID3D11Buffer_Release(source);
}

/* Many draws of one list from one buffer at different offsets, as ANGLE streams vertices: with colours as bytes each offset is a converted copy of its own. */
static void test_streamed_offsets(void) {
  enum { N = 16 };
  VertexB v[N * 3];
  for (int i = 0; i < N; ++i) {
    const float cx = -0.75f + (float)(i % 4) * 0.5f, cy = 0.75f - (float)(i / 4) * 0.5f;
    for (int k = 0; k < 3; ++k) {
      VertexB *p = &v[i * 3 + k];
      p->x = cx + (k == 0 ? -0.2f : k == 1 ? 0.2f : 0.0f);
      p->y = cy + (k == 2 ? 0.2f : -0.2f);
      p->z = 0.5f;
      p->r = (BYTE)(i * 16 + 15); p->g = (BYTE)(255 - i * 16); p->b = (BYTE)(i & 1 ? 255 : 0); p->a = 255;
    }
  }
  ID3D11Buffer *buffer = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_IASetInputLayout(g_context, g_layout_bytes);
  const UINT stride = sizeof(VertexB);
  for (int i = 0; i < N; ++i) {
    const UINT offset = (UINT)(i * 3) * stride;
    ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &buffer, &stride, &offset);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
  }
  read_target();
  int good = 0;
  for (int i = 0; i < N; ++i) {
    const int x = 8 + (i % 4) * 16, y = 8 + (i / 4) * 16 + 2;
    const UINT32 p = pixel(x, y);
    if (red(p) == i * 16 + 15 && green(p) == 255 - i * 16 && blue(p) == (i & 1 ? 255 : 0)) ++good;
  }
  check(good == N, "sixteen draws of one list from one buffer at sixteen offsets (colours as bytes): each triangle in its place and colour");
  if (good != N) printf("d3d11test: (%d of %d right)\n", good, (int)N);
  if (buffer) ID3D11Buffer_Release(buffer);
}

static void test_pixel_constants(void) {
  /* ps_cbuf: the average of two of the 64 colours of its own constant buffer, plus a tenth of the vertex colour. All 64 are green here; the
   * vertex shader's matrix is in the vertex shader's b0, and is not what the pixel shader's b0 reads. */
  float colours[64][4];
  for (int i = 0; i < 64; ++i) { colours[i][0] = 0; colours[i][1] = 1; colours[i][2] = 0; colours[i][3] = 1; }
  ID3D11Buffer *constants = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, colours, sizeof colours);
  ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 0.1f);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_cbuf, NULL, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &constants);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(green(pixel(32, 40)) == 255 && red(pixel(32, 40)) < 10 && blue(pixel(32, 40)) < 10, "the pixel shader's own constant buffer, beside the vertex shader's");
  for (int i = 0; i < 64; ++i) { colours[i][0] = 1; colours[i][1] = 0; }
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)constants, 0, NULL, colours, 0, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(red(pixel(32, 40)) == 255 && green(pixel(32, 40)) < 10, "... and after UpdateSubresource of it");
  ID3D11Buffer *none = NULL;
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &none);
  if (constants) ID3D11Buffer_Release(constants);
  if (vertices) ID3D11Buffer_Release(vertices);
}

/* Constant buffers over the draws of one list: a buffer bound to draw after draw, bound again after another, rewritten between draws (Map with discard,
 * UpdateSubresource), a window of one, no buffer at all. Each draw reads the constants as they were when it was made. */
static void test_constants_over_draws(void) {
  float colours[128][4];
  memset(colours, 0, sizeof colours);
  for (int i = 0; i < 128; ++i) { colours[i][1] = 1; colours[i][3] = 1; }
  ID3D11Buffer *green_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, colours, 64 * 16);
  for (int i = 0; i < 64; ++i) { colours[i][0] = 1; colours[i][1] = 0; }
  ID3D11Buffer *red_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, colours, 64 * 16);
  ID3D11Buffer *window_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, colours, 128 * 16);      /* (64 of red, then 64 of green) */
  ID3D11Buffer *dynamic = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, NULL, 64 * 16);
  ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 0.1f);
  ID3D11DeviceContext1 *context1 = NULL;
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext1, (void **)&context1);
  check(green_buffer && red_buffer && window_buffer && dynamic && vertices && context1, "constant buffers for the draws of one list");
  if (!green_buffer || !red_buffer || !window_buffer || !dynamic || !vertices || !context1) return;
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_cbuf, NULL, 0);
  int cell = 0;
#define NEXT_CELL() do { const D3D11_VIEWPORT v_ = {(float)(cell % 4 * 16), (float)(cell / 4 * 16), 16, 16, 0, 1}; ID3D11DeviceContext_RSSetViewports(g_context, 1, &v_); ++cell; } while (0)
#define FILL_DYNAMIC(r, g, b) do { D3D11_MAPPED_SUBRESOURCE m_; \
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)dynamic, 0, D3D11_MAP_WRITE_DISCARD, 0, &m_)) && m_.pData) { \
      for (int i_ = 0; i_ < 64; ++i_) { float *k_ = (float *)m_.pData + i_ * 4; k_[0] = (r); k_[1] = (g); k_[2] = (b); k_[3] = 1; } \
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)dynamic, 0); } } while (0)
  ID3D11Buffer *none = NULL;
  /* 0, 1: one buffer for two draws; 2: another; 3: the first again */
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &green_buffer);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &red_buffer);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &green_buffer);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 4, 5, 6: a dynamic buffer written anew before each draw */
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &dynamic);
  FILL_DYNAMIC(0, 0, 1);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  FILL_DYNAMIC(1, 0, 0);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  FILL_DYNAMIC(0, 1, 0);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 7: the first buffer after UpdateSubresource made it blue (the draws before keep its green) */
  for (int i = 0; i < 64; ++i) { colours[i][0] = 0; colours[i][1] = 0; colours[i][2] = 1; }
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)green_buffer, 0, NULL, colours, 0, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &green_buffer);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 8: no buffer: zeros, and the tenth of the vertex colour alone; 9: the dynamic one again, as it was left */
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &none);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &dynamic);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 10, 11: the two halves of one buffer as windows, the second half first; 12: the whole of it (its first 64 are what the shader reads) */
  UINT first = 64, number = 64;
  ID3D11DeviceContext1_PSSetConstantBuffers1(context1, 0, 1, &window_buffer, &first, &number);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  first = 0;
  ID3D11DeviceContext1_PSSetConstantBuffers1(context1, 0, 1, &window_buffer, &first, &number);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &window_buffer);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 13: a window shorter than the shader's buffer: the constants past it read zero (the shader reads k[3 ..] and k[.. 63]: half the red) */
  first = 0, number = 16;
  ID3D11DeviceContext1_PSSetConstantBuffers1(context1, 0, 1, &window_buffer, &first, &number);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  /* 14: the vertex shader's matrix rewritten (half the size) with the pixel shader's buffer as it is; 15: and back */
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &red_buffer);
  set_matrix(0.5f, 0.5f, 0, 0);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
  set_matrix(1, 1, 0, 0);
  NEXT_CELL(); ID3D11DeviceContext_Draw(g_context, 3, 0);
#undef NEXT_CELL
#undef FILL_DYNAMIC
  read_target();
#define AT(n) pixel((n) % 4 * 16 + 8, (n) / 4 * 16 + 9)
/* (the shader adds a tenth of the vertex colour: a channel the constants leave at 0 reads 3) */
#define CLOSE_TO(v, want) ((want) ? (v) == 255 : (v) < 10)
#define IS(n, r, g, b) (CLOSE_TO(red(AT(n)), r) && CLOSE_TO(green(AT(n)), g) && CLOSE_TO(blue(AT(n)), b))
  check(IS(0, 0, 255, 0) && IS(1, 0, 255, 0) && IS(2, 255, 0, 0) && IS(3, 0, 255, 0), "one constant buffer for two draws, another, the first again: each draw its own");
  check(IS(4, 0, 0, 255) && IS(5, 255, 0, 0) && IS(6, 0, 255, 0), "a dynamic constant buffer written anew (Map with discard) before each of three draws of one list");
  check(IS(7, 0, 0, 255) && IS(0, 0, 255, 0) && IS(3, 0, 255, 0), "UpdateSubresource of a constant buffer between draws: the draws before it keep what it held");
  check(red(AT(8)) < 10 && green(AT(8)) < 10 && blue(AT(8)) < 10 && (AT(8) & 0xFFFFFFu) != 0 && IS(9, 0, 255, 0), "no constant buffer bound reads zeros; the dynamic one after it as it was left");
  check(IS(10, 0, 255, 0) && IS(11, 255, 0, 0) && IS(12, 255, 0, 0), "two windows of one constant buffer (PSSetConstantBuffers1), then the whole of it");
  check(red(AT(13)) > 120 && red(AT(13)) < 135 && green(AT(13)) < 10, "a window shorter than the shader's buffer: zeros past it");
  check(IS(14, 255, 0, 0) && (pixel(2 * 16 + 8, 3 * 16 + 13) & 0xFFFFFFu) == 0 && IS(15, 255, 0, 0) && red(pixel(3 * 16 + 8, 3 * 16 + 13)) == 255,
        "the vertex shader's constants rewritten between draws with the pixel shader's as they are");
  if (!IS(0, 0, 255, 0) || !IS(6, 0, 255, 0) || !IS(12, 255, 0, 0) || red(AT(13)) < 120 || red(AT(13)) > 135) for (int n = 0; n < 16; ++n) printf("d3d11test: (cell %d: %08x)\n", n, (unsigned)AT(n));
#undef AT
#undef IS
#undef CLOSE_TO
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &none);
  ID3D11DeviceContext1_Release(context1);
  ID3D11Buffer_Release(green_buffer);
  ID3D11Buffer_Release(red_buffer);
  ID3D11Buffer_Release(window_buffer);
  ID3D11Buffer_Release(dynamic);
  ID3D11Buffer_Release(vertices);
}

/* More draws than the runtime keeps in one command list (d3d11.dll sends the list every LIST_DRAWS draws, 256, so that the kernel runs it while the program
 * records on): 900 draws, one for each of 900 cells of two pixels, with nothing read between them. What is bound - shaders, buffers, targets, the blend state -
 * carries over from list to list, and a dynamic constant buffer written before each draw is each draw's own. */
static void test_many_draws(void) {
  ID3D11Buffer *dynamic = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, NULL, 64 * 16);
  ID3D11Buffer *vertices = triangle(0.5f, 0, 0, 0);
  check(dynamic && vertices, "a dynamic constant buffer and a triangle for many draws");
  if (!dynamic || !vertices) return;
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_cbuf, NULL, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &dynamic);
  set_matrix(4, 4, 0, 0);      /* (the triangle covers the whole of its cell) */
  enum { DRAWS = 900 };
  for (int n = 0; n < DRAWS; ++n) {
    const D3D11_VIEWPORT cell = {(float)(n % 32 * 2), (float)(n / 32 * 2), 2, 2, 0, 1};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)dynamic, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)) && m.pData) {
      for (int i = 0; i < 64; ++i) { float *k = (float *)m.pData + i * 4; k[0] = (float)(n % 3 == 0); k[1] = (float)(n % 3 == 1); k[2] = (float)(n % 3 == 2); k[3] = 1; }
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)dynamic, 0);
    }
    ID3D11DeviceContext_RSSetViewports(g_context, 1, &cell);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
  }
  read_target();
  int good = 0, untouched = 0;
  for (int n = 0; n < 32 * 32; ++n) {
    const UINT32 p = pixel(n % 32 * 2, n / 32 * 2);
    if (n < DRAWS) good += red(p) == (n % 3 == 0 ? 255 : 0) && green(p) == (n % 3 == 1 ? 255 : 0) && blue(p) == (n % 3 == 2 ? 255 : 0);
    else untouched += (p & 0xFFFFFFu) == 0;
  }
  check(good == DRAWS && untouched == 32 * 32 - DRAWS, "900 draws with nothing read between them: each cell its own colour, across the lists they were sent in");
  if (good != DRAWS) printf("d3d11test: (%d of %d right, %d untouched)\n", good, (int)DRAWS, untouched);
  ID3D11Buffer *none = NULL;
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &none);
  set_matrix(1, 1, 0, 0);
  ID3D11Buffer_Release(dynamic);
  ID3D11Buffer_Release(vertices);
}

static void test_texture(void) {
  /* ps_tex: the texture at twice the vertex colour's red and green, times the vertex colour. The colour (0.1, 0.1, 1) samples the first of 2 x 2
   * texels and keeps its blue. */
  const UINT32 texels[4] = {0xFFFFFFFFu, 0xFF000000u, 0xFF000000u, 0xFF000000u};
  D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA initial = {texels, 8, 0};
  D3D11_SAMPLER_DESC sampler_desc;
  memset(&sampler_desc, 0, sizeof sampler_desc);
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
  ID3D11Texture2D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL;
  ID3D11SamplerState *sampler = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &texture);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(g_device, &sampler_desc, &sampler);
  check(SUCCEEDED(hr) && texture && view && sampler, "a texture with its first pixels, a view of it, a sampler");
  if (FAILED(hr)) return;
  ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(blue(pixel(32, 40)) == 255 && red(pixel(32, 40)) > 15 && red(pixel(32, 40)) < 40, "a sampled texture: its white texel times the vertex colour");
  const UINT32 black = 0xFF000000u;
  const D3D11_BOX box = {0, 0, 0, 1, 1, 1};
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)texture, 0, &box, &black, 4, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(blue(pixel(32, 40)) == 0, "... and black after UpdateSubresource of that texel");

  /* a dynamic texture written through Map */
  D3D11_TEXTURE2D_DESC dynamic_desc = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0};
  ID3D11Texture2D *dynamic = NULL;
  ID3D11ShaderResourceView *dynamic_view = NULL;
  D3D11_MAPPED_SUBRESOURCE mapped;
  int written = SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &dynamic_desc, NULL, &dynamic)) &&
                SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)dynamic, NULL, &dynamic_view)) &&
                SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)dynamic, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData && mapped.RowPitch >= 8;
  if (written) {
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) ((UINT32 *)((BYTE *)mapped.pData + (size_t)y * mapped.RowPitch))[x] = 0xFFFFFFFFu;
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)dynamic, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &dynamic_view);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
  }
  check(written && blue(pixel(32, 40)) == 255, "a dynamic texture filled through Map");
  ID3D11ShaderResourceView *bound = NULL;
  ID3D11DeviceContext_PSGetShaderResources(g_context, 0, 1, &bound);
  check(bound == (written ? dynamic_view : view), "PSGetShaderResources gives back what is bound");
  if (bound) ID3D11ShaderResourceView_Release(bound);
  ID3D11ShaderResourceView *none = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  if (dynamic_view) ID3D11ShaderResourceView_Release(dynamic_view);
  if (dynamic) ID3D11Texture2D_Release(dynamic);
  if (vertices) ID3D11Buffer_Release(vertices);
  ID3D11SamplerState_Release(sampler);
  ID3D11ShaderResourceView_Release(view);
  ID3D11Texture2D_Release(texture);
}

/* A texture drawn into and then sampled with nothing sent in between: the draw that samples it sees what the list drew, not what the texture held before the
 * list. (A deferred renderer does this for every pass of every frame.) */
static void test_sampled_after_drawn(void) {
  D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
  D3D11_SAMPLER_DESC sampler_desc;
  memset(&sampler_desc, 0, sizeof sampler_desc);
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
  ID3D11Texture2D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL, *none = NULL;
  ID3D11RenderTargetView *into = NULL;
  ID3D11SamplerState *sampler = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &texture);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)texture, NULL, &into);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(g_device, &sampler_desc, &sampler);
  check(SUCCEEDED(hr) && texture && view && into && sampler, "a texture that is a render target and a shader resource");
  if (SUCCEEDED(hr)) {
    const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
    const D3D11_VIEWPORT left = {0, 0, SIZE / 2, SIZE, 0, 1}, right = {SIZE / 2, 0, SIZE / 2, SIZE, 0, 1};
    ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f);
    /* its first contents, shown once, so that it holds something from before the list that is under test */
    ID3D11DeviceContext_ClearRenderTargetView(g_context, into, black);
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(blue(pixel(SIZE / 2, SIZE * 5 / 8)) == 0, "a render target sampled: black as it was cleared");
    /* white drawn into it and sampled on the left; black drawn into it again and sampled on the right - no Flush, nothing read, in between */
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
    ID3D11DeviceContext_ClearRenderTargetView(g_context, into, white);
    begin(NULL);
    clear(0, 0, 0);
    ID3D11DeviceContext_RSSetViewports(g_context, 1, &left);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
    ID3D11DeviceContext_ClearRenderTargetView(g_context, into, black);
    ID3D11DeviceContext_RSSetViewports(g_context, 1, &right);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(blue(pixel(SIZE / 4, SIZE * 5 / 8)) == 255, "sampled after the list drew into it: what the list drew");
    check(blue(pixel(SIZE * 3 / 4, SIZE * 5 / 8)) == 0 && red(pixel(SIZE * 3 / 4, SIZE * 5 / 8)) == 0, "... and what it drew after that, for the draw that follows");
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
    /* The other way round, as a blur that goes back and forth between two targets does it: the texture sampled (black, on the left), then drawn into - a blue
     * triangle that covers it, by a draw, not a clear -, then sampled again (on the right), with nothing sent in between. The first draw has what the texture held
     * when it was recorded, the second what the draw into it left. */
    {
      ID3D11Buffer *blue_triangle = triangle(0.5f, 0.0f, 0.0f, 1.0f);
      const D3D11_VIEWPORT small = {0, 0, 2, 2, 0, 1};
      begin(NULL);
      clear(0, 0, 0);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
      ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
      ID3D11DeviceContext_RSSetViewports(g_context, 1, &left);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &into, NULL);
      ID3D11DeviceContext_RSSetViewports(g_context, 1, &small);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      set_matrix(4, 4, 0, 0);      /* (the triangle covers the whole of the 2 x 2 texture) */
      bind_floats(blue_triangle);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      begin(NULL);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
      ID3D11DeviceContext_RSSetViewports(g_context, 1, &right);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      read_target();
      check(blue(pixel(SIZE / 4, SIZE * 5 / 8)) == 0 && red(pixel(SIZE / 4, SIZE * 5 / 8)) == 0, "drawn into after the list sampled it: the draw before has what it held then");
      check(blue(pixel(SIZE * 3 / 4, SIZE * 5 / 8)) == 255 && red(pixel(SIZE * 3 / 4, SIZE * 5 / 8)) == 0, "... and the draw after what was drawn into it");
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      if (blue_triangle) ID3D11Buffer_Release(blue_triangle);
    }
    if (vertices) ID3D11Buffer_Release(vertices);
  }
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (into) ID3D11RenderTargetView_Release(into);
  if (view) ID3D11ShaderResourceView_Release(view);
  if (texture) ID3D11Texture2D_Release(texture);
}

static void test_depth_and_blend(void) {
  D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
  ID3D11Texture2D *depth = NULL;
  ID3D11DepthStencilView *depth_view = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &depth);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, NULL, &depth_view);
  check(SUCCEEDED(hr) && depth_view, "a depth buffer and its view");
  ID3D11Buffer *near_red = triangle(0.2f, 1, 0, 0), *far_green = triangle(0.8f, 0, 1, 0);
  if (SUCCEEDED(hr)) {
    begin(depth_view);
    clear(0, 0, 0);
    ID3D11DeviceContext_ClearDepthStencilView(g_context, depth_view, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11DeviceContext_Flush(g_context);      /* (the clear must not be lost with the list it was asked in) */
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    bind_floats(near_red);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    bind_floats(far_green);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(pixel(32, 40) == 0xFFFF0000u, "the depth test (the default state): the nearer red triangle stays in front of the green one drawn after it");
    /* the same two with the depth test switched off: the later one wins */
    D3D11_DEPTH_STENCIL_DESC off_desc;
    memset(&off_desc, 0, sizeof off_desc);
    off_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ID3D11DepthStencilState *off = NULL;
    ID3D11Device_CreateDepthStencilState(g_device, &off_desc, &off);
    ID3D11DeviceContext_OMSetDepthStencilState(g_context, off, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(off && pixel(32, 40) == 0xFF00FF00u, "a depth-stencil state without the test: the green one is drawn over it");
    if (off) ID3D11DepthStencilState_Release(off);
  }
  /* adding blend: red, then green on top, is yellow */
  D3D11_BLEND_DESC blend_desc;
  memset(&blend_desc, 0, sizeof blend_desc);
  blend_desc.RenderTarget[0].BlendEnable = TRUE;
  blend_desc.RenderTarget[0].SrcBlend = blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
  blend_desc.RenderTarget[0].SrcBlendAlpha = blend_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
  blend_desc.RenderTarget[0].BlendOp = blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  ID3D11BlendState *blend = NULL;
  ID3D11Device_CreateBlendState(g_device, &blend_desc, &blend);
  begin(NULL);
  clear(0, 0, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_OMSetBlendState(g_context, blend, NULL, 0xFFFFFFFFu);
  bind_floats(near_red);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  bind_floats(far_green);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  check(blend && red(pixel(32, 40)) == 255 && green(pixel(32, 40)) == 255 && blue(pixel(32, 40)) == 0, "a blend state that adds: red and green make yellow");
  ID3D11BlendState *bound = NULL;
  FLOAT factor[4];
  UINT mask = 0;
  ID3D11DeviceContext_OMGetBlendState(g_context, &bound, factor, &mask);
  check(bound == blend && mask == 0xFFFFFFFFu, "OMGetBlendState gives back the state and the mask");
  if (bound) ID3D11BlendState_Release(bound);
  ID3D11DeviceContext_OMSetBlendState(g_context, NULL, NULL, 0xFFFFFFFFu);
  if (blend) ID3D11BlendState_Release(blend);
  if (near_red) ID3D11Buffer_Release(near_red);
  if (far_green) ID3D11Buffer_Release(far_green);
  ID3D11RenderTargetView *no_target = NULL;
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &no_target, NULL);
  if (depth_view) ID3D11DepthStencilView_Release(depth_view);
  if (depth) ID3D11Texture2D_Release(depth);
}

static void test_indexed(void) {
  const VertexF v[4] = {{-1, -1, 0.5f, 0, 0, 1, 1}, {-1, 1, 0.5f, 0, 0, 1, 1}, {1, 1, 0.5f, 0, 0, 1, 1}, {1, -1, 0.5f, 0, 0, 1, 1}};
  const WORD indices[6] = {0, 1, 2, 0, 2, 3};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  ID3D11Buffer *index_buffer = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, indices, sizeof indices);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_IASetIndexBuffer(g_context, index_buffer, DXGI_FORMAT_R16_UINT, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_DrawIndexed(g_context, 6, 0, 0);
  read_target();
  check(pixel(1, 1) == 0xFF0000FFu && pixel(62, 62) == 0xFF0000FFu && pixel(62, 1) == 0xFF0000FFu && pixel(1, 62) == 0xFF0000FFu, "DrawIndexed: two triangles cover the target");
  /* a scissor rectangle, with a rasterizer state that uses it */
  D3D11_RASTERIZER_DESC raster = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, TRUE, FALSE, FALSE};
  ID3D11RasterizerState *scissored = NULL;
  const D3D11_RECT rect = {0, 0, 32, SIZE};
  ID3D11Device_CreateRasterizerState(g_device, &raster, &scissored);
  clear(0, 0, 0);
  ID3D11DeviceContext_RSSetState(g_context, scissored);
  ID3D11DeviceContext_RSSetScissorRects(g_context, 1, &rect);
  ID3D11DeviceContext_DrawIndexed(g_context, 6, 0, 0);
  read_target();
  check(scissored && pixel(8, 32) == 0xFF0000FFu && pixel(56, 32) == 0xFF000000u, "a scissor rectangle keeps the draw to the left half");
  ID3D11Buffer *bound = NULL;
  DXGI_FORMAT format = 0;
  UINT offset = 99;
  D3D11_PRIMITIVE_TOPOLOGY topology = 0;
  ID3D11DeviceContext_IAGetIndexBuffer(g_context, &bound, &format, &offset);
  ID3D11DeviceContext_IAGetPrimitiveTopology(g_context, &topology);
  check(bound == index_buffer && format == DXGI_FORMAT_R16_UINT && offset == 0 && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, "IAGetIndexBuffer and IAGetPrimitiveTopology");
  if (bound) ID3D11Buffer_Release(bound);
  ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
  if (scissored) ID3D11RasterizerState_Release(scissored);
  if (vertices) ID3D11Buffer_Release(vertices);
  if (index_buffer) ID3D11Buffer_Release(index_buffer);
}

static void test_swap_chain(void) {
  WNDCLASSW cls;
  memset(&cls, 0, sizeof cls);
  cls.lpfnWndProc = DefWindowProcW;
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpszClassName = L"d3d11test";
  RegisterClassW(&cls);
  const HWND window = CreateWindowExW(0, L"d3d11test", L"d3d11test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, 160, 120, NULL, NULL, cls.hInstance, NULL);
  check(window != NULL, "a window for the swap chain");
  if (!window) return;
  DXGI_SWAP_CHAIN_DESC desc;
  memset(&desc, 0, sizeof desc);
  desc.BufferDesc.Width = 96;
  desc.BufferDesc.Height = 64;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 1;
  desc.OutputWindow = window;
  desc.Windowed = TRUE;
  IDXGISwapChain *chain = NULL;
  ID3D11Device *device = NULL;
  ID3D11DeviceContext *context = NULL;
  const HRESULT made = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &desc, &chain, &device, NULL, &context);
  check(made == S_OK && chain && device && context, "D3D11CreateDeviceAndSwapChain");
  if (made == S_OK && chain && device && context) {
    ID3D11Texture2D *back = NULL, *copy = NULL;
    ID3D11RenderTargetView *view = NULL;
    D3D11_TEXTURE2D_DESC back_desc;
    memset(&back_desc, 0, sizeof back_desc);
    HRESULT hr = IDXGISwapChain_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr) && back) ID3D11Texture2D_GetDesc(back, &back_desc);
    check(SUCCEEDED(hr) && back && back_desc.Width == 96 && back_desc.Height == 64, "the swap chain's back buffer as a texture");
    if (SUCCEEDED(hr) && back) hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)back, NULL, &view);
    if (SUCCEEDED(hr) && view) {
      const float blue_colour[4] = {0, 0, 1, 1};
      ID3D11DeviceContext_ClearRenderTargetView(context, view, blue_colour);
      check(IDXGISwapChain_Present(chain, 0, 0) == S_OK, "Present");
      D3D11_TEXTURE2D_DESC copy_desc = back_desc;
      copy_desc.Usage = D3D11_USAGE_STAGING;
      copy_desc.BindFlags = 0;
      copy_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      D3D11_MAPPED_SUBRESOURCE mapped;
      UINT32 first = 0;
      if (SUCCEEDED(ID3D11Device_CreateTexture2D(device, &copy_desc, NULL, &copy)) && copy) {
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)copy, (ID3D11Resource *)back);
        if (SUCCEEDED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
          first = *(const UINT32 *)mapped.pData;
          ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
        }
      }
      check(first == 0xFF0000FFu, "the back buffer holds what was cleared into it");
      /* What was presented is what GDI reads from the window (on this system the window may be showing the frame from the GPU: reading it brings it into the
       * window's own pixels), also for a second frame presented after that, and GDI's drawing goes over it. */
      HDC dc = GetDC(window);
      check(dc != NULL && GetPixel(dc, 5, 5) == RGB(0, 0, 255), "... and the window shows it to GDI");
      if (dc) ReleaseDC(window, dc);
      const float red_colour[4] = {1, 0, 0, 1};
      ID3D11DeviceContext_ClearRenderTargetView(context, view, red_colour);
      check(IDXGISwapChain_Present(chain, 0, 0) == S_OK, "a second Present");
      dc = GetDC(window);
      check(dc != NULL && GetPixel(dc, 5, 5) == RGB(255, 0, 0), "... which the window shows in its turn");
      if (dc) {
        SetPixel(dc, 5, 5, RGB(0, 255, 0));
        check(GetPixel(dc, 5, 5) == RGB(0, 255, 0) && GetPixel(dc, 20, 20) == RGB(255, 0, 0), "... and GDI draws over, the rest of the frame staying");
        ReleaseDC(window, dc);
      }
    } else check(0, "a render target view of the back buffer");
    if (copy) ID3D11Texture2D_Release(copy);
    if (view) ID3D11RenderTargetView_Release(view);
    if (back) ID3D11Texture2D_Release(back);
  }
  if (chain) IDXGISwapChain_Release(chain);
  if (context) ID3D11DeviceContext_Release(context);
  if (device) check(ID3D11Device_Release(device) == 0, "the second device is gone with its last reference");
  DestroyWindow(window);
}

/* A multisampled swap chain (the bit-block transfer effects): its back buffer is a multisampled texture, Present shows it resolved. A flip effect, a count the adapter
 * has not got and a quality that is no level are refused. */
static void test_swap_chain_multisampled(void) {
  UINT levels = 0;
  ID3D11Device_CheckMultisampleQualityLevels(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, 4, &levels);
  const HWND window = CreateWindowExW(0, L"d3d11test", L"d3d11test msaa", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 160, 120, NULL, NULL, GetModuleHandleW(NULL), NULL);
  check(window != NULL, "a window for the multisampled swap chain");
  if (!window) return;
  DXGI_SWAP_CHAIN_DESC desc;
  memset(&desc, 0, sizeof desc);
  desc.BufferDesc.Width = 96;
  desc.BufferDesc.Height = 64;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 4;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 1;
  desc.OutputWindow = window;
  desc.Windowed = TRUE;
  IDXGISwapChain *chain = NULL;
  ID3D11Device *device = NULL;
  ID3D11DeviceContext *context = NULL;
  HRESULT made = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &desc, &chain, &device, NULL, &context);
  if (levels == 0) {
    check(FAILED(made) && !chain, "an adapter without 4x refuses the multisampled swap chain");
  } else {
    check(made == S_OK && chain && device && context, "a swap chain of 4 samples");
  }
  if (made == S_OK && chain && device && context) {
    DXGI_SWAP_CHAIN_DESC got;
    memset(&got, 0, sizeof got);
    check(IDXGISwapChain_GetDesc(chain, &got) == S_OK && got.SampleDesc.Count == 4 && got.SampleDesc.Quality == 0, "... whose description says 4 samples");
    ID3D11Texture2D *back = NULL;
    ID3D11RenderTargetView *view = NULL;
    D3D11_TEXTURE2D_DESC back_desc;
    memset(&back_desc, 0, sizeof back_desc);
    HRESULT hr = IDXGISwapChain_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr) && back) ID3D11Texture2D_GetDesc(back, &back_desc);
    check(SUCCEEDED(hr) && back && back_desc.Width == 96 && back_desc.Height == 64 && back_desc.SampleDesc.Count == 4 && (back_desc.BindFlags & D3D11_BIND_RENDER_TARGET),
          "... and whose back buffer is a texture of 4 samples");
    if (SUCCEEDED(hr) && back) hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)back, NULL, &view);
    check(SUCCEEDED(hr) && view, "a render target view of the multisampled back buffer");
    if (SUCCEEDED(hr) && view) {
      const float blue_colour[4] = {0, 0, 1, 1}, red_colour[4] = {1, 0, 0, 1};
      ID3D11DeviceContext_ClearRenderTargetView(context, view, blue_colour);
      check(IDXGISwapChain_Present(chain, 0, 0) == S_OK, "Present of the multisampled swap chain");
      HDC dc = GetDC(window);
      check(dc != NULL && GetPixel(dc, 5, 5) == RGB(0, 0, 255) && GetPixel(dc, 90, 60) == RGB(0, 0, 255), "... the window shows the samples resolved");
      if (dc) ReleaseDC(window, dc);
      ID3D11DeviceContext_ClearRenderTargetView(context, view, red_colour);
      check(IDXGISwapChain_Present(chain, 1, 0) == S_OK, "a second Present of it");
      dc = GetDC(window);
      check(dc != NULL && GetPixel(dc, 5, 5) == RGB(255, 0, 0), "... which the window shows in its turn");
      if (dc) ReleaseDC(window, dc);
    }
    if (view) ID3D11RenderTargetView_Release(view);
    if (back) ID3D11Texture2D_Release(back);
    ID3D11DeviceContext_ClearState(context);
    /* (ResizeBuffers keeps the sample count) */
    hr = IDXGISwapChain_ResizeBuffers(chain, 1, 48, 32, DXGI_FORMAT_UNKNOWN, 0);
    back = NULL;
    memset(&back_desc, 0, sizeof back_desc);
    if (SUCCEEDED(hr) && SUCCEEDED(IDXGISwapChain_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back)) && back) ID3D11Texture2D_GetDesc(back, &back_desc);
    check(SUCCEEDED(hr) && back_desc.Width == 48 && back_desc.Height == 32 && back_desc.SampleDesc.Count == 4, "ResizeBuffers of the multisampled swap chain");
    check(IDXGISwapChain_Present(chain, 0, 0) == S_OK, "... and its Present");
    if (back) ID3D11Texture2D_Release(back);
    /* (what the factory refuses, on the same device) */
    IDXGIFactory *factory = NULL;
    if (SUCCEEDED(IDXGISwapChain_GetParent(chain, &IID_IDXGIFactory, (void **)&factory)) && factory) {
      IDXGISwapChain *other = NULL;
      DXGI_SWAP_CHAIN_DESC bad = desc;
      bad.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
      bad.BufferCount = 2;
      check(IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &bad, &other) == DXGI_ERROR_INVALID_CALL && !other, "a flip model swap chain cannot be multisampled");
      bad = desc;
      bad.SampleDesc.Count = 3;
      check(IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &bad, &other) == DXGI_ERROR_INVALID_CALL && !other, "a swap chain of 3 samples is refused");
      bad = desc;
      bad.SampleDesc.Quality = levels;
      check(IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &bad, &other) == DXGI_ERROR_INVALID_CALL && !other, "a quality that is no level is refused");
      bad = desc;
      bad.SampleDesc.Count = 1;
      bad.SampleDesc.Quality = 1;
      check(IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &bad, &other) == DXGI_ERROR_INVALID_CALL && !other, "... and so is quality 1 of one sample");
      IDXGIFactory_Release(factory);
    }
  }
  if (chain) IDXGISwapChain_Release(chain);
  if (context) ID3D11DeviceContext_Release(context);
  if (device) ID3D11Device_Release(device);
  DestroyWindow(window);
}

/* Multisampling, as Skia (Chrome's compositor) wants it of an OpenGL ES 3 context: a 4x render target drawn into and resolved into an ordinary texture.
 * An adapter without 4x says so and refuses the texture. */
static void test_multisample(void) {
  UINT levels = 0;
  check(SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, 4, &levels)), "CheckMultisampleQualityLevels for 4 samples");
  D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
  ID3D11Texture2D *ms = NULL;
  const HRESULT made = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &ms);
  UINT support = 0;
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, &support);
  if (levels == 0) {
    printf("d3d11test: (this adapter has no 4x multisampling)\n");
    check(FAILED(made) && !ms && !(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET), "... so a 4x texture is refused and the format does not claim it");
    if (ms) ID3D11Texture2D_Release(ms);
    return;
  }
  check(SUCCEEDED(made) && ms && (support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) && (support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE),
        "a 4x render target, and the format says it can be one");
  ID3D11RenderTargetView *view = NULL;
  check(ms && SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)ms, NULL, &view)) && view, "... its view");
  if (!view) { if (ms) ID3D11Texture2D_Release(ms); return; }
  D3D11_RENDER_TARGET_VIEW_DESC vd;
  ID3D11RenderTargetView_GetDesc(view, &vd);
  check(vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DMS, "... which is a multisampled view");
  begin(NULL);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
  const float sky[4] = {0, 0, 1, 1};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, view, sky);
  ID3D11Buffer *vertices = triangle(0.5f, 0, 1, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_ResolveSubresource(g_context, (ID3D11Resource *)g_target, 0, (ID3D11Resource *)ms, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
  check(read_target(), "ResolveSubresource into the ordinary target, read back");
  int green_inside = 0, mixed = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) {
    const UINT32 p = g_pixels[i];
    if (green(p) > 250 && blue(p) < 5) ++green_inside;
    else if (green(p) > 20 && blue(p) > 20) ++mixed;      /* (an edge pixel: some samples green, some blue) */
  }
  printf("d3d11test: (resolved: corner %08x, middle %08x, %d green, %d on the edges)\n", (unsigned)pixel(0, 0), (unsigned)pixel(32, 32), green_inside, mixed);
  check(blue(pixel(0, 0)) > 250 && green(pixel(0, 0)) < 5 && green(pixel(32, 32)) > 250 && green_inside > 600, "the triangle drawn over the clear colour");
  check(mixed > 0, "edge pixels mix both colours (the samples were kept apart and averaged)");
  ID3D11RenderTargetView_Release(view);
  ID3D11Texture2D_Release(ms);
  /* The two patterns Direct3D 10.1 names as qualities, which are not among the counted levels. ANGLE (Chrome's WebGL) makes every multisampled texture with
   * D3D11_STANDARD_MULTISAMPLE_PATTERN and loses its context when that is refused. */
  ID3D11Texture2D *pattern = NULL;
  D3D11_TEXTURE2D_DESC got;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  desc.SampleDesc.Quality = (UINT)D3D11_STANDARD_MULTISAMPLE_PATTERN;
  check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern)) && pattern, "a 4x texture of D3D11_STANDARD_MULTISAMPLE_PATTERN");
  if (pattern) {
    ID3D11Texture2D_GetDesc(pattern, &got);
    check(got.SampleDesc.Count == 4 && got.SampleDesc.Quality == (UINT)D3D11_STANDARD_MULTISAMPLE_PATTERN, "... whose description keeps the pattern as its quality");
    view = NULL;
    check(SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)pattern, NULL, &view)) && view, "... its view");
    if (view) {
      begin(NULL);
      ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
      ID3D11DeviceContext_ClearRenderTargetView(g_context, view, sky);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ID3D11DeviceContext_ResolveSubresource(g_context, (ID3D11Resource *)g_target, 0, (ID3D11Resource *)pattern, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
      int standard_mixed = 0;
      check(read_target(), "... drawn into and resolved");
      for (int i = 0; i < SIZE * SIZE; ++i) standard_mixed += green(g_pixels[i]) > 20 && blue(g_pixels[i]) > 20;
      check(standard_mixed == mixed, "... as quality 0 is: the standard positions (the same edge pixels mix)");
      ID3D11RenderTargetView_Release(view);
    }
    ID3D11Texture2D_Release(pattern);
  }
  pattern = NULL;
  desc.SampleDesc.Count = 1;
  check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern)) && pattern, "the standard pattern of one sample");
  if (pattern) ID3D11Texture2D_Release(pattern);
  pattern = NULL;
  desc.SampleDesc.Count = 3;
  check(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern) == E_INVALIDARG && !pattern, "the standard pattern of 3 samples, which has none: E_INVALIDARG");
  if (pattern) ID3D11Texture2D_Release(pattern);
  pattern = NULL;
  desc.SampleDesc.Count = 4;
  desc.SampleDesc.Quality = levels;
  check(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern) == E_INVALIDARG && !pattern, "a quality that is no level and no pattern: E_INVALIDARG");
  if (pattern) ID3D11Texture2D_Release(pattern);
  pattern = NULL;
  desc.SampleDesc.Quality = (UINT)D3D11_CENTER_MULTISAMPLE_PATTERN;
  desc.SampleDesc.Count = 1;
  check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern)) && pattern, "the centre pattern of one sample");
  if (pattern) ID3D11Texture2D_Release(pattern);
  pattern = NULL;
  desc.SampleDesc.Count = 4;
  const HRESULT centre = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &pattern);
  if (FAILED(centre)) {
    printf("d3d11test: (this adapter does not move its samples: no 4x D3D11_CENTER_MULTISAMPLE_PATTERN)\n");
    check(centre == E_INVALIDARG && !pattern, "... so a 4x texture of the centre pattern is E_INVALIDARG");
  } else {
    view = NULL;
    check(pattern && SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)pattern, NULL, &view)) && view, "a 4x texture of D3D11_CENTER_MULTISAMPLE_PATTERN and its view");
    if (view) {
      begin(NULL);
      ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
      ID3D11DeviceContext_ClearRenderTargetView(g_context, view, sky);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ID3D11DeviceContext_ResolveSubresource(g_context, (ID3D11Resource *)g_target, 0, (ID3D11Resource *)pattern, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
      int centre_mixed = 0, centre_green = 0;
      check(read_target(), "... drawn into and resolved");
      for (int i = 0; i < SIZE * SIZE; ++i) {
        centre_mixed += green(g_pixels[i]) > 20 && blue(g_pixels[i]) > 20;
        centre_green += green(g_pixels[i]) > 250 && blue(g_pixels[i]) < 5;
      }
      printf("d3d11test: (centre pattern: %d green, %d on the edges)\n", centre_green, centre_mixed);
      check(centre_mixed == 0 && centre_green > 600, "every sample at the pixel's centre: a pixel is all the triangle's or all the clear colour's");
      /* (and the standard positions again for the next targets) */
      ID3D11RenderTargetView *plain_view = NULL;
      ID3D11Texture2D *plain = NULL;
      desc.SampleDesc.Quality = 0;
      if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &plain)) && SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)plain, NULL, &plain_view))) {
        ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &plain_view, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(g_context, plain_view, sky);
        ID3D11DeviceContext_Draw(g_context, 3, 0);
        ID3D11DeviceContext_ResolveSubresource(g_context, (ID3D11Resource *)g_target, 0, (ID3D11Resource *)plain, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
        int after = 0;
        check(read_target(), "a quality 0 target drawn after it");
        for (int i = 0; i < SIZE * SIZE; ++i) after += green(g_pixels[i]) > 20 && blue(g_pixels[i]) > 20;
        check(after == mixed, "... has the standard positions again");
      }
      if (plain_view) ID3D11RenderTargetView_Release(plain_view);
      if (plain) ID3D11Texture2D_Release(plain);
      ID3D11RenderTargetView_Release(view);
    }
    if (pattern) ID3D11Texture2D_Release(pattern);
  }
  ID3D11Buffer_Release(vertices);
  begin(NULL);
}

/* One- and two-channel textures, as Chrome keeps the planes of video frames: an R8 render target cleared and drawn into (only red is written), and RG8 data
 * that comes back as it went in. */
static void test_small_formats(void) {
  D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, DXGI_FORMAT_R8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_TEXTURE2D_DESC staging = {SIZE, SIZE, 1, 1, DXGI_FORMAT_R8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  ID3D11Texture2D *r8 = NULL, *r8_read = NULL;
  ID3D11RenderTargetView *view = NULL;
  UINT support = 0;
  check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R8_UNORM, &support)) && (support & D3D11_FORMAT_SUPPORT_RENDER_TARGET), "R8 can be a render target");
  check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &r8)) && SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &staging, NULL, &r8_read)) &&
        SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)r8, NULL, &view)), "an R8 render target, its view and an R8 staging texture");
  if (view && r8_read) {
    begin(NULL);
    ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
    const float half[4] = {0.5f, 0.75f, 0.25f, 0.5f};
    ID3D11DeviceContext_ClearRenderTargetView(g_context, view, half);
    ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);      /* (white: 1 into red) */
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)r8_read, (ID3D11Resource *)r8);
    D3D11_MAPPED_SUBRESOURCE m;
    int corner = -1, middle = -1;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)r8_read, 0, D3D11_MAP_READ, 0, &m))) {
      const BYTE *b = m.pData;
      corner = b[0];
      middle = b[32 * m.RowPitch + 32];
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)r8_read, 0);
    }
    printf("d3d11test: (R8 target: corner %d, middle %d)\n", corner, middle);
    check(corner >= 127 && corner <= 128 && middle == 255, "an R8 target holds the clear's red and the draw's red, one byte a pixel");
    ID3D11Buffer_Release(vertices);
    begin(NULL);
  }
  if (view) ID3D11RenderTargetView_Release(view);
  if (r8) ID3D11Texture2D_Release(r8);
  if (r8_read) ID3D11Texture2D_Release(r8_read);

  BYTE rg[4 * 2 * 2];
  for (int i = 0; i < 8; ++i) { rg[2 * i] = (BYTE)(10 + i); rg[2 * i + 1] = (BYTE)(200 - i); }
  D3D11_TEXTURE2D_DESC rg_desc = {4, 2, 1, 1, DXGI_FORMAT_R8G8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
  D3D11_SUBRESOURCE_DATA initial = {rg, 8, 0};
  ID3D11Texture2D *rg8 = NULL;
  int same = 0;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &rg_desc, &initial, &rg8)) && rg8) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)rg8, 0, D3D11_MAP_READ, 0, &m))) {
      same = 1;
      for (int y = 0; y < 2; ++y) for (int x = 0; x < 8; ++x) same &= ((const BYTE *)m.pData)[y * m.RowPitch + x] == rg[y * 8 + x];
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)rg8, 0);
    }
    ID3D11Texture2D_Release(rg8);
  }
  check(same, "an RG8 texture gives back the two bytes a pixel it was made with");
}

/* R8 and RG8 planes sampled the way Chrome's video shaders read them: ps_tex with a white vertex colour samples (2, 2), which the clamp turns into the
 * last texel, and gives it back unchanged. Every other texel holds something else, and the widths are odd, so a row laid out wrongly (pitch, bytes a
 * pixel) shows. Each plane is filled four ways: at creation, by UpdateSubresource, through Map of a dynamic texture, and (as ANGLE uploads) through Map of
 * a staging texture copied by CopySubresourceRegion into one that is also a render target. */
static UINT32 sample_plane(ID3D11ShaderResourceView *view, ID3D11SamplerState *sampler, ID3D11Buffer *vertices) {
  begin(NULL);
  clear(0, 0, 1);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11ShaderResourceView *none = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  return read_target() ? pixel(32, 40) : 0;
}
static void test_sampled_planes(void) {
  D3D11_SAMPLER_DESC sampler_desc;
  memset(&sampler_desc, 0, sizeof sampler_desc);
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
  ID3D11SamplerState *sampler = NULL;
  ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
  if (FAILED(ID3D11Device_CreateSamplerState(g_device, &sampler_desc, &sampler)) || !vertices) { check(0, "a sampler and a triangle for the planes"); return; }
  static const struct { DXGI_FORMAT format; UINT w, h, bpp; BYTE last[2]; const char *name; } planes[2] = {
      {DXGI_FORMAT_R8_UNORM, 5, 3, 1, {100, 0}, "R8"}, {DXGI_FORMAT_R8G8_UNORM, 3, 3, 2, {50, 200}, "RG8"}};
  for (int p = 0; p < 2; ++p) {
    const UINT w = planes[p].w, h = planes[p].h, bpp = planes[p].bpp, pitch = 16;      /* (rows further apart than their bytes, as a decoder's are) */
    BYTE bytes[16 * 3];
    memset(bytes, 7, sizeof bytes);
    memcpy(bytes + (h - 1) * pitch + (w - 1) * bpp, planes[p].last, bpp);
    const int want_r = planes[p].last[0], want_g = bpp == 2 ? planes[p].last[1] : 0;
    char what[160];
    for (int way = 0; way < 4; ++way) {
      D3D11_TEXTURE2D_DESC desc = {w, h, 1, 1, planes[p].format, {1, 0}, way == 2 ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE,
                                   way == 2 ? D3D11_CPU_ACCESS_WRITE : 0, 0};
      if (way == 3) desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
      D3D11_SUBRESOURCE_DATA initial = {bytes, pitch, 0};
      ID3D11Texture2D *texture = NULL, *staging = NULL;
      ID3D11ShaderResourceView *view = NULL;
      int made = SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, way == 0 ? &initial : NULL, &texture)) &&
                 SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view));
      if (made && way == 3) {
        D3D11_TEXTURE2D_DESC staging_desc = {w, h, 1, 1, planes[p].format, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_WRITE, 0};
        D3D11_MAPPED_SUBRESOURCE m;
        made = SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &staging_desc, NULL, &staging)) &&
               SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_WRITE, 0, &m)) && m.pData && m.RowPitch >= w * bpp;
        if (made) {
          for (UINT y = 0; y < h; ++y) memcpy((BYTE *)m.pData + (size_t)y * m.RowPitch, bytes + y * pitch, w * bpp);
          ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
          const D3D11_BOX all = {0, 0, 0, w, h, 1};
          ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)texture, 0, 0, 0, 0, (ID3D11Resource *)staging, 0, &all);
        }
      }
      if (made && way == 1) ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)texture, 0, NULL, bytes, pitch, 0);
      if (made && way == 2) {
        D3D11_MAPPED_SUBRESOURCE m;
        made = SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)) && m.pData && m.RowPitch >= w * bpp;
        if (made) {
          for (UINT y = 0; y < h; ++y) memcpy((BYTE *)m.pData + (size_t)y * m.RowPitch, bytes + y * pitch, w * bpp);
          ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)texture, 0);
        }
      }
      const UINT32 got = made ? sample_plane(view, sampler, vertices) : 0;
      snprintf(what, sizeof what, "%s plane %s samples as (%d, %d, 0): got (%d, %d, %d)", planes[p].name,
               way == 0 ? "made with its data" : way == 1 ? "filled by UpdateSubresource" : way == 2 ? "filled through Map" : "copied from a staging texture", want_r, want_g, red(got), green(got), blue(got));
      check(made && red(got) == want_r && green(got) == want_g && blue(got) == 0, what);
      if (view) ID3D11ShaderResourceView_Release(view);
      if (texture) ID3D11Texture2D_Release(texture);
      if (staging) ID3D11Texture2D_Release(staging);
    }
  }
  ID3D11Buffer_Release(vertices);
  ID3D11SamplerState_Release(sampler);
  begin(NULL);
}

/* An I420 frame as Chrome draws one on the GPU: three R8 planes (also render targets, as ANGLE makes them), each filled by UpdateSubresource and each
 * sampled with its own sampler in one draw (ps_planes: Y, U and V into red, green and blue). The clamp at (2, 2) reads each plane's last texel.
 * `packed`: through vs_packed / ps_packed instead, whose plane coordinates the compiler packs two to a register as fxc does ANGLE's (Chrome's video showed
 * only its V plane on virgl while the two stages linked such a register through different varyings). */
static void test_three_planes(int packed) {
  ID3D11PixelShader *ps = NULL;
  ID3D11VertexShader *vs = NULL;
  ID3D11InputLayout *layout = NULL;
  const D3D11_INPUT_ELEMENT_DESC floats[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  if (packed ? FAILED(ID3D11Device_CreatePixelShader(g_device, dx_ps_packed_dxbc, sizeof dx_ps_packed_dxbc, NULL, &ps)) ||
                   FAILED(ID3D11Device_CreateVertexShader(g_device, dx_vs_packed_dxbc, sizeof dx_vs_packed_dxbc, NULL, &vs)) ||
                   FAILED(ID3D11Device_CreateInputLayout(g_device, floats, 2, dx_vs_packed_dxbc, sizeof dx_vs_packed_dxbc, &layout))
             : FAILED(ID3D11Device_CreatePixelShader(g_device, dx_ps_planes_dxbc, sizeof dx_ps_planes_dxbc, NULL, &ps))) {
    check(0, packed ? "the shaders with packed plane coordinates" : "the three-plane pixel shader");
    if (ps) ID3D11PixelShader_Release(ps);
    if (vs) ID3D11VertexShader_Release(vs);
    return;
  }
  static const struct { UINT w, h; BYTE last; } planes[3] = {{9, 5, 200}, {5, 3, 60}, {5, 3, 150}};
  ID3D11Texture2D *textures[3] = {0};
  ID3D11ShaderResourceView *views[3] = {0};
  ID3D11SamplerState *samplers[3] = {0};
  int made = 1;
  for (int i = 0; i < 3; ++i) {
    D3D11_TEXTURE2D_DESC desc = {planes[i].w, planes[i].h, 1, 1, DXGI_FORMAT_R8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_SAMPLER_DESC sampler_desc;
    memset(&sampler_desc, 0, sizeof sampler_desc);
    sampler_desc.Filter = i == 0 ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    made &= SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &textures[i])) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)textures[i], NULL, &views[i])) &&
            SUCCEEDED(ID3D11Device_CreateSamplerState(g_device, &sampler_desc, &samplers[i]));
  }
  UINT32 got = 0;
  ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
  if (made && vertices) {
    for (int frame = 0; frame < 2; ++frame) {      /* (the second frame writes the planes again, as each new video frame does) */
      for (int i = 0; i < 3; ++i) {
        BYTE bytes[16 * 5];
        const UINT pitch = 16;
        memset(bytes, frame ? 30 : 7, sizeof bytes);
        bytes[(planes[i].h - 1) * pitch + planes[i].w - 1] = (BYTE)(planes[i].last - frame);
        ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)textures[i], 0, NULL, bytes, pitch, 0);
      }
      begin(NULL);
      clear(0, 0, 0);
      bind_floats(vertices);
      if (packed) {
        ID3D11DeviceContext_IASetInputLayout(g_context, layout);
        ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
      }
      ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 3, views);
      ID3D11DeviceContext_PSSetSamplers(g_context, 0, 3, samplers);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ID3D11ShaderResourceView *none[3] = {0};
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 3, none);
      got = read_target() ? pixel(32, 40) : 0;
      char what[160];
      snprintf(what, sizeof what, "frame %d of three R8 planes in one draw%s reads Y, U, V = (%d, %d, %d): got (%d, %d, %d)", frame + 1,
               packed ? " (packed coordinates)" : "", planes[0].last - frame,
               planes[1].last - frame, planes[2].last - frame, red(got), green(got), blue(got));
      check(red(got) == planes[0].last - frame && green(got) == planes[1].last - frame && blue(got) == planes[2].last - frame, what);
    }
  } else check(0, "three R8 planes, their views and samplers");
  if (vertices) ID3D11Buffer_Release(vertices);
  for (int i = 0; i < 3; ++i) {
    if (samplers[i]) ID3D11SamplerState_Release(samplers[i]);
    if (views[i]) ID3D11ShaderResourceView_Release(views[i]);
    if (textures[i]) ID3D11Texture2D_Release(textures[i]);
  }
  ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (layout) ID3D11InputLayout_Release(layout);
  begin(NULL);
}

/* ---- volumes, arrays and cubes ------------------------------------------------------------------------------------------------------------------------------------------- */

static ID3D11SamplerState *point_sampler(void) {
  D3D11_SAMPLER_DESC desc;
  memset(&desc, 0, sizeof desc);
  desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  ID3D11SamplerState *sampler = NULL;
  ID3D11Device_CreateSamplerState(g_device, &desc, &sampler);
  return sampler;
}
/* Draws the middle triangle with vs_vol (the texture coordinate is the vertex colour: a direction, a layer or a depth) and `ps` sampling `view`; the pixel in the middle. */
static UINT32 draw_lookup(ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11ShaderResourceView *view, ID3D11SamplerState *sampler, float x, float y, float z) {
  ID3D11Buffer *vertices = triangle(0.5f, x, y, z);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11ShaderResourceView *none = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  const UINT32 got = read_target() ? pixel(32, 40) : 0;
  if (vertices) ID3D11Buffer_Release(vertices);
  return got;
}

static void test_texture_kinds(void) {
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps_cube = NULL, *ps_array = NULL, *ps_volume = NULL;
  ID3D11SamplerState *sampler = point_sampler();
  HRESULT hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texcube_dxbc, sizeof dx_ps_texcube_dxbc, NULL, &ps_cube);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texarray_dxbc, sizeof dx_ps_texarray_dxbc, NULL, &ps_array);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_tex3d_dxbc, sizeof dx_ps_tex3d_dxbc, NULL, &ps_volume);
  check(SUCCEEDED(hr) && sampler, "shaders that sample a cube, an array and a volume");
  if (FAILED(hr) || !sampler) goto done;

  /* A cube of 4 x 4 faces with all its levels (the program's subresources face by face, level by level), each face its own colour. */
  {
    static const UINT32 faces[6] = {0xFFFF0000u, 0xFF00FFFFu, 0xFF00FF00u, 0xFFFF00FFu, 0xFF0000FFu, 0xFFFFFF00u};      /* +X red, -X cyan, +Y green, -Y magenta, +Z blue, -Z yellow (as BGRA words) */
    static UINT32 pixels[6][3][16];
    D3D11_SUBRESOURCE_DATA initial[6 * 3];
    for (int f = 0; f < 6; ++f)
      for (int level = 0; level < 3; ++level) {
        for (int i = 0; i < 16; ++i) pixels[f][level][i] = faces[f];
        initial[f * 3 + level].pSysMem = pixels[f][level];
        initial[f * 3 + level].SysMemPitch = (4 >> level) * 4;
        initial[f * 3 + level].SysMemSlicePitch = 0;
      }
    D3D11_TEXTURE2D_DESC desc = {4, 4, 0, 6, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
    ID3D11Texture2D *cube = NULL;
    ID3D11ShaderResourceView *view = NULL;
    hr = ID3D11Device_CreateTexture2D(g_device, &desc, initial, &cube);
    D3D11_TEXTURE2D_DESC got_desc;
    memset(&got_desc, 0, sizeof got_desc);
    if (cube) ID3D11Texture2D_GetDesc(cube, &got_desc);
    check(SUCCEEDED(hr) && cube && got_desc.MipLevels == 3 && got_desc.ArraySize == 6 && (got_desc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE), "a cube texture with all its levels, and its description");
    if (cube) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)cube, NULL, &view);
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc;
    memset(&view_desc, 0, sizeof view_desc);
    if (view) ID3D11ShaderResourceView_GetDesc(view, &view_desc);
    check(view && view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE && view_desc.TextureCube.MipLevels == 3, "a view of the cube is a TEXTURECUBE view");
    if (view) {
      static const float directions[6][3] = {{1, 0.2f, 0.1f}, {-1, 0.1f, 0.2f}, {0.2f, 1, 0.1f}, {0.1f, -1, 0.2f}, {0.2f, 0.1f, 1}, {0.1f, 0.2f, -1}};
      int good = 0;
      char what[160];
      for (int f = 0; f < 6; ++f) {
        const UINT32 got = draw_lookup(vs, ps_cube, view, sampler, directions[f][0], directions[f][1], directions[f][2]);
        if ((got & 0xFFFFFFu) == (faces[f] & 0xFFFFFFu)) ++good;
        else { snprintf(what, sizeof what, "cube face %d: got %08X, wanted %08X", f, (unsigned)got, (unsigned)faces[f]); check(0, what); }
      }
      check(good == 6, "a cube sampled by direction: each of the six faces");
      /* UpdateSubresource of face -Z (subresource 5 * 3 levels + level 0) */
      UINT32 white[16];
      for (int i = 0; i < 16; ++i) white[i] = 0xFFFFFFFFu;
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)cube, (5 * 3 + 0), NULL, white, 16, 0);
      const UINT32 got = draw_lookup(vs, ps_cube, view, sampler, directions[5][0], directions[5][1], directions[5][2]);
      check((got & 0xFFFFFFu) == 0xFFFFFFu, "UpdateSubresource of a face of the cube");
      ID3D11ShaderResourceView_Release(view);
    }
    if (cube) ID3D11Texture2D_Release(cube);
    /* nothing bound to a slot the shader declares as a cube: a white cube is sampled (the draw is not left out) */
    const UINT32 blank = draw_lookup(vs, ps_cube, NULL, sampler, 1, 0, 0);
    check((blank & 0xFFFFFFu) == 0xFFFFFFu, "a cube slot with nothing bound samples white");
    desc.ArraySize = 12;
    ID3D11Texture2D *array_of_cubes = NULL;
    check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &array_of_cubes)) && array_of_cubes, "an array of cubes (two of them, all their levels; test_mip_layers samples one)");
    if (array_of_cubes) ID3D11Texture2D_Release(array_of_cubes);
  }

  /* An array of four layers of 2 x 2, sampled at layer 2; and layer 1 changed with UpdateSubresource. */
  {
    static UINT32 layers[4][4];
    static const UINT32 colours[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu};
    D3D11_SUBRESOURCE_DATA initial[4];
    for (int l = 0; l < 4; ++l) {
      for (int i = 0; i < 4; ++i) layers[l][i] = colours[l];
      initial[l].pSysMem = layers[l];
      initial[l].SysMemPitch = 8;
      initial[l].SysMemSlicePitch = 0;
    }
    D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 4, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *array = NULL;
    ID3D11ShaderResourceView *view = NULL;
    hr = ID3D11Device_CreateTexture2D(g_device, &desc, initial, &array);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, NULL, &view);
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc;
    memset(&view_desc, 0, sizeof view_desc);
    if (view) ID3D11ShaderResourceView_GetDesc(view, &view_desc);
    check(SUCCEEDED(hr) && view && view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && view_desc.Texture2DArray.ArraySize == 4, "a 2D array of four layers and its view");
    if (view) {
      const UINT32 got = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, 2.0f);
      check((got & 0xFFFFFFu) == 0x0000FFu, "an array sampled at layer 2");
      UINT32 grey[4] = {0xFF808080u, 0xFF808080u, 0xFF808080u, 0xFF808080u};
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)array, 1, NULL, grey, 8, 0);
      const UINT32 again = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, 1.0f);
      check(red(again) == 0x80 && green(again) == 0x80, "UpdateSubresource of layer 1, sampled");
      ID3D11ShaderResourceView_Release(view);
    }
    if (array) ID3D11Texture2D_Release(array);
  }

  /* A volume of 2 x 2 x 4: its slices from the initial data, then slice 2 through UpdateSubresource with a box. */
  {
    static UINT32 slices[4][4];
    static const UINT32 colours[4] = {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u};
    for (int z = 0; z < 4; ++z) for (int i = 0; i < 4; ++i) slices[z][i] = colours[z];
    D3D11_SUBRESOURCE_DATA initial = {slices, 8, 16};
    D3D11_TEXTURE3D_DESC desc = {2, 2, 4, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture3D *volume = NULL;
    ID3D11ShaderResourceView *view = NULL;
    hr = ID3D11Device_CreateTexture3D(g_device, &desc, &initial, &volume);
    D3D11_TEXTURE3D_DESC got_desc;
    D3D11_RESOURCE_DIMENSION type = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    memset(&got_desc, 0, sizeof got_desc);
    if (volume) { ID3D11Texture3D_GetDesc(volume, &got_desc); ID3D11Texture3D_GetType(volume, &type); }
    check(SUCCEEDED(hr) && volume && got_desc.Depth == 4 && got_desc.Width == 2 && type == D3D11_RESOURCE_DIMENSION_TEXTURE3D, "CreateTexture3D: a volume, its description and type");
    if (volume) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)volume, NULL, &view);
    if (view) {
      int good = 1;
      for (int z = 0; z < 4; ++z) {
        const UINT32 got = draw_lookup(vs, ps_volume, view, sampler, 0.5f, 0.5f, (z + 0.5f) / 4);
        if ((got & 0xFFFFFFu) != (colours[z] & 0xFFFFFFu)) {
          char what[120];
          snprintf(what, sizeof what, "volume slice %d: got %08X", z, (unsigned)got);
          check(0, what);
          good = 0;
        }
      }
      check(good, "a volume sampled at the middle of each of its four slices");
      UINT32 white[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
      const D3D11_BOX box = {0, 0, 2, 2, 2, 3};
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)volume, 0, &box, white, 8, 16);
      const UINT32 got = draw_lookup(vs, ps_volume, view, sampler, 0.5f, 0.5f, 2.5f / 4);
      const UINT32 other = draw_lookup(vs, ps_volume, view, sampler, 0.5f, 0.5f, 1.5f / 4);
      check((got & 0xFFFFFFu) == 0xFFFFFFu && (other & 0xFFFFFFu) == 0x00FF00u, "UpdateSubresource of one slice of the volume");
      ID3D11ShaderResourceView_Release(view);
    }
    if (volume) ID3D11Texture3D_Release(volume);
  }
  {
    /* An array of a two-channel format: its layers go to the device together, only those written since it last had them, and none when a layer is
     * written again with what it holds. */
    D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 4, DXGI_FORMAT_R8G8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *layers = NULL;
    ID3D11ShaderResourceView *view = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &layers)) && layers &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)layers, NULL, &view)) && view) {
      BYTE texels[4][8];
      for (int z = 0; z < 4; ++z) {
        for (int i = 0; i < 4; ++i) texels[z][2 * i] = (BYTE)(40 + 50 * z), texels[z][2 * i + 1] = (BYTE)(200 - 40 * z);
        ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)layers, (UINT)z, NULL, texels[z], 4, 8);
      }
      int good = 1;
      for (int z = 0; z < 4; ++z) {
        const UINT32 got = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, (float)z);
        if (abs(red(got) - (40 + 50 * z)) > 1 || abs(green(got) - (200 - 40 * z)) > 1) good = 0;
      }
      check(good, "an array of four R8G8 layers, each written and sampled");
      for (int i = 0; i < 4; ++i) texels[2][2 * i] = 255, texels[2][2 * i + 1] = 0;
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)layers, 2, NULL, texels[2], 4, 8);
      good = 1;
      for (int z = 0; z < 4; ++z) {
        const UINT32 got = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, (float)z);
        const int r = z == 2 ? 255 : 40 + 50 * z, g = z == 2 ? 0 : 200 - 40 * z;
        if (abs(red(got) - r) > 1 || abs(green(got) - g) > 1) good = 0;
      }
      check(good, "... one layer written anew: that layer changes and the others stay");
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)layers, 1, NULL, texels[1], 4, 8);      /* (what it holds) */
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)layers, 3, NULL, texels[0], 4, 8);
      const UINT32 same = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, 1.0f), moved = draw_lookup(vs, ps_array, view, sampler, 0.5f, 0.5f, 3.0f);
      check(abs(red(same) - 90) <= 1 && abs(green(same) - 160) <= 1 && abs(red(moved) - 40) <= 1 && abs(green(moved) - 200) <= 1,
            "... a layer written with what it holds stays, and one written beside it changes");
    }
    if (view) ID3D11ShaderResourceView_Release(view);
    if (layers) ID3D11Texture2D_Release(layers);
  }
done:
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (ps_cube) ID3D11PixelShader_Release(ps_cube);
  if (ps_array) ID3D11PixelShader_Release(ps_array);
  if (ps_volume) ID3D11PixelShader_Release(ps_volume);
  if (vs) ID3D11VertexShader_Release(vs);
  begin(NULL);
}

/* ---- geometry, hull and domain shaders ----------------------------------------------------------------------------------------------------------------------------------- */

static void test_shader_stages(void) {
  ID3D11GeometryShader *gs = NULL;
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  HRESULT hr = ID3D11Device_CreateGeometryShader(g_device, dx_gs_copy_dxbc, sizeof dx_gs_copy_dxbc, NULL, &gs);
  check(SUCCEEDED(hr) && gs, "CreateGeometryShader");
  if (gs) {
    /* gs_copy: the triangle as it is, and a copy half the size moved to the lower right with its colour's red and blue exchanged */
    ID3D11Buffer *vertices = triangle(0.5f, 1, 0, 0);
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_GSSetShader(g_context, gs, NULL, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11GeometryShader *bound = NULL;
    ID3D11DeviceContext_GSGetShader(g_context, &bound, NULL, NULL);
    check(bound == gs, "GSGetShader gives back what is bound");
    if (bound) ID3D11GeometryShader_Release(bound);
    ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
    read_target();
    /* (the copy: x / 2 + 0.5, y / 2 - 0.5; its middle is at about (48, 44) of 64, below the original's apex region) */
    check(red(pixel(32, 30)) == 255 && blue(pixel(32, 30)) == 0, "a geometry shader: the triangle it passes on");
    check(blue(pixel(48, 54)) == 255 && red(pixel(48, 54)) == 0, "... and the copy it adds, in the lower right with red and blue exchanged");
    if (vertices) ID3D11Buffer_Release(vertices);
    ID3D11GeometryShader_Release(gs);
  }
  /* gs_loop: the same from loops that are not unrolled - its inputs v[r0.x][register], the vertex a temporary picks */
  gs = NULL;
  hr = ID3D11Device_CreateGeometryShader(g_device, dx_gs_loop_dxbc, sizeof dx_gs_loop_dxbc, NULL, &gs);
  check(SUCCEEDED(hr) && gs, "CreateGeometryShader of a shader whose inputs a register indexes");
  if (gs) {
    ID3D11Buffer *vertices = triangle(0.5f, 1, 0, 0);
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_GSSetShader(g_context, gs, NULL, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
    read_target();
    printf("d3d11test: geometry shader of indexed inputs: %08x %08x\n", (unsigned)pixel(32, 30), (unsigned)pixel(48, 54));
    check(red(pixel(32, 30)) == 255 && blue(pixel(32, 30)) == 0 && blue(pixel(48, 54)) == 255 && red(pixel(48, 54)) == 0,
          "a geometry shader that reads its inputs through v[r0.x][register]: the triangle and its copy");
    if (vertices) ID3D11Buffer_Release(vertices);
    ID3D11GeometryShader_Release(gs);
  }

  hr = ID3D11Device_CreateHullShader(g_device, dx_hs_tri_cb_dxbc, sizeof dx_hs_tri_cb_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_shift_dxbc, sizeof dx_ds_shift_dxbc, NULL, &ds);
  check(SUCCEEDED(hr) && hs && ds, "CreateHullShader and CreateDomainShader");
  if (hs && ds) {
    /* hs_tri_cb: the factors from its constant buffer (after a matrix); ds_shift: the points moved by its own constant buffer */
    const float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 4, 4, 4, 4, 0, 0, 0, 0};
    const float domain_constants[4] = {0.5f, 0, 0, 0};
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    ID3D11Buffer *vertices = triangle(0.5f, 0, 1, 0);
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_context, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, ds, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    /* (moved right by a quarter of the target: x 0.5 in clip space; the triangle's left foot at 6 of 64 is now at about 22) */
    int lit = 0;
    for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit;
    check(green(pixel(48, 40)) == 255 && (pixel(10, 56) & 0xFFFFFF) == 0 && lit > 600, "tessellation: hull and domain shaders with constant buffers of their own (the triangle moved right)");
    ID3D11HullShader *bound_hs = NULL;
    ID3D11DomainShader *bound_ds = NULL;
    ID3D11DeviceContext_HSGetShader(g_context, &bound_hs, NULL, NULL);
    ID3D11DeviceContext_DSGetShader(g_context, &bound_ds, NULL, NULL);
    check(bound_hs == hs && bound_ds == ds, "HSGetShader and DSGetShader");
    if (bound_hs) ID3D11HullShader_Release(bound_hs);
    if (bound_ds) ID3D11DomainShader_Release(bound_ds);
    ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
    ID3D11Buffer *none = NULL;
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &none);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &none);
    if (vertices) ID3D11Buffer_Release(vertices);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* A hull shader as a displacement-mapping engine writes it (hs_cull): no control point phase - the control points pass through -, one patch-constant function
 * that reads the control points' attributes and drops a patch with factors of 0 from a return in its middle, and fractional partitioning. */
static void test_hull_pass_through(void) {
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  HRESULT hr = ID3D11Device_CreateHullShader(g_device, dx_hs_cull_dxbc, sizeof dx_hs_cull_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_shift_dxbc, sizeof dx_ds_shift_dxbc, NULL, &ds);
  check(SUCCEEDED(hr) && hs && ds, "a hull shader without a control point phase");
  if (SUCCEEDED(hr)) {
    /* (the matrix, the factors, the cut: a patch all of which is left of it is dropped) */
    float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3.5f, 2.5f, 4.5f, 3, -2, 0, 0, 0};
    const float domain_constants[4] = {0.5f, 0, 0, 0};
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    ID3D11Buffer *vertices = triangle(0.5f, 0, 1, 0), *no_buffer = NULL;
    int lit = 0;
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_context, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, ds, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit;
    printf("d3d11test: hull pass-through: %08x %08x, %d lit\n", (unsigned)pixel(48, 40), (unsigned)pixel(10, 56), lit);
    /* (as test_shader_stages' triangle: all of it, moved right by a quarter of the target by the domain shader) */
    check(green(pixel(48, 40)) == 255 && (pixel(10, 56) & 0xFFFFFF) == 0 && lit > 600, "the control points pass through, the function goes on past the return it did not take, fractional factors");
    /* the patch left of the cut: dropped by the factors of 0 the function returns early with */
    hull_constants[20] = 2;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)hull_buffer, 0, NULL, hull_constants, 0, 0);
    clear(0, 0, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    lit = 0;
    for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit;
    check(lit == 0, "a patch the function returns factors of 0 for is not drawn");
    ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    if (vertices) ID3D11Buffer_Release(vertices);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* Each stage has its own t<n> and s<n>: a domain shader that moves its points by the texture at its t0 (ds_height), under a pixel shader that reads another
 * texture at its own t0 - and under one that reads none. */
static ID3D11ShaderResourceView *one_texel_view(UINT32 texel) {
  const UINT32 texels[4] = {texel, texel, texel, texel};
  D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA initial = {texels, 8, 0};
  ID3D11Texture2D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &texture))) {
    ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
    ID3D11Texture2D_Release(texture);
  }
  return view;
}
static void test_stage_textures(void) {
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  ID3D11SamplerState *sampler = NULL;
  D3D11_SAMPLER_DESC sampler_desc;
  memset(&sampler_desc, 0, sizeof sampler_desc);
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
  HRESULT hr = ID3D11Device_CreateHullShader(g_device, dx_hs_cull_dxbc, sizeof dx_hs_cull_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_height_dxbc, sizeof dx_ds_height_dxbc, NULL, &ds);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(g_device, &sampler_desc, &sampler);
  ID3D11ShaderResourceView *white = one_texel_view(0xFFFFFFFFu), *black = one_texel_view(0xFF000000u), *blue_only = one_texel_view(0xFFFF0000u), *none = NULL;
  check(SUCCEEDED(hr) && hs && ds && sampler && white && black && blue_only, "a domain shader that samples a texture");
  if (SUCCEEDED(hr) && white && black && blue_only) {
    const float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 3, 3, -2, 0, 0, 0};
    const float domain_constants[4] = {0.5f, 0, 0, 0};
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    ID3D11Buffer *green_vertices = triangle(0.5f, 0, 1, 0), *lookup_vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f), *no_buffer = NULL;
    ID3D11SamplerState *no_sampler = NULL;
    int lit = 0;
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(green_vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_context, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, ds, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
    ID3D11DeviceContext_DSSetSamplers(g_context, 0, 1, &sampler);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
    /* under a pixel shader that reads no texture: the height white, every point moved right by a quarter of the target (as test_shader_stages' triangle) */
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit;
    printf("d3d11test: a domain shader's texture: %08x %08x, %d lit\n", (unsigned)pixel(48, 40), (unsigned)pixel(10, 56), lit);
    check(green(pixel(48, 40)) == 255 && (pixel(10, 56) & 0xFFFFFF) == 0 && lit > 600, "the points moved by the texture at the domain stage's t0");
    /* the height black: not moved */
    clear(0, 0, 0);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &black);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(green(pixel(10, 56)) == 255 && green(pixel(32, 40)) == 255, "... and left where they are by a texture of zeros");
    /* The pixel shader samples its own t0 (ps_tex: the texel times the vertex colour, whose blue is 1): blue where the domain shader's white height moved
     * the triangle to - the domain shader does not read the pixel shader's texture, whose red is 0 and would move nothing. */
    clear(0, 0, 0);
    bind_floats(lookup_vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &blue_only);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    printf("d3d11test: two stages' t0: %08x %08x\n", (unsigned)pixel(48, 40), (unsigned)pixel(10, 56));
    check(blue(pixel(48, 40)) == 255 && (pixel(10, 56) & 0xFFFFFF) == 0, "t0 of the domain stage and t0 of the pixel stage are two textures: moved by the one, coloured by the other");
    /* ... and the other way round: the domain shader's height has no red (not moved), the pixel shader's texture is white */
    clear(0, 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &blue_only);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(blue(pixel(10, 56)) == 255 && blue(pixel(32, 40)) == 255, "... exchanged: not moved, and white times the vertex colour");
    /* the domain stage's s0 is its own too: with none bound to the pixel stage, the pixel shader's lookup takes the default sampler and the domain shader's its own */
    clear(0, 0, 0);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &no_sampler);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &blue_only);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    check(blue(pixel(48, 40)) == 255 && (pixel(10, 56) & 0xFFFFFF) == 0, "... and with a sampler bound to the domain stage alone");
    ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &none);
    ID3D11DeviceContext_DSSetSamplers(g_context, 0, 1, &no_sampler);
    if (green_vertices) ID3D11Buffer_Release(green_vertices);
    if (lookup_vertices) ID3D11Buffer_Release(lookup_vertices);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (white) ID3D11ShaderResourceView_Release(white);
  if (black) ID3D11ShaderResourceView_Release(black);
  if (blue_only) ID3D11ShaderResourceView_Release(blue_only);
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* A block-compressed texture with all of its levels, square and not: the levels narrower or lower than a block (4 x 2, 2 x 1, 1 x 1) are blocks all the same.
 * A height map is one - BC4, sampled by a domain shader at the level its distance picks. Each level holds its own value, shown through a view of that level. */
static void test_block_levels(void) {
  static const struct { UINT w, h; } sizes[3] = {{16, 16}, {32, 8}, {8, 32}};
  ID3D11SamplerState *sampler = point_sampler();
  for (int n = 0; n < 3; ++n) {
    UINT levels = 0;
    for (UINT m = sizes[n].w > sizes[n].h ? sizes[n].w : sizes[n].h; m; m >>= 1) ++levels;
    BYTE blocks[8][8 * 8 * 8];
    D3D11_SUBRESOURCE_DATA initial[8];
    memset(blocks, 0, sizeof blocks);
    for (UINT l = 0; l < levels && l < 8; ++l) {
      const UINT w = sizes[n].w >> l ? sizes[n].w >> l : 1, h = sizes[n].h >> l ? sizes[n].h >> l : 1;
      const UINT across = (w + 3) / 4, down = (h + 3) / 4;
      for (UINT b = 0; b < across * down; ++b) blocks[l][b * 8] = blocks[l][b * 8 + 1] = (BYTE)(30 + 30 * l);      /* (BC4: the two end values, then indices of 0 - the first) */
      initial[l].pSysMem = blocks[l];
      initial[l].SysMemPitch = across * 8;
      initial[l].SysMemSlicePitch = 0;
    }
    D3D11_TEXTURE2D_DESC desc = {sizes[n].w, sizes[n].h, levels, 1, DXGI_FORMAT_BC4_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *texture = NULL;
    const HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, initial, &texture);
    char what[160];
    snprintf(what, sizeof what, "a BC4 texture of %u x %u with its %u levels", (unsigned)sizes[n].w, (unsigned)sizes[n].h, (unsigned)levels);
    check(SUCCEEDED(hr) && texture, what);
    if (!texture) continue;
    int right = 0;
    char got_text[96] = "";
    int at = 0;
    for (UINT l = 0; l < levels; ++l) {
      D3D11_SHADER_RESOURCE_VIEW_DESC vd;
      memset(&vd, 0, sizeof vd);
      vd.Format = DXGI_FORMAT_BC4_UNORM;
      vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      vd.Texture2D.MostDetailedMip = l;
      vd.Texture2D.MipLevels = 1;
      ID3D11ShaderResourceView *view = NULL;
      if (FAILED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, &vd, &view)) || !view) continue;
      /* (ps_tex: the texel times the vertex colour, whose red is 1) */
      ID3D11Buffer *vertices = triangle(0.5f, 1.0f, 0.1f, 0.0f);
      begin(NULL);
      clear(0, 0, 0);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
      ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      const int got = read_target() ? red(pixel(32, 40)) : -1;
      if (got >= (int)(30 + 30 * l) - 2 && got <= (int)(30 + 30 * l) + 2) ++right;
      if (at < 80) at += snprintf(got_text + at, sizeof got_text - (size_t)at, " %d", got);
      ID3D11ShaderResourceView *none = NULL;
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      if (vertices) ID3D11Buffer_Release(vertices);
      ID3D11ShaderResourceView_Release(view);
    }
    snprintf(what, sizeof what, "... each level sampled holds its own value (30, 60, ...; got%s)", got_text);
    check(right == (int)levels, what);
    ID3D11Texture2D_Release(texture);
  }
  if (sampler) ID3D11SamplerState_Release(sampler);
}

/* A domain shader's lookup as a displacement-mapping engine compiles it (ds_height_lod): the texture coordinate, the level and the height it reads share one
 * register (sample_l r1.y, r1.zwzz, t0, s0, r1.y), and the coordinate is passed on to the pixel shader after the lookup. The pixel shader shows it. */
static void test_displacement_lookup(void) {
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  ID3D11PixelShader *show = NULL;
  ID3D11SamplerState *sampler = point_sampler();
  HRESULT hr = ID3D11Device_CreateHullShader(g_device, dx_hs_cull_dxbc, sizeof dx_hs_cull_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_height_lod_dxbc, sizeof dx_ds_height_lod_dxbc, NULL, &ds);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texcoord0_dxbc, sizeof dx_ps_texcoord0_dxbc, NULL, &show);
  ID3D11ShaderResourceView *white = one_texel_view(0xFFFFFFFFu), *none = NULL;
  check(SUCCEEDED(hr) && hs && ds && show && sampler && white, "a domain shader whose lookup's coordinate, level and result share a register");
  if (SUCCEEDED(hr) && white) {
    const float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 3, 3, -2, 0, 0, 0};
    /* (shift x, y; the fade's power; what the distance is multiplied by for the fade and the level - then the eye and where the fade starts) */
    float domain_constants[8] = {0.5f, 0, 1, 0, 0, 0, 0, 0};
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.2f, 0.0f), *no_buffer = NULL;      /* (vs: the texture coordinate is twice the colour's red and green) */
    ID3D11SamplerState *no_sampler = NULL;
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, show, NULL, 0);
    ID3D11DeviceContext_HSSetShader(g_context, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, ds, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
    ID3D11DeviceContext_DSSetSamplers(g_context, 0, 1, &sampler);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
    /* near (the distance counts for nothing): the whole height, the triangle moved right by a quarter of the target; its colour is the coordinate (0.2, 0.4) */
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    printf("d3d11test: displacement lookup, near: %08x %08x\n", (unsigned)pixel(48, 40), (unsigned)pixel(10, 56));
    check((pixel(10, 56) & 0xFFFFFF) == 0 && red(pixel(48, 40)) >= 49 && red(pixel(48, 40)) <= 53 && green(pixel(48, 40)) >= 100 && green(pixel(48, 40)) <= 104,
          "the height moves the points, and the coordinate reaches the pixel shader as it was before the lookup");
    /* far (the distance times 10 is past 1): the fade is 0 - a power of 0, the logarithm of which is minus infinity - and the level past the texture's last */
    domain_constants[3] = 10;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)domain_buffer, 0, NULL, domain_constants, 0, 0);
    clear(0, 0, 0);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    printf("d3d11test: displacement lookup, far: %08x %08x\n", (unsigned)pixel(32, 40), (unsigned)pixel(10, 56));
    check(red(pixel(10, 56)) >= 49 && red(pixel(10, 56)) <= 53 && green(pixel(32, 40)) >= 100 && green(pixel(32, 40)) <= 104, "... faded to nothing far away: not moved, the coordinate the same");
    ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_DSSetShaderResources(g_context, 0, 1, &none);
    ID3D11DeviceContext_DSSetSamplers(g_context, 0, 1, &no_sampler);
    if (vertices) ID3D11Buffer_Release(vertices);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (white) ID3D11ShaderResourceView_Release(white);
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (show) ID3D11PixelShader_Release(show);
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* Which way a tessellated patch faces: a hull shader that puts out clockwise triangles (hs_cull: triangle_cw) leaves a patch facing the way its three control
 * points do, so with every culling state the patch is drawn exactly when the same three vertices are as a plain triangle. An engine relies on it: it draws a
 * mesh with FrontCounterClockwise set and the back faces culled, tessellated when near and plain when far. */
static void test_patch_winding(void) {
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  HRESULT hr = ID3D11Device_CreateHullShader(g_device, dx_hs_cull_dxbc, sizeof dx_hs_cull_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_shift_dxbc, sizeof dx_ds_shift_dxbc, NULL, &ds);
  check(SUCCEEDED(hr) && hs && ds, "a hull and a domain shader for the facing of patches");
  if (SUCCEEDED(hr)) {
    const float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3.5f, 2.5f, 4.5f, 3, -2, 0, 0, 0};
    const float domain_constants[4] = {0, 0, 0, 0};
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    /* (the triangle both ways round) */
    const VertexF turned[3] = {{-0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 1, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}};
    ID3D11Buffer *orders[2] = {triangle(0.5f, 0, 1, 0), make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, turned, sizeof turned)}, *no_buffer = NULL;
    int same = 1, drawn = 0, dropped = 0;
    for (int state = 0; state < 4; ++state) {
      D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, state & 1 ? D3D11_CULL_FRONT : D3D11_CULL_BACK, state & 2 ? TRUE : FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
      ID3D11RasterizerState *raster = NULL;
      if (FAILED(ID3D11Device_CreateRasterizerState(g_device, &rd, &raster)) || !raster) { same = 0; break; }
      for (int order = 0; order < 2; ++order) {
        int lit[2] = {0, 0};
        for (int tessellated = 0; tessellated < 2; ++tessellated) {
          begin(NULL);
          clear(0, 0, 0);
          ID3D11DeviceContext_RSSetState(g_context, raster);
          bind_floats(orders[order]);
          ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
          ID3D11DeviceContext_HSSetShader(g_context, tessellated ? hs : NULL, NULL, 0);
          ID3D11DeviceContext_DSSetShader(g_context, tessellated ? ds : NULL, NULL, 0);
          ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
          ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
          ID3D11DeviceContext_IASetPrimitiveTopology(g_context, tessellated ? D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
          ID3D11DeviceContext_Draw(g_context, 3, 0);
          read_target();
          for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit[tessellated];
        }
        printf("d3d11test: patch winding: cull %s, front %s, order %d: plain %d, tessellated %d\n", state & 1 ? "front" : "back", state & 2 ? "ccw" : "cw", order, lit[0],
               lit[1]);
        if ((lit[0] > 600) != (lit[1] > 600) || (lit[0] == 0) != (lit[1] == 0)) same = 0;
        if (lit[0] > 600) ++drawn; else if (lit[0] == 0) ++dropped;
      }
      ID3D11RasterizerState_Release(raster);
    }
    check(drawn == 4 && dropped == 4, "a triangle is drawn or culled by the way it faces and what FrontCounterClockwise and CullMode say");
    check(same, "... and a patch of clockwise triangles exactly when the triangle of its control points is");
    ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
    for (int i = 0; i < 2; ++i) if (orders[i]) ID3D11Buffer_Release(orders[i]);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* Patches drawn as an engine draws a mesh several times: indexed, with a base vertex, two instances that the vertex shader places by SV_InstanceID
 * (vs_instance). The same draw without tessellation says what it should look like. */
static void test_instanced_patches(void) {
  ID3D11VertexShader *vs = NULL;
  ID3D11InputLayout *layout = NULL;
  ID3D11HullShader *hs = NULL;
  ID3D11DomainShader *ds = NULL;
  const D3D11_INPUT_ELEMENT_DESC floats[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  HRESULT hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_instance_dxbc, sizeof dx_vs_instance_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g_device, floats, 2, dx_vs_instance_dxbc, sizeof dx_vs_instance_dxbc, &layout);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateHullShader(g_device, dx_hs_cull_dxbc, sizeof dx_hs_cull_dxbc, NULL, &hs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDomainShader(g_device, dx_ds_shift_dxbc, sizeof dx_ds_shift_dxbc, NULL, &ds);
  check(SUCCEEDED(hr) && vs && layout && hs && ds, "a vertex shader that reads SV_InstanceID, its input layout, a hull and a domain shader");
  if (SUCCEEDED(hr)) {
    /* (the matrix: 0.4 the size, moved left by half the target; then where each instance goes: the first there, the second right by a whole clip unit) */
    const float vertex_constants[32] = {0.4f, 0, 0, -0.5f, 0, 0.4f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};      /* (kept column by column: set_matrix) */
    const float hull_constants[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 3, 3, -4, 0, 0, 0};
    const float domain_constants[4] = {0, 0, 0, 0};
    /* (three vertices nothing draws - far to the side - before the triangle's: the indices 0, 1, 2 with a base vertex of 3) */
    const VertexF v[6] = {{9, 9, 0.5f, 1, 0, 0, 1}, {9, 9, 0.5f, 1, 0, 0, 1}, {9, 9, 0.5f, 1, 0, 0, 1},
                          {-0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 1, 0, 1}};
    const WORD indices[3] = {0, 1, 2};
    ID3D11Buffer *vertex_buffer = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
    ID3D11Buffer *index_buffer = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, indices, sizeof indices);
    ID3D11Buffer *vs_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, vertex_constants, sizeof vertex_constants);
    ID3D11Buffer *hull_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, hull_constants, sizeof hull_constants);
    ID3D11Buffer *domain_buffer = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, domain_constants, sizeof domain_constants);
    ID3D11Buffer *no_buffer = NULL;
    const UINT stride = sizeof(VertexF), offset = 0;
    for (int tessellated = 0; tessellated < 2; ++tessellated) {
      begin(NULL);
      clear(0, 0, 0);
      ID3D11DeviceContext_IASetInputLayout(g_context, layout);
      ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &vertex_buffer, &stride, &offset);
      ID3D11DeviceContext_IASetIndexBuffer(g_context, index_buffer, DXGI_FORMAT_R16_UINT, 0);
      ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
      ID3D11DeviceContext_VSSetConstantBuffers(g_context, 0, 1, &vs_buffer);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      if (tessellated) {
        ID3D11DeviceContext_HSSetShader(g_context, hs, NULL, 0);
        ID3D11DeviceContext_DSSetShader(g_context, ds, NULL, 0);
        ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &hull_buffer);
        ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &domain_buffer);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
      }
      ID3D11DeviceContext_DrawIndexedInstanced(g_context, 3, 2, 0, 3, 0);
      read_target();
      int lit = 0;
      for (int i = 0; i < SIZE * SIZE; ++i) if (g_pixels[i] & 0xFFFFFF) ++lit;
      int x0 = SIZE, x1 = -1, y0 = SIZE, y1 = -1, left = 0;
      for (int y = 0; y < SIZE; ++y) for (int x = 0; x < SIZE; ++x) if (g_pixels[y * SIZE + x] & 0xFFFFFF) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; if (x < SIZE / 2) ++left; }
      printf("d3d11test: instanced %s: %08x %08x, %d lit (%d left), x %d..%d y %d..%d\n", tessellated ? "patches" : "triangles", (unsigned)pixel(16, 36), (unsigned)pixel(48, 36), lit, left, x0, x1, y0, y1);
      check(green(pixel(16, 36)) == 255 && green(pixel(48, 36)) == 255 && (pixel(32, 60) & 0xFFFFFF) == 0 && lit > 150 && lit < 500,
            tessellated ? "... and the same as patches: both instances tessellated, each in its place" : "two instances of an indexed triangle with a base vertex, placed by SV_InstanceID");
      ID3D11DeviceContext_HSSetShader(g_context, NULL, NULL, 0);
      ID3D11DeviceContext_DSSetShader(g_context, NULL, NULL, 0);
      ID3D11DeviceContext_HSSetConstantBuffers(g_context, 0, 1, &no_buffer);
      ID3D11DeviceContext_DSSetConstantBuffers(g_context, 0, 1, &no_buffer);
    }
    ID3D11DeviceContext_IASetIndexBuffer(g_context, NULL, DXGI_FORMAT_R16_UINT, 0);
    if (vertex_buffer) ID3D11Buffer_Release(vertex_buffer);
    if (index_buffer) ID3D11Buffer_Release(index_buffer);
    if (vs_buffer) ID3D11Buffer_Release(vs_buffer);
    if (hull_buffer) ID3D11Buffer_Release(hull_buffer);
    if (domain_buffer) ID3D11Buffer_Release(domain_buffer);
  }
  if (layout) ID3D11InputLayout_Release(layout);
  if (vs) ID3D11VertexShader_Release(vs);
  if (hs) ID3D11HullShader_Release(hs);
  if (ds) ID3D11DomainShader_Release(ds);
  begin(NULL);
}

/* ---- block-compressed textures ----------------------------------------------------------------------------------------------------------------------------------------- */

static void test_compressed(void) {
  /* An 8 x 8 texture of four blocks, BC1 (DXT1) and BC3 (DXT5): blue, blue / blue, white. */
  const DXGI_FORMAT formats[2] = {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM};
  ID3D11SamplerState *sampler = point_sampler();
  for (int i = 0; i < 2; ++i) {
    const UINT size = i == 0 ? 8 : 16;
    BYTE blocks[4 * 16];
    memset(blocks, 0, sizeof blocks);
    static const WORD colours[4] = {0x001F, 0x001F, 0x001F, 0xFFFF};
    for (int b = 0; b < 4; ++b) {
      BYTE *block = blocks + b * size;
      if (i == 1) { block[0] = 255; block[1] = 255; }
      BYTE *colour = block + size - 8;
      colour[0] = (BYTE)colours[b]; colour[1] = (BYTE)(colours[b] >> 8); colour[2] = (BYTE)colours[b]; colour[3] = (BYTE)(colours[b] >> 8);
    }
    D3D11_TEXTURE2D_DESC desc = {8, 8, 1, 1, formats[i], {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA initial = {blocks, 2 * size, 0};
    ID3D11Texture2D *texture = NULL;
    ID3D11ShaderResourceView *view = NULL;
    UINT support = 0;
    ID3D11Device_CheckFormatSupport(g_device, formats[i], &support);
    HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &texture);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
    char what[160];
    snprintf(what, sizeof what, "a %s texture of 8 x 8 with its blocks, and a view of it", i == 0 ? "BC1" : "BC3");
    check(SUCCEEDED(hr) && view && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D), what);
    if (view) {
      /* ps_tex samples at twice the colour's red and green: (0.1, 0.1) -> texel (1, 1) of block (0, 0), blue; (0.4, 0.4) -> texel (6, 6), white */
      UINT32 got = 0, white = 0;
      ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f);
      begin(NULL);
      clear(0, 0, 0);
      bind_floats(vertices);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
      ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      if (read_target()) got = pixel(32, 40);
      if (vertices) ID3D11Buffer_Release(vertices);
      vertices = triangle(0.5f, 0.4f, 0.4f, 1.0f);
      bind_floats(vertices);
      clear(0, 0, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      if (read_target()) white = pixel(32, 40);
      if (vertices) ID3D11Buffer_Release(vertices);
      snprintf(what, sizeof what, "the %s texture sampled: a blue block and the white one (got %08X and %08X)", i == 0 ? "BC1" : "BC3", (unsigned)got, (unsigned)white);
      check(blue(got) == 255 && red(got) == 0 && green(got) == 0 && blue(white) == 255 && red(white) > 90 && red(white) < 112, what);
      /* UpdateSubresource of the last block: green now */
      BYTE green_block[16];
      memset(green_block, 0, sizeof green_block);
      if (i == 1) { green_block[0] = 255; green_block[1] = 255; }
      green_block[size - 8] = 0xE0; green_block[size - 7] = 0x07; green_block[size - 6] = 0xE0; green_block[size - 5] = 0x07;
      const D3D11_BOX box = {4, 4, 0, 8, 8, 1};
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)texture, 0, &box, green_block, size, 0);
      clear(0, 0, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      const UINT32 updated = read_target() ? pixel(32, 40) : 0;
      check(green(updated) > 90 && red(updated) == 0 && blue(updated) == 0, "UpdateSubresource of one block of it");
      ID3D11ShaderResourceView *none = NULL;
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      ID3D11ShaderResourceView_Release(view);
    }
    if (texture) ID3D11Texture2D_Release(texture);
  }
  D3D11_TEXTURE2D_DESC target_desc = {8, 8, 1, 1, DXGI_FORMAT_BC1_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
  ID3D11Texture2D *target = NULL;
  check(FAILED(ID3D11Device_CreateTexture2D(g_device, &target_desc, NULL, &target)) && !target, "a BC1 render target is refused");
  if (sampler) ID3D11SamplerState_Release(sampler);
  begin(NULL);
}

/* ---- compute shaders, buffer views and unordered access ------------------------------------------------------------------------------------------------- */

/* A buffer's bytes, by way of a staging buffer. */
static int read_buffer(ID3D11Buffer *buffer, void *out, UINT bytes) {
  ID3D11Buffer *staging = make_buffer(0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, NULL, bytes);
  D3D11_MAPPED_SUBRESOURCE mapped;
  int ok = 0;
  if (!staging) return 0;
  D3D11_BOX box = {0, 0, 0, bytes, 1, 1};
  ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)staging, 0, 0, 0, 0, (ID3D11Resource *)buffer, 0, &box);
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
    memcpy(out, mapped.pData, bytes);
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
    ok = 1;
  }
  ID3D11Buffer_Release(staging);
  return ok;
}
static ID3D11Buffer *structured(UINT bind, UINT stride, UINT count, const void *data, UINT misc) {
  D3D11_BUFFER_DESC desc = {stride * count, D3D11_USAGE_DEFAULT, bind, 0, misc | D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride};
  D3D11_SUBRESOURCE_DATA initial = {data, 0, 0};
  ID3D11Buffer *buffer = NULL;
  ID3D11Device_CreateBuffer(g_device, &desc, data ? &initial : NULL, &buffer);
  return buffer;
}
static UINT64 query_result(ID3D11Query *query) {
  UINT64 value = 0;
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)query, &value, sizeof value, 0) == S_FALSE) {}
  return value;
}

static void test_compute(void) {
  UINT source[32], result[32], sum[4];
  for (UINT i = 0; i < 32; ++i) source[i] = i + 1;
  ID3D11Buffer *src = structured(D3D11_BIND_SHADER_RESOURCE, 4, 32, source, 0);
  ID3D11Buffer *dst = structured(D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 4, 32, NULL, 0);
  ID3D11Buffer *total = structured(D3D11_BIND_UNORDERED_ACCESS, 4, 4, NULL, 0);
  const UINT k[4] = {3, 5, 0, 0};
  ID3D11Buffer *constants = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, k, sizeof k);
  ID3D11ComputeShader *cs = NULL;
  ID3D11ShaderResourceView *src_view = NULL, *dst_view = NULL;
  ID3D11UnorderedAccessView *uavs[2] = {NULL, NULL};
  HRESULT hr = ID3D11Device_CreateComputeShader(g_device, dx_cs_d3d11_dxbc, sizeof dx_cs_d3d11_dxbc, NULL, &cs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)src, NULL, &src_view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)dst, NULL, &dst_view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)dst, NULL, &uavs[0]);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)total, NULL, &uavs[1]);
  check(SUCCEEDED(hr) && src && dst && total && constants && cs && src_view && uavs[0] && uavs[1],
        "CreateComputeShader, structured buffers, their shader resource and unordered access views");
  if (FAILED(hr)) return;
  D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc;
  ID3D11UnorderedAccessView_GetDesc(uavs[0], &uav_desc);
  check(uav_desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER && uav_desc.Format == DXGI_FORMAT_UNKNOWN && uav_desc.Buffer.NumElements == 32, "the view's description");
  ID3D11ShaderResourceView *refused = NULL;
  ID3D11Buffer *plain = make_buffer(D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, NULL, 64);
  check(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)plain, NULL, &refused) == E_INVALIDARG && !refused,
        "a view of a buffer that is not structured needs a description");
  if (plain) ID3D11Buffer_Release(plain);

  const UINT zero[4] = {0, 0, 0, 0};
  ID3D11DeviceContext_CSSetShader(g_context, cs, NULL, 0);
  ID3D11DeviceContext_CSSetConstantBuffers(g_context, 0, 1, &constants);
  ID3D11DeviceContext_CSSetShaderResources(g_context, 0, 1, &src_view);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 2, uavs, NULL);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, uavs[1], zero);
  ID3D11Query *stats = NULL;
  const D3D11_QUERY_DESC stats_desc = {D3D11_QUERY_PIPELINE_STATISTICS, 0};
  ID3D11Device_CreateQuery(g_device, &stats_desc, &stats);
  if (stats) ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)stats);
  ID3D11DeviceContext_Dispatch(g_context, 2, 1, 1);
  if (stats) ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)stats);
  int good = read_buffer(dst, result, sizeof result);
  for (UINT i = 0; good && i < 32; ++i) good = result[i] == source[i] * 3 + 5;
  if (!good) printf("d3d11test: (dispatched: %u %u %u ... %u)\n", result[0], result[1], result[2], result[31]);
  check(good, "Dispatch: a compute shader reads a structured buffer and its constants, and writes another");
  check(read_buffer(total, sum, sizeof sum) && sum[0] == 528, "... and adds with atomics into a buffer cleared with ClearUnorderedAccessViewUint");
  D3D11_QUERY_DATA_PIPELINE_STATISTICS counted;
  memset(&counted, 0xFF, sizeof counted);
  HRESULT asked = S_FALSE;      /* (S_FALSE until the device has counted, as on Windows) */
  while (stats && (asked = ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)stats, &counted, sizeof counted, 0)) == S_FALSE) {}
  check(stats && asked == S_OK && counted.CSInvocations == 32 && counted.IAVertices == 0,
        "a pipeline statistics query counts the compute shader's invocations");

  ID3D11ComputeShader *bound = NULL;
  ID3D11UnorderedAccessView *bound_uav = NULL;
  ID3D11DeviceContext_CSGetShader(g_context, &bound, NULL, NULL);
  ID3D11DeviceContext_CSGetUnorderedAccessViews(g_context, 1, 1, &bound_uav);
  check(bound == cs && bound_uav == uavs[1], "CSGetShader and CSGetUnorderedAccessViews give back what is bound");
  if (bound) ID3D11ComputeShader_Release(bound);
  if (bound_uav) ID3D11UnorderedAccessView_Release(bound_uav);
  ID3D11ShaderResourceView *read_back = (ID3D11ShaderResourceView *)1;
  ID3D11DeviceContext_CSSetShaderResources(g_context, 1, 1, &dst_view);
  ID3D11DeviceContext_CSGetShaderResources(g_context, 1, 1, &read_back);
  check(read_back == NULL, "a buffer bound for unordered access is not bound as a shader resource too");

  /* a clear with a value, and a dispatch whose group count is in a buffer */
  const UINT sevens[4] = {7, 0, 0, 0};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, uavs[0], sevens);
  good = read_buffer(dst, result, sizeof result);
  for (UINT i = 0; good && i < 32; ++i) good = result[i] == 7;
  check(good, "ClearUnorderedAccessViewUint fills a structured buffer with the first value");
  const UINT groups[3] = {1, 1, 1};
  D3D11_BUFFER_DESC args_desc = {12, D3D11_USAGE_DEFAULT, 0, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0};
  D3D11_SUBRESOURCE_DATA args_data = {groups, 0, 0};
  ID3D11Buffer *args = NULL;
  ID3D11Device_CreateBuffer(g_device, &args_desc, &args_data, &args);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, uavs[1], zero);
  if (args) ID3D11DeviceContext_DispatchIndirect(g_context, args, 0);
  good = read_buffer(dst, result, sizeof result);
  for (UINT i = 0; good && i < 32; ++i) good = result[i] == (i < 16 ? source[i] * 3 + 5 : 7);
  check(args && good && read_buffer(total, sum, sizeof sum) && sum[0] == 136, "DispatchIndirect: one group, from the arguments in a buffer");
  if (args) ID3D11Buffer_Release(args);

  /* the hidden count of an append view: set when it is bound, copied out with CopyStructureCount */
  ID3D11Buffer *appended = structured(D3D11_BIND_UNORDERED_ACCESS, 8, 16, NULL, 0);
  ID3D11Buffer *count = make_buffer(D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, NULL, 16);
  ID3D11UnorderedAccessView *append_view = NULL;
  D3D11_UNORDERED_ACCESS_VIEW_DESC append_desc;
  memset(&append_desc, 0, sizeof append_desc);
  append_desc.Format = DXGI_FORMAT_UNKNOWN;
  append_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  append_desc.Buffer.NumElements = 16;
  append_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
  if (appended) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)appended, &append_desc, &append_view);
  const UINT initial_count = 7;
  UINT counted_words[4] = {0, 0, 0, 0};
  if (append_view && count) {
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 2, 1, &append_view, &initial_count);
    ID3D11DeviceContext_CopyStructureCount(g_context, count, 4, append_view);
  }
  check(append_view && count && read_buffer(count, counted_words, sizeof counted_words) && counted_words[1] == 7 && counted_words[0] == 0,
        "an append view's count, set by CSSetUnorderedAccessViews, copied with CopyStructureCount");
  if (append_view) ID3D11UnorderedAccessView_Release(append_view);
  if (appended) ID3D11Buffer_Release(appended);
  if (count) ID3D11Buffer_Release(count);

  ID3D11DeviceContext_CSSetShader(g_context, NULL, NULL, 0);
  ID3D11UnorderedAccessView *none[2] = {NULL, NULL};
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 2, none, NULL);
  if (stats) ID3D11Query_Release(stats);
  ID3D11ComputeShader_Release(cs);
  ID3D11ShaderResourceView_Release(src_view);
  if (dst_view) ID3D11ShaderResourceView_Release(dst_view);
  ID3D11UnorderedAccessView_Release(uavs[0]);
  ID3D11UnorderedAccessView_Release(uavs[1]);
  ID3D11Buffer_Release(src);
  ID3D11Buffer_Release(dst);
  ID3D11Buffer_Release(total);
  ID3D11Buffer_Release(constants);
}

/* ---- typed views of buffers, append and consume views, a view above t7, draws with no target ----------------------------------------------------------------------------- */

static UINT16 half_bits(float f) {
  UINT32 b;
  memcpy(&b, &f, 4);
  const UINT32 sign = (b >> 16) & 0x8000u;
  const INT32 exponent = (INT32)((b >> 23) & 0xFF) - 127 + 15;
  if (exponent <= 0) return (UINT16)sign;
  UINT32 h = sign | ((UINT32)exponent << 10) | ((b >> 13) & 0x3FF);
  const UINT32 rest = b & 0x1FFF;
  if (rest > 0x1000 || (rest == 0x1000 && (h & 1))) ++h;
  return (UINT16)h;
}
static float half_value(UINT16 h) {
  const UINT32 exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
  const float v = exponent == 0 ? (float)mantissa / 1024.0f / 16384.0f : (1.0f + (float)mantissa / 1024.0f) * (float)(1u << exponent) / 32768.0f;
  return (h & 0x8000) ? -v : v;
}
static ID3D11ShaderResourceView *typed_srv(ID3D11Buffer *b, DXGI_FORMAT format, UINT first, UINT count) {
  D3D11_SHADER_RESOURCE_VIEW_DESC d;
  memset(&d, 0, sizeof d);
  d.Format = format;
  d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
  d.Buffer.FirstElement = first;
  d.Buffer.NumElements = count;
  ID3D11ShaderResourceView *v = NULL;
  if (b) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)b, &d, &v);
  return v;
}
static ID3D11UnorderedAccessView *buffer_uav(ID3D11Buffer *b, DXGI_FORMAT format, UINT first, UINT count, UINT flags) {
  D3D11_UNORDERED_ACCESS_VIEW_DESC d;
  memset(&d, 0, sizeof d);
  d.Format = format;
  d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  d.Buffer.FirstElement = first;
  d.Buffer.NumElements = count;
  d.Buffer.Flags = flags;
  ID3D11UnorderedAccessView *v = NULL;
  if (b) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)b, &d, &v);
  return v;
}

/* Typed views (Buffer<> of R8G8B8A8_UNORM at t2 and of R16G16_FLOAT at t9 - above t7 -, RWBuffer<> of R16G16B16A16_FLOAT at u5 stored and loaded and of R32_UINT at u1 with atomics), what
 * typed views are refused, and a typed view cleared with ClearUnorderedAccessViewFloat. */
static void test_typed_buffers(void) {
  BYTE colour_bytes[16];
  UINT16 half_words[10] = {0};
  for (UINT i = 0; i < 4; ++i) {
    colour_bytes[i * 4] = (BYTE)(i * 40), colour_bytes[i * 4 + 1] = 100, colour_bytes[i * 4 + 2] = 0, colour_bytes[i * 4 + 3] = 255;
    half_words[2 + i * 2] = half_bits(0.5f * (float)i), half_words[3 + i * 2] = half_bits(2.0f + (float)i);
  }
  ID3D11Buffer *colours = make_buffer(D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, colour_bytes, 16);
  ID3D11Buffer *halves = make_buffer(D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, half_words, 20);
  ID3D11Buffer *counts = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 32);
  ID3D11Buffer *results = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 40);
  ID3D11ShaderResourceView *t2 = typed_srv(colours, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 4), *t9 = typed_srv(halves, DXGI_FORMAT_R16G16_FLOAT, 1, 4);
  ID3D11UnorderedAccessView *u1 = buffer_uav(counts, DXGI_FORMAT_R32_UINT, 0, 8, 0), *u5 = buffer_uav(results, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 4, 0);
  ID3D11ComputeShader *cs = NULL;
  ID3D11Device_CreateComputeShader(g_device, dx_cs_typed_buffer_dxbc, sizeof dx_cs_typed_buffer_dxbc, NULL, &cs);
  check(colours && halves && counts && results && t2 && t9 && u1 && u5 && cs, "typed shader resource and unordered access views of buffers");
  /* (refused: a typed unordered access view of a format that cannot be stored, a typed view of a block-compressed format, a typed view past the end) */
  ID3D11UnorderedAccessView *bad_uav = buffer_uav(results, DXGI_FORMAT_R32G32B32_FLOAT, 0, 3, 0);
  ID3D11ShaderResourceView *bad_srv = typed_srv(colours, DXGI_FORMAT_BC1_UNORM, 0, 1), *past = typed_srv(colours, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 4);
  check(!bad_uav && !bad_srv && !past, "typed views that are refused: R32G32B32_FLOAT unordered access, BC1, past the end");
  if (!colours || !halves || !counts || !results || !t2 || !t9 || !u1 || !u5 || !cs) return;
  const UINT zero[4] = {0, 0, 0, 0};
  const float seven[4] = {7, 7, 7, 7};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, u1, zero);
  ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_context, u5, seven);
  UINT16 r[20];
  check(read_buffer(results, r, sizeof r) && r[0] == 0 && r[3] == 0 && r[4] == 0x4700 && r[19] == 0x4700, "ClearUnorderedAccessViewFloat of a typed view: elements of its format, the view's alone");
  ID3D11DeviceContext_CSSetShader(g_context, cs, NULL, 0);
  ID3D11ShaderResourceView *views[10] = {NULL, NULL, t2, NULL, NULL, NULL, NULL, NULL, NULL, t9};
  ID3D11DeviceContext_CSSetShaderResources(g_context, 0, 10, views);
  ID3D11UnorderedAccessView *uavs[6] = {NULL, u1, NULL, NULL, NULL, u5};
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 6, uavs, NULL);
  ID3D11ShaderResourceView *got_back = NULL;
  ID3D11DeviceContext_CSGetShaderResources(g_context, 9, 1, &got_back);
  check(got_back == t9, "CSGetShaderResources gives back a view of t9");
  if (got_back) ID3D11ShaderResourceView_Release(got_back);
  ID3D11DeviceContext_Dispatch(g_context, 1, 1, 1);
  UINT k[8];
  int ok = read_buffer(results, r, sizeof r) && read_buffer(counts, k, sizeof k);
  int wrong = 0;
  for (UINT i = 0; ok && i < 4; ++i) {
    const UINT16 *e = &r[4 + i * 4];
    const float want_x = half_value(half_bits((float)(i * 40) / 255.0f + 0.5f * (float)i));
    const float x = half_value(e[0]), y = half_value(e[1]), z = half_value(e[2]), w = half_value(e[3]);
    const int bad = fabsf(x - want_x) > 0.002f || fabsf(y - 200.0f / 255.0f) > 0.002f || z != 2.0f + (float)i || w != 4.0f || k[2 + i] != (UINT)(x * 100.0f + 0.5f) + 4000;
    if (bad && !wrong) printf("d3d11test: (typed buffers: element %u %f %f %f %f, count %u)\n", i, x, y, z, w, k[2 + i]);
    wrong += bad;
  }
  check(ok && wrong == 0 && k[0] == 10 && k[1] == 30, "a compute shader reads typed views of buffers (t2, t9), stores and loads one (u5), adds to one atomically (u1)");
  ID3D11ShaderResourceView *none_srv[10] = {NULL};
  ID3D11UnorderedAccessView *none_uav[6] = {NULL};
  ID3D11DeviceContext_CSSetShaderResources(g_context, 0, 10, none_srv);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 6, none_uav, NULL);
  ID3D11DeviceContext_CSSetShader(g_context, NULL, NULL, 0);
  ID3D11ComputeShader_Release(cs);
  ID3D11UnorderedAccessView_Release(u5);
  ID3D11UnorderedAccessView_Release(u1);
  ID3D11ShaderResourceView_Release(t9);
  ID3D11ShaderResourceView_Release(t2);
  ID3D11Buffer_Release(results);
  ID3D11Buffer_Release(counts);
  ID3D11Buffer_Release(halves);
  ID3D11Buffer_Release(colours);
}

/* Append, consume and counter views (cs_append_u3): their hidden counts set when they are bound, changed by the shader (Append, Consume, IncrementCounter), and copied out with
 * CopyStructureCount; a raw view of t100. */
static void test_append_consume(void) {
  const UINT values[8] = {100, 101, 102, 103, 104, 105, 106, 107}, raw[8] = {1000, 1001, 1002, 1003, 1004, 1005, 1006, 1007};
  ID3D11Buffer *appended = structured(D3D11_BIND_UNORDERED_ACCESS, 8, 8, NULL, 0), *consumed = structured(D3D11_BIND_UNORDERED_ACCESS, 4, 8, values, 0);
  ID3D11Buffer *counted = structured(D3D11_BIND_UNORDERED_ACCESS, 4, 8, NULL, 0), *wide = structured(D3D11_BIND_UNORDERED_ACCESS, 4, 10, NULL, 0);
  D3D11_BUFFER_DESC distant_desc = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
  D3D11_SUBRESOURCE_DATA distant_data = {raw, 0, 0};
  ID3D11Buffer *distant = NULL, *count = make_buffer(D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, NULL, 16);
  ID3D11Device_CreateBuffer(g_device, &distant_desc, &distant_data, &distant);
  ID3D11UnorderedAccessView *u[4] = {buffer_uav(appended, DXGI_FORMAT_UNKNOWN, 0, 8, D3D11_BUFFER_UAV_FLAG_APPEND), buffer_uav(consumed, DXGI_FORMAT_UNKNOWN, 0, 8, D3D11_BUFFER_UAV_FLAG_APPEND),
                                     buffer_uav(counted, DXGI_FORMAT_UNKNOWN, 0, 8, D3D11_BUFFER_UAV_FLAG_COUNTER), buffer_uav(wide, DXGI_FORMAT_UNKNOWN, 0, 10, 0)};
  D3D11_SHADER_RESOURCE_VIEW_DESC rd;
  memset(&rd, 0, sizeof rd);
  rd.Format = DXGI_FORMAT_R32_TYPELESS;
  rd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
  rd.BufferEx.NumElements = 8;
  rd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
  ID3D11ShaderResourceView *t100 = NULL;
  if (distant) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)distant, &rd, &t100);
  ID3D11ComputeShader *cs = NULL;
  ID3D11Device_CreateComputeShader(g_device, dx_cs_append_u3_dxbc, sizeof dx_cs_append_u3_dxbc, NULL, &cs);
  check(appended && consumed && counted && wide && distant && count && u[0] && u[1] && u[2] && u[3] && t100 && cs, "append, consume and counter views, a raw view (BUFFEREX) of t100");
  if (!appended || !consumed || !counted || !wide || !distant || !count || !u[0] || !u[1] || !u[2] || !u[3] || !t100 || !cs) return;
  const UINT starts[4] = {0, 6, 0, (UINT)-1};
  ID3D11DeviceContext_CSSetShader(g_context, cs, NULL, 0);
  ID3D11DeviceContext_CSSetShaderResources(g_context, 100, 1, &t100);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 4, u, starts);
  ID3D11DeviceContext_Dispatch(g_context, 1, 1, 1);
  for (UINT i = 0; i < 3; ++i) ID3D11DeviceContext_CopyStructureCount(g_context, count, i * 4, u[i]);
  UINT n[4], a[16], c[8], w[10];
  int ok = read_buffer(count, n, sizeof n) && read_buffer(appended, a, sizeof a) && read_buffer(counted, c, sizeof c) && read_buffer(wide, w, sizeof w);
  UINT seen_values = 0, seen_threads = 0, seen_places = 0;
  int wrong = 0;
  for (UINT i = 0; ok && i < 6; ++i) {
    if (a[i * 2] < 100 || a[i * 2] > 105 || a[i * 2 + 1] > 5) { ++wrong; continue; }
    seen_values |= 1u << (a[i * 2] - 100), seen_threads |= 1u << a[i * 2 + 1];
  }
  for (UINT i = 0; ok && i < 8; ++i) {
    if (c[i] % 3 != 1 || c[i] / 3 > 7) { ++wrong; continue; }
    seen_places |= 1u << (c[i] / 3);
  }
  for (UINT i = 0; ok && i < 8; ++i) wrong += w[i] != 1007 + i;
  if (ok) printf("d3d11test: (append and consume: counts %u %u %u, bufinfo %u %u)\n", n[0], n[1], n[2], w[8], w[9]);
  check(ok && wrong == 0 && seen_values == 0x3F && seen_threads == 0x3F && seen_places == 0xFF && w[8] == 32 && w[9] == 8,
        "Append / Consume / IncrementCounter on views whose counts were set by CSSetUnorderedAccessViews; a raw view of t100");
  check(ok && n[0] == 6 && n[1] == 0 && n[2] == 8, "CopyStructureCount copies the counts the shader left");
  /* (bound again without counts: they are kept; with counts: set again) */
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 4, u, NULL);
  ID3D11DeviceContext_CopyStructureCount(g_context, count, 0, u[2]);
  const UINT again[3] = {(UINT)-1, (UINT)-1, 3};
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 3, u, again);
  ID3D11DeviceContext_CopyStructureCount(g_context, count, 4, u[2]);
  check(read_buffer(count, n, sizeof n) && n[0] == 8 && n[1] == 3, "a count kept by a bind without counts, and set by one with");
  ID3D11ShaderResourceView *none_srv = NULL;
  ID3D11UnorderedAccessView *none_uav[4] = {NULL};
  ID3D11DeviceContext_CSSetShaderResources(g_context, 100, 1, &none_srv);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 4, none_uav, NULL);
  ID3D11DeviceContext_CSSetShader(g_context, NULL, NULL, 0);
  ID3D11ComputeShader_Release(cs);
  ID3D11ShaderResourceView_Release(t100);
  for (UINT i = 0; i < 4; ++i) ID3D11UnorderedAccessView_Release(u[i]);
  ID3D11Buffer_Release(count);
  ID3D11Buffer_Release(distant);
  ID3D11Buffer_Release(wide);
  ID3D11Buffer_Release(counted);
  ID3D11Buffer_Release(consumed);
  ID3D11Buffer_Release(appended);
}

/* A draw with no render target and no depth buffer, whose pixel shader writes an unordered access view only (UAV-only rendering): each pixel of the 16 x 16 viewport adds one to
 * its element of a typed view. */
static void test_uav_only_draw(void) {
  ID3D11Buffer *hits = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 256 * 4);
  ID3D11UnorderedAccessView *view = buffer_uav(hits, DXGI_FORMAT_R32_UINT, 0, 256, 0);
  ID3D11PixelShader *ps = NULL;
  ID3D11Device_CreatePixelShader(g_device, dx_ps_uav_only_dxbc, sizeof dx_ps_uav_only_dxbc, NULL, &ps);
  const VertexF v[3] = {{-1, -1, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  check(hits && view && ps && vertices, "a pixel shader that writes a typed view of a buffer only");
  if (!hits || !view || !ps || !vertices) return;
  const UINT zero[4] = {0, 0, 0, 0};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, view, zero);
  begin(NULL);
  D3D11_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
  ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 0, NULL, NULL, 0, 1, &view, NULL);
  ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  UINT h[256];
  int ok = read_buffer(hits, h, sizeof h), wrong = 0;
  for (UINT i = 0; ok && i < 256; ++i)
    if (h[i] != 1 && !wrong++) printf("d3d11test: (UAV-only draw: element %u = %u)\n", i, h[i]);
  check(ok && wrong == 0, "a draw with no render target and no depth buffer, writing an unordered access view only, shades each pixel of the viewport once");
  ID3D11UnorderedAccessView *none = NULL;
  ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 1, &none, NULL);
  ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
  ID3D11Buffer_Release(vertices);
  ID3D11PixelShader_Release(ps);
  ID3D11UnorderedAccessView_Release(view);
  ID3D11Buffer_Release(hits);
}

/* A render target view of a buffer: elements of the view's format drawn as a target ElementWidth texels wide and one high. A clear fills the view's elements, a draw writes
 * the elements its pixels cover, and the buffer's other bytes - and the view's elements the draw does not cover - stay as they were. */
static void test_buffer_render_target(void) {
  float initial[64 * 4];
  for (UINT i = 0; i < 64 * 4; ++i) initial[i] = (float)i;
  ID3D11Buffer *buffer = make_buffer(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, initial, sizeof initial);
  D3D11_RENDER_TARGET_VIEW_DESC desc;
  memset(&desc, 0, sizeof desc);
  desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  desc.ViewDimension = D3D11_RTV_DIMENSION_BUFFER;
  desc.Buffer.ElementOffset = 8;
  desc.Buffer.ElementWidth = 16;
  ID3D11RenderTargetView *view = NULL, *refused = (ID3D11RenderTargetView *)1;
  const HRESULT hr = buffer ? ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)buffer, &desc, &view) : E_FAIL;
  check(hr == S_OK && view, "a render target view of 16 elements of a buffer");
  if (!view) { if (buffer) ID3D11Buffer_Release(buffer); return; }
  ID3D11Resource *resource = NULL;
  D3D11_RENDER_TARGET_VIEW_DESC got;
  ID3D11RenderTargetView_GetResource(view, &resource);
  ID3D11RenderTargetView_GetDesc(view, &got);
  check(resource == (ID3D11Resource *)buffer && got.ViewDimension == D3D11_RTV_DIMENSION_BUFFER && got.Format == desc.Format && got.Buffer.ElementOffset == 8 &&
            got.Buffer.ElementWidth == 16,
        "the view is of the buffer, with the description it was made with");
  if (resource) ID3D11Resource_Release(resource);
  check(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)buffer, NULL, &refused) == E_INVALIDARG && !refused, "a buffer's view needs a description");
  desc.Buffer.ElementWidth = 57;
  refused = (ID3D11RenderTargetView *)1;
  check(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)buffer, &desc, &refused) == E_INVALIDARG && !refused, "a view past the buffer's end is refused");
  desc.Buffer.ElementWidth = 16;
  desc.Format = DXGI_FORMAT_R32G32B32A32_TYPELESS;
  check(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)buffer, &desc, &refused) == E_INVALIDARG, "a typeless view of a buffer is refused");

  const float colour[4] = {1, 2, 3, 4};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, view, colour);
  begin(NULL);
  D3D11_VIEWPORT viewport = {0, 0, 16, 1, 0, 1};
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
  ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  /* (the left half of the target: elements 8 .. 15 of the buffer) */
  const VertexF v[6] = {{-1, -1, 0.5f, 0.5f, 0.25f, 0.125f, 1}, {0, -1, 0.5f, 0.5f, 0.25f, 0.125f, 1}, {-1, 1, 0.5f, 0.5f, 0.25f, 0.125f, 1},
                        {0, -1, 0.5f, 0.5f, 0.25f, 0.125f, 1},  {0, 1, 0.5f, 0.5f, 0.25f, 0.125f, 1},  {-1, 1, 0.5f, 0.5f, 0.25f, 0.125f, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  bind_floats(vertices);
  ID3D11DeviceContext_Draw(g_context, 6, 0);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, NULL);
  float out[64 * 4];
  int ok = read_buffer(buffer, out, sizeof out), wrong = 0;
  for (UINT e = 0; ok && e < 64; ++e)
    for (UINT k = 0; k < 4; ++k) {
      const float drawn[4] = {0.5f, 0.25f, 0.125f, 1};
      const float want = e >= 8 && e < 16 ? drawn[k] : e >= 16 && e < 24 ? colour[k] : initial[e * 4 + k];
      if (out[e * 4 + k] != want && !wrong++) printf("d3d11test: (buffer target: element %u channel %u = %g, not %g)\n", e, k, out[e * 4 + k], want);
    }
  check(ok && wrong == 0, "a clear and a draw into a buffer's view write its elements, and only those the draw covers");
  ID3D11Buffer_Release(vertices);
  ID3D11RenderTargetView_Release(view);
  ID3D11Buffer_Release(buffer);
}

/* ---- the pixel shader's unordered access views, queries, predication ----------------------------------------------------------------------------------- */

static void test_pixel_uav_and_queries(void) {
  const float colours[8] = {1, 0, 0, 1, 0, 1, 0, 1};
  ID3D11Buffer *palette = structured(D3D11_BIND_SHADER_RESOURCE, 16, 2, colours, 0);
  ID3D11Buffer *hits = structured(D3D11_BIND_UNORDERED_ACCESS, 4, 4, NULL, 0);
  ID3D11PixelShader *ps = NULL;
  ID3D11ShaderResourceView *palette_view = NULL;
  ID3D11UnorderedAccessView *hits_view = NULL;
  HRESULT hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_sbuf_dxbc, sizeof dx_ps_sbuf_dxbc, NULL, &ps);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)palette, NULL, &palette_view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)hits, NULL, &hits_view);
  ID3D11Query *occlusion = NULL, *stats = NULL;
  ID3D11Predicate *predicate = NULL;
  const D3D11_QUERY_DESC occlusion_desc = {D3D11_QUERY_OCCLUSION, 0}, stats_desc = {D3D11_QUERY_PIPELINE_STATISTICS, 0}, predicate_desc = {D3D11_QUERY_OCCLUSION_PREDICATE, 0};
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateQuery(g_device, &occlusion_desc, &occlusion);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateQuery(g_device, &stats_desc, &stats);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePredicate(g_device, &predicate_desc, &predicate);
  ID3D11Predicate *wrong = NULL;
  check(SUCCEEDED(hr) && ID3D11Device_CreatePredicate(g_device, &occlusion_desc, &wrong) == E_INVALIDARG && !wrong,
        "a pixel shader with a buffer view and an unordered access view; occlusion and statistics queries; a predicate (and none of a query that is not one)");
  if (FAILED(hr)) return;
  ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  const UINT zero[4] = {0, 0, 0, 0};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, hits_view, zero);
  ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 1, &hits_view, NULL);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &palette_view);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)occlusion);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)occlusion);
  read_target();
  int greens = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) greens += g_pixels[i] == 0xFF00FF00u;
  UINT counted[4] = {0};
  const UINT64 samples = query_result(occlusion);
  read_buffer(hits, counted, sizeof counted);
  if (!(greens > 600 && (int)counted[0] == greens && samples == (UINT64)greens))
    printf("d3d11test: (%d green pixels, the shader counted %u, the occlusion query %u)\n", greens, counted[0], (unsigned)samples);
  check(greens > 600 && pixel(32, 32) == 0xFF00FF00u, "the pixel shader reads its colour out of a structured buffer");
  check((int)counted[0] == greens, "... and counts its pixels with an atomic in an unordered access view");
  check(samples == (UINT64)greens, "an occlusion query counts the samples drawn");
  ID3D11UnorderedAccessView *got = NULL;
  ID3D11RenderTargetView *got_target = NULL;
  ID3D11DeviceContext_OMGetRenderTargetsAndUnorderedAccessViews(g_context, 1, &got_target, NULL, 1, 1, &got);
  check(got == hits_view && got_target == g_target_view, "OMGetRenderTargetsAndUnorderedAccessViews");
  if (got) ID3D11UnorderedAccessView_Release(got);
  if (got_target) ID3D11RenderTargetView_Release(got_target);

  /* the statistics of a draw */
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)stats);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)stats);
  D3D11_QUERY_DATA_PIPELINE_STATISTICS s;
  memset(&s, 0, sizeof s);
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)stats, &s, sizeof s, 0) == S_FALSE) {}
  if (!(s.IAVertices == 3 && s.IAPrimitives == 1 && s.VSInvocations == 3 && s.CInvocations == 1 && s.PSInvocations == (UINT64)greens))
    printf("d3d11test: (statistics: %u vertices, %u primitives, %u vs, %u c, %u ps)\n", (unsigned)s.IAVertices, (unsigned)s.IAPrimitives, (unsigned)s.VSInvocations,
           (unsigned)s.CInvocations, (unsigned)s.PSInvocations);
  check(s.IAVertices == 3 && s.IAPrimitives == 1 && s.VSInvocations == 3 && s.CInvocations == 1 && s.PSInvocations == (UINT64)greens && s.CSInvocations == 0,
        "a pipeline statistics query: the vertices, the primitive, the vertex and pixel shaders' invocations");

  /* an occlusion predicate of a draw outside the target, and the commands it holds back */
  set_matrix(0.2f, 0.2f, 5.0f, 0);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)predicate);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)predicate);
  BOOL visible = TRUE;
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)predicate, &visible, sizeof visible, 0) == S_FALSE) {}
  check(visible == FALSE, "an occlusion predicate of a draw that covers no pixel is false");
  ID3D11DeviceContext_SetPredication(g_context, predicate, FALSE);
  clear(1, 0, 0);
  set_matrix(1, 1, 0, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11Predicate *got_predicate = NULL;
  BOOL got_value = TRUE;
  ID3D11DeviceContext_GetPredication(g_context, &got_predicate, &got_value);
  check(got_predicate == predicate && got_value == FALSE, "GetPredication");
  if (got_predicate) ID3D11Predicate_Release(got_predicate);
  ID3D11DeviceContext_SetPredication(g_context, NULL, FALSE);
  read_target();
  check(pixel(32, 32) == 0xFF00FF00u && pixel(1, 1) == 0xFF000000u, "SetPredication: a clear and a draw are left out while the predicate is false");
  ID3D11DeviceContext_SetPredication(g_context, predicate, TRUE);
  clear(0, 0, 1);
  ID3D11DeviceContext_SetPredication(g_context, NULL, FALSE);
  read_target();
  check(pixel(1, 1) == 0xFF0000FFu, "... and done while it is not the value given");

  ID3D11UnorderedAccessView *no_uav = NULL;
  ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 1, &no_uav, NULL);
  ID3D11ShaderResourceView *no_view = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &no_view);
  ID3D11Predicate_Release(predicate);
  ID3D11Query_Release(stats);
  ID3D11Query_Release(occlusion);
  ID3D11Buffer_Release(vertices);
  ID3D11UnorderedAccessView_Release(hits_view);
  ID3D11ShaderResourceView_Release(palette_view);
  ID3D11PixelShader_Release(ps);
  ID3D11Buffer_Release(hits);
  ID3D11Buffer_Release(palette);
}

/* ---- stream output and the draws whose counts are in buffers ---------------------------------------------------------------------------------------------- */

static void test_stream_output(void) {
  /* the vertex shader's position and colour captured (a "geometry shader" made of a vertex shader's code: there is no geometry stage), 32 bytes a vertex */
  const D3D11_SO_DECLARATION_ENTRY entries[2] = {{0, "SV_POSITION", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0}};
  const UINT stride = 32;
  ID3D11GeometryShader *so = NULL;
  HRESULT hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(g_device, dx_vs_dxbc, sizeof dx_vs_dxbc, entries, 2, &stride, 1, 0, NULL, &so);
  ID3D11GeometryShader *refused = NULL;
  const D3D11_SO_DECLARATION_ENTRY bad = {0, "COLOR", 0, 0, 5, 0};
  check(SUCCEEDED(hr) && so && ID3D11Device_CreateGeometryShaderWithStreamOutput(g_device, dx_vs_dxbc, sizeof dx_vs_dxbc, &bad, 1, &stride, 1, 0, NULL, &refused) == E_INVALIDARG,
        "CreateGeometryShaderWithStreamOutput of a vertex shader's code (and a declaration of five components is refused)");
  if (!so) return;
  D3D11_BUFFER_DESC desc = {6 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
  ID3D11Buffer *captured = NULL, *small = NULL;
  ID3D11Device_CreateBuffer(g_device, &desc, NULL, &captured);
  desc.ByteWidth = 32;
  ID3D11Device_CreateBuffer(g_device, &desc, NULL, &small);
  ID3D11Query *so_stats = NULL;
  ID3D11Predicate *overflow = NULL;
  const D3D11_QUERY_DESC stats_desc = {D3D11_QUERY_SO_STATISTICS_STREAM0, 0}, overflow_desc = {D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM0, 0};
  ID3D11Device_CreateQuery(g_device, &stats_desc, &so_stats);
  /* (a stream's own overflow predicate is CreateQuery's, and an ID3D11Predicate all the same: CreatePredicate refuses it, as Windows) */
  ID3D11Device_CreateQuery(g_device, &overflow_desc, (ID3D11Query **)&overflow);
  check(captured && small && so_stats && overflow, "stream output buffers, a statistics query of stream 0 and its overflow predicate");
  if (!captured || !small || !so_stats || !overflow) return;

  const VertexF v[3] = {{-0.8f, -0.8f, 0.5f, 1, 0, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 0, 1, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_GSSetShader(g_context, so, NULL, 0);
  UINT offset = 0;
  ID3D11DeviceContext_SOSetTargets(g_context, 1, &captured, &offset);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)so_stats);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)so_stats);
  D3D11_QUERY_DATA_SO_STATISTICS st = {99, 99};
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)so_stats, &st, sizeof st, 0) == S_FALSE) {}
  if (st.NumPrimitivesWritten != 1 || st.PrimitivesStorageNeeded != 1) printf("d3d11test: (stream output statistics: %u written, %u needed)\n", (unsigned)st.NumPrimitivesWritten, (unsigned)st.PrimitivesStorageNeeded);
  check(st.NumPrimitivesWritten == 1 && st.PrimitivesStorageNeeded == 1, "a stream output statistics query: one triangle written");
  read_target();
  check((pixel(32, 32) & 0xFFFFFF) != 0, "... and drawn (stream 0 is rasterized)");
  float records[6 * 8];
  memset(records, 0, sizeof records);
  check(read_buffer(captured, records, sizeof records) && records[0] == -0.8f && records[1] == -0.8f && records[2] == 0.5f && records[3] == 1.0f && records[4] == 1.0f &&
        records[8 + 5] == 1.0f && records[16 + 6] == 1.0f, "the captured records: each vertex's position and colour");
  ID3D11Buffer *got[2] = {NULL, NULL};
  ID3D11DeviceContext_SOGetTargets(g_context, 2, got);
  check(got[0] == captured && got[1] == NULL, "SOGetTargets");
  for (int i = 0; i < 2; ++i) if (got[i]) ID3D11Buffer_Release(got[i]);
  /* appended: a second draw with the offset -1 goes on after the first triangle */
  offset = (UINT)-1;
  set_matrix(1, 1, 0.1f, 0);
  ID3D11DeviceContext_SOSetTargets(g_context, 1, &captured, &offset);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_buffer(captured, records, sizeof records);
  check(records[24] > -0.75f && records[24] < -0.65f && records[0] == -0.8f, "SOSetTargets with the offset -1 appends to what the buffer holds");

  /* DrawAuto: what was captured, drawn as vertices (the position's x, y and z, and the colour) */
  const D3D11_INPUT_ELEMENT_DESC elements[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  ID3D11InputLayout *layout = NULL;
  ID3D11Device_CreateInputLayout(g_device, elements, 2, dx_vs_dxbc, sizeof dx_vs_dxbc, &layout);
  ID3D11DeviceContext_SOSetTargets(g_context, 0, NULL, NULL);
  ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
  set_matrix(0.5f, 0.5f, 0, 0);
  clear(0, 0, 0);
  const UINT so_stride = 32, so_offset = 0;
  ID3D11DeviceContext_IASetInputLayout(g_context, layout);
  ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &captured, &so_stride, &so_offset);
  ID3D11Query *stats = NULL;
  const D3D11_QUERY_DESC pipeline_desc = {D3D11_QUERY_PIPELINE_STATISTICS, 0};
  ID3D11Device_CreateQuery(g_device, &pipeline_desc, &stats);
  if (stats) ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)stats);
  ID3D11DeviceContext_DrawAuto(g_context);
  if (stats) ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)stats);
  D3D11_QUERY_DATA_PIPELINE_STATISTICS ps;
  memset(&ps, 0, sizeof ps);
  if (stats) while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)stats, &ps, sizeof ps, 0) == S_FALSE) {}
  read_target();
  check(layout && (pixel(32, 32) & 0xFFFFFF) != 0 && pixel(32, 8) == 0xFF000000u && ps.IAVertices == 6, "DrawAuto draws the six vertices captured, at half the size");
  if (stats) ID3D11Query_Release(stats);

  /* a buffer too small for the triangle: the overflow predicate is true, nothing is written */
  set_matrix(1, 1, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_GSSetShader(g_context, so, NULL, 0);
  offset = 0;
  ID3D11DeviceContext_SOSetTargets(g_context, 1, &small, &offset);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)overflow);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)so_stats);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)so_stats);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)overflow);
  BOOL overflowed = FALSE;
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)overflow, &overflowed, sizeof overflowed, 0) == S_FALSE) {}
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)so_stats, &st, sizeof st, 0) == S_FALSE) {}
  if (!(overflowed == TRUE && st.NumPrimitivesWritten == 0 && st.PrimitivesStorageNeeded == 1))
    printf("d3d11test: (overflow %d, %u written, %u needed)\n", overflowed, (unsigned)st.NumPrimitivesWritten, (unsigned)st.PrimitivesStorageNeeded);
  check(overflowed == TRUE && st.NumPrimitivesWritten == 0 && st.PrimitivesStorageNeeded == 1, "a stream output buffer too small: the overflow predicate, written 0 of 1");

  ID3D11DeviceContext_SOSetTargets(g_context, 0, NULL, NULL);
  ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
  if (layout) ID3D11InputLayout_Release(layout);
  ID3D11Buffer_Release(vertices);
  ID3D11Predicate_Release(overflow);
  ID3D11Query_Release(so_stats);
  ID3D11Buffer_Release(small);
  ID3D11Buffer_Release(captured);
  ID3D11GeometryShader_Release(so);
}

/* Queries of every kind active at once, nested and begun again, over clears and several draws: each gets exact counts (the kernel measures a draw for all of them at once);
 * the stream output overflow predicate of all streams decides predication. */
static void test_simultaneous_queries(void) {
  const D3D11_SO_DECLARATION_ENTRY entries[2] = {{0, "SV_POSITION", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0}};
  const UINT stride = 32;
  ID3D11GeometryShader *so = NULL;
  ID3D11Device_CreateGeometryShaderWithStreamOutput(g_device, dx_vs_dxbc, sizeof dx_vs_dxbc, entries, 2, &stride, 1, 0, NULL, &so);
  D3D11_BUFFER_DESC desc = {2 * 3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};      /* (room for two triangles) */
  ID3D11Buffer *target = NULL;
  ID3D11Device_CreateBuffer(g_device, &desc, NULL, &target);
  const D3D11_QUERY_DESC occlusion_desc = {D3D11_QUERY_OCCLUSION, 0}, stats_desc = {D3D11_QUERY_PIPELINE_STATISTICS, 0}, so_desc = {D3D11_QUERY_SO_STATISTICS_STREAM0, 0},
                         so_all_desc = {D3D11_QUERY_SO_STATISTICS, 0}, predicate_desc = {D3D11_QUERY_OCCLUSION_PREDICATE, D3D11_QUERY_MISC_PREDICATEHINT},
                         overflow_desc = {D3D11_QUERY_SO_OVERFLOW_PREDICATE, 0}, overflow1_desc = {D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM1, 0};
  ID3D11Query *occlusion = NULL, *inner = NULL, *again = NULL, *stats = NULL, *so_stats = NULL, *so_all = NULL;
  ID3D11Predicate *visible = NULL, *overflow = NULL, *overflow1 = NULL;
  ID3D11Device_CreateQuery(g_device, &occlusion_desc, &occlusion);
  ID3D11Device_CreateQuery(g_device, &occlusion_desc, &inner);
  ID3D11Device_CreateQuery(g_device, &occlusion_desc, &again);
  ID3D11Device_CreateQuery(g_device, &stats_desc, &stats);
  ID3D11Device_CreateQuery(g_device, &so_desc, &so_stats);
  ID3D11Device_CreateQuery(g_device, &so_all_desc, &so_all);
  ID3D11Device_CreatePredicate(g_device, &predicate_desc, &visible);
  ID3D11Device_CreatePredicate(g_device, &overflow_desc, &overflow);
  ID3D11Device_CreateQuery(g_device, &overflow1_desc, (ID3D11Query **)&overflow1);      /* (a stream's own one is CreateQuery's) */
  ID3D11Query *hinted = NULL;
  const D3D11_QUERY_DESC hint_desc = {D3D11_QUERY_OCCLUSION, D3D11_QUERY_MISC_PREDICATEHINT};
  check(so && target && occlusion && inner && again && stats && so_stats && so_all && visible && overflow && overflow1 &&
        ID3D11Device_CreateQuery(g_device, &hint_desc, &hinted) == E_INVALIDARG && !hinted,
        "queries of every kind (and the predicate hint only on a predicate)");
  if (!so || !target || !occlusion || !inner || !again || !stats || !so_stats || !so_all || !visible || !overflow || !overflow1) return;
  const VertexF v[3] = {{-0.8f, -0.8f, 0.5f, 1, 0, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 0, 1, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  set_matrix(1, 1, 0, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  /* the samples of one draw */
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)occlusion);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)occlusion);
  const UINT64 one = query_result(occlusion);

  /* Round 0: no stream output (the stream output statistics are 0, nothing overflows); over a clear. Round 1: a vertex shader's stream output into room for two triangles. */
  ID3D11Asynchronous *all[7] = {(ID3D11Asynchronous *)occlusion, (ID3D11Asynchronous *)stats, (ID3D11Asynchronous *)so_stats, (ID3D11Asynchronous *)so_all,
                                (ID3D11Asynchronous *)visible, (ID3D11Asynchronous *)overflow, (ID3D11Asynchronous *)overflow1};
  UINT offset = 0;
  for (int round = 0; round < 2; ++round) {
    if (round == 1) {
      ID3D11DeviceContext_GSSetShader(g_context, so, NULL, 0);
      ID3D11DeviceContext_SOSetTargets(g_context, 1, &target, &offset);
    }
    for (int i = 0; i < 7; ++i) ID3D11DeviceContext_Begin(g_context, all[i]);
    ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)again);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)again);      /* (begun again: it counts from here) */
    if (round == 0) clear(0, 0, 0);
    ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)inner);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)inner);
    ID3D11DeviceContext_Draw(g_context, 3, 0);      /* (with stream output: the third triangle does not fit) */
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)again);
    for (int i = 6; i >= 0; --i) ID3D11DeviceContext_End(g_context, all[i]);
    D3D11_QUERY_DATA_PIPELINE_STATISTICS ps;
    D3D11_QUERY_DATA_SO_STATISTICS st0 = {99, 99}, sta = {99, 99};
    BOOL seen = FALSE, over = FALSE, over1 = TRUE;
    memset(&ps, 0xFF, sizeof ps);
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)stats, &ps, sizeof ps, 0) == S_FALSE) {}
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)so_stats, &st0, sizeof st0, 0) == S_FALSE) {}
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)so_all, &sta, sizeof sta, 0) == S_FALSE) {}
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)visible, &seen, sizeof seen, 0) == S_FALSE) {}
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)overflow, &over, sizeof over, 0) == S_FALSE) {}
    while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)overflow1, &over1, sizeof over1, 0) == S_FALSE) {}
    const UINT64 samples = query_result(occlusion), nested = query_result(inner), restarted = query_result(again);
    printf("d3d11test: (all at once, round %d: one draw %u samples; %u, nested %u, again %u; IA %u/%u VS %u C %u/%u PS %u HS %u DS %u CS %u; stream 0 %u/%u, all %u/%u; visible %d overflow %d %d)\n",
           round, (unsigned)one, (unsigned)samples, (unsigned)nested, (unsigned)restarted, (unsigned)ps.IAVertices, (unsigned)ps.IAPrimitives, (unsigned)ps.VSInvocations,
           (unsigned)ps.CInvocations, (unsigned)ps.CPrimitives, (unsigned)ps.PSInvocations, (unsigned)ps.HSInvocations, (unsigned)ps.DSInvocations, (unsigned)ps.CSInvocations,
           (unsigned)st0.NumPrimitivesWritten, (unsigned)st0.PrimitivesStorageNeeded, (unsigned)sta.NumPrimitivesWritten, (unsigned)sta.PrimitivesStorageNeeded, seen, over, over1);
    check(one > 600 && samples == 3 * one && nested == one && restarted == 2 * one,
          round ? "... with stream output too" : "occlusion queries active together, nested and begun again (over a clear) each count their draws");
    check(ps.IAVertices == 9 && ps.IAPrimitives == 3 && ps.VSInvocations == 9 && ps.CInvocations == 3 && ps.CPrimitives == 3 && ps.PSInvocations == 3 * one &&
          ps.HSInvocations == 0 && ps.DSInvocations == 0 && ps.CSInvocations == 0, "... with a pipeline statistics query: every count exact");
    if (round == 0)
      check(st0.NumPrimitivesWritten == 0 && st0.PrimitivesStorageNeeded == 0 && sta.NumPrimitivesWritten == 0 && sta.PrimitivesStorageNeeded == 0 && seen == TRUE && over == FALSE &&
            over1 == FALSE, "... and stream output statistics of none (no stream output), the occlusion predicate true, the overflow predicates false");
    else
      check(st0.NumPrimitivesWritten == 2 && st0.PrimitivesStorageNeeded == 3 && sta.NumPrimitivesWritten == 2 && sta.PrimitivesStorageNeeded == 3 && seen == TRUE && over == TRUE &&
            over1 == FALSE, "... and stream output statistics of stream 0 and of all streams (two written of three), overflow of all streams true and of stream 1 false");
  }

  /* predication by the overflow predicate: left out while it is TRUE (the value given), done when FALSE is given */
  ID3D11DeviceContext_SOSetTargets(g_context, 0, NULL, NULL);
  ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
  clear(0, 0, 0);
  ID3D11DeviceContext_SetPredication(g_context, overflow, TRUE);
  clear(1, 0, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_SetPredication(g_context, NULL, FALSE);
  read_target();
  check(pixel(1, 1) == 0xFF000000u && pixel(32, 32) == 0xFF000000u, "SetPredication with an overflow predicate that is true: the clear and the draw are left out");
  ID3D11DeviceContext_SetPredication(g_context, overflow, FALSE);
  clear(1, 0, 0);
  ID3D11DeviceContext_SetPredication(g_context, overflow1, TRUE);      /* (stream 1 did not overflow: done) */
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_SetPredication(g_context, NULL, FALSE);
  read_target();
  check(pixel(1, 1) == 0xFFFF0000u && (pixel(32, 32) & 0xFFFFFF) != 0xFF0000u, "... and done when the value given is not the predicate's");
  /* a predicate's data: a BOOL; another size is refused */
  UINT64 wide = 0;
  check(ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)overflow, &wide, sizeof wide, 0) == E_INVALIDARG &&
        ID3D11Asynchronous_GetDataSize((ID3D11Asynchronous *)overflow) == sizeof(BOOL), "GetData of a predicate takes a BOOL");

  ID3D11Buffer_Release(vertices);
  for (int i = 0; i < 7; ++i) IUnknown_Release((IUnknown *)all[i]);
  ID3D11Query_Release(inner);
  ID3D11Query_Release(again);
  ID3D11Buffer_Release(target);
  ID3D11GeometryShader_Release(so);
}

static void test_indirect_draws(void) {
  const UINT draw[4] = {3, 1, 0, 0}, indexed[5] = {3, 1, 0, 0, 0};
  const UINT16 indices[3] = {0, 1, 2};
  D3D11_BUFFER_DESC desc = {20, D3D11_USAGE_DEFAULT, 0, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0};
  D3D11_SUBRESOURCE_DATA d1 = {draw, 0, 0}, d2 = {indexed, 0, 0};
  ID3D11Buffer *args = NULL, *args_indexed = NULL;
  desc.ByteWidth = 16;
  ID3D11Device_CreateBuffer(g_device, &desc, &d1, &args);
  desc.ByteWidth = 20;
  ID3D11Device_CreateBuffer(g_device, &desc, &d2, &args_indexed);
  ID3D11Buffer *index = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, indices, sizeof indices);
  ID3D11Buffer *vertices = triangle(0.5f, 0, 1, 0);
  check(args && args_indexed && index && vertices, "buffers of draw arguments (D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS)");
  if (!args || !args_indexed || !index || !vertices) return;
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_DrawInstancedIndirect(g_context, args, 0);
  read_target();
  check(pixel(32, 32) == 0xFF00FF00u && pixel(1, 1) == 0xFF000000u, "DrawInstancedIndirect");
  clear(0, 0, 0);
  ID3D11DeviceContext_IASetIndexBuffer(g_context, index, DXGI_FORMAT_R16_UINT, 0);
  ID3D11DeviceContext_DrawIndexedInstancedIndirect(g_context, args_indexed, 0);
  read_target();
  check(pixel(32, 32) == 0xFF00FF00u && pixel(1, 1) == 0xFF000000u, "DrawIndexedInstancedIndirect");
  ID3D11Buffer_Release(vertices);
  ID3D11Buffer_Release(index);
  ID3D11Buffer_Release(args);
  ID3D11Buffer_Release(args_indexed);
}

/* SetResourceMinLOD: a texture of three levels (red, green, blue) sampled at its most detailed level, then no more detailed than level 1. */
static void test_min_lod(void) {
  static UINT32 level0[16], level1[4], level2[1];
  for (int i = 0; i < 16; ++i) level0[i] = 0xFF0000FFu;
  for (int i = 0; i < 4; ++i) level1[i] = 0xFF00FF00u;
  level2[0] = 0xFFFF0000u;
  D3D11_TEXTURE2D_DESC desc = {4, 4, 3, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA initial[3] = {{level0, 16, 0}, {level1, 8, 0}, {level2, 4, 0}};
  ID3D11Texture2D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL;
  ID3D11SamplerState *sampler = NULL;
  D3D11_SAMPLER_DESC sd;
  memset(&sd, 0, sizeof sd);
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, initial, &texture);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(g_device, &sd, &sampler);
  check(SUCCEEDED(hr), "a texture of three levels");
  if (FAILED(hr)) return;
  /* (ps_tex samples at twice the colour's red and green, times the colour: (0.25, 0.25, 1) is the middle, at the same place for every pixel) */
  ID3D11Buffer *vertices = triangle(0.5f, 0.25f, 0.25f, 1.0f);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  const UINT32 first = pixel(32, 32);
  ID3D11DeviceContext_SetResourceMinLOD(g_context, (ID3D11Resource *)texture, 1.0f);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  const UINT32 clamped = pixel(32, 32);
  ID3D11DeviceContext_SetResourceMinLOD(g_context, (ID3D11Resource *)texture, 0.0f);
  if (!(red(first) > 40 && green(first) == 0 && green(clamped) > 40 && red(clamped) == 0)) printf("d3d11test: (sampled %08x, with the clamp %08x)\n", (unsigned)first, (unsigned)clamped);
  check(red(first) > 40 && green(first) == 0, "the texture sampled at level 0");
  check(green(clamped) > 40 && red(clamped) == 0 && ID3D11DeviceContext_GetResourceMinLOD(g_context, (ID3D11Resource *)texture) == 0.0f,
        "SetResourceMinLOD 1: sampled no more detailed than level 1 (and GetResourceMinLOD)");
  ID3D11ShaderResourceView *no_view = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &no_view);
  ID3D11Buffer_Release(vertices);
  ID3D11SamplerState_Release(sampler);
  ID3D11ShaderResourceView_Release(view);
  ID3D11Texture2D_Release(texture);
}

/* ---- deferred contexts and command lists ----------------------------------------------------------------------------------------------------------------- */

/* The tables of descriptors the runtime keeps from one command list to the next (d3d11.dll tables_record): a draw that binds what an earlier list bound uses that
 * list's table, a texture made where one was released does not show the old one, and more tables than are kept start over. */
static void test_kept_tables(void) {
  ID3D11SamplerState *sampler = point_sampler();
  ID3D11ShaderResourceView *white = one_texel_view(0xFFFFFFFFu), *black = one_texel_view(0xFF000000u), *none = NULL;
  ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f);
  check(sampler && white && black && vertices, "two textures of one colour each");
  if (sampler && white && black && vertices) {
    begin(NULL);
    clear(0, 0, 0);
    bind_floats(vertices);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
    int ok = 1;
    for (int round = 0; round < 3; ++round) {      /* (each read sends the list: the second and third rounds find the first's tables) */
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &white);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ok = ok && read_target() && blue(pixel(32, 40)) == 255;
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &black);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ok = ok && read_target() && blue(pixel(32, 40)) == 0;
    }
    check(ok, "a texture bound again in a later list is the one sampled");
    /* (textures that come and go, more of them than tables are kept: each draw samples its own) */
    ok = 1;
    for (int i = 0; i < 640 && ok; ++i) {
      ID3D11ShaderResourceView *view = one_texel_view((i & 1) ? 0xFFFFFFFFu : 0xFF000000u);
      if (!view) { ok = 0; break; }
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      if (i % 40 == 39 || i % 40 == 0) ok = read_target() && blue(pixel(32, 40)) == ((i & 1) ? 255 : 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      ID3D11ShaderResourceView_Release(view);
    }
    check(ok, "640 textures made, drawn with and released: each draw samples its own");
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &white);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    check(read_target() && blue(pixel(32, 40)) == 255, "... and the first texture is still itself afterwards");
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  }
  if (vertices) ID3D11Buffer_Release(vertices);
  if (white) ID3D11ShaderResourceView_Release(white);
  if (black) ID3D11ShaderResourceView_Release(black);
  if (sampler) ID3D11SamplerState_Release(sampler);
}

static void test_deferred(void) {
  ID3D11DeviceContext *deferred = NULL;
  HRESULT hr = ID3D11Device_CreateDeferredContext(g_device, 0, &deferred);
  check(SUCCEEDED(hr) && deferred && ID3D11DeviceContext_GetType(deferred) == D3D11_DEVICE_CONTEXT_DEFERRED && ID3D11DeviceContext_GetType(g_context) == D3D11_DEVICE_CONTEXT_IMMEDIATE,
        "CreateDeferredContext: a deferred context");
  if (!deferred) return;
  ID3D11CommandList *list = NULL;
  check(ID3D11DeviceContext_FinishCommandList(g_context, FALSE, &list) == DXGI_ERROR_INVALID_CALL && !list, "the immediate context has no command list to finish");
  ID3D11Buffer *matrix = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, NULL, 64);
  ID3D11Buffer *vertices = triangle(0.5f, 0, 0, 1);
  ID3D11Query *occlusion = NULL;
  const D3D11_QUERY_DESC occlusion_desc = {D3D11_QUERY_OCCLUSION, 0};
  ID3D11Device_CreateQuery(g_device, &occlusion_desc, &occlusion);
  /* recorded: the bindings, a Map of the matrix (half the size), a clear and a draw counted by a query */
  D3D11_VIEWPORT viewport = {0, 0, SIZE, SIZE, 0, 1};
  const UINT stride = sizeof(VertexF), offset = 0;
  ID3D11DeviceContext_OMSetRenderTargets(deferred, 1, &g_target_view, NULL);
  ID3D11DeviceContext_RSSetViewports(deferred, 1, &viewport);
  ID3D11DeviceContext_RSSetState(deferred, g_no_cull);
  ID3D11DeviceContext_VSSetShader(deferred, g_vs, NULL, 0);
  ID3D11DeviceContext_VSSetConstantBuffers(deferred, 0, 1, &matrix);
  ID3D11DeviceContext_PSSetShader(deferred, g_ps_color, NULL, 0);
  ID3D11DeviceContext_IASetPrimitiveTopology(deferred, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ID3D11DeviceContext_IASetInputLayout(deferred, g_layout_floats);
  ID3D11DeviceContext_IASetVertexBuffers(deferred, 0, 1, &vertices, &stride, &offset);
  D3D11_MAPPED_SUBRESOURCE mapped;
  const float half[16] = {0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  check(ID3D11DeviceContext_Map(deferred, (ID3D11Resource *)matrix, 0, D3D11_MAP_WRITE, 0, &mapped) == E_INVALIDARG, "a deferred context maps for WRITE_DISCARD and WRITE_NO_OVERWRITE only");
  hr = ID3D11DeviceContext_Map(deferred, (ID3D11Resource *)matrix, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (SUCCEEDED(hr)) { memcpy(mapped.pData, half, sizeof half); ID3D11DeviceContext_Unmap(deferred, (ID3D11Resource *)matrix, 0); }
  const float red[4] = {1, 0, 0, 1};
  ID3D11DeviceContext_ClearRenderTargetView(deferred, g_target_view, red);
  if (occlusion) ID3D11DeviceContext_Begin(deferred, (ID3D11Asynchronous *)occlusion);
  ID3D11DeviceContext_Draw(deferred, 3, 0);
  if (occlusion) ID3D11DeviceContext_End(deferred, (ID3D11Asynchronous *)occlusion);
  UINT64 samples = 0;
  check(SUCCEEDED(hr) && ID3D11DeviceContext_GetData(deferred, (ID3D11Asynchronous *)occlusion, &samples, sizeof samples, 0) == DXGI_ERROR_INVALID_CALL,
        "Map with WRITE_DISCARD on the deferred context; it answers no queries");
  hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list);
  check(SUCCEEDED(hr) && list && ID3D11CommandList_GetContextFlags(list) == 0, "FinishCommandList");
  ID3D11RenderTargetView *bound = (ID3D11RenderTargetView *)1;
  ID3D11DeviceContext_OMGetRenderTargets(deferred, 1, &bound, NULL);
  check(bound == NULL, "... after which the deferred context's bindings are the default ones (RestoreDeferredContextState FALSE)");
  if (!list) { ID3D11DeviceContext_Release(deferred); return; }

  /* nothing happened yet: the immediate context runs the list */
  begin(NULL);
  clear(0, 0, 0);
  read_target();
  check(pixel(1, 1) == 0xFF000000u, "nothing recorded has run before ExecuteCommandList");
  ID3D11DeviceContext_ExecuteCommandList(g_context, list, FALSE);
  read_target();
  if (!(pixel(1, 1) == 0xFFFF0000u && pixel(32, 32) == 0xFF0000FFu && pixel(32, 12) == 0xFFFF0000u))
    printf("d3d11test: (after the list: corner %08x, middle %08x, above %08x)\n", (unsigned)pixel(1, 1), (unsigned)pixel(32, 32), (unsigned)pixel(32, 12));
  check(pixel(1, 1) == 0xFFFF0000u && pixel(32, 32) == 0xFF0000FFu && pixel(32, 12) == 0xFFFF0000u, "ExecuteCommandList: the clear, and the draw with the matrix the deferred Map wrote");
  samples = 0;
  HRESULT answered = S_FALSE;      /* (S_FALSE until the device has counted, as on Windows) */
  while (occlusion && (answered = ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)occlusion, &samples, sizeof samples, 0)) == S_FALSE) {}
  check(occlusion && answered == S_OK && samples > 100 && samples < 1000,
        "a query begun and ended in the list is answered on the immediate context");
  bound = (ID3D11RenderTargetView *)1;
  ID3D11DeviceContext_OMGetRenderTargets(g_context, 1, &bound, NULL);
  check(bound == NULL, "after ExecuteCommandList(FALSE) the immediate context's bindings are cleared");

  /* again, keeping the immediate context's bindings */
  begin(NULL);
  clear(0, 0, 0);
  ID3D11DeviceContext_ExecuteCommandList(g_context, list, TRUE);
  read_target();
  bound = NULL;
  ID3D11DeviceContext_OMGetRenderTargets(g_context, 1, &bound, NULL);
  check(pixel(32, 32) == 0xFF0000FFu && bound == g_target_view, "a list runs again; ExecuteCommandList(TRUE) keeps the immediate context's bindings");
  if (bound) ID3D11RenderTargetView_Release(bound);

  /* a list recorded into another deferred context's list */
  ID3D11DeviceContext_ExecuteCommandList(deferred, list, FALSE);
  ID3D11CommandList *outer = NULL;
  ID3D11DeviceContext_FinishCommandList(deferred, TRUE, &outer);
  clear(0, 1, 0);
  if (outer) ID3D11DeviceContext_ExecuteCommandList(g_context, outer, FALSE);
  read_target();
  check(outer && pixel(1, 1) == 0xFFFF0000u && pixel(32, 32) == 0xFF0000FFu, "ExecuteCommandList on a deferred context: a list inside a list");
  if (outer) ID3D11CommandList_Release(outer);

  ID3D11CommandList_Release(list);
  if (occlusion) ID3D11Query_Release(occlusion);
  ID3D11Buffer_Release(vertices);
  ID3D11Buffer_Release(matrix);
  ULONG left = ID3D11DeviceContext_Release(deferred);
  check(left == 0, "the deferred context goes with its last reference");
}

/* ---- Direct3D 11.1 ------------------------------------------------------------------------------------------------------------------------------------------- */

static void test_d3d11_1(void) {
  ID3D11Device1 *device1 = NULL;
  ID3D11DeviceContext1 *context1 = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_ID3D11Device1, (void **)&device1);
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext1, (void **)&context1);
  check(device1 && context1, "the device is an ID3D11Device1, its context an ID3D11DeviceContext1");
  if (!device1 || !context1) return;
  /* a constant buffer of two matrices, the second 256 bytes in: VSSetConstantBuffers1 binds the window of the second */
  float two[128];
  memset(two, 0, sizeof two);
  const float full[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, small[16] = {0.25f, 0, 0, 0, 0, 0.25f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  memcpy(two, full, sizeof full);
  memcpy(two + 64, small, sizeof small);
  ID3D11Buffer *matrices = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, two, sizeof two);
  ID3D11Buffer *vertices = triangle(0.5f, 0, 1, 0);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  const UINT first = 16, number = 16;
  ID3D11DeviceContext1_VSSetConstantBuffers1(context1, 0, 1, &matrices, &first, &number);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  int greens = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) greens += g_pixels[i] == 0xFF00FF00u;
  UINT got_first = 0, got_number = 0;
  ID3D11Buffer *got = NULL;
  ID3D11DeviceContext1_VSGetConstantBuffers1(context1, 0, 1, &got, &got_first, &got_number);
  check(matrices && greens > 20 && greens < 200 && got == matrices && got_first == 16 && got_number == 16, "VSSetConstantBuffers1: the window of the buffer the shader reads (and the getter)");
  if (got) ID3D11Buffer_Release(got);

  /* ClearView of a rectangle */
  const float blue[4] = {0, 0, 1, 1};
  const D3D11_RECT rect = {4, 4, 12, 12};
  ID3D11DeviceContext1_ClearView(context1, (ID3D11View *)g_target_view, blue, &rect, 1);
  read_target();
  check(pixel(6, 6) == 0xFF0000FFu && pixel(13, 13) == 0xFF000000u && pixel(3, 3) == 0xFF000000u, "ClearView of a rectangle of the target");

  /* the same description, the same object */
  D3D11_BLEND_DESC bd;
  memset(&bd, 0, sizeof bd);
  bd.RenderTarget[0].BlendEnable = TRUE;
  bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
  bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  ID3D11BlendState *b1 = NULL, *b2 = NULL;
  ID3D11Device_CreateBlendState(g_device, &bd, &b1);
  ID3D11Device_CreateBlendState(g_device, &bd, &b2);
  D3D11_BLEND_DESC back;
  if (b1) ID3D11BlendState_GetDesc(b1, &back);
  check(b1 && b1 == b2 && back.RenderTarget[3].BlendEnable == TRUE && back.RenderTarget[3].SrcBlend == D3D11_BLEND_SRC_ALPHA,
        "CreateBlendState: the same object for the same description (each target as the first without IndependentBlendEnable)");
  if (b1) ID3D11BlendState_Release(b1);
  if (b2) ID3D11BlendState_Release(b2);

  /* a context state object: swapped in, the bindings are the default ones; swapped back, they return */
  ID3DDeviceContextState *state = NULL, *previous = NULL;
  const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  D3D_FEATURE_LEVEL chosen = 0;
  HRESULT hr = ID3D11Device1_CreateDeviceContextState(device1, 0, &level, 1, D3D11_SDK_VERSION, &IID_ID3D11Device1, &chosen, &state);
  check(SUCCEEDED(hr) && state && chosen == D3D_FEATURE_LEVEL_11_0, "CreateDeviceContextState");
  if (state) {
    ID3D11DeviceContext1_SwapDeviceContextState(context1, state, &previous);
    ID3D11RenderTargetView *bound = (ID3D11RenderTargetView *)1;
    ID3D11DeviceContext_OMGetRenderTargets(g_context, 1, &bound, NULL);
    check(previous && bound == NULL, "SwapDeviceContextState: the new state's bindings (none)");
    ID3D11DeviceContext1_SwapDeviceContextState(context1, previous, NULL);
    bound = NULL;
    ID3D11DeviceContext_OMGetRenderTargets(g_context, 1, &bound, NULL);
    check(bound == g_target_view, "... and the old ones back");
    if (bound) ID3D11RenderTargetView_Release(bound);
    if (previous) ID3DDeviceContextState_Release(previous);
    ID3DDeviceContextState_Release(state);
  }
  if (matrices) ID3D11Buffer_Release(matrices);
  ID3D11Buffer_Release(vertices);
  ID3D11DeviceContext1_Release(context1);
  ID3D11Device1_Release(device1);
}

/* ---- feature level 11_1 and the levels above it -------------------------------------------------------------------------------------------------------------------- */

/* The adapter the device is on: the CPU renderer (feature level 11_1 here), Venus (the host's Vulkan: rasterizer ordered views) or virgl. */
static void adapter_kind(int *software, int *venus) {
  *software = *venus = 0;
  IDXGIDevice *dxgi = NULL;
  if (FAILED(ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice, (void **)&dxgi)) || !dxgi) return;
  IDXGIAdapter *adapter = NULL;
  if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) && adapter) {
    IDXGIAdapter1 *a1 = NULL;
    DXGI_ADAPTER_DESC1 ad;
    memset(&ad, 0, sizeof ad);
    if (SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&a1)) && a1) {
      IDXGIAdapter1_GetDesc1(a1, &ad);
      IDXGIAdapter1_Release(a1);
    }
    *software = (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    *venus = wcsstr(ad.Description, L"Venus") != NULL;
    IDXGIAdapter_Release(adapter);
  }
  IDXGIDevice_Release(dxgi);
}
/* A triangle in a corner of pixel (px, py) of a 16 x 16 viewport: (px, py), (px + 0.45, py), (px, py + 0.45) - none of the pixel's standard 1, 2, 4 or 8 sample positions
 * is in it, the sixteen-sample pattern's (-4, -6) is. */
static void corner_vertices(VertexF *v, float px, float py) {
  const float xs[3] = {px, px + 0.45f, px}, ys[3] = {py, py, py + 0.45f};
  for (UINT k = 0; k < 3; ++k) {
    const VertexF one = {xs[k] / 8 - 1, 1 - ys[k] / 8, 0.5f, 1, 1, 1, 1};
    v[k] = one;
  }
}
/* Feature level 11_1 (on the CPU renderer; 11_0 elsewhere): the levels D3D11CreateDevice makes, D3D11_FEATURE_D3D11_OPTIONS and OPTIONS2, ForcedSampleCount (UAV-only rendering
 * with 16 samples), the 64 unordered access slots and unordered access views in a vertex shader, rasterizer ordered views (where the adapter has them), parts of constant buffers
 * (UpdateSubresource1) and overlapping copies within a subresource (CopySubresourceRegion1). */
static void test_feature_level_11_1(void) {
  int software = 0, venus = 0;
  adapter_kind(&software, &venus);
  const D3D_FEATURE_LEVEL top = software ? D3D_FEATURE_LEVEL_11_1 : D3D_FEATURE_LEVEL_11_0;
  const int at_11_1 = ID3D11Device_GetFeatureLevel(g_device) >= D3D_FEATURE_LEVEL_11_1;
  check(ID3D11Device_GetFeatureLevel(g_device) == top, "the device asked for at 11_1 and 11_0 is at the adapter's level (11_1 on the CPU renderer, 11_0 on virgl and Venus)");

  /* (creation: the first level asked for that the adapter has; 12_x are above every adapter here; a value that is no level is E_INVALIDARG; no levels: 11_0 down, never 11_1) */
  {
    D3D_FEATURE_LEVEL got = 0;
    const D3D_FEATURE_LEVEL high[3] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1};
    const HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, high, 3, D3D11_SDK_VERSION, NULL, &got, NULL);
    check(software ? hr == S_FALSE && got == D3D_FEATURE_LEVEL_11_1 : hr == DXGI_ERROR_UNSUPPORTED, "D3D11CreateDevice of 12_1, 12_0 and 11_1: 11_1 where the adapter has it");
    const D3D_FEATURE_LEVEL twelve[2] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_11_0};
    got = 0;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, twelve, 2, D3D11_SDK_VERSION, NULL, &got, NULL) == S_FALSE && got == D3D_FEATURE_LEVEL_11_0, "12_1 or 11_0: 11_0");
    const D3D_FEATURE_LEVEL bogus[2] = {(D3D_FEATURE_LEVEL)0xb200, D3D_FEATURE_LEVEL_11_0};
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, bogus, 2, D3D11_SDK_VERSION, NULL, &got, NULL) == E_INVALIDARG, "a value that names no feature level: E_INVALIDARG");
    got = 0;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, NULL, &got, NULL) == S_FALSE && got == D3D_FEATURE_LEVEL_11_0,
          "no levels asked for: 11_0 (Windows' list has no 11_1)");
  }

  /* (OPTIONS: everything but msad4 and doubles at 11_1; the forced sample count below it is not there. OPTIONS2: rasterizer ordered views on the CPU renderer and Venus) */
  D3D11_FEATURE_DATA_D3D11_OPTIONS o;
  memset(&o, 0, sizeof o);
  check(SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o)), "D3D11_FEATURE_D3D11_OPTIONS");
  check(o.DiscardAPIsSeenByDriver && o.FlagsForUpdateAndCopySeenByDriver && o.ClearView && o.CopyWithOverlap && o.ConstantBufferPartialUpdate && o.ConstantBufferOffsetting &&
            o.MapNoOverwriteOnDynamicConstantBuffer && o.MapNoOverwriteOnDynamicBufferSRV && o.ExtendedResourceSharing,
        "Direct3D 11.1's options: Discard, copy and update flags, ClearView, overlapping copies, constant buffer parts and windows, NO_OVERWRITE maps, extended sharing");
  check(o.UAVOnlyRenderingForcedSampleCount == at_11_1 && o.MultisampleRTVWithForcedSampleCountOne == at_11_1 && (!at_11_1 || o.OutputMergerLogicOp),
        "the forced sample count and logic operations from feature level 11_1");
  D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2;
  memset(&o2, 0, sizeof o2);
  check(SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2)) && o2.ROVsSupported == (software || venus),
        "ROVsSupported: the CPU renderer and Venus");
  printf("d3d11test: feature level %#x, ROVs %d, typed UAV loads of the additional formats %d\n", (unsigned)ID3D11Device_GetFeatureLevel(g_device), (int)o2.ROVsSupported,
         (int)o2.TypedUAVLoadAdditionalFormats);

  /* ForcedSampleCount: 0, 1, 2, 4, 8 and 16 at 11_1, none below */
  ID3D11Device1 *device1 = NULL;
  ID3D11DeviceContext1 *context1 = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_ID3D11Device1, (void **)&device1);
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext1, (void **)&context1);
  if (!device1 || !context1) { check(0, "ID3D11Device1 and ID3D11DeviceContext1"); return; }
  D3D11_RASTERIZER_DESC1 rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE, 16};
  ID3D11RasterizerState1 *forced = NULL, *bad = NULL;
  const HRESULT forced_made = ID3D11Device1_CreateRasterizerState1(device1, &rd, &forced);
  check(at_11_1 ? SUCCEEDED(forced_made) && forced : forced_made == E_INVALIDARG && !forced, "CreateRasterizerState1 with ForcedSampleCount 16: at feature level 11_1");
  rd.ForcedSampleCount = 3;
  check(ID3D11Device1_CreateRasterizerState1(device1, &rd, &bad) == E_INVALIDARG && !bad, "ForcedSampleCount 3: E_INVALIDARG");

  /* UAV-only rendering with 16 samples: corner triangles of pixels 2 and 5 of a 16 x 16 viewport without and with the forced count - pixel 5 alone is shaded */
  if (forced) {
    ID3D11Buffer *hits = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 256 * 4);
    ID3D11UnorderedAccessView *view = buffer_uav(hits, DXGI_FORMAT_R32_UINT, 0, 256, 0);
    ID3D11PixelShader *ps = NULL;
    ID3D11Device_CreatePixelShader(g_device, dx_ps_uav_only_dxbc, sizeof dx_ps_uav_only_dxbc, NULL, &ps);
    VertexF v[6];
    corner_vertices(v, 2, 0);
    corner_vertices(v + 3, 5, 0);
    ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
    if (hits && view && ps && vertices) {
      const UINT zero[4] = {0, 0, 0, 0};
      ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, view, zero);
      begin(NULL);
      D3D11_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
      ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 0, NULL, NULL, 0, 1, &view, NULL);
      ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
      ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
      bind_floats(vertices);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      ID3D11DeviceContext_RSSetState(g_context, (ID3D11RasterizerState *)forced);
      ID3D11DeviceContext_Draw(g_context, 3, 3);
      UINT h[256];
      int ok = read_buffer(hits, h, sizeof h), wrong = 0;
      for (UINT i = 0; ok && i < 256; ++i)
        if (h[i] != (i == 5) && !wrong++) printf("d3d11test: (forced sample count: element %u = %u)\n", i, h[i]);
      check(ok && wrong == 0, "UAV-only rendering with ForcedSampleCount 16: a pixel the triangle covers only at one of the sixteen samples is shaded once");
      ID3D11UnorderedAccessView *none = NULL;
      ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 1, &none, NULL);
      ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
    } else {
      check(0, "the UAV-only scene of the forced sample count");
    }
    if (vertices) ID3D11Buffer_Release(vertices);
    if (ps) ID3D11PixelShader_Release(ps);
    if (view) ID3D11UnorderedAccessView_Release(view);
    if (hits) ID3D11Buffer_Release(hits);
    ID3D11RasterizerState1_Release(forced);
  }

  /* the 64 slots: u40 and u63 of a compute shader (refused at 11_0, as is a vertex shader with unordered access views) */
  {
    ID3D11ComputeShader *cs = NULL;
    const HRESULT cs_made = ID3D11Device_CreateComputeShader(g_device, dx_cs_uav63_dxbc, sizeof dx_cs_uav63_dxbc, NULL, &cs);
    ID3D11VertexShader *vs = NULL;
    const HRESULT vs_made = ID3D11Device_CreateVertexShader(g_device, dx_vs_uav_dxbc, sizeof dx_vs_uav_dxbc, NULL, &vs);
    check(at_11_1 ? SUCCEEDED(cs_made) && SUCCEEDED(vs_made) : cs_made == E_INVALIDARG && vs_made == E_INVALIDARG,
          "a shader of u63, and a vertex shader with unordered access views: from feature level 11_1");
    if (cs) {
      ID3D11Buffer *high_slots = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 16), *mid_slots = make_buffer(D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, NULL, 16);
      ID3D11UnorderedAccessView *fv = buffer_uav(high_slots, DXGI_FORMAT_R32_UINT, 0, 4, 0), *mv = buffer_uav(mid_slots, DXGI_FORMAT_R32_UINT, 0, 4, 0);
      UINT a[4] = {0}, b[4] = {0};
      if (fv && mv) {
        ID3D11DeviceContext_CSSetShader(g_context, cs, NULL, 0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 63, 1, &fv, NULL);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 40, 1, &mv, NULL);
        ID3D11UnorderedAccessView *got = NULL;
        ID3D11DeviceContext_CSGetUnorderedAccessViews(g_context, 63, 1, &got);
        check(got == fv, "CSGetUnorderedAccessViews of u63");
        if (got) ID3D11UnorderedAccessView_Release(got);
        ID3D11DeviceContext_Dispatch(g_context, 1, 1, 1);
        read_buffer(high_slots, a, sizeof a);
        read_buffer(mid_slots, b, sizeof b);
        ID3D11UnorderedAccessView *none[1] = {NULL};
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 63, 1, none, NULL);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 40, 1, none, NULL);
        ID3D11DeviceContext_CSSetShader(g_context, NULL, NULL, 0);
      }
      check(a[0] == 0x63 && a[3] == 0x66 && b[0] == 0x40 && b[3] == 0x43, "a compute shader writes u40 and u63");
      if (fv) ID3D11UnorderedAccessView_Release(fv);
      if (mv) ID3D11UnorderedAccessView_Release(mv);
      if (high_slots) ID3D11Buffer_Release(high_slots);
      if (mid_slots) ID3D11Buffer_Release(mid_slots);
      ID3D11ComputeShader_Release(cs);
    }
    if (vs) ID3D11VertexShader_Release(vs);
  }

  /* rasterizer ordered views: three triangles over a 4 x 4 viewport, each putting SV_PrimitiveID + 1 into the pixel's word after the earlier ones' (u1 a texture, u2 a buffer) */
  {
    ID3D11PixelShader *ps = NULL;
    const HRESULT made = ID3D11Device_CreatePixelShader(g_device, dx_ps_rov_dxbc, sizeof dx_ps_rov_dxbc, NULL, &ps);
    check(o2.ROVsSupported ? SUCCEEDED(made) && ps : made == E_INVALIDARG && !ps, "a pixel shader of rasterizer ordered views: where the device has them");
    if (ps) {
      D3D11_TEXTURE2D_DESC td = {4, 4, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0};
      ID3D11Texture2D *order = NULL;
      ID3D11Device_CreateTexture2D(g_device, &td, NULL, &order);
      ID3D11UnorderedAccessView *views[2] = {NULL, NULL};
      if (order) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)order, NULL, &views[0]);
      D3D11_BUFFER_DESC bd = {64, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
      ID3D11Buffer *words = NULL;
      ID3D11Device_CreateBuffer(g_device, &bd, NULL, &words);
      views[1] = buffer_uav(words, DXGI_FORMAT_R32_TYPELESS, 0, 16, D3D11_BUFFER_UAV_FLAG_RAW);
      const VertexF v[9] = {{-1, -1, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}, {-1, -1, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1},
                            {-1, 3, 0.5f, 1, 1, 1, 1}, {-1, -1, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}};
      ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
      UINT got[16] = {0}, in_buffer[16] = {0};
      if (views[0] && views[1] && vertices) {
        const UINT zero[4] = {0, 0, 0, 0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[0], zero);
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[1], zero);
        begin(NULL);
        D3D11_VIEWPORT viewport = {0, 0, 4, 4, 0, 1};
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 2, views, NULL);
        ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
        ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
        bind_floats(vertices);
        ID3D11DeviceContext_Draw(g_context, 9, 0);
        ID3D11UnorderedAccessView *none[2] = {NULL, NULL};
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 2, none, NULL);
        ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
        read_buffer(words, in_buffer, sizeof in_buffer);
        D3D11_TEXTURE2D_DESC sd = td;
        sd.Usage = D3D11_USAGE_STAGING, sd.BindFlags = 0, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *staging = NULL;
        ID3D11Device_CreateTexture2D(g_device, &sd, NULL, &staging);
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (staging) {
          ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)order);
          if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
            for (UINT y = 0; y < 4; ++y) memcpy(got + 4 * y, (const BYTE *)mapped.pData + (SIZE_T)y * mapped.RowPitch, 16);
            ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
          }
          ID3D11Texture2D_Release(staging);
        }
      }
      int wrong = 0;
      for (UINT i = 0; i < 16; ++i)
        if ((got[i] != 0x123 || in_buffer[i] != 0x123) && !wrong++) printf("d3d11test: (rasterizer ordered view: pixel %u texture %#x buffer %#x)\n", i, got[i], in_buffer[i]);
      check(wrong == 0, "rasterizer ordered views: each primitive's accesses at a pixel after the earlier ones' (0x123 everywhere)");
      if (vertices) ID3D11Buffer_Release(vertices);
      for (UINT k = 0; k < 2; ++k) if (views[k]) ID3D11UnorderedAccessView_Release(views[k]);
      if (words) ID3D11Buffer_Release(words);
      if (order) ID3D11Texture2D_Release(order);
      ID3D11PixelShader_Release(ps);
    }
  }

  /* parts of a constant buffer (UpdateSubresource1 with a box of whole constants; one that is not is dropped), and an overlapping copy within one texture */
  {
    BYTE initial[64];
    for (UINT i = 0; i < 64; ++i) initial[i] = (BYTE)i;
    ID3D11Buffer *cb = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, initial, 64);
    BYTE part[16], back[64];
    memset(part, 0xAB, sizeof part);
    const D3D11_BOX whole_constant = {16, 0, 0, 32, 1, 1}, ragged = {36, 0, 0, 40, 1, 1};
    if (cb) {
      ID3D11DeviceContext1_UpdateSubresource1(context1, (ID3D11Resource *)cb, 0, &whole_constant, part, 0, 0, 0);
      ID3D11DeviceContext1_UpdateSubresource1(context1, (ID3D11Resource *)cb, 0, &ragged, part, 0, 0, 0);
    }
    int ok = cb && read_buffer(cb, back, sizeof back);
    for (UINT i = 0; ok && i < 64; ++i) ok = back[i] == (i >= 16 && i < 32 ? 0xAB : i);
    check(ok, "UpdateSubresource1 of a constant buffer: a box of whole constants is written, one that is not is dropped");
    if (cb) ID3D11Buffer_Release(cb);
    UINT32 row[8];
    for (UINT i = 0; i < 8; ++i) row[i] = 0xFF000000u | i;
    D3D11_TEXTURE2D_DESC td = {8, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA data = {row, sizeof row, 0};
    ID3D11Texture2D *t = NULL, *staging = NULL;
    ID3D11Device_CreateTexture2D(g_device, &td, &data, &t);
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_device, &td, NULL, &staging);
    UINT32 out[8] = {0};
    if (t && staging) {
      const D3D11_BOX box = {0, 0, 0, 6, 1, 1};
      ID3D11DeviceContext1_CopySubresourceRegion1(context1, (ID3D11Resource *)t, 0, 2, 0, 0, (ID3D11Resource *)t, 0, &box, 0);
      ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)t);
      D3D11_MAPPED_SUBRESOURCE mapped;
      if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
        memcpy(out, mapped.pData, sizeof out);
        ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
      }
    }
    int same = 1;
    static const UINT want[8] = {0, 1, 0, 1, 2, 3, 4, 5};
    for (UINT i = 0; i < 8; ++i) same = same && out[i] == (0xFF000000u | want[i]);
    check(same, "CopySubresourceRegion1 within one subresource, the regions overlapping: what was there is copied (CopyWithOverlap)");
    if (t) ID3D11Texture2D_Release(t);
    if (staging) ID3D11Texture2D_Release(staging);
  }
  ID3D11DeviceContext1_Release(context1);
  ID3D11Device1_Release(device1);
}

/* ---- one-dimensional textures ---------------------------------------------------------------------------------------------------------------------------- */

static void test_texture1d(void) {
  const UINT32 texels[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu};      /* (R8G8B8A8: red, green, blue, white) */
  D3D11_TEXTURE1D_DESC desc = {4, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA initial = {texels, 16, 0};
  ID3D11Texture1D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL;
  ID3D11PixelShader *ps = NULL, *ps_array = NULL;
  HRESULT hr = ID3D11Device_CreateTexture1D(g_device, &desc, &initial, &texture);
  D3D11_RESOURCE_DIMENSION type = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  D3D11_TEXTURE1D_DESC back;
  memset(&back, 0, sizeof back);
  if (texture) { ID3D11Texture1D_GetType(texture, &type); ID3D11Texture1D_GetDesc(texture, &back); }
  check(SUCCEEDED(hr) && type == D3D11_RESOURCE_DIMENSION_TEXTURE1D && back.Width == 4 && back.ArraySize == 1, "CreateTexture1D: its type and description");
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  D3D11_SHADER_RESOURCE_VIEW_DESC vd;
  memset(&vd, 0, sizeof vd);
  if (view) ID3D11ShaderResourceView_GetDesc(view, &vd);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_tex1d_dxbc, sizeof dx_ps_tex1d_dxbc, NULL, &ps);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_tex1darray_dxbc, sizeof dx_ps_tex1darray_dxbc, NULL, &ps_array);
  check(SUCCEEDED(hr) && vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE1D, "a view of it (TEXTURE1D), and pixel shaders of a Texture1D and a Texture1DArray");
  if (FAILED(hr)) return;
  ID3D11SamplerState *sampler = point_sampler();
  /* (the colour (0.3125, 0.25, 1) makes the coordinate 0.625: texel 2, blue) */
  ID3D11Buffer *vertices = triangle(0.5f, 0.3125f, 0.25f, 1.0f);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  const UINT32 p = pixel(32, 32);
  if (!(blue(p) > 250 && red(p) > 120 && red(p) < 136 && green(p) > 120 && green(p) < 136 && (p >> 24) > 120 && (p >> 24) < 136)) printf("d3d11test: (1D: %08x)\n", (unsigned)p);
  check(blue(p) > 250 && red(p) > 120 && red(p) < 136 && green(p) > 120 && green(p) < 136, "a Texture1D sampled (blue) and loaded at texel 3 (white), half each");
  check((p >> 24) > 120 && (p >> 24) < 136, "... and its GetDimensions: 4 texels wide");

  /* an array of two: the second layer green */
  UINT32 layers[8];
  for (int i = 0; i < 8; ++i) layers[i] = i < 4 ? 0xFF0000FFu : 0xFF00FF00u;
  D3D11_TEXTURE1D_DESC array_desc = {4, 1, 2, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA array_initial[2] = {{layers, 16, 0}, {layers + 4, 16, 0}};
  ID3D11Texture1D *array = NULL;
  ID3D11ShaderResourceView *array_view = NULL;
  ID3D11Device_CreateTexture1D(g_device, &array_desc, array_initial, &array);
  if (array) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, NULL, &array_view);
  memset(&vd, 0, sizeof vd);
  if (array_view) ID3D11ShaderResourceView_GetDesc(array_view, &vd);
  clear(0, 0, 0);
  ID3D11DeviceContext_PSSetShader(g_context, ps_array, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &array_view);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  const UINT32 q = pixel(32, 32);
  if (!(green(q) > 250 && red(q) < 5 && (q >> 24) > 120 && (q >> 24) < 136)) printf("d3d11test: (1D array: %08x)\n", (unsigned)q);
  check(array_view && vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE1DARRAY && vd.Texture1DArray.ArraySize == 2 && green(q) > 250 && red(q) < 5 && (q >> 24) > 120 && (q >> 24) < 136,
        "a Texture1DArray of two sampled at layer 1, and its GetDimensions (two layers)");
  ID3D11ShaderResourceView *no_view = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &no_view);
  if (array_view) ID3D11ShaderResourceView_Release(array_view);
  if (array) ID3D11Texture1D_Release(array);
  ID3D11Buffer_Release(vertices);
  if (sampler) ID3D11SamplerState_Release(sampler);
  ID3D11PixelShader_Release(ps_array);
  ID3D11PixelShader_Release(ps);
  ID3D11ShaderResourceView_Release(view);
  ID3D11Texture1D_Release(texture);
}

/* ---- formats the kernel keeps in a wider one ---------------------------------------------------------------------------------------------------------------- */

/* A 4 x 4 render target of `format` cleared to (0.5, 0.25, 1, 1): the bytes of its first texel, read back through a staging texture of the same format. */
static int cleared_texel(DXGI_FORMAT format, BYTE out[16], UINT *bytes) {
  D3D11_TEXTURE2D_DESC desc = {4, 4, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_TEXTURE2D_DESC staging_desc = {4, 4, 1, 1, format, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  ID3D11Texture2D *texture = NULL, *staging = NULL;
  ID3D11RenderTargetView *view = NULL;
  int ok = 0;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &texture)) && SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &staging_desc, NULL, &staging)) &&
      SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)texture, NULL, &view))) {
    const float colour[4] = {0.5f, 0.25f, 1.0f, 1.0f};
    ID3D11DeviceContext_ClearRenderTargetView(g_context, view, colour);
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) {
      *bytes = mapped.RowPitch / 4;
      memcpy(out, mapped.pData, *bytes <= 16 ? *bytes : 16);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
      ok = 1;
    }
  }
  if (view) ID3D11RenderTargetView_Release(view);
  if (staging) ID3D11Texture2D_Release(staging);
  if (texture) ID3D11Texture2D_Release(texture);
  return ok;
}
static void test_formats(void) {
  BYTE t[16];
  UINT bytes = 0;
  UINT32 w = 0;
  UINT16 h[2] = {0, 0};
  memset(t, 0, sizeof t);
  check(cleared_texel(DXGI_FORMAT_R32_FLOAT, t, &bytes) && bytes == 4 && (memcpy(&w, t, 4), w == 0x3F000000u), "an R32_FLOAT target: cleared, read back (0.5)");
  check(cleared_texel(DXGI_FORMAT_R16G16_FLOAT, t, &bytes) && bytes == 4 && (memcpy(h, t, 4), h[0] == 0x3800 && h[1] == 0x3400), "an R16G16_FLOAT target (0.5, 0.25 as halves)");
  check(cleared_texel(DXGI_FORMAT_R11G11B10_FLOAT, t, &bytes) && bytes == 4 && (memcpy(&w, t, 4), w == 0x781A0380u), "an R11G11B10_FLOAT target (packed 0.5, 0.25, 1)");
  check(cleared_texel(DXGI_FORMAT_R16_UNORM, t, &bytes) && bytes == 2 && (memcpy(h, t, 2), h[0] >= 32767 && h[0] <= 32768), "an R16_UNORM target");
  check(cleared_texel(DXGI_FORMAT_R8G8B8A8_SNORM, t, &bytes) && bytes == 4 && t[0] == 64 && t[1] == 32 && t[2] == 127 && t[3] == 127, "an R8G8B8A8_SNORM target (kept in 16 bits)");
  check(cleared_texel(DXGI_FORMAT_B5G6R5_UNORM, t, &bytes) && bytes == 2 && (memcpy(h, t, 2), h[0] == 0x821F), "a B5G6R5_UNORM target (kept as BGRA8)");
  if (h[0] != 0x821F) printf("d3d11test: (B5G6R5: %04x)\n", h[0]);

  /* an R32_FLOAT texture written, sampled and read back */
  const float values[4] = {0.75f, 0.25f, 0.5f, 1.0f};
  D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA initial = {values, 8, 0};
  ID3D11Texture2D *texture = NULL;
  ID3D11ShaderResourceView *view = NULL;
  ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &texture);
  if (texture) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  ID3D11SamplerState *sampler = point_sampler();
  ID3D11Buffer *vertices = triangle(0.5f, 0.1f, 0.1f, 1.0f);      /* (ps_tex: the texel at twice the colour's red and green, (0.2, 0.2): the first; times the colour) */
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  const UINT32 p = pixel(32, 32);
  /* (0.75 times 0.1 in red; green and blue 0 (the format has no green or blue); alpha 1) */
  check(view && red(p) >= 17 && red(p) <= 21 && green(p) == 0 && blue(p) == 0, "an R32_FLOAT texture sampled: red as written, green and blue 0");
  if (!(red(p) >= 17 && red(p) <= 21 && green(p) == 0 && blue(p) == 0)) printf("d3d11test: (R32_FLOAT sampled: %08x)\n", (unsigned)p);
  D3D11_TEXTURE2D_DESC staging_desc = {2, 2, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  ID3D11Texture2D *staging = NULL;
  ID3D11Device_CreateTexture2D(g_device, &staging_desc, NULL, &staging);
  float back[4] = {0, 0, 0, 0};
  if (staging && texture) {
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) {
      memcpy(back, mapped.pData, 8);
      memcpy(back + 2, (const BYTE *)mapped.pData + mapped.RowPitch, 8);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
    }
  }
  check(memcmp(back, values, sizeof values) == 0, "... and read back as it was written");
  ID3D11ShaderResourceView *no_view = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &no_view);
  if (staging) ID3D11Texture2D_Release(staging);
  ID3D11Buffer_Release(vertices);
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (view) ID3D11ShaderResourceView_Release(view);
  if (texture) ID3D11Texture2D_Release(texture);
  UINT support = 0;
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R16G16_FLOAT, &support);
  check((support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) && (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) && (support & D3D11_FORMAT_SUPPORT_BLENDABLE),
        "CheckFormatSupport of R16G16_FLOAT: a render target, sampled, blended");

  /* The formats kept as they are (Direct3D 12 has each with its own channels): a texture of each written with its own texels and sampled (ps_tex: red times 0.1), where the
   * device says it samples it; R9G9B9E5 is never a render target, the 96-bit formats never unordered access, and a texture 16384 wide can be made where the device has them */
  static const struct { DXGI_FORMAT f; UINT bytes; BYTE texel[8]; float red; } sampled[] = {
      {DXGI_FORMAT_BC4_UNORM, 8, {200, 200, 0, 0, 0, 0, 0, 0}, 200.0f / 255.0f}, {DXGI_FORMAT_R8_SNORM, 1, {64}, 64.0f / 127.0f}, {DXGI_FORMAT_R16_FLOAT, 2, {0x00, 0x3A}, 0.75f},
      {DXGI_FORMAT_B5G6R5_UNORM, 2, {0x00, 0xF8}, 1.0f}, {DXGI_FORMAT_R11G11B10_FLOAT, 4, {0x80, 0x03, 0, 0}, 0.5f}, {DXGI_FORMAT_R32G32_FLOAT, 8, {0, 0, 0x40, 0x3F}, 0.75f},
      {DXGI_FORMAT_BC7_UNORM, 16, {0x40, 0, 0, 0, 0, 0, 0, 0}, 0.0f}};      /* (BC7: made, not drawn - d3d12test reads its texels) */
  for (UINT i = 0; i < sizeof sampled / sizeof sampled[0]; ++i) {
    support = 0;
    ID3D11Device_CheckFormatSupport(g_device, sampled[i].f, &support);
    const int block = sampled[i].f == DXGI_FORMAT_BC4_UNORM || sampled[i].f == DXGI_FORMAT_BC7_UNORM;
    BYTE data[4 * 16];
    memset(data, 0, sizeof data);
    for (UINT k = 0; k < (block ? 1u : 4u); ++k) memcpy(data + k * sampled[i].bytes, sampled[i].texel, sampled[i].bytes < 8 ? sampled[i].bytes : 8);
    D3D11_TEXTURE2D_DESC td = {block ? 4u : 2u, block ? 4u : 2u, 1, 1, sampled[i].f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {data, block ? sampled[i].bytes : 2 * sampled[i].bytes, 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    const HRESULT made = ID3D11Device_CreateTexture2D(g_device, &td, &init, &tex);
    char what[160];
    snprintf(what, sizeof what, "format %u: a texture can be made exactly when CheckFormatSupport says it can be sampled (%08x)", sampled[i].f, support);
    check(SUCCEEDED(made) == ((support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0), what);
    if (tex) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)tex, NULL, &srv);
    if (srv && sampled[i].f != DXGI_FORMAT_BC7_UNORM) {
      ID3D11SamplerState *point = point_sampler();
      ID3D11Buffer *tri = triangle(0.5f, 0.1f, 0.1f, 1.0f);
      begin(NULL);
      clear(0, 0, 0);
      bind_floats(tri);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_tex, NULL, 0);
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &srv);
      ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &point);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      read_target();
      const UINT32 px = pixel(32, 32);
      const int want = (int)(sampled[i].red * 0.1f * 255.0f + 0.5f);
      snprintf(what, sizeof what, "format %u sampled: red %u (about %d), green and blue 0", sampled[i].f, red(px), want);
      check((int)red(px) >= want - 2 && (int)red(px) <= want + 2 && green(px) == 0 && blue(px) == 0, what);
      ID3D11ShaderResourceView *none = NULL;
      ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
      if (tri) ID3D11Buffer_Release(tri);
      if (point) ID3D11SamplerState_Release(point);
    }
    if (srv) ID3D11ShaderResourceView_Release(srv);
    if (tex) ID3D11Texture2D_Release(tex);
  }
  support = 0;
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R9G9B9E5_SHAREDEXP, &support);
  check(!(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET), "R9G9B9E5 is not a render target");
  support = 0;
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R32G32B32_FLOAT, &support);
  check(!(support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) && (support & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER), "R32G32B32_FLOAT: vertices, no unordered access");
  D3D11_TEXTURE2D_DESC wide = {16384, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *big = NULL;
  check(SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &wide, NULL, &big)) && big, "a texture 16384 wide");
  if (big) ID3D11Texture2D_Release(big);
  wide.Width = 16385;
  big = NULL;
  check(FAILED(ID3D11Device_CreateTexture2D(g_device, &wide, NULL, &big)) && !big, "a texture 16385 wide is refused");
  begin(NULL);
}

/* ---- making devices, 11 on 12, the Windows Runtime's face ------------------------------------------------------------------------------------------------ */

static void test_creation_and_interop(void) {
  ID3D11Device *device = (ID3D11Device *)1;
  D3D_FEATURE_LEVEL level = (D3D_FEATURE_LEVEL)1;
  check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, &level, NULL) == E_INVALIDARG && !device && !level,
        "D3D11CreateDevice: no adapter needs a driver type");
  device = (ID3D11Device *)1;
  check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_DEBUG, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL) == DXGI_ERROR_SDK_COMPONENT_MISSING && !device,
        "a debug device needs the SDK's layers, which are not there");
  ID3D11Multithread *mt = NULL;
  ID3DUserDefinedAnnotation *annotation = NULL;
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11Multithread, (void **)&mt);
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3DUserDefinedAnnotation, (void **)&annotation);
  check(mt && !ID3D11Multithread_GetMultithreadProtected(mt) && ID3D11Multithread_SetMultithreadProtected(mt, TRUE) == FALSE && ID3D11Multithread_GetMultithreadProtected(mt),
        "ID3D11Multithread of the immediate context");
  if (mt) { ID3D11Multithread_Enter(mt); ID3D11Multithread_Leave(mt); ID3D11Multithread_SetMultithreadProtected(mt, FALSE); ID3D11Multithread_Release(mt); }
  check(annotation && ID3DUserDefinedAnnotation_BeginEvent(annotation, L"event") == -1 && ID3DUserDefinedAnnotation_EndEvent(annotation) == -1 &&
        ID3DUserDefinedAnnotation_GetStatus(annotation) == FALSE, "ID3DUserDefinedAnnotation: no profiler (BeginEvent and EndEvent answer -1)");
  if (annotation) ID3DUserDefinedAnnotation_Release(annotation);

  /* D3D11CoreCreateDevice */
  typedef HRESULT (WINAPI *CoreCreate)(IDXGIFactory *, IDXGIAdapter *, UINT, const D3D_FEATURE_LEVEL *, UINT, ID3D11Device **);
  CoreCreate core = (CoreCreate)(void (*)(void))GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "D3D11CoreCreateDevice");
  IDXGIFactory *factory = NULL;
  CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory);
  device = NULL;
  check(core && factory && SUCCEEDED(core(factory, NULL, 0, NULL, 0, &device)) && device && ID3D11Device_GetFeatureLevel(device) == D3D_FEATURE_LEVEL_11_0, "D3D11CoreCreateDevice");
  if (device) ID3D11Device_Release(device);
  if (factory) IDXGIFactory_Release(factory);

  /* the Windows Runtime's device and surface */
  typedef HRESULT (WINAPI *FromDevice)(IDXGIDevice *, IUnknown **);
  typedef HRESULT (WINAPI *FromSurface)(IDXGISurface *, IUnknown **);
  FromDevice from_device = (FromDevice)(void (*)(void))GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11DeviceFromDXGIDevice");
  FromSurface from_surface = (FromSurface)(void (*)(void))GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11SurfaceFromDXGISurface");
  static const GUID iid_access = {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};
  static const GUID iid_closable = {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
  typedef struct { const struct { HRESULT (WINAPI *qi)(void *, REFIID, void **); ULONG (WINAPI *add)(void *); ULONG (WINAPI *rel)(void *); HRESULT (WINAPI *get)(void *, REFIID, void **); } *v; } Access;
  typedef struct { const struct { void *qi, *add; ULONG (WINAPI *rel)(void *); void *iids, *name, *trust; HRESULT (WINAPI *close)(void *); } *v; } Closable;
  IDXGIDevice *dxgi = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice, (void **)&dxgi);
  IUnknown *winrt = NULL;
  Access *access = NULL;
  ID3D11Device *back = NULL;
  check(from_device && dxgi && SUCCEEDED(from_device(dxgi, &winrt)) && winrt && SUCCEEDED(IUnknown_QueryInterface(winrt, &iid_access, (void **)&access)) && access &&
        SUCCEEDED(access->v->get(access, &IID_ID3D11Device, (void **)&back)) && back == g_device,
        "CreateDirect3D11DeviceFromDXGIDevice: an IDirect3DDevice whose IDirect3DDxgiInterfaceAccess gives the device back");
  if (back) ID3D11Device_Release(back);
  Closable *closable = NULL;
  if (winrt) IUnknown_QueryInterface(winrt, &iid_closable, (void **)&closable);
  back = NULL;
  check(closable && SUCCEEDED(closable->v->close(closable)) && access && access->v->get(access, &IID_ID3D11Device, (void **)&back) == (HRESULT)0x80000013 && !back,
        "... and once closed (IClosable) it answers RO_E_CLOSED");
  if (closable) closable->v->rel(closable);
  if (access) access->v->rel(access);
  if (winrt) IUnknown_Release(winrt);
  if (dxgi) IDXGIDevice_Release(dxgi);
  IDXGISurface *surface = NULL;
  ID3D11Texture2D_QueryInterface(g_target, &IID_IDXGISurface, (void **)&surface);
  winrt = NULL;
  typedef struct { const struct { void *qi, *add; ULONG (WINAPI *rel)(void *); void *iids, *name, *trust; HRESULT (WINAPI *desc)(void *, INT32 *); } *v; } WinRtSurface;
  INT32 description[5] = {0, 0, 0, 0, 0};
  check(from_surface && surface && SUCCEEDED(from_surface(surface, &winrt)) && winrt && SUCCEEDED(((WinRtSurface *)winrt)->v->desc(winrt, description)) &&
        description[0] == SIZE && description[1] == SIZE && description[2] == DXGI_FORMAT_B8G8R8A8_UNORM && description[3] == 1,
        "CreateDirect3D11SurfaceFromDXGISurface: an IDirect3DSurface and its description");
  if (winrt) IUnknown_Release(winrt);
  if (surface) IDXGISurface_Release(surface);

  /* 11 on 12: a Direct3D 11 device on the program's Direct3D 12 device, a texture of Direct3D 12 wrapped and cleared through Direct3D 11 */
  ID3D12Device *d12 = NULL;
  ID3D12CommandQueue *queue = NULL;
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  if (SUCCEEDED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d12)) && d12)
    ID3D12Device_CreateCommandQueue(d12, &qd, &IID_ID3D12CommandQueue, (void **)&queue);
  ID3D11Device *on12 = NULL;
  ID3D11DeviceContext *on12_context = NULL;
  ID3D11On12Device *interop = NULL;
  HRESULT hr = d12 && queue ? D3D11On12CreateDevice((IUnknown *)d12, 0, NULL, 0, (IUnknown **)&queue, 1, 0, &on12, &on12_context, NULL) : E_FAIL;
  if (on12) ID3D11Device_QueryInterface(on12, &IID_ID3D11On12Device, (void **)&interop);
  check(SUCCEEDED(hr) && on12 && on12_context && interop, "D3D11On12CreateDevice: a device on a Direct3D 12 device and queue, an ID3D11On12Device");
  if (interop) {
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_RESOURCE_DESC rd = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 8, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    ID3D12Resource *res = NULL;
    ID3D12Device_CreateCommittedResource(d12, &heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource, (void **)&res);
    const D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
    ID3D11Texture2D *wrapped = NULL;
    if (res) ID3D11On12Device_CreateWrappedResource(interop, (IUnknown *)res, &flags, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, &IID_ID3D11Texture2D, (void **)&wrapped);
    D3D11_TEXTURE2D_DESC wd;
    memset(&wd, 0, sizeof wd);
    if (wrapped) ID3D11Texture2D_GetDesc(wrapped, &wd);
    ID3D11RenderTargetView *view = NULL;
    if (wrapped) ID3D11Device_CreateRenderTargetView(on12, (ID3D11Resource *)wrapped, NULL, &view);
    UINT32 texel = 0;
    if (view) {
      const float green[4] = {0, 1, 0, 1};
      ID3D11DeviceContext_ClearRenderTargetView(on12_context, view, green);
      ID3D11On12Device_ReleaseWrappedResources(interop, (ID3D11Resource **)&wrapped, 1);
      D3D11_TEXTURE2D_DESC sd = {8, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
      ID3D11Texture2D *staging = NULL;
      ID3D11Device_CreateTexture2D(on12, &sd, NULL, &staging);
      if (staging) {
        ID3D11DeviceContext_CopyResource(on12_context, (ID3D11Resource *)staging, (ID3D11Resource *)wrapped);
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(ID3D11DeviceContext_Map(on12_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) { memcpy(&texel, mapped.pData, 4); ID3D11DeviceContext_Unmap(on12_context, (ID3D11Resource *)staging, 0); }
        ID3D11Texture2D_Release(staging);
      }
    }
    check(wrapped && wd.Width == 8 && wd.Height == 8 && wd.Format == DXGI_FORMAT_R8G8B8A8_UNORM && texel == 0xFF00FF00u, "CreateWrappedResource: the Direct3D 12 texture cleared through Direct3D 11");
    if (view) ID3D11RenderTargetView_Release(view);
    if (wrapped) ID3D11Texture2D_Release(wrapped);
    if (res) ID3D12Resource_Release(res);
    ID3D11On12Device_Release(interop);
  }
  if (on12_context) ID3D11DeviceContext_Release(on12_context);
  if (on12) ID3D11Device_Release(on12);
  if (queue) ID3D12CommandQueue_Release(queue);
  if (d12) ID3D12Device_Release(d12);
}

/* ---- render targets of levels and layers, GenerateMips -------------------------------------------------------------------------------------------------- */

/* The first texel of subresource `sub` of a texture of R8G8B8A8 (`w` x `h` at that level), by way of a staging texture of that size. */
static UINT32 subresource_texel(ID3D11Texture2D *texture, UINT sub, UINT w, UINT h) {
  D3D11_TEXTURE2D_DESC sd = {w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  ID3D11Texture2D *staging = NULL;
  UINT32 texel = 0xDEADBEEFu;
  if (FAILED(ID3D11Device_CreateTexture2D(g_device, &sd, NULL, &staging))) return texel;
  ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)staging, 0, 0, 0, 0, (ID3D11Resource *)texture, sub, NULL);
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) { memcpy(&texel, mapped.pData, 4); ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0); }
  ID3D11Texture2D_Release(staging);
  return texel;
}
/* ID3D11Device2 .. 5 and ID3D11DeviceContext2 .. 4 (the fences are in d3dsharetest): the *1 creators and descriptions, what CheckFeatureSupport says, the calls of a
 * device without tiled resources, and the device-removed events of a device on Direct3D 12 that is removed. */
static void test_device5(void) {
  ID3D11Device5 *d5 = NULL;
  ID3D11DeviceContext4 *c4 = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_ID3D11Device5, (void **)&d5);
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext4, (void **)&c4);
  check(d5 && c4, "the device is an ID3D11Device5, its context an ID3D11DeviceContext4");
  if (!d5 || !c4) { if (d5) ID3D11Device5_Release(d5); if (c4) ID3D11DeviceContext4_Release(c4); return; }
  ID3D11DeviceContext3 *c3 = NULL;
  ID3D11Device5_GetImmediateContext3(d5, &c3);
  check(c3 == (ID3D11DeviceContext3 *)c4, "GetImmediateContext3 gives the immediate context");
  if (c3) ID3D11DeviceContext3_Release(c3);
  ID3D11DeviceContext3 *deferred = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateDeferredContext3(d5, 0, &deferred)) && deferred && ID3D11DeviceContext3_GetType(deferred) == D3D11_DEVICE_CONTEXT_DEFERRED,
        "CreateDeferredContext3 makes a deferred context");
  check(ID3D11Device5_CreateDeferredContext2(d5, 1, (ID3D11DeviceContext2 **)&c3) == E_INVALIDARG, "CreateDeferredContext2 refuses flags (none are defined)");
  check(ID3D11Device5_GetDeviceRemovedReason(d5) == S_OK, "GetDeviceRemovedReason: S_OK on a device that is there");

  /* the *1 texture: the layout is the driver's (UNDEFINED); ROW_MAJOR is for a texture of one level and one slice, which this one is not (test_d3d11_3 has the layouts) */
  D3D11_TEXTURE2D_DESC1 td = {8, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0,
                          D3D11_TEXTURE_LAYOUT_UNDEFINED};
  ID3D11Texture2D1 *t1 = NULL, *bad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D1(d5, &td, NULL, &t1)) && t1, "CreateTexture2D1 with the UNDEFINED layout");
  td.TextureLayout = D3D11_TEXTURE_LAYOUT_ROW_MAJOR;
  td.MipLevels = 2;
  check(ID3D11Device5_CreateTexture2D1(d5, &td, NULL, &bad) == E_INVALIDARG && !bad, "CreateTexture2D1 refuses ROW_MAJOR of two levels");
  td.MipLevels = 1;
  td.TextureLayout = (D3D11_TEXTURE_LAYOUT)3;
  check(ID3D11Device5_CreateTexture2D1(d5, &td, NULL, &bad) == E_INVALIDARG && !bad, "CreateTexture2D1 refuses an unknown layout");
  td.TextureLayout = D3D11_TEXTURE_LAYOUT_UNDEFINED;
  if (t1) {
    D3D11_TEXTURE2D_DESC1 got;
    memset(&got, 0xCC, sizeof got);
    ID3D11Texture2D1_GetDesc1(t1, &got);
    check(got.Width == 8 && got.Height == 8 && got.Format == DXGI_FORMAT_R8G8B8A8_UNORM && got.TextureLayout == D3D11_TEXTURE_LAYOUT_UNDEFINED, "Texture2D1::GetDesc1");
    /* every 2D texture is an ID3D11Texture2D1 */
    ID3D11Texture2D1 *again = NULL;
    check(SUCCEEDED(ID3D11Texture2D_QueryInterface(g_target, &IID_ID3D11Texture2D1, (void **)&again)) && again, "a texture of CreateTexture2D is an ID3D11Texture2D1");
    if (again) ID3D11Texture2D1_Release(again);
    /* the *1 views: plane slice 0; 1 is refused (no format here has two planes) */
    D3D11_RENDER_TARGET_VIEW_DESC1 rd;
    memset(&rd, 0, sizeof rd);
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView1 *rtv = NULL;
    check(SUCCEEDED(ID3D11Device5_CreateRenderTargetView1(d5, (ID3D11Resource *)t1, &rd, &rtv)) && rtv, "CreateRenderTargetView1, plane slice 0");
    if (rtv) {
      D3D11_RENDER_TARGET_VIEW_DESC1 back;
      memset(&back, 0xCC, sizeof back);
      ID3D11RenderTargetView1_GetDesc1(rtv, &back);
      check(back.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && back.Texture2D.MipSlice == 0 && back.Texture2D.PlaneSlice == 0, "RenderTargetView1::GetDesc1");
      const float blue_colour[4] = {0, 0, 1, 1};
      ID3D11DeviceContext_ClearRenderTargetView(g_context, (ID3D11RenderTargetView *)rtv, blue_colour);      /* (the view draws) */
      ID3D11RenderTargetView1_Release(rtv);
    }
    rd.Texture2D.PlaneSlice = 1;
    rtv = NULL;
    check(ID3D11Device5_CreateRenderTargetView1(d5, (ID3D11Resource *)t1, &rd, &rtv) == E_INVALIDARG && !rtv, "CreateRenderTargetView1 refuses plane slice 1");
    D3D11_SHADER_RESOURCE_VIEW_DESC1 sd;
    memset(&sd, 0, sizeof sd);
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView1 *srv = NULL;
    check(SUCCEEDED(ID3D11Device5_CreateShaderResourceView1(d5, (ID3D11Resource *)t1, &sd, &srv)) && srv, "CreateShaderResourceView1");
    if (srv) {
      D3D11_SHADER_RESOURCE_VIEW_DESC1 back;
      memset(&back, 0xCC, sizeof back);
      ID3D11ShaderResourceView1_GetDesc1(srv, &back);
      check(back.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && back.Texture2D.MipLevels == 1 && back.Texture2D.PlaneSlice == 0, "ShaderResourceView1::GetDesc1");
      ID3D11ShaderResourceView1_Release(srv);
    }
    sd.Texture2D.PlaneSlice = 2;
    srv = NULL;
    check(ID3D11Device5_CreateShaderResourceView1(d5, (ID3D11Resource *)t1, &sd, &srv) == E_INVALIDARG && !srv, "CreateShaderResourceView1 refuses plane slice 2");
    ID3D11Texture2D1_Release(t1);
  }
  /* an unordered access view of a buffer through the *1 creator */
  D3D11_BUFFER_DESC bd = {256, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
  ID3D11Buffer *raw = NULL;
  ID3D11Device5_CreateBuffer(d5, &bd, NULL, &raw);
  if (raw) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud;
    memset(&ud, 0, sizeof ud);
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    ud.Buffer.NumElements = 64;
    ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    ID3D11UnorderedAccessView1 *uav = NULL;
    check(SUCCEEDED(ID3D11Device5_CreateUnorderedAccessView1(d5, (ID3D11Resource *)raw, &ud, &uav)) && uav, "CreateUnorderedAccessView1 of a raw buffer");
    if (uav) {
      D3D11_UNORDERED_ACCESS_VIEW_DESC1 back;
      memset(&back, 0xCC, sizeof back);
      ID3D11UnorderedAccessView1_GetDesc1(uav, &back);
      check(back.ViewDimension == D3D11_UAV_DIMENSION_BUFFER && back.Buffer.NumElements == 64 && back.Buffer.Flags == D3D11_BUFFER_UAV_FLAG_RAW, "UnorderedAccessView1::GetDesc1");
      ID3D11UnorderedAccessView1_Release(uav);
    }
    ID3D11Buffer_Release(raw);
  }
  /* the tile calls refuse resources that are not tiled (test_d3d11_3 has tiled ones) */
  D3D11_BUFFER_DESC tiled = {65536, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, D3D11_RESOURCE_MISC_TILED, 0};
  ID3D11Buffer *none = NULL;
  check(ID3D11Device5_CreateBuffer(d5, &tiled, NULL, &none) == E_INVALIDARG && !none, "CreateBuffer refuses a tiled constant buffer");
  tiled.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  tiled.MiscFlags = D3D11_RESOURCE_MISC_TILE_POOL;
  check(ID3D11Device5_CreateBuffer(d5, &tiled, NULL, &none) == E_INVALIDARG && !none, "CreateBuffer refuses a tile pool bound to something");
  check(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)g_target, 0, NULL, NULL, NULL, 0, NULL, NULL, NULL, 0) == E_INVALIDARG,
        "UpdateTileMappings of a resource that is not tiled: E_INVALIDARG");
  check(ID3D11DeviceContext4_ResizeTilePool(c4, g_matrix, 65536) == E_INVALIDARG, "ResizeTilePool of a buffer that is not a tile pool: E_INVALIDARG");
  UINT tiles = 7, subs = 3;
  D3D11_PACKED_MIP_DESC packed;
  D3D11_TILE_SHAPE shape;
  memset(&packed, 0xCC, sizeof packed);
  memset(&shape, 0xCC, sizeof shape);
  ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)g_target, &tiles, &packed, &shape, &subs, 0, NULL);
  check(tiles == 0 && subs == 0 && packed.NumStandardMips == 0 && shape.WidthInTexels == 0, "GetResourceTiling of a resource that is not tiled: no tiles");
  UINT levels = 9;
  check(SUCCEEDED(ID3D11Device5_CheckMultisampleQualityLevels1(d5, DXGI_FORMAT_R8G8B8A8_UNORM, 4, D3D11_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE, &levels)) && levels == 0,
        "CheckMultisampleQualityLevels1 for tiled resources: none");
  UINT plain_levels = 0;
  ID3D11Device5_CheckMultisampleQualityLevels(d5, DXGI_FORMAT_R8G8B8A8_UNORM, 1, &plain_levels);
  check(SUCCEEDED(ID3D11Device5_CheckMultisampleQualityLevels1(d5, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, &levels)) && levels == plain_levels && levels == 1,
        "CheckMultisampleQualityLevels1 without flags: as CheckMultisampleQualityLevels");
  check(ID3D11Device5_CheckMultisampleQualityLevels1(d5, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 2, &levels) == E_INVALIDARG, "CheckMultisampleQualityLevels1 refuses unknown flags");

  /* RasterizerState2: conservative rasterization where the device has a tier for it (test_d3d11_3 draws with it) */
  D3D11_FEATURE_DATA_D3D11_OPTIONS2 tiers;
  memset(&tiers, 0, sizeof tiers);
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS2, &tiers, sizeof tiers);
  D3D11_RASTERIZER_DESC2 r2 = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE, 0, D3D11_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  ID3D11RasterizerState2 *rs2 = NULL, *rs_bad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateRasterizerState2(d5, &r2, &rs2)) && rs2, "CreateRasterizerState2, conservative rasterization off");
  if (rs2) {
    D3D11_RASTERIZER_DESC2 back;
    memset(&back, 0xCC, sizeof back);
    ID3D11RasterizerState2_GetDesc2(rs2, &back);
    check(back.CullMode == D3D11_CULL_NONE && back.DepthClipEnable == TRUE && back.ConservativeRaster == D3D11_CONSERVATIVE_RASTERIZATION_MODE_OFF, "RasterizerState2::GetDesc2");
    ID3D11RasterizerState2_Release(rs2);
  }
  r2.ConservativeRaster = D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON;
  if (tiers.ConservativeRasterizationTier == D3D11_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED) {
    check(ID3D11Device5_CreateRasterizerState2(d5, &r2, &rs_bad) == E_INVALIDARG && !rs_bad, "CreateRasterizerState2 refuses conservative rasterization (no tier)");
  } else {
    check(SUCCEEDED(ID3D11Device5_CreateRasterizerState2(d5, &r2, &rs_bad)) && rs_bad, "CreateRasterizerState2, conservative rasterization on");
    if (rs_bad) {
      D3D11_RASTERIZER_DESC2 back;
      memset(&back, 0xCC, sizeof back);
      ID3D11RasterizerState2_GetDesc2(rs_bad, &back);
      check(back.ConservativeRaster == D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON, "RasterizerState2::GetDesc2 gives conservative rasterization back");
      ID3D11RasterizerState2_Release(rs_bad);
    }
  }
  r2.ConservativeRaster = (D3D11_CONSERVATIVE_RASTERIZATION_MODE)2;
  rs_bad = NULL;
  check(ID3D11Device5_CreateRasterizerState2(d5, &r2, &rs_bad) == E_INVALIDARG && !rs_bad, "CreateRasterizerState2 refuses an unknown conservative mode");
  /* Query1 keeps its context type */
  D3D11_QUERY_DESC1 qd = {D3D11_QUERY_EVENT, 0, D3D11_CONTEXT_TYPE_COMPUTE};
  ID3D11Query1 *q1 = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateQuery1(d5, &qd, &q1)) && q1, "CreateQuery1");
  if (q1) {
    D3D11_QUERY_DESC1 back;
    memset(&back, 0xCC, sizeof back);
    ID3D11Query1_GetDesc1(q1, &back);
    check(back.Query == D3D11_QUERY_EVENT && back.MiscFlags == 0 && back.ContextType == D3D11_CONTEXT_TYPE_COMPUTE, "Query1::GetDesc1 gives the context type back");
    ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)q1);
    BOOL done = FALSE;
    HRESULT hr;
    while ((hr = ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)q1, &done, sizeof done, 0)) == S_FALSE) {}
    check(hr == S_OK && done, "a Query1 of D3D11_QUERY_EVENT ends");
    ID3D11Query1_Release(q1);
  }
  qd.ContextType = (D3D11_CONTEXT_TYPE)9;
  q1 = NULL;
  check(ID3D11Device5_CreateQuery1(d5, &qd, &q1) == E_INVALIDARG && !q1, "CreateQuery1 refuses an unknown context type");

  /* what the device says it does */
  D3D11_FEATURE_DATA_D3D11_OPTIONS o;
  memset(&o, 0xCC, sizeof o);
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o)) && o.ClearView && o.ConstantBufferOffsetting &&
        o.MapNoOverwriteOnDynamicConstantBuffer && o.OutputMergerLogicOp && !o.ExtendedDoublesShaderInstructions, "D3D11_FEATURE_D3D11_OPTIONS");
  D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2;
  memset(&o2, 0xCC, sizeof o2);
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2)) && (o2.TiledResourcesTier == D3D11_TILED_RESOURCES_TIER_1 || o2.TiledResourcesTier == D3D11_TILED_RESOURCES_TIER_3) &&
        o2.ConservativeRasterizationTier <= D3D11_CONSERVATIVE_RASTERIZATION_TIER_1 && o2.MapOnDefaultTextures && o2.StandardSwizzle, "D3D11_FEATURE_D3D11_OPTIONS2");
  D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1;
  memset(&o1, 0xCC, sizeof o1);
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1)) && o1.TiledResourcesTier == o2.TiledResourcesTier &&
        !o1.MapOnDefaultBuffers, "D3D11_FEATURE_D3D11_OPTIONS1: tiled resources tier 1 or 3 (test_tiled_tiers)");
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 tf = {DXGI_FORMAT_R8G8B8A8_UNORM, 0};
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT2, &tf, sizeof tf)) && (tf.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_TILED),
        "FORMAT_SUPPORT2: R8G8B8A8_UNORM may be tiled");
  tf.InFormat = DXGI_FORMAT_NV12;
  tf.OutFormatSupport2 = 0;
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT2, &tf, sizeof tf);
  check(!(tf.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_TILED), "FORMAT_SUPPORT2: NV12 is not tiled");
  /* (tiled depth buffers: D32_FLOAT - Direct3D 12's reserved depth buffers below -, not D16_UNORM, which this runtime keeps in D32 below, nor the formats with stencil) */
  tf.InFormat = DXGI_FORMAT_D32_FLOAT, tf.OutFormatSupport2 = 0;
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT2, &tf, sizeof tf);
  const int d32_tiled = (tf.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_TILED) != 0;
  tf.InFormat = DXGI_FORMAT_D16_UNORM, tf.OutFormatSupport2 = 0;
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT2, &tf, sizeof tf);
  const int d16_tiled = (tf.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_TILED) != 0;
  tf.InFormat = DXGI_FORMAT_D24_UNORM_S8_UINT, tf.OutFormatSupport2 = 0;
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT2, &tf, sizeof tf);
  check(d32_tiled && !d16_tiled && !(tf.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_TILED), "FORMAT_SUPPORT2: D32_FLOAT may be tiled, D16_UNORM and D24S8 not");
  {
    D3D11_TEXTURE2D_DESC td = {256, 128, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, D3D11_RESOURCE_MISC_TILED};
    ID3D11Texture2D *tex = NULL;
    const HRESULT made = ID3D11Device_CreateTexture2D(g_device, &td, NULL, &tex);
    if (tex) ID3D11Texture2D_Release(tex);
    td.Format = DXGI_FORMAT_D16_UNORM;
    ID3D11Texture2D *refused = NULL;
    const HRESULT d16 = ID3D11Device_CreateTexture2D(g_device, &td, NULL, &refused);
    if (refused) ID3D11Texture2D_Release(refused);
    check(SUCCEEDED(made) && tex && d16 == E_INVALIDARG && !refused, "a tiled D32_FLOAT depth texture is made, a tiled D16_UNORM one refused");
  }
  D3D11_FEATURE_DATA_D3D11_OPTIONS5 o5;
  memset(&o5, 0xCC, sizeof o5);
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS5, &o5, sizeof o5)) && (UINT)o5.SharedResourceTier <= D3D11_SHARED_RESOURCE_TIER_3,
        "D3D11_FEATURE_D3D11_OPTIONS5");
  D3D11_FEATURE_DATA_FORMAT_SUPPORT fs = {DXGI_FORMAT_R8G8B8A8_UNORM, 0};
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_FORMAT_SUPPORT, &fs, sizeof fs)) && (fs.OutFormatSupport & D3D11_FORMAT_SUPPORT_RENDER_TARGET),
        "D3D11_FEATURE_FORMAT_SUPPORT");
  D3D11_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT va = {0, 0};
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &va, sizeof va)) && va.MaxGPUVirtualAddressBitsPerProcess >= 32,
        "D3D11_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT (Direct3D 12's)");
  D3D11_FEATURE_DATA_D3D9_OPTIONS1 o9;
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D9_OPTIONS1, &o9, sizeof o9)) && o9.FullNonPow2TextureSupported && o9.SimpleInstancingSupported,
        "D3D11_FEATURE_D3D9_OPTIONS1");
  check(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o - 4) == E_INVALIDARG, "CheckFeatureSupport refuses a structure of the wrong size");
  check(ID3D11Device5_CheckFeatureSupport(d5, (D3D11_FEATURE)99, &o, sizeof o) == E_INVALIDARG, "CheckFeatureSupport refuses an unknown feature");

  /* the context's newer calls */
  HANDLE flushed = CreateEventW(NULL, TRUE, FALSE, NULL);
  ID3D11DeviceContext4_Flush1(c4, D3D11_CONTEXT_TYPE_ALL, flushed);
  check(WaitForSingleObject(flushed, 10000) == WAIT_OBJECT_0, "Flush1 sets its event once the work has run");
  CloseHandle(flushed);
  check(!ID3D11DeviceContext4_IsAnnotationEnabled(c4), "IsAnnotationEnabled: no tool is attached");
  ID3D11DeviceContext4_BeginEventInt(c4, L"scene", 1);
  ID3D11DeviceContext4_SetMarkerInt(c4, L"mark", 2);
  ID3D11DeviceContext4_EndEvent(c4);
  BOOL protection = TRUE;
  ID3D11DeviceContext4_GetHardwareProtectionState(c4, &protection);
  check(!protection, "hardware protection starts off");
  ID3D11DeviceContext4_SetHardwareProtectionState(c4, TRUE);
  ID3D11DeviceContext4_GetHardwareProtectionState(c4, &protection);
  check(protection, "SetHardwareProtectionState is kept");
  ID3D11DeviceContext4_SetHardwareProtectionState(c4, FALSE);
  if (deferred) {
    ID3D11DeviceContext4 *dc4 = NULL;
    ID3D11DeviceContext3_QueryInterface(deferred, &IID_ID3D11DeviceContext4, (void **)&dc4);
    ID3D11Fence *f = NULL;
    ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&f);
    check(dc4 && f && ID3D11DeviceContext4_Signal(dc4, f, 1) == DXGI_ERROR_INVALID_CALL && ID3D11DeviceContext4_Wait(dc4, f, 1) == DXGI_ERROR_INVALID_CALL,
          "a deferred context has no Signal or Wait");
    if (f) ID3D11Fence_Release(f);
    if (dc4) ID3D11DeviceContext4_Release(dc4);
    ID3D11DeviceContext3_Release(deferred);
  }

  /* device-removed events: registered and unregistered on this device (not set: it is there); on a device on Direct3D 12 that RemoveDevice loses, set */
  HANDLE gone = CreateEventW(NULL, TRUE, FALSE, NULL);
  DWORD cookie = 0;
  check(SUCCEEDED(ID3D11Device5_RegisterDeviceRemovedEvent(d5, gone, &cookie)) && cookie != 0, "RegisterDeviceRemovedEvent gives a cookie");
  check(WaitForSingleObject(gone, 50) == WAIT_TIMEOUT, "... and the event is not set while the device is there");
  ID3D11Device5_UnregisterDeviceRemoved(d5, cookie);
  check(ID3D11Device5_RegisterDeviceRemovedEvent(d5, NULL, &cookie) == E_INVALIDARG, "RegisterDeviceRemovedEvent refuses no event");
  ID3D12Device *d12 = NULL;
  ID3D12CommandQueue *queue = NULL;
  D3D12_COMMAND_QUEUE_DESC qdesc = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  if (SUCCEEDED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d12)) && d12)
    ID3D12Device_CreateCommandQueue(d12, &qdesc, &IID_ID3D12CommandQueue, (void **)&queue);
  ID3D11Device *on12 = NULL;
  ID3D11Device5 *on12_5 = NULL;
  if (queue) D3D11On12CreateDevice((IUnknown *)d12, 0, NULL, 0, (IUnknown **)&queue, 1, 0, &on12, NULL, NULL);
  if (on12) ID3D11Device_QueryInterface(on12, &IID_ID3D11Device5, (void **)&on12_5);
  ID3D12Device5 *d12_5 = NULL;
  if (d12) ID3D12Device_QueryInterface(d12, &IID_ID3D12Device5, (void **)&d12_5);
  check(on12_5 && d12_5, "a Direct3D 11 device on a Direct3D 12 device, for removal");
  if (on12_5 && d12_5) {
    HANDLE lost = CreateEventW(NULL, TRUE, FALSE, NULL), kept = CreateEventW(NULL, TRUE, FALSE, NULL);
    DWORD c_lost = 0, c_kept = 0;
    check(SUCCEEDED(ID3D11Device5_RegisterDeviceRemovedEvent(on12_5, lost, &c_lost)) && SUCCEEDED(ID3D11Device5_RegisterDeviceRemovedEvent(on12_5, kept, &c_kept)) &&
          c_lost != c_kept, "two events registered, two cookies");
    ID3D11Device5_UnregisterDeviceRemoved(on12_5, c_kept);
    ID3D12Device5_RemoveDevice(d12_5);
    check(WaitForSingleObject(lost, 10000) == WAIT_OBJECT_0, "RemoveDevice of the Direct3D 12 device sets the registered event");
    check(WaitForSingleObject(kept, 100) == WAIT_TIMEOUT, "... and not the one unregistered");
    check(ID3D11Device5_GetDeviceRemovedReason(on12_5) == DXGI_ERROR_DEVICE_REMOVED, "GetDeviceRemovedReason then: DXGI_ERROR_DEVICE_REMOVED");
    HANDLE late = CreateEventW(NULL, TRUE, FALSE, NULL);
    DWORD c_late = 0;
    check(SUCCEEDED(ID3D11Device5_RegisterDeviceRemovedEvent(on12_5, late, &c_late)) && WaitForSingleObject(late, 0) == WAIT_OBJECT_0,
          "an event registered after the removal is set at once");
    CloseHandle(late);
    CloseHandle(lost);
    CloseHandle(kept);
  }
  if (d12_5) ID3D12Device5_Release(d12_5);
  if (on12_5) ID3D11Device5_Release(on12_5);
  if (on12) ID3D11Device_Release(on12);
  if (queue) ID3D12CommandQueue_Release(queue);
  if (d12) ID3D12Device_Release(d12);
  CloseHandle(gone);
  ID3D11DeviceContext4_Release(c4);
  ID3D11Device5_Release(d5);
}


/* ---- unordered access to textures, and drawing into layers ------------------------------------------------------------------------------------------------------------ */

/* Subresource `sub` of a texture of `desc` (a 2D one, or an array's slice) read back through a staging texture of its description: `texel` bytes a texel, rows tight. */
static int texture2d_read(ID3D11Texture2D *texture, UINT sub, void *out, UINT texel) {
  D3D11_TEXTURE2D_DESC desc;
  ID3D11Texture2D_GetDesc(texture, &desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ID3D11Texture2D *staging = NULL;
  if (FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &staging)) || !staging) return 0;
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
  D3D11_MAPPED_SUBRESOURCE m;
  int ok = SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, sub, D3D11_MAP_READ, 0, &m)) && m.pData;
  const UINT rows = desc.Format == DXGI_FORMAT_NV12 ? desc.Height + desc.Height / 2 : desc.Height;
  for (UINT y = 0; ok && y < rows; ++y) memcpy((BYTE *)out + (SIZE_T)y * desc.Width * texel, (const BYTE *)m.pData + (SIZE_T)y * m.RowPitch, desc.Width * texel);
  if (ok) ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, sub);
  ID3D11Texture2D_Release(staging);
  return ok;
}
static ID3D11Texture2D *texture2d(UINT w, UINT h, UINT layers, DXGI_FORMAT format, UINT bind) {
  D3D11_TEXTURE2D_DESC desc = {w, h, 1, layers, format, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
  ID3D11Texture2D *t = NULL;
  ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &t);
  return t;
}
static BYTE unorm8(float v) { return (BYTE)(v <= 0 ? 0 : v >= 1 ? 255 : (UINT)(v * 255.0f + 0.5f)); }

/* A compute shader writing a 2D array storage image; the atomics on R32_UINT / R32_SINT textures of one, two and three dimensions; ClearUnorderedAccessView* of their views;
 * the format support of typed unordered access. */
static void test_texture_uavs(void) {
  UINT support = 0;
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2 = {DXGI_FORMAT_R32_UINT, 0};
  check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R32_UINT, &support)) && (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
            SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof s2)) && (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_ATOMIC_ADD) &&
            (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) && (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD),
        "R32_UINT: typed unordered access views, typed loads and stores, atomics");
  ID3D11Texture2D *picture = texture2d(8, 8, 3, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
  ID3D11Texture2D *counts = texture2d(4, 1, 1, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS);
  D3D11_TEXTURE1D_DESC d1 = {4, 1, 1, DXGI_FORMAT_R32_SINT, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0};
  ID3D11Texture1D *least = NULL, *flags = NULL;
  ID3D11Device_CreateTexture1D(g_device, &d1, NULL, &least);
  d1.Format = DXGI_FORMAT_R32_TYPELESS;
  ID3D11Device_CreateTexture1D(g_device, &d1, NULL, &flags);
  D3D11_TEXTURE3D_DESC d3 = {2, 2, 2, 1, DXGI_FORMAT_R32_SINT, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0};
  ID3D11Texture3D *most = NULL;
  ID3D11Device_CreateTexture3D(g_device, &d3, NULL, &most);
  ID3D11ComputeShader *fill = NULL, *atomic = NULL;
  ID3D11Device_CreateComputeShader(g_device, dx_cs_uav_array_dxbc, sizeof dx_cs_uav_array_dxbc, NULL, &fill);
  ID3D11Device_CreateComputeShader(g_device, dx_cs_uav_atomic_dxbc, sizeof dx_cs_uav_atomic_dxbc, NULL, &atomic);
  ID3D11UnorderedAccessView *views[5] = {NULL};
  if (picture) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)picture, NULL, &views[0]);
  if (counts) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)counts, NULL, &views[1]);
  if (least) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)least, NULL, &views[2]);
  D3D11_UNORDERED_ACCESS_VIEW_DESC u;
  memset(&u, 0, sizeof u);
  u.Format = DXGI_FORMAT_R32_UINT;
  u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE1D;
  if (flags) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)flags, &u, &views[3]);
  if (most) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)most, NULL, &views[4]);
  int made = picture && counts && least && flags && most && fill && atomic;
  for (int i = 0; i < 5; ++i) made = made && views[i];
  check(made, "textures of 1, 2 (an array) and 3 dimensions with unordered access views, compute shaders that write them");
  if (!made) return;
  /* the picture: the shader's (x / 8, y / 8, layer / 3, 1) in each of its three layers; a clear of a rectangle of none (the shader writes it all afterwards) */
  ID3D11DeviceContext_CSSetShader(g_context, fill, NULL, 0);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 1, &views[0], NULL);
  ID3D11DeviceContext_Dispatch(g_context, 1, 1, 3);
  static BYTE texels[8 * 8 * 4];
  int wrong = 0;
  for (UINT layer = 0; layer < 3; ++layer) {
    if (!texture2d_read(picture, layer, texels, 4)) { ++wrong; continue; }
    for (UINT i = 0; i < 64; ++i) {
      const BYTE want[4] = {unorm8((i % 8) / 8.0f), unorm8((i / 8) / 8.0f), unorm8(layer / 3.0f), 255};
      if (memcmp(&texels[i * 4], want, 4) && !wrong++) printf("d3d11test: (layer %u texel %u: %u %u %u %u)\n", layer, i, texels[i * 4], texels[i * 4 + 1], texels[i * 4 + 2], texels[i * 4 + 3]);
    }
  }
  check(!wrong, "a compute shader wrote every texel of a Texture2DArray through its unordered access view (and GetDimensions said three layers)");
  /* the atomics' textures cleared, then the shader */
  const UINT zero[4] = {0, 0, 0, 0}, big[4] = {0x7FFFFFFFu, 0, 0, 0}, small[4] = {0x80000000u, 0, 0, 0};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[1], zero);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[2], big);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[3], zero);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[4], small);
  ID3D11DeviceContext_CSSetShader(g_context, atomic, NULL, 0);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 4, &views[1], NULL);
  ID3D11DeviceContext_Dispatch(g_context, 1, 1, 1);
  UINT got[4] = {0};
  INT ints[8] = {0};
  int ok = texture2d_read(counts, 0, got, 4) && got[0] == 16 && got[1] == 16 && got[2] == 16 && got[3] == 16;
  check(ok, "InterlockedAdd on an R32_UINT texture: 16 in each of its four texels");
  /* (the other results through a staging copy of each) */
  D3D11_TEXTURE1D_DESC s1 = d1;
  s1.Usage = D3D11_USAGE_STAGING, s1.BindFlags = 0, s1.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture1D *staging1 = NULL;
  ID3D11Device_CreateTexture1D(g_device, &s1, NULL, &staging1);
  D3D11_MAPPED_SUBRESOURCE m;
  ok = 0;
  if (staging1) {
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging1, (ID3D11Resource *)least);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging1, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
      memcpy(ints, m.pData, 16);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging1, 0);
      ok = ints[0] == -60 && ints[1] == -61 && ints[2] == -62 && ints[3] == -63;
    }
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging1, (ID3D11Resource *)flags);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging1, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
      memcpy(got, m.pData, 16);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging1, 0);
    }
    ID3D11Texture1D_Release(staging1);
  }
  check(ok, "InterlockedMin on a Texture1D of R32_SINT");
  printf("d3d11test: (bits %08x, compare-exchange %u, exchange %u, old %u)\n", got[0], got[1], got[2], got[3]);
  check(got[0] == 0xFFFFFFFFu && got[1] >= 1 && got[1] <= 64 && got[2] >= 100 && got[2] <= 163, "InterlockedOr, InterlockedCompareExchange and InterlockedExchange on an R32_UINT view of an R32_TYPELESS texture");
  D3D11_TEXTURE3D_DESC s3 = d3;
  s3.Usage = D3D11_USAGE_STAGING, s3.BindFlags = 0, s3.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture3D *staging3 = NULL;
  ID3D11Device_CreateTexture3D(g_device, &s3, NULL, &staging3);
  ok = 0;
  if (staging3) {
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging3, (ID3D11Resource *)most);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging3, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
      ok = 1;
      for (UINT z = 0; z < 2; ++z)
        for (UINT y = 0; y < 2; ++y)
          for (UINT x = 0; x < 2; ++x) {
            INT v;
            memcpy(&v, (const BYTE *)m.pData + (SIZE_T)z * m.DepthPitch + (SIZE_T)y * m.RowPitch + x * 4, 4);
            if (v != (INT)(56 + x + 2 * y + 4 * z) && ok) printf("d3d11test: (3D maximum at %u %u %u: %d)\n", x, y, z, v);
            ok = ok && v == (INT)(56 + x + 2 * y + 4 * z);
          }
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging3, 0);
    }
    ID3D11Texture3D_Release(staging3);
  }
  check(ok, "InterlockedMax on a Texture3D of R32_SINT");
  /* ClearUnorderedAccessViewFloat of a view of layer 1 of the picture */
  D3D11_UNORDERED_ACCESS_VIEW_DESC layer1;
  memset(&layer1, 0, sizeof layer1);
  layer1.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  layer1.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
  layer1.Texture2DArray.FirstArraySlice = 1;
  layer1.Texture2DArray.ArraySize = 1;
  ID3D11UnorderedAccessView *one = NULL;
  ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)picture, &layer1, &one);
  const float red[4] = {1, 0, 0, 1};
  if (one) ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g_context, one, red);
  BYTE l0[8 * 8 * 4], l1[8 * 8 * 4];
  check(one && texture2d_read(picture, 0, l0, 4) && texture2d_read(picture, 1, l1, 4) && l1[0] == 255 && l1[1] == 0 && l1[3] == 255 && l1[63 * 4] == 255 && l0[63 * 4] == unorm8(7 / 8.0f),
        "ClearUnorderedAccessViewFloat of a view of one layer: that layer red, the others as they were");
  ID3D11UnorderedAccessView *none[4] = {NULL, NULL, NULL, NULL};
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 4, none, NULL);
  if (one) ID3D11UnorderedAccessView_Release(one);
  for (int i = 0; i < 5; ++i) ID3D11UnorderedAccessView_Release(views[i]);
  ID3D11ComputeShader_Release(atomic);
  ID3D11ComputeShader_Release(fill);
  ID3D11Texture3D_Release(most);
  ID3D11Texture1D_Release(flags);
  ID3D11Texture1D_Release(least);
  ID3D11Texture2D_Release(counts);
  ID3D11Texture2D_Release(picture);
}

/* OMSetRenderTargetsAndUnorderedAccessViews: a pixel shader writing two R32_UINT textures (u1, u2) beside its target. */
static void test_pixel_texture_uavs(void) {
  ID3D11Texture2D *marks = texture2d(SIZE, SIZE, 1, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS), *total = texture2d(1, 1, 1, DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS);
  ID3D11UnorderedAccessView *views[2] = {NULL, NULL};
  ID3D11PixelShader *ps = NULL;
  if (marks) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)marks, NULL, &views[0]);
  if (total) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)total, NULL, &views[1]);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_uav_dxbc, sizeof dx_ps_uav_dxbc, NULL, &ps);
  ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
  if (!views[0] || !views[1] || !ps || !vertices) { check(0, "a pixel shader writing textures, and its views"); return; }
  const UINT zero[4] = {0, 0, 0, 0};
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[0], zero);
  ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_context, views[1], zero);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g_context, 1, &g_target_view, NULL, 1, 2, views, NULL);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  static UINT placed[SIZE * SIZE];
  UINT count = 0;
  int lit = 0, wrong = 0;
  const int read = texture2d_read(marks, 0, placed, 4) && texture2d_read(total, 0, &count, 4);
  for (UINT i = 0; i < SIZE * SIZE; ++i) {
    const int on = (g_pixels[i] & 0xFFFFFF) != 0;
    lit += on;
    if ((on ? placed[i] != i + 1 : placed[i] != 0) && !wrong++) printf("d3d11test: (pixel %u lit %d, mark %u)\n", i, on, placed[i]);
  }
  if ((UINT)lit != count) printf("d3d11test: (%d pixels drawn, %u counted)\n", lit, count);
  check(read && lit > 600 && !wrong, "a pixel shader's stores into an R32_UINT texture (u1): every pixel it drew marked at its place, no other");
  check(read && count == (UINT)lit, "... and its InterlockedAdd into another (u2) counted them");
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, NULL);
  ID3D11PixelShader_Release(ps);
  ID3D11Buffer_Release(vertices);
  ID3D11UnorderedAccessView_Release(views[1]);
  ID3D11UnorderedAccessView_Release(views[0]);
  ID3D11Texture2D_Release(total);
  ID3D11Texture2D_Release(marks);
}

/* A geometry shader sending triangle n into slice n of a Texture2DArray render target (SV_RenderTargetArrayIndex). */
static void test_layered_target(void) {
  ID3D11Texture2D *slices = texture2d(SIZE, SIZE, 3, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
  ID3D11RenderTargetView *view = NULL;
  ID3D11GeometryShader *gs = NULL;
  if (slices) ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)slices, NULL, &view);
  ID3D11Device_CreateGeometryShader(g_device, dx_gs_layer_dxbc, sizeof dx_gs_layer_dxbc, NULL, &gs);
  VertexF v[9];
  for (UINT t = 0; t < 3; ++t) {
    const float x0 = -1.0f + 0.66f * t;
    const VertexF tri[3] = {{x0, -0.9f, 0.5f, t == 0, t == 1, t == 2, 1}, {x0 + 0.6f, -0.9f, 0.5f, t == 0, t == 1, t == 2, 1}, {x0 + 0.3f, 0.9f, 0.5f, t == 0, t == 1, t == 2, 1}};
    memcpy(&v[t * 3], tri, sizeof tri);
  }
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  if (!view || !gs || !vertices) { check(0, "a render target view of the three slices of an array, and a geometry shader that picks the slice"); return; }
  begin(NULL);
  const float black[4] = {0, 0, 0, 1};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, view, black);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &view, NULL);
  bind_floats(vertices);
  ID3D11DeviceContext_GSSetShader(g_context, gs, NULL, 0);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 9, 0);
  ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
  static UINT32 texels[SIZE * SIZE];
  int wrong = 0;
  for (UINT layer = 0; layer < 3; ++layer) {
    if (!texture2d_read(slices, layer, texels, 4)) { ++wrong; continue; }
    for (UINT t = 0; t < 3; ++t) {
      const UINT x = (UINT)(((-1.0f + 0.66f * t + 0.3f) + 1.0f) * 32.0f);
      const UINT32 p = texels[32 * SIZE + x] & 0xFFFFFF, want = t != layer ? 0 : t == 0 ? 0xFF0000u : t == 1 ? 0x00FF00u : 0x0000FFu;
      if (p != want && !wrong++) printf("d3d11test: (slice %u, triangle %u: %06x, want %06x)\n", layer, t, p, want);
    }
  }
  check(!wrong, "each triangle drawn into the slice its geometry shader's SV_RenderTargetArrayIndex names");
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, NULL);
  ID3D11Buffer_Release(vertices);
  ID3D11GeometryShader_Release(gs);
  ID3D11RenderTargetView_Release(view);
  ID3D11Texture2D_Release(slices);
}

/* Unordered access views of the planes of an NV12 texture (R8_UINT, R8G8_UINT): a compute shader's values land in the planes. */
static void test_plane_uavs(void) {
  ID3D11Texture2D *tex = texture2d(16, 8, 1, DXGI_FORMAT_NV12, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
  ID3D11ComputeShader *cs = NULL;
  ID3D11Device_CreateComputeShader(g_device, dx_cs_plane_uav_dxbc, sizeof dx_cs_plane_uav_dxbc, NULL, &cs);
  ID3D11UnorderedAccessView *views[2] = {NULL, NULL};
  D3D11_UNORDERED_ACCESS_VIEW_DESC u;
  memset(&u, 0, sizeof u);
  u.Format = DXGI_FORMAT_R8_UINT;
  u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
  if (tex) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)tex, &u, &views[0]);
  u.Format = DXGI_FORMAT_R8G8_UINT;
  if (tex) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)tex, &u, &views[1]);
  if (!tex || !cs || !views[0] || !views[1]) { check(0, "an NV12 texture with unordered access views of its planes (R8_UINT, R8G8_UINT)"); return; }
  ID3D11DeviceContext_CSSetShader(g_context, cs, NULL, 0);
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 2, views, NULL);
  ID3D11DeviceContext_Dispatch(g_context, 2, 1, 1);
  ID3D11UnorderedAccessView *none[2] = {NULL, NULL};
  ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 2, none, NULL);
  BYTE bytes[16 * 12];
  int ok = texture2d_read(tex, 0, bytes, 1), wrong = 0;
  for (UINT y = 0; ok && y < 8; ++y)
    for (UINT x = 0; x < 16; ++x)
      if (bytes[y * 16 + x] != x + 16 * y && !wrong++) printf("d3d11test: (luma %u, %u: %u)\n", x, y, bytes[y * 16 + x]);
  for (UINT y = 0; ok && y < 4; ++y)
    for (UINT x = 0; x < 8; ++x)
      if ((bytes[(8 + y) * 16 + 2 * x] != x * 10 || bytes[(8 + y) * 16 + 2 * x + 1] != y * 20 + 1) && !wrong++) printf("d3d11test: (chroma %u, %u: %u %u)\n", x, y, bytes[(8 + y) * 16 + 2 * x], bytes[(8 + y) * 16 + 2 * x + 1]);
  check(ok && !wrong, "a compute shader's stores through R8_UINT and R8G8_UINT views of an NV12 texture's planes are in the planes");
  ID3D11UnorderedAccessView_Release(views[1]);
  ID3D11UnorderedAccessView_Release(views[0]);
  ID3D11ComputeShader_Release(cs);
  ID3D11Texture2D_Release(tex);
}

/* ---- levels of arrays, cubes and volumes ---------------------------------------------------------------------------------------------------------------------------------- */

/* The colour (B8G8R8A8 as a 0xAARRGGBB word) of layer `layer` (a cube array's face 6 * cube + face, a volume's slice) of level `level`. */
static UINT32 ml_colour(UINT level, UINT layer) { return 0xFF000000u | (0x20u + level * 0x40u) << 16 | (0x10u + layer * 0x10u) << 8 | 0x33u; }
/* A B8G8R8A8 texture of `layers` layers (cube: MISC_TEXTURECUBE) and `levels` levels, each subresource its colour from the initial data. */
static ID3D11Texture2D *ml_texture(UINT size, UINT layers, UINT levels, UINT bind, UINT misc) {
  static UINT32 store[64][64 * 64];
  D3D11_SUBRESOURCE_DATA initial[64];
  if (layers * levels > 64 || size > 64) return NULL;
  for (UINT layer = 0; layer < layers; ++layer)
    for (UINT level = 0; level < levels; ++level) {
      const UINT w = size >> level ? size >> level : 1, sub = level + layer * levels;
      for (UINT i = 0; i < w * w; ++i) store[sub][i] = ml_colour(level, layer);
      initial[sub].pSysMem = store[sub];
      initial[sub].SysMemPitch = w * 4;
      initial[sub].SysMemSlicePitch = 0;
    }
  D3D11_TEXTURE2D_DESC desc = {size, size, levels, layers, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0, misc};
  ID3D11Texture2D *t = NULL;
  ID3D11Device_CreateTexture2D(g_device, &desc, initial, &t);
  return t;
}
/* The middle pixel of a draw of the middle triangle with vs_vol and `ps` (texture coordinate (x, y, z) from the vertex colour, alpha `a`) sampling `view`. */
static UINT32 ml_lookup(ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11ShaderResourceView *view, ID3D11SamplerState *sampler, float x, float y, float z, float a) {
  const VertexF v[3] = {{-0.8f, -0.8f, 0.5f, x, y, z, a}, {0.8f, -0.8f, 0.5f, x, y, z, a}, {0.0f, 0.8f, 0.5f, x, y, z, a}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11ShaderResourceView *none = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  const UINT32 got = read_target() ? pixel(32, 40) : 0;
  if (vertices) ID3D11Buffer_Release(vertices);
  return got;
}
/* Texel (x, y) of slice z of level `level` of a B8G8R8A8 volume, by way of a staging volume. */
static UINT32 ml_volume_texel(ID3D11Texture3D *volume, UINT size, UINT depth, UINT levels, UINT level, UINT x, UINT y, UINT z) {
  D3D11_TEXTURE3D_DESC sd = {size, size, depth, levels, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
  ID3D11Texture3D *staging = NULL;
  UINT32 texel = 0xDEADBEEFu;
  if (FAILED(ID3D11Device_CreateTexture3D(g_device, &sd, NULL, &staging))) return texel;
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)volume);
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, level, D3D11_MAP_READ, 0, &mapped))) {
    memcpy(&texel, (const BYTE *)mapped.pData + (SIZE_T)z * mapped.DepthPitch + (SIZE_T)y * mapped.RowPitch + x * 4, 4);
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, level);
  }
  ID3D11Texture3D_Release(staging);
  return texel;
}

static void test_mip_layers(void) {
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps_array = NULL, *ps_array_lod = NULL, *ps_cubes = NULL, *ps_cubes_lod = NULL, *ps_volume_lod = NULL, *ps_cube = NULL;
  ID3D11SamplerState *sampler = point_sampler();
  HRESULT hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texarray_dxbc, sizeof dx_ps_texarray_dxbc, NULL, &ps_array);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texarray_lod_dxbc, sizeof dx_ps_texarray_lod_dxbc, NULL, &ps_array_lod);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texcubearray_dxbc, sizeof dx_ps_texcubearray_dxbc, NULL, &ps_cubes);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texcubearray_lod_dxbc, sizeof dx_ps_texcubearray_lod_dxbc, NULL, &ps_cubes_lod);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_tex3d_lod_dxbc, sizeof dx_ps_tex3d_lod_dxbc, NULL, &ps_volume_lod);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_texcube_dxbc, sizeof dx_ps_texcube_dxbc, NULL, &ps_cube);
  check(SUCCEEDED(hr) && sampler, "levels and layers: shaders of arrays, cube arrays (SM 4.1) and volumes, at a level");
  if (FAILED(hr) || !sampler) goto done;

  /* An array of three layers of 8 x 8 with all four levels kept: SampleLevel 1, and views from level 1 and layer 1 (the view's layer 0 is layer 1, its level 0 level 1) */
  {
    ID3D11Texture2D *array = ml_texture(8, 3, 4, D3D11_BIND_SHADER_RESOURCE, 0);
    D3D11_TEXTURE2D_DESC got;
    memset(&got, 0, sizeof got);
    if (array) ID3D11Texture2D_GetDesc(array, &got);
    check(array && got.MipLevels == 4 && got.ArraySize == 3, "an array of three layers with its four levels");
    if (array) {
      ID3D11ShaderResourceView *whole = NULL, *part = NULL;
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, NULL, &whole);
      D3D11_SHADER_RESOURCE_VIEW_DESC sv;
      memset(&sv, 0, sizeof sv);
      sv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
      sv.Texture2DArray.MostDetailedMip = 1;
      sv.Texture2DArray.MipLevels = (UINT)-1;
      sv.Texture2DArray.FirstArraySlice = 1;
      sv.Texture2DArray.ArraySize = 2;
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, &sv, &part);
      sv.Texture2DArray.MostDetailedMip = 4;
      ID3D11ShaderResourceView *bad = NULL;
      check(whole && part && ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, &sv, &bad) == E_INVALIDARG && !bad, "views of the array: all of it, from level 1 and layer 1, none of a level it lacks");
      if (whole && part) {
        check(ml_lookup(vs, ps_array_lod, whole, sampler, 0.5f, 0.5f, 2.0f, 1) == ml_colour(1, 2), "SampleLevel 1 of layer 2 of an array");
        check(ml_lookup(vs, ps_array, part, sampler, 0.5f, 0.5f, 0.0f, 1) == ml_colour(1, 1), "a view from level 1 and layer 1: its level 0 of its layer 0");
        check(ml_lookup(vs, ps_array_lod, part, sampler, 0.5f, 0.5f, 1.0f, 1) == ml_colour(2, 2), "... and its level 1 of its layer 1");
        /* UpdateSubresource of level 2 of layer 0, sampled */
        UINT32 white[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)array, 2, NULL, white, 8, 0);
        sv.Texture2DArray.MostDetailedMip = 2, sv.Texture2DArray.FirstArraySlice = 0, sv.Texture2DArray.ArraySize = 1;
        ID3D11ShaderResourceView *level2 = NULL;
        ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, &sv, &level2);
        check(level2 && ml_lookup(vs, ps_array, level2, sampler, 0.5f, 0.5f, 0.0f, 1) == 0xFFFFFFFFu, "UpdateSubresource of a level of a layer, sampled through a view of it");
        if (level2) ID3D11ShaderResourceView_Release(level2);
        /* CopySubresourceRegion of level 1 of layer 2 into a plain texture; CopyResource of every level and layer */
        check(subresource_texel(array, 1 + 2 * 4, 4, 4) == ml_colour(1, 2), "CopySubresourceRegion of level 1 of layer 2");
        ID3D11Texture2D *copy = ml_texture(8, 3, 4, D3D11_BIND_SHADER_RESOURCE, 0);
        if (copy) {
          UINT32 black[64];
          for (int i = 0; i < 64; ++i) black[i] = 0xFF000000u;
          for (UINT sub = 0; sub < 12; ++sub) ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)copy, sub, NULL, black, 32, 0);
          ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)copy, (ID3D11Resource *)array);
          int same = 1;
          for (UINT layer = 0; layer < 3; ++layer)
            for (UINT level = 1; level < 4; ++level) same &= subresource_texel(copy, level + layer * 4, 8 >> level, 8 >> level) == (level == 2 && layer == 0 ? 0xFFFFFFFFu : ml_colour(level, layer));
          check(same, "CopyResource of an array: every level of every layer");
          ID3D11Texture2D_Release(copy);
        }
      }
      if (whole) ID3D11ShaderResourceView_Release(whole);
      if (part) ID3D11ShaderResourceView_Release(part);
      ID3D11Texture2D_Release(array);
    }
  }

  /* A cube array of two cubes (12 faces) with two levels: cube 1's +Z face, and its level 1; a cube view of the second cube */
  {
    ID3D11Texture2D *cubes = ml_texture(4, 12, 2, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_TEXTURECUBE);
    ID3D11ShaderResourceView *view = NULL, *second = NULL;
    if (cubes) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)cubes, NULL, &view);
    D3D11_SHADER_RESOURCE_VIEW_DESC got;
    memset(&got, 0, sizeof got);
    if (view) ID3D11ShaderResourceView_GetDesc(view, &got);
    check(cubes && view && got.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBEARRAY && got.TextureCubeArray.NumCubes == 2, "an array of two cubes and its TEXTURECUBEARRAY view");
    if (view) {
      check(ml_lookup(vs, ps_cubes, view, sampler, 0.55f, 0.57f, 1.0f, 0.1f) == ml_colour(0, 10), "a cube array sampled: +Z of cube 1");
      check(ml_lookup(vs, ps_cubes_lod, view, sampler, 0.55f, 0.57f, 1.0f, 0.1f) == ml_colour(1, 10), "... SampleLevel 1 of it");
      D3D11_SHADER_RESOURCE_VIEW_DESC sv;
      memset(&sv, 0, sizeof sv);
      sv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
      sv.TextureCube.MipLevels = (UINT)-1;
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)cubes, &sv, &second);
      check(second && ml_lookup(vs, ps_cube, second, sampler, 0.1f, 0.15f, 1.0f, 1) == ml_colour(0, 4), "a cube view of a cube array: its first cube");
      ID3D11ShaderResourceView_Release(view);
    }
    if (second) ID3D11ShaderResourceView_Release(second);
    if (cubes) ID3D11Texture2D_Release(cubes);
  }

  /* A volume of 4 x 4 x 4 with its three levels (level 1 two slices deep); then GenerateMips of a volume of levels (2 x 2 x 2 boxes) */
  {
    static UINT32 l0[64], l1[8], l2[1];
    for (int i = 0; i < 64; ++i) l0[i] = ml_colour(0, i / 16);
    for (int i = 0; i < 8; ++i) l1[i] = ml_colour(1, i / 4);
    l2[0] = ml_colour(2, 0);
    const D3D11_SUBRESOURCE_DATA initial[3] = {{l0, 16, 64}, {l1, 8, 16}, {l2, 4, 4}};
    D3D11_TEXTURE3D_DESC desc = {4, 4, 4, 3, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture3D *volume = NULL;
    ID3D11ShaderResourceView *view = NULL;
    hr = ID3D11Device_CreateTexture3D(g_device, &desc, initial, &volume);
    D3D11_TEXTURE3D_DESC got;
    memset(&got, 0, sizeof got);
    if (volume) { ID3D11Texture3D_GetDesc(volume, &got); ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)volume, NULL, &view); }
    check(SUCCEEDED(hr) && view && got.MipLevels == 3, "a volume with its three levels");
    if (view) {
      check(ml_lookup(vs, ps_volume_lod, view, sampler, 0.5f, 0.5f, 0.75f, 1) == ml_colour(1, 1), "SampleLevel 1 of a volume: the second of its two slices there");
      ID3D11ShaderResourceView_Release(view);
    }
    if (volume) ID3D11Texture3D_Release(volume);
    /* (slices 0 and 1 blue, 2 and 3 black: level 1's first slice blue, its second black; level 2 the average) */
    for (int i = 0; i < 64; ++i) l0[i] = i < 32 ? 0xFF0000FFu : 0xFF000000u;
    D3D11_TEXTURE3D_DESC made = {4, 4, 4, 3, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS};
    ID3D11Texture3D *chain = NULL;
    ID3D11ShaderResourceView *chain_view = NULL;
    ID3D11Device_CreateTexture3D(g_device, &made, NULL, &chain);
    if (chain) {
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)chain, 0, NULL, l0, 16, 64);
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)chain, NULL, &chain_view);
    }
    if (chain_view) ID3D11DeviceContext_GenerateMips(g_context, chain_view);
    const UINT32 a = chain ? ml_volume_texel(chain, 4, 4, 3, 1, 0, 0, 0) : 0, b = chain ? ml_volume_texel(chain, 4, 4, 3, 1, 1, 1, 1) : 0, c = chain ? ml_volume_texel(chain, 4, 4, 3, 2, 0, 0, 0) : 0;
    if (!(a == 0xFF0000FFu && b == 0xFF000000u && (c == 0xFF000080u || c == 0xFF00007Fu))) printf("d3d11test: (a volume's levels: %08x %08x %08x)\n", (unsigned)a, (unsigned)b, (unsigned)c);
    check(chain_view && a == 0xFF0000FFu && b == 0xFF000000u && (c == 0xFF000080u || c == 0xFF00007Fu), "GenerateMips of a volume: 2 x 2 x 2 boxes, level after level");
    if (chain_view) ID3D11ShaderResourceView_Release(chain_view);
    if (chain) ID3D11Texture3D_Release(chain);
  }

  /* Render targets and depth buffers of levels drawn into directly: a clear of layer 1 of level 1 of an array, a draw into level 2 of layer 0 with a depth buffer of its level */
  {
    ID3D11Texture2D *targets = ml_texture(32, 2, 3, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0);
    D3D11_TEXTURE2D_DESC dd = {16, 16, 2, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    ID3D11Texture2D *depth = NULL;
    ID3D11Device_CreateTexture2D(g_device, &dd, NULL, &depth);
    D3D11_TEXTURE2D_DESC got;
    memset(&got, 0, sizeof got);
    if (depth) ID3D11Texture2D_GetDesc(depth, &got);
    check(targets && depth && got.MipLevels == 2, "a render target array of levels, a depth buffer of two levels");
    if (targets && depth) {
      D3D11_RENDER_TARGET_VIEW_DESC rd;
      memset(&rd, 0, sizeof rd);
      rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
      rd.Texture2DArray.MipSlice = 1;
      rd.Texture2DArray.FirstArraySlice = 1;
      rd.Texture2DArray.ArraySize = 1;
      ID3D11RenderTargetView *layer1 = NULL, *level2 = NULL;
      ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)targets, &rd, &layer1);
      rd.Texture2DArray.MipSlice = 2;
      rd.Texture2DArray.FirstArraySlice = 0;
      ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)targets, &rd, &level2);
      D3D11_DEPTH_STENCIL_VIEW_DESC dv;
      memset(&dv, 0, sizeof dv);
      dv.Format = DXGI_FORMAT_D32_FLOAT;
      dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
      dv.Texture2D.MipSlice = 1;
      ID3D11DepthStencilView *dsv = NULL;
      ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, &dv, &dsv);
      check(layer1 && level2 && dsv, "views of a level of a layer to draw into, and of level 1 of the depth buffer");
      if (layer1 && level2 && dsv) {
        const float red[4] = {1, 0, 0, 1}, black[4] = {0, 0, 0, 1};
        ID3D11DeviceContext_ClearRenderTargetView(g_context, layer1, red);
        check(subresource_texel(targets, 1 + 1 * 3, 16, 16) == 0xFFFF0000u && subresource_texel(targets, 1, 16, 16) == ml_colour(1, 0) && subresource_texel(targets, 0 + 1 * 3, 32, 32) == ml_colour(0, 1),
              "a clear of layer 1 of level 1: that subresource alone");
        ID3D11DeviceContext_ClearRenderTargetView(g_context, level2, black);
        ID3D11DeviceContext_ClearDepthStencilView(g_context, dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        const VertexF tri[3] = {{-0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.8f, -0.8f, 0.5f, 0, 1, 0, 1}, {0.0f, 0.8f, 0.5f, 0, 1, 0, 1}};
        ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, tri, sizeof tri);
        D3D11_VIEWPORT vp = {0, 0, 8, 8, 0, 1};
        begin(NULL);
        ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &level2, dsv);
        ID3D11DeviceContext_RSSetViewports(g_context, 1, &vp);
        bind_floats(vertices);
        ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
        ID3D11DeviceContext_Draw(g_context, 3, 0);
        begin(NULL);
        D3D11_TEXTURE2D_DESC sd = {8, 8, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        ID3D11Texture2D *staging = NULL;
        UINT32 middle = 0, corner = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &sd, NULL, &staging))) {
          ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)staging, 0, 0, 0, 0, (ID3D11Resource *)targets, 2, NULL);
          D3D11_MAPPED_SUBRESOURCE mapped;
          if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) {
            memcpy(&middle, (const BYTE *)mapped.pData + 4 * mapped.RowPitch + 4 * 4, 4);
            memcpy(&corner, mapped.pData, 4);
            ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
          }
          ID3D11Texture2D_Release(staging);
        }
        if (!(middle == 0xFF00FF00u && corner == 0xFF000000u)) printf("d3d11test: (level 2 drawn: middle %08x, corner %08x)\n", (unsigned)middle, (unsigned)corner);
        check(middle == 0xFF00FF00u && corner == 0xFF000000u && subresource_texel(targets, 2 + 1 * 3, 8, 8) == ml_colour(2, 1), "a draw into level 2 of layer 0 with a depth buffer's level 1");
        if (vertices) ID3D11Buffer_Release(vertices);
      }
      if (dsv) ID3D11DepthStencilView_Release(dsv);
      if (level2) ID3D11RenderTargetView_Release(level2);
      if (layer1) ID3D11RenderTargetView_Release(layer1);
    }
    if (depth) ID3D11Texture2D_Release(depth);
    if (targets) ID3D11Texture2D_Release(targets);
  }

  /* GenerateMips of an array: each layer its own chain, only the view's layers */
  {
    ID3D11Texture2D *array = ml_texture(4, 2, 3, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_GENERATE_MIPS);
    ID3D11ShaderResourceView *layer1 = NULL;
    if (array) {
      UINT32 grey[16];
      for (int i = 0; i < 16; ++i) grey[i] = 0xFF404040u;
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)array, 0 + 1 * 3, NULL, grey, 16, 0);
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)array, 0, NULL, grey, 16, 0);
      D3D11_SHADER_RESOURCE_VIEW_DESC sv;
      memset(&sv, 0, sizeof sv);
      sv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
      sv.Texture2DArray.MipLevels = (UINT)-1;
      sv.Texture2DArray.FirstArraySlice = 1;
      sv.Texture2DArray.ArraySize = 1;
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, &sv, &layer1);
    }
    if (layer1) ID3D11DeviceContext_GenerateMips(g_context, layer1);
    check(layer1 && subresource_texel(array, 2 + 1 * 3, 1, 1) == 0xFF404040u && subresource_texel(array, 2, 1, 1) == ml_colour(2, 0), "GenerateMips of a view of layer 1 of an array: that layer's levels alone");
    if (layer1) ID3D11ShaderResourceView_Release(layer1);
    if (array) ID3D11Texture2D_Release(array);
  }

  /* Unordered access to the faces of level 1 of a cube (a TEXTURE2DARRAY view of its six faces; cs_uav_array writes (x / 8, y / 8, face / 6, 1)) */
  {
    D3D11_TEXTURE2D_DESC cd = {16, 16, 2, 6, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
    ID3D11Texture2D *cube = NULL;
    ID3D11Device_CreateTexture2D(g_device, &cd, NULL, &cube);
    ID3D11ComputeShader *fill = NULL;
    ID3D11Device_CreateComputeShader(g_device, dx_cs_uav_array_dxbc, sizeof dx_cs_uav_array_dxbc, NULL, &fill);
    ID3D11UnorderedAccessView *faces = NULL;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u;
    memset(&u, 0, sizeof u);
    u.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
    u.Texture2DArray.MipSlice = 1;
    u.Texture2DArray.ArraySize = 6;
    if (cube) ID3D11Device_CreateUnorderedAccessView(g_device, (ID3D11Resource *)cube, &u, &faces);
    check(cube && fill && faces, "a cube with unordered access, a view of the faces of its level 1");
    if (cube && fill && faces) {
      ID3D11DeviceContext_CSSetShader(g_context, fill, NULL, 0);
      ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 1, &faces, NULL);
      ID3D11DeviceContext_Dispatch(g_context, 1, 1, 6);
      ID3D11UnorderedAccessView *none = NULL;
      ID3D11DeviceContext_CSSetUnorderedAccessViews(g_context, 0, 1, &none, NULL);
      /* (R8G8B8A8 as a word: 0xAABBGGRR; texel (0, 0) of face 3 at level 1 is (0, 0, 0.5, 1), of face 0 (0, 0, 0, 1); level 0 is as it was) */
      const UINT32 face3 = subresource_texel(cube, 1 + 3 * 2, 8, 8), face0 = subresource_texel(cube, 1 + 0 * 2, 8, 8), level0 = subresource_texel(cube, 0 + 3 * 2, 16, 16);
      const int half_ok = face3 == 0xFF800000u || face3 == 0xFF7F0000u;      /* (0.5 as a byte: a GPU may round it down) */
      if (!half_ok || face0 != 0xFF000000u || level0 != 0) printf("d3d11test: (the cube's faces: %08x %08x, level 0 %08x)\n", (unsigned)face3, (unsigned)face0, (unsigned)level0);
      check(half_ok && face0 == 0xFF000000u && level0 == 0, "the faces of level 1 of a cube written by a compute shader");
    }
    if (faces) ID3D11UnorderedAccessView_Release(faces);
    if (fill) ID3D11ComputeShader_Release(fill);
    if (cube) ID3D11Texture2D_Release(cube);
  }
done:
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (ps_array) ID3D11PixelShader_Release(ps_array);
  if (ps_array_lod) ID3D11PixelShader_Release(ps_array_lod);
  if (ps_cubes) ID3D11PixelShader_Release(ps_cubes);
  if (ps_cubes_lod) ID3D11PixelShader_Release(ps_cubes_lod);
  if (ps_volume_lod) ID3D11PixelShader_Release(ps_volume_lod);
  if (ps_cube) ID3D11PixelShader_Release(ps_cube);
  if (vs) ID3D11VertexShader_Release(vs);
  begin(NULL);
}

static void test_render_to_levels(void) {
  D3D11_TEXTURE2D_DESC desc = {8, 8, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0,
                               D3D11_RESOURCE_MISC_GENERATE_MIPS};
  ID3D11Texture2D *texture = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &texture);
  D3D11_TEXTURE2D_DESC back;
  memset(&back, 0, sizeof back);
  if (texture) ID3D11Texture2D_GetDesc(texture, &back);
  IDXGISurface *surface = NULL;
  if (texture) ID3D11Texture2D_QueryInterface(texture, &IID_IDXGISurface, (void **)&surface);
  check(SUCCEEDED(hr) && back.MipLevels == 4 && !surface, "a render target of all its levels (MipLevels 0: 4 of them), no IDXGISurface");
  if (surface) IDXGISurface_Release(surface);
  if (!texture) return;
  D3D11_RENDER_TARGET_VIEW_DESC rd;
  memset(&rd, 0, sizeof rd);
  rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  ID3D11RenderTargetView *level0 = NULL, *level1 = NULL;
  ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)texture, &rd, &level0);
  rd.Texture2D.MipSlice = 1;
  ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)texture, &rd, &level1);
  rd.Texture2D.MipSlice = 4;
  ID3D11RenderTargetView *none = NULL;
  check(level0 && level1 && ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)texture, &rd, &none) == E_INVALIDARG && !none,
        "render target views of level 0 and level 1 (and none of a level it does not have)");
  if (!level0 || !level1) return;
  const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, level0, red);
  ID3D11DeviceContext_ClearRenderTargetView(g_context, level1, green);
  check(subresource_texel(texture, 0, 8, 8) == 0xFF0000FFu && subresource_texel(texture, 1, 4, 4) == 0xFF00FF00u, "a clear of level 0 and one of level 1, each in its level");

  /* drawn into level 1 (a triangle covering it), then sampled through a view of the texture */
  const VertexF big[3] = {{-1, -1, 0.5f, 0.1f, 0.1f, 1, 1}, {3, -1, 0.5f, 0.1f, 0.1f, 1, 1}, {-1, 3, 0.5f, 0.1f, 0.1f, 1, 1}};
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, big, sizeof big);
  D3D11_VIEWPORT vp = {0, 0, 4, 4, 0, 1};
  begin(NULL);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &level1, NULL);
  ID3D11DeviceContext_RSSetViewports(g_context, 1, &vp);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  const UINT32 drawn = subresource_texel(texture, 1, 4, 4);
  check(drawn == 0xFFFF1A1Au || drawn == 0xFFFF1919u, "a draw into level 1 (its colour (0.1, 0.1, 1))");
  if (!(drawn == 0xFFFF1A1Au || drawn == 0xFFFF1919u)) printf("d3d11test: (level 1 after the draw: %08x)\n", (unsigned)drawn);

  /* GenerateMips: level 0 half red, half blue; the 1 x 1 level is their average (in linear colour: R8G8B8A8_UNORM is linear) */
  const D3D11_RECT right = {4, 0, 8, 8};
  ID3D11DeviceContext_ClearRenderTargetView(g_context, level0, red);
  ID3D11DeviceContext1 *context1 = NULL;
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext1, (void **)&context1);
  if (context1) { ID3D11DeviceContext1_ClearView(context1, (ID3D11View *)level0, blue, &right, 1); ID3D11DeviceContext1_Release(context1); }
  ID3D11ShaderResourceView *view = NULL;
  ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view);
  if (view) ID3D11DeviceContext_GenerateMips(g_context, view);
  const UINT32 top = subresource_texel(texture, 3, 1, 1), half = subresource_texel(texture, 1, 4, 4);
  if (!(top == 0xFF800080u || top == 0xFF7F007Fu)) printf("d3d11test: (the top level after GenerateMips: %08x; level 1 %08x)\n", (unsigned)top, (unsigned)half);
  check(view && (top == 0xFF800080u || top == 0xFF7F007Fu) && half == 0xFF0000FFu, "GenerateMips: each level the average of the one before");
  UINT support = 0;
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
  check((support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) != 0, "CheckFormatSupport: MIP_AUTOGEN");

  /* an array of two to draw into: a clear of layer 1; a cube: a clear of face 3 */
  D3D11_TEXTURE2D_DESC array_desc = {4, 4, 1, 2, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *array = NULL, *cube = NULL;
  ID3D11Device_CreateTexture2D(g_device, &array_desc, NULL, &array);
  array_desc.ArraySize = 6;
  array_desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
  ID3D11Device_CreateTexture2D(g_device, &array_desc, NULL, &cube);
  memset(&rd, 0, sizeof rd);
  rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
  rd.Texture2DArray.FirstArraySlice = 1;
  rd.Texture2DArray.ArraySize = 1;
  ID3D11RenderTargetView *layer1 = NULL, *face3 = NULL;
  if (array) ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)array, &rd, &layer1);
  rd.Texture2DArray.FirstArraySlice = 3;
  if (cube) ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)cube, &rd, &face3);
  if (layer1) ID3D11DeviceContext_ClearRenderTargetView(g_context, layer1, blue);
  if (face3) ID3D11DeviceContext_ClearRenderTargetView(g_context, face3, green);
  check(layer1 && subresource_texel(array, 1, 4, 4) == 0xFFFF0000u && subresource_texel(array, 0, 4, 4) == 0, "an array to draw into: layer 1 cleared, layer 0 as it was");
  check(face3 && subresource_texel(cube, 3, 4, 4) == 0xFF00FF00u && subresource_texel(cube, 2, 4, 4) == 0, "a cube to draw into: face 3 cleared");
  if (face3) ID3D11RenderTargetView_Release(face3);
  if (layer1) ID3D11RenderTargetView_Release(layer1);
  if (cube) ID3D11Texture2D_Release(cube);
  if (array) ID3D11Texture2D_Release(array);
  if (view) ID3D11ShaderResourceView_Release(view);
  ID3D11Buffer_Release(vertices);
  ID3D11RenderTargetView_Release(level1);
  ID3D11RenderTargetView_Release(level0);
  ID3D11Texture2D_Release(texture);
}

/* Direct3D 11.2 - 11.3 features: tiled resources (tier 1), CPU access to default textures and their layouts, conservative rasterization; the other exports of d3d11.dll and
 * IDXGIDevice::CreateSurface. */
static UINT pdep32(UINT v, UINT mask) {
  UINT out = 0;
  for (UINT bit = 1; mask; bit <<= 1) {
    const UINT lowest = mask & (0u - mask);
    if (v & bit) out |= lowest;
    mask &= mask - 1;
  }
  return out;
}
/* A 2D texture's first level (w x h, 4 bytes a texel), by way of a staging texture. */
static int read_texture(ID3D11Texture2D *texture, UINT w, UINT h, UINT32 *out) {
  D3D11_TEXTURE2D_DESC desc;
  ID3D11Texture2D_GetDesc(texture, &desc);
  desc.MipLevels = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ID3D11Texture2D *staging = NULL;
  if (FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &staging)) || !staging) return 0;
  ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)staging, 0, 0, 0, 0, (ID3D11Resource *)texture, 0, NULL);
  D3D11_MAPPED_SUBRESOURCE mapped;
  int ok = SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData;
  if (ok) {
    for (UINT y = 0; y < h; ++y) memcpy(out + (size_t)y * w, (const BYTE *)mapped.pData + (size_t)y * mapped.RowPitch, (size_t)w * 4);
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
  }
  ID3D11Texture2D_Release(staging);
  return ok;
}

static void test_tiled_resources(ID3D11Device5 *d5, ID3D11DeviceContext4 *c4) {
  const UINT TILE = 65536;
  /* a tile pool of two tiles; its size is a whole number of tiles */
  D3D11_BUFFER_DESC pd = {2 * TILE, D3D11_USAGE_DEFAULT, 0, 0, D3D11_RESOURCE_MISC_TILE_POOL, 0};
  ID3D11Buffer *pool = NULL, *bad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateBuffer(d5, &pd, NULL, &pool)) && pool, "CreateBuffer: a tile pool of two tiles");
  pd.ByteWidth = TILE + 4;
  check(ID3D11Device5_CreateBuffer(d5, &pd, NULL, &bad) == E_INVALIDARG && !bad, "CreateBuffer refuses a tile pool that is not whole tiles");
  pd.ByteWidth = TILE;
  pd.MiscFlags = D3D11_RESOURCE_MISC_TILE_POOL | D3D11_RESOURCE_MISC_TILED;
  check(ID3D11Device5_CreateBuffer(d5, &pd, NULL, &bad) == E_INVALIDARG && !bad, "CreateBuffer refuses TILED with TILE_POOL");
  if (!pool) return;
  check(ID3D11DeviceContext4_ResizeTilePool(c4, pool, TILE + 1) == E_INVALIDARG, "ResizeTilePool refuses a size that is not whole tiles");

  /* a tiled buffer of three tiles: unmapped tiles read as zero; tiles 1 and 2 on one tile of the pool (REUSE_SINGLE_TILE) */
  D3D11_BUFFER_DESC bd = {3 * TILE, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED, 0};
  ID3D11Buffer *tb = NULL;
  BYTE *bytes = malloc(4 * TILE), *back = malloc(4 * TILE);
  D3D11_SUBRESOURCE_DATA initial = {bytes, 0, 0};
  check(ID3D11Device5_CreateBuffer(d5, &bd, &initial, &bad) == E_INVALIDARG && !bad, "CreateBuffer refuses a tiled buffer with initial data");
  check(SUCCEEDED(ID3D11Device5_CreateBuffer(d5, &bd, NULL, &tb)) && tb, "CreateBuffer: a tiled buffer of three tiles");
  if (tb && bytes && back) {
    UINT total = 0, subs = 4;
    D3D11_PACKED_MIP_DESC packed;
    D3D11_TILE_SHAPE shape;
    ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)tb, &total, &packed, &shape, &subs, 0, NULL);
    check(total == 3 && subs == 1, "GetResourceTiling of the tiled buffer: three tiles, one subresource tiling");
    memset(back, 0xEE, 3 * TILE);
    check(read_buffer(tb, back, 3 * TILE) && back[0] == 0 && back[3 * TILE - 1] == 0, "a tiled buffer with nothing mapped reads as zeros");
    /* (tile 0 on pool tile 1; tiles 1 and 2 on pool tile 0) */
    const D3D11_TILED_RESOURCE_COORDINATE starts[2] = {{0, 0, 0, 0}, {1, 0, 0, 0}};
    const D3D11_TILE_REGION_SIZE sizes[2] = {{1, FALSE, 0, 0, 0}, {2, FALSE, 0, 0, 0}};
    const UINT flags[2] = {0, D3D11_TILE_RANGE_REUSE_SINGLE_TILE}, pool_starts[2] = {1, 0}, counts[2] = {1, 2};
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tb, 2, starts, sizes, pool, 2, flags, pool_starts, counts, 0)), "UpdateTileMappings of a tiled buffer");
    const UINT too_many[2] = {1, 3};
    check(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tb, 2, starts, sizes, pool, 2, flags, pool_starts, too_many, 0) == E_INVALIDARG,
          "UpdateTileMappings refuses ranges of more tiles than the regions have");
    const UINT beyond[2] = {2, 0};
    check(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tb, 2, starts, sizes, pool, 2, flags, beyond, counts, 0) == E_INVALIDARG,
          "UpdateTileMappings refuses a range beyond the pool");
    for (UINT i = 0; i < 2 * TILE; ++i) bytes[i] = (BYTE)(i * 7 + (i >> 16) * 3);
    const D3D11_BOX first_two = {0, 0, 0, 2 * TILE, 1, 1};
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)tb, 0, &first_two, bytes, 0, 0);
    memset(back, 0xEE, 3 * TILE);
    check(read_buffer(tb, back, 3 * TILE) && memcmp(back, bytes, 2 * TILE) == 0, "the mapped tiles of a tiled buffer hold what was written");    check(memcmp(back + 2 * TILE, bytes + TILE, TILE) == 0, "two tiles on one tile of the pool: the third shows what the second was given");
    /* CopyTileMappings: tile 2 takes tile 0's place in the pool */
    const D3D11_TILED_RESOURCE_COORDINATE t2 = {2, 0, 0, 0}, t0 = {0, 0, 0, 0};
    const D3D11_TILE_REGION_SIZE one = {1, FALSE, 0, 0, 0};
    check(SUCCEEDED(ID3D11DeviceContext4_CopyTileMappings(c4, (ID3D11Resource *)tb, &t2, (ID3D11Resource *)tb, &t0, &one, 0)), "CopyTileMappings");
    read_buffer(tb, back, 3 * TILE);
    check(memcmp(back + 2 * TILE, bytes, TILE) == 0, "after CopyTileMappings the third tile shows the first's");
    /* unmapping (a NULL range): zeros again */
    const UINT null_flag = D3D11_TILE_RANGE_NULL;
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tb, 1, &t0, &one, NULL, 1, &null_flag, NULL, NULL, 0)), "UpdateTileMappings: a NULL range");
    read_buffer(tb, back, 3 * TILE);
    check(back[0] == 0 && back[TILE - 1] == 0 && memcmp(back + TILE, bytes + TILE, TILE) == 0, "an unmapped tile reads as zero; the others keep theirs");
    /* UpdateTiles and CopyTiles: what one puts in, the other gives back */
    for (UINT i = 0; i < TILE; ++i) bytes[i] = (BYTE)(255 - (i % 251));
    ID3D11DeviceContext4_UpdateTiles(c4, (ID3D11Resource *)tb, &t2, &one, bytes, 0);
    ID3D11Buffer *linear = make_buffer(0, D3D11_USAGE_DEFAULT, 0, NULL, 2 * TILE);
    if (linear) {
      ID3D11DeviceContext4_CopyTiles(c4, (ID3D11Resource *)tb, &t2, &one, linear, TILE, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
      read_buffer(linear, back, 2 * TILE);
      check(memcmp(back + TILE, bytes, TILE) == 0, "UpdateTiles, then CopyTiles into a buffer gives the tile back");
      ID3D11Buffer_Release(linear);
    }
    /* ResizeTilePool grows the pool (its description too) */
    check(SUCCEEDED(ID3D11DeviceContext4_ResizeTilePool(c4, pool, 4 * TILE)), "ResizeTilePool to four tiles");
    D3D11_BUFFER_DESC got;
    ID3D11Buffer_GetDesc(pool, &got);
    check(got.ByteWidth == 4 * TILE, "the pool's description has its new size");
    ID3D11Buffer_Release(tb);
  }

  /* a tiled texture: 256 x 256 RGBA8 is four tiles of 128 x 128 */
  D3D11_TEXTURE2D_DESC td = {256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
  ID3D11Texture2D *tt = NULL, *tbad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &tt)) && tt, "CreateTexture2D: a tiled texture");
  td.Format = DXGI_FORMAT_NV12;
  check(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &tbad) == E_INVALIDARG && !tbad, "CreateTexture2D refuses a tiled NV12 texture");
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  check(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &tbad) == E_INVALIDARG && !tbad, "CreateTexture2D refuses a tiled texture the CPU reads");
  D3D11_TEXTURE1D_DESC od = {256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
  ID3D11Texture1D *obad = NULL;
  check(ID3D11Device5_CreateTexture1D(d5, &od, NULL, &obad) == E_INVALIDARG && !obad, "CreateTexture1D refuses a tiled texture (never tiled)");
  UINT32 *texels = malloc(256 * 256 * 4), *seen = malloc(256 * 256 * 4);
  if (tt && texels && seen) {
    UINT total = 0, subs = 1;
    D3D11_PACKED_MIP_DESC packed;
    D3D11_TILE_SHAPE shape;
    D3D11_SUBRESOURCE_TILING tiling;
    memset(&tiling, 0, sizeof tiling);
    ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)tt, &total, &packed, &shape, &subs, 0, &tiling);
    check(total == 4 && subs == 1 && shape.WidthInTexels == 128 && shape.HeightInTexels == 128 && tiling.WidthInTiles == 2 && tiling.HeightInTiles == 2 &&
          tiling.StartTileIndexInOverallResource == 0 && packed.NumStandardMips == 1,
          "GetResourceTiling of the tiled texture: 2 x 2 tiles of 128 x 128 texels");
    const D3D11_TILED_RESOURCE_COORDINATE origin = {0, 0, 0, 0};
    const D3D11_TILE_REGION_SIZE all = {4, FALSE, 0, 0, 0};
    const UINT count = 4;
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tt, 1, &origin, &all, pool, 1, NULL, NULL, &count, 0)),
          "UpdateTileMappings: the texture's four tiles on the pool's");
    for (UINT y = 0; y < 256; ++y)
      for (UINT x = 0; x < 256; ++x) texels[y * 256 + x] = 0xFF000000u | (x << 8) | y | ((x ^ y) << 16);
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)tt, 0, NULL, texels, 256 * 4, 0);
    check(read_texture(tt, 256, 256, seen) && memcmp(seen, texels, 256 * 256 * 4) == 0, "a tiled texture holds what UpdateSubresource wrote");
    /* the second tile (the upper right one) unmapped by a box region: its texels read as zero */
    const D3D11_TILED_RESOURCE_COORDINATE upper_right = {1, 0, 0, 0};
    const D3D11_TILE_REGION_SIZE box = {1, TRUE, 1, 1, 1};
    const UINT null_flag = D3D11_TILE_RANGE_NULL;
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)tt, 1, &upper_right, &box, NULL, 1, &null_flag, NULL, NULL, 0)), "UpdateTileMappings of a box region");
    read_texture(tt, 256, 256, seen);
    check(seen[10 * 256 + 200] == 0 && seen[10 * 256 + 10] == texels[10 * 256 + 10] && seen[200 * 256 + 200] == texels[200 * 256 + 200],
          "the unmapped tile reads as zero, the others keep their texels");
    /* CopyTiles out of the lower left tile and UpdateTiles into the lower right: the texels move with it */
    BYTE *tile = malloc(TILE);
    ID3D11Buffer *linear = make_buffer(0, D3D11_USAGE_DEFAULT, 0, NULL, TILE);
    if (tile && linear) {
      const D3D11_TILED_RESOURCE_COORDINATE lower_left = {0, 1, 0, 0}, lower_right = {1, 1, 0, 0};
      const D3D11_TILE_REGION_SIZE one = {1, FALSE, 0, 0, 0};
      ID3D11DeviceContext4_CopyTiles(c4, (ID3D11Resource *)tt, &lower_left, &one, linear, 0, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
      check(read_buffer(linear, tile, TILE), "CopyTiles of a texture's tile into a buffer");
      ID3D11DeviceContext4_UpdateTiles(c4, (ID3D11Resource *)tt, &lower_right, &one, tile, 0);
      read_texture(tt, 256, 256, seen);
      check(seen[200 * 256 + 200] == texels[200 * 256 + 72] && seen[255 * 256 + 128] == texels[255 * 256], "UpdateTiles of those bytes puts the lower left tile's texels on the lower right");
      /* through a buffer of the GPU's memory too */
      D3D11_BUFFER_DESC gd = {TILE, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
      ID3D11Buffer *gpu = NULL;
      ID3D11Device5_CreateBuffer(d5, &gd, NULL, &gpu);
      if (gpu) {
        ID3D11DeviceContext4_CopyTiles(c4, (ID3D11Resource *)tt, &lower_left, &one, gpu, 0, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
        BYTE *again = malloc(TILE);
        check(again && read_buffer(gpu, again, TILE) && memcmp(again, tile, TILE) == 0, "CopyTiles into a buffer of the GPU's memory: the same bytes");
        free(again);
        ID3D11Buffer_Release(gpu);
      }
    }
    if (linear) ID3D11Buffer_Release(linear);
    free(tile);
    /* a deferred context records the tile calls; they run when its list is executed */
    ID3D11DeviceContext *deferred = NULL;
    ID3D11Device5_CreateDeferredContext(d5, 0, &deferred);
    ID3D11DeviceContext2 *deferred2 = NULL;
    if (deferred) ID3D11DeviceContext_QueryInterface(deferred, &IID_ID3D11DeviceContext2, (void **)&deferred2);
    if (deferred2) {
      const D3D11_TILED_RESOURCE_COORDINATE upper_left = {0, 0, 0, 0};
      const D3D11_TILE_REGION_SIZE one = {1, FALSE, 0, 0, 0};
      check(SUCCEEDED(ID3D11DeviceContext2_UpdateTileMappings(deferred2, (ID3D11Resource *)tt, 1, &upper_left, &one, NULL, 1, &null_flag, NULL, NULL, 0)),
            "a deferred context records UpdateTileMappings");
      check(ID3D11DeviceContext2_ResizeTilePool(deferred2, pool, 3) == E_INVALIDARG, "a deferred context checks ResizeTilePool as it records");
      read_texture(tt, 256, 256, seen);
      check(seen[10 * 256 + 10] == texels[10 * 256 + 10], "nothing recorded runs before the list is executed");
      ID3D11CommandList *list = NULL;
      if (SUCCEEDED(ID3D11DeviceContext2_FinishCommandList(deferred2, FALSE, &list)) && list) {
        ID3D11DeviceContext_ExecuteCommandList(g_context, list, FALSE);
        ID3D11CommandList_Release(list);
      }
      read_texture(tt, 256, 256, seen);
      check(seen[10 * 256 + 10] == 0 && seen[200 * 256 + 10] == texels[200 * 256 + 10], "the recorded UpdateTileMappings ran with the list");
      ID3D11DeviceContext2_Release(deferred2);
    }
    if (deferred) ID3D11DeviceContext_Release(deferred);
    /* a texture of levels: the small ones are packed */
    D3D11_TEXTURE2D_DESC md = {256, 256, 0, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
    ID3D11Texture2D *mips = NULL;
    if (SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &md, NULL, &mips)) && mips) {
      UINT mtotal = 0, msubs = 9;
      D3D11_PACKED_MIP_DESC mpacked;
      ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)mips, &mtotal, &mpacked, NULL, &msubs, 0, NULL);
      check(msubs == 9 && mpacked.NumStandardMips == 2 && mpacked.NumPackedMips == 7 && mtotal == 4 + 1 + mpacked.NumTilesForPackedMips,
            "GetResourceTiling of a tiled texture of levels: two standard levels, seven packed");
      ID3D11Texture2D_Release(mips);
    } else {
      check(0, "CreateTexture2D: a tiled texture of levels");
    }
    ID3D11Texture2D_Release(tt);
  }
  free(texels);
  free(seen);
  free(bytes);
  free(back);
  ID3D11Buffer_Release(pool);
}

/* Tiled resources tiers 2 and 3 (Direct3D 11.3): the tier per device (3 on the CPU renderer, 1 on virgl, whose shaders have no residency feedback), tiled volumes (tier 3), arrays
 * (none with packed levels: Direct3D 11 has no tier 4), residency feedback and a lookup's clamp in shaders (tier 2), ResizeTilePool down to nothing and back. */
static void test_tiled_tiers(ID3D11Device5 *d5, ID3D11DeviceContext4 *c4) {
  const UINT TILE = 65536;
  int residency = 0;
  IDXGIDevice *dxgi = NULL;
  if (SUCCEEDED(ID3D11Device5_QueryInterface(d5, &IID_IDXGIDevice, (void **)&dxgi)) && dxgi) {
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter1 *a1 = NULL;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) && adapter) {
      DXGI_ADAPTER_DESC1 ad;
      memset(&ad, 0, sizeof ad);
      if (SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&a1)) && a1) {
        IDXGIAdapter1_GetDesc1(a1, &ad);
        IDXGIAdapter1_Release(a1);
      }
      residency = (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || wcsstr(ad.Description, L"Venus") != NULL;   /* (Venus: sparse images, as the CPU renderer's tier) */
      IDXGIAdapter_Release(adapter);
    }
    IDXGIDevice_Release(dxgi);
  }
  const D3D11_TILED_RESOURCES_TIER want = residency ? D3D11_TILED_RESOURCES_TIER_3 : D3D11_TILED_RESOURCES_TIER_1;
  D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1;
  D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2;
  memset(&o1, 0xCC, sizeof o1);
  memset(&o2, 0xCC, sizeof o2);
  check(SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1)) && o1.TiledResourcesTier == want &&
            SUCCEEDED(ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2)) && o2.TiledResourcesTier == want,
        residency ? "tiled resources tier 3 on the CPU renderer and Venus" : "tiled resources tier 1 on a GPU without residency feedback");
  D3D11_BUFFER_DESC pd = {8 * TILE, D3D11_USAGE_DEFAULT, 0, 0, D3D11_RESOURCE_MISC_TILE_POOL, 0};
  ID3D11Buffer *pool = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateBuffer(d5, &pd, NULL, &pool)) && pool, "CreateBuffer: a tile pool of eight tiles");
  if (!pool) return;
  check(SUCCEEDED(ID3D11DeviceContext4_ResizeTilePool(c4, pool, 0)), "ResizeTilePool to no tiles at all");
  D3D11_BUFFER_DESC bd;
  ID3D11Buffer_GetDesc(pool, &bd);
  check(bd.ByteWidth == 0, "the pool's description says it has no tiles");
  check(SUCCEEDED(ID3D11DeviceContext4_ResizeTilePool(c4, pool, 8 * TILE)), "ResizeTilePool back to eight tiles");
  /* arrays: one whose levels are all at least a tile (any tier), one with packed levels (no tier of Direct3D 11) */
  D3D11_TEXTURE2D_DESC ad = {256, 256, 2, 2, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
  ID3D11Texture2D *array = NULL, *bad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &ad, NULL, &array)) && array, "CreateTexture2D: a tiled array of two slices, levels of whole tiles");
  if (array) {
    UINT total = 0, subs = 4;
    D3D11_PACKED_MIP_DESC packed;
    D3D11_TILE_SHAPE shape;
    D3D11_SUBRESOURCE_TILING st[4];
    ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)array, &total, &packed, &shape, &subs, 0, st);
    check(total == 10 && subs == 4 && st[2].StartTileIndexInOverallResource == 5 && st[3].StartTileIndexInOverallResource == 9 && packed.NumPackedMips == 0,
          "GetResourceTiling of the array: five tiles a slice");
    ID3D11Texture2D_Release(array);
  }
  ad.Width = ad.Height = 128, ad.ArraySize = 3, ad.MipLevels = 8;
  check(ID3D11Device5_CreateTexture2D(d5, &ad, NULL, &bad) == E_INVALIDARG && !bad, "CreateTexture2D refuses a tiled array with packed levels");
  ID3D11SamplerState *sampler = point_sampler();
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps = NULL, *ps3 = NULL, *psc = NULL;
  ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  const HRESULT hr_ps = ID3D11Device_CreatePixelShader(g_device, dx_ps_tiled_dxbc, sizeof dx_ps_tiled_dxbc, NULL, &ps);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_tiled_3d_dxbc, sizeof dx_ps_tiled_3d_dxbc, NULL, &ps3);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_tiled_clamp_dxbc, sizeof dx_ps_tiled_clamp_dxbc, NULL, &psc);
  if (want >= D3D11_TILED_RESOURCES_TIER_2) check(SUCCEEDED(hr_ps) && ps && ps3 && psc, "pixel shaders of residency feedback and clamps (tier 2)");
  else check(FAILED(hr_ps) && !ps, "tier 1: a pixel shader of residency feedback is refused");
  /* a 2D texture of 256 x 256: tiles 0 and 3 on the pool, red; tiles 1 and 2 nowhere */
  D3D11_TEXTURE2D_DESC td = {256, 256, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
  ID3D11Texture2D *t = NULL;
  UINT32 *texels = malloc(256 * 256 * 4), *seen = malloc(256 * 256 * 4);
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &t)) && t, "CreateTexture2D: a tiled texture of four tiles");
  if (t && texels && seen) {
    const D3D11_TILED_RESOURCE_COORDINATE starts[2] = {{0, 0, 0, 0}, {1, 1, 0, 0}};
    const D3D11_TILE_REGION_SIZE sizes[2] = {{1, FALSE, 0, 0, 0}, {1, FALSE, 0, 0, 0}};
    const UINT pool_starts[2] = {0, 1}, counts[2] = {1, 1};
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)t, 2, starts, sizes, pool, 2, NULL, pool_starts, counts, 0)), "UpdateTileMappings: tiles 0 and 3");
    for (UINT i = 0; i < 256 * 256; ++i) texels[i] = 0xFFFF0000u;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)t, 0, NULL, texels, 256 * 4, 0);
    check(read_texture(t, 256, 256, seen) && seen[10 * 256 + 10] == 0xFFFF0000u && seen[200 * 256 + 200] == 0xFFFF0000u && seen[10 * 256 + 200] == 0 && seen[200 * 256 + 10] == 0,
          "the unmapped tiles of a tiled texture drop what is written and read as zero");
    ID3D11ShaderResourceView *view = NULL;
    ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)t, NULL, &view);
    if (ps && view && vs && sampler) {
      const UINT32 mapped = draw_lookup(vs, ps, view, sampler, 0.25f, 0.25f, 0), unmapped = draw_lookup(vs, ps, view, sampler, 0.75f, 0.25f, 0);
      printf("d3d11 residency feedback: mapped %08x, unmapped %08x\n", mapped, unmapped);
      check(mapped == 0xFFFFFFFFu && unmapped == 0, "residency feedback: CheckAccessFullyMapped of Sample, Load and GatherRed");
    }
    if (view) ID3D11ShaderResourceView_Release(view);
  }
  if (t) ID3D11Texture2D_Release(t);
  /* a volume of 64 x 32 x 16 (tier 3): two tiles of 32 x 32 x 16, mapped whole by a region of no start and no size, then tile 1 unmapped by a box */
  D3D11_TEXTURE3D_DESC vd = {64, 32, 16, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED};
  ID3D11Texture3D *v = NULL;
  const HRESULT hr_v = ID3D11Device5_CreateTexture3D(d5, &vd, NULL, &v);
  if (want < D3D11_TILED_RESOURCES_TIER_3) {
    check(hr_v == E_INVALIDARG && !v, "CreateTexture3D refuses a tiled volume below tier 3");
  } else {
    check(SUCCEEDED(hr_v) && v, "CreateTexture3D: a tiled volume (tier 3)");
  }
  if (v && texels) {
    UINT total = 0, subs = 1;
    D3D11_PACKED_MIP_DESC packed;
    D3D11_TILE_SHAPE shape;
    D3D11_SUBRESOURCE_TILING st;
    ID3D11Device5_GetResourceTiling(d5, (ID3D11Resource *)v, &total, &packed, &shape, &subs, 0, &st);
    check(total == 2 && shape.WidthInTexels == 32 && shape.HeightInTexels == 32 && shape.DepthInTexels == 16 && st.WidthInTiles == 2 && st.DepthInTiles == 1,
          "GetResourceTiling of the volume: two tiles of 32 x 32 x 16");
    const UINT pool_start = 2;
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)v, 1, NULL, NULL, pool, 1, NULL, &pool_start, NULL, 0)),
          "UpdateTileMappings of the whole volume (no region given)");
    for (UINT z = 0; z < 16; ++z)
      for (UINT i = 0; i < 64 * 32; ++i) texels[z * 64 * 32 + i] = 0xFF000000u | (z * 16) << 16 | 0x4080u;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)v, 0, NULL, texels, 64 * 4, 64 * 32 * 4);
    const D3D11_TILED_RESOURCE_COORDINATE second = {1, 0, 0, 0};
    const D3D11_TILE_REGION_SIZE box = {1, TRUE, 1, 1, 1};
    const UINT null_flag = D3D11_TILE_RANGE_NULL;
    check(SUCCEEDED(ID3D11DeviceContext4_UpdateTileMappings(c4, (ID3D11Resource *)v, 1, &second, &box, NULL, 1, &null_flag, NULL, NULL, 0)), "UpdateTileMappings: the volume's tile 1 unmapped");
    ID3D11ShaderResourceView *view = NULL;
    ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)v, NULL, &view);
    if (ps3 && view && vs && sampler) {
      const UINT32 a = draw_lookup(vs, ps3, view, sampler, 0.1f, 0.5f, 5.5f / 16), b = draw_lookup(vs, ps3, view, sampler, 0.9f, 0.5f, 5.5f / 16);
      printf("d3d11 tiled volume: %08x mapped, %08x not\n", a, b);
      check(a == (0xFF000000u | 80u << 16 | 0x4080u) && b == 0, "a tiled volume read by a shader: slice 5 of the mapped tile, zero and unmapped in the other");
    }
    if (view) ID3D11ShaderResourceView_Release(view);
    ID3D11Texture3D_Release(v);
  }
  /* a lookup's clamp of the level of detail: four levels of 8 x 8 each one colour, the clamp of 2 gives level 2 */
  if (psc && vs && sampler) {
    static UINT32 levels[4][64];
    D3D11_SUBRESOURCE_DATA initial[4];
    for (UINT l = 0; l < 4; ++l) {
      for (UINT i = 0; i < 64; ++i) levels[l][i] = 0xFF000000u | (0x30u + l * 0x40u) << 16 | 0x2010u;
      initial[l].pSysMem = levels[l], initial[l].SysMemPitch = (8 >> l) * 4, initial[l].SysMemSlicePitch = 0;
    }
    D3D11_TEXTURE2D_DESC md = {8, 8, 4, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *m = NULL;
    ID3D11ShaderResourceView *view = NULL;
    if (SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &md, initial, &m)) && m) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)m, NULL, &view);
    check(view && draw_lookup(vs, psc, view, sampler, 0.5f, 0.5f, 0) == levels[2][0], "Sample with a clamp of 2: level 2");
    if (view) ID3D11ShaderResourceView_Release(view);
    if (m) ID3D11Texture2D_Release(m);
  }
  free(texels);
  free(seen);
  if (psc) ID3D11PixelShader_Release(psc);
  if (ps3) ID3D11PixelShader_Release(ps3);
  if (ps) ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (sampler) ID3D11SamplerState_Release(sampler);
  ID3D11Buffer_Release(pool);
}

static void test_default_texture_access(ID3D11Device5 *d5) {
  /* the driver's layout: Map with no pointer, then WriteToSubresource / ReadFromSubresource */
  D3D11_TEXTURE2D_DESC td = {16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
  ID3D11Texture2D *t = NULL, *bad = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &t)) && t, "CreateTexture2D: a default texture the CPU reads and writes");
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  td.Format = DXGI_FORMAT_D32_FLOAT;
  check(ID3D11Device5_CreateTexture2D(d5, &td, NULL, &bad) == E_INVALIDARG && !bad, "CreateTexture2D refuses a depth buffer the CPU reaches");
  UINT32 texels[16 * 16], seen[16 * 16];
  for (UINT i = 0; i < 256; ++i) texels[i] = 0xFF000000u | (i * 0x010203u);
  if (t) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)t, 0, D3D11_MAP_WRITE, 0, &mapped) == E_INVALIDARG, "Map of a texture of the driver's layout with a pointer: E_INVALIDARG");
    check(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)t, 0, D3D11_MAP_WRITE_DISCARD, 0, NULL) == E_INVALIDARG, "Map WRITE_DISCARD of a default texture: E_INVALIDARG");
    check(SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)t, 0, D3D11_MAP_READ_WRITE, 0, NULL)), "Map with no pointer");
    ID3D11Device5_WriteToSubresource(d5, (ID3D11Resource *)t, 0, NULL, texels, 16 * 4, 0);
    const UINT32 square[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu};
    const D3D11_BOX box = {4, 5, 0, 6, 7, 1};
    ID3D11Device5_WriteToSubresource(d5, (ID3D11Resource *)t, 0, &box, square, 8, 0);
    memset(seen, 0, sizeof seen);
    ID3D11Device5_ReadFromSubresource(d5, seen, 16 * 4, 0, (ID3D11Resource *)t, 0, NULL);
    UINT32 expect[16 * 16];
    memcpy(expect, texels, sizeof expect);
    expect[5 * 16 + 4] = square[0], expect[5 * 16 + 5] = square[1], expect[6 * 16 + 4] = square[2], expect[6 * 16 + 5] = square[3];
    check(memcmp(seen, expect, sizeof seen) == 0, "WriteToSubresource of the whole and of a box, ReadFromSubresource gives them back");
    UINT32 part[2] = {0, 0};
    const D3D11_BOX row = {5, 6, 0, 7, 7, 1};
    ID3D11Device5_ReadFromSubresource(d5, part, 8, 0, (ID3D11Resource *)t, 0, &row);
    check(part[0] == square[3] && part[1] == texels[6 * 16 + 6], "ReadFromSubresource of a box");
    ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)t, 0);
    memset(seen, 0, sizeof seen);
    check(read_texture(t, 16, 16, seen) && memcmp(seen, expect, sizeof seen) == 0, "the GPU's copy of it has the texels written");
    /* not mapped: the calls do nothing */
    ID3D11Device5_WriteToSubresource(d5, (ID3D11Resource *)t, 0, NULL, texels, 16 * 4, 0);
    read_texture(t, 16, 16, seen);
    check(seen[5 * 16 + 4] == square[0], "WriteToSubresource of a subresource that is not mapped does nothing");
    ID3D11Texture2D_Release(t);
  }

  /* ROW_MAJOR: Map hands out the rows */
  D3D11_TEXTURE2D_DESC1 rd = {16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0,
                          D3D11_TEXTURE_LAYOUT_ROW_MAJOR};
  ID3D11Texture2D1 *rm = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D1(d5, &rd, NULL, &rm)) && rm, "CreateTexture2D1: ROW_MAJOR");
  if (rm) {
    D3D11_TEXTURE2D_DESC1 got;
    ID3D11Texture2D1_GetDesc1(rm, &got);
    check(got.TextureLayout == D3D11_TEXTURE_LAYOUT_ROW_MAJOR, "Texture2D1::GetDesc1 gives ROW_MAJOR back");
    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)rm, 0, D3D11_MAP_WRITE, 0, NULL) == E_INVALIDARG, "Map of ROW_MAJOR without a pointer: E_INVALIDARG");
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)rm, 0, D3D11_MAP_WRITE, 0, &mapped)) && mapped.pData) {
      check(mapped.RowPitch >= 64, "Map of ROW_MAJOR: a row pitch");
      for (UINT y = 0; y < 16; ++y) memcpy((BYTE *)mapped.pData + (size_t)y * mapped.RowPitch, texels + y * 16, 64);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)rm, 0);
      check(read_texture((ID3D11Texture2D *)rm, 16, 16, seen) && memcmp(seen, texels, sizeof seen) == 0, "the rows written through Map of ROW_MAJOR are the texture's");
    } else {
      check(0, "Map of ROW_MAJOR");
    }
    ID3D11Texture2D1_Release(rm);
  }

  /* 64K_STANDARD_SWIZZLE: Map hands out Direct3D's standard swizzle (2D 32-bit: x bytes 0xAA8F, y 0x5570; 3D 32-bit: x 0x920F, y 0x4930, z 0x24C0) */
  D3D11_TEXTURE2D_DESC1 sd = rd;
  sd.TextureLayout = D3D11_TEXTURE_LAYOUT_64K_STANDARD_SWIZZLE;
  ID3D11Texture2D1 *sw = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture2D1(d5, &sd, NULL, &sw)) && sw, "CreateTexture2D1: 64K_STANDARD_SWIZZLE");
  if (sw) {
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)sw, 0, NULL, texels, 64, 0);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)sw, 0, D3D11_MAP_READ_WRITE, 0, &mapped)) && mapped.pData) {
      const BYTE *base = mapped.pData;
      int same = 1;
      for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) {
          UINT32 v;
          memcpy(&v, base + (pdep32(x * 4, 0xAA8Fu) | pdep32(y, 0x5570u)), 4);
          if (v != texels[y * 16 + x]) same = 0;
        }
      check(same && mapped.RowPitch == 65536, "Map of 64K_STANDARD_SWIZZLE: the texels in the standard swizzle, a tile a row");
      const UINT32 marker = 0xFF123456u;
      memcpy((BYTE *)mapped.pData + (pdep32(7 * 4, 0xAA8Fu) | pdep32(9, 0x5570u)), &marker, 4);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)sw, 0);
      check(read_texture((ID3D11Texture2D *)sw, 16, 16, seen) && seen[9 * 16 + 7] == marker && seen[9 * 16 + 8] == texels[9 * 16 + 8], "a texel written in the swizzle is the texture's");
    } else {
      check(0, "Map of 64K_STANDARD_SWIZZLE");
    }
    ID3D11Texture2D1_Release(sw);
  }
  D3D11_TEXTURE3D_DESC1 vd = {4, 4, 4, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_READ, 0, D3D11_TEXTURE_LAYOUT_64K_STANDARD_SWIZZLE};
  UINT32 volume[64];
  for (UINT i = 0; i < 64; ++i) volume[i] = 0xFF000000u | (i * 0x030507u);
  D3D11_SUBRESOURCE_DATA vinit = {volume, 16, 64};
  ID3D11Texture3D1 *vol = NULL;
  check(SUCCEEDED(ID3D11Device5_CreateTexture3D1(d5, &vd, &vinit, &vol)) && vol, "CreateTexture3D1: a volume of 64K_STANDARD_SWIZZLE");
  if (vol) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)vol, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
      int same = 1;
      for (UINT z = 0; z < 4; ++z)
        for (UINT y = 0; y < 4; ++y)
          for (UINT x = 0; x < 4; ++x) {
            UINT32 v;
            memcpy(&v, (const BYTE *)mapped.pData + (pdep32(x * 4, 0x920Fu) | pdep32(y, 0x4930u) | pdep32(z, 0x24C0u)), 4);
            if (v != volume[z * 16 + y * 4 + x]) same = 0;
          }
      check(same && mapped.RowPitch == 65536 && mapped.DepthPitch == 65536, "Map of a swizzled volume: the 3D standard swizzle");
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)vol, 0);
    } else {
      check(0, "Map of a swizzled volume");
    }
    ID3D11Texture3D1_Release(vol);
  }
}

/* Conservative rasterization: a sliver holding no pixel centre draws nothing, and conservatively every pixel it touches. */
static void test_conservative(ID3D11Device5 *d5) {
  D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2;
  memset(&o2, 0, sizeof o2);
  ID3D11Device5_CheckFeatureSupport(d5, D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2);
  if (o2.ConservativeRasterizationTier == D3D11_CONSERVATIVE_RASTERIZATION_NOT_SUPPORTED) {
    printf("d3d11test: (no conservative rasterization on this adapter)\n");
    return;
  }
  /* (pixels (2.1, 2.1), (5.9, 2.1), (2.1, 2.4) of the 64 x 64 target) */
#define NX(px) ((px) / 32.0f - 1.0f)
#define NY(py) (1.0f - (py) / 32.0f)
  const VertexF v[3] = {{NX(2.1f), NY(2.1f), 0.5f, 0, 1, 0, 1}, {NX(5.9f), NY(2.1f), 0.5f, 0, 1, 0, 1}, {NX(2.1f), NY(2.4f), 0.5f, 0, 1, 0, 1}};
#undef NX
#undef NY
  ID3D11Buffer *vertices = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  const D3D11_RASTERIZER_DESC2 r2 = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE, 0, D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON};
  ID3D11RasterizerState2 *conservative = NULL;
  ID3D11Device5_CreateRasterizerState2(d5, &r2, &conservative);
  if (!vertices || !conservative) { check(0, "a sliver and a conservative rasterizer state"); if (vertices) ID3D11Buffer_Release(vertices); return; }
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  int lit = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) lit += (g_pixels[i] & 0xFFFFFF) != 0;
  check(lit == 0, "a sliver between the pixel centres draws nothing");
  ID3D11DeviceContext_RSSetState(g_context, (ID3D11RasterizerState *)conservative);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  read_target();
  lit = 0;
  for (int i = 0; i < SIZE * SIZE; ++i) lit += (g_pixels[i] & 0xFFFFFF) != 0;
  check(lit == 4 && green(pixel(2, 2)) == 255 && green(pixel(5, 2)) == 255, "conservatively, every pixel the sliver touches");
  ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
  ID3D11RasterizerState2_Release(conservative);
  ID3D11Buffer_Release(vertices);
}

/* The exports of d3d11.dll beyond the device creators, and IDXGIDevice::CreateSurface. */
static void test_exports(void) {
  HMODULE d3d11 = GetModuleHandleA("d3d11.dll");
  typedef INT(WINAPI * BeginEvent)(IUnknown *, LPCWSTR);
  typedef INT(WINAPI * EndEvent)(IUnknown *);
  typedef BOOL(WINAPI * GetStatus)(IUnknown *);
  typedef void(WINAPI * SetMarker)(IUnknown *, LPCWSTR);
  typedef HRESULT(WINAPI * OpenAdapter)(void *);
  typedef HRESULT(WINAPI * RegisterLayers)(const void *, DWORD);
  typedef SIZE_T(WINAPI * LayeredSize)(const void *, DWORD);
  typedef HRESULT(WINAPI * CreateLayered)(const void *, DWORD, const void *, REFIID, void **);
  typedef HRESULT(WINAPI * ForD3D12)(IUnknown *, UINT, const D3D_FEATURE_LEVEL *, UINT, IUnknown *const *, UINT, UINT, ID3D11Device **, ID3D11DeviceContext **);
  BeginEvent begin_event = (BeginEvent)(void (*)(void))GetProcAddress(d3d11, "D3DPerformance_BeginEvent");
  EndEvent end_event = (EndEvent)(void (*)(void))GetProcAddress(d3d11, "D3DPerformance_EndEvent");
  GetStatus get_status = (GetStatus)(void (*)(void))GetProcAddress(d3d11, "D3DPerformance_GetStatus");
  SetMarker set_marker = (SetMarker)(void (*)(void))GetProcAddress(d3d11, "D3DPerformance_SetMarker");
  check(begin_event && end_event && get_status && set_marker, "d3d11.dll exports D3DPerformance_*");
  if (begin_event && end_event && get_status && set_marker) {
    check(begin_event((IUnknown *)g_context, L"frame") == -1 && end_event((IUnknown *)g_context) == -1 && !get_status((IUnknown *)g_context),
          "D3DPerformance_*: no graphics debugger attached (-1, FALSE)");
    set_marker((IUnknown *)g_context, L"marker");
    check(begin_event(NULL, L"x") == -1 && !get_status(NULL), "D3DPerformance_* without a context");
  }
  OpenAdapter open10 = (OpenAdapter)(void (*)(void))GetProcAddress(d3d11, "OpenAdapter10"), open10_2 = (OpenAdapter)(void (*)(void))GetProcAddress(d3d11, "OpenAdapter10_2");
  BYTE open_data[64];
  memset(open_data, 0, sizeof open_data);
  check(open10 && open10_2 && open10(NULL) == E_INVALIDARG && open10(open_data) == DXGI_ERROR_UNSUPPORTED && open10_2(open_data) == DXGI_ERROR_UNSUPPORTED,
        "OpenAdapter10 / 10_2: no Direct3D 9 driver to map onto (DXGI_ERROR_UNSUPPORTED)");
  RegisterLayers register_layers = (RegisterLayers)(void (*)(void))GetProcAddress(d3d11, "D3D11CoreRegisterLayers");
  LayeredSize layered_size = (LayeredSize)(void (*)(void))GetProcAddress(d3d11, "D3D11CoreGetLayeredDeviceSize");
  CreateLayered create_layered = (CreateLayered)(void (*)(void))GetProcAddress(d3d11, "D3D11CoreCreateLayeredDevice");
  void *layered = (void *)1;
  check(register_layers && layered_size && create_layered && register_layers(open_data, 1) == DXGI_ERROR_SDK_COMPONENT_MISSING && layered_size(open_data, 1) == 0 &&
        create_layered(open_data, 1, NULL, &IID_ID3D11Device, &layered) == DXGI_ERROR_SDK_COMPONENT_MISSING && !layered,
        "the layered device exports: no SDK layers (DXGI_ERROR_SDK_COMPONENT_MISSING)");
  ForD3D12 for_d3d12 = (ForD3D12)(void (*)(void))GetProcAddress(d3d11, "D3D11CreateDeviceForD3D12");
  ID3D12Device *d12 = NULL;
  ID3D12CommandQueue *queue = NULL;
  if (for_d3d12 && SUCCEEDED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d12)) && d12) {
    const D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    ID3D12Device_CreateCommandQueue(d12, &qd, &IID_ID3D12CommandQueue, (void **)&queue);
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    check(queue && SUCCEEDED(for_d3d12((IUnknown *)d12, 0, NULL, 0, (IUnknown **)&queue, 1, 0, &dev, &ctx)) && dev && ctx, "D3D11CreateDeviceForD3D12: a device on Direct3D 12's");
    ID3D11On12Device *on12 = NULL;
    if (dev) {
      check(SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D11On12Device, (void **)&on12)) && on12, "... which is an ID3D11On12Device");
      if (on12) ID3D11On12Device_Release(on12);
      ID3D11Device_Release(dev);
    }
    if (ctx) ID3D11DeviceContext_Release(ctx);
    check(for_d3d12((IUnknown *)d12, 0, NULL, 0, NULL, 0, 0, &dev, NULL) == E_INVALIDARG, "D3D11CreateDeviceForD3D12 refuses no queue");
    if (queue) ID3D12CommandQueue_Release(queue);
    ID3D12Device_Release(d12);
  } else {
    check(for_d3d12 != NULL, "d3d11.dll exports D3D11CreateDeviceForD3D12");
  }
  /* IDXGIDevice::CreateSurface: textures as DXGI surfaces */
  IDXGIDevice *dxgi = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice, (void **)&dxgi);
  if (dxgi) {
    const DXGI_SURFACE_DESC sd = {32, 16, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}};
    IDXGISurface *surfaces[2] = {NULL, NULL};
    check(SUCCEEDED(IDXGIDevice_CreateSurface(dxgi, &sd, 2, DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT, NULL, surfaces)) && surfaces[0] && surfaces[1] &&
          surfaces[0] != surfaces[1], "IDXGIDevice::CreateSurface: two surfaces");
    for (int i = 0; i < 2; ++i)
      if (surfaces[i]) {
        DXGI_SURFACE_DESC got;
        ID3D11Texture2D *texture = NULL;
        IDXGISurface_GetDesc(surfaces[i], &got);
        check(got.Width == 32 && got.Height == 16 && got.Format == DXGI_FORMAT_R8G8B8A8_UNORM && SUCCEEDED(IDXGISurface_QueryInterface(surfaces[i], &IID_ID3D11Texture2D, (void **)&texture)) &&
              texture, "a surface of CreateSurface: its description, and a texture");
        if (texture) {
          D3D11_TEXTURE2D_DESC td;
          ID3D11Texture2D_GetDesc(texture, &td);
          check(td.Usage == D3D11_USAGE_DEFAULT && td.BindFlags == (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET) && td.MipLevels == 1 && td.ArraySize == 1,
                "the surface's texture: default usage, bound as the usage said");
          ID3D11Texture2D_Release(texture);
        }
        IDXGISurface_Release(surfaces[i]);
      }
    IDXGISurface *one = NULL;
    check(SUCCEEDED(IDXGIDevice_CreateSurface(dxgi, &sd, 1, DXGI_CPU_ACCESS_READ_WRITE, NULL, &one)) && one, "CreateSurface of a surface the CPU reads and writes (staging)");
    if (one) IDXGISurface_Release(one);
    one = NULL;
    check(IDXGIDevice_CreateSurface(dxgi, &sd, 0, DXGI_USAGE_SHADER_INPUT, NULL, &one) == E_INVALIDARG && !one, "CreateSurface refuses a count of 0");
    IDXGIDevice_Release(dxgi);
  }
}

/* EnableFeatureLevelUpgrade (last: it changes every device made after it): a device asked for at level 10_0 is made at 11_0. */
static void test_feature_level_upgrade(void) {
  typedef void(WINAPI * Enable)(void);
  Enable enable = (Enable)(void (*)(void))GetProcAddress(GetModuleHandleA("d3d11.dll"), "EnableFeatureLevelUpgrade");
  const D3D_FEATURE_LEVEL ten = D3D_FEATURE_LEVEL_10_0;
  ID3D11Device *dev = NULL;
  D3D_FEATURE_LEVEL got = 0;
  check(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &ten, 1, D3D11_SDK_VERSION, &dev, &got, NULL)) && got == D3D_FEATURE_LEVEL_10_0,
        "a device asked for at 10_0 is made at 10_0");
  if (dev) ID3D11Device_Release(dev);
  if (!enable) { check(0, "d3d11.dll exports EnableFeatureLevelUpgrade"); return; }
  enable();
  dev = NULL;
  check(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &ten, 1, D3D11_SDK_VERSION, &dev, &got, NULL)) && got == D3D_FEATURE_LEVEL_11_0 && dev &&
        ID3D11Device_GetFeatureLevel(dev) == D3D_FEATURE_LEVEL_11_0, "after EnableFeatureLevelUpgrade it is made at 11_0");
  if (dev) ID3D11Device_Release(dev);
}

static void test_d3d11_3(void) {
  ID3D11Device5 *d5 = NULL;
  ID3D11DeviceContext4 *c4 = NULL;
  ID3D11Device_QueryInterface(g_device, &IID_ID3D11Device5, (void **)&d5);
  ID3D11DeviceContext_QueryInterface(g_context, &IID_ID3D11DeviceContext4, (void **)&c4);
  if (d5 && c4) {
    test_tiled_resources(d5, c4);
    test_tiled_tiers(d5, c4);
    test_default_texture_access(d5);
    test_conservative(d5);
  }
  if (d5) ID3D11Device5_Release(d5);
  if (c4) ID3D11DeviceContext4_Release(c4);
  test_exports();
}

/* ---- depth textures, comparison samplers, texture and sampler pairs ------------------------------------------------------------------------------------------------------------ */

static ID3D11SamplerState *shadow_sampler(D3D11_FILTER filter, D3D11_TEXTURE_ADDRESS_MODE address, D3D11_COMPARISON_FUNC func) {
  D3D11_SAMPLER_DESC desc;
  memset(&desc, 0, sizeof desc);
  desc.Filter = filter;
  desc.AddressU = desc.AddressV = desc.AddressW = address;
  desc.ComparisonFunc = func;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  ID3D11SamplerState *sampler = NULL;
  ID3D11Device_CreateSamplerState(g_device, &desc, &sampler);
  return sampler;
}
/* Six vertices of a rectangle (x0, y0) .. (x1, y1) at depth z whose coordinate (vs.hlsl's: twice the colour's red and green) is 0, 0 at the target's top left and 1, 1 at its
 * bottom right (u scaled by `su`, v moved by `dv`), the blue the reference. */
static ID3D11Buffer *shadow_rect(float x0, float y0, float x1, float y1, float z, float su, float dv, float reference) {
  const float corners[6][2] = {{x0, y1}, {x1, y1}, {x0, y0}, {x0, y0}, {x1, y1}, {x1, y0}};
  VertexF v[6];
  for (int i = 0; i < 6; ++i) {
    const float x = corners[i][0], y = corners[i][1];
    v[i] = (VertexF){x, y, z, (x + 1) / 4 * su, ((1 - y) / 2 + dv) / 2, reference, 1};
  }
  return make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
}
static int near_value(int value, int want, int within) { return value >= want - within && value <= want + within; }
/* Draws `vertices` (six) with `ps` reading the views and samplers given into the cleared target, and reads the target. */
static int shadow_draw(ID3D11Buffer *vertices, ID3D11PixelShader *ps, UINT views, ID3D11ShaderResourceView *const *view, UINT samplers, ID3D11SamplerState *const *sampler) {
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, views, view);
  if (samplers) ID3D11DeviceContext_PSSetSamplers(g_context, 0, samplers, sampler);
  ID3D11DeviceContext_Draw(g_context, 6, 0);
  ID3D11ShaderResourceView *none[4] = {NULL, NULL, NULL, NULL};
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 4, none);
  return read_target();
}

/* A shadow map the way Direct3D 11 programs make one: an R32G8X24_TYPELESS texture bound as a depth buffer (D32_FLOAT_S8X24_UINT) and a shader resource, drawn into by a pass of
 * depth alone - its top half at 0.25 with stencil 7 -, then its depth compared (two comparison sampler states and a point one on the one texture: ps_shadow), its stencil plane
 * loaded (X32_TYPELESS_G8X24_UINT: ps_stencil_only), compared through a linear comparison filter (ps_shadow_pcf); R16 and R24G8 depth textures, a
 * cube of depth, one texture with two samplers, the views Direct3D 11 refuses and the formats' support. */
static void test_shadow_maps(void) {
  UINT support = 0;
  check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, &support)) && (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON) &&
            (support & D3D11_FORMAT_SUPPORT_SHADER_GATHER_COMPARISON),
        "R24_UNORM_X8_TYPELESS: sampled with a comparison and gathered so");
  check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_X24_TYPELESS_G8_UINT, &support)) && (support & D3D11_FORMAT_SUPPORT_SHADER_LOAD) &&
            !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE),
        "X24_TYPELESS_G8_UINT: loaded, not sampled");
  D3D11_TEXTURE2D_DESC td = {SIZE, SIZE, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *texture = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &td, NULL, &texture);
  check(SUCCEEDED(hr), "a depth texture of 32-bit depth and stencil that is read too");
  if (!texture) return;
  D3D11_DEPTH_STENCIL_VIEW_DESC dv;
  memset(&dv, 0, sizeof dv);
  dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  ID3D11DepthStencilView *dsv = NULL;
  ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)texture, &dv, &dsv);
  D3D11_SHADER_RESOURCE_VIEW_DESC sv;
  memset(&sv, 0, sizeof sv);
  sv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  sv.Texture2D.MipLevels = 1;
  ID3D11ShaderResourceView *depth_view = NULL, *stencil_view = NULL, *wrong = NULL;
  ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, &sv, &depth_view);
  sv.Format = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
  ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, &sv, &stencil_view);
  sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
  check(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, &sv, &wrong) == E_INVALIDARG && !wrong &&
            ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &wrong) == E_INVALIDARG && !wrong,
        "a depth texture's view of another depth format, or of no description: E_INVALIDARG");
  ID3D11PixelShader *ps_shadow = NULL, *ps_stencil = NULL, *ps_pcf = NULL, *ps_pair = NULL, *ps_cube = NULL;
  ID3D11Device_CreatePixelShader(g_device, dx_ps_shadow_dxbc, sizeof dx_ps_shadow_dxbc, NULL, &ps_shadow);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_stencil_only_dxbc, sizeof dx_ps_stencil_only_dxbc, NULL, &ps_stencil);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_shadow_pcf_dxbc, sizeof dx_ps_shadow_pcf_dxbc, NULL, &ps_pcf);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_pair_dxbc, sizeof dx_ps_pair_dxbc, NULL, &ps_pair);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_shadow_cube_dxbc, sizeof dx_ps_shadow_cube_dxbc, NULL, &ps_cube);
  ID3D11SamplerState *less_equal = shadow_sampler(D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_LESS_EQUAL);
  ID3D11SamplerState *greater = shadow_sampler(D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_GREATER);
  ID3D11SamplerState *linear = shadow_sampler(D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_LESS_EQUAL);
  ID3D11SamplerState *point = point_sampler(), *wrap = shadow_sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_COMPARISON_NEVER);
  D3D11_DEPTH_STENCIL_DESC ds;
  memset(&ds, 0, sizeof ds);
  ds.DepthEnable = TRUE;
  ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  ds.DepthFunc = D3D11_COMPARISON_LESS;
  ds.StencilEnable = TRUE;
  ds.StencilReadMask = ds.StencilWriteMask = 0xFF;
  ds.FrontFace.StencilFailOp = ds.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  ds.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
  ds.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
  ds.BackFace = ds.FrontFace;
  ID3D11DepthStencilState *stamp = NULL;
  ID3D11Device_CreateDepthStencilState(g_device, &ds, &stamp);
  ID3D11Buffer *top = shadow_rect(-1, 0, 1, 1, 0.25f, 1, 0, 0), *full = shadow_rect(-1, -1, 1, 1, 0.5f, 1, 0, 0.5f), *shifted = shadow_rect(-1, -1, 1, 1, 0.5f, 1, 0.25f / SIZE, 0.5f);
  ID3D11Buffer *wide = shadow_rect(-1, -1, 1, 1, 0.5f, 2, 0, 0);
  if (!dsv || !depth_view || !stencil_view || !ps_shadow || !ps_stencil || !ps_pcf || !ps_pair || !less_equal || !greater || !linear || !point || !wrap || !stamp || !top || !full ||
      !shifted || !wide) {
    check(0, "the views, shaders, samplers and states of the shadow maps");
    return;
  }
  /* the depth pass: no render target */
  begin(NULL);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 0, NULL, dsv);
  ID3D11DeviceContext_ClearDepthStencilView(g_context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, stamp, 7);
  bind_floats(top);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, 6, 0);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, NULL, 0);
  ID3D11SamplerState *three[3] = {less_equal, greater, point};
  if (shadow_draw(full, ps_shadow, 1, &depth_view, 3, three)) {
    printf("d3d11test: shadow map compared %08x (top) %08x (bottom)\n", (unsigned)pixel(10, 10), (unsigned)pixel(50, 50));
    check(red(pixel(10, 10)) == 0 && green(pixel(10, 10)) == 255 && near_value(blue(pixel(10, 10)), 64, 2) && red(pixel(50, 50)) == 255 && green(pixel(50, 50)) == 0 &&
              blue(pixel(50, 50)) == 255,
          "SampleCmpLevelZero with LESS_EQUAL and GREATER comparison samplers and a point sampler on one depth texture (three texture and sampler pairs)");
  }
  ID3D11ShaderResourceView *planes[2] = {NULL, stencil_view};
  if (shadow_draw(full, ps_stencil, 2, planes, 0, NULL)) {
    printf("d3d11test: shadow map stencil %08x %08x\n", (unsigned)pixel(10, 10), (unsigned)pixel(50, 50));
    check(green(pixel(10, 10)) == 7 && green(pixel(50, 50)) == 0, "a depth texture's stencil plane (X32_TYPELESS_G8X24_UINT) loaded");
  }
  if (shadow_draw(full, ps_shadow, 1, &depth_view, 3, three))
    check(red(pixel(10, 10)) == 0 && green(pixel(10, 10)) == 255 && red(pixel(50, 50)) == 255, "the depth (R32_FLOAT_X8X24_TYPELESS) compared again after the stencil was read");
  if (shadow_draw(shifted, ps_pcf, 1, &depth_view, 1, &linear)) {
    printf("d3d11test: shadow map filtered %08x (the edge)\n", (unsigned)pixel(20, 31));
    check(near_value(red(pixel(20, 31)), 64, 6) && near_value(green(pixel(20, 31)), 64, 6) && near_value(blue(pixel(20, 31)), 128, 4) && (pixel(20, 10) & 0xFFFFFF) == 0 &&
              (pixel(20, 50) & 0xFFFFFF) == 0xFFFFFF,
          "SampleCmp and GatherCmpRed with a linear comparison filter blend across the edge");
  }
  /* while it is the depth buffer it is not a shader resource (it is taken out of the slots) */
  begin(dsv);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &depth_view);
  ID3D11ShaderResourceView *bound = NULL;
  ID3D11DeviceContext_PSGetShaderResources(g_context, 0, 1, &bound);
  check(bound == NULL, "a depth texture bound as the depth buffer is not also a shader resource");
  if (bound) ID3D11ShaderResourceView_Release(bound);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, NULL);

  /* R16_TYPELESS (D16_UNORM, R16_UNORM) and R24G8_TYPELESS (D24_UNORM_S8_UINT, R24_UNORM_X8_TYPELESS) depth textures, cleared and read */
  const DXGI_FORMAT kinds[2][3] = {{DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM}, {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS}};
  for (int k = 0; k < 2; ++k) {
    ID3D11Texture2D *t = NULL;
    ID3D11DepthStencilView *v = NULL;
    ID3D11ShaderResourceView *s = NULL;
    td.Format = kinds[k][0];
    ID3D11Device_CreateTexture2D(g_device, &td, NULL, &t);
    dv.Format = kinds[k][1];
    sv.Format = kinds[k][2];
    if (t) ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)t, &dv, &v);
    if (t) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)t, &sv, &s);
    if (v && s) {
      ID3D11DeviceContext_ClearDepthStencilView(g_context, v, D3D11_CLEAR_DEPTH, 0.25f, 0);
      if (shadow_draw(full, ps_shadow, 1, &s, 3, three))
        check(red(pixel(32, 32)) == 0 && green(pixel(32, 32)) == 255 && near_value(blue(pixel(32, 32)), 64, 2), k ? "an R24G8_TYPELESS depth texture compared" : "an R16_TYPELESS depth texture compared");
    } else {
      check(0, "a depth texture of 16 or 24 bits, its views");
    }
    if (s) ID3D11ShaderResourceView_Release(s);
    if (v) ID3D11DepthStencilView_Release(v);
    if (t) ID3D11Texture2D_Release(t);
  }

  /* One texture with two samplers - wrap and clamp - and a second texture with the second (ps_pair): the coordinate passes 1 on the right half. */
  {
    const UINT32 texels[4] = {0xFF200000u, 0xFF600000u, 0xFFA00000u, 0xFFE00000u}, one = 0xFF00C000u;
    D3D11_TEXTURE2D_DESC rd = {4, 1, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA rows = {texels, 16, 0}, single = {&one, 4, 0};
    ID3D11Texture2D *ramp = NULL, *second = NULL;
    ID3D11Device_CreateTexture2D(g_device, &rd, &rows, &ramp);
    rd.Width = 1;
    ID3D11Device_CreateTexture2D(g_device, &rd, &single, &second);
    ID3D11ShaderResourceView *views[2] = {NULL, NULL};
    if (ramp) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)ramp, NULL, &views[0]);
    if (second) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)second, NULL, &views[1]);
    ID3D11SamplerState *pair[2] = {wrap, point};
    if (views[0] && views[1] && shadow_draw(wide, ps_pair, 2, views, 2, pair)) {
      printf("d3d11test: one texture, two samplers %08x %08x\n", (unsigned)pixel(4, 10), (unsigned)pixel(36, 10));
      check(red(pixel(4, 10)) == 0x20 && green(pixel(4, 10)) == 0x20 && blue(pixel(4, 10)) == 0xC0 && red(pixel(36, 10)) == 0x20 && green(pixel(36, 10)) == 0xE0 &&
                blue(pixel(36, 10)) == 0xC0,
            "one texture sampled with a wrapping and a clamping sampler, another with the clamping one");
    }
    for (int i = 0; i < 2; ++i) if (views[i]) ID3D11ShaderResourceView_Release(views[i]);
    if (second) ID3D11Texture2D_Release(second);
    if (ramp) ID3D11Texture2D_Release(ramp);
  }

  /* A cube of depth (a point light's shadow), on a device that draws into layers: faces cleared to 0.25 (+X), 0.75 (+Z) and 0.25 (+Y), compared with 0.5. */
  {
    D3D11_TEXTURE2D_DESC cd = {32, 32, 1, 6, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
    ID3D11Texture2D *cube = NULL;
    hr = ID3D11Device_CreateTexture2D(g_device, &cd, NULL, &cube);
    check(SUCCEEDED(hr) || hr == DXGI_ERROR_UNSUPPORTED, "a cube of depth that is read too (or not, on a device that does not draw into layers)");
    if (cube && ps_cube) {
      const float face_depth[6] = {0.25f, 1, 0.25f, 1, 0.75f, 1};
      for (UINT face = 0; face < 6; ++face) {
        D3D11_DEPTH_STENCIL_VIEW_DESC fv;
        memset(&fv, 0, sizeof fv);
        fv.Format = DXGI_FORMAT_D32_FLOAT;
        fv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        fv.Texture2DArray.FirstArraySlice = face;
        fv.Texture2DArray.ArraySize = 1;
        ID3D11DepthStencilView *v = NULL;
        ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)cube, &fv, &v);
        if (v) {
          ID3D11DeviceContext_ClearDepthStencilView(g_context, v, D3D11_CLEAR_DEPTH, face_depth[face], 0);
          ID3D11DepthStencilView_Release(v);
        }
      }
      memset(&sv, 0, sizeof sv);
      sv.Format = DXGI_FORMAT_R32_FLOAT;
      sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
      sv.TextureCube.MipLevels = 1;
      ID3D11ShaderResourceView *cube_view = NULL;
      ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)cube, &sv, &cube_view);
      if (cube_view && shadow_draw(full, ps_cube, 1, &cube_view, 1, &less_equal)) {
        printf("d3d11test: a cube of depth %08x\n", (unsigned)pixel(32, 32));
        check(red(pixel(32, 32)) == 0 && green(pixel(32, 32)) == 255 && blue(pixel(32, 32)) == 0, "SampleCmpLevelZero of a cube of depth: each face its own");
      }
      if (cube_view) ID3D11ShaderResourceView_Release(cube_view);
    }
    if (cube) ID3D11Texture2D_Release(cube);
  }
  ID3D11DeviceContext_ClearState(g_context);
  ID3D11Buffer_Release(wide);
  ID3D11Buffer_Release(shifted);
  ID3D11Buffer_Release(full);
  ID3D11Buffer_Release(top);
  ID3D11DepthStencilState_Release(stamp);
  ID3D11SamplerState_Release(wrap);
  ID3D11SamplerState_Release(point);
  ID3D11SamplerState_Release(linear);
  ID3D11SamplerState_Release(greater);
  ID3D11SamplerState_Release(less_equal);
  if (ps_cube) ID3D11PixelShader_Release(ps_cube);
  ID3D11PixelShader_Release(ps_pair);
  ID3D11PixelShader_Release(ps_pcf);
  ID3D11PixelShader_Release(ps_stencil);
  ID3D11PixelShader_Release(ps_shadow);
  ID3D11ShaderResourceView_Release(stencil_view);
  ID3D11ShaderResourceView_Release(depth_view);
  ID3D11DepthStencilView_Release(dsv);
  ID3D11Texture2D_Release(texture);
}

/* ---- the rasterizer, depth-stencil and blend state of Direct3D 10 / 11.1 -------------------------------------------------------------------------------------------------- */

/* A quad over rows y0 .. y1 of clip space (+1 is the top), its depth running from zl to zr across, of one colour. */
static ID3D11Buffer *band(float y0, float y1, float zl, float zr, float r, float g, float b) {
  const VertexF v[6] = {{-1, y0, zl, r, g, b, 1}, {1, y0, zr, r, g, b, 1}, {-1, y1, zl, r, g, b, 1}, {-1, y1, zl, r, g, b, 1}, {1, y0, zr, r, g, b, 1}, {1, y1, zr, r, g, b, 1}};
  return make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
}
static ID3D11RasterizerState *raster_state(D3D11_FILL_MODE fill, INT bias, float slope, float clamp, BOOL clip) {
  D3D11_RASTERIZER_DESC d = {fill, D3D11_CULL_NONE, FALSE, bias, clamp, slope, clip, FALSE, FALSE, FALSE};
  ID3D11RasterizerState *r = NULL;
  ID3D11Device_CreateRasterizerState(g_device, &d, &r);
  return r;
}
static ID3D11DepthStencilState *depth_state(D3D11_COMPARISON_FUNC func, BOOL write) {
  D3D11_DEPTH_STENCIL_DESC d;
  memset(&d, 0, sizeof d);
  d.DepthEnable = TRUE;
  d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
  d.DepthFunc = func;
  ID3D11DepthStencilState *s = NULL;
  ID3D11Device_CreateDepthStencilState(g_device, &d, &s);
  return s;
}

static void test_fixed_state(void) {
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  /* Depth bias in the unit of each depth format: a quad at 0.125, then the same 2e-6 nearer with DepthBias 1 - in D32_FLOAT's unit at 0.125 (2^-26) it is still in front
   * (green), in D24's (1 / (2^24 - 1)) too, in D16's (1 / 65535) behind (stays red); DepthBias 100 of D24 is behind as well. */
  {
    const DXGI_FORMAT formats[4] = {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT};
    const INT biases[4] = {1, 1, 1, 100};
    const UINT32 expected[4] = {0xFF00FF00u, 0xFF00FF00u, 0xFFFF0000u, 0xFFFF0000u};
    ID3D11Buffer *base = band(1, -1, 0.125f, 0.125f, 1, 0, 0), *nearer = band(1, -1, 0.125f - 2e-6f, 0.125f - 2e-6f, 0, 1, 0);
    ID3D11DepthStencilState *write = depth_state(D3D11_COMPARISON_LESS, TRUE), *test = depth_state(D3D11_COMPARISON_LESS, FALSE);
    for (int k = 0; k < 4; ++k) {
      D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, formats[k], {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
      ID3D11Texture2D *depth = NULL;
      ID3D11DepthStencilView *view = NULL;
      ID3D11RasterizerState *biased = raster_state(D3D11_FILL_SOLID, biases[k], 0, 0, TRUE);
      if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &depth))) ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, NULL, &view);
      if (view && biased && base && nearer && write && test) {
        begin(view);
        clear(0, 0, 0);
        ID3D11DeviceContext_ClearDepthStencilView(g_context, view, D3D11_CLEAR_DEPTH, 1.0f, 0);
        ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
        ID3D11DeviceContext_OMSetDepthStencilState(g_context, write, 0);
        bind_floats(base);
        ID3D11DeviceContext_Draw(g_context, 6, 0);
        ID3D11DeviceContext_OMSetDepthStencilState(g_context, test, 0);
        ID3D11DeviceContext_RSSetState(g_context, biased);
        bind_floats(nearer);
        ID3D11DeviceContext_Draw(g_context, 6, 0);
        read_target();
        printf("d3d11test: depth bias %d of format %u: %08x\n", biases[k], (unsigned)formats[k], (unsigned)pixel(32, 32));
      }
      check(view && pixel(32, 32) == expected[k] && pixel(3, 60) == expected[k], k == 0 ? "DepthBias in D32_FLOAT's unit, 2^(e - 23)" : k == 2 ? "DepthBias in D16_UNORM's unit, 1 / 65535" :
                                                                               k == 1 ? "DepthBias in D24_UNORM_S8_UINT's unit, 1 / (2^24 - 1)" : "100 units of D24");
      if (biased) ID3D11RasterizerState_Release(biased);
      if (view) ID3D11DepthStencilView_Release(view);
      if (depth) ID3D11Texture2D_Release(depth);
    }
    /* SlopeScaledDepthBias and DepthBiasClamp: a sloped quad, again 0.001 behind with a slope of -1 (in front: blue), and held to -0.0005 by the clamp (behind: red) */
    D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    ID3D11Texture2D *depth = NULL;
    ID3D11DepthStencilView *view = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &depth))) ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, NULL, &view);
    ID3D11Buffer *slope_base = band(1, -1, 0.3f, 0.7f, 1, 0, 0), *behind = band(1, -1, 0.301f, 0.701f, 0, 0, 1);
    ID3D11RasterizerState *slope = raster_state(D3D11_FILL_SOLID, 0, -1.0f, 0, TRUE), *clamped = raster_state(D3D11_FILL_SOLID, 0, -1.0f, -0.0005f, TRUE);
    UINT32 got[2] = {0, 0};
    for (int k = 0; k < 2 && view && slope && clamped && slope_base && behind; ++k) {
      begin(view);
      clear(0, 0, 0);
      ID3D11DeviceContext_ClearDepthStencilView(g_context, view, D3D11_CLEAR_DEPTH, 1.0f, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, write, 0);
      bind_floats(slope_base);
      ID3D11DeviceContext_Draw(g_context, 6, 0);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, test, 0);
      ID3D11DeviceContext_RSSetState(g_context, k == 0 ? slope : clamped);
      bind_floats(behind);
      ID3D11DeviceContext_Draw(g_context, 6, 0);
      read_target();
      got[k] = pixel(32, 32);
    }
    check(got[0] == 0xFF0000FFu && got[1] == 0xFFFF0000u, "SlopeScaledDepthBias moves a sloped quad forward, DepthBiasClamp holds it back");
    if (slope) ID3D11RasterizerState_Release(slope);
    if (clamped) ID3D11RasterizerState_Release(clamped);
    if (slope_base) ID3D11Buffer_Release(slope_base);
    if (behind) ID3D11Buffer_Release(behind);
    /* DepthClipEnable FALSE: a quad behind the far plane (z 1.5) is drawn with its depth held to 1 (LESS_EQUAL against 1); with it TRUE it is cut away */
    ID3D11Buffer *far_quad = band(1, -1, 1.5f, 1.5f, 1, 1, 0);
    ID3D11DepthStencilState *less_equal = depth_state(D3D11_COMPARISON_LESS_EQUAL, FALSE);
    ID3D11RasterizerState *no_clip = raster_state(D3D11_FILL_SOLID, 0, 0, 0, FALSE);
    UINT32 clip_got[2] = {1, 1};
    for (int k = 0; k < 2 && view && far_quad && less_equal && no_clip; ++k) {
      begin(view);
      clear(0, 0, 0);
      ID3D11DeviceContext_ClearDepthStencilView(g_context, view, D3D11_CLEAR_DEPTH, 1.0f, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, less_equal, 0);
      if (k == 1) ID3D11DeviceContext_RSSetState(g_context, no_clip);
      bind_floats(far_quad);
      ID3D11DeviceContext_Draw(g_context, 6, 0);
      read_target();
      clip_got[k] = pixel(32, 32);
    }
    check(clip_got[0] == 0xFF000000u && clip_got[1] == 0xFFFFFF00u, "DepthClipEnable: clipped at the far plane, or drawn with the depth clamped");
    if (far_quad) ID3D11Buffer_Release(far_quad);
    if (less_equal) ID3D11DepthStencilState_Release(less_equal);
    if (no_clip) ID3D11RasterizerState_Release(no_clip);
    if (view) ID3D11DepthStencilView_Release(view);
    if (depth) ID3D11Texture2D_Release(depth);
    if (base) ID3D11Buffer_Release(base);
    if (nearer) ID3D11Buffer_Release(nearer);
    if (write) ID3D11DepthStencilState_Release(write);
    if (test) ID3D11DepthStencilState_Release(test);
  }
  /* D3D11_FILL_WIREFRAME: the triangle's edges, its inside black */
  {
    ID3D11Buffer *tri = triangle(0.5f, 1, 1, 1);
    ID3D11RasterizerState *wire = raster_state(D3D11_FILL_WIREFRAME, 0, 0, 0, TRUE);
    begin(NULL);
    clear(0, 0, 0);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_RSSetState(g_context, wire);
    bind_floats(tri);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    int lit = 0;
    for (int i = 0; i < SIZE * SIZE; ++i) lit += (g_pixels[i] & 0xFFFFFF) != 0;
    check(wire && lit > 100 && lit < 300 && pixel(32, 40) == 0xFF000000u && pixel(32, 57) == 0xFFFFFFFFu, "D3D11_FILL_WIREFRAME draws a triangle's edges");
    if (wire) ID3D11RasterizerState_Release(wire);
    if (tri) ID3D11Buffer_Release(tri);
  }
  /* Two-sided stencil: the back faces' own operations (D3D11_DEPTH_STENCIL_DESC::BackFace) */
  {
    D3D11_TEXTURE2D_DESC desc = {SIZE, SIZE, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    ID3D11Texture2D *depth = NULL;
    ID3D11DepthStencilView *view = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &depth))) ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, NULL, &view);
    /* (the left triangle faces away - counter-clockwise on the screen -, the right one faces the viewer; a green quad facing the viewer, a white one facing away) */
    const VertexF v[12] = {{-0.9f, 0.8f, 0.5f, 1, 0, 0, 1}, {-0.9f, -0.8f, 0.5f, 1, 0, 0, 1}, {-0.1f, 0.0f, 0.5f, 1, 0, 0, 1},
                           {0.1f, 0.0f, 0.5f, 1, 1, 0, 1}, {0.9f, 0.8f, 0.5f, 1, 1, 0, 1}, {0.9f, -0.8f, 0.5f, 1, 1, 0, 1},
                           {-1, 1, 0.5f, 0, 1, 0, 1}, {3, 1, 0.5f, 0, 1, 0, 1}, {-1, -3, 0.5f, 0, 1, 0, 1},
                           {-1, 1, 0.5f, 1, 1, 1, 1}, {-1, -3, 0.5f, 1, 1, 1, 1}, {3, 1, 0.5f, 1, 1, 1, 1}};
    ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
    D3D11_DEPTH_STENCIL_DESC d;
    memset(&d, 0, sizeof d);
    d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    d.StencilEnable = TRUE;
    d.StencilReadMask = d.StencilWriteMask = 0xFF;
    const D3D11_DEPTH_STENCILOP_DESC replace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
    const D3D11_DEPTH_STENCILOP_DESC invert = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_INVERT, D3D11_COMPARISON_ALWAYS};
    const D3D11_DEPTH_STENCILOP_DESC equal = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL};
    const D3D11_DEPTH_STENCILOP_DESC never = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_NEVER};
    ID3D11DepthStencilState *mark = NULL, *front_test = NULL, *back_test = NULL;
    d.FrontFace = replace, d.BackFace = invert;
    ID3D11Device_CreateDepthStencilState(g_device, &d, &mark);
    d.FrontFace = d.BackFace = equal;
    ID3D11Device_CreateDepthStencilState(g_device, &d, &front_test);
    d.FrontFace = never, d.BackFace = equal;
    ID3D11Device_CreateDepthStencilState(g_device, &d, &back_test);
    if (view && vb && mark && front_test && back_test) {
      begin(view);
      clear(0, 0, 0);
      ID3D11DeviceContext_ClearDepthStencilView(g_context, view, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      bind_floats(vb);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, mark, 1);
      ID3D11DeviceContext_Draw(g_context, 6, 0);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, front_test, 1);
      ID3D11DeviceContext_Draw(g_context, 3, 6);
      ID3D11DeviceContext_OMSetDepthStencilState(g_context, back_test, 0xFF);
      ID3D11DeviceContext_Draw(g_context, 3, 9);
      read_target();
    }
    check(view && pixel(8, 32) == 0xFFFFFFFFu && pixel(56, 32) == 0xFF00FF00u && pixel(32, 2) == 0xFF000000u, "the back faces' stencil operations and comparison");
    ID3D11DepthStencilState *states[3] = {mark, front_test, back_test};
    for (int i = 0; i < 3; ++i) if (states[i]) ID3D11DepthStencilState_Release(states[i]);
    if (vb) ID3D11Buffer_Release(vb);
    if (view) ID3D11DepthStencilView_Release(view);
    if (depth) ID3D11Texture2D_Release(depth);
  }
  /* Dual-source blending (D3D11_BLEND_SRC1_COLOR, INV_SRC1_ALPHA) with ps_mrt's two outputs, into one target */
  {
    ID3D11PixelShader *mrt = NULL;
    ID3D11Device_CreatePixelShader(g_device, dx_ps_mrt_dxbc, sizeof dx_ps_mrt_dxbc, NULL, &mrt);
    D3D11_BLEND_DESC bd;
    memset(&bd, 0, sizeof bd);
    D3D11_RENDER_TARGET_BLEND_DESC *t = &bd.RenderTarget[0];
    t->BlendEnable = TRUE;
    t->SrcBlend = D3D11_BLEND_ONE, t->DestBlend = D3D11_BLEND_SRC1_COLOR, t->BlendOp = D3D11_BLEND_OP_ADD;
    t->SrcBlendAlpha = D3D11_BLEND_ONE, t->DestBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA, t->BlendOpAlpha = D3D11_BLEND_OP_ADD;
    t->RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState *dual = NULL;
    ID3D11Device_CreateBlendState(g_device, &bd, &dual);
    ID3D11Buffer *tri = triangle(0.5f, 0.6f, 0.2f, 0.1f);
    begin(NULL);
    clear(0.5f, 0.5f, 0.5f);
    ID3D11DeviceContext_PSSetShader(g_context, mrt, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(g_context, dual, NULL, 0xFFFFFFFFu);
    bind_floats(tri);
    ID3D11DeviceContext_Draw(g_context, 3, 0);
    read_target();
    const UINT32 p = pixel(32, 40);
    printf("d3d11test: dual-source blending %08x\n", (unsigned)p);
    check(mrt && dual && red(p) >= 165 && red(p) <= 167 && green(p) >= 76 && green(p) <= 77 && blue(p) >= 101 && blue(p) <= 103, "dual-source blending: SV_Target1 as the destination's factor");
    ID3D11DeviceContext_OMSetBlendState(g_context, NULL, NULL, 0xFFFFFFFFu);
    if (dual) ID3D11BlendState_Release(dual);
    if (mrt) ID3D11PixelShader_Release(mrt);
    if (tri) ID3D11Buffer_Release(tri);
  }
  /* Logic operations (Wine's test_logic_op): OutputMergerLogicOp, CreateBlendState1's rules, and every operation on an R8G8B8A8_UINT target cleared to (0, 255, 0, 255)
   * that a shader writes (0, 0, 255, 255) into */
  {
    D3D11_FEATURE_DATA_D3D11_OPTIONS o;
    memset(&o, 0, sizeof o);
    check(SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o)) && o.OutputMergerLogicOp, "D3D11_FEATURE_D3D11_OPTIONS: OutputMergerLogicOp");
    ID3D11Device1 *device1 = NULL;
    ID3D11Device_QueryInterface(g_device, &IID_ID3D11Device1, (void **)&device1);
    D3D11_BLEND_DESC1 bd;
    memset(&bd, 0, sizeof bd);
    bd.IndependentBlendEnable = TRUE;
    bd.RenderTarget[0].LogicOpEnable = TRUE;
    bd.RenderTarget[0].LogicOp = D3D11_LOGIC_OP_CLEAR;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    bd.RenderTarget[1] = bd.RenderTarget[0];
    bd.RenderTarget[1].SrcBlendAlpha = D3D11_BLEND_ZERO;
    ID3D11BlendState1 *state = NULL;
    HRESULT hr = device1 ? ID3D11Device1_CreateBlendState1(device1, &bd, &state) : E_FAIL;
    check(hr == E_INVALIDARG && !state, "CreateBlendState1: logic operations with IndependentBlendEnable are E_INVALIDARG");
    bd.IndependentBlendEnable = FALSE;
    bd.RenderTarget[0].BlendEnable = TRUE;
    hr = device1 ? ID3D11Device1_CreateBlendState1(device1, &bd, &state) : E_FAIL;
    check(hr == E_INVALIDARG && !state, "CreateBlendState1: blending and a logic operation at once is E_INVALIDARG");
    bd.RenderTarget[0].BlendEnable = FALSE;
    static const struct { D3D11_LOGIC_OP op; UINT32 colour; } tests[] = {
        {D3D11_LOGIC_OP_CLEAR, 0x00000000}, {D3D11_LOGIC_OP_NOR, 0x000000ff}, {D3D11_LOGIC_OP_AND_INVERTED, 0x0000ff00}, {D3D11_LOGIC_OP_COPY_INVERTED, 0x0000ffff},
        {D3D11_LOGIC_OP_AND_REVERSE, 0x00ff0000}, {D3D11_LOGIC_OP_INVERT, 0x00ff00ff}, {D3D11_LOGIC_OP_XOR, 0x00ffff00}, {D3D11_LOGIC_OP_NAND, 0x00ffffff},
        {D3D11_LOGIC_OP_AND, 0xff000000}, {D3D11_LOGIC_OP_EQUIV, 0xff0000ff}, {D3D11_LOGIC_OP_NOOP, 0xff00ff00}, {D3D11_LOGIC_OP_OR_INVERTED, 0xff00ffff},
        {D3D11_LOGIC_OP_COPY, 0xffff0000}, {D3D11_LOGIC_OP_OR_REVERSE, 0xffff00ff}, {D3D11_LOGIC_OP_OR, 0xffffff00}, {D3D11_LOGIC_OP_SET, 0xffffffff}};
    ID3D11Texture2D *target = texture2d(SIZE, SIZE, 1, DXGI_FORMAT_R8G8B8A8_UINT, D3D11_BIND_RENDER_TARGET);
    ID3D11RenderTargetView *rtv = NULL;
    if (target) ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)target, NULL, &rtv);
    ID3D11PixelShader *ps = NULL;
    ID3D11Device_CreatePixelShader(g_device, dx_ps_int_write_dxbc, sizeof dx_ps_int_write_dxbc, NULL, &ps);
    const VertexF quad[6] = {{-1, -1, 0.5f, 0, 0, 1, 1}, {-1, 1, 0.5f, 0, 0, 1, 1}, {1, -1, 0.5f, 0, 0, 1, 1}, {1, -1, 0.5f, 0, 0, 1, 1}, {-1, 1, 0.5f, 0, 0, 1, 1}, {1, 1, 0.5f, 0, 0, 1, 1}};
    ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, quad, sizeof quad);
    int good = 0;
    static UINT32 texels[SIZE * SIZE];
    for (UINT i = 0; device1 && rtv && ps && vb && i < sizeof tests / sizeof tests[0]; ++i) {
      bd.RenderTarget[0].LogicOp = tests[i].op;
      state = NULL;
      if (FAILED(ID3D11Device1_CreateBlendState1(device1, &bd, &state)) || !state) continue;
      begin(NULL);
      ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &rtv, NULL);
      const float clear_colour[4] = {0, 255, 0, 255};
      ID3D11DeviceContext_ClearRenderTargetView(g_context, rtv, clear_colour);
      ID3D11DeviceContext_OMSetBlendState(g_context, (ID3D11BlendState *)state, NULL, 0xFFFFFFFFu);
      ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
      bind_floats(vb);
      ID3D11DeviceContext_Draw(g_context, 6, 0);
      ID3D11BlendState1_Release(state);
      if (texture2d_read(target, 0, texels, 4) && texels[32 * SIZE + 32] == tests[i].colour && texels[5 * SIZE + 60] == tests[i].colour) ++good;
      else printf("d3d11test: logic op %u gave %08x, not %08x\n", (unsigned)tests[i].op, (unsigned)texels[32 * SIZE + 32], (unsigned)tests[i].colour);
    }
    check(good == 16, "the sixteen logic operations on an R8G8B8A8_UINT target");
    ID3D11DeviceContext_OMSetBlendState(g_context, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &g_target_view, NULL);
    if (vb) ID3D11Buffer_Release(vb);
    if (ps) ID3D11PixelShader_Release(ps);
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (target) ID3D11Texture2D_Release(target);
    if (device1) ID3D11Device1_Release(device1);
  }
  ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, NULL, 0);
}

/* ---- sampler state: border colours of any value, fractional levels of detail, anisotropic filtering ------------------------------------------------------------------------ */

/* A texture of `levels` levels, each one grey (shades[level] in every channel, opaque), w x h at level 0. */
static ID3D11ShaderResourceView *grey_levels(UINT w, UINT h, UINT levels, const BYTE *shades, ID3D11Texture2D **out) {
  static UINT32 texels[256 * 64];
  D3D11_SUBRESOURCE_DATA initial[8];
  UINT32 *at = texels;
  for (UINT l = 0; l < levels && l < 8; ++l) {
    const UINT lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
    for (UINT i = 0; i < lw * lh; ++i) at[i] = 0xFF000000u | shades[l] * 0x010101u;
    initial[l].pSysMem = at, initial[l].SysMemPitch = lw * 4, initial[l].SysMemSlicePitch = 0;
    at += lw * lh;
  }
  D3D11_TEXTURE2D_DESC desc = {w, h, levels, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *t = NULL;
  ID3D11ShaderResourceView *view = NULL;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, initial, &t))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)t, NULL, &view);
  *out = t;
  return view;
}
/* Draws a quad over the whole target with texture coordinates (0, 0) .. (su, sv) - vs.dxbc's coordinate is twice the colour - sampling with `sampler` through ps_show; the
 * pixel in the middle. */
static UINT32 sample_quad(ID3D11ShaderResourceView *view, const D3D11_SAMPLER_DESC *sd, float u0, float v0, float u1, float v1) {
  const VertexF v[6] = {{-1, 1, 0.5f, u0 / 2, v0 / 2, 1, 1}, {1, 1, 0.5f, u1 / 2, v0 / 2, 1, 1}, {-1, -1, 0.5f, u0 / 2, v1 / 2, 1, 1},
                        {-1, -1, 0.5f, u0 / 2, v1 / 2, 1, 1}, {1, 1, 0.5f, u1 / 2, v0 / 2, 1, 1}, {1, -1, 0.5f, u1 / 2, v1 / 2, 1, 1}};
  ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  ID3D11PixelShader *show = NULL;
  ID3D11Device_CreatePixelShader(g_device, dx_ps_show_dxbc, sizeof dx_ps_show_dxbc, NULL, &show);
  ID3D11SamplerState *sampler = NULL;
  ID3D11Device_CreateSamplerState(g_device, sd, &sampler);
  UINT32 result = 0;
  if (vb && show && sampler && view) {
    begin(NULL);
    clear(0, 0, 0);
    ID3D11DeviceContext_PSSetShader(g_context, show, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
    bind_floats(vb);
    ID3D11DeviceContext_Draw(g_context, 6, 0);
    read_target();
    result = pixel(32, 32);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  }
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (show) ID3D11PixelShader_Release(show);
  if (vb) ID3D11Buffer_Release(vb);
  return result;
}
static int grey_near(UINT32 p, int value) { return red(p) >= value - 2 && red(p) <= value + 2 && green(p) == red(p) && blue(p) == red(p); }

/* Draws a quad over the target with vs_vol (the texture coordinate is the vertex colour) from (u0, v0, w) at the top left to (u1, v1, w) at the bottom right, sampling `view` with
 * `sd` through `ps_code`; the pixel in the middle. */
static UINT32 sample_quad_vol(ID3D11ShaderResourceView *view, const D3D11_SAMPLER_DESC *sd, const BYTE *ps_code, SIZE_T ps_size, float u0, float v0, float u1, float v1, float w) {
  const VertexF v[6] = {{-1, 1, 0.5f, u0, v0, w, 1}, {1, 1, 0.5f, u1, v0, w, 1}, {-1, -1, 0.5f, u0, v1, w, 1}, {-1, -1, 0.5f, u0, v1, w, 1}, {1, 1, 0.5f, u1, v0, w, 1}, {1, -1, 0.5f, u1, v1, w, 1}};
  ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps = NULL;
  ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  ID3D11Device_CreatePixelShader(g_device, ps_code, ps_size, NULL, &ps);
  ID3D11SamplerState *sampler = NULL;
  ID3D11Device_CreateSamplerState(g_device, sd, &sampler);
  UINT32 result = 0;
  if (vb && vs && ps && sampler && view) {
    begin(NULL);
    clear(0, 0, 0);
    ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
    bind_floats(vb);
    ID3D11DeviceContext_Draw(g_context, 6, 0);
    read_target();
    result = pixel(32, 32);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  }
  if (sampler) ID3D11SamplerState_Release(sampler);
  if (ps) ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (vb) ID3D11Buffer_Release(vb);
  return result;
}
/* The trilinear (sd as it is), anisotropy 2 and anisotropy 4 lookups of a volume (256 x 64 x 4, its three levels each one grey of `shades`) and of a cube (faces 256 x 256, the same
 * levels), each with four texels a pixel across and one down: the volume's slice in the middle, the cube's +Z face from (-1, -0.25) to (1, 0.25). */
static void sample_aniso_kinds(D3D11_SAMPLER_DESC *sd, const BYTE *shades, UINT32 volume[3], UINT32 cube[3]) {
  volume[0] = volume[1] = volume[2] = cube[0] = cube[1] = cube[2] = 0;
  const D3D11_FILTER filter = sd->Filter;
  D3D11_SUBRESOURCE_DATA initial[3 * 6];
  /* (every subresource of a level points at one run of texels of its grey: the levels are at most 256 x 256) */
  static UINT32 runs[3][256 * 256];
  for (UINT l = 0; l < 3; ++l)
    for (UINT i = 0; i < 256 * 256; ++i) runs[l][i] = 0xFF000000u | shades[l] * 0x010101u;
  D3D11_TEXTURE3D_DESC vd = {256, 64, 4, 3, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  for (UINT l = 0; l < 3; ++l) initial[l].pSysMem = runs[l], initial[l].SysMemPitch = (256 >> l) * 4, initial[l].SysMemSlicePitch = (256 >> l) * (64 >> l) * 4;
  ID3D11Texture3D *v3 = NULL;
  ID3D11ShaderResourceView *view = NULL;
  if (SUCCEEDED(ID3D11Device_CreateTexture3D(g_device, &vd, initial, &v3))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)v3, NULL, &view);
  for (UINT k = 0; k < 3 && view; ++k) {
    sd->Filter = k == 0 ? filter : D3D11_FILTER_ANISOTROPIC;
    sd->MaxAnisotropy = k == 0 ? 1 : 2 * k;
    volume[k] = sample_quad_vol(view, sd, dx_ps_tex3d_dxbc, sizeof dx_ps_tex3d_dxbc, 0, 0, 1, 1, 0.5f);
  }
  if (view) ID3D11ShaderResourceView_Release(view);
  if (v3) ID3D11Texture3D_Release(v3);
  view = NULL;
  D3D11_TEXTURE2D_DESC cd = {256, 256, 3, 6, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TEXTURECUBE};
  for (UINT f = 0; f < 6; ++f)
    for (UINT l = 0; l < 3; ++l) initial[f * 3 + l].pSysMem = runs[l], initial[f * 3 + l].SysMemPitch = (256 >> l) * 4, initial[f * 3 + l].SysMemSlicePitch = 0;
  ID3D11Texture2D *c2 = NULL;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &cd, initial, &c2))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)c2, NULL, &view);
  for (UINT k = 0; k < 3 && view; ++k) {
    sd->Filter = k == 0 ? filter : D3D11_FILTER_ANISOTROPIC;
    sd->MaxAnisotropy = k == 0 ? 1 : 2 * k;
    cube[k] = sample_quad_vol(view, sd, dx_ps_texcube_dxbc, sizeof dx_ps_texcube_dxbc, -1, -0.25f, 1, 0.25f, 1);
  }
  if (view) ID3D11ShaderResourceView_Release(view);
  if (c2) ID3D11Texture2D_Release(c2);
  sd->Filter = filter;
  sd->MaxAnisotropy = 1;
}

/* Several viewports (RSSetViewports of two, RSGetViewports): a geometry shader sends triangle n to viewport n; and what OPTIONS3 says of the layer and viewport from a vertex shader. */
static void test_viewports(int layer_any_stage) {
  ID3D11GeometryShader *gs = NULL;
  ID3D11Device_CreateGeometryShader(g_device, dx_gs_viewport_dxbc, sizeof dx_gs_viewport_dxbc, NULL, &gs);
  const VertexF v[9] = {{-1, -1, 0.5f, 1, 0, 0, 1}, {-1, 3, 0.5f, 1, 0, 0, 1}, {3, -1, 0.5f, 1, 0, 0, 1},
                        {-1, -1, 0.5f, 0, 1, 0, 1}, {-1, 3, 0.5f, 0, 1, 0, 1}, {3, -1, 0.5f, 0, 1, 0, 1},
                        {-0.4f, -0.4f, 0.5f, 0, 0, 1, 1}, {0.0f, 0.4f, 0.5f, 0, 0, 1, 1}, {0.4f, -0.4f, 0.5f, 0, 0, 1, 1}};
  ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
  begin(NULL);
  clear(0, 0, 0);
  const D3D11_VIEWPORT halves[2] = {{0, 0, SIZE / 2, SIZE, 0, 1}, {SIZE / 2, 0, SIZE / 2, SIZE, 0, 1}};
  ID3D11DeviceContext_RSSetViewports(g_context, 2, halves);
  D3D11_VIEWPORT back[3];
  UINT count = 0;
  ID3D11DeviceContext_RSGetViewports(g_context, &count, NULL);
  check(count == 2, "RSGetViewports: two viewports bound");
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_GSSetShader(g_context, gs, NULL, 0);
  bind_floats(vb);
  ID3D11DeviceContext_Draw(g_context, 9, 0);
  ID3D11DeviceContext_GSSetShader(g_context, NULL, NULL, 0);
  read_target();
  printf("d3d11test: viewports %08x %08x %08x\n", (unsigned)pixel(4, 4), (unsigned)pixel(60, 4), (unsigned)pixel(16, 32));
  check(gs && vb && pixel(4, 4) == 0xFFFF0000u && pixel(60, 60) == 0xFF00FF00u && pixel(16, 32) == 0xFF0000FFu,
        "SV_ViewportArrayIndex: each triangle in its viewport, an index past the ones set in the first");
  count = 3;
  ID3D11DeviceContext_RSGetViewports(g_context, &count, back);
  check(back[1].TopLeftX == SIZE / 2 && back[2].Width == 0, "RSGetViewports gives them back, zeros after");
  D3D11_FEATURE_DATA_D3D11_OPTIONS3 o3;
  memset(&o3, 0xCC, sizeof o3);
  check(SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_D3D11_OPTIONS3, &o3, sizeof o3)) && o3.VPAndRTArrayIndexFromAnyShaderFeedingRasterizer == layer_any_stage,
        "D3D11_FEATURE_D3D11_OPTIONS3: the layer and viewport from a vertex shader on the CPU renderer and Venus");
  if (vb) ID3D11Buffer_Release(vb);
  if (gs) ID3D11GeometryShader_Release(gs);
}

static void test_fixed_state_gaps(int software, int min_max);
static void test_sampler_state(void) {
  IDXGIDevice *dxgi = NULL;
  IDXGIAdapter *adapter = NULL;
  DXGI_ADAPTER_DESC1 ad;
  memset(&ad, 0, sizeof ad);
  ID3D11Device_QueryInterface(g_device, &IID_IDXGIDevice, (void **)&dxgi);
  if (dxgi && SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) && adapter) {
    IDXGIAdapter1 *a1 = NULL;
    if (SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&a1)) && a1) {
      IDXGIAdapter1_GetDesc1(a1, &ad);
      IDXGIAdapter1_Release(a1);
    }
    IDXGIAdapter_Release(adapter);
  }
  if (dxgi) IDXGIDevice_Release(dxgi);
  const int software = (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
  /* (the CPU renderer and the Venus device - the host's Vulkan - take the layer and viewport from a vertex shader; virgl does not) */
  const int venus = wcsstr(ad.Description, L"Venus") != NULL;
  test_viewports(software || venus);
  /* (MinMaxFiltering: the CPU renderer, and Venus where the host's Vulkan has samplerFilterMinmax - every desktop driver -; not virgl) */
  test_fixed_state_gaps(software, software || venus);
  D3D11_SAMPLER_DESC sd;
  memset(&sd, 0, sizeof sd);
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
  sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sd.MaxLOD = 3.402823466e+38f;
  /* D3D11_TEXTURE_ADDRESS_BORDER with a BorderColor of any value */
  const BYTE white[3] = {255, 0, 255};
  ID3D11Texture2D *tex = NULL;
  ID3D11ShaderResourceView *view = grey_levels(2, 2, 1, white, &tex);
  sd.BorderColor[0] = 0.2f, sd.BorderColor[1] = 0.4f, sd.BorderColor[2] = 0.6f, sd.BorderColor[3] = 1.0f;
  const UINT32 border = sample_quad(view, &sd, 2.0f, 2.0f, 3.0f, 3.0f), inside = sample_quad(view, &sd, 0, 0, 1, 1);
  printf("d3d11test: border colour %08x, inside %08x\n", (unsigned)border, (unsigned)inside);
  check(border == 0xFF336699u && inside == 0xFFFFFFFFu, "D3D11_TEXTURE_ADDRESS_BORDER with the BorderColor (0.2, 0.4, 0.6, 1)");
  if (view) ID3D11ShaderResourceView_Release(view);
  if (tex) ID3D11Texture2D_Release(tex);
  /* Fractional levels of detail, levels of one grey each (255, 0, 255): MaxLOD 0.3 of a texture drawn minified (lambda 2): 0.7 of level 0 and 0.3 of level 1, 178.5; MinLOD 0.3
   * of one drawn at its size (lambda 0); MipLODBias 0.3 the same (a step of 1 / 16 would make them 191) */
  {
    const BYTE shades[3] = {255, 0, 255};
    view = grey_levels(64, 64, 3, shades, &tex);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = 0.3f;
    const UINT32 max_lod = sample_quad(view, &sd, 0, 0, 4, 4);
    sd.MaxLOD = 3.402823466e+38f, sd.MinLOD = 0.3f;
    const UINT32 min_lod = sample_quad(view, &sd, 0, 0, 1, 1);
    sd.MinLOD = 0, sd.MipLODBias = 0.3f;
    const UINT32 bias = sample_quad(view, &sd, 0, 0, 1, 1);
    printf("d3d11test: MaxLOD 0.3 %08x, MinLOD 0.3 %08x, MipLODBias 0.3 %08x\n", (unsigned)max_lod, (unsigned)min_lod, (unsigned)bias);
    check(grey_near(max_lod, 178) && grey_near(min_lod, 178) && grey_near(bias, 178), "MaxLOD, MinLOD and MipLODBias of 0.3 as they are");
    sd.MipLODBias = 0;
    if (view) ID3D11ShaderResourceView_Release(view);
    if (tex) ID3D11Texture2D_Release(tex);
  }
  /* Anisotropic filtering: a 256 x 64 texture over the 64 x 64 target, four texels a pixel across and one down (levels 255, 128, 0): trilinear filtering reads level 2
   * (lambda 2, black); D3D11_FILTER_ANISOTROPIC of 2 takes two lookups at lambda 1 (128) and of 4 four at lambda 0 (white) */
  {
    const BYTE shades[3] = {255, 128, 0};
    view = grey_levels(256, 64, 3, shades, &tex);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    const UINT32 trilinear = sample_quad(view, &sd, 0, 0, 1, 1);
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 2;
    const UINT32 two = sample_quad(view, &sd, 0, 0, 1, 1);
    sd.MaxAnisotropy = 4;
    const UINT32 four = sample_quad(view, &sd, 0, 0, 1, 1);
    printf("d3d11test: trilinear %08x, anisotropy 2 %08x, 4 %08x (%s)\n", (unsigned)trilinear, (unsigned)two, (unsigned)four, software ? "the CPU renderer" : "hardware");
    check(grey_near(trilinear, 0), "a texture four times narrower than it is high: trilinear filtering reads the level of the longer axis");
    /* (the CPU renderer filters as EXT_texture_filter_anisotropic's reference; how a GPU does is its own - virglrenderer 1.3.0 leaves the anisotropy of its sampler objects out) */
    if (software) check(grey_near(two, 128) && grey_near(four, 255), "D3D11_FILTER_ANISOTROPIC: MaxAnisotropy lookups along the longer axis, at the level of the shorter");
    else check(red(two) >= red(trilinear) && red(four) >= red(two), "D3D11_FILTER_ANISOTROPIC: no blurrier than trilinear filtering");
    if (view) ID3D11ShaderResourceView_Release(view);
    if (tex) ID3D11Texture2D_Release(tex);
  }
  /* The same footprint on a volume (256 x 64 x 4, a slice in the middle) and on the +Z face of a cube (256 x 256, a quarter of its height over the target): the levels 255, 128, 0 */
  {
    const BYTE shades[3] = {255, 128, 0};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.MaxAnisotropy = 1;
    UINT32 volume[3], cube[3];
    sample_aniso_kinds(&sd, shades, volume, cube);
    printf("d3d11test: volume trilinear %08x, anisotropy 2 %08x, 4 %08x; cube %08x %08x %08x\n", (unsigned)volume[0], (unsigned)volume[1], (unsigned)volume[2], (unsigned)cube[0],
           (unsigned)cube[1], (unsigned)cube[2]);
    check(grey_near(volume[0], 0) && grey_near(cube[0], 0), "a volume and a cube four times narrower than high: trilinear filtering reads the level of the longer axis");
    if (software)
      check(grey_near(volume[1], 128) && grey_near(volume[2], 255) && grey_near(cube[1], 128) && grey_near(cube[2], 255),
            "D3D11_FILTER_ANISOTROPIC of a volume and a cube: MaxAnisotropy lookups along the longer axis, at the level of the shorter");
    else
      check(red(volume[2]) >= red(volume[0]) && red(cube[2]) >= red(cube[0]), "D3D11_FILTER_ANISOTROPIC of a volume and a cube: no blurrier than trilinear filtering");
  }
}

/* ---- depth views of levels and layers, copies of depth textures, SetResourceMinLOD ------------------------------------------------------------------------------------------ */

static float depth11(UINT level, UINT layer) { return (float)(1 + 4 * level + layer) / 16.0f; }
static UINT32 unorm24_11(float v) { return (UINT32)((double)v * 16777215.0 + 0.5); }
/* A D24S8 depth texture (R24G8_TYPELESS, read by shaders too) of 16 x 16, two slices and two levels, each subresource cleared through a depth view of it to depth11(level, slice) and
 * the stencil 10 * level + slice + 1. */
static ID3D11Texture2D *cleared_depth11(DXGI_FORMAT format, DXGI_FORMAT dsv_format) {
  D3D11_TEXTURE2D_DESC desc = {16, 16, 2, 2, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *t = NULL;
  if (FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &t)) || !t) return NULL;
  for (UINT m = 0; m < 2; ++m)
    for (UINT l = 0; l < 2; ++l) {
      D3D11_DEPTH_STENCIL_VIEW_DESC dv;
      memset(&dv, 0, sizeof dv);
      dv.Format = dsv_format;
      dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
      dv.Texture2DArray.MipSlice = m, dv.Texture2DArray.FirstArraySlice = l, dv.Texture2DArray.ArraySize = 1;
      ID3D11DepthStencilView *view = NULL;
      if (SUCCEEDED(ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)t, &dv, &view)) && view) {
        ID3D11DeviceContext_ClearDepthStencilView(g_context, view, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, depth11(m, l), (UINT8)(10 * m + l + 1));
        ID3D11DepthStencilView_Release(view);
      }
    }
  return t;
}
/* A staging texture of 16 x 16, two slices and two levels. */
static ID3D11Texture2D *staging11(DXGI_FORMAT format, UINT access) {
  D3D11_TEXTURE2D_DESC desc = {16, 16, 2, 2, format, {1, 0}, D3D11_USAGE_STAGING, 0, access, 0};
  ID3D11Texture2D *t = NULL;
  return SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &t)) ? t : NULL;
}

/* D32_FLOAT_S8X24_UINT keeps all 32 bits of its float depth: a depth texture cleared to 1/3 and one written from a staging texture with depths no 24-bit code holds, copied out
 * again (typed and typeless staging textures), give the same floats back, and the stencil after them; a view of the depth (R32_FLOAT_X8X24_TYPELESS) is made. */
static void test_d32s8_11(void) {
  const float third = 1.0f / 3.0f;
  D3D11_TEXTURE2D_DESC desc = {16, 16, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *depth = NULL, *typed = NULL, *raw = NULL;
  ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &depth);
  D3D11_TEXTURE2D_DESC sd = {16, 16, 1, 1, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
  ID3D11Device_CreateTexture2D(g_device, &sd, NULL, &typed);
  sd.Format = DXGI_FORMAT_R32G8X24_TYPELESS, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Device_CreateTexture2D(g_device, &sd, NULL, &raw);
  check(depth && typed && raw, "D32S8 depth and staging textures");
  if (depth && typed && raw) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dv;
    memset(&dv, 0, sizeof dv);
    dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, &dv, &dsv);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView *srv = NULL, *stencil_srv = NULL;
    check(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)depth, &sv, &srv)) && srv, "an R32_FLOAT_X8X24_TYPELESS view of a D32S8 texture");
    sv.Format = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
    check(SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)depth, &sv, &stencil_srv)) && stencil_srv, "an X32_TYPELESS_G8X24_UINT view of a D32S8 texture");
    if (dsv) ID3D11DeviceContext_ClearDepthStencilView(g_context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, third, 77);
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)raw, (ID3D11Resource *)depth);
    D3D11_MAPPED_SUBRESOURCE mapped;
    float cleared = 0.0f;
    BYTE cleared_stencil = 0;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)raw, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
      const BYTE *texel = (const BYTE *)mapped.pData + 5 * mapped.RowPitch + 5 * 8;
      memcpy(&cleared, texel, 4);
      cleared_stencil = texel[4];
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)raw, 0);
    }
    printf("d3d11test: D32S8 cleared to 1/3: %.9g (%08x), stencil %u\n", cleared, (unsigned)*(const UINT32 *)&cleared, cleared_stencil);
    check(memcmp(&cleared, &third, 4) == 0 && cleared_stencil == 77, "a D32S8 depth texture cleared to 1/3 keeps the float's 32 bits");
    /* (depths of every bit: no 24-bit code holds them) */
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)typed, 0, D3D11_MAP_WRITE, 0, &mapped)) && mapped.pData) {
      for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) {
          BYTE *texel = (BYTE *)mapped.pData + y * mapped.RowPitch + x * 8;
          const float f = 0.1234567f + (float)(y * 16 + x) * 1e-7f;
          memcpy(texel, &f, 4);
          texel[4] = (BYTE)(x + y), texel[5] = texel[6] = texel[7] = 0;
        }
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)typed, 0);
    }
    /* (through a depth buffer that shaders do not read - a D32_FLOAT_S8X24_UINT texture of BIND_DEPTH_STENCIL alone -, as the staging texture is one) */
    D3D11_TEXTURE2D_DESC bd = desc;
    bd.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT, bd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D *buffer = NULL;
    ID3D11Device_CreateTexture2D(g_device, &bd, NULL, &buffer);
    if (buffer) {
      ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)buffer, (ID3D11Resource *)typed);
      ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)raw, (ID3D11Resource *)buffer);
      ID3D11Texture2D_Release(buffer);
    }
    int bad = 0;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)raw, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
      for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) {
          const BYTE *texel = (const BYTE *)mapped.pData + y * mapped.RowPitch + x * 8;
          const float f = 0.1234567f + (float)(y * 16 + x) * 1e-7f;
          const int wrong = memcmp(texel, &f, 4) != 0 || texel[4] != (BYTE)(x + y);
          if (wrong && !bad) {
            UINT32 got = 0, want = 0;
            memcpy(&got, texel, 4), memcpy(&want, &f, 4);
            printf("  d3d11test: D32S8 texel %u, %u: depth %08x stencil %u, want %08x %u\n", x, y, (unsigned)got, texel[4], (unsigned)want, (unsigned)(x + y));
          }
          bad += wrong;
        }
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)raw, 0);
    } else {
      ++bad;
    }
    printf("d3d11test: D32S8 written from a staging texture and copied out: %d texels wrong\n", bad);
    check(bad == 0, "a D32S8 depth texture keeps 32-bit float depth through copies (and the stencil)");
    if (srv) ID3D11ShaderResourceView_Release(srv);
    if (stencil_srv) ID3D11ShaderResourceView_Release(stencil_srv);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
  }
  if (raw) ID3D11Texture2D_Release(raw);
  if (typed) ID3D11Texture2D_Release(typed);
  if (depth) ID3D11Texture2D_Release(depth);
}

/* Depth views of any level and slice: a slice of level 1 (an array view of one slice), sampled; copies of depth textures - into a staging texture of the typed format and of the
 * typeless one (CopyResource; mapped: the 24-bit depth with the stencil above it), from a staging texture into a depth texture, a subresource into a subresource
 * (CopySubresourceRegion: both planes), a part of one (not copied); and SetResourceMinLOD (the most detailed level of the texture, whatever level a view starts at). */
static void test_depth_textures_11(void) {
  ID3D11Texture2D *depth = cleared_depth11(DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT);
  check(depth != NULL, "a D24S8 depth texture of two slices and two levels that shaders read");
  if (!depth) return;
  /* the view of slice 1 of level 1, sampled by a shader that declares an array */
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps = NULL;
  ID3D11SamplerState *sampler = point_sampler();
  ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_texarray_dxbc, sizeof dx_ps_texarray_dxbc, NULL, &ps);
  D3D11_SHADER_RESOURCE_VIEW_DESC sv;
  memset(&sv, 0, sizeof sv);
  sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
  sv.Texture2DArray.MostDetailedMip = 1, sv.Texture2DArray.MipLevels = 1, sv.Texture2DArray.FirstArraySlice = 1, sv.Texture2DArray.ArraySize = 1;
  ID3D11ShaderResourceView *view = NULL;
  const HRESULT hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)depth, &sv, &view);
  check(SUCCEEDED(hr) && view, "a shader resource view of a slice of a level of a depth texture");
  if (view && vs && ps && sampler) {
    const UINT32 got = draw_lookup(vs, ps, view, sampler, 0.5f, 0.5f, 0);
    printf("d3d11test: depth view of level 1 slice 1 %08x (want red %u)\n", (unsigned)got, (unsigned)(depth11(1, 1) * 255.0f + 0.5f));
    check(red(got) == (int)(depth11(1, 1) * 255.0f + 0.5f), "the depth of level 1 slice 1 through a view of it");
  }
  if (view) ID3D11ShaderResourceView_Release(view);
  if (ps) ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (sampler) ID3D11SamplerState_Release(sampler);
  /* copies into staging textures, the typed depth format and the typeless one, mapped */
  ID3D11Texture2D *typed = staging11(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE), *raw = staging11(DXGI_FORMAT_R24G8_TYPELESS, D3D11_CPU_ACCESS_READ);
  check(typed && raw, "staging textures of D24_UNORM_S8_UINT and R24G8_TYPELESS");
  if (typed && raw) {
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)typed, (ID3D11Resource *)depth);
    ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)raw, (ID3D11Resource *)depth);
    int wrong = 0;
    for (UINT sub = 0; sub < 4; ++sub) {
      const UINT m = sub % 2, l = sub / 2, w = 16 >> m;
      const UINT32 want = unorm24_11(depth11(m, l)) | (10u * m + l + 1) << 24;
      ID3D11Texture2D *both[2] = {typed, raw};
      for (int k = 0; k < 2; ++k) {
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (FAILED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)both[k], sub, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) { ++wrong; continue; }
        const UINT32 *texels = mapped.pData;
        if (texels[0] != want || texels[(w - 1) * mapped.RowPitch / 4 + w - 1] != want) {
          if (!wrong) printf("  d3d11test: depth copy subresource %u (%s) %08x, want %08x\n", sub, k ? "typeless" : "typed", (unsigned)texels[0], (unsigned)want);
          ++wrong;
        }
        ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)both[k], sub);
      }
    }
    check(wrong == 0, "CopyResource of a depth texture into staging textures: the 24-bit depth and the stencil of every subresource");
    /* a staging texture written and copied into a depth texture, then out again */
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)typed, 0, D3D11_MAP_WRITE, 0, &mapped)) && mapped.pData) {
      for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) ((UINT32 *)((BYTE *)mapped.pData + y * mapped.RowPitch))[x] = (y * 16 + x) * 65793u | (x + y) << 24;
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)typed, 0);
    }
    ID3D11Texture2D *other = cleared_depth11(DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT);
    if (other) {
      ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)other, 0, 0, 0, 0, (ID3D11Resource *)typed, 0, NULL);
      /* (a part of a subresource of a depth texture is not copied) */
      const D3D11_BOX half = {0, 0, 0, 8, 16, 1};
      ID3D11DeviceContext_CopySubresourceRegion(g_context, (ID3D11Resource *)other, 2, 0, 0, 0, (ID3D11Resource *)typed, 0, &half);
      ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)raw, (ID3D11Resource *)other);
      int bad = 0;
      if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)raw, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
        for (UINT y = 0; y < 16; ++y)
          for (UINT x = 0; x < 16; ++x) bad += ((const UINT32 *)((const BYTE *)mapped.pData + y * mapped.RowPitch))[x] != ((y * 16 + x) * 65793u | (x + y) << 24);
        ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)raw, 0);
      } else {
        ++bad;
      }
      UINT32 kept = 0;
      if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)raw, 2, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
        kept = *(const UINT32 *)mapped.pData;
        ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)raw, 2);
      }
      printf("d3d11test: a depth texture written from a staging one: %u texels wrong; slice 1 after a part copy %08x\n", bad, (unsigned)kept);
      check(bad == 0, "CopySubresourceRegion from a staging texture into a depth texture: the depth and the stencil");
      check(kept == (unorm24_11(depth11(0, 1)) | 2u << 24), "CopySubresourceRegion of part of a depth texture's subresource copies nothing");
      ID3D11Texture2D_Release(other);
    }
  }
  if (raw) ID3D11Texture2D_Release(raw);
  if (typed) ID3D11Texture2D_Release(typed);
  ID3D11Texture2D_Release(depth);

  /* SetResourceMinLOD: levels 255, 128, 0 of a texture drawn at its size (level 0 of the view) */
  const BYTE shades[3] = {255, 128, 0};
  ID3D11Texture2D *tex = NULL;
  ID3D11ShaderResourceView *whole = grey_levels(64, 64, 3, shades, &tex), *from1 = NULL;
  if (tex) {
    D3D11_SHADER_RESOURCE_VIEW_DESC v1;
    memset(&v1, 0, sizeof v1);
    v1.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    v1.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v1.Texture2D.MostDetailedMip = 1, v1.Texture2D.MipLevels = (UINT)-1;
    ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)tex, &v1, &from1);
  }
  D3D11_SAMPLER_DESC sd;
  memset(&sd, 0, sizeof sd);
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = 3.402823466e+38f;
  if (whole && from1) {
    const UINT32 none = sample_quad(whole, &sd, 0, 0, 1, 1);
    ID3D11DeviceContext_SetResourceMinLOD(g_context, (ID3D11Resource *)tex, 1.0f);
    const FLOAT got_lod = ID3D11DeviceContext_GetResourceMinLOD(g_context, (ID3D11Resource *)tex);
    const UINT32 one = sample_quad(whole, &sd, 0, 0, 1, 1), view_one = sample_quad(from1, &sd, 0, 0, 1, 1);
    ID3D11DeviceContext_SetResourceMinLOD(g_context, (ID3D11Resource *)tex, 2.0f);
    const UINT32 view_two = sample_quad(from1, &sd, 0, 0, 1, 1);
    ID3D11DeviceContext_SetResourceMinLOD(g_context, (ID3D11Resource *)tex, 0.0f);
    const UINT32 back = sample_quad(whole, &sd, 0, 0, 1, 1);
    printf("d3d11test: SetResourceMinLOD none %08x, 1 %08x (got %g), a view from level 1 with 1 %08x and 2 %08x, 0 again %08x\n", (unsigned)none, (unsigned)one, got_lod, (unsigned)view_one,
           (unsigned)view_two, (unsigned)back);
    check(grey_near(none, 255) && grey_near(one, 128) && got_lod == 1.0f && grey_near(back, 255), "SetResourceMinLOD 1: level 1 is the most detailed sampled; GetResourceMinLOD");
    check(grey_near(view_one, 128) && grey_near(view_two, 0), "SetResourceMinLOD counts the texture's levels: a view from level 1 reads its first, then (2) its second");
  }
  if (from1) ID3D11ShaderResourceView_Release(from1);
  if (whole) ID3D11ShaderResourceView_Release(whole);
  if (tex) ID3D11Texture2D_Release(tex);
}


/* ---- strip cuts, separate filters and reductions, line modes, typeless narrow views, R1_UNORM -------------------------------------------------------------------------------- */

/* Index buffer strip cuts (Direct3D 11 ends a strip at 0xFFFF of 16-bit and 0xFFFFFFFF of 32-bit indices: Direct3D 12's strip cut of the list, set with the index buffer), the
 * minification and magnification filters of their own (a 2 x 2 texture over the target is magnified: MIN_LINEAR_MAG_POINT is the point filter's texels, MIN_POINT_MAG_LINEAR a
 * blend), MINIMUM / MAXIMUM filters where MinMaxFiltering, the line modes (MultisampleEnable's quadrilateral lines 1.4 pixels wide, AntialiasedLineEnable's coverage in alpha),
 * an R16_TYPELESS texture seen as R16_FLOAT, R1_UNORM textures. */
static void test_fixed_state_gaps(int software, int min_max) {
  /* strip cuts: a strip of six vertices cut after the third, drawn with 16-bit and 32-bit indices; the middle below the two triangles stays black */
  {
    const VertexF v[6] = {{-0.9f, 0.9f, 0.5f, 1, 0, 0, 1}, {-0.1f, 0.9f, 0.5f, 1, 0, 0, 1}, {-0.5f, 0.3f, 0.5f, 1, 0, 0, 1},
                          {0.1f, 0.9f, 0.5f, 0, 1, 0, 1}, {0.9f, 0.9f, 0.5f, 0, 1, 0, 1}, {0.5f, 0.3f, 0.5f, 0, 1, 0, 1}};
    const UINT16 i16[7] = {0, 1, 2, 0xFFFF, 3, 4, 5};
    const UINT32 i32[7] = {0, 1, 2, 0xFFFFFFFFu, 3, 4, 5};
    ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
    ID3D11Buffer *ib16 = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, i16, sizeof i16);
    ID3D11Buffer *ib32 = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, i32, sizeof i32);
    for (int wide = 0; wide < 2; ++wide) {
      begin(NULL);
      clear(0, 0, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      bind_floats(vb);
      ID3D11DeviceContext_IASetIndexBuffer(g_context, wide ? ib32 : ib16, wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
      ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      ID3D11DeviceContext_DrawIndexed(g_context, 7, 0, 0);
      read_target();
      printf("d3d11test: strip cut (%s indices): %08x %08x %08x\n", wide ? "32-bit" : "16-bit", (unsigned)pixel(16, 8), (unsigned)pixel(48, 8), (unsigned)pixel(32, 40));
      check(pixel(16, 8) == 0xFFFF0000u && pixel(48, 8) == 0xFF00FF00u && (pixel(32, 40) & 0xFFFFFF) == 0, "an index of all ones ends a strip");
    }
    if (vb) ID3D11Buffer_Release(vb);
    if (ib16) ID3D11Buffer_Release(ib16);
    if (ib32) ID3D11Buffer_Release(ib32);
  }
  /* separate filters on a 2 x 2 texture of black and white columns, magnified over the target: half way between the columns (the pixel at 31.5 of 64 is texel 0.98 of 2) */
  {
    UINT32 texels[4] = {0xFF000000u, 0xFFFFFFFFu, 0xFF000000u, 0xFFFFFFFFu};
    D3D11_SUBRESOURCE_DATA initial = {texels, 8, 0};
    D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *view = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &tex))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)tex, NULL, &view);
    D3D11_SAMPLER_DESC sd;
    memset(&sd, 0, sizeof sd);
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = 3.402823466e+38f;
    sd.Filter = D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT;
    const UINT32 mag_linear = sample_quad(view, &sd, 0, 0, 1, 1);
    sd.Filter = D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT;
    const UINT32 mag_point = sample_quad(view, &sd, 0, 0, 1, 1);
    printf("d3d11test: magnified, MIN_POINT_MAG_LINEAR %08x, MIN_LINEAR_MAG_POINT %08x\n", (unsigned)mag_linear, (unsigned)mag_point);
    check(red(mag_linear) > 100 && red(mag_linear) < 155 && (red(mag_point) == 0 || red(mag_point) == 255), "a magnified texture takes the magnification filter");
    /* (MINIMUM / MAXIMUM: CreateSamplerState takes them where MinMaxFiltering - the least and the greatest of the bilinear texels: black and white) */
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1;
    memset(&o1, 0, sizeof o1);
    ID3D11Device_CheckFeatureSupport(g_device, D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1);
    check(o1.MinMaxFiltering == min_max, "MinMaxFiltering on the CPU renderer and Venus");
    sd.Filter = D3D11_FILTER_MAXIMUM_MIN_MAG_LINEAR_MIP_POINT;
    ID3D11SamplerState *state = NULL;
    const HRESULT hr = ID3D11Device_CreateSamplerState(g_device, &sd, &state);
    check(o1.MinMaxFiltering ? SUCCEEDED(hr) && state : hr == E_INVALIDARG && !state, "MAXIMUM_ filters where MinMaxFiltering, E_INVALIDARG elsewhere");
    if (state) ID3D11SamplerState_Release(state);
    if (o1.MinMaxFiltering) {
      const UINT32 greatest = sample_quad(view, &sd, 0, 0, 1, 1);
      sd.Filter = D3D11_FILTER_MINIMUM_MIN_MAG_LINEAR_MIP_POINT;
      const UINT32 least = sample_quad(view, &sd, 0, 0, 1, 1);
      printf("d3d11test: MAXIMUM %08x, MINIMUM %08x\n", (unsigned)greatest, (unsigned)least);
      check(red(greatest) == 255 && red(least) == 0, "MAXIMUM_ and MINIMUM_ filters: the greatest and least of the texels the filter weighs");
    }
    if (view) ID3D11ShaderResourceView_Release(view);
    if (tex) ID3D11Texture2D_Release(tex);
  }
  /* line modes: a horizontal line between rows 31 and 32 */
  {
    const VertexF v[4] = {{-0.8f, 0.0f, 0.5f, 1, 0, 0, 1}, {0.8f, 0.0f, 0.5f, 1, 0, 0, 1}, {-0.8f, -0.6f, 0.5f, 1, 0, 0, 1}, {0.8f, 0.5f, 0.5f, 1, 0, 0, 1}};
    ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, sizeof v);
    D3D11_RASTERIZER_DESC rd;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ID3D11RasterizerState *aliased = NULL, *quad = NULL, *smooth = NULL;
    ID3D11Device_CreateRasterizerState(g_device, &rd, &aliased);
    rd.MultisampleEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_device, &rd, &quad);
    rd.MultisampleEnable = FALSE;
    rd.AntialiasedLineEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_device, &rd, &smooth);
    D3D11_BLEND_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA, bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA, bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE, bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO, bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState *over = NULL;
    ID3D11Device_CreateBlendState(g_device, &bd, &over);
    int rows[2] = {0, 0};
    ID3D11RasterizerState *states[2] = {aliased, quad};
    for (int m = 0; m < 2 && vb; ++m) {
      begin(NULL);
      clear(0, 0, 0);
      ID3D11DeviceContext_RSSetState(g_context, states[m]);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      bind_floats(vb);
      ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
      ID3D11DeviceContext_Draw(g_context, 2, 0);
      read_target();
      for (int y = 0; y < SIZE; ++y) rows[m] += (pixel(32, y) & 0xFFFFFF) != 0;
    }
    printf("d3d11test: lines, aliased %d rows, MultisampleEnable %d\n", rows[0], rows[1]);
    check(rows[0] == 1 && (software ? rows[1] == 2 : rows[1] >= 1), "MultisampleEnable lines: quadrilaterals 1.4 pixels wide");
    int partial = 0;
    if (vb && smooth && over) {
      begin(NULL);
      clear(0, 0, 0);
      ID3D11DeviceContext_RSSetState(g_context, smooth);
      ID3D11DeviceContext_OMSetBlendState(g_context, over, NULL, 0xFFFFFFFFu);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      bind_floats(vb);
      ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
      ID3D11DeviceContext_Draw(g_context, 2, 2);
      read_target();
      for (int i = 0; i < SIZE * SIZE; ++i) partial += red(g_pixels[i]) > 0 && red(g_pixels[i]) < 250;
    }
    printf("d3d11test: alpha-antialiased line, %d pixels partly covered\n", partial);
    check(partial > 10, "AntialiasedLineEnable: the coverage of each pixel in the alpha");
    ID3D11RasterizerState *all[3] = {aliased, quad, smooth};
    for (int i = 0; i < 3; ++i) if (all[i]) ID3D11RasterizerState_Release(all[i]);
    if (over) ID3D11BlendState_Release(over);
    if (vb) ID3D11Buffer_Release(vb);
  }
  /* R16_TYPELESS (not a depth texture) seen as R16_FLOAT: 0.5 in half float, sampled */
  {
    UINT16 halves[4] = {0x3800, 0x3800, 0x3800, 0x3800};
    D3D11_SUBRESOURCE_DATA initial = {halves, 4, 0};
    D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R16_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *view = NULL;
    const HRESULT hr = ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &tex);
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    memset(&vd, 0, sizeof vd);
    vd.Format = DXGI_FORMAT_R16_FLOAT;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    if (tex) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)tex, &vd, &view);
    D3D11_SAMPLER_DESC sd;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 3.402823466e+38f;
    const UINT32 got = view ? sample_quad(view, &sd, 0, 0, 1, 1) : 0;
    printf("d3d11test: R16_TYPELESS as R16_FLOAT %08x\n", (unsigned)got);
    check(SUCCEEDED(hr) && view && red(got) >= 126 && red(got) <= 129 && green(got) == 0, "an R16_TYPELESS colour texture seen through an R16_FLOAT view");
    if (view) ID3D11ShaderResourceView_Release(view);
    if (tex) ID3D11Texture2D_Release(tex);
  }
  /* R1_UNORM: a 16 x 2 texture of bits (rows of two bytes, the first pixel the most significant bit), sampled - white where a bit is set -; no render target or CPU access */
  {
    UINT support = 0;
    check(SUCCEEDED(ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R1_UNORM, &support)) && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) && (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) &&
          !(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET), "R1_UNORM: 2D textures, sampled, no render target");
    const BYTE bits[4] = {0xFF, 0x00, 0xFF, 0x00};      /* (the left eight pixels of each row set) */
    D3D11_SUBRESOURCE_DATA initial = {bits, 2, 0};
    D3D11_TEXTURE2D_DESC desc = {16, 2, 1, 1, DXGI_FORMAT_R1_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *tex = NULL, *bad = NULL;
    ID3D11ShaderResourceView *view = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &tex))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)tex, NULL, &view);
    D3D11_SAMPLER_DESC sd;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 3.402823466e+38f;
    const UINT32 left = view ? sample_quad(view, &sd, 0, 0, 0.25f, 0.25f) : 0, right = view ? sample_quad(view, &sd, 0.75f, 0, 1, 1) : 0;
    printf("d3d11test: R1_UNORM sampled %08x %08x\n", (unsigned)left, (unsigned)right);
    check(view && red(left) == 255 && red(right) == 0, "R1_UNORM: its bits sampled as 1 and 0");
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    check(FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, &initial, &bad)) && !bad, "R1_UNORM: no render target");
    desc.BindFlags = 0, desc.Usage = D3D11_USAGE_STAGING, desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &bad)) && !bad, "R1_UNORM: no staging texture");
    if (view) ID3D11ShaderResourceView_Release(view);
    if (tex) ID3D11Texture2D_Release(tex);
  }
}

/* ---- vertex formats and instance step rates ------------------------------------------------------------------------------------------------------------------------------ */


/* An input slot with no buffer reads 0 (the components its format lacks 0, 0, 0, 1: R32G32_FLOAT colours are (0, 0, 0, 1)), also after a draw that had one there; a stride of 0
 * gives every vertex the first element. vs_fmt shows COLOR * 0.5 + 0.5. */
static void test_unbound_vertex_buffers_11(void) {
  ID3D11VertexShader *vs = NULL;
  ID3D11Device_CreateVertexShader(g_device, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, NULL, &vs);
  const float big[9] = {-1, -1, 0.5f, -1, 3, 0.5f, 3, -1, 0.5f}, tints[12] = {-1, 1, -1, 1, 1, -1, -1, 1, 1, -1, -1, 1};
  ID3D11Buffer *positions = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, big, sizeof big);
  ID3D11Buffer *colours = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, tints, sizeof tints);
  const D3D11_INPUT_ELEMENT_DESC four[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 3, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 6, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
  D3D11_INPUT_ELEMENT_DESC two[3];
  memcpy(two, four, sizeof two);
  two[1].Format = DXGI_FORMAT_R32G32_FLOAT;
  ID3D11InputLayout *layout4 = NULL, *layout2 = NULL;
  if (vs) {
    ID3D11Device_CreateInputLayout(g_device, four, 3, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout4);
    ID3D11Device_CreateInputLayout(g_device, two, 3, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout2);
  }
  check(vs && positions && colours && layout4 && layout2, "the shader, buffers and layouts of unbound input slots");
  if (vs && positions && colours && layout4 && layout2) {
    const int grey0[4] = {128, 128, 128, 128}, grey1[4] = {128, 128, 128, 255}, green_[4] = {0, 255, 0, 255};
    UINT32 got[3] = {0};
    for (int k = 0; k < 3; ++k) {
      begin(NULL);
      clear(0, 0, 0);
      /* (k 0: the colours at stride 16 - the vertices' own -, then slot 3 unbound and drawn again; 1: R32G32 colours, slot 3 never bound; 2: stride 0; OFFSET's slot 6 never bound) */
      ID3D11Buffer *buffers[7] = {positions, NULL, NULL, k == 0 || k == 2 ? colours : NULL, NULL, NULL, NULL};
      const UINT strides[7] = {12, 0, 0, k == 2 ? 0u : 16u, 0, 0, 8}, starts[7] = {0};
      ID3D11DeviceContext_IASetInputLayout(g_context, k == 1 ? layout2 : layout4);
      ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 7, buffers, strides, starts);
      ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_DrawInstanced(g_context, 3, 1, 0, 0);
      if (k == 0) {
        ID3D11Buffer *none = NULL;
        const UINT zero = 0;
        ID3D11DeviceContext_IASetVertexBuffers(g_context, 3, 1, &none, &zero, &zero);
        ID3D11DeviceContext_DrawInstanced(g_context, 3, 1, 0, 0);
      }
      got[k] = read_target() ? pixel(32, 32) : 0;
    }
    printf("d3d11test: unbound input slots: %08x %08x, stride 0 %08x\n", (unsigned)got[0], (unsigned)got[1], (unsigned)got[2]);
    check(colour_is(got[0], grey0), "an input slot unbound after a draw reads zeros (R32G32B32A32_FLOAT: 0, 0, 0, 0)");
    check(colour_is(got[1], grey1), "an input slot never bound reads zeros, the components its format lacks 0, 0, 0, 1");
    check(colour_is(got[2], green_), "a vertex buffer of stride 0 gives every vertex its first element");
  }
  if (layout4) ID3D11InputLayout_Release(layout4);
  if (layout2) ID3D11InputLayout_Release(layout2);
  if (colours) ID3D11Buffer_Release(colours);
  if (positions) ID3D11Buffer_Release(positions);
  if (vs) ID3D11VertexShader_Release(vs);
}

static void test_vertex_formats(void) {
  ID3D11VertexShader *shaders[3] = {NULL, NULL, NULL};
  const BYTE *code[3] = {dx_vs_fmt_dxbc, dx_vs_fmt_uint_dxbc, dx_vs_fmt_sint_dxbc};
  const SIZE_T code_bytes[3] = {sizeof dx_vs_fmt_dxbc, sizeof dx_vs_fmt_uint_dxbc, sizeof dx_vs_fmt_sint_dxbc};
  for (int i = 0; i < 3; ++i) ID3D11Device_CreateVertexShader(g_device, code[i], code_bytes[i], NULL, &shaders[i]);
  check(shaders[0] && shaders[1] && shaders[2], "the vertex shaders of float, unsigned and signed colour inputs");
  if (!shaders[0] || !shaders[1] || !shaders[2]) return;
  /* slot 0: a triangle over the whole target; slot 3: the colour, per vertex (16 bytes a vertex); slot 6: an offset of 0, per instance */
  const float big[9] = {-1, -1, 0.5f, -1, 3, 0.5f, 3, -1, 0.5f}, zero[2] = {0, 0};
  ID3D11Buffer *positions = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, big, sizeof big);
  ID3D11Buffer *offsets = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, zero, sizeof zero);
  ID3D11Buffer *colours = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, NULL, 3 * 16);
  int formats_ok = 0, formats = 0, support_ok = 1;
  for (UINT f = 0; f < sizeof g_vertex_formats / sizeof g_vertex_formats[0]; ++f) {
    const VertexFormatCase *t = &g_vertex_formats[f];
    UINT support = 0;
    if (FAILED(ID3D11Device_CheckFormatSupport(g_device, t->format, &support)) || !(support & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER)) {
      printf("d3d11test: (%s: no IA_VERTEX_BUFFER)\n", t->name);
      support_ok = 0;
    }
    const D3D11_INPUT_ELEMENT_DESC e[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                           {"COLOR", 0, t->format, 3, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                           {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 6, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
    ID3D11InputLayout *layout = NULL;
    ++formats;
    if (FAILED(ID3D11Device_CreateInputLayout(g_device, e, 3, code[t->shader], code_bytes[t->shader], &layout)) || !layout) { printf("d3d11test: (%s: no layout)\n", t->name); continue; }
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)colours, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      for (int v = 0; v < 3; ++v) memcpy((BYTE *)mapped.pData + v * 16, t->bytes, 16);
      ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)colours, 0);
    }
    begin(NULL);
    clear(0, 0, 0);
    ID3D11Buffer *buffers[7] = {positions, NULL, NULL, colours, NULL, NULL, offsets};
    const UINT strides[7] = {12, 0, 0, 16, 0, 0, 8}, starts[7] = {0};
    ID3D11DeviceContext_IASetInputLayout(g_context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 7, buffers, strides, starts);
    ID3D11DeviceContext_VSSetShader(g_context, shaders[t->shader], NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
    ID3D11DeviceContext_DrawInstanced(g_context, 3, 1, 0, 0);
    if (read_target() && colour_is(pixel(32, 32), t->rgba)) ++formats_ok;
    else printf("d3d11test: (%s: %08x, expected %d %d %d %d)\n", t->name, (unsigned)pixel(32, 32), t->rgba[0], t->rgba[1], t->rgba[2], t->rgba[3]);
    ID3D11InputLayout_Release(layout);
  }
  check(formats_ok == formats, "every IA_VERTEX_BUFFER format reaches the vertex shader as Direct3D reads it (normalised, sign extended, integers, packed, missing components 0 0 0 1)");
  check(support_ok, "CheckFormatSupport says IA_VERTEX_BUFFER for each of them");

  /* What CreateInputLayout refuses (E_INVALIDARG) and CheckFormatSupport does not say: formats no vertex has; a per-vertex element with a step rate; a classification that is
   * neither; one slot with two classifications or two step rates; an offset not aligned to the element (or 4); the same semantic twice. */
  {
    static const DXGI_FORMAT not_vertex[] = {DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                                             DXGI_FORMAT_R32G32B32A32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_R9G9B9E5_SHAREDEXP, DXGI_FORMAT_UNKNOWN};
    int refused = 1;
    for (UINT i = 0; i < sizeof not_vertex / sizeof not_vertex[0]; ++i) {
      UINT support = 0;
      ID3D11Device_CheckFormatSupport(g_device, not_vertex[i], &support);
      const D3D11_INPUT_ELEMENT_DESC e[1] = {{"COLOR", 0, not_vertex[i], 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
      ID3D11InputLayout *layout = (ID3D11InputLayout *)1;
      if (ID3D11Device_CreateInputLayout(g_device, e, 1, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) != E_INVALIDARG || layout || (support & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER)) {
        printf("d3d11test: (format %u is taken as a vertex element)\n", (unsigned)not_vertex[i]);
        refused = 0;
      }
    }
    check(refused, "formats that are no vertex element (B5G6R5, B5G5R5A1, B4G4R4A4, sRGB, typeless, depth, block): E_INVALIDARG, no IA_VERTEX_BUFFER");
    const D3D11_INPUT_ELEMENT_DESC step_on_vertex[1] = {{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 1}};
    const D3D11_INPUT_ELEMENT_DESC bad_class[1] = {{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, (D3D11_INPUT_CLASSIFICATION)2, 0}};
    const D3D11_INPUT_ELEMENT_DESC mixed_class[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                                     {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
    const D3D11_INPUT_ELEMENT_DESC mixed_rate[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
                                                    {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 12, D3D11_INPUT_PER_INSTANCE_DATA, 2}};
    const D3D11_INPUT_ELEMENT_DESC unaligned[1] = {{"COLOR", 0, DXGI_FORMAT_R32_FLOAT, 0, 2, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    const D3D11_INPUT_ELEMENT_DESC twice[2] = {{"COLOR", 0, DXGI_FORMAT_R32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"color", 0, DXGI_FORMAT_R32_FLOAT, 0, 4, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    const D3D11_INPUT_ELEMENT_DESC far_slot[1] = {{"COLOR", 0, DXGI_FORMAT_R32_FLOAT, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    const D3D11_INPUT_ELEMENT_DESC fine[4] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOR", 0, DXGI_FORMAT_R16_UNORM, 1, 2, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"OFFSET", 0, DXGI_FORMAT_R8_UNORM, 1, 5, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, 0}};
    ID3D11InputLayout *layout = NULL;
    check(ID3D11Device_CreateInputLayout(g_device, step_on_vertex, 1, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, bad_class, 1, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, mixed_class, 2, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, mixed_rate, 2, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, unaligned, 1, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, twice, 2, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG &&
          ID3D11Device_CreateInputLayout(g_device, far_slot, 1, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout) == E_INVALIDARG && !layout,
          "CreateInputLayout refuses a step rate on per-vertex data, an unknown classification, a slot of two classifications or rates, an unaligned offset, a semantic twice");
    check(SUCCEEDED(ID3D11Device_CreateInputLayout(g_device, fine, 4, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout)) && layout,
          "... and takes a 16-bit element at offset 2, an 8-bit one at 5, per-instance data that never steps (rate 0)");
    if (layout) ID3D11InputLayout_Release(layout);
  }

  /* Step rates: a triangle over the top left quarter (slot 0, per vertex), moved by an offset (slot 2, per instance) to the top right or the bottom left, coloured by a colour
   * (slot 5, per instance). */
  {
    const float quarter[9] = {-1, 1, 0.5f, 0, 1, 0.5f, -1, 0, 0.5f};
    const float moves[8] = {0, 0, 1, 0, 0, -1, 1, -1};      /* top left, top right, bottom left, bottom right */
    const float tints[16] = {1, -1, -1, 1, -1, 1, -1, 1, -1, -1, 1, 1, 1, 1, 1, 1};      /* (red, green, blue and white, as vs_fmt shows them: c * 0.5 + 0.5) */
    ID3D11Buffer *corner = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, quarter, sizeof quarter);
    ID3D11Buffer *move = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, moves, sizeof moves);
    ID3D11Buffer *tint = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, tints, sizeof tints);
    /* (what a quarter shows: its corner pixel inside the triangle) */
    const int at_x[4] = {4, 36, 4, 36}, at_y[4] = {4, 4, 36, 36};
    UINT32 shown[4];
    struct { UINT move_rate, tint_rate, instances, first; UINT32 expect[4]; const char *what; } cases[] = {
      {1, 1, 4, 0, {0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu}, "step rate 1: instance n reads element n"},
      {2, 3, 4, 0, {0xFFFF0000u, 0xFF00FF00u, 0xFF000000u, 0xFF000000u}, "rates 2 and 3: offsets 0 0 1 1, colours 0 0 0 1 (the last instance at a place shows)"},
      {2, 3, 4, 1, {0xFF000000u, 0xFF00FF00u, 0xFF0000FFu, 0xFF000000u}, "rates 2 and 3 from StartInstanceLocation 1: offsets 1 1 2 2, colours 1 1 1 2"},
      {1, 0, 3, 1, {0xFF000000u, 0xFF00FF00u, 0xFF00FF00u, 0xFF00FF00u}, "rate 0: every instance reads the element of StartInstanceLocation"},
      {0, 1, 3, 0, {0xFF0000FFu, 0xFF000000u, 0xFF000000u, 0xFF000000u}, "an offset of rate 0 with colours of rate 1: all at the first place, the last colour"},
    };
    int all_ok = 1;
    for (UINT c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
      const D3D11_INPUT_ELEMENT_DESC e[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                             {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 5, 0, D3D11_INPUT_PER_INSTANCE_DATA, cases[c].tint_rate},
                                             {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, cases[c].move_rate}};
      ID3D11InputLayout *layout = NULL;
      if (FAILED(ID3D11Device_CreateInputLayout(g_device, e, 3, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout)) || !layout) { all_ok = 0; continue; }
      begin(NULL);
      clear(0, 0, 0);
      ID3D11Buffer *buffers[6] = {corner, NULL, move, NULL, NULL, tint};
      const UINT strides[6] = {12, 0, 8, 0, 0, 16}, starts[6] = {0};
      ID3D11DeviceContext_IASetInputLayout(g_context, layout);
      ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 6, buffers, strides, starts);
      ID3D11DeviceContext_VSSetShader(g_context, shaders[0], NULL, 0);
      ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
      ID3D11DeviceContext_DrawInstanced(g_context, 3, cases[c].instances, 0, cases[c].first);
      int ok = read_target();
      for (int q = 0; q < 4; ++q) { shown[q] = pixel(at_x[q], at_y[q]); ok = ok && shown[q] == cases[c].expect[q]; }
      if (!ok) printf("d3d11test: (%s: %08x %08x %08x %08x)\n", cases[c].what, (unsigned)shown[0], (unsigned)shown[1], (unsigned)shown[2], (unsigned)shown[3]);
      check(ok, cases[c].what);
      all_ok = all_ok && ok;
      ID3D11InputLayout_Release(layout);
    }
    /* The same with an index buffer: DrawIndexedInstanced steps the instance data the same way. */
    {
      const D3D11_INPUT_ELEMENT_DESC e[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                             {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 5, 0, D3D11_INPUT_PER_INSTANCE_DATA, 3},
                                             {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, 2}};
      const WORD indices[3] = {2, 1, 0};
      ID3D11Buffer *index = make_buffer(D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_DEFAULT, 0, indices, sizeof indices);
      ID3D11InputLayout *layout = NULL;
      int ok = SUCCEEDED(ID3D11Device_CreateInputLayout(g_device, e, 3, dx_vs_fmt_dxbc, sizeof dx_vs_fmt_dxbc, &layout)) && layout && index;
      if (ok) {
        begin(NULL);
        clear(0, 0, 0);
        ID3D11Buffer *buffers[6] = {corner, NULL, move, NULL, NULL, tint};
        const UINT strides[6] = {12, 0, 8, 0, 0, 16}, starts[6] = {0};
        ID3D11DeviceContext_IASetInputLayout(g_context, layout);
        ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 6, buffers, strides, starts);
        ID3D11DeviceContext_IASetIndexBuffer(g_context, index, DXGI_FORMAT_R16_UINT, 0);
        ID3D11DeviceContext_VSSetShader(g_context, shaders[0], NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
        ID3D11DeviceContext_DrawIndexedInstanced(g_context, 3, 4, 0, 0, 1);
        ok = read_target() && pixel(4, 4) == 0xFF000000u && pixel(36, 4) == 0xFF00FF00u && pixel(4, 36) == 0xFF0000FFu;
        if (!ok) printf("d3d11test: (indexed: %08x %08x %08x)\n", (unsigned)pixel(4, 4), (unsigned)pixel(36, 4), (unsigned)pixel(4, 36));
      }
      check(ok, "DrawIndexedInstanced with step rates 2 and 3 from instance 1");
      if (layout) ID3D11InputLayout_Release(layout);
      if (index) ID3D11Buffer_Release(index);
    }
    ID3D11Buffer_Release(corner);
    ID3D11Buffer_Release(move);
    ID3D11Buffer_Release(tint);
    (void)all_ok;
  }
  ID3D11Buffer_Release(positions);
  ID3D11Buffer_Release(offsets);
  ID3D11Buffer_Release(colours);
  for (int i = 0; i < 3; ++i) ID3D11VertexShader_Release(shaders[i]);
}

/* Dynamic shader linkage: ps_iface (tests/data/dxbc/ps_iface.hlsl, Microsoft's compiler) returns g_first.get() + g_list[which].get() through the interface
 * iColour, with cConst, cScaled (a return inside an if), cLoop (a return inside a loop) and cTex instances in its constant buffer and textures. */
static UINT32 draw_linked(ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11ClassInstance *const *instances, UINT count, ID3D11Buffer *classes, ID3D11Buffer *params, UINT which) {
  const UINT params_data[4] = {which, 0, 0, 0};
  ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)params, 0, NULL, params_data, 0, 0);
  ID3D11Buffer *vertices = triangle(0.5f, 0.5f, 0.5f, 0);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
  ID3D11DeviceContext_PSSetShader(g_context, ps, instances, count);
  ID3D11Buffer *buffers[2] = {classes, params};
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 2, buffers);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  const UINT32 got = read_target() ? pixel(32, 40) : 0;
  if (vertices) ID3D11Buffer_Release(vertices);
  return got;
}
static int near_rgb(UINT32 p, int r, int g, int b) {
  const int dr = red(p) - r, dg = green(p) - g, db = blue(p) - b;
  return dr >= -2 && dr <= 2 && dg >= -2 && dg <= 2 && db >= -2 && db <= 2;
}
static void test_class_linkage(void) {
  ID3D11ClassLinkage *linkage = NULL;
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps = NULL;
  ID3D11ClassInstance *red_i = NULL, *greens1 = NULL, *halved = NULL, *loop = NULL, *greens0 = NULL, *tex = NULL, *made = NULL, *missing = NULL, *none = NULL;
  ID3D11Buffer *classes = NULL, *params = NULL;
  D3D11_CLASS_INSTANCE_DESC desc;
  HRESULT hr = ID3D11Device_CreateClassLinkage(g_device, &linkage);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_iface_dxbc, sizeof dx_ps_iface_dxbc, linkage, &ps);
  check(SUCCEEDED(hr) && linkage && vs && ps, "class linkage: a pixel shader with interfaces made with a linkage");
  if (FAILED(hr)) goto done;
  /* the instances the shader declares, found by name */
  check(SUCCEEDED(ID3D11ClassLinkage_GetClassInstance(linkage, "red", 0, &red_i)) && red_i, "GetClassInstance finds a shader's instance by name");
  if (!red_i) goto done;
  ID3D11ClassInstance_GetDesc(red_i, &desc);
  check(desc.InstanceId == 1 && desc.InstanceIndex == 0 && desc.TypeId == 3 && desc.ConstantBuffer == 0 && desc.BaseConstantBufferOffset == 0 && !desc.Created,
        "... its description: the instance and type numbers of the shader, the buffer and offset of its data, not created");
  {
    char name[32];
    SIZE_T length = sizeof name;
    ID3D11ClassInstance_GetInstanceName(red_i, name, &length);
    check(strcmp(name, "red") == 0 && length == 4, "... GetInstanceName");
    length = sizeof name;
    ID3D11ClassInstance_GetTypeName(red_i, name, &length);
    check(strcmp(name, "cConst") == 0 && length == 7, "... GetTypeName");
    ID3D11ClassLinkage *back = NULL;
    ID3D11ClassInstance_GetClassLinkage(red_i, &back);
    check(back == linkage, "... GetClassLinkage");
    if (back) ID3D11ClassLinkage_Release(back);
  }
  check(SUCCEEDED(ID3D11ClassLinkage_GetClassInstance(linkage, "greens", 1, &greens1)) && greens1, "an element of an instance array");
  if (greens1) { ID3D11ClassInstance_GetDesc(greens1, &desc); check(desc.InstanceIndex == 1 && desc.BaseConstantBufferOffset == 2, "... its data after the first element's"); }
  check(ID3D11ClassLinkage_GetClassInstance(linkage, "greens", 2, &none) == E_INVALIDARG && !none, "an index past the array: E_INVALIDARG");
  check(ID3D11ClassLinkage_GetClassInstance(linkage, "nothing", 0, &none) == E_INVALIDARG && !none, "a name no shader has: E_INVALIDARG");
  ID3D11ClassLinkage_GetClassInstance(linkage, "halved", 0, &halved);
  ID3D11ClassLinkage_GetClassInstance(linkage, "loop", 0, &loop);
  ID3D11ClassLinkage_GetClassInstance(linkage, "greens", 0, &greens0);
  ID3D11ClassLinkage_GetClassInstance(linkage, "texture_colour", 0, &tex);
  if (tex) { ID3D11ClassInstance_GetDesc(tex, &desc); check(desc.BaseTexture == 0 && desc.BaseSampler == 0, "a class with a texture and a sampler: its first ones"); }
  check(SUCCEEDED(ID3D11ClassLinkage_CreateClassInstance(linkage, "cConst", 0, 4, 0, 0, &made)) && made, "CreateClassInstance");
  if (made) { ID3D11ClassInstance_GetDesc(made, &desc); check(desc.Created && desc.TypeId == 3 && desc.BaseConstantBufferOffset == 4, "... its description"); }
  ID3D11ClassLinkage_CreateClassInstance(linkage, "cMissing", 0, 0, 0, 0, &missing);
  check(ID3D11ClassLinkage_CreateClassInstance(linkage, NULL, 0, 0, 0, 0, &none) == E_INVALIDARG, "CreateClassInstance without a type: E_INVALIDARG");
  if (!halved || !loop || !greens0 || !tex || !made || !greens1) goto done;
  {
    /* the constants: red, greens[0], greens[1], halved (colour, scale), loop.step */
    float classes_data[6][4] = {{0.5f, 0, 0, 0}, {0, 0.5f, 0, 0}, {0, 0, 1, 0}, {0, 1, 0, 0}, {0.5f, 0, 0, 0}, {0.25f, 0, 0, 0.6f}};
    const UINT params_data[4] = {0, 0, 0, 0};
    classes = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, classes_data, sizeof classes_data);
    params = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, params_data, sizeof params_data);
    if (!classes || !params) goto done;
    ID3D11ClassInstance *set1[3] = {red_i, halved, greens1};
    check(near_rgb(draw_linked(vs, ps, set1, 3, classes, params, 0), 128, 128, 0), "a draw through interfaces: red + halved (a static and a dynamically indexed slot)");
    check(near_rgb(draw_linked(vs, ps, set1, 3, classes, params, 1), 128, 0, 255), "... the other element of the array: red + greens[1]");
    {
      ID3D11ClassInstance *got[4] = {NULL, NULL, NULL, NULL};
      UINT n = 4;
      ID3D11PixelShader *bound = NULL;
      ID3D11DeviceContext_PSGetShader(g_context, &bound, got, &n);
      check(bound == ps && n == 3 && got[0] == red_i && got[1] == halved && got[2] == greens1 && !got[3], "PSGetShader gives back the instances bound");
      if (bound) ID3D11PixelShader_Release(bound);
      for (int i = 0; i < 4; ++i) if (got[i]) ID3D11ClassInstance_Release(got[i]);
    }
    classes_data[4][0] = -1;      /* (halved returns magenta from inside an if) */
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)classes, 0, NULL, classes_data, 0, 0);
    check(near_rgb(draw_linked(vs, ps, set1, 3, classes, params, 0), 255, 0, 255), "a body that returns from inside an if");
    classes_data[4][0] = 0.5f;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)classes, 0, NULL, classes_data, 0, 0);
    ID3D11ClassInstance *set2[3] = {loop, greens0, loop};
    check(near_rgb(draw_linked(vs, ps, set2, 3, classes, params, 0), 191, 128, 0), "a body that returns from inside a loop (three steps of 0.25)");
    ID3D11ClassInstance *set3[3] = {made, red_i, red_i};
    check(near_rgb(draw_linked(vs, ps, set3, 3, classes, params, 1), 255, 0, 0), "a created instance with its data where it was made to be");
    {
      /* the texture class: the texture of slot t0 */
      const UINT32 blue_texel = 0xFFFF0000u;      /* (R8G8B8A8: blue) */
      D3D11_TEXTURE2D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
      D3D11_SUBRESOURCE_DATA initial = {&blue_texel, 4, 0};
      ID3D11Texture2D *texture = NULL;
      ID3D11ShaderResourceView *view = NULL;
      ID3D11SamplerState *sampler = point_sampler();
      if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &td, &initial, &texture)) &&
          SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)texture, NULL, &view)) && sampler) {
        ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
        ID3D11DeviceContext_PSSetSamplers(g_context, 0, 1, &sampler);
        ID3D11ClassInstance *set4[3] = {tex, greens0, red_i};
        check(near_rgb(draw_linked(vs, ps, set4, 3, classes, params, 1), 128, 0, 255), "a class with a texture: the instance's texture and sampler");
        ID3D11ShaderResourceView *no_view = NULL;
        ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &no_view);
      } else {
        check(0, "a texture for the texture class");
      }
      if (view) ID3D11ShaderResourceView_Release(view);
      if (texture) ID3D11Texture2D_Release(texture);
      if (sampler) ID3D11SamplerState_Release(sampler);
    }
    if (missing) {
      /* an instance of a class the shader does not have: the draw is left out */
      ID3D11ClassInstance *set5[3] = {missing, red_i, red_i};
      check(near_rgb(draw_linked(vs, ps, set5, 3, classes, params, 0), 0, 0, 0), "an instance of a class the shader does not have: nothing drawn");
    }
    ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
  }
done:
  if (classes) ID3D11Buffer_Release(classes);
  if (params) ID3D11Buffer_Release(params);
  if (red_i) ID3D11ClassInstance_Release(red_i);
  if (greens1) ID3D11ClassInstance_Release(greens1);
  if (greens0) ID3D11ClassInstance_Release(greens0);
  if (halved) ID3D11ClassInstance_Release(halved);
  if (loop) ID3D11ClassInstance_Release(loop);
  if (tex) ID3D11ClassInstance_Release(tex);
  if (made) ID3D11ClassInstance_Release(made);
  if (missing) ID3D11ClassInstance_Release(missing);
  if (ps) ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (linkage) ID3D11ClassLinkage_Release(linkage);
}

/* ---- shader and query gaps -------------------------------------------------------------------------------------------------------------------------------------------------- */

/* CreateInputLayout checks the layout against the input signature of the shader given (tests/data/dxbc/vs_layout_sig.hlsl: POSITION, TEXCOORD3 and BLENDINDICES read,
 * COLOR declared and never read, SV_VertexID and SV_InstanceID): E_INVALIDARG for an input it reads that the layout has not; elements it has no input for are fine. */
static void test_input_layout_signature(void) {
  const void *vs = dx_vs_layout_sig_dxbc;
  const SIZE_T bytes = sizeof dx_vs_layout_sig_dxbc;
  const D3D11_INPUT_ELEMENT_DESC full[3] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  ID3D11InputLayout *l = NULL;
  check(ID3D11Device_CreateInputLayout(g_device, full, 3, vs, bytes, &l) == S_OK && l, "CreateInputLayout: every input the shader reads, by semantic and index");
  if (l) ID3D11InputLayout_Release(l), l = NULL;
  check(ID3D11Device_CreateInputLayout(g_device, full, 3, vs, bytes, NULL) == S_FALSE, "... with no out pointer: S_FALSE (only checked)");
  check(ID3D11Device_CreateInputLayout(g_device, full, 2, vs, bytes, &l) == E_INVALIDARG && !l, "... an input the shader reads left out: E_INVALIDARG");
  D3D11_INPUT_ELEMENT_DESC changed[3];
  memcpy(changed, full, sizeof full);
  changed[1].SemanticIndex = 2;
  check(ID3D11Device_CreateInputLayout(g_device, changed, 3, vs, bytes, &l) == E_INVALIDARG && !l, "... another semantic index: E_INVALIDARG");
  memcpy(changed, full, sizeof full);
  changed[0].SemanticName = "POSITIONS";
  check(ID3D11Device_CreateInputLayout(g_device, changed, 3, vs, bytes, &l) == E_INVALIDARG && !l, "... another semantic name: E_INVALIDARG");
  const D3D11_INPUT_ELEMENT_DESC more[7] = {{"position", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"TexCoord", 3, DXGI_FORMAT_R16G16_UNORM, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"BLENDINDICES", 0, DXGI_FORMAT_R32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
                                            {"SV_InstanceID", 0, DXGI_FORMAT_R32_UINT, 3, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                            {"WEIGHTS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 20, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  check(ID3D11Device_CreateInputLayout(g_device, more, 7, vs, bytes, &l) == S_OK && l,
        "... elements the shader has no input for (one in slot 20, one named like a system value), other letter cases, formats of another type and fewer components: S_OK");
  if (l) ID3D11InputLayout_Release(l), l = NULL;
  D3D11_INPUT_ELEMENT_DESC many[33];
  for (UINT i = 0; i < 33; ++i) {
    const D3D11_INPUT_ELEMENT_DESC e = {"TEXCOORD", i, DXGI_FORMAT_R32G32_FLOAT, 1, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0};
    many[i] = e;
  }
  many[0] = full[0];
  many[1].SemanticName = "BLENDINDICES", many[1].SemanticIndex = 0, many[1].Format = DXGI_FORMAT_R8G8B8A8_UINT;
  check(ID3D11Device_CreateInputLayout(g_device, many, 32, vs, bytes, &l) == S_OK && l, "... 32 elements (D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT)");
  if (l) ID3D11InputLayout_Release(l), l = NULL;
  check(ID3D11Device_CreateInputLayout(g_device, many, 33, vs, bytes, &l) == E_INVALIDARG && !l, "... 33: E_INVALIDARG");
  check(ID3D11Device_CreateInputLayout(g_device, full, 3, NULL, 0, &l) == E_INVALIDARG && !l, "... no shader: E_INVALIDARG");
  const BYTE junk[64] = {'D', 'X', 'B', 'C'};
  check(ID3D11Device_CreateInputLayout(g_device, full, 3, junk, sizeof junk, &l) == E_INVALIDARG && !l, "... a container with no input signature: E_INVALIDARG");
  check(ID3D11Device_CreateInputLayout(g_device, NULL, 0, dx_ps_color_dxbc, sizeof dx_ps_color_dxbc, &l) == E_INVALIDARG && !l,
        "... no elements for a shader that reads inputs: E_INVALIDARG");
}

/* Subroutines and switches of Microsoft's compiler (tests/data/dxbc/ps_call_switch.hlsl, ps_switch.hlsl, vs_call_switch.hlsl) drawn: what the HLSL says. */
static UINT32 draw_selected(ID3D11VertexShader *vs, ID3D11PixelShader *ps, int s0, int s1, int s2, int s3, float a0, float a1, float a2, float a3) {
  struct { int sel[4]; float a[4]; } k = {{s0, s1, s2, s3}, {a0, a1, a2, a3}};
  ID3D11Buffer *constants = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, &k, sizeof k);
  ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  if (vs) {
    ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_context, 0, 1, &constants);
  }
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetConstantBuffers(g_context, 0, 1, &constants);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  const UINT32 got = read_target() ? pixel(32, 40) : 0;
  ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
  if (constants) ID3D11Buffer_Release(constants);
  if (vertices) ID3D11Buffer_Release(vertices);
  return got;
}
static void test_subroutines_and_switches(void) {
  ID3D11PixelShader *calls = NULL, *switches = NULL, *texcoord = NULL;
  ID3D11VertexShader *vertex_calls = NULL;
  ID3D11InputLayout *position = NULL;
  ID3D11Device_CreatePixelShader(g_device, dx_ps_call_switch_dxbc, sizeof dx_ps_call_switch_dxbc, NULL, &calls);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_switch_dxbc, sizeof dx_ps_switch_dxbc, NULL, &switches);
  ID3D11Device_CreatePixelShader(g_device, dx_ps_texcoord0_dxbc, sizeof dx_ps_texcoord0_dxbc, NULL, &texcoord);
  ID3D11Device_CreateVertexShader(g_device, dx_vs_call_switch_dxbc, sizeof dx_vs_call_switch_dxbc, NULL, &vertex_calls);
  const D3D11_INPUT_ELEMENT_DESC pos[1] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  ID3D11Device_CreateInputLayout(g_device, pos, 1, dx_vs_call_switch_dxbc, sizeof dx_vs_call_switch_dxbc, &position);
  check(calls && switches && texcoord && vertex_calls && position, "shaders with subroutines (call / label / ret) and switches made");
  if (calls && switches && texcoord && vertex_calls && position) {
    UINT32 p = draw_selected(NULL, calls, 2, 1, 0, 0, 0.25f, 0.6f, 0.5f, 0.75f);
    check(near_rgb(p, 0, 0, 128), "a [call] switch: case 2 as a subroutine that returns from inside an if");
    p = draw_selected(NULL, calls, 0, 2, 0, 0, 0.25f, 0.6f, 0.5f, 0.75f);
    check(near_rgb(p, 255, 191, 0), "... cases 0 and 1 in a loop (a loop with a break inside the subroutine)");
    p = draw_selected(NULL, calls, -1, 1, 0, 0, 0.25f, 0.6f, 0.5f, 0.75f);
    check(near_rgb(p, 128, 128, 128), "... the default");
    p = draw_selected(NULL, switches, 1, 1, 0, 7, 0.75f, 0.25f, 0.75f, 0.75f);
    check(near_rgb(p, 64, 255, 255), "a switch with a break inside an if of a case, then a switch of two cases");
    p = draw_selected(NULL, switches, 4, 1, 0, 0, 0.75f, 0.25f, 0.75f, 0.75f);
    check(near_rgb(p, 255, 255, 255), "... a return inside a case");
    p = draw_selected(NULL, switches, 2, 1, 1, 0, 0.75f, 0.75f, 0.75f, 0.75f);
    check(near_rgb(p, 64, 0, 255), "... a switch inside a case (its default)");
    ID3D11DeviceContext_IASetInputLayout(g_context, position);
    UINT32 v = 0;
    {
      struct { int sel[4]; float a[4]; } k = {{0, 0, 0, 0}, {0, 0, 0, 0}};
      ID3D11Buffer *constants = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, &k, sizeof k);
      ID3D11Buffer *vertices = triangle(0.5f, 1, 1, 1);
      begin(NULL);
      clear(0, 0, 0);
      const UINT stride = sizeof(VertexF), offset = 0;
      ID3D11DeviceContext_IASetInputLayout(g_context, position);
      ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &vertices, &stride, &offset);
      ID3D11DeviceContext_VSSetShader(g_context, vertex_calls, NULL, 0);
      ID3D11DeviceContext_VSSetConstantBuffers(g_context, 0, 1, &constants);
      ID3D11DeviceContext_PSSetShader(g_context, texcoord, NULL, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      v = read_target() ? pixel(32, 40) : 0;
      k.sel[0] = 9;
      ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)constants, 0, NULL, &k, 0, 0);
      clear(0, 0, 0);
      ID3D11DeviceContext_Draw(g_context, 3, 0);
      const UINT32 w = read_target() ? pixel(32, 40) : 0;
      check(near_rgb(v, 255, 0, 0) && near_rgb(w, 0, 0, 255), "a vertex shader's [call] switch: case 0 and the default");
      ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
      if (constants) ID3D11Buffer_Release(constants);
      if (vertices) ID3D11Buffer_Release(vertices);
    }
  }
  if (calls) ID3D11PixelShader_Release(calls);
  if (switches) ID3D11PixelShader_Release(switches);
  if (texcoord) ID3D11PixelShader_Release(texcoord);
  if (vertex_calls) ID3D11VertexShader_Release(vertex_calls);
  if (position) ID3D11InputLayout_Release(position);
}

/* A draw with no pixel shader bound runs none: PSInvocations 0 (the device's stand-in is not counted), and the rest as with one. */
static void test_no_pixel_shader_invocations(void) {
  const D3D11_QUERY_DESC stats_desc = {D3D11_QUERY_PIPELINE_STATISTICS, 0};
  ID3D11Query *with = NULL, *without = NULL;
  ID3D11Device_CreateQuery(g_device, &stats_desc, &with);
  ID3D11Device_CreateQuery(g_device, &stats_desc, &without);
  ID3D11Buffer *vertices = triangle(0.5f, 1, 0, 0);
  if (!with || !without || !vertices) { check(0, "queries for the draws without a pixel shader"); return; }
  begin(NULL);
  clear(0, 0, 0);
  bind_floats(vertices);
  ID3D11DeviceContext_PSSetShader(g_context, g_ps_color, NULL, 0);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)with);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)with);
  ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
  ID3D11DeviceContext_Begin(g_context, (ID3D11Asynchronous *)without);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11DeviceContext_End(g_context, (ID3D11Asynchronous *)without);
  D3D11_QUERY_DATA_PIPELINE_STATISTICS a, b;
  memset(&a, 0xFF, sizeof a);
  memset(&b, 0xFF, sizeof b);
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)with, &a, sizeof a, 0) == S_FALSE) {}
  while (ID3D11DeviceContext_GetData(g_context, (ID3D11Asynchronous *)without, &b, sizeof b, 0) == S_FALSE) {}
  printf("d3d11test: (pixel shader invocations: %llu with one, %llu without; clipper %llu %llu)\n", (unsigned long long)a.PSInvocations, (unsigned long long)b.PSInvocations,
         (unsigned long long)a.CInvocations, (unsigned long long)b.CInvocations);
  check(a.PSInvocations > 600 && b.PSInvocations == 0 && b.VSInvocations == 3 && b.CInvocations == a.CInvocations && b.CPrimitives == a.CPrimitives,
        "PSInvocations of a draw without a pixel shader: 0");
  ID3D11Query_Release(with);
  ID3D11Query_Release(without);
  ID3D11Buffer_Release(vertices);
}

/* Dynamic linkage with a texture index the shader computes (tests/data/dxbc/ps_iface_dyn.hlsl: t[this.texture + pick]) through an interface array indexed by a register:
 * the texture each instance and pick name. */
static void test_dynamic_class_index(void) {
  ID3D11ClassLinkage *linkage = NULL;
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *ps = NULL;
  ID3D11ClassInstance *picker = NULL, *picker_b = NULL;
  HRESULT hr = ID3D11Device_CreateClassLinkage(g_device, &linkage);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_vol_dxbc, sizeof dx_vs_vol_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_iface_dyn_dxbc, sizeof dx_ps_iface_dyn_dxbc, linkage, &ps);
  if (SUCCEEDED(hr)) hr = ID3D11ClassLinkage_GetClassInstance(linkage, "picker", 0, &picker);
  if (SUCCEEDED(hr)) hr = ID3D11ClassLinkage_GetClassInstance(linkage, "picker_b", 0, &picker_b);
  check(SUCCEEDED(hr) && picker && picker_b, "class linkage: a shader whose class indexes its textures with its own data");
  ID3D11ShaderResourceView *views[4] = {NULL, NULL, NULL, NULL};
  ID3D11Texture2D *textures[4] = {NULL, NULL, NULL, NULL};
  ID3D11SamplerState *samplers[2] = {point_sampler(), point_sampler()};
  const UINT32 texels[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu};      /* (R8G8B8A8: red, green, blue, white) */
  for (UINT i = 0; i < 4; ++i) {
    D3D11_TEXTURE2D_DESC td = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA initial = {&texels[i], 4, 0};
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &td, &initial, &textures[i]))) ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)textures[i], NULL, &views[i]);
  }
  /* cb0: picker.pick, flat.colour; cb2 ($Globals): picker_b.pick */
  UINT classes_data[2][4] = {{1, 0, 0, 0}, {0, 0, 0, 0}}, globals_data[4] = {1, 0, 0, 0}, params_data[4] = {0, 0, 0, 0};
  ID3D11Buffer *classes = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, classes_data, sizeof classes_data);
  ID3D11Buffer *params = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, params_data, sizeof params_data);
  ID3D11Buffer *globals = make_buffer(D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT, 0, globals_data, sizeof globals_data);
  if (SUCCEEDED(hr) && views[3] && samplers[0] && samplers[1] && classes && params && globals) {
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 4, views);
    ID3D11DeviceContext_PSSetSamplers(g_context, 0, 2, samplers);
    ID3D11DeviceContext_PSSetConstantBuffers(g_context, 2, 1, &globals);
    ID3D11ClassInstance *set[2] = {picker, picker_b};
    const UINT32 a = draw_linked(vs, ps, set, 2, classes, params, 0);      /* picker: t[0 + 1] green */
    const UINT32 b = draw_linked(vs, ps, set, 2, classes, params, 1);      /* picker_b: t[2 + 1] white */
    classes_data[0][0] = 0;
    globals_data[0] = 0;
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)classes, 0, NULL, classes_data, 0, 0);
    ID3D11DeviceContext_UpdateSubresource(g_context, (ID3D11Resource *)globals, 0, NULL, globals_data, 0, 0);
    const UINT32 c = draw_linked(vs, ps, set, 2, classes, params, 0);      /* t0 red */
    const UINT32 d = draw_linked(vs, ps, set, 2, classes, params, 1);      /* t2 blue */
    printf("d3d11test: (computed texture indices: %08x %08x %08x %08x)\n", (unsigned)a, (unsigned)b, (unsigned)c, (unsigned)d);
    check(near_rgb(a, 0, 255, 0) && near_rgb(b, 255, 255, 255) && near_rgb(c, 255, 0, 0) && near_rgb(d, 0, 0, 255), "... the texture the instance's data names, through each slot of the array");
    ID3D11ShaderResourceView *none[4] = {NULL, NULL, NULL, NULL};
    ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 4, none);
    ID3D11DeviceContext_PSSetShader(g_context, NULL, NULL, 0);
  } else {
    check(0, "the textures, samplers and buffers of the computed texture index");
  }
  for (UINT i = 0; i < 4; ++i) {
    if (views[i]) ID3D11ShaderResourceView_Release(views[i]);
    if (textures[i]) ID3D11Texture2D_Release(textures[i]);
  }
  for (UINT i = 0; i < 2; ++i) if (samplers[i]) ID3D11SamplerState_Release(samplers[i]);
  if (classes) ID3D11Buffer_Release(classes);
  if (params) ID3D11Buffer_Release(params);
  if (globals) ID3D11Buffer_Release(globals);
  if (picker) ID3D11ClassInstance_Release(picker);
  if (picker_b) ID3D11ClassInstance_Release(picker_b);
  if (ps) ID3D11PixelShader_Release(ps);
  if (vs) ID3D11VertexShader_Release(vs);
  if (linkage) ID3D11ClassLinkage_Release(linkage);
}

static void test_shader_query_gaps(void) {
  test_input_layout_signature();
  test_subroutines_and_switches();
  test_no_pixel_shader_invocations();
  test_dynamic_class_index();
}

/* Multisampling in shaders: 4x textures of 16 x 16 that are render targets and shader resources, drawn with the fixtures' pixel shaders on vs_msaa, every sample read back through a
 * Texture2DMS reader into the scene's target (pixel (x, y) is sample x mod 4 of texel (x / 4, y)); a multisampled array drawn a slice at a time and read through Texture2DMSArray, a
 * slice resolved; a multisampled depth buffer read; SV_SampleIndex, EvaluateAttribute*, SV_Coverage; MULTISAMPLE_LOAD in the format support. */
static const int kMsPos4[4][2] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
static int ms_in(float x0, float x1, int px, int k) {
  const float sx = (float)px + 0.5f + (float)kMsPos4[k][0] / 16.0f;
  return sx >= x0 && sx < x1;
}
static void ms_quad(VertexF *v, float x0, float y0, float x1, float y1, float r, float g, float b, float z) {
  const float px[6] = {x0, x1, x0, x0, x1, x1}, py[6] = {y0, y0, y1, y1, y0, y1};
  for (int i = 0; i < 6; ++i) v[i] = (VertexF){px[i] / 8 - 1, 1 - py[i] / 8, z, r, g, b, 1};
}
/* Draws six vertices with `ps` (on vs_msaa) into `rtv` (and `dsv`), 16 x 16, cleared to opaque black. */
static void ms_draw11(ID3D11InputLayout *layout, ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11RenderTargetView *rtv, ID3D11DepthStencilView *dsv, ID3D11DepthStencilState *dss,
                      const VertexF *v, UINT count) {
  ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, v, count * sizeof(VertexF));
  const UINT stride = sizeof(VertexF), offset = 0;
  const D3D11_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
  const float black[4] = {0, 0, 0, 1};
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 1, &rtv, dsv);
  ID3D11DeviceContext_ClearRenderTargetView(g_context, rtv, black);
  if (dsv) ID3D11DeviceContext_ClearDepthStencilView(g_context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, dss, 0);
  ID3D11DeviceContext_RSSetViewports(g_context, 1, &viewport);
  ID3D11DeviceContext_RSSetState(g_context, g_no_cull);
  ID3D11DeviceContext_IASetInputLayout(g_context, layout);
  ID3D11DeviceContext_IASetVertexBuffers(g_context, 0, 1, &vb, &stride, &offset);
  ID3D11DeviceContext_IASetPrimitiveTopology(g_context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ID3D11DeviceContext_VSSetShader(g_context, vs, NULL, 0);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_Draw(g_context, count, 0);
  ID3D11DeviceContext_OMSetRenderTargets(g_context, 0, NULL, NULL);
  ID3D11DeviceContext_OMSetDepthStencilState(g_context, NULL, 0);
  if (vb) ID3D11Buffer_Release(vb);
}
/* Reads `view` with the reader `ps` over the whole scene target, into g_pixels. */
static int ms_read11(ID3D11ShaderResourceView *view, ID3D11PixelShader *ps) {
  begin(NULL);
  clear(0, 0, 0);
  const VertexF full[3] = {{-1, -1, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}};
  ID3D11Buffer *vb = make_buffer(D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DEFAULT, 0, full, sizeof full);
  bind_floats(vb);
  ID3D11DeviceContext_PSSetShader(g_context, ps, NULL, 0);
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &view);
  ID3D11DeviceContext_Draw(g_context, 3, 0);
  ID3D11ShaderResourceView *none = NULL;
  ID3D11DeviceContext_PSSetShaderResources(g_context, 0, 1, &none);
  const int ok = read_target();
  if (vb) ID3D11Buffer_Release(vb);
  return ok;
}
static UINT32 ms_px(int x, int y, int k) { return g_pixels[y * SIZE + x * 4 + k]; }

static void test_msaa_shaders(void) {
  UINT levels = 0, support = 0, depth_support = 0;
  ID3D11Device_CheckMultisampleQualityLevels(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, 4, &levels);
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_B8G8R8A8_UNORM, &support);
  ID3D11Device_CheckFormatSupport(g_device, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, &depth_support);
  printf("d3d11test: (msaa shaders: 4x %u, MULTISAMPLE_LOAD %d, depth views %d)\n", levels, !!(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD), !!(depth_support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD));
  if (!levels || !(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD)) {
    D3D11_TEXTURE2D_DESC desc = {16, 16, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *t = NULL;
    check(!levels || (FAILED(ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &t)) && !t), "msaa shaders: a multisampled texture read by shaders is refused where the format has no MULTISAMPLE_LOAD");
    if (t) ID3D11Texture2D_Release(t);
    return;
  }
  ID3D11VertexShader *vs = NULL;
  ID3D11PixelShader *flat = NULL, *load = NULL, *info = NULL, *array_reader = NULL, *depth_reader = NULL, *sample_index = NULL, *eval = NULL, *omask = NULL;
  ID3D11InputLayout *layout = NULL;
  const D3D11_INPUT_ELEMENT_DESC floats[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  HRESULT hr = ID3D11Device_CreateVertexShader(g_device, dx_vs_msaa_dxbc, sizeof dx_vs_msaa_dxbc, NULL, &vs);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g_device, floats, 2, dx_vs_msaa_dxbc, sizeof dx_vs_msaa_dxbc, &layout);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_flat_dxbc, sizeof dx_ps_flat_dxbc, NULL, &flat);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_ms_load_dxbc, sizeof dx_ps_ms_load_dxbc, NULL, &load);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_ms_info_dxbc, sizeof dx_ps_ms_info_dxbc, NULL, &info);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_ms_array_dxbc, sizeof dx_ps_ms_array_dxbc, NULL, &array_reader);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_ms_depth_dxbc, sizeof dx_ps_ms_depth_dxbc, NULL, &depth_reader);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_sample_index_dxbc, sizeof dx_ps_sample_index_dxbc, NULL, &sample_index);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_eval_dxbc, sizeof dx_ps_eval_dxbc, NULL, &eval);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_device, dx_ps_omask_dxbc, sizeof dx_ps_omask_dxbc, NULL, &omask);
  check(SUCCEEDED(hr), "msaa shaders: the shaders (Texture2DMS and Texture2DMSArray readers, SV_SampleIndex, EvaluateAttribute*, SV_Coverage)");
  D3D11_TEXTURE2D_DESC desc = {16, 16, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D *ms = NULL;
  ID3D11RenderTargetView *rtv = NULL;
  ID3D11ShaderResourceView *srv = NULL;
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &ms);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)ms, NULL, &rtv);
  if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)ms, NULL, &srv);
  D3D11_SHADER_RESOURCE_VIEW_DESC sd;
  memset(&sd, 0, sizeof sd);
  if (srv) ID3D11ShaderResourceView_GetDesc(srv, &sd);
  check(SUCCEEDED(hr) && sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMS, "msaa shaders: a 4x texture, its render target view and its shader resource view (TEXTURE2DMS)");
  if (FAILED(hr)) goto done;
  {
    VertexF v[6];
    ms_quad(v, 4.3f, 0, 12.6f, 16, 1, 0, 0, 0.5f);
    ms_draw11(layout, vs, flat, rtv, NULL, NULL, v, 6);
    int right = 0;
    check(ms_read11(srv, load), "msaa shaders: the samples read back");
    for (int x = 0; x < 16; ++x)
      for (int k = 0; k < 4; ++k) right += ms_px(x, 7, k) == (ms_in(4.3f, 12.6f, x, k) ? 0xFFFF0000u : 0xFF000000u);
    printf("d3d11test: (msaa shaders: %d of 64 samples as drawn)\n", right);
    check(right == 64, "msaa shaders: Texture2DMS Load gives every sample as the rasterizer covered it");
    check(ms_read11(srv, info), "msaa shaders: GetDimensions / GetSamplePosition drawn");
    int ok = 1;
    for (int k = 0; k < 4; ++k) {
      const UINT32 p = g_pixels[3 * SIZE + k];
      ok &= red(p) == 16 && green(p) == 16 && blue(p) == 64 + kMsPos4[k][0] + 8 && (int)(p >> 24) == kMsPos4[k][1] + 8;
    }
    check(ok, "msaa shaders: GetDimensions (16 x 16, 4 samples) and the standard sample positions");
  }
  {
    /* The same of a texture made D3D11_CENTER_MULTISAMPLE_PATTERN (where the adapter places samples): every sample at the pixel's centre, to the rasterizer and to GetSamplePosition. */
    D3D11_TEXTURE2D_DESC cd = desc;
    cd.SampleDesc.Quality = (UINT)D3D11_CENTER_MULTISAMPLE_PATTERN;
    ID3D11Texture2D *centre = NULL;
    ID3D11RenderTargetView *centre_rtv = NULL;
    ID3D11ShaderResourceView *centre_srv = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &cd, NULL, &centre)) && centre) {
      check(SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)centre, NULL, &centre_rtv)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)centre, NULL, &centre_srv)), "msaa shaders: views of a centre pattern texture");
      if (centre_rtv && centre_srv) {
        VertexF v[6];
        ms_quad(v, 4.3f, 0, 12.6f, 16, 1, 0, 0, 0.5f);
        ms_draw11(layout, vs, flat, centre_rtv, NULL, NULL, v, 6);
        int right = 0;
        check(ms_read11(centre_srv, load), "msaa shaders: the samples of the centre pattern texture read back");
        for (int x = 0; x < 16; ++x)
          for (int k = 0; k < 4; ++k) right += ms_px(x, 7, k) == ((float)x + 0.5f >= 4.3f && (float)x + 0.5f < 12.6f ? 0xFFFF0000u : 0xFF000000u);
        printf("d3d11test: (msaa shaders: centre pattern: %d of 64 samples as drawn)\n", right);
        check(right == 64, "msaa shaders: the centre pattern covers all the samples of a pixel or none, by its centre");
        check(ms_read11(centre_srv, info), "msaa shaders: GetSamplePosition of the centre pattern texture drawn");
        int ok = 1;
        for (int k = 0; k < 4; ++k) {
          const UINT32 p = g_pixels[3 * SIZE + k];
          ok &= red(p) == 16 && green(p) == 16 && blue(p) == 64 + 8 && (int)(p >> 24) == 8;
        }
        check(ok, "msaa shaders: GetSamplePosition of a centre pattern texture is (0, 0) for every sample");
      }
      if (centre_srv) ID3D11ShaderResourceView_Release(centre_srv);
      if (centre_rtv) ID3D11RenderTargetView_Release(centre_rtv);
      ID3D11Texture2D_Release(centre);
    }
  }
  {
    VertexF v[6];
    ms_quad(v, 0, 0, 16, 16, 1, 1, 1, 0.5f);
    ms_draw11(layout, vs, sample_index, rtv, NULL, NULL, v, 6);
    int ok = ms_read11(srv, load);
    for (int k = 0; k < 4; ++k) {
      const UINT32 q = ms_px(5, 6, k);
      const int want = (k + 1) * 64 - (k == 3);
      ok &= red(q) + 1 >= want && red(q) <= want + 1 && green(q) == kMsPos4[k][0] + 8 && blue(q) == 16 << k;
    }
    check(ok, "msaa shaders: SV_SampleIndex runs the shader for each sample (at the sample, with its own coverage bit)");
    ms_draw11(layout, vs, omask, rtv, NULL, NULL, v, 6);
    ok = ms_read11(srv, load);
    for (int x = 0; x < 16; ++x)
      for (int k = 0; k < 4; ++k) ok &= ms_px(x, 3, k) == ((x >> k & 1) ? 0xFFFFFFFFu : 0xFF000000u);
    check(ok, "msaa shaders: SV_Coverage as an output keeps the samples of the mask");
    VertexF g[6];
    const float px[6] = {0, 16, 0, 0, 16, 16}, py[6] = {0, 0, 16, 16, 0, 16};
    for (int i = 0; i < 6; ++i) g[i] = (VertexF){px[i] / 8 - 1, 1 - py[i] / 8, 0.5f, px[i] / 64, py[i] / 64, 0, 1};
    ms_draw11(layout, vs, eval, rtv, NULL, NULL, g, 6);
    ok = ms_read11(srv, load);
    for (int y = 8; y < 12; ++y)
      for (int x = 0; x < 16; ++x) {
        const UINT32 q = ms_px(x, y, 0);
        const int s = y % 4;
        ok &= red(q) + 1 >= kMsPos4[s][0] + 8 && red(q) <= kMsPos4[s][0] + 9 && green(q) + 1 >= kMsPos4[s][1] + 8 && green(q) <= kMsPos4[s][1] + 9 && blue(q) + 1 >= (x & 15) && blue(q) <= (x & 15) + 1;
        /* (the centroid of a covered pixel: the centre, or on a GPU a covered sample - GL and Vulkan allow any point of the covered part) */
        int centroid_ok = (int)(q >> 24) >= 7 && (int)(q >> 24) <= 9;
        for (int j = 0; j < 4; ++j) centroid_ok |= (int)(q >> 24) == kMsPos4[j][0] + 8;
        ok &= centroid_ok;
      }
    check(ok, "msaa shaders: EvaluateAttributeAtSample, Snapped and Centroid");
  }
  {
    /* a multisampled array: slice 0 red on the left, slice 1 green on the right, a TEXTURE2DMSARRAY render target view of each slice */
    D3D11_TEXTURE2D_DESC ad = desc;
    ad.ArraySize = 2;
    ID3D11Texture2D *array = NULL;
    ID3D11RenderTargetView *slices[2] = {NULL, NULL};
    ID3D11ShaderResourceView *aview = NULL;
    hr = ID3D11Device_CreateTexture2D(g_device, &ad, NULL, &array);
    for (int l = 0; l < 2 && SUCCEEDED(hr); ++l) {
      D3D11_RENDER_TARGET_VIEW_DESC rd;
      memset(&rd, 0, sizeof rd);
      rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
      rd.Texture2DMSArray.FirstArraySlice = (UINT)l, rd.Texture2DMSArray.ArraySize = 1;
      hr = ID3D11Device_CreateRenderTargetView(g_device, (ID3D11Resource *)array, &rd, &slices[l]);
    }
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)array, NULL, &aview);
    D3D11_SHADER_RESOURCE_VIEW_DESC avd;
    memset(&avd, 0, sizeof avd);
    if (aview) ID3D11ShaderResourceView_GetDesc(aview, &avd);
    check(SUCCEEDED(hr) && avd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY && avd.Texture2DMSArray.ArraySize == 2, "msaa shaders: a multisampled array, views of its slices and of all of it");
    if (SUCCEEDED(hr)) {
      VertexF v[6];
      ms_quad(v, 0, 0, 8, 16, 1, 0, 0, 0.5f);
      ms_draw11(layout, vs, flat, slices[0], NULL, NULL, v, 6);
      ms_quad(v, 8, 0, 16, 16, 0, 1, 0, 0.5f);
      ms_draw11(layout, vs, flat, slices[1], NULL, NULL, v, 6);
      const int read = ms_read11(aview, array_reader);
      check(read && g_pixels[2 * SIZE + 4] == 0xFFFF0000u && g_pixels[2 * SIZE + 60] == 0xFF000000u && g_pixels[18 * SIZE + 4] == 0xFF000000u && g_pixels[18 * SIZE + 60] == 0xFF00FF00u &&
            g_pixels[40 * SIZE] == 0x04101002u, "msaa shaders: Texture2DMSArray Load of each slice, and its GetDimensions");
      /* slice 1 resolved into a texture of one sample */
      D3D11_TEXTURE2D_DESC pd = {16, 16, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
      D3D11_TEXTURE2D_DESC sd2 = {16, 16, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
      ID3D11Texture2D *plain = NULL, *staging = NULL;
      UINT32 left = 0, right = 0;
      if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &pd, NULL, &plain)) && SUCCEEDED(ID3D11Device_CreateTexture2D(g_device, &sd2, NULL, &staging))) {
        ID3D11DeviceContext_ResolveSubresource(g_context, (ID3D11Resource *)plain, 0, (ID3D11Resource *)array, 1, DXGI_FORMAT_B8G8R8A8_UNORM);
        ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)staging, (ID3D11Resource *)plain);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
          left = ((const UINT32 *)((const BYTE *)m.pData + 4 * m.RowPitch))[3];
          right = ((const UINT32 *)((const BYTE *)m.pData + 4 * m.RowPitch))[12];
          ID3D11DeviceContext_Unmap(g_context, (ID3D11Resource *)staging, 0);
        }
      }
      printf("d3d11test: (msaa shaders: slice 1 resolved: %08x %08x)\n", (unsigned)left, (unsigned)right);
      check(left == 0xFF000000u && right == 0xFF00FF00u, "msaa shaders: ResolveSubresource of a slice of a multisampled array");
      if (plain) ID3D11Texture2D_Release(plain);
      if (staging) ID3D11Texture2D_Release(staging);
    }
    for (int l = 0; l < 2; ++l)
      if (slices[l]) ID3D11RenderTargetView_Release(slices[l]);
    if (aview) ID3D11ShaderResourceView_Release(aview);
    if (array) ID3D11Texture2D_Release(array);
  }
  if (depth_support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD) {
    /* a multisampled depth buffer (R24G8_TYPELESS) drawn into at depth 0.25 from x = 4.3, read through its R24_UNORM_X8_TYPELESS view */
    D3D11_TEXTURE2D_DESC dd = {16, 16, 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *depth = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11ShaderResourceView *dview = NULL;
    ID3D11DepthStencilState *dss = NULL;
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd;
    memset(&dvd, 0, sizeof dvd);
    dvd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT, dvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    D3D11_SHADER_RESOURCE_VIEW_DESC svd;
    memset(&svd, 0, sizeof svd);
    svd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS, svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    D3D11_DEPTH_STENCIL_DESC dsd;
    memset(&dsd, 0, sizeof dsd);
    dsd.DepthEnable = TRUE, dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, dsd.DepthFunc = D3D11_COMPARISON_LESS;
    int step = 0;
    hr = ID3D11Device_CreateTexture2D(g_device, &dd, NULL, &depth);
    if (SUCCEEDED(hr)) step = 1, hr = ID3D11Device_CreateDepthStencilView(g_device, (ID3D11Resource *)depth, &dvd, &dsv);
    if (SUCCEEDED(hr)) step = 2, hr = ID3D11Device_CreateShaderResourceView(g_device, (ID3D11Resource *)depth, &svd, &dview);
    if (SUCCEEDED(hr)) step = 3, hr = ID3D11Device_CreateDepthStencilState(g_device, &dsd, &dss);
    if (FAILED(hr)) printf("d3d11test: (msaa shaders: the depth buffer's step %d: %08lx)\n", step, (unsigned long)hr);
    check(SUCCEEDED(hr), "msaa shaders: a 4x depth buffer that is a shader resource, its depth and shader resource views");
    if (SUCCEEDED(hr)) {
      VertexF v[6];
      ms_quad(v, 4.3f, 0, 16, 16, 1, 1, 1, 0.25f);
      ms_draw11(layout, vs, flat, rtv, dsv, dss, v, 6);
      int ok = ms_read11(dview, depth_reader);
      for (int x = 3; x < 6; ++x)
        for (int k = 0; k < 4; ++k) {
          const int r = red(ms_px(x, 5, k)), want = ms_in(4.3f, 16, x, k) ? 64 : 255;
          ok &= r + 1 >= want && r <= want + 1;
        }
      check(ok, "msaa shaders: the depth of each sample read through Texture2DMS<float>");
    }
    if (dss) ID3D11DepthStencilState_Release(dss);
    if (dview) ID3D11ShaderResourceView_Release(dview);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
    if (depth) ID3D11Texture2D_Release(depth);
  }
done:
  if (srv) ID3D11ShaderResourceView_Release(srv);
  if (rtv) ID3D11RenderTargetView_Release(rtv);
  if (ms) ID3D11Texture2D_Release(ms);
  ID3D11PixelShader *shaders[] = {flat, load, info, array_reader, depth_reader, sample_index, eval, omask};
  for (UINT i = 0; i < sizeof shaders / sizeof shaders[0]; ++i)
    if (shaders[i]) ID3D11PixelShader_Release(shaders[i]);
  if (layout) ID3D11InputLayout_Release(layout);
  if (vs) ID3D11VertexShader_Release(vs);
  begin(NULL);
}

int main(void) {
  test_device();
  if (g_device && g_context) {
    test_buffers();
    if (make_scene()) {
      test_triangle();
      test_byte_colours();
      test_rewrite_in_one_list();
      test_streamed_offsets();
      test_pixel_constants();
      test_constants_over_draws();
      test_many_draws();
      test_texture();
      test_sampled_after_drawn();
      test_depth_and_blend();
      test_indexed();
      test_multisample();
      test_small_formats();
      test_sampled_planes();
      test_three_planes(0);
      test_three_planes(1);
      test_texture_kinds();
      test_mip_layers();
      test_shader_stages();
      test_hull_pass_through();
      test_stage_textures();
      test_displacement_lookup();
      test_instanced_patches();
      test_patch_winding();
      test_compressed();
      test_block_levels();
      test_compute();
      test_typed_buffers();
      test_append_consume();
      test_uav_only_draw();
      test_buffer_render_target();
      test_pixel_uav_and_queries();
      test_stream_output();
      test_simultaneous_queries();
      test_indirect_draws();
      test_min_lod();
      test_kept_tables();
      test_deferred();
      test_d3d11_1();
      test_feature_level_11_1();
      test_texture1d();
      test_formats();
      test_vertex_formats();
      test_unbound_vertex_buffers_11();
      test_class_linkage();
      test_shader_query_gaps();
      test_msaa_shaders();
      test_creation_and_interop();
      test_render_to_levels();
      test_fixed_state();
      test_sampler_state();
      test_depth_textures_11();
      test_d32s8_11();
      test_texture_uavs();
      test_pixel_texture_uavs();
      test_layered_target();
      test_plane_uavs();
      test_shadow_maps();
      test_device5();
      test_d3d11_3();
    }
    ID3D11DeviceContext_ClearState(g_context);
    ID3D11DeviceContext_Flush(g_context);
    test_swap_chain();
    test_swap_chain_multisampled();
    test_feature_level_upgrade();
  }
  if (g_failed == 0) printf("d3d11test: all %d checks passed\n", g_passed);
  else printf("d3d11test: %d of %d checks FAILED\n", g_failed, g_passed + g_failed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
