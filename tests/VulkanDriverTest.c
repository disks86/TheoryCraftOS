/*
 * Host-side tests for the Direct3D backend of the Vulkan driver (src/Vulkan): dynamic state, region copies/clears, multiple viewports,
 * events in command buffers and indirect draw errors. A fake D3DKMT service layer runs the driver and records its command stream.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_OS_NAME "VulkanDriverTest"
#define VK_OS_INSTANCE_EXTENSIONS
#define VK_OS_PROCS(X)
#define VK_OS_EXPORT
#define VK_OS_EXTERNAL_MEMORY_FD 0
#define VK_OS_COMPOSITOR_SURFACES 0
#define VK_OS_VIRTGPU 0
#include "vk_names.h"
#include "vk_driver.inc"

/* ---- fake D3DKMT services ------------------------------------------------------------------------------------------------------------------------------------------- */
struct FakeAlloc {
  uint32_t handle, flags, format, width, height, mips, layers, samples, pitch;
  uint8_t *mem[8];
};
static struct FakeAlloc g_alloc[256];
static uint32_t g_nalloc;
static uint8_t g_dma[65536];
static uint8_t g_alloc_list[4096];
static uint32_t g_next_handle = 100;
static uint8_t g_stream[65536];
static uint32_t g_stream_len;
static uint32_t g_last_pipe[512];
static uint32_t g_last_pipe_words;
static uint32_t g_pipe_creates;
static int g_failed;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define F32_BITS(x) ({ union { float f; uint32_t u; } _v; _v.f = (x); _v.u; })
#define BITS_F32(x) ({ union { float f; uint32_t u; } _v; _v.u = (x); _v.f; })

static uint32_t fake_ld32(const void *p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
static void fake_st32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void fake_st64(void *p, uint64_t v) { memcpy(p, &v, 8); }

static struct FakeAlloc *fake_find(uint32_t handle) {
  for (uint32_t i = 0; i < g_nalloc; ++i)
    if (g_alloc[i].handle == handle) return &g_alloc[i];
  return NULL;
}
static uint32_t fake_bpp(uint32_t dfmt) {
  if (dfmt == DF_RGBA32F || dfmt == DF_RGBA32UI || dfmt == DF_RGBA32SI) return 16;
  if (dfmt == DF_RGBA16F || dfmt == DF_RGBA16 || dfmt == DF_RGBA16UI || dfmt == DF_RGBA16SI || dfmt == DF_RGBA16SN) return 8;
  return 4;
}
static void fake_free_all(void) {
  for (uint32_t i = 0; i < g_nalloc; ++i)
    for (uint32_t l = 0; l < 8; ++l) free(g_alloc[i].mem[l]);
  memset(g_alloc, 0, sizeof g_alloc);
  g_nalloc = 0;
}

static void vk_os_trace(const char *text) { (void)text; }
static uint64_t vk_os_now_ns(void) {
  static uint64_t t;
  return ++t;
}
static void vk_os_sleep_ns(uint64_t ns) { (void)ns; }
static bool vk_os_getenv(const char *name, char *out, size_t cap) {
  (void)name, (void)out, (void)cap;
  return false;
}
static bool vk_os_surface_extent(const Surface *surface, uint32_t *width, uint32_t *height) {
  (void)surface;
  *width = 640, *height = 480;
  return true;
}

static KmtStatus kmt(uint32_t service, void *params) {
  uint8_t *a = params;
  switch (service) {
    case TCOS_DXG_ENUM_ADAPTERS2: {
      uint8_t *info = (uint8_t *)(uintptr_t)(*(uint64_t *)(a + 8));
      if (!info) {
        fake_st32(a + 0, 1);
        return 0;
      }
      memset(info, 0, 20);
      fake_st32(info + 0, 1);
      fake_st32(info + 4, 0x1234);
      fake_st32(a + 0, 1);
      return 0;
    }
    case TCOS_DXG_QUERY_ADAPTER_INFO: {
      uint32_t type = fake_ld32(a + 4);
      uint8_t *data = (uint8_t *)(uintptr_t)(*(uint64_t *)(a + 8));
      uint32_t size = fake_ld32(a + 16);
      if (!data) return -1;
      if (type == 0) {
        uint8_t blob[128];
        memset(blob, 0, sizeof blob);
        uint32_t words[31];
        memset(words, 0, sizeof words);
        words[0] = 4096, words[1] = 16, words[2] = 16, words[3] = 16, words[4] = 4096, words[5] = 256;
        words[6] = CAP_ACCELERATED | CAP_STENCIL | CAP_MIPMAPS | CAP_TEXTURES | CAP_PROGRAMMABLE_VERTEX | CAP_PROGRAMMABLE_PIXEL | CAP_BLEND_CONSTANT;
        /* blend state, system inputs, instancing, lines, multiple targets, float formats, texture kinds, independent blend, compute, multisample */
        words[7] = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11);
        memcpy(blob + 32, "Fake Vulkan Device", 18);
        words[26] = (1u << 1) | (1u << 2) | (1u << 4);
        words[27] = 0;
        words[28] = 0x10005;
        words[29] = 2;
        words[30] = FEAT2_LAYERED_TARGETS | FEAT2_DEPTH_TEXTURES | FEAT2_RASTERIZER_STATE | FEAT2_VIEWPORTS | FEAT2_MIPMAPPED_LAYERS | FEAT2_DEPTH_COPIES |
                    FEAT2_SAMPLE_COPIES | FEAT2_DEPTH_BOUNDS;
        memcpy(blob, words, sizeof words);
        uint32_t n = size < sizeof blob ? size : (uint32_t)sizeof blob;
        memcpy(data, blob, n);
        return 0;
      }
      if (type == 3) {
        memset(data, 0, size < 24 ? size : 24);
        return 0;
      }
      return 0;
    }
    case TCOS_DXG_CLOSE_ADAPTER: return 0;
    case TCOS_DXG_CREATE_DEVICE:
      fake_st32(a + 12, 7);
      return 0;
    case TCOS_DXG_CREATE_CONTEXT:
      fake_st32(a + 32, 9);
      fake_st64(a + 40, (uint64_t)(uintptr_t)g_dma);
      fake_st32(a + 48, sizeof g_dma);
      fake_st64(a + 56, (uint64_t)(uintptr_t)g_alloc_list);
      fake_st32(a + 64, sizeof g_alloc_list / 8);
      return 0;
    case TCOS_DXG_DESTROY_DEVICE:
    case TCOS_DXG_DESTROY_CONTEXT:
    case TCOS_DXG_DESTROY_ALLOCATION:
    case TCOS_DXG_UNLOCK:
    case TCOS_DXG_SET_CONTEXT_SCHEDULING_PRIORITY: return 0;
    case TCOS_DXG_CREATE_ALLOCATION: {
      uint8_t *info = (uint8_t *)(uintptr_t)(*(uint64_t *)(a + 48));
      if (!info) return -1;
      uint32_t *w = (uint32_t *)(uintptr_t)(*(uint64_t *)(info + 16));
      if (!w || g_nalloc >= 256) return -1;
      struct FakeAlloc *al = &g_alloc[g_nalloc++];
      memset(al, 0, sizeof *al);
      al->handle = g_next_handle++;
      al->flags = w[AW_FLAGS], al->format = w[AW_FORMAT], al->width = w[AW_WIDTH], al->height = w[AW_HEIGHT];
      al->mips = w[AW_MIPS] ? w[AW_MIPS] : 1, al->layers = w[AW_LAYERS] ? w[AW_LAYERS] : 1, al->samples = w[AW_SAMPLES] ? w[AW_SAMPLES] : 1;
      uint32_t bpp = fake_bpp(al->format);
      al->pitch = al->width * bpp;
      w[AW_PITCH] = al->pitch;
      for (uint32_t l = 0; l < al->mips && l < 8; ++l) {
        uint32_t lw = al->width >> l, lh = al->height >> l;
        if (!lw) lw = 1;
        if (!lh) lh = 1;
        size_t bytes = (size_t)lw * lh * bpp * al->layers * al->samples;
        if (bytes < 256) bytes = 256;
        al->mem[l] = calloc(1, bytes);
      }
      fake_st32(info + 0, al->handle);
      return 0;
    }
    case TCOS_DXG_LOCK: {
      uint32_t handle = fake_ld32(a + 4), level = fake_ld32(a + 8);
      struct FakeAlloc *al = fake_find(handle);
      if (!al || level >= 8 || !al->mem[level]) return -1;
      fake_st64(a + 24, (uint64_t)(uintptr_t)al->mem[level]);
      return 0;
    }
    case TCOS_DXG_ESCAPE: {
      uint8_t *data = (uint8_t *)(uintptr_t)(*(uint64_t *)(a + 16));
      uint32_t bytes = fake_ld32(a + 24);
      if (!data || bytes < 4) return -1;
      uint32_t op = fake_ld32(data);
      if (op == 1 || op == 2 || op == 5) {
        if (op == 2) {
          uint32_t words = bytes / 4;
          if (words > 512) words = 512;
          memcpy(g_last_pipe, data, words * 4);
          g_last_pipe_words = words;
          ++g_pipe_creates;
        }
        fake_st32(data, g_next_handle++);
      }
      return 0;
    }
    case TCOS_DXG_RENDER: {
      uint32_t bytes = fake_ld32(a + 8);
      if (bytes > sizeof g_stream) bytes = sizeof g_stream;
      memcpy(g_stream, g_dma, bytes);
      g_stream_len = bytes;
      return 0;
    }
    case TCOS_DXG_GET_DEVICE_STATE:
      fake_st32(a + 8, 0);
      return 0;
    default: return 0;
  }
}

static void *vk_alloc(size_t bytes) { return calloc(1, bytes ? bytes : 1); }
static void vk_free(void *p) { free(p); }

/* ---- helpers -------------------------------------------------------------------------------------------------------------------------------------------------------- */
static VkDevice g_device;
static VkQueue g_queue;
static VkPhysicalDevice g_physical;

static VkResult make_linear_image(uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkSampleCountFlagBits samples, VkImage *out) {
  VkImageCreateInfo ci;
  memset(&ci, 0, sizeof ci);
  ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = VK_FORMAT_B8G8R8A8_UNORM;
  ci.extent.width = w, ci.extent.height = h, ci.extent.depth = 1;
  ci.mipLevels = mips, ci.arrayLayers = layers, ci.samples = samples;
  ci.tiling = VK_IMAGE_TILING_LINEAR;
  ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkResult r = vkCreateImage(g_device, &ci, NULL, out);
  if (r != VK_SUCCESS) { printf("vkCreateImage failed: %d\n", (int)r); return r; }
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(g_device, *out, &req);
  VkMemoryAllocateInfo ma;
  memset(&ma, 0, sizeof ma);
  ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ma.allocationSize = req.size + 4096;
  ma.memoryTypeIndex = 1;
  VkDeviceMemory mem;
  r = vkAllocateMemory(g_device, &ma, NULL, &mem);
  if (r != VK_SUCCESS) return r;
  return vkBindImageMemory(g_device, *out, mem, 0);
}

static void destroy_image(VkImage image) {
  Img *img = (Img *)image;
  VkDeviceMemory mem = (VkDeviceMemory)img->mem;
  vkDestroyImage(g_device, image, NULL);
  if (mem) vkFreeMemory(g_device, mem, NULL);
}

static uint8_t *level_mem(VkImage image, uint32_t level) {
  Img *img = (Img *)image;
  struct FakeAlloc *al = fake_find(img->alloc);
  return al && level < 8 ? al->mem[level] : NULL;
}

static void fill_alloc(VkImage image, uint32_t level, uint8_t value) {
  Img *img = (Img *)image;
  struct FakeAlloc *al = fake_find(img->alloc);
  if (!al || level >= 8 || !al->mem[level]) return;
  uint32_t lw = img->w >> level, lh = img->h >> level;
  if (!lw) lw = 1;
  if (!lh) lh = 1;
  uint32_t layers = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
  size_t bytes = (size_t)lw * lh * img->bpp * layers * img->samples;
  memset(al->mem[level], value, bytes);
}

static void fill_image_memory(VkImage image, uint8_t value) {
  Img *img = (Img *)image;
  if (!img->mem) return;
  memset(img->mem->data + img->off, value, (size_t)(img->mem->size - img->off));
  ++img->mem->version;
}

static void cmd_begin(VkCommandBuffer cb) {
  VkCommandBufferBeginInfo bi;
  memset(&bi, 0, sizeof bi);
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  CHECK(vkBeginCommandBuffer(cb, &bi) == VK_SUCCESS);
}
static void submit_cb(VkCommandBuffer cb) {
  CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS);
  VkSubmitInfo si;
  memset(&si, 0, sizeof si);
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  CHECK(vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
}

/* ---- tests ---------------------------------------------------------------------------------------------------------------------------------------------------------- */
static void test_caps_and_errors(void) {
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(g_physical, &props);
  CHECK(props.limits.maxViewports == 16);
  VkPhysicalDeviceFeatures f;
  vkGetPhysicalDeviceFeatures(g_physical, &f);
  CHECK(f.multiViewport == VK_TRUE);
  CHECK(f.depthBounds == VK_TRUE);
  CHECK(f.wideLines == VK_FALSE);

  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  memset(&pci, 0, sizeof pci);
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  CHECK(vkCreateCommandPool(g_device, &pci, NULL, &pool) == VK_SUCCESS);
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo ai;
  memset(&ai, 0, sizeof ai);
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
  CHECK(vkAllocateCommandBuffers(g_device, &ai, &cb) == VK_SUCCESS);
  cmd_begin(cb);
  vkCmdDrawIndirect(cb, VK_NULL_HANDLE, 0, 1, 16);
  CHECK(vkEndCommandBuffer(cb) == VK_ERROR_FEATURE_NOT_PRESENT);
  VkSubmitInfo si;
  memset(&si, 0, sizeof si);
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1, si.pCommandBuffers = &cb;
  CHECK(vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE) == VK_ERROR_FEATURE_NOT_PRESENT);
  CHECK(vkResetCommandBuffer(cb, 0) == VK_SUCCESS);
  cmd_begin(cb);
  vkCmdDrawIndexedIndirect(cb, VK_NULL_HANDLE, 0, 1, 20);
  CHECK(vkEndCommandBuffer(cb) == VK_ERROR_FEATURE_NOT_PRESENT);
  CHECK(vkResetCommandBuffer(cb, 0) == VK_SUCCESS);
  cmd_begin(cb);
  submit_cb(cb);
  vkDestroyCommandPool(g_device, pool, NULL);
}

static void test_events(void) {
  VkEvent ev;
  VkEventCreateInfo ci;
  memset(&ci, 0, sizeof ci);
  ci.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
  CHECK(vkCreateEvent(g_device, &ci, NULL, &ev) == VK_SUCCESS);
  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  memset(&pci, 0, sizeof pci);
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  CHECK(vkCreateCommandPool(g_device, &pci, NULL, &pool) == VK_SUCCESS);
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo ai;
  memset(&ai, 0, sizeof ai);
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
  CHECK(vkAllocateCommandBuffers(g_device, &ai, &cb) == VK_SUCCESS);
  CHECK(vkGetEventStatus(g_device, ev) == VK_EVENT_RESET);
  cmd_begin(cb);
  vkCmdSetEvent(cb, ev, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  submit_cb(cb);
  CHECK(vkGetEventStatus(g_device, ev) == VK_EVENT_SET);
  cmd_begin(cb);
  vkCmdResetEvent(cb, ev, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  submit_cb(cb);
  CHECK(vkGetEventStatus(g_device, ev) == VK_EVENT_RESET);
  CHECK(vkSetEvent(g_device, ev) == VK_SUCCESS);
  cmd_begin(cb);
  vkCmdWaitEvents(cb, 1, &ev, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, NULL, 0, NULL, 0, NULL);
  submit_cb(cb);
  CHECK(vkGetEventStatus(g_device, ev) == VK_EVENT_SET);
  vkDestroyCommandPool(g_device, pool, NULL);
  vkDestroyEvent(g_device, ev, NULL);
}

static void test_clear_blit_resolve(void) {
  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  memset(&pci, 0, sizeof pci);
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  CHECK(vkCreateCommandPool(g_device, &pci, NULL, &pool) == VK_SUCCESS);
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo ai;
  memset(&ai, 0, sizeof ai);
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
  CHECK(vkAllocateCommandBuffers(g_device, &ai, &cb) == VK_SUCCESS);

  /* clear colour: only the requested level/layer changes */
  VkImage mipimg;
  CHECK(make_linear_image(4, 4, 2, 1, VK_SAMPLE_COUNT_1_BIT, &mipimg) == VK_SUCCESS);
  fill_alloc(mipimg, 0, 0x11);
  fill_alloc(mipimg, 1, 0x22);
  VkClearColorValue color;
  memset(&color, 0, sizeof color);
  color.float32[0] = 1.0f, color.float32[1] = 0.5f, color.float32[2] = 0.25f, color.float32[3] = 1.0f;
  VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 0, 1};
  cmd_begin(cb);
  vkCmdClearColorImage(cb, mipimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
  submit_cb(cb);
  uint8_t *l1 = level_mem(mipimg, 1);
  CHECK(l1 && l1[0] == 64 && l1[1] == 128 && l1[2] == 255 && l1[3] == 255);
  CHECK(level_mem(mipimg, 0)[0] == 0x11);
  CHECK(level_mem(mipimg, 1)[12] == 64);   /* the whole 2x2 level is cleared */
  destroy_image(mipimg);

  VkImage arrayimg;
  CHECK(make_linear_image(2, 2, 1, 2, VK_SAMPLE_COUNT_1_BIT, &arrayimg) == VK_SUCCESS);
  fill_alloc(arrayimg, 0, 0x33);
  VkImageSubresourceRange arange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1};
  cmd_begin(cb);
  vkCmdClearColorImage(cb, arrayimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &arange);
  submit_cb(cb);
  uint8_t *amem = level_mem(arrayimg, 0);
  CHECK(amem && amem[0] == 0x33);
  CHECK(amem[2 * 2 * 4] == 64 && amem[2 * 2 * 4 + 2] == 255);
  destroy_image(arrayimg);

  /* blit: subrectangle, both array layers, and a linear-filtered scale */
  VkImage src, dst;
  CHECK(make_linear_image(4, 4, 1, 2, VK_SAMPLE_COUNT_1_BIT, &src) == VK_SUCCESS);
  CHECK(make_linear_image(4, 4, 1, 2, VK_SAMPLE_COUNT_1_BIT, &dst) == VK_SUCCESS);
  fill_alloc(dst, 0, 0x40);
  uint8_t *sm = level_mem(src, 0);
  for (uint32_t layer = 0; layer < 2; ++layer)
    for (uint32_t y = 0; y < 4; ++y)
      for (uint32_t x = 0; x < 4; ++x) {
        uint8_t *p = sm + layer * 4 * 16 + y * 16 + x * 4;
        p[0] = (uint8_t)(10 + layer * 100 + x * 10);
        p[1] = (uint8_t)(20 + y * 10);
        p[2] = 30;
        p[3] = 255;
      }
  VkImageBlit blit;
  memset(&blit, 0, sizeof blit);
  blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  blit.srcSubresource.mipLevel = 0, blit.srcSubresource.baseArrayLayer = 0, blit.srcSubresource.layerCount = 2;
  blit.srcOffsets[1].x = 2, blit.srcOffsets[1].y = 2, blit.srcOffsets[1].z = 1;
  blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  blit.dstSubresource.mipLevel = 0, blit.dstSubresource.baseArrayLayer = 0, blit.dstSubresource.layerCount = 2;
  blit.dstOffsets[0].x = 1, blit.dstOffsets[0].y = 1;
  blit.dstOffsets[1].x = 4, blit.dstOffsets[1].y = 4, blit.dstOffsets[1].z = 1;
  cmd_begin(cb);
  vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
  submit_cb(cb);
  uint8_t *dm = level_mem(dst, 0);
  CHECK(dm && dm[0] == 0x40);   /* outside the destination rectangle */
  CHECK(dm[(1 * 4 + 1) * 4] == 10 && dm[(1 * 4 + 1) * 4 + 1] == 20);
  CHECK(dm[(3 * 4 + 3) * 4] == 20 && dm[(3 * 4 + 3) * 4 + 1] == 30);
  CHECK(dm[4 * 16 + (1 * 4 + 1) * 4] == 110);   /* layer 1 */
  destroy_image(src);
  destroy_image(dst);

  VkImage fsrc, fdst;
  CHECK(make_linear_image(2, 2, 1, 1, VK_SAMPLE_COUNT_1_BIT, &fsrc) == VK_SUCCESS);
  CHECK(make_linear_image(4, 4, 1, 1, VK_SAMPLE_COUNT_1_BIT, &fdst) == VK_SUCCESS);
  uint8_t *fm = level_mem(fsrc, 0);
  for (uint32_t i = 0; i < 16; ++i) fm[i] = (uint8_t)(i < 8 ? 0 : 255);
  fill_alloc(fdst, 0, 0);
  VkImageBlit fb;
  memset(&fb, 0, sizeof fb);
  fb.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, fb.srcSubresource.layerCount = 1;
  fb.srcOffsets[1].x = 2, fb.srcOffsets[1].y = 2, fb.srcOffsets[1].z = 1;
  fb.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, fb.dstSubresource.layerCount = 1;
  fb.dstOffsets[1].x = 4, fb.dstOffsets[1].y = 4, fb.dstOffsets[1].z = 1;
  cmd_begin(cb);
  vkCmdBlitImage(cb, fsrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, fdst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &fb, VK_FILTER_LINEAR);
  submit_cb(cb);
  uint8_t *fd = level_mem(fdst, 0);
  CHECK(fd && fd[(1 * 4 + 1) * 4] > 0 && fd[(1 * 4 + 1) * 4] < 255);   /* interpolated, not a source pixel */
  destroy_image(fsrc);
  destroy_image(fdst);

  /* resolve: only the requested region, averaging the samples */
  VkImage rsrc, rdst;
  CHECK(make_linear_image(4, 4, 1, 1, VK_SAMPLE_COUNT_2_BIT, &rsrc) == VK_SUCCESS);
  CHECK(make_linear_image(4, 4, 1, 1, VK_SAMPLE_COUNT_1_BIT, &rdst) == VK_SUCCESS);
  uint8_t *rm = level_mem(rsrc, 0);
  memset(rm, 20, 64);
  memset(rm + 64, 80, 64);
  fill_alloc(rdst, 0, 0);
  VkImageResolve res;
  memset(&res, 0, sizeof res);
  res.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, res.srcSubresource.layerCount = 1;
  res.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, res.dstSubresource.layerCount = 1;
  res.srcOffset.x = 1, res.srcOffset.y = 1, res.dstOffset.x = 1, res.dstOffset.y = 1;
  res.extent.width = 2, res.extent.height = 2, res.extent.depth = 1;
  cmd_begin(cb);
  vkCmdResolveImage(cb, rsrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rdst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &res);
  submit_cb(cb);
  uint8_t *rd = level_mem(rdst, 0);
  CHECK(rd && rd[0] == 0);
  CHECK(rd[(1 * 4 + 1) * 4] == 50);
  CHECK(rd[(2 * 4 + 2) * 4] == 50);
  CHECK(rd[(1 * 4 + 0) * 4] == 0);
  destroy_image(rsrc);
  destroy_image(rdst);

  vkDestroyCommandPool(g_device, pool, NULL);
}

static void test_clear_attachments_and_dynamic(void) {
  VkImage color_img;
  CHECK(make_linear_image(4, 4, 1, 1, VK_SAMPLE_COUNT_1_BIT, &color_img) == VK_SUCCESS);
  VkImageViewCreateInfo vci;
  memset(&vci, 0, sizeof vci);
  vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vci.image = color_img, vci.viewType = VK_IMAGE_VIEW_TYPE_2D, vci.format = VK_FORMAT_B8G8R8A8_UNORM;
  vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vci.subresourceRange.levelCount = 1, vci.subresourceRange.layerCount = 1;
  VkImageView view;
  CHECK(vkCreateImageView(g_device, &vci, NULL, &view) == VK_SUCCESS);

  VkAttachmentDescription att;
  memset(&att, 0, sizeof att);
  att.format = VK_FORMAT_B8G8R8A8_UNORM;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  VkAttachmentReference cref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub;
  memset(&sub, 0, sizeof sub);
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1, sub.pColorAttachments = &cref;
  VkRenderPassCreateInfo rpci;
  memset(&rpci, 0, sizeof rpci);
  rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rpci.attachmentCount = 1, rpci.pAttachments = &att;
  rpci.subpassCount = 1, rpci.pSubpasses = &sub;
  VkRenderPass pass;
  CHECK(vkCreateRenderPass(g_device, &rpci, NULL, &pass) == VK_SUCCESS);
  VkFramebufferCreateInfo fbci;
  memset(&fbci, 0, sizeof fbci);
  fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fbci.renderPass = pass, fbci.attachmentCount = 1, fbci.pAttachments = &view;
  fbci.width = 4, fbci.height = 4, fbci.layers = 1;
  VkFramebuffer fb;
  CHECK(vkCreateFramebuffer(g_device, &fbci, NULL, &fb) == VK_SUCCESS);

  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  memset(&pci, 0, sizeof pci);
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  CHECK(vkCreateCommandPool(g_device, &pci, NULL, &pool) == VK_SUCCESS);
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo ai;
  memset(&ai, 0, sizeof ai);
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
  CHECK(vkAllocateCommandBuffers(g_device, &ai, &cb) == VK_SUCCESS);

  /* vkCmdClearAttachments clears only its rectangle */
  fill_image_memory(color_img, 0x11);
  VkRenderPassBeginInfo rbi;
  memset(&rbi, 0, sizeof rbi);
  rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rbi.renderPass = pass, rbi.framebuffer = fb;
  rbi.renderArea.extent.width = 4, rbi.renderArea.extent.height = 4;
  VkClearAttachment ca;
  memset(&ca, 0, sizeof ca);
  ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, ca.colorAttachment = 0;
  ca.clearValue.color.float32[0] = 1.0f, ca.clearValue.color.float32[1] = 0.0f, ca.clearValue.color.float32[2] = 0.0f, ca.clearValue.color.float32[3] = 1.0f;
  VkClearRect cr;
  memset(&cr, 0, sizeof cr);
  cr.rect.offset.x = 1, cr.rect.offset.y = 1, cr.rect.extent.width = 2, cr.rect.extent.height = 2;
  cr.baseArrayLayer = 0, cr.layerCount = 1;
  cmd_begin(cb);
  vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdClearAttachments(cb, 1, &ca, 1, &cr);
  vkCmdEndRenderPass(cb);
  submit_cb(cb);
  uint8_t *cm = level_mem(color_img, 0);
  CHECK(cm && cm[(1 * 4 + 1) * 4 + 2] == 255 && cm[(1 * 4 + 1) * 4] == 0);   /* red in BGRA */
  CHECK(cm[0] == 0x11);   /* untouched outside */

  /* dynamic state and multiple viewports/scissors, patched into a pipeline variant */
  FILE *fv = fopen("tests/data/spirv/basic.vert.spv", "rb"), *ff = fopen("tests/data/spirv/basic.frag.spv", "rb");
  CHECK(fv && ff);
  if (!fv || !ff) return;
  fseek(fv, 0, SEEK_END);
  long vsz = ftell(fv);
  fseek(fv, 0, SEEK_SET);
  uint32_t *vs = malloc((size_t)vsz);
  CHECK(fread(vs, 1, (size_t)vsz, fv) == (size_t)vsz);
  fclose(fv);
  fseek(ff, 0, SEEK_END);
  long fsz = ftell(ff);
  fseek(ff, 0, SEEK_SET);
  uint32_t *fs = malloc((size_t)fsz);
  CHECK(fread(fs, 1, (size_t)fsz, ff) == (size_t)fsz);
  fclose(ff);
  VkShaderModuleCreateInfo smci;
  memset(&smci, 0, sizeof smci);
  smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  smci.codeSize = (size_t)vsz, smci.pCode = vs;
  VkShaderModule vsm;
  CHECK(vkCreateShaderModule(g_device, &smci, NULL, &vsm) == VK_SUCCESS);
  smci.codeSize = (size_t)fsz, smci.pCode = fs;
  VkShaderModule fsm;
  CHECK(vkCreateShaderModule(g_device, &smci, NULL, &fsm) == VK_SUCCESS);
  free(vs), free(fs);
  VkPipelineLayoutCreateInfo plci;
  memset(&plci, 0, sizeof plci);
  plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  VkPipelineLayout layout;
  CHECK(vkCreatePipelineLayout(g_device, &plci, NULL, &layout) == VK_SUCCESS);

  VkPipelineShaderStageCreateInfo stages[2];
  memset(stages, 0, sizeof stages);
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vsm, stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = fsm, stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vi;
  memset(&vi, 0, sizeof vi);
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  VkPipelineInputAssemblyStateCreateInfo ia;
  memset(&ia, 0, sizeof ia);
  ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport init_vp[2];
  memset(init_vp, 0, sizeof init_vp);
  init_vp[0].width = 4, init_vp[0].height = 4, init_vp[0].maxDepth = 1;
  init_vp[1].width = 2, init_vp[1].height = 2, init_vp[1].maxDepth = 1;
  VkRect2D init_sc[2];
  memset(init_sc, 0, sizeof init_sc);
  init_sc[0].extent.width = 4, init_sc[0].extent.height = 4;
  init_sc[1].extent.width = 2, init_sc[1].extent.height = 2;
  VkPipelineViewportStateCreateInfo vps;
  memset(&vps, 0, sizeof vps);
  vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vps.viewportCount = 2, vps.pViewports = init_vp, vps.scissorCount = 2, vps.pScissors = init_sc;
  VkPipelineRasterizationStateCreateInfo rs;
  memset(&rs, 0, sizeof rs);
  rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.depthBiasEnable = VK_TRUE, rs.depthBiasConstantFactor = 0.125f, rs.depthBiasSlopeFactor = 0.25f, rs.depthBiasClamp = 0.5f;
  rs.lineWidth = 1.0f;
  VkStencilOpState so;
  memset(&so, 0, sizeof so);
  so.compareOp = VK_COMPARE_OP_ALWAYS, so.failOp = VK_STENCIL_OP_KEEP, so.depthFailOp = VK_STENCIL_OP_KEEP, so.passOp = VK_STENCIL_OP_KEEP;
  so.compareMask = 0x0F, so.writeMask = 0xF0, so.reference = 0x11;
  VkPipelineDepthStencilStateCreateInfo ds;
  memset(&ds, 0, sizeof ds);
  ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  ds.depthBoundsTestEnable = VK_TRUE, ds.stencilTestEnable = VK_TRUE, ds.front = so, ds.back = so;
  VkPipelineColorBlendAttachmentState ba;
  memset(&ba, 0, sizeof ba);
  ba.blendEnable = VK_TRUE, ba.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR, ba.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
  ba.colorBlendOp = VK_BLEND_OP_ADD, ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, ba.alphaBlendOp = VK_BLEND_OP_ADD;
  ba.colorWriteMask = 0xF;
  VkPipelineColorBlendStateCreateInfo cbstate;
  memset(&cbstate, 0, sizeof cbstate);
  cbstate.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cbstate.attachmentCount = 1, cbstate.pAttachments = &ba;
  cbstate.blendConstants[0] = 0.1f, cbstate.blendConstants[1] = 0.2f, cbstate.blendConstants[2] = 0.3f, cbstate.blendConstants[3] = 0.4f;
  VkDynamicState dyns[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS,
                           VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_DEPTH_BOUNDS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                           VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
  VkPipelineDynamicStateCreateInfo dyn;
  memset(&dyn, 0, sizeof dyn);
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = sizeof dyns / sizeof dyns[0], dyn.pDynamicStates = dyns;
  VkGraphicsPipelineCreateInfo gpci;
  memset(&gpci, 0, sizeof gpci);
  gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  gpci.stageCount = 2, gpci.pStages = stages;
  gpci.pVertexInputState = &vi, gpci.pInputAssemblyState = &ia, gpci.pViewportState = &vps, gpci.pRasterizationState = &rs;
  gpci.pDepthStencilState = &ds, gpci.pColorBlendState = &cbstate, gpci.pDynamicState = &dyn;
  gpci.layout = layout, gpci.renderPass = pass, gpci.subpass = 0;
  VkPipeline pipe;
  uint32_t before_creates = g_pipe_creates;
  CHECK(vkCreateGraphicsPipelines(g_device, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe) == VK_SUCCESS);
  CHECK(g_pipe_creates == before_creates + 1);
  Pipe *p = (Pipe *)pipe;
  uint32_t base_bias = g_last_pipe[p->off_bias_constant];
  uint32_t base_ref = g_last_pipe[p->off_reference];
  CHECK(base_bias == F32_BITS(0.125f));
  CHECK(base_ref == 0x11);
  CHECK(g_last_pipe[p->off_blend_constants] == F32_BITS(0.1f));

  cmd_begin(cb);
  vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
  VkViewport vpset[2];
  memset(vpset, 0, sizeof vpset);
  vpset[0].x = 1, vpset[0].y = 2, vpset[0].width = 3, vpset[0].height = 4, vpset[0].maxDepth = 1;
  vpset[1].x = 5, vpset[1].y = 6, vpset[1].width = 7, vpset[1].height = 8, vpset[1].maxDepth = 1;
  vkCmdSetViewport(cb, 0, 2, vpset);
  VkViewport vp_override = {9, 10, 11, 12, 0, 1};
  vkCmdSetViewport(cb, 1, 1, &vp_override);
  VkRect2D scset[2];
  memset(scset, 0, sizeof scset);
  scset[0].offset.x = 1, scset[0].offset.y = 2, scset[0].extent.width = 3, scset[0].extent.height = 4;
  scset[1].offset.x = 5, scset[1].offset.y = 6, scset[1].extent.width = 7, scset[1].extent.height = 8;
  vkCmdSetScissor(cb, 0, 2, scset);
  vkCmdSetLineWidth(cb, 1.0f);
  vkCmdSetDepthBias(cb, 0.75f, 0.375f, 0.875f);
  float bc[4] = {0.55f, 0.66f, 0.77f, 0.88f};
  vkCmdSetBlendConstants(cb, bc);
  vkCmdSetDepthBounds(cb, 0.2f, 0.8f);
  vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0x5A);
  vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_BIT, 0xA5);
  vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0x6C);
  vkCmdDraw(cb, 3, 1, 0, 0);
  /* recorded state is in the command buffer before submission (including line width, which has no stream op) */
  CmdBuf *fcb = (CmdBuf *)cb;
  bool saw_line = false;
  for (uint32_t i = 0; i < fcb->n; ++i)
    if (fcb->cmds[i].op == C_SET_LINE_WIDTH && (uint32_t)fcb->cmds[i].a == F32_BITS(1.0f)) saw_line = true;
  CHECK(saw_line);
  submit_cb(cb);
  CHECK(g_pipe_creates == before_creates + 2);   /* a variant for the dynamic stencil/bias/blend state */
  CHECK(g_last_pipe[p->off_bias_constant] == F32_BITS(0.75f));
  CHECK(g_last_pipe[p->off_bias_clamp] == F32_BITS(0.375f));
  CHECK(g_last_pipe[p->off_bias_slope] == F32_BITS(0.875f));
  CHECK(g_last_pipe[p->off_compare_mask] == 0x5A);
  CHECK(g_last_pipe[p->off_write_mask] == 0xA5);
  CHECK(g_last_pipe[p->off_reference] == 0x6C);
  CHECK(g_last_pipe[p->off_back_compare_mask] == 0x5A);
  CHECK(g_last_pipe[p->off_back_write_mask] == 0xF0);   /* only the front write mask changed */
  CHECK(g_last_pipe[p->off_back_reference] == 0x6C);
  for (uint32_t i = 0; i < 4; ++i) CHECK(g_last_pipe[p->off_blend_constants + i] == F32_BITS(bc[i]));
  CHECK(g_last_pipe[p->off_bias_constant] != base_bias && g_last_pipe[p->off_reference] != base_ref);

  /* inspect the captured stream: bind of the variant, two viewports/scissors, depth bounds */
  bool bound_variant = false, bound_base = false, saw_vp = false, saw_sc = false, saw_bounds = false;
  uint32_t off = 0;
  while (off + 4 <= g_stream_len) {
    uint32_t h = fake_ld32(g_stream + off), words = h >> 16, op = h & 0xFFFF;
    CHECK(words >= 1 && off + words * 4 <= g_stream_len);
    if (!words || off + words * 4 > g_stream_len) break;
    const uint32_t *pl = (const uint32_t *)(g_stream + off + 4);
    if (op == OP_BIND_PIPELINE && words >= 2) {
      if (pl[0] == p->pipe) bound_base = true;
      else bound_variant = true;
    }
    if (op == OP_VIEWPORT && words == 1 + 12) {
      saw_vp = pl[0] == F32_BITS(1) && pl[1] == F32_BITS(2) && pl[2] == F32_BITS(3) && pl[3] == F32_BITS(4) &&
               pl[6] == F32_BITS(9) && pl[7] == F32_BITS(10) && pl[8] == F32_BITS(11) && pl[9] == F32_BITS(12);
    }
    if (op == OP_SCISSOR && words == 1 + 8) {
      saw_sc = pl[0] == 1 && pl[1] == 2 && pl[2] == 3 && pl[3] == 4 && pl[4] == 5 && pl[5] == 6 && pl[6] == 7 && pl[7] == 8;
    }
    if (op == OP_SET_DEPTH_BOUNDS && words == 4) {
      saw_bounds = pl[0] == 1 && pl[1] == F32_BITS(0.2f) && pl[2] == F32_BITS(0.8f);
    }
    off += words * 4;
  }
  CHECK(bound_variant && !bound_base);
  CHECK(saw_vp);
  CHECK(saw_sc);
  CHECK(saw_bounds);

  vkDestroyPipeline(g_device, pipe, NULL);
  vkDestroyPipelineLayout(g_device, layout, NULL);
  vkDestroyShaderModule(g_device, vsm, NULL);
  vkDestroyShaderModule(g_device, fsm, NULL);
  vkDestroyCommandPool(g_device, pool, NULL);
  vkDestroyFramebuffer(g_device, fb, NULL);
  vkDestroyRenderPass(g_device, pass, NULL);
  vkDestroyImageView(g_device, view, NULL);
  destroy_image(color_img);
}

int main(void) {
  setbuf(stdout, NULL);
  VkApplicationInfo app;
  memset(&app, 0, sizeof app);
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.apiVersion = VK_API_VERSION_1_0;
  VkInstanceCreateInfo ici;
  memset(&ici, 0, sizeof ici);
  ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ici.pApplicationInfo = &app;
  VkInstance inst;
  CHECK(vkCreateInstance(&ici, NULL, &inst) == VK_SUCCESS);
  uint32_t n = 1;
  CHECK(vkEnumeratePhysicalDevices(inst, &n, &g_physical) == VK_SUCCESS && n == 1);
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci;
  memset(&qci, 0, sizeof qci);
  qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  qci.queueCount = 1, qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci;
  memset(&dci, 0, sizeof dci);
  dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
  CHECK(vkCreateDevice(g_physical, &dci, NULL, &g_device) == VK_SUCCESS);
  vkGetDeviceQueue(g_device, 0, 0, &g_queue);

  test_caps_and_errors();
  test_events();
  test_clear_blit_resolve();
  test_clear_attachments_and_dynamic();

  vkDestroyDevice(g_device, NULL);
  vkDestroyInstance(inst, NULL);
  fake_free_all();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("VulkanDriverTest: all checks passed\n");
  return 0;
}
