/*
 * TheoryCraftOS - user-mode OpenCL runtime (src/OpenCL/opencl_core.c).
 *
 * Platform-neutral OpenCL 1.2 API over the Vulkan compute pipeline of this OS (src/Vulkan:
 * Venus, virtual GPU and the software renderer, and any system Vulkan driver on the host).
 * OpenCL C source is compiled by clc.c/clc_emit.c into one Vulkan compute SPIR-V module per
 * kernel (ABI in clc.h). Buffers are host-visible coherent Vulkan storage buffers; kernels
 * run on the Vulkan compute queue and commands complete synchronously at enqueue.
 * Image, sampler, SVM and native-kernel features are reported as unsupported (the device
 * queries say so) and their entry points return the OpenCL error for an unsupported operation.
 */
#define VK_NO_PROTOTYPES
#include "CL/cl.h"
#include "clc.h"
#include "opencl_platform.h"
#include "../Vulkan/khronos/vulkan/vulkan_core.h"

/* ---- internal helpers ---------------------------------------------------------------------------------------------------- */
static void *cl_copy(void *d, const void *s, size_t n) {
  unsigned char *p = (unsigned char *)d;
  const unsigned char *q = (const unsigned char *)s;
  for (size_t i = 0; i < n; ++i) p[i] = q[i];
  return d;
}
static void cl_zero(void *d, size_t n) {
  unsigned char *p = (unsigned char *)d;
  for (size_t i = 0; i < n; ++i) p[i] = 0;
}
static size_t cl_strlen(const char *s) {
  size_t n = 0;
  while (s && s[n]) ++n;
  return n;
}
static int cl_streq(const char *a, const char *b) {
  if (!a || !b) return 0;
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}
static size_t cl_align_up(size_t v, size_t a) {
  if (a < 1) a = 1;
  return (v + a - 1) & ~(a - 1);
}
static volatile int g_lock;
static void lock_all(void) { while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE)) {} }
static void unlock_all(void) { __atomic_clear(&g_lock, __ATOMIC_RELEASE); }
static void cl_log(const char *text) { tcos_cl_log(text); }

static void *cl_alloc_zero(size_t n) {
  void *p = tcos_cl_alloc(n ? n : 1);
  if (p) cl_zero(p, n ? n : 1);
  return p;
}

/* ---- Vulkan function table ----------------------------------------------------------------------------------------------- */
#define CL_VK_FUNCS(X)                                                                                                          \
  X(CreateInstance) X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) \
  X(GetPhysicalDeviceQueueFamilyProperties) X(CreateDevice) X(DestroyDevice) X(GetDeviceQueue)                                 \
  X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory)        \
  X(MapMemory) X(UnmapMemory) X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout)                       \
  X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
  X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateComputePipelines) X(DestroyPipeline)        \
  X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(FreeCommandBuffers) X(ResetCommandBuffer)            \
  X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdDispatch)    \
  X(CmdPipelineBarrier) X(QueueSubmit) X(QueueWaitIdle)

typedef struct ClVk {
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  VkQueue queue;
  uint32_t family;
  VkCommandPool cmd_pool;
  VkCommandBuffer cmd;
  VkDescriptorPool desc_pool;
  VkPhysicalDeviceMemoryProperties mem;
  uint32_t max_wg[3];
  uint32_t max_wg_size;
  uint32_t max_image_dim[3];
  uint32_t max_push;
  uint64_t min_storage_align;
  char device_name[160];
  char device_version[64];
  int device_type; /* cl_device_type */
  int ready;
  int tried;
#define X(n) PFN_vk##n n;
  CL_VK_FUNCS(X)
#undef X
} ClVk;

static ClVk g_vk;
static cl_platform_id g_platform;
static cl_device_id g_device;

#define CL_VK_LOAD(inst, name) (PFN_vk##name) tcos_cl_vk_proc((void *)(inst), "vk" #name)

static int vk_ensure(void) {
  if (g_vk.ready) return 1;
  if (g_vk.tried) return 0;
  g_vk.tried = 1;
  g_vk.CreateInstance = CL_VK_LOAD(NULL, CreateInstance);
  if (!g_vk.CreateInstance) return 0;
  VkApplicationInfo app;
  cl_zero(&app, sizeof app);
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "TheoryCraftOS OpenCL";
  app.pEngineName = "TheoryCraftOS";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ic;
  cl_zero(&ic, sizeof ic);
  ic.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ic.pApplicationInfo = &app;
  if (g_vk.CreateInstance(&ic, NULL, &g_vk.instance) != VK_SUCCESS || !g_vk.instance) return 0;
#define X(n) g_vk.n = CL_VK_LOAD(g_vk.instance, n);
  CL_VK_FUNCS(X)
#undef X
  if (!g_vk.EnumeratePhysicalDevices || !g_vk.CreateDevice) return 0;
  uint32_t count = 0;
  if (g_vk.EnumeratePhysicalDevices(g_vk.instance, &count, NULL) != VK_SUCCESS || count == 0) return 0;
  VkPhysicalDevice devices[8];
  if (count > 8) count = 8;
  if (g_vk.EnumeratePhysicalDevices(g_vk.instance, &count, devices) != VK_SUCCESS) return 0;
  for (uint32_t i = 0; i < count && !g_vk.ready; ++i) {
    uint32_t nf = 0;
    g_vk.GetPhysicalDeviceQueueFamilyProperties(devices[i], &nf, NULL);
    if (nf == 0 || nf > 32) continue;
    VkQueueFamilyProperties fams[32];
    g_vk.GetPhysicalDeviceQueueFamilyProperties(devices[i], &nf, fams);
    uint32_t fam = 0xffffffffu;
    for (uint32_t f = 0; f < nf; ++f) {
      if ((fams[f].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) == (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) { fam = f; break; }
    }
    if (fam == 0xffffffffu)
      for (uint32_t f = 0; f < nf; ++f)
        if (fams[f].queueFlags & VK_QUEUE_COMPUTE_BIT) { fam = f; break; }
    if (fam == 0xffffffffu) continue;
    VkPhysicalDeviceProperties props;
    g_vk.GetPhysicalDeviceProperties(devices[i], &props);
    if (props.limits.maxComputeWorkGroupInvocations == 0) continue;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qc;
    cl_zero(&qc, sizeof qc);
    qc.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qc.queueFamilyIndex = fam;
    qc.queueCount = 1;
    qc.pQueuePriorities = &prio;
    VkDeviceCreateInfo dc;
    cl_zero(&dc, sizeof dc);
    dc.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    VkDevice dev = VK_NULL_HANDLE;
    if (g_vk.CreateDevice(devices[i], &dc, NULL, &dev) != VK_SUCCESS || !dev) continue;
    g_vk.physical = devices[i];
    g_vk.device = dev;
    g_vk.family = fam;
    g_vk.GetPhysicalDeviceMemoryProperties(devices[i], &g_vk.mem);
    g_vk.max_wg_size = props.limits.maxComputeWorkGroupInvocations;
    if (g_vk.max_wg_size > 256) g_vk.max_wg_size = 256; /* the kernel ABI's pool and barrier limits */
    for (int d = 0; d < 3; ++d) {
      g_vk.max_wg[d] = props.limits.maxComputeWorkGroupSize[d];
      if (g_vk.max_wg[d] > 256) g_vk.max_wg[d] = 256;
      if (g_vk.max_wg[d] == 0) g_vk.max_wg[d] = 1;
    }
    g_vk.max_image_dim[0] = props.limits.maxImageDimension1D;
    g_vk.max_image_dim[1] = props.limits.maxImageDimension2D;
    g_vk.max_image_dim[2] = props.limits.maxImageDimension3D;
    if (g_vk.max_image_dim[0] == 0) g_vk.max_image_dim[0] = 4096;
    if (g_vk.max_image_dim[1] == 0) g_vk.max_image_dim[1] = 4096;
    if (g_vk.max_image_dim[2] == 0) g_vk.max_image_dim[2] = 1024;
    if (g_vk.max_image_dim[0] > 4096) g_vk.max_image_dim[0] = 4096;
    if (g_vk.max_image_dim[1] > 4096) g_vk.max_image_dim[1] = 4096;
    if (g_vk.max_image_dim[2] > 1024) g_vk.max_image_dim[2] = 1024;
    g_vk.max_push = props.limits.maxPushConstantsSize;
    g_vk.min_storage_align = props.limits.minStorageBufferOffsetAlignment;
    if (g_vk.min_storage_align < 1) g_vk.min_storage_align = 16;
    if (props.limits.maxStorageBufferRange) {
      int mi = 0;
      while (props.deviceName[mi] && mi < 150) { g_vk.device_name[mi] = props.deviceName[mi]; ++mi; }
      g_vk.device_name[mi] = 0;
    }
    if (!g_vk.device_name[0]) {
      const char *fallback = "TheoryCraftOS Compute Device";
      for (size_t i = 0; i <= cl_strlen(fallback); ++i) g_vk.device_name[i] = fallback[i];
    }
    g_vk.device_type = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? CL_DEVICE_TYPE_CPU : CL_DEVICE_TYPE_GPU;
    const char *ver = "1.0";
    for (size_t i = 0; i <= cl_strlen(ver); ++i) g_vk.device_version[i] = ver[i];
    /* command pool, command buffer and descriptor pool */
    VkCommandPoolCreateInfo cpc;
    cl_zero(&cpc, sizeof cpc);
    cpc.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpc.queueFamilyIndex = fam;
    if (g_vk.CreateCommandPool(dev, &cpc, NULL, &g_vk.cmd_pool) != VK_SUCCESS) goto fail_dev;
    VkCommandBufferAllocateInfo cbi;
    cl_zero(&cbi, sizeof cbi);
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbi.commandPool = g_vk.cmd_pool;
    cbi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbi.commandBufferCount = 1;
    if (g_vk.AllocateCommandBuffers(dev, &cbi, &g_vk.cmd) != VK_SUCCESS) goto fail_pool;
    VkDescriptorPoolSize ps;
    ps.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    ps.descriptorCount = 64;
    VkDescriptorPoolCreateInfo dpc;
    cl_zero(&dpc, sizeof dpc);
    dpc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpc.maxSets = 8;
    dpc.poolSizeCount = 1;
    dpc.pPoolSizes = &ps;
    if (g_vk.CreateDescriptorPool(dev, &dpc, NULL, &g_vk.desc_pool) != VK_SUCCESS) goto fail_pool;
    g_vk.ready = 1;
    break;
fail_pool:
    if (g_vk.cmd_pool) g_vk.DestroyCommandPool(dev, g_vk.cmd_pool, NULL);
    g_vk.cmd_pool = VK_NULL_HANDLE;
    g_vk.cmd = VK_NULL_HANDLE;
fail_dev:
    g_vk.DestroyDevice(dev, NULL);
    g_vk.device = VK_NULL_HANDLE;
    g_vk.physical = VK_NULL_HANDLE;
  }
  if (!g_vk.ready) return 0;
  g_vk.GetDeviceQueue(g_vk.device, g_vk.family, 0, &g_vk.queue);
  return g_vk.queue != VK_NULL_HANDLE;
}

static uint32_t vk_memory_type(uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags prefer) {
  int found = -1;
  for (uint32_t i = 0; i < g_vk.mem.memoryTypeCount; ++i) {
    VkMemoryPropertyFlags f = g_vk.mem.memoryTypes[i].propertyFlags;
    if (!(bits & (1u << i)) || (f & need) != need) continue;
    if ((f & prefer) == prefer) return i;
    if (found < 0) found = (int)i;
  }
  return found < 0 ? 0xffffffffu : (uint32_t)found;
}

/* ---- OpenCL objects ------------------------------------------------------------------------------------------------------ */
struct _cl_platform_id {
  int dummy;
};
struct _cl_device_id {
  int dummy;
};
struct _cl_context {
  volatile int refs;
  cl_device_id device;
};
struct _cl_command_queue {
  volatile int refs;
  cl_context context;
  cl_command_queue_properties props;
};

typedef struct ClMemDestructor {
  void (CL_CALLBACK *fn)(cl_mem, void *);
  void *user;
  struct ClMemDestructor *next;
} ClMemDestructor;

#define CL_IMG_MAPS 8
#define CL_IMG_HDR_BYTES 64
#define CL_IMG_MAX_MIPS 16
#define CL_IMG_MAX_ARRAY_SIZE 2048
typedef struct ClImgMap {
  unsigned char *ptr;
  size_t size;
  cl_uint mip;
  size_t x, y, z, layer;
  size_t w, h, slices;
  size_t row_pitch, slice_pitch;
  cl_map_flags flags;
} ClImgMap;

struct _cl_mem {
  volatile int refs;
  cl_context context;
  cl_mem_flags flags;
  cl_mem_object_type type;
  size_t size;
  size_t offset;
  struct _cl_mem *parent;
  VkBuffer buffer;
  VkDeviceMemory memory;
  unsigned char *host;
  cl_uint map_count;
  ClMemDestructor *destructors;
  /* image objects: canonical RGBA 32-bit texels in `host`, the host layout for maps/copies */
  cl_image_format fmt;
  size_t img_w, img_h, img_d;
  size_t img_array_size; /* 0 for non-array images, number of layers for image arrays */
  size_t img_layers;     /* 1 for non-array images, array size for image arrays */
  cl_uint img_mip_levels; /* as specified at creation (0 for non-mipmapped images) */
  cl_uint img_nmips;      /* max(1, img_mip_levels) */
  size_t img_row_pitch, img_slice_pitch;
  ClImgMap img_maps[CL_IMG_MAPS];
  int img_nmaps;
};

struct _cl_event {
  volatile int refs;
  cl_context context;
  cl_command_queue queue;
  cl_command_type type;
  cl_int status;
  int is_user;
  struct {
    cl_int type;
    void (CL_CALLBACK *fn)(cl_event, cl_int, void *);
    void *user;
  } cbs[8];
  int ncbs;
};

struct _cl_sampler {
  volatile int refs;
  cl_context context;
  cl_bool normalized_coords;
  cl_addressing_mode addressing_mode;
  cl_filter_mode filter_mode;
};

struct _cl_program {
  volatile int refs;
  cl_context context;
  char *source;
  size_t source_len;
  char *options;
  char *log;
  size_t log_len;
  ClcProgram *compiled;
  cl_program_build_status build_status;
  int from_il;
  int built;
};

typedef struct ClKernelArg {
  int set;
  cl_mem mem;
  cl_sampler sampler;
  unsigned char raw[16];
  size_t size;
  size_t local_bytes;
} ClKernelArg;

typedef struct ClPipelineVariant {
  uint32_t lx, ly, lz;
  VkShaderModule module;
  VkPipeline pipeline;
} ClPipelineVariant;

struct _cl_kernel {
  volatile int refs;
  cl_program program;
  uint32_t meta_index;
  ClKernelArg args[CLC_MAX_ARGS];
  VkDescriptorSetLayout dsl;
  VkPipelineLayout layout;
  int layout_ok;
  ClPipelineVariant variants[8];
  int nvariants;
};

/* ---- output helpers ------------------------------------------------------------------------------------------------------ */
static cl_int cl_out(void *dst, size_t dst_size, const volatile void *src, size_t n, size_t *ret) {
  if (ret) *ret = n;
  if (!dst) return CL_SUCCESS;
  if (dst_size < n) return CL_INVALID_VALUE;
  if (n) cl_copy(dst, (const void *)src, n);
  return CL_SUCCESS;
}
static cl_int cl_out_str(void *dst, size_t dst_size, const char *s, size_t *ret) {
  return cl_out(dst, dst_size, s ? s : "", cl_strlen(s ? s : "") + 1, ret);
}
#define OUT_U32(v) do { cl_uint _v = (cl_uint)(v); return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)
#define OUT_U64(v) do { cl_ulong _v = (cl_ulong)(v); return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)
#define OUT_SZ(v) do { size_t _v = (size_t)(v); return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)
#define OUT_BITS(v) do { cl_bitfield _v = (cl_bitfield)(v); return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)
#define OUT_BOOL(v) do { cl_bool _v = (v) ? CL_TRUE : CL_FALSE; return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)
#define OUT_PTR(v) do { void *_v = (void *)(v); return cl_out(param_value, param_value_size, &_v, sizeof _v, param_value_size_ret); } while (0)

/* ---- platform ------------------------------------------------------------------------------------------------------------ */
CL_API_ENTRY cl_int CL_API_CALL clGetPlatformIDs(cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms) {
  if (!g_platform) g_platform = (cl_platform_id)tcos_cl_alloc(sizeof(struct _cl_platform_id));
  if (num_platforms) *num_platforms = 1;
  if (platforms) {
    if (num_entries == 0) return CL_INVALID_VALUE;
    platforms[0] = g_platform;
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clGetPlatformInfo(cl_platform_id platform, cl_platform_info param_name, size_t param_value_size, void *param_value,
                                                  size_t *param_value_size_ret) {
  if (!platform) return CL_INVALID_PLATFORM;
  switch (param_name) {
    case CL_PLATFORM_PROFILE: return cl_out_str(param_value, param_value_size, "FULL_PROFILE", param_value_size_ret);
    case CL_PLATFORM_VERSION: return cl_out_str(param_value, param_value_size, "OpenCL 1.2 TheoryCraftOS", param_value_size_ret);
    case CL_PLATFORM_NAME: return cl_out_str(param_value, param_value_size, "TheoryCraftOS", param_value_size_ret);
    case CL_PLATFORM_VENDOR: return cl_out_str(param_value, param_value_size, "TheoryCraftOS", param_value_size_ret);
    case CL_PLATFORM_EXTENSIONS: return cl_out_str(param_value, param_value_size, "", param_value_size_ret);
    case CL_PLATFORM_HOST_TIMER_RESOLUTION: OUT_U64(1);
    default: return CL_INVALID_VALUE;
  }
}

/* ---- device -------------------------------------------------------------------------------------------------------------- */
static int cl_device_ready(void) {
  if (!g_device) {
    if (!vk_ensure()) return 0;
    g_device = (cl_device_id)tcos_cl_alloc(sizeof(struct _cl_device_id));
    if (!g_device) return 0;
  }
  return 1;
}

CL_API_ENTRY cl_int CL_API_CALL clGetDeviceIDs(cl_platform_id platform, cl_device_type device_type, cl_uint num_entries, cl_device_id *devices,
                                               cl_uint *num_devices) {
  if (platform && g_platform && platform != g_platform) return CL_INVALID_PLATFORM;
  if (!cl_device_ready()) {
    if (num_devices) *num_devices = 0;
    return CL_DEVICE_NOT_FOUND;
  }
  cl_device_type type = device_type;
  if (type == CL_DEVICE_TYPE_DEFAULT) type = g_vk.device_type;
  if (type != CL_DEVICE_TYPE_ALL && !(type & (cl_device_type)g_vk.device_type)) {
    if (num_devices) *num_devices = 0;
    return CL_DEVICE_NOT_FOUND;
  }
  if (num_devices) *num_devices = 1;
  if (devices) {
    if (num_entries == 0) return CL_INVALID_VALUE;
    devices[0] = g_device;
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clGetDeviceInfo(cl_device_id device, cl_device_info param_name, size_t param_value_size, void *param_value,
                                                size_t *param_value_size_ret) {
  if (!device || device != g_device) return CL_INVALID_DEVICE;
  cl_uint one = 1, zero = 0;
  switch (param_name) {
    case CL_DEVICE_TYPE: OUT_U32(g_vk.device_type);
    case CL_DEVICE_VENDOR_ID: OUT_U32(0x54434F53u);
    case CL_DEVICE_MAX_COMPUTE_UNITS: OUT_U32(64);
    case CL_DEVICE_MAX_WORK_ITEM_DIMENSIONS: OUT_U32(3);
    case CL_DEVICE_MAX_WORK_GROUP_SIZE: OUT_SZ(g_vk.max_wg_size);
    case CL_DEVICE_MAX_WORK_ITEM_SIZES: {
      size_t v[3] = {g_vk.max_wg[0], g_vk.max_wg[1], g_vk.max_wg[2]};
      return cl_out(param_value, param_value_size, v, sizeof v, param_value_size_ret);
    }
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_CHAR: OUT_U32(1);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_SHORT: OUT_U32(1);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_INT: OUT_U32(1);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_LONG: OUT_U32(1);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_FLOAT: OUT_U32(1);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_DOUBLE: OUT_U32(0);
    case CL_DEVICE_PREFERRED_VECTOR_WIDTH_HALF: OUT_U32(0);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_CHAR: OUT_U32(1);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_SHORT: OUT_U32(1);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_INT: OUT_U32(1);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_LONG: OUT_U32(0);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_FLOAT: OUT_U32(1);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_DOUBLE: OUT_U32(0);
    case CL_DEVICE_NATIVE_VECTOR_WIDTH_HALF: OUT_U32(0);
    case CL_DEVICE_MAX_CLOCK_FREQUENCY: OUT_U32(1);
    case CL_DEVICE_ADDRESS_BITS: OUT_U32(32);
    case CL_DEVICE_MAX_READ_IMAGE_ARGS: OUT_U32(4);
    case CL_DEVICE_MAX_WRITE_IMAGE_ARGS: OUT_U32(4);
    case CL_DEVICE_MAX_MEM_ALLOC_SIZE: OUT_U64(128ull << 20);
    case CL_DEVICE_IMAGE2D_MAX_WIDTH: OUT_SZ(g_vk.max_image_dim[1] ? g_vk.max_image_dim[1] : 4096);
    case CL_DEVICE_IMAGE2D_MAX_HEIGHT: OUT_SZ(g_vk.max_image_dim[1] ? g_vk.max_image_dim[1] : 4096);
    case CL_DEVICE_IMAGE3D_MAX_WIDTH: OUT_SZ(g_vk.max_image_dim[2] ? g_vk.max_image_dim[2] : 2048);
    case CL_DEVICE_IMAGE3D_MAX_HEIGHT: OUT_SZ(g_vk.max_image_dim[2] ? g_vk.max_image_dim[2] : 2048);
    case CL_DEVICE_IMAGE3D_MAX_DEPTH: OUT_SZ(g_vk.max_image_dim[2] ? g_vk.max_image_dim[2] : 2048);
    case CL_DEVICE_IMAGE_SUPPORT: OUT_BOOL(1);
    case CL_DEVICE_MAX_PARAMETER_SIZE: OUT_SZ(1024);
    case CL_DEVICE_MAX_SAMPLERS: OUT_U32(16);
    case CL_DEVICE_MEM_BASE_ADDR_ALIGN: OUT_U32(1024);
    case CL_DEVICE_MIN_DATA_TYPE_ALIGN_SIZE: OUT_U32(128);
    case CL_DEVICE_SINGLE_FP_CONFIG: OUT_BITS(CL_FP_DENORM | CL_FP_INF_NAN | CL_FP_ROUND_TO_NEAREST | CL_FP_ROUND_TO_ZERO);
    case CL_DEVICE_GLOBAL_MEM_CACHE_TYPE: OUT_BITS(CL_NONE);
    case CL_DEVICE_GLOBAL_MEM_CACHELINE_SIZE: OUT_U32(64);
    case CL_DEVICE_GLOBAL_MEM_CACHE_SIZE: OUT_U64(0);
    case CL_DEVICE_GLOBAL_MEM_SIZE: OUT_U64(128ull << 20);
    case CL_DEVICE_MAX_CONSTANT_BUFFER_SIZE: OUT_U64(65536);
    case CL_DEVICE_MAX_CONSTANT_ARGS: OUT_U32(4);
    case CL_DEVICE_LOCAL_MEM_TYPE: OUT_BITS(CL_LOCAL);
    case CL_DEVICE_LOCAL_MEM_SIZE: OUT_U64(32768);
    case CL_DEVICE_ERROR_CORRECTION_SUPPORT: OUT_BOOL(0);
    case CL_DEVICE_PROFILING_TIMER_RESOLUTION: OUT_SZ(0);
    case CL_DEVICE_ENDIAN_LITTLE: OUT_BOOL(1);
    case CL_DEVICE_AVAILABLE: OUT_BOOL(1);
    case CL_DEVICE_COMPILER_AVAILABLE: OUT_BOOL(1);
    case CL_DEVICE_EXECUTION_CAPABILITIES: OUT_BITS(CL_EXEC_KERNEL);
    case CL_DEVICE_QUEUE_PROPERTIES: OUT_BITS(0);
    case CL_DEVICE_NAME: return cl_out_str(param_value, param_value_size, g_vk.device_name, param_value_size_ret);
    case CL_DEVICE_VENDOR: return cl_out_str(param_value, param_value_size, "TheoryCraftOS", param_value_size_ret);
    case CL_DRIVER_VERSION: return cl_out_str(param_value, param_value_size, "1.0", param_value_size_ret);
    case CL_DEVICE_PROFILE: return cl_out_str(param_value, param_value_size, "FULL_PROFILE", param_value_size_ret);
    case CL_DEVICE_VERSION: return cl_out_str(param_value, param_value_size, "OpenCL 1.2 TheoryCraftOS", param_value_size_ret);
    case CL_DEVICE_EXTENSIONS: return cl_out_str(param_value, param_value_size, "cl_khr_mipmap_image cl_khr_mipmap_image_writes", param_value_size_ret);
    case CL_DEVICE_PLATFORM: OUT_PTR(g_platform);
    case CL_DEVICE_DOUBLE_FP_CONFIG: OUT_BITS(0);
    case CL_DEVICE_HALF_FP_CONFIG: OUT_BITS(0);
    case CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE: OUT_SZ(1);
    case CL_DEVICE_HOST_UNIFIED_MEMORY: OUT_BOOL(1);
    case CL_DEVICE_OPENCL_C_VERSION: return cl_out_str(param_value, param_value_size, "OpenCL C 1.2", param_value_size_ret);
    case CL_DEVICE_BUILT_IN_KERNELS: return cl_out_str(param_value, param_value_size, "", param_value_size_ret);
    case CL_DEVICE_IMAGE_MAX_BUFFER_SIZE: OUT_SZ(0);
    case CL_DEVICE_IMAGE_MAX_ARRAY_SIZE: OUT_SZ(CL_IMG_MAX_ARRAY_SIZE);
    case CL_DEVICE_PARENT_DEVICE: OUT_PTR(NULL);
    case CL_DEVICE_PARTITION_MAX_SUB_DEVICES: OUT_U32(0);
    case CL_DEVICE_PARTITION_PROPERTIES: {
      cl_device_partition_property v = 0;
      return cl_out(param_value, param_value_size, &v, sizeof v, param_value_size_ret);
    }
    case CL_DEVICE_PARTITION_AFFINITY_DOMAIN: OUT_BITS(0);
    case CL_DEVICE_PARTITION_TYPE: {
      cl_device_partition_property v = 0;
      return cl_out(param_value, param_value_size, &v, sizeof v, param_value_size_ret);
    }
    case CL_DEVICE_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &one, sizeof one, param_value_size_ret);
    case CL_DEVICE_PREFERRED_INTEROP_USER_SYNC: OUT_BOOL(0);
    case CL_DEVICE_PRINTF_BUFFER_SIZE: OUT_SZ(1024);
    case CL_DEVICE_IMAGE_PITCH_ALIGNMENT: OUT_U32(0);
    case CL_DEVICE_IMAGE_BASE_ADDRESS_ALIGNMENT: OUT_U32(0);
    case CL_DEVICE_SVM_CAPABILITIES: OUT_BITS(0);
    case CL_DEVICE_MAX_PIPE_ARGS: OUT_U32(0);
    default: (void)zero; return CL_INVALID_VALUE;
  }
}

CL_API_ENTRY cl_int CL_API_CALL clCreateSubDevices(cl_device_id in_device, const cl_device_partition_property *properties, cl_uint num_devices,
                                                   cl_device_id *out_devices, cl_uint *num_devices_ret) {
  (void)properties; (void)num_devices; (void)out_devices;
  if (!in_device || in_device != g_device) return CL_INVALID_DEVICE;
  if (num_devices_ret) *num_devices_ret = 0;
  return CL_INVALID_DEVICE_PARTITION_FAILED;
}
CL_API_ENTRY cl_int CL_API_CALL clRetainDevice(cl_device_id device) {
  return (!device || device != g_device) ? CL_INVALID_DEVICE : CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseDevice(cl_device_id device) {
  return (!device || device != g_device) ? CL_INVALID_DEVICE : CL_SUCCESS;
}

/* ---- context ------------------------------------------------------------------------------------------------------------- */
static cl_context context_new(cl_uint num_devices, const cl_device_id *devices, cl_int *err) {
  if (num_devices != 1 || !devices || devices[0] != g_device) {
    if (err) *err = CL_INVALID_DEVICE;
    return NULL;
  }
  cl_context c = (cl_context)cl_alloc_zero(sizeof(struct _cl_context));
  if (!c) {
    if (err) *err = CL_OUT_OF_HOST_MEMORY;
    return NULL;
  }
  c->refs = 1;
  c->device = g_device;
  if (err) *err = CL_SUCCESS;
  return c;
}

CL_API_ENTRY cl_context CL_API_CALL clCreateContext(const cl_context_properties *properties, cl_uint num_devices, const cl_device_id *devices,
                                                    void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *), void *user_data,
                                                    cl_int *errcode_ret) {
  (void)properties; (void)pfn_notify; (void)user_data;
  if (!g_platform && !cl_device_ready()) {
    if (errcode_ret) *errcode_ret = CL_DEVICE_NOT_FOUND;
    return NULL;
  }
  if (!vk_ensure()) {
    if (errcode_ret) *errcode_ret = CL_DEVICE_NOT_AVAILABLE;
    return NULL;
  }
  return context_new(num_devices, devices, errcode_ret);
}

CL_API_ENTRY cl_context CL_API_CALL clCreateContextFromType(const cl_context_properties *properties, cl_device_type device_type,
                                                            void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *), void *user_data,
                                                            cl_int *errcode_ret) {
  (void)properties; (void)pfn_notify; (void)user_data;
  if (!cl_device_ready()) {
    if (errcode_ret) *errcode_ret = CL_DEVICE_NOT_FOUND;
    return NULL;
  }
  cl_device_type type = device_type == CL_DEVICE_TYPE_DEFAULT ? (cl_device_type)g_vk.device_type : device_type;
  if (type != CL_DEVICE_TYPE_ALL && !(type & (cl_device_type)g_vk.device_type)) {
    if (errcode_ret) *errcode_ret = CL_DEVICE_NOT_FOUND;
    return NULL;
  }
  cl_device_id d = g_device;
  return context_new(1, &d, errcode_ret);
}

CL_API_ENTRY cl_int CL_API_CALL clRetainContext(cl_context context) {
  if (!context) return CL_INVALID_CONTEXT;
  __atomic_add_fetch(&context->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseContext(cl_context context) {
  if (!context) return CL_INVALID_CONTEXT;
  if (__atomic_sub_fetch(&context->refs, 1, __ATOMIC_ACQ_REL) == 0) tcos_cl_free(context);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clGetContextInfo(cl_context context, cl_context_info param_name, size_t param_value_size, void *param_value,
                                                 size_t *param_value_size_ret) {
  if (!context) return CL_INVALID_CONTEXT;
  cl_uint n = 1;
  switch (param_name) {
    case CL_CONTEXT_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &n, sizeof n, param_value_size_ret);
    case CL_CONTEXT_NUM_DEVICES: return cl_out(param_value, param_value_size, &n, sizeof n, param_value_size_ret);
    case CL_CONTEXT_DEVICES: return cl_out(param_value, param_value_size, &context->device, sizeof context->device, param_value_size_ret);
    case CL_CONTEXT_PROPERTIES: {
      cl_context_properties p = 0;
      return cl_out(param_value, param_value_size, &p, sizeof p, param_value_size_ret);
    }
    default: return CL_INVALID_VALUE;
  }
}

/* ---- command queue ------------------------------------------------------------------------------------------------------- */
CL_API_ENTRY cl_command_queue CL_API_CALL clCreateCommandQueue(cl_context context, cl_device_id device, cl_command_queue_properties properties,
                                                               cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  if (!device || device != context->device) { if (errcode_ret) *errcode_ret = CL_INVALID_DEVICE; return NULL; }
  if (properties & ~(cl_command_queue_properties)(CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE | CL_QUEUE_PROFILING_ENABLE)) {
    if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
    return NULL;
  }
  if (properties & CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE) { if (errcode_ret) *errcode_ret = CL_INVALID_QUEUE_PROPERTIES; return NULL; }
  cl_command_queue q = (cl_command_queue)cl_alloc_zero(sizeof(struct _cl_command_queue));
  if (!q) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  q->refs = 1;
  q->context = context;
  q->props = properties & ~(cl_command_queue_properties)CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE;
  __atomic_add_fetch(&context->refs, 1, __ATOMIC_RELAXED);
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return q;
}
CL_API_ENTRY cl_command_queue CL_API_CALL clCreateCommandQueueWithProperties(cl_context context, cl_device_id device, const cl_queue_properties *properties,
                                                                             cl_int *errcode_ret) {
  cl_command_queue_properties props = 0;
  if (properties) {
    for (int i = 0; properties[i]; i += 2) {
      if (properties[i] == CL_QUEUE_PROPERTIES) {
        props = (cl_command_queue_properties)properties[i + 1];
      } else {
        if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
        return NULL;
      }
    }
  }
  return clCreateCommandQueue(context, device, props, errcode_ret);
}
CL_API_ENTRY cl_int CL_API_CALL clRetainCommandQueue(cl_command_queue q) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseCommandQueue(cl_command_queue q) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  if (__atomic_sub_fetch(&q->refs, 1, __ATOMIC_ACQ_REL) == 0) {
    clReleaseContext(q->context);
    tcos_cl_free(q);
  }
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clGetCommandQueueInfo(cl_command_queue q, cl_command_queue_info param_name, size_t param_value_size, void *param_value,
                                                      size_t *param_value_size_ret) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_uint n = 1;
  switch (param_name) {
    case CL_QUEUE_CONTEXT: OUT_PTR(q->context);
    case CL_QUEUE_DEVICE: OUT_PTR(q->context->device);
    case CL_QUEUE_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &n, sizeof n, param_value_size_ret);
    case CL_QUEUE_PROPERTIES: OUT_BITS(q->props);
    case CL_QUEUE_SIZE: OUT_U32(0);
    default: return CL_INVALID_VALUE;
  }
}
CL_API_ENTRY cl_int CL_API_CALL clSetCommandQueueProperty(cl_command_queue q, cl_command_queue_properties properties, cl_bool enable,
                                                          cl_command_queue_properties *old_properties) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  if (old_properties) *old_properties = q->props;
  if (properties == 0) return CL_SUCCESS;
  if (properties & ~(cl_command_queue_properties)(CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE | CL_QUEUE_PROFILING_ENABLE)) return CL_INVALID_VALUE;
  if (properties & CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE) return CL_INVALID_QUEUE_PROPERTIES;
  if (enable) q->props |= properties;
  else q->props &= ~properties;
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clFlush(cl_command_queue q) { return q ? CL_SUCCESS : CL_INVALID_COMMAND_QUEUE; }
CL_API_ENTRY cl_int CL_API_CALL clFinish(cl_command_queue q) { return q ? CL_SUCCESS : CL_INVALID_COMMAND_QUEUE; }

/* ---- image format helpers ------------------------------------------------------------------------------------------------ */
static const cl_uint cl_img_orders[] = {CL_RGBA, CL_BGRA, CL_R, CL_RG, CL_RA, CL_A};
static const cl_uint cl_img_types[] = {CL_UNORM_INT8, CL_UNORM_INT16, CL_SNORM_INT8, CL_SNORM_INT16, CL_HALF_FLOAT, CL_FLOAT,
                                        CL_SIGNED_INT8, CL_SIGNED_INT16, CL_SIGNED_INT32, CL_UNSIGNED_INT8, CL_UNSIGNED_INT16, CL_UNSIGNED_INT32};
#define CL_IMG_ORDER_COUNT ((cl_uint)(sizeof cl_img_orders / sizeof cl_img_orders[0]))
#define CL_IMG_TYPE_COUNT ((cl_uint)(sizeof cl_img_types / sizeof cl_img_types[0]))

static int img_format_params(cl_uint order, cl_uint type, int *comp_bytes, int *is_float, int *is_signed, int *nchan) {
  int cb = 0, isf = 0, sgn = 0, nc = 0;
  switch (order) {
    case CL_RGBA: case CL_BGRA: nc = 4; break;
    case CL_R: case CL_A: nc = 1; break;
    case CL_RG: case CL_RA: nc = 2; break;
    default: return 0;
  }
  switch (type) {
    case CL_UNORM_INT8: cb = 1; isf = 1; break;
    case CL_UNORM_INT16: cb = 2; isf = 1; break;
    case CL_SNORM_INT8: cb = 1; isf = 1; sgn = 1; break;
    case CL_SNORM_INT16: cb = 2; isf = 1; sgn = 1; break;
    case CL_HALF_FLOAT: cb = 2; isf = 1; sgn = 1; break;
    case CL_FLOAT: cb = 4; isf = 1; sgn = 1; break;
    case CL_SIGNED_INT8: cb = 1; sgn = 1; break;
    case CL_SIGNED_INT16: cb = 2; sgn = 1; break;
    case CL_SIGNED_INT32: cb = 4; sgn = 1; break;
    case CL_UNSIGNED_INT8: cb = 1; break;
    case CL_UNSIGNED_INT16: cb = 2; break;
    case CL_UNSIGNED_INT32: cb = 4; break;
    default: return 0;
  }
  if (comp_bytes) *comp_bytes = cb;
  if (is_float) *is_float = isf;
  if (is_signed) *is_signed = sgn;
  if (nchan) *nchan = nc;
  return 1;
}
static int img_format_valid(cl_uint order, cl_uint type) { return img_format_params(order, type, 0, 0, 0, 0); }
static cl_uint img_f32_bits(float f) { cl_uint u; cl_copy(&u, &f, 4); return u; }
static float img_bits_f32(cl_uint u) { float f; cl_copy(&f, &u, 4); return f; }
static cl_uint img_rd_le(const unsigned char *p, int n) {
  cl_uint v = 0;
  for (int i = 0; i < n; ++i) v |= (cl_uint)p[i] << (8 * i);
  return v;
}
static void img_wr_le(unsigned char *p, int n, cl_uint v) {
  for (int i = 0; i < n; ++i) p[i] = (unsigned char)(v >> (8 * i));
}
static cl_uint img_sign_ext(cl_uint v, int n) {
  int sh = 32 - n * 8;
  return (cl_uint)((cl_int)(v << sh) >> sh);
}
static float img_half_to_float(cl_ushort h) {
  cl_uint sign = (cl_uint)(h & 0x8000u) << 16;
  cl_uint exp = (h >> 10) & 0x1Fu;
  cl_uint mant = h & 0x3FFu;
  cl_uint bits;
  if (exp == 0) {
    if (mant == 0) bits = sign;
    else {
      int e = -14;
      while (!(mant & 0x400u)) { mant <<= 1; --e; }
      mant &= 0x3FFu;
      bits = sign | ((cl_uint)(e + 127) << 23) | (mant << 13);
    }
  } else if (exp == 31) bits = sign | 0x7F800000u | (mant << 13);
  else bits = sign | ((exp + 112u) << 23) | (mant << 13);
  return img_bits_f32(bits);
}
static cl_ushort img_float_to_half(float f) {
  cl_uint u = img_f32_bits(f);
  cl_uint sign = (u >> 16) & 0x8000u;
  int exp = (int)((u >> 23) & 0xFFu) - 127;
  cl_uint mant = u & 0x7FFFFFu;
  if (exp == 128) return (cl_ushort)(sign | 0x7C00u | (mant ? 0x200u : 0u));
  if (exp > 15) return (cl_ushort)(sign | 0x7C00u);
  if (exp < -14) {
    if (exp < -24) return (cl_ushort)sign;
    mant |= 0x800000u;
    int shift = (-14 - exp) + 13;
    return (cl_ushort)(sign | (mant >> shift));
  }
  return (cl_ushort)(sign | ((cl_uint)(exp + 15) << 10) | (mant >> 13));
}
static float img_clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float img_clamp1(float v) { return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v; }

/* Decode one host pixel in the image's format into four canonical RGBA 32-bit words (float bits for float formats, integer values otherwise). */
static void img_decode_pixel(cl_mem m, const unsigned char *src, cl_uint out[4]) {
  int cb = 4, isf = 0, sgn = 0, nc = 1;
  img_format_params(m->fmt.image_channel_order, m->fmt.image_channel_data_type, &cb, &isf, &sgn, &nc);
  if (isf) {
    float s[4] = {0, 0, 0, 0};
    for (int i = 0; i < nc; ++i) {
      const unsigned char *p = src + i * cb;
      if (m->fmt.image_channel_data_type == CL_UNORM_INT8) s[i] = (float)img_rd_le(p, 1) / 255.0f;
      else if (m->fmt.image_channel_data_type == CL_UNORM_INT16) s[i] = (float)img_rd_le(p, 2) / 65535.0f;
      else if (m->fmt.image_channel_data_type == CL_SNORM_INT8) { int v = (cl_int)img_sign_ext(img_rd_le(p, 1), 1); s[i] = v == -128 ? -1.0f : (float)v / 127.0f; }
      else if (m->fmt.image_channel_data_type == CL_SNORM_INT16) { int v = (cl_int)img_sign_ext(img_rd_le(p, 2), 2); s[i] = v == -32768 ? -1.0f : (float)v / 32767.0f; }
      else if (m->fmt.image_channel_data_type == CL_HALF_FLOAT) s[i] = img_half_to_float((cl_ushort)img_rd_le(p, 2));
      else s[i] = img_bits_f32(img_rd_le(p, 4));
    }
    float r = 0, g = 0, b = 0, a = 1;
    if (m->fmt.image_channel_order == CL_RGBA) { r = s[0]; g = s[1]; b = s[2]; a = s[3]; }
    else if (m->fmt.image_channel_order == CL_BGRA) { b = s[0]; g = s[1]; r = s[2]; a = s[3]; }
    else if (m->fmt.image_channel_order == CL_R) { r = s[0]; }
    else if (m->fmt.image_channel_order == CL_RG) { r = s[0]; g = s[1]; }
    else if (m->fmt.image_channel_order == CL_RA) { r = s[0]; a = s[1]; }
    else if (m->fmt.image_channel_order == CL_A) { a = s[0]; }
    out[0] = img_f32_bits(r); out[1] = img_f32_bits(g); out[2] = img_f32_bits(b); out[3] = img_f32_bits(a);
  } else {
    cl_uint s[4] = {0, 0, 0, 0};
    for (int i = 0; i < nc; ++i) {
      cl_uint v = img_rd_le(src + i * cb, cb);
      if (sgn) v = img_sign_ext(v, cb);
      s[i] = v;
    }
    cl_uint r = 0, g = 0, b = 0, a = 1;
    if (m->fmt.image_channel_order == CL_RGBA) { r = s[0]; g = s[1]; b = s[2]; a = s[3]; }
    else if (m->fmt.image_channel_order == CL_BGRA) { b = s[0]; g = s[1]; r = s[2]; a = s[3]; }
    else if (m->fmt.image_channel_order == CL_R) { r = s[0]; }
    else if (m->fmt.image_channel_order == CL_RG) { r = s[0]; g = s[1]; }
    else if (m->fmt.image_channel_order == CL_RA) { r = s[0]; a = s[1]; }
    else if (m->fmt.image_channel_order == CL_A) { a = s[0]; }
    out[0] = r; out[1] = g; out[2] = b; out[3] = a;
  }
}

/* Encode four canonical RGBA 32-bit words into one host pixel in the image's format. */
static void img_encode_pixel(cl_mem m, const cl_uint in[4], unsigned char *dst) {
  int cb = 4, isf = 0, sgn = 0, nc = 1;
  img_format_params(m->fmt.image_channel_order, m->fmt.image_channel_data_type, &cb, &isf, &sgn, &nc);
  if (isf) {
    float r = img_bits_f32(in[0]), g = img_bits_f32(in[1]), b = img_bits_f32(in[2]), a = img_bits_f32(in[3]);
    float s[4] = {0, 0, 0, 0};
    if (m->fmt.image_channel_order == CL_RGBA) { s[0] = r; s[1] = g; s[2] = b; s[3] = a; }
    else if (m->fmt.image_channel_order == CL_BGRA) { s[0] = b; s[1] = g; s[2] = r; s[3] = a; }
    else if (m->fmt.image_channel_order == CL_R) { s[0] = r; }
    else if (m->fmt.image_channel_order == CL_RG) { s[0] = r; s[1] = g; }
    else if (m->fmt.image_channel_order == CL_RA) { s[0] = r; s[1] = a; }
    else if (m->fmt.image_channel_order == CL_A) { s[0] = a; }
    for (int i = 0; i < nc; ++i) {
      unsigned char *p = dst + i * cb;
      float v = s[i];
      if (m->fmt.image_channel_data_type == CL_UNORM_INT8) img_wr_le(p, 1, (cl_uint)(img_clamp01(v) * 255.0f + 0.5f));
      else if (m->fmt.image_channel_data_type == CL_UNORM_INT16) img_wr_le(p, 2, (cl_uint)(img_clamp01(v) * 65535.0f + 0.5f));
      else if (m->fmt.image_channel_data_type == CL_SNORM_INT8) { v = img_clamp1(v); img_wr_le(p, 1, (cl_uint)(int)(v >= 0 ? v * 127.0f + 0.5f : v * 127.0f - 0.5f)); }
      else if (m->fmt.image_channel_data_type == CL_SNORM_INT16) { v = img_clamp1(v); img_wr_le(p, 2, (cl_uint)(int)(v >= 0 ? v * 32767.0f + 0.5f : v * 32767.0f - 0.5f)); }
      else if (m->fmt.image_channel_data_type == CL_HALF_FLOAT) img_wr_le(p, 2, img_float_to_half(v));
      else img_wr_le(p, 4, img_f32_bits(v));
    }
  } else {
    cl_uint r = in[0], g = in[1], b = in[2], a = in[3];
    cl_uint s[4] = {0, 0, 0, 0};
    if (m->fmt.image_channel_order == CL_RGBA) { s[0] = r; s[1] = g; s[2] = b; s[3] = a; }
    else if (m->fmt.image_channel_order == CL_BGRA) { s[0] = b; s[1] = g; s[2] = r; s[3] = a; }
    else if (m->fmt.image_channel_order == CL_R) { s[0] = r; }
    else if (m->fmt.image_channel_order == CL_RG) { s[0] = r; s[1] = g; }
    else if (m->fmt.image_channel_order == CL_RA) { s[0] = r; s[1] = a; }
    else if (m->fmt.image_channel_order == CL_A) { s[0] = a; }
    for (int i = 0; i < nc; ++i) img_wr_le(dst + i * cb, cb, s[i]);
  }
}
static size_t img_bpp(const cl_mem m) {
  int cb = 0, nc = 0;
  img_format_params(m->fmt.image_channel_order, m->fmt.image_channel_data_type, &cb, 0, 0, &nc);
  return (size_t)cb * (size_t)nc;
}
static int img_is_image(const cl_mem m) {
  return m && (m->type == CL_MEM_OBJECT_IMAGE1D || m->type == CL_MEM_OBJECT_IMAGE1D_ARRAY || m->type == CL_MEM_OBJECT_IMAGE2D ||
               m->type == CL_MEM_OBJECT_IMAGE2D_ARRAY || m->type == CL_MEM_OBJECT_IMAGE3D);
}
static int img_type_supported(cl_mem_object_type t) {
  return t == CL_MEM_OBJECT_IMAGE1D || t == CL_MEM_OBJECT_IMAGE1D_ARRAY || t == CL_MEM_OBJECT_IMAGE2D ||
         t == CL_MEM_OBJECT_IMAGE2D_ARRAY || t == CL_MEM_OBJECT_IMAGE3D;
}
static int img_is_array(const cl_mem m) { return m && (m->type == CL_MEM_OBJECT_IMAGE1D_ARRAY || m->type == CL_MEM_OBJECT_IMAGE2D_ARRAY); }
typedef struct ClImgView {
  cl_mem img;
  cl_uint mip;
  size_t x, y, z, layer;
  size_t w, h, slices;
} ClImgView;
static void img_mip_dims(const cl_mem m, cl_uint mip, size_t *w, size_t *h, size_t *d) {
  size_t mw = m->img_w, mh = m->img_h, md = m->img_d;
  for (cl_uint i = 0; i < mip; ++i) {
    if (mw > 1) mw >>= 1;
    if (mh > 1) mh >>= 1;
    if (md > 1) md >>= 1;
  }
  if (w) *w = mw;
  if (h) *h = mh;
  if (d) *d = md;
}
static cl_uint img_mip_offset_word(const cl_mem m, cl_uint mip) {
  if (!m->host || mip >= m->img_nmips || mip >= CL_IMG_MAX_MIPS) return 0;
  return img_rd_le(m->host + (size_t)mip * 4, 4);
}
static void img_canon_put(cl_mem m, cl_uint mip, size_t layer, size_t x, size_t y, size_t z, const cl_uint px[4]) {
  size_t mw, mh, md;
  img_mip_dims(m, mip, &mw, &mh, &md);
  size_t off = (size_t)img_mip_offset_word(m, mip) + ((((layer * md) + z) * mh + y) * mw + x) * 16;
  cl_copy(m->host + off, px, 16);
}
static void img_canon_get(cl_mem m, cl_uint mip, size_t layer, size_t x, size_t y, size_t z, cl_uint px[4]) {
  size_t mw, mh, md;
  img_mip_dims(m, mip, &mw, &mh, &md);
  size_t off = (size_t)img_mip_offset_word(m, mip) + ((((layer * md) + z) * mh + y) * mw + x) * 16;
  cl_copy(px, m->host + off, 16);
}
static cl_int img_view_parse(cl_mem m, const size_t *origin, const size_t *region, ClImgView *v) {
  if (!img_is_image(m) || !origin || !region || !v) return CL_INVALID_VALUE;
  int is_array = img_is_array(m);
  int is_mip = m->img_nmips > 1;
  cl_uint mip = 0;
  size_t x = 0, y = 0, z = 0, layer = 0, w = 0, h = 1, slices = 1;
  switch (m->type) {
    case CL_MEM_OBJECT_IMAGE1D:
      if (is_mip) {
        mip = (cl_uint)origin[1];
        if (origin[1] > 0xffffffffu || origin[2] != 0) return CL_INVALID_VALUE;
      } else if (origin[1] != 0 || origin[2] != 0) return CL_INVALID_VALUE;
      if (region[1] != 1 || region[2] != 1) return CL_INVALID_VALUE;
      x = origin[0]; w = region[0]; y = 0; h = 1; z = 0; slices = 1;
      break;
    case CL_MEM_OBJECT_IMAGE1D_ARRAY:
      if (is_mip) {
        mip = (cl_uint)origin[2];
        if (origin[2] > 0xffffffffu) return CL_INVALID_VALUE;
      } else if (origin[2] != 0) return CL_INVALID_VALUE;
      if (region[2] != 1) return CL_INVALID_VALUE;
      x = origin[0]; layer = origin[1]; w = region[0]; h = 1; z = 0; slices = region[1];
      break;
    case CL_MEM_OBJECT_IMAGE2D:
      if (is_mip) {
        mip = (cl_uint)origin[2];
        if (origin[2] > 0xffffffffu) return CL_INVALID_VALUE;
      } else if (origin[2] != 0) return CL_INVALID_VALUE;
      if (region[2] != 1) return CL_INVALID_VALUE;
      x = origin[0]; y = origin[1]; w = region[0]; h = region[1]; z = 0; slices = 1;
      break;
    case CL_MEM_OBJECT_IMAGE2D_ARRAY:
      if (is_mip) {
        if (origin[3] > 0xffffffffu) return CL_INVALID_VALUE;
        mip = (cl_uint)origin[3];
      }
      x = origin[0]; y = origin[1]; layer = origin[2]; w = region[0]; h = region[1]; z = 0; slices = region[2];
      break;
    case CL_MEM_OBJECT_IMAGE3D:
      if (is_mip) {
        if (origin[3] > 0xffffffffu) return CL_INVALID_VALUE;
        mip = (cl_uint)origin[3];
      }
      x = origin[0]; y = origin[1]; z = origin[2]; w = region[0]; h = region[1]; slices = region[2];
      break;
    default: return CL_INVALID_MEM_OBJECT;
  }
  if (w == 0 || h == 0 || slices == 0 || region[0] == 0 || region[1] == 0 || region[2] == 0) return CL_INVALID_VALUE;
  if (mip >= m->img_nmips) return CL_INVALID_MIP_LEVEL;
  size_t mw, mh, md;
  img_mip_dims(m, mip, &mw, &mh, &md);
  if (x > mw || w > mw - x) return CL_INVALID_VALUE;
  if (y > mh || h > mh - y) return CL_INVALID_VALUE;
  if (is_array) {
    if (layer > m->img_layers || slices > m->img_layers - layer) return CL_INVALID_VALUE;
  } else {
    if (z > md || slices > md - z) return CL_INVALID_VALUE;
  }
  v->img = m;
  v->mip = mip;
  v->x = x; v->y = y; v->z = z; v->layer = layer;
  v->w = w; v->h = h; v->slices = slices;
  return CL_SUCCESS;
}
static int img_views_overlap(const ClImgView *a, const ClImgView *b) {
  if (a->img != b->img || a->mip != b->mip) return 0;
  int arr = img_is_array(a->img);
  size_t sa = arr ? a->layer : a->z, sb = arr ? b->layer : b->z;
  if (sa >= sb + b->slices || sb >= sa + a->slices) return 0;
  if (a->x >= b->x + b->w || b->x >= a->x + a->w) return 0;
  if (a->y >= b->y + b->h || b->y >= a->y + a->h) return 0;
  return 1;
}
/* Copy host pixels (in the image's format layout) to canonical texels. */
static void img_host_to_canon(cl_mem m, const ClImgView *v, const unsigned char *src, size_t row_pitch, size_t slice_pitch) {
  size_t bpp = img_bpp(m);
  int arr = img_is_array(m), is3d = m->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < v->slices; ++s)
    for (size_t y = 0; y < v->h; ++y)
      for (size_t x = 0; x < v->w; ++x) {
        cl_uint px[4];
        img_decode_pixel(m, src + s * slice_pitch + y * row_pitch + x * bpp, px);
        img_canon_put(m, v->mip, arr ? v->layer + s : 0, v->x + x, v->y + y, is3d ? v->z + s : 0, px);
      }
}
static void img_canon_to_host(cl_mem m, const ClImgView *v, unsigned char *dst, size_t row_pitch, size_t slice_pitch) {
  size_t bpp = img_bpp(m);
  int arr = img_is_array(m), is3d = m->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < v->slices; ++s)
    for (size_t y = 0; y < v->h; ++y)
      for (size_t x = 0; x < v->w; ++x) {
        cl_uint px[4];
        img_canon_get(m, v->mip, arr ? v->layer + s : 0, v->x + x, v->y + y, is3d ? v->z + s : 0, px);
        img_encode_pixel(m, px, dst + s * slice_pitch + y * row_pitch + x * bpp);
      }
}

/* ---- memory objects ------------------------------------------------------------------------------------------------------ */
static void mem_release_internal(cl_mem m);

static cl_mem mem_create(cl_context context, cl_mem_flags flags, size_t size, void *host_ptr, cl_int *err, cl_mem parent, size_t offset) {
  if (!context) { if (err) *err = CL_INVALID_CONTEXT; return NULL; }
  if (flags & ~(cl_mem_flags)(CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY | CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR |
                              CL_MEM_COPY_HOST_PTR | CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) {
    if (err) *err = CL_INVALID_VALUE;
    return NULL;
  }
  if ((flags & CL_MEM_USE_HOST_PTR) && (flags & (CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR))) {
    if (err) *err = CL_INVALID_VALUE;
    return NULL;
  }
  if ((flags & CL_MEM_COPY_HOST_PTR) && !host_ptr) {
    if (err) *err = CL_INVALID_HOST_PTR;
    return NULL;
  }
  if (size == 0) { if (err) *err = CL_INVALID_BUFFER_SIZE; return NULL; }
  cl_mem m = (cl_mem)cl_alloc_zero(sizeof(struct _cl_mem));
  if (!m) { if (err) *err = CL_OUT_OF_HOST_MEMORY; return NULL; }
  m->refs = 1;
  m->context = context;
  m->flags = flags;
  m->type = CL_MEM_OBJECT_BUFFER;
  m->size = size;
  __atomic_add_fetch(&context->refs, 1, __ATOMIC_RELAXED);
  if (parent) {
    m->parent = parent;
    m->offset = offset;
    m->buffer = parent->buffer;
    m->host = parent->host + offset;
    __atomic_add_fetch(&parent->refs, 1, __ATOMIC_RELAXED);
  } else {
    if (!vk_ensure()) {
      if (err) *err = CL_DEVICE_NOT_AVAILABLE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    VkDeviceSize vk_size = size < 4 ? 4 : size;
    VkBufferCreateInfo bi;
    cl_zero(&bi, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = vk_size;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (g_vk.CreateBuffer(g_vk.device, &bi, NULL, &m->buffer) != VK_SUCCESS) {
      if (err) *err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    VkMemoryRequirements req;
    g_vk.GetBufferMemoryRequirements(g_vk.device, m->buffer, &req);
    uint32_t mt = vk_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == 0xffffffffu) {
      g_vk.DestroyBuffer(g_vk.device, m->buffer, NULL);
      if (err) *err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    VkMemoryAllocateInfo ma;
    cl_zero(&ma, sizeof ma);
    ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ma.allocationSize = req.size;
    ma.memoryTypeIndex = mt;
    if (g_vk.AllocateMemory(g_vk.device, &ma, NULL, &m->memory) != VK_SUCCESS) {
      g_vk.DestroyBuffer(g_vk.device, m->buffer, NULL);
      if (err) *err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    if (g_vk.BindBufferMemory(g_vk.device, m->buffer, m->memory, 0) != VK_SUCCESS) {
      g_vk.FreeMemory(g_vk.device, m->memory, NULL);
      g_vk.DestroyBuffer(g_vk.device, m->buffer, NULL);
      if (err) *err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    void *map = NULL;
    if (g_vk.MapMemory(g_vk.device, m->memory, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS || !map) {
      g_vk.FreeMemory(g_vk.device, m->memory, NULL);
      g_vk.DestroyBuffer(g_vk.device, m->buffer, NULL);
      if (err) *err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
      clReleaseContext(context);
      tcos_cl_free(m);
      return NULL;
    }
    m->host = (unsigned char *)map;
    if ((flags & (CL_MEM_COPY_HOST_PTR | CL_MEM_USE_HOST_PTR)) && host_ptr) cl_copy(m->host, host_ptr, size);
  }
  if (err) *err = CL_SUCCESS;
  return m;
}

CL_API_ENTRY cl_mem CL_API_CALL clCreateBuffer(cl_context context, cl_mem_flags flags, size_t size, void *host_ptr, cl_int *errcode_ret) {
  return mem_create(context, flags, size, host_ptr, errcode_ret, NULL, 0);
}

CL_API_ENTRY cl_mem CL_API_CALL clCreateSubBuffer(cl_mem buffer, cl_mem_flags flags, cl_buffer_create_type buffer_create_type,
                                                  const void *buffer_create_info, cl_int *errcode_ret) {
  if (!buffer || buffer->type != CL_MEM_OBJECT_BUFFER || buffer->parent) {
    if (errcode_ret) *errcode_ret = CL_INVALID_MEM_OBJECT;
    return NULL;
  }
  if (buffer_create_type != CL_BUFFER_CREATE_TYPE_REGION || !buffer_create_info) {
    if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
    return NULL;
  }
  const cl_buffer_region *reg = (const cl_buffer_region *)buffer_create_info;
  if (reg->size == 0 || reg->origin > buffer->size || reg->size > buffer->size - reg->origin) {
    if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
    return NULL;
  }
  size_t align = (size_t)(g_vk.min_storage_align ? g_vk.min_storage_align : 16);
  if (align < 16) align = 16;
  if (reg->origin % align) {
    if (errcode_ret) *errcode_ret = CL_MISALIGNED_SUB_BUFFER_OFFSET;
    return NULL;
  }
  cl_mem_flags f = flags ? (flags | (buffer->flags & (CL_MEM_READ_ONLY | CL_MEM_WRITE_ONLY))) : buffer->flags;
  f &= ~(cl_mem_flags)(CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR);
  return mem_create(buffer->context, f, reg->size, NULL, errcode_ret, buffer, reg->origin);
}

static void mem_release_internal(cl_mem m) {
  if (__atomic_sub_fetch(&m->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
  ClMemDestructor *d = m->destructors;
  while (d) {
    ClMemDestructor *next = d->next;
    if (d->fn) d->fn(m, d->user);
    tcos_cl_free(d);
    d = next;
  }
  for (int i = 0; i < m->img_nmaps && i < CL_IMG_MAPS; ++i)
    if (m->img_maps[i].ptr) tcos_cl_free(m->img_maps[i].ptr);
  if (m->parent) {
    mem_release_internal(m->parent);
  } else if (m->buffer) {
    if (g_vk.ready && m->memory) {
      g_vk.UnmapMemory(g_vk.device, m->memory);
      g_vk.DestroyBuffer(g_vk.device, m->buffer, NULL);
      g_vk.FreeMemory(g_vk.device, m->memory, NULL);
    }
  }
  clReleaseContext(m->context);
  tcos_cl_free(m);
}

CL_API_ENTRY cl_int CL_API_CALL clRetainMemObject(cl_mem memobj) {
  if (!memobj) return CL_INVALID_MEM_OBJECT;
  __atomic_add_fetch(&memobj->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseMemObject(cl_mem memobj) {
  if (!memobj) return CL_INVALID_MEM_OBJECT;
  mem_release_internal(memobj);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clGetSupportedImageFormats(cl_context context, cl_mem_flags flags, cl_mem_object_type image_type, cl_uint num_entries,
                                                            cl_image_format *image_formats, cl_uint *num_image_formats) {
  if (!context) return CL_INVALID_CONTEXT;
  if (flags & ~(cl_mem_flags)(CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY | CL_MEM_ALLOC_HOST_PTR | CL_MEM_USE_HOST_PTR |
                              CL_MEM_COPY_HOST_PTR | CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_VALUE;
  if (!img_type_supported(image_type)) {
    if (num_image_formats) *num_image_formats = 0;
    return CL_INVALID_VALUE;
  }
  cl_uint total = CL_IMG_ORDER_COUNT * CL_IMG_TYPE_COUNT;
  if (!image_formats) {
    if (num_image_formats) *num_image_formats = total;
    return CL_SUCCESS;
  }
  if (num_entries == 0) { if (num_image_formats) *num_image_formats = 0; return CL_SUCCESS; }
  cl_uint n = 0;
  for (cl_uint o = 0; o < CL_IMG_ORDER_COUNT && n < num_entries; ++o)
    for (cl_uint t = 0; t < CL_IMG_TYPE_COUNT && n < num_entries; ++t) {
      image_formats[n].image_channel_order = cl_img_orders[o];
      image_formats[n].image_channel_data_type = cl_img_types[t];
      ++n;
    }
  if (num_image_formats) *num_image_formats = n;
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clGetMemObjectInfo(cl_mem memobj, cl_mem_info param_name, size_t param_value_size, void *param_value,
                                                   size_t *param_value_size_ret) {
  if (!memobj) return CL_INVALID_MEM_OBJECT;
  cl_uint n = 1;
  switch (param_name) {
    case CL_MEM_TYPE: OUT_U32(memobj->type);
    case CL_MEM_FLAGS: OUT_BITS(memobj->flags);
    case CL_MEM_SIZE: OUT_SZ(memobj->size);
    case CL_MEM_HOST_PTR: OUT_PTR(memobj->host);
    case CL_MEM_MAP_COUNT: return cl_out(param_value, param_value_size, &memobj->map_count, sizeof memobj->map_count, param_value_size_ret);
    case CL_MEM_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &n, sizeof n, param_value_size_ret);
    case CL_MEM_CONTEXT: OUT_PTR(memobj->context);
    case CL_MEM_ASSOCIATED_MEMOBJECT: OUT_PTR(memobj->parent);
    case CL_MEM_OFFSET: OUT_SZ(memobj->offset);
    case CL_MEM_USES_SVM_POINTER: OUT_BOOL(0);
    default: return CL_INVALID_VALUE;
  }
}
CL_API_ENTRY cl_int CL_API_CALL clGetImageInfo(cl_mem image, cl_image_info param_name, size_t param_value_size, void *param_value,
                                               size_t *param_value_size_ret) {
  if (!img_is_image(image)) return CL_INVALID_MEM_OBJECT;
  switch (param_name) {
    case CL_IMAGE_FORMAT: return cl_out(param_value, param_value_size, &image->fmt, sizeof image->fmt, param_value_size_ret);
    case CL_IMAGE_ELEMENT_SIZE: OUT_SZ(img_bpp(image));
    case CL_IMAGE_ROW_PITCH: OUT_SZ(image->img_row_pitch);
    case CL_IMAGE_SLICE_PITCH:
      OUT_SZ((image->type == CL_MEM_OBJECT_IMAGE3D || image->type == CL_MEM_OBJECT_IMAGE2D_ARRAY || image->type == CL_MEM_OBJECT_IMAGE1D_ARRAY) ? image->img_slice_pitch : 0);
    case CL_IMAGE_WIDTH: OUT_SZ(image->img_w);
    case CL_IMAGE_HEIGHT: OUT_SZ((image->type == CL_MEM_OBJECT_IMAGE1D || image->type == CL_MEM_OBJECT_IMAGE1D_ARRAY) ? 0 : image->img_h);
    case CL_IMAGE_DEPTH: OUT_SZ(image->type == CL_MEM_OBJECT_IMAGE3D ? image->img_d : 0);
    case CL_IMAGE_ARRAY_SIZE: OUT_SZ(image->img_array_size);
    case CL_IMAGE_BUFFER: OUT_PTR(NULL);
    case CL_IMAGE_NUM_MIP_LEVELS: OUT_U32(image->img_mip_levels);
    case CL_IMAGE_NUM_SAMPLES: OUT_U32(0);
    default: return CL_INVALID_VALUE;
  }
}
CL_API_ENTRY cl_int CL_API_CALL clSetMemObjectDestructorCallback(cl_mem memobj, void (CL_CALLBACK *pfn_notify)(cl_mem, void *), void *user_data) {
  if (!memobj || !pfn_notify) return CL_INVALID_VALUE;
  ClMemDestructor *d = (ClMemDestructor *)tcos_cl_alloc(sizeof(ClMemDestructor));
  if (!d) return CL_OUT_OF_HOST_MEMORY;
  d->fn = pfn_notify;
  d->user = user_data;
  d->next = memobj->destructors;
  memobj->destructors = d;
  return CL_SUCCESS;
}

/* ---- samplers ------------------------------------------------------------------------------------------------------------ */
CL_API_ENTRY cl_sampler CL_API_CALL clCreateSampler(cl_context context, cl_bool normalized_coords, cl_addressing_mode addressing_mode, cl_filter_mode filter_mode,
                                                    cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  if (normalized_coords != CL_TRUE && normalized_coords != CL_FALSE) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  if (addressing_mode != CL_ADDRESS_NONE && addressing_mode != CL_ADDRESS_CLAMP_TO_EDGE && addressing_mode != CL_ADDRESS_CLAMP &&
      addressing_mode != CL_ADDRESS_REPEAT && addressing_mode != CL_ADDRESS_MIRRORED_REPEAT) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  if (filter_mode != CL_FILTER_NEAREST && filter_mode != CL_FILTER_LINEAR) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  if (normalized_coords == CL_FALSE && filter_mode == CL_FILTER_LINEAR) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  if (normalized_coords == CL_TRUE && addressing_mode == CL_ADDRESS_NONE) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  cl_sampler s = (cl_sampler)cl_alloc_zero(sizeof(struct _cl_sampler));
  if (!s) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  s->refs = 1;
  s->context = context;
  s->normalized_coords = normalized_coords;
  s->addressing_mode = addressing_mode;
  s->filter_mode = filter_mode;
  __atomic_add_fetch(&context->refs, 1, __ATOMIC_RELAXED);
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return s;
}
CL_API_ENTRY cl_int CL_API_CALL clRetainSampler(cl_sampler sampler) {
  if (!sampler) return CL_INVALID_SAMPLER;
  __atomic_add_fetch(&sampler->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseSampler(cl_sampler sampler) {
  if (!sampler) return CL_INVALID_SAMPLER;
  if (__atomic_sub_fetch(&sampler->refs, 1, __ATOMIC_ACQ_REL) == 0) {
    clReleaseContext(sampler->context);
    tcos_cl_free(sampler);
  }
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clGetSamplerInfo(cl_sampler sampler, cl_sampler_info param_name, size_t param_value_size, void *param_value,
                                                 size_t *param_value_size_ret) {
  if (!sampler) return CL_INVALID_SAMPLER;
  switch (param_name) {
    case CL_SAMPLER_REFERENCE_COUNT: { cl_uint rc = (cl_uint)sampler->refs; return cl_out(param_value, param_value_size, &rc, sizeof rc, param_value_size_ret); }
    case CL_SAMPLER_CONTEXT: OUT_PTR(sampler->context);
    case CL_SAMPLER_NORMALIZED_COORDS: return cl_out(param_value, param_value_size, &sampler->normalized_coords, sizeof sampler->normalized_coords, param_value_size_ret);
    case CL_SAMPLER_ADDRESSING_MODE: OUT_U32(sampler->addressing_mode);
    case CL_SAMPLER_FILTER_MODE: OUT_U32(sampler->filter_mode);
    case CL_SAMPLER_MIP_FILTER_MODE: OUT_U32(CL_FILTER_NEAREST);
    case CL_SAMPLER_LOD_MIN: OUT_U32(0);
    case CL_SAMPLER_LOD_MAX: OUT_U32(0);
    default: return CL_INVALID_VALUE;
  }
}

/* ---- programs ------------------------------------------------------------------------------------------------------------ */
static void *clc_alloc_cb(void *user, size_t n) { (void)user; return tcos_cl_alloc(n); }
static void clc_free_cb(void *user, void *p) { (void)user; tcos_cl_free(p); }

CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithSource(cl_context context, cl_uint count, const char **strings, const size_t *lengths,
                                                              cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  if (count == 0 || !strings) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  size_t total = 0;
  for (cl_uint i = 0; i < count; ++i) {
    if (!strings[i]) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
    total += lengths ? lengths[i] : cl_strlen(strings[i]);
  }
  cl_program p = (cl_program)cl_alloc_zero(sizeof(struct _cl_program));
  if (!p) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  p->source = (char *)tcos_cl_alloc(total + 1);
  if (!p->source) { tcos_cl_free(p); if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  size_t at = 0;
  for (cl_uint i = 0; i < count; ++i) {
    size_t n = lengths ? lengths[i] : cl_strlen(strings[i]);
    cl_copy(p->source + at, strings[i], n);
    at += n;
  }
  p->source[total] = 0;
  p->source_len = total;
  p->refs = 1;
  p->context = context;
  p->build_status = CL_BUILD_NONE;
  __atomic_add_fetch(&context->refs, 1, __ATOMIC_RELAXED);
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return p;
}

CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithBinary(cl_context context, cl_uint num_devices, const cl_device_id *device_list, const size_t *lengths,
                                                               const unsigned char **binaries, cl_int *binary_status, cl_int *errcode_ret) {
  (void)num_devices; (void)device_list; (void)lengths; (void)binaries;
  if (binary_status) binary_status[0] = CL_INVALID_BINARY;
  if (errcode_ret) *errcode_ret = context ? CL_INVALID_BINARY : CL_INVALID_CONTEXT;
  return NULL;
}
CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithIL(cl_context context, const void *il, size_t length, cl_int *errcode_ret) {
  (void)il; (void)length;
  if (errcode_ret) *errcode_ret = context ? CL_INVALID_OPERATION : CL_INVALID_CONTEXT;
  return NULL;
}
CL_API_ENTRY cl_program CL_API_CALL clCreateProgramWithBuiltInKernels(cl_context context, cl_uint num_devices, const cl_device_id *device_list,
                                                                      const char *kernel_names, cl_int *errcode_ret) {
  (void)num_devices; (void)device_list; (void)kernel_names;
  if (errcode_ret) *errcode_ret = context ? CL_INVALID_VALUE : CL_INVALID_CONTEXT;
  return NULL;
}

CL_API_ENTRY cl_int CL_API_CALL clRetainProgram(cl_program p) {
  if (!p) return CL_INVALID_PROGRAM;
  __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseProgram(cl_program p) {
  if (!p) return CL_INVALID_PROGRAM;
  if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) == 0) {
    if (p->compiled) clc_free(p->compiled);
    if (p->source) tcos_cl_free(p->source);
    if (p->options) tcos_cl_free(p->options);
    if (p->log) tcos_cl_free(p->log);
    clReleaseContext(p->context);
    tcos_cl_free(p);
  }
  return CL_SUCCESS;
}

static cl_int program_build(cl_program p, const char *options) {
  if (p->from_il) {
    p->build_status = CL_BUILD_ERROR;
    return CL_INVALID_BINARY;
  }
  if (!p->source) return CL_INVALID_PROGRAM;
  if (p->options) { tcos_cl_free(p->options); p->options = NULL; }
  if (options && options[0]) {
    size_t n = cl_strlen(options);
    p->options = (char *)tcos_cl_alloc(n + 1);
    if (p->options) { cl_copy(p->options, options, n + 1); }
  }
  if (p->log) { tcos_cl_free(p->log); p->log = NULL; p->log_len = 0; }
  if (p->compiled) { clc_free(p->compiled); p->compiled = NULL; }
  ClcAllocator alloc;
  alloc.alloc = clc_alloc_cb;
  alloc.free = clc_free_cb;
  alloc.user = NULL;
  ClcProgram *compiled = NULL;
  int rc = clc_compile(&alloc, p->source, p->source_len, p->options ? p->options : "", &compiled);
  if (!compiled) {
    p->build_status = CL_BUILD_ERROR;
    const char *msg = "error: out of memory\n";
    p->log = (char *)tcos_cl_alloc(cl_strlen(msg) + 1);
    if (p->log) { cl_copy(p->log, msg, cl_strlen(msg) + 1); p->log_len = cl_strlen(msg); }
    return CL_BUILD_PROGRAM_FAILURE;
  }
  if (compiled->log && compiled->log_len) {
    p->log = (char *)tcos_cl_alloc(compiled->log_len + 1);
    if (p->log) {
      cl_copy(p->log, compiled->log, compiled->log_len);
      p->log[compiled->log_len] = 0;
      p->log_len = compiled->log_len;
    }
  }
  if (rc != 0 || compiled->failed) {
    p->build_status = CL_BUILD_ERROR;
    clc_free(compiled);
    return CL_BUILD_PROGRAM_FAILURE;
  }
  p->compiled = compiled;
  p->built = 1;
  p->build_status = CL_BUILD_SUCCESS;
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clBuildProgram(cl_program p, cl_uint num_devices, const cl_device_id *device_list, const char *options,
                                               void (CL_CALLBACK *pfn_notify)(cl_program, void *), void *user_data) {
  if (!p) return CL_INVALID_PROGRAM;
  if (num_devices > 0) {
    if (!device_list) return CL_INVALID_VALUE;
    for (cl_uint i = 0; i < num_devices; ++i)
      if (!device_list[i] || device_list[i] != p->context->device) return CL_INVALID_DEVICE;
  }
  cl_int rc = program_build(p, options);
  if (pfn_notify) pfn_notify(p, user_data);
  return rc;
}
CL_API_ENTRY cl_int CL_API_CALL clCompileProgram(cl_program p, cl_uint num_devices, const cl_device_id *device_list, const char *options,
                                                 cl_uint num_input_headers, const cl_program *input_headers, const char **header_include_names,
                                                 void (CL_CALLBACK *pfn_notify)(cl_program, void *), void *user_data) {
  (void)num_input_headers; (void)input_headers; (void)header_include_names;
  cl_int rc = clBuildProgram(p, num_devices, device_list, options, NULL, NULL);
  if (pfn_notify) pfn_notify(p, user_data);
  return rc;
}
CL_API_ENTRY cl_program CL_API_CALL clLinkProgram(cl_context context, cl_uint num_devices, const cl_device_id *device_list, const char *options,
                                                  cl_uint num_input_programs, const cl_program *input_programs,
                                                  void (CL_CALLBACK *pfn_notify)(cl_program, void *), void *user_data, cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  if (num_devices > 0) {
    if (!device_list) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
    for (cl_uint i = 0; i < num_devices; ++i)
      if (!device_list[i] || device_list[i] != context->device) { if (errcode_ret) *errcode_ret = CL_INVALID_DEVICE; return NULL; }
  }
  if (num_input_programs == 0 || !input_programs) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  cl_program first = input_programs[0];
  if (!first || first->context != context || !first->source) { if (errcode_ret) *errcode_ret = CL_INVALID_PROGRAM; return NULL; }
  cl_program p = clCreateProgramWithSource(context, 1, (const char **)&first->source, &first->source_len, errcode_ret);
  if (!p) return NULL;
  cl_int rc = program_build(p, options ? options : (first->options ? first->options : ""));
  if (rc != CL_SUCCESS) {
    if (pfn_notify) pfn_notify(p, user_data);
    if (errcode_ret) *errcode_ret = rc;
    clReleaseProgram(p);
    return NULL;
  }
  if (pfn_notify) pfn_notify(p, user_data);
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return p;
}
CL_API_ENTRY cl_int CL_API_CALL clUnloadPlatformCompiler(cl_platform_id platform) {
  return (!platform || platform == g_platform) ? CL_SUCCESS : CL_INVALID_PLATFORM;
}
CL_API_ENTRY cl_int CL_API_CALL clUnloadCompiler(void) { return CL_SUCCESS; }

CL_API_ENTRY cl_int CL_API_CALL clGetProgramInfo(cl_program p, cl_program_info param_name, size_t param_value_size, void *param_value,
                                                 size_t *param_value_size_ret) {
  if (!p) return CL_INVALID_PROGRAM;
  cl_uint one = 1, zero = 0;
  switch (param_name) {
    case CL_PROGRAM_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &p->refs, sizeof p->refs, param_value_size_ret);
    case CL_PROGRAM_CONTEXT: OUT_PTR(p->context);
    case CL_PROGRAM_NUM_DEVICES: return cl_out(param_value, param_value_size, &one, sizeof one, param_value_size_ret);
    case CL_PROGRAM_DEVICES: return cl_out(param_value, param_value_size, &p->context->device, sizeof p->context->device, param_value_size_ret);
    case CL_PROGRAM_SOURCE: return cl_out_str(param_value, param_value_size, p->source ? p->source : "", param_value_size_ret);
    case CL_PROGRAM_BINARY_SIZES:
      return cl_out(param_value, param_value_size, &zero, sizeof zero, param_value_size_ret);
    case CL_PROGRAM_BINARIES:
      return CL_INVALID_OPERATION;
    case CL_PROGRAM_NUM_KERNELS: {
      cl_uint k = p->compiled ? p->compiled->kernel_count : 0;
      return cl_out(param_value, param_value_size, &k, sizeof k, param_value_size_ret);
    }
    case CL_PROGRAM_KERNEL_NAMES: {
      if (!p->compiled) return CL_INVALID_PROGRAM_EXECUTABLE;
      size_t total = 1;
      for (uint32_t i = 0; i < p->compiled->kernel_count; ++i) total += cl_strlen(p->compiled->kernels[i].name) + 1;
      if (param_value_size_ret) *param_value_size_ret = total;
      if (!param_value) return CL_SUCCESS;
      if (param_value_size < total) return CL_INVALID_VALUE;
      char *dst = (char *)param_value;
      size_t at = 0;
      for (uint32_t i = 0; i < p->compiled->kernel_count; ++i) {
        size_t n = cl_strlen(p->compiled->kernels[i].name) + 1;
        cl_copy(dst + at, p->compiled->kernels[i].name, n);
        at += n;
      }
      dst[at] = 0;
      return CL_SUCCESS;
    }
    case CL_PROGRAM_IL: return CL_INVALID_VALUE;
    case CL_PROGRAM_SCOPE_GLOBAL_CTORS_PRESENT: OUT_BOOL(0);
    case CL_PROGRAM_SCOPE_GLOBAL_DTORS_PRESENT: OUT_BOOL(0);
    default: return CL_INVALID_VALUE;
  }
}
CL_API_ENTRY cl_int CL_API_CALL clGetProgramBuildInfo(cl_program p, cl_device_id device, cl_program_build_info param_name, size_t param_value_size,
                                                      void *param_value, size_t *param_value_size_ret) {
  if (!p) return CL_INVALID_PROGRAM;
  if (!device || device != p->context->device) return CL_INVALID_DEVICE;
  switch (param_name) {
    case CL_PROGRAM_BUILD_STATUS: OUT_U32(p->build_status);
    case CL_PROGRAM_BUILD_OPTIONS: return cl_out_str(param_value, param_value_size, p->options ? p->options : "", param_value_size_ret);
    case CL_PROGRAM_BUILD_LOG: return cl_out_str(param_value, param_value_size, p->log ? p->log : "", param_value_size_ret);
    case CL_PROGRAM_BUILD_GLOBAL_VARIABLE_TOTAL_SIZE: OUT_SZ(0);
    default: return CL_INVALID_VALUE;
  }
}

/* ---- kernels ------------------------------------------------------------------------------------------------------------- */
static void kernel_free_variant(ClPipelineVariant *v) {
  if (v->pipeline) g_vk.DestroyPipeline(g_vk.device, v->pipeline, NULL);
  if (v->module) g_vk.DestroyShaderModule(g_vk.device, v->module, NULL);
  v->pipeline = VK_NULL_HANDLE;
  v->module = VK_NULL_HANDLE;
}

CL_API_ENTRY cl_kernel CL_API_CALL clCreateKernel(cl_program p, const char *kernel_name, cl_int *errcode_ret) {
  if (!p) { if (errcode_ret) *errcode_ret = CL_INVALID_PROGRAM; return NULL; }
  if (!p->compiled || !p->built) { if (errcode_ret) *errcode_ret = CL_INVALID_PROGRAM_EXECUTABLE; return NULL; }
  if (!kernel_name) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  uint32_t idx = 0xffffffffu;
  for (uint32_t i = 0; i < p->compiled->kernel_count; ++i)
    if (cl_streq(p->compiled->kernels[i].name, kernel_name)) { idx = i; break; }
  if (idx == 0xffffffffu) { if (errcode_ret) *errcode_ret = CL_INVALID_KERNEL_NAME; return NULL; }
  ClcKernel *meta = &p->compiled->kernels[idx];
  if (meta->push_bytes > g_vk.max_push) { if (errcode_ret) *errcode_ret = CL_OUT_OF_RESOURCES; return NULL; }
  cl_kernel k = (cl_kernel)cl_alloc_zero(sizeof(struct _cl_kernel));
  if (!k) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  k->refs = 1;
  k->program = p;
  __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
  k->meta_index = idx;
  int nbuf = 0;
  for (uint32_t i = 0; i < meta->num_args; ++i)
    if (meta->args[i].kind == CLC_ARG_GLOBAL || meta->args[i].kind == CLC_ARG_CONST || meta->args[i].kind == CLC_ARG_IMAGE) nbuf++;
  VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
  if (nbuf > 0) {
    VkDescriptorSetLayoutBinding b[8];
    cl_zero(b, sizeof b);
    int bi = 0;
    for (uint32_t i = 0; i < meta->num_args; ++i) {
      ClcArg *a = &meta->args[i];
      if (a->kind != CLC_ARG_GLOBAL && a->kind != CLC_ARG_CONST && a->kind != CLC_ARG_IMAGE) continue;
      if (a->binding >= 8) continue;
      b[bi].binding = a->binding;
      b[bi].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      b[bi].descriptorCount = 1;
      b[bi].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
      bi++;
    }
    VkDescriptorSetLayoutCreateInfo dl;
    cl_zero(&dl, sizeof dl);
    dl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dl.bindingCount = (uint32_t)bi;
    dl.pBindings = b;
    if (g_vk.CreateDescriptorSetLayout(g_vk.device, &dl, NULL, &dsl) != VK_SUCCESS) {
      clReleaseProgram(p);
      tcos_cl_free(k);
      if (errcode_ret) *errcode_ret = CL_OUT_OF_RESOURCES;
      return NULL;
    }
  }
  VkPushConstantRange pr;
  pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  pr.offset = 0;
  pr.size = meta->push_bytes;
  VkPipelineLayoutCreateInfo pl;
  cl_zero(&pl, sizeof pl);
  pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pl.setLayoutCount = nbuf > 0 ? 1 : 0;
  pl.pSetLayouts = nbuf > 0 ? &dsl : NULL;
  pl.pushConstantRangeCount = 1;
  pl.pPushConstantRanges = &pr;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  if (g_vk.CreatePipelineLayout(g_vk.device, &pl, NULL, &layout) != VK_SUCCESS) {
    if (dsl) g_vk.DestroyDescriptorSetLayout(g_vk.device, dsl, NULL);
    clReleaseProgram(p);
    tcos_cl_free(k);
    if (errcode_ret) *errcode_ret = CL_OUT_OF_RESOURCES;
    return NULL;
  }
  k->dsl = dsl;
  k->layout = layout;
  k->layout_ok = 1;
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return k;
}

CL_API_ENTRY cl_int CL_API_CALL clCreateKernelsInProgram(cl_program p, cl_uint num_kernels, cl_kernel *kernels, cl_uint *num_kernels_ret) {
  if (!p) return CL_INVALID_PROGRAM;
  if (!p->compiled || !p->built) return CL_INVALID_PROGRAM_EXECUTABLE;
  cl_uint n = p->compiled->kernel_count;
  if (num_kernels_ret) *num_kernels_ret = n;
  if (num_kernels > 0 && !kernels) return CL_INVALID_VALUE;
  if (num_kernels > 0 && num_kernels < n) return CL_INVALID_VALUE;
  for (cl_uint i = 0; i < n && i < num_kernels; ++i) {
    cl_int err = CL_SUCCESS;
    kernels[i] = clCreateKernel(p, p->compiled->kernels[i].name, &err);
    if (!kernels[i]) {
      for (cl_uint j = 0; j < i; ++j) clReleaseKernel(kernels[j]);
      return err;
    }
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clRetainKernel(cl_kernel k) {
  if (!k) return CL_INVALID_KERNEL;
  __atomic_add_fetch(&k->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseKernel(cl_kernel k) {
  if (!k) return CL_INVALID_KERNEL;
  if (__atomic_sub_fetch(&k->refs, 1, __ATOMIC_ACQ_REL) == 0) {
    for (int i = 0; i < k->nvariants; ++i) kernel_free_variant(&k->variants[i]);
    if (k->layout) g_vk.DestroyPipelineLayout(g_vk.device, k->layout, NULL);
    if (k->dsl) g_vk.DestroyDescriptorSetLayout(g_vk.device, k->dsl, NULL);
    clReleaseProgram(k->program);
    tcos_cl_free(k);
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clSetKernelArg(cl_kernel k, cl_uint arg_index, size_t arg_size, const void *arg_value) {
  if (!k) return CL_INVALID_KERNEL;
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  if (arg_index >= meta->num_args) return CL_INVALID_ARG_INDEX;
  ClcArg *a = &meta->args[arg_index];
  if (a->kind == CLC_ARG_GLOBAL || a->kind == CLC_ARG_CONST || a->kind == CLC_ARG_IMAGE) {
    if (!arg_value) return CL_INVALID_ARG_VALUE;
    if (arg_size != sizeof(cl_mem)) return CL_INVALID_ARG_SIZE;
    cl_mem m = NULL;
    cl_copy(&m, arg_value, sizeof m);
    if (!m) return CL_INVALID_MEM_OBJECT;
    if (a->kind == CLC_ARG_IMAGE) {
      if (!img_is_image(m)) return CL_INVALID_MEM_OBJECT;
      if (m->context != k->program->context) return CL_INVALID_MEM_OBJECT;
    } else if (img_is_image(m)) {
      return CL_INVALID_MEM_OBJECT;
    }
    k->args[arg_index].mem = m;
    k->args[arg_index].sampler = NULL;
    k->args[arg_index].size = arg_size;
    k->args[arg_index].set = 1;
    return CL_SUCCESS;
  }
  if (a->kind == CLC_ARG_SAMPLER) {
    if (!arg_value) return CL_INVALID_ARG_VALUE;
    if (arg_size != sizeof(cl_sampler)) return CL_INVALID_ARG_SIZE;
    cl_sampler s = NULL;
    cl_copy(&s, arg_value, sizeof s);
    if (!s) return CL_INVALID_SAMPLER;
    if (s->context != k->program->context) return CL_INVALID_SAMPLER;
    k->args[arg_index].sampler = s;
    k->args[arg_index].mem = NULL;
    k->args[arg_index].size = arg_size;
    k->args[arg_index].set = 1;
    return CL_SUCCESS;
  }
  if (a->kind == CLC_ARG_LOCAL) {
    if (arg_value != NULL) return CL_INVALID_ARG_VALUE;
    if (arg_size == 0) return CL_INVALID_ARG_SIZE;
    k->args[arg_index].local_bytes = arg_size;
    k->args[arg_index].mem = NULL;
    k->args[arg_index].sampler = NULL;
    k->args[arg_index].set = 1;
    return CL_SUCCESS;
  }
  if (a->kind == CLC_ARG_SCALAR) {
    if (!arg_value) return CL_INVALID_ARG_VALUE;
    if (arg_size != a->size || arg_size > sizeof k->args[arg_index].raw) return CL_INVALID_ARG_SIZE;
    cl_zero(k->args[arg_index].raw, sizeof k->args[arg_index].raw);
    cl_copy(k->args[arg_index].raw, arg_value, arg_size);
    k->args[arg_index].size = arg_size;
    k->args[arg_index].mem = NULL;
    k->args[arg_index].sampler = NULL;
    k->args[arg_index].set = 1;
    return CL_SUCCESS;
  }
  return CL_INVALID_ARG_VALUE;
}

CL_API_ENTRY cl_int CL_API_CALL clSetKernelArgSVMPointer(cl_kernel k, cl_uint arg_index, const void *arg_value) {
  (void)arg_index; (void)arg_value;
  return k ? CL_INVALID_OPERATION : CL_INVALID_KERNEL;
}
CL_API_ENTRY cl_int CL_API_CALL clSetKernelExecInfo(cl_kernel k, cl_kernel_exec_info param_name, size_t param_value_size, const void *param_value) {
  (void)param_name; (void)param_value_size; (void)param_value;
  return k ? CL_INVALID_VALUE : CL_INVALID_KERNEL;
}

static const char *base_name_cl(int base) {
  switch (base) {
    case CLC_BASE_BOOL: return "bool";
    case CLC_BASE_CHAR: return "char";
    case CLC_BASE_UCHAR: return "uchar";
    case CLC_BASE_SHORT: return "short";
    case CLC_BASE_USHORT: return "ushort";
    case CLC_BASE_INT: return "int";
    case CLC_BASE_UINT: return "uint";
    case CLC_BASE_LONG: return "long";
    case CLC_BASE_ULONG: return "ulong";
    case CLC_BASE_FLOAT: return "float";
    case CLC_BASE_DOUBLE: return "double";
    case CLC_BASE_HALF: return "half";
    default: return "void";
  }
}
static void append_str(char *dst, size_t cap, size_t *at, const char *s) {
  while (s && *s && *at + 1 < cap) dst[(*at)++] = *s++;
  dst[*at] = 0;
}

CL_API_ENTRY cl_int CL_API_CALL clGetKernelInfo(cl_kernel k, cl_kernel_info param_name, size_t param_value_size, void *param_value,
                                                size_t *param_value_size_ret) {
  if (!k) return CL_INVALID_KERNEL;
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  switch (param_name) {
    case CL_KERNEL_FUNCTION_NAME: return cl_out_str(param_value, param_value_size, meta->name, param_value_size_ret);
    case CL_KERNEL_NUM_ARGS: {
      cl_uint n = meta->num_args;
      return cl_out(param_value, param_value_size, &n, sizeof n, param_value_size_ret);
    }
    case CL_KERNEL_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &k->refs, sizeof k->refs, param_value_size_ret);
    case CL_KERNEL_CONTEXT: OUT_PTR(k->program->context);
    case CL_KERNEL_PROGRAM: OUT_PTR(k->program);
    case CL_KERNEL_ATTRIBUTES: {
      char attrs[128];
      size_t at = 0;
      attrs[0] = 0;
      if (meta->local_hint[0] && meta->local_hint[1] && meta->local_hint[2]) {
        append_str(attrs, sizeof attrs, &at, "reqd_work_group_size(");
        char num[16];
        for (int d = 0; d < 3; ++d) {
          int n = 0;
          cl_uint v = meta->local_hint[d];
          char rev[12];
          do { rev[n++] = (char)('0' + v % 10); v /= 10; } while (v);
          size_t ri = 0;
          while (n > 0 && ri + 1 < sizeof num) num[ri++] = rev[--n];
          num[ri] = 0;
          append_str(attrs, sizeof attrs, &at, num);
          if (d < 2) append_str(attrs, sizeof attrs, &at, ", ");
          else append_str(attrs, sizeof attrs, &at, ")");
        }
      }
      return cl_out_str(param_value, param_value_size, attrs, param_value_size_ret);
    }
    default: return CL_INVALID_VALUE;
  }
}

CL_API_ENTRY cl_int CL_API_CALL clGetKernelArgInfo(cl_kernel k, cl_uint arg_index, cl_kernel_arg_info param_name, size_t param_value_size, void *param_value,
                                                   size_t *param_value_size_ret) {
  if (!k) return CL_INVALID_KERNEL;
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  if (arg_index >= meta->num_args) return CL_INVALID_ARG_INDEX;
  ClcArg *a = &meta->args[arg_index];
  switch (param_name) {
    case CL_KERNEL_ARG_ADDRESS_QUALIFIER: {
      cl_kernel_arg_address_qualifier q = CL_KERNEL_ARG_ADDRESS_PRIVATE;
      if (a->kind == CLC_ARG_GLOBAL || a->kind == CLC_ARG_IMAGE) q = CL_KERNEL_ARG_ADDRESS_GLOBAL;
      else if (a->kind == CLC_ARG_CONST) q = CL_KERNEL_ARG_ADDRESS_CONSTANT;
      else if (a->kind == CLC_ARG_LOCAL) q = CL_KERNEL_ARG_ADDRESS_LOCAL;
      return cl_out(param_value, param_value_size, &q, sizeof q, param_value_size_ret);
    }
    case CL_KERNEL_ARG_ACCESS_QUALIFIER: {
      cl_kernel_arg_access_qualifier q = CL_KERNEL_ARG_ACCESS_NONE;
      if (a->kind == CLC_ARG_CONST) q = CL_KERNEL_ARG_ACCESS_READ_ONLY;
      else if (a->kind == CLC_ARG_GLOBAL || a->kind == CLC_ARG_LOCAL || a->kind == CLC_ARG_IMAGE) q = CL_KERNEL_ARG_ACCESS_READ_WRITE;
      return cl_out(param_value, param_value_size, &q, sizeof q, param_value_size_ret);
    }
    case CL_KERNEL_ARG_TYPE_NAME: {
      char tname[64];
      size_t at = 0;
      tname[0] = 0;
      if (a->kind == CLC_ARG_IMAGE) {
        const char *tn = a->image_dim == 3 ? "image3d_t" : a->image_dim == 1 ? (a->image_array ? "image1d_array_t" : "image1d_t")
                                                                    : (a->image_array ? "image2d_array_t" : "image2d_t");
        append_str(tname, sizeof tname, &at, tn);
        return cl_out_str(param_value, param_value_size, tname, param_value_size_ret);
      }
      if (a->kind == CLC_ARG_SAMPLER) return cl_out_str(param_value, param_value_size, "sampler_t", param_value_size_ret);
      append_str(tname, sizeof tname, &at, base_name_cl(a->base));
      if (a->vec == 2) append_str(tname, sizeof tname, &at, "2");
      else if (a->vec == 3) append_str(tname, sizeof tname, &at, "3");
      else if (a->vec == 4) append_str(tname, sizeof tname, &at, "4");
      if (a->kind != CLC_ARG_SCALAR) append_str(tname, sizeof tname, &at, "*");
      return cl_out_str(param_value, param_value_size, tname, param_value_size_ret);
    }
    case CL_KERNEL_ARG_TYPE_QUALIFIER: {
      cl_kernel_arg_type_qualifier q = a->is_const ? CL_KERNEL_ARG_TYPE_CONST : CL_KERNEL_ARG_TYPE_NONE;
      return cl_out(param_value, param_value_size, &q, sizeof q, param_value_size_ret);
    }
    case CL_KERNEL_ARG_NAME: return cl_out_str(param_value, param_value_size, a->name, param_value_size_ret);
    default: return CL_INVALID_VALUE;
  }
}

CL_API_ENTRY cl_int CL_API_CALL clGetKernelWorkGroupInfo(cl_kernel k, cl_device_id device, cl_kernel_work_group_info param_name, size_t param_value_size,
                                                         void *param_value, size_t *param_value_size_ret) {
  if (!k) return CL_INVALID_KERNEL;
  if (device && device != g_device) return CL_INVALID_DEVICE;
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  switch (param_name) {
    case CL_KERNEL_WORK_GROUP_SIZE: {
      size_t max = g_vk.max_wg_size;
      if (meta->private_bytes > 0) {
        size_t pb = cl_align_up(meta->static_local_bytes, 16);
        size_t bypool = (32768 - pb) / meta->private_bytes;
        if (bypool < max) max = bypool;
      }
      return cl_out(param_value, param_value_size, &max, sizeof max, param_value_size_ret);
    }
    case CL_KERNEL_COMPILE_WORK_GROUP_SIZE: {
      size_t v[3] = {meta->local_hint[0], meta->local_hint[1], meta->local_hint[2]};
      return cl_out(param_value, param_value_size, v, sizeof v, param_value_size_ret);
    }
    case CL_KERNEL_LOCAL_MEM_SIZE: {
      cl_ulong total = meta->static_local_bytes;
      for (uint32_t i = 0; i < meta->num_args; ++i)
        if (meta->args[i].kind == CLC_ARG_LOCAL) total += cl_align_up(k->args[i].local_bytes, 16);
      return cl_out(param_value, param_value_size, &total, sizeof total, param_value_size_ret);
    }
    case CL_KERNEL_PREFERRED_WORK_GROUP_SIZE_MULTIPLE: OUT_SZ(1);
    case CL_KERNEL_PRIVATE_MEM_SIZE: {
      cl_ulong v = meta->private_bytes;
      return cl_out(param_value, param_value_size, &v, sizeof v, param_value_size_ret);
    }
    default: return CL_INVALID_VALUE;
  }
}

/* ---- events -------------------------------------------------------------------------------------------------------------- */
static cl_event event_new(cl_context ctx, cl_command_queue q, cl_command_type type, cl_int status) {
  cl_event e = (cl_event)cl_alloc_zero(sizeof(struct _cl_event));
  if (!e) return NULL;
  e->refs = 1;
  e->context = ctx;
  e->queue = q;
  e->type = type;
  e->status = status;
  if (ctx) __atomic_add_fetch(&ctx->refs, 1, __ATOMIC_RELAXED);
  if (q) __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
  return e;
}
static cl_int check_events(cl_uint n, const cl_event *list) {
  if (n == 0) return CL_SUCCESS;
  if (!list) return CL_INVALID_EVENT_WAIT_LIST;
  for (cl_uint i = 0; i < n; ++i)
    if (!list[i]) return CL_INVALID_EVENT_WAIT_LIST;
  return CL_SUCCESS;
}
static void deliver_callbacks(cl_event e, cl_int status) {
  for (int i = 0; i < e->ncbs; ++i) {
    int want = e->cbs[i].type;
    if (status < 0 || status <= want) {
      void (CL_CALLBACK *fn)(cl_event, cl_int, void *) = e->cbs[i].fn;
      void *user = e->cbs[i].user;
      if (fn) fn(e, status, user);
    }
  }
}
static cl_int check_wait_events(cl_uint n, const cl_event *list) {
  cl_int rc = check_events(n, list);
  if (rc != CL_SUCCESS) return rc;
  for (cl_uint i = 0; i < n; ++i) {
    cl_event e = list[i];
    if (!e->is_user) continue;
    cl_int s;
    uint64_t start = tcos_cl_time_ns();
    for (;;) {
      s = __atomic_load_n(&e->status, __ATOMIC_ACQUIRE);
      if (s <= 0) break;
      if (tcos_cl_time_ns() - start > 10000000000ull) return CL_OUT_OF_RESOURCES;
    }
    if (s < 0) return CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST;
  }
  return CL_SUCCESS;
}
CL_API_ENTRY cl_event CL_API_CALL clCreateUserEvent(cl_context context, cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  cl_event e = event_new(context, NULL, CL_COMMAND_USER, CL_QUEUED);
  if (!e) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  e->is_user = 1;
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return e;
}
CL_API_ENTRY cl_int CL_API_CALL clRetainEvent(cl_event e) {
  if (!e) return CL_INVALID_EVENT;
  __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clReleaseEvent(cl_event e) {
  if (!e) return CL_INVALID_EVENT;
  if (__atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL) == 0) {
    if (e->context) clReleaseContext(e->context);
    if (e->queue) clReleaseCommandQueue(e->queue);
    tcos_cl_free(e);
  }
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clSetUserEventStatus(cl_event e, cl_int execution_status) {
  if (!e) return CL_INVALID_EVENT;
  if (!e->is_user) return CL_INVALID_OPERATION;
  if (execution_status > 0) return CL_INVALID_VALUE;
  cl_int old = __atomic_exchange_n(&e->status, execution_status, __ATOMIC_ACQ_REL);
  if (old != CL_COMPLETE && old > 0) deliver_callbacks(e, execution_status);
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clWaitForEvents(cl_uint num_events, const cl_event *event_list) {
  if (num_events == 0) return CL_INVALID_VALUE;
  cl_int rc = check_events(num_events, event_list);
  if (rc != CL_SUCCESS) return rc;
  return check_wait_events(num_events, event_list);
}
CL_API_ENTRY cl_int CL_API_CALL clGetEventInfo(cl_event e, cl_event_info param_name, size_t param_value_size, void *param_value,
                                               size_t *param_value_size_ret) {
  if (!e) return CL_INVALID_EVENT;
  switch (param_name) {
    case CL_EVENT_COMMAND_QUEUE: OUT_PTR(e->queue);
    case CL_EVENT_CONTEXT: OUT_PTR(e->context);
    case CL_EVENT_COMMAND_TYPE: OUT_U32(e->type);
    case CL_EVENT_COMMAND_EXECUTION_STATUS: {
      cl_int s = __atomic_load_n(&e->status, __ATOMIC_ACQUIRE);
      return cl_out(param_value, param_value_size, &s, sizeof s, param_value_size_ret);
    }
    case CL_EVENT_REFERENCE_COUNT: return cl_out(param_value, param_value_size, &e->refs, sizeof e->refs, param_value_size_ret);
    default: return CL_INVALID_VALUE;
  }
}
CL_API_ENTRY cl_int CL_API_CALL clGetEventProfilingInfo(cl_event e, cl_profiling_info param_name, size_t param_value_size, void *param_value,
                                                        size_t *param_value_size_ret) {
  (void)param_name; (void)param_value; (void)param_value_size; (void)param_value_size_ret;
  if (!e) return CL_INVALID_EVENT;
  return CL_PROFILING_INFO_NOT_AVAILABLE;
}
CL_API_ENTRY cl_int CL_API_CALL clSetEventCallback(cl_event e, cl_int command_exec_callback_type, void (CL_CALLBACK *pfn_notify)(cl_event, cl_int, void *),
                                                   void *user_data) {
  if (!e || !pfn_notify) return CL_INVALID_VALUE;
  if (command_exec_callback_type != CL_COMPLETE && command_exec_callback_type != CL_RUNNING && command_exec_callback_type != CL_SUBMITTED &&
      command_exec_callback_type != CL_QUEUED)
    return CL_INVALID_VALUE;
  cl_int s = __atomic_load_n(&e->status, __ATOMIC_ACQUIRE);
  if (s < 0 || s <= command_exec_callback_type) {
    pfn_notify(e, s, user_data);
    return CL_SUCCESS;
  }
  if (e->ncbs >= 8) return CL_OUT_OF_RESOURCES;
  e->cbs[e->ncbs].type = command_exec_callback_type;
  e->cbs[e->ncbs].fn = pfn_notify;
  e->cbs[e->ncbs].user = user_data;
  e->ncbs++;
  return CL_SUCCESS;
}

/* ---- kernel dispatch ----------------------------------------------------------------------------------------------------- */
static ClPipelineVariant *kernel_get_variant(cl_kernel k, uint32_t lx, uint32_t ly, uint32_t lz, cl_int *err) {
  for (int i = 0; i < k->nvariants; ++i) {
    ClPipelineVariant *v = &k->variants[i];
    if (v->lx == lx && v->ly == ly && v->lz == lz) return v;
  }
  if (k->nvariants >= 8) { *err = CL_OUT_OF_RESOURCES; return NULL; }
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  uint32_t nw = meta->spirv_words;
  const uint32_t *src = k->program->compiled->words + meta->spirv_offset;
  uint32_t off = meta->local_size_word_offset;
  if (nw == 0 || off + 2 >= nw) { *err = CL_OUT_OF_RESOURCES; return NULL; }
  uint32_t *words = (uint32_t *)tcos_cl_alloc((size_t)nw * 4);
  if (!words) { *err = CL_OUT_OF_HOST_MEMORY; return NULL; }
  cl_copy(words, src, (size_t)nw * 4);
  words[off] = lx;
  words[off + 1] = ly;
  words[off + 2] = lz;
  VkShaderModuleCreateInfo si;
  cl_zero(&si, sizeof si);
  si.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  si.codeSize = (size_t)nw * 4;
  si.pCode = words;
  VkShaderModule module = VK_NULL_HANDLE;
  VkResult r = g_vk.CreateShaderModule(g_vk.device, &si, NULL, &module);
  tcos_cl_free(words);
  if (r != VK_SUCCESS || !module) { *err = CL_OUT_OF_RESOURCES; return NULL; }
  VkPipelineShaderStageCreateInfo stage;
  cl_zero(&stage, sizeof stage);
  stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  stage.module = module;
  stage.pName = meta->name;
  VkComputePipelineCreateInfo cp;
  cl_zero(&cp, sizeof cp);
  cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  cp.stage = stage;
  cp.layout = k->layout;
  VkPipeline pipeline = VK_NULL_HANDLE;
  r = g_vk.CreateComputePipelines(g_vk.device, VK_NULL_HANDLE, 1, &cp, NULL, &pipeline);
  if (r != VK_SUCCESS || !pipeline) {
    g_vk.DestroyShaderModule(g_vk.device, module, NULL);
    *err = CL_OUT_OF_RESOURCES;
    return NULL;
  }
  ClPipelineVariant *v = &k->variants[k->nvariants++];
  v->lx = lx; v->ly = ly; v->lz = lz;
  v->module = module;
  v->pipeline = pipeline;
  *err = CL_SUCCESS;
  return v;
}

static uint32_t rd_le(const unsigned char *p, int bytes) {
  uint32_t v = 0;
  for (int i = 0; i < bytes; ++i) v |= (uint32_t)p[i] << (8 * i);
  return v;
}
static void wr_le(unsigned char *p, int bytes, uint32_t v) {
  for (int i = 0; i < bytes; ++i) p[i] = (unsigned char)(v >> (8 * i));
}
static uint32_t sign_ext(uint32_t v, int bytes) {
  if (bytes == 1) return (uint32_t)(int32_t)(int8_t)(uint8_t)v;
  if (bytes == 2) return (uint32_t)(int32_t)(int16_t)(uint16_t)v;
  return v;
}
static int scalar_comp_bytes(uint8_t base) {
  if (base == CLC_BASE_BOOL || base == CLC_BASE_CHAR || base == CLC_BASE_UCHAR) return 1;
  if (base == CLC_BASE_SHORT || base == CLC_BASE_USHORT) return 2;
  return 4;
}
static int scalar_is_signed(uint8_t base) {
  return base == CLC_BASE_CHAR || base == CLC_BASE_SHORT || base == CLC_BASE_INT || base == CLC_BASE_LONG;
}

static cl_int dispatch_kernel(cl_command_queue q, cl_kernel k, cl_uint work_dim, const size_t *off, const size_t *gs, const size_t *ls, cl_event *event) {
  if (!k) return CL_INVALID_KERNEL;
  if (!k->program || !k->program->compiled) return CL_INVALID_PROGRAM_EXECUTABLE;
  ClcKernel *meta = &k->program->compiled->kernels[k->meta_index];
  if (work_dim < 1 || work_dim > 3) return CL_INVALID_WORK_DIMENSION;
  if (!gs) return CL_INVALID_GLOBAL_WORK_SIZE;
  size_t g[3] = {1, 1, 1};
  for (cl_uint d = 0; d < work_dim; ++d) {
    if (gs[d] == 0) return CL_INVALID_GLOBAL_WORK_SIZE;
    if (gs[d] > 0x7fffffffu) return CL_INVALID_GLOBAL_WORK_SIZE;
    g[d] = gs[d];
  }
  if (off) {
    for (cl_uint d = 0; d < work_dim; ++d)
      if (off[d] > 0x7fffffffu) return CL_INVALID_GLOBAL_OFFSET;
  }
  size_t l[3] = {1, 1, 1};
  if (ls) {
    for (cl_uint d = 0; d < work_dim; ++d) {
      if (ls[d] == 0 || ls[d] > g_vk.max_wg[d]) return CL_INVALID_WORK_GROUP_SIZE;
      l[d] = ls[d];
    }
    if (l[0] * l[1] * l[2] > g_vk.max_wg_size) return CL_INVALID_WORK_GROUP_SIZE;
    if (meta->local_hint[0] && (meta->local_hint[0] != l[0] || meta->local_hint[1] != l[1] || meta->local_hint[2] != l[2])) return CL_INVALID_WORK_GROUP_SIZE;
  } else if (meta->local_hint[0]) {
    l[0] = meta->local_hint[0]; l[1] = meta->local_hint[1]; l[2] = meta->local_hint[2];
    if (l[0] * l[1] * l[2] > g_vk.max_wg_size) return CL_INVALID_WORK_GROUP_SIZE;
  } else {
    size_t rem = g_vk.max_wg_size;
    for (cl_uint d = 0; d < work_dim; ++d) {
      size_t v = g[d] < rem ? g[d] : rem;
      if (v < 1) v = 1;
      l[d] = v;
      if (rem >= v) rem /= v;
      if (rem < 1) rem = 1;
    }
  }
  size_t threads = l[0] * l[1] * l[2];
  if (threads == 0 || threads > 32768) return CL_INVALID_WORK_GROUP_SIZE;
  /* validate arguments and compute local-memory offsets */
  size_t local_offsets[CLC_MAX_ARGS];
  size_t cur = cl_align_up(meta->static_local_bytes, 16);
  for (uint32_t i = 0; i < meta->num_args; ++i) {
    ClcArg *a = &meta->args[i];
    if (!k->args[i].set) return CL_INVALID_KERNEL_ARGS;
    local_offsets[i] = 0;
    if (a->kind == CLC_ARG_LOCAL) {
      cur = cl_align_up(cur, 16);
      local_offsets[i] = cur;
      cur += cl_align_up(k->args[i].local_bytes, 16);
    } else if (a->kind == CLC_ARG_GLOBAL || a->kind == CLC_ARG_CONST) {
      if (!k->args[i].mem || !k->args[i].mem->buffer || img_is_image(k->args[i].mem)) return CL_INVALID_MEM_OBJECT;
    } else if (a->kind == CLC_ARG_IMAGE) {
      if (!img_is_image(k->args[i].mem) || !k->args[i].mem->buffer) return CL_INVALID_MEM_OBJECT;
    } else if (a->kind == CLC_ARG_SAMPLER) {
      if (!k->args[i].sampler) return CL_INVALID_SAMPLER;
    }
  }
  size_t priv_base = cl_align_up(cur, 16);
  size_t priv_stride = cl_align_up(meta->private_bytes, 16);
  if (meta->private_bytes > 0 && priv_base + threads * priv_stride > 32768) return CL_INVALID_WORK_GROUP_SIZE;
  if (meta->push_bytes > sizeof(uint32_t) * 1024) return CL_OUT_OF_RESOURCES;
  if (meta->push_bytes > g_vk.max_push) return CL_OUT_OF_RESOURCES;
  unsigned char push[2048];
  cl_zero(push, sizeof push);
  VkDescriptorBufferInfo dbis[8];
  uint32_t dbind[8];
  int ndb = 0;
  for (uint32_t i = 0; i < meta->num_args; ++i) {
    ClcArg *a = &meta->args[i];
    size_t po = a->push_offset;
    if (a->kind == CLC_ARG_GLOBAL || a->kind == CLC_ARG_CONST || a->kind == CLC_ARG_IMAGE) {
      cl_mem m = k->args[i].mem;
      if (ndb >= 8 || a->binding >= 8) return CL_OUT_OF_RESOURCES;
      dbind[ndb] = a->binding;
      dbis[ndb].buffer = m->buffer;
      dbis[ndb].offset = m->offset;
      dbis[ndb].range = m->size ? m->size : 1;
      ndb++;
      if (a->kind == CLC_ARG_IMAGE) {
        if (po + 24 > sizeof push) return CL_OUT_OF_RESOURCES;
        int cb = 0, isf = 0, nc = 0;
        img_format_params(m->fmt.image_channel_order, m->fmt.image_channel_data_type, &cb, &isf, 0, &nc);
        wr_le(push + po, 4, (uint32_t)m->img_w);
        wr_le(push + po + 4, 4, (uint32_t)m->img_h);
        wr_le(push + po + 8, 4, (uint32_t)m->img_d);
        wr_le(push + po + 12, 4, (isf ? 1u : 2u) | ((uint32_t)m->img_array_size << 8));
        wr_le(push + po + 16, 4, (uint32_t)(m->fmt.image_channel_order & 0xffffu) | ((uint32_t)m->img_mip_levels << 16));
        wr_le(push + po + 20, 4, m->fmt.image_channel_data_type);
      }
      continue;
    }
    if (a->kind == CLC_ARG_SAMPLER) {
      if (po + 4 > sizeof push) return CL_OUT_OF_RESOURCES;
      cl_sampler s = k->args[i].sampler;
      uint32_t mode = 0;
      if (s->addressing_mode == CL_ADDRESS_CLAMP_TO_EDGE) mode = 1;
      else if (s->addressing_mode == CL_ADDRESS_CLAMP) mode = 2;
      else if (s->addressing_mode == CL_ADDRESS_REPEAT) mode = 3;
      else if (s->addressing_mode == CL_ADDRESS_MIRRORED_REPEAT) mode = 4;
      uint32_t w = mode | (s->normalized_coords == CL_TRUE ? 8u : 0u) | (s->filter_mode == CL_FILTER_LINEAR ? 16u : 0u);
      wr_le(push + po, 4, w);
      continue;
    }
    if (a->kind == CLC_ARG_LOCAL) {
      if (po + 4 > sizeof push) return CL_OUT_OF_RESOURCES;
      wr_le(push + po, 4, (uint32_t)local_offsets[i]);
      continue;
    }
    /* scalar */
    const unsigned char *raw = k->args[i].raw;
    int comp = scalar_comp_bytes(a->base);
    int sig = scalar_is_signed(a->base);
    if (a->vec <= 1) {
      if (po + 4 > sizeof push) return CL_OUT_OF_RESOURCES;
      uint32_t w;
      if (a->base == CLC_BASE_FLOAT) {
        w = rd_le(raw, 4);
      } else if (a->base == CLC_BASE_BOOL) {
        w = rd_le(raw, 4) ? 1u : 0u;
      } else {
        w = rd_le(raw, comp);
        if (sig) w = sign_ext(w, comp);
      }
      wr_le(push + po, 4, w);
    } else {
      for (uint32_t c = 0; c < a->vec; ++c) {
        if (po + (size_t)(c + 1) * 4 > sizeof push) return CL_OUT_OF_RESOURCES;
        uint32_t w;
        if (a->base == CLC_BASE_FLOAT) {
          w = rd_le(raw + (size_t)c * 4, 4);
        } else if (a->base == CLC_BASE_BOOL) {
          w = rd_le(raw + c, 1) ? 1u : 0u;
        } else {
          w = rd_le(raw + (size_t)c * comp, comp);
          if (sig) w = sign_ext(w, comp);
        }
        wr_le(push + po + (size_t)c * 4, 4, w);
      }
    }
  }
  /* system words */
  size_t so = meta->system_offset;
  if (so + CLC_SYS_WORDS * 4 > sizeof push) return CL_OUT_OF_RESOURCES;
  for (cl_uint d = 0; d < 3; ++d) {
    wr_le(push + so + (CLC_SYS_GLOBAL_OFFSET + d) * 4, 4, off ? (uint32_t)off[d] : 0u);
    wr_le(push + so + (CLC_SYS_GLOBAL_SIZE + d) * 4, 4, (uint32_t)g[d]);
    wr_le(push + so + (CLC_SYS_LOCAL_SIZE + d) * 4, 4, (uint32_t)l[d]);
    uint64_t ng = (g[d] + l[d] - 1) / l[d];
    if (ng == 0) ng = 1;
    wr_le(push + so + (CLC_SYS_NUM_GROUPS + d) * 4, 4, (uint32_t)ng);
  }
  wr_le(push + so + CLC_SYS_WORK_DIM * 4, 4, work_dim);
  wr_le(push + so + CLC_SYS_PRIV_BASE * 4, 4, (uint32_t)priv_base);
  wr_le(push + so + CLC_SYS_PRIV_STRIDE * 4, 4, (uint32_t)priv_stride);
  wr_le(push + so + CLC_SYS_RESERVED * 4, 4, 0);
  if (!g_vk.ready) return CL_OUT_OF_RESOURCES;
  lock_all();
  cl_int err = CL_SUCCESS;
  ClPipelineVariant *variant = kernel_get_variant(k, (uint32_t)l[0], (uint32_t)l[1], (uint32_t)l[2], &err);
  if (!variant) { unlock_all(); return err; }
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (ndb > 0) {
    VkDescriptorSetAllocateInfo ai;
    cl_zero(&ai, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = g_vk.desc_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &k->dsl;
    if (g_vk.AllocateDescriptorSets(g_vk.device, &ai, &set) != VK_SUCCESS) { unlock_all(); return CL_OUT_OF_RESOURCES; }
    VkWriteDescriptorSet w[8];
    cl_zero(w, sizeof w);
    for (int i = 0; i < ndb; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = set;
      w[i].dstBinding = dbind[i];
      w[i].descriptorCount = 1;
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[i].pBufferInfo = &dbis[i];
    }
    g_vk.UpdateDescriptorSets(g_vk.device, (uint32_t)ndb, w, 0, NULL);
  }
  VkCommandBuffer cmd = g_vk.cmd;
  if (g_vk.ResetCommandBuffer(cmd, 0) != VK_SUCCESS) { g_vk.ResetDescriptorPool(g_vk.device, g_vk.desc_pool, 0); unlock_all(); return CL_OUT_OF_RESOURCES; }
  VkCommandBufferBeginInfo bi;
  cl_zero(&bi, sizeof bi);
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VkResult r = g_vk.BeginCommandBuffer(cmd, &bi);
  if (r == VK_SUCCESS) {
    g_vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, variant->pipeline);
    if (ndb > 0) g_vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k->layout, 0, 1, &set, 0, NULL);
    g_vk.CmdPushConstants(cmd, k->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, meta->push_bytes, push);
    uint32_t gx = (uint32_t)((g[0] + l[0] - 1) / l[0]);
    uint32_t gy = (uint32_t)((g[1] + l[1] - 1) / l[1]);
    uint32_t gz = (uint32_t)((g[2] + l[2] - 1) / l[2]);
    g_vk.CmdDispatch(cmd, gx, gy, gz);
    VkMemoryBarrier mb;
    cl_zero(&mb, sizeof mb);
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                        VK_ACCESS_TRANSFER_WRITE_BIT;
    g_vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 1, &mb, 0, NULL, 0, NULL);
    r = g_vk.EndCommandBuffer(cmd);
  }
  if (r == VK_SUCCESS) {
    VkSubmitInfo si;
    cl_zero(&si, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (g_vk.QueueSubmit(g_vk.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) r = VK_ERROR_DEVICE_LOST;
    else if (g_vk.QueueWaitIdle(g_vk.queue) != VK_SUCCESS) r = VK_ERROR_DEVICE_LOST;
    else r = VK_SUCCESS;
  }
  g_vk.ResetDescriptorPool(g_vk.device, g_vk.desc_pool, 0);
  unlock_all();
  if (r != VK_SUCCESS) {
    cl_log("opencl: compute dispatch failed on the Vulkan queue\n");
    return CL_OUT_OF_RESOURCES;
  }
  if (event) {
    cl_event e = event_new(q->context, q, CL_COMMAND_NDRANGE_KERNEL, CL_COMPLETE);
    if (!e) return CL_OUT_OF_HOST_MEMORY;
    *event = e;
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clEnqueueNDRangeKernel(cl_command_queue q, cl_kernel kernel, cl_uint work_dim, const size_t *global_work_offset,
                                                       const size_t *global_work_size, const size_t *local_work_size, cl_uint num_events_in_wait_list,
                                                       const cl_event *event_wait_list, cl_event *event) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  if (event) *event = NULL;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!g_vk.ready && !vk_ensure()) return CL_INVALID_DEVICE;
  return dispatch_kernel(q, kernel, work_dim, global_work_offset, global_work_size, local_work_size, event);
}

CL_API_ENTRY cl_int CL_API_CALL clEnqueueTask(cl_command_queue q, cl_kernel kernel, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  size_t gs[1] = {1};
  size_t ls[1] = {1};
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  if (event) *event = NULL;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!g_vk.ready && !vk_ensure()) return CL_INVALID_DEVICE;
  return dispatch_kernel(q, kernel, 1, NULL, gs, ls, event);
}

/* ---- buffer transfers ---------------------------------------------------------------------------------------------------- */
static cl_int check_buffer(cl_mem m) {
  if (!m) return CL_INVALID_MEM_OBJECT;
  if (m->type != CL_MEM_OBJECT_BUFFER || !m->host) return CL_INVALID_MEM_OBJECT;
  return CL_SUCCESS;
}
static int add_overflow(size_t a, size_t b, size_t *out) {
  if (a > (size_t)-1 - b) return 1;
  *out = a + b;
  return 0;
}
static cl_mem mem_root(cl_mem m) {
  while (m && m->parent) m = m->parent;
  return m;
}
static size_t mem_root_offset(cl_mem m) {
  size_t off = 0;
  while (m) { off += m->offset; m = m->parent; }
  return off;
}
static cl_int check_region(cl_mem m, size_t offset, size_t size) {
  size_t end;
  if (add_overflow(offset, size, &end) || end > m->size) return CL_INVALID_VALUE;
  return CL_SUCCESS;
}
static cl_int finish_enqueue(cl_command_queue q, cl_int rc, cl_command_type type, cl_event *event) {
  if (rc != CL_SUCCESS) return rc;
  if (event) {
    cl_event e = event_new(q->context, q, type, CL_COMPLETE);
    if (!e) return CL_OUT_OF_HOST_MEMORY;
    *event = e;
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clEnqueueReadBuffer(cl_command_queue q, cl_mem buffer, cl_bool blocking_read, size_t offset, size_t size, void *ptr,
                                                    cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  (void)blocking_read;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) return rc;
  if (!ptr) return CL_INVALID_VALUE;
  if (buffer->flags & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  if ((rc = check_region(buffer, offset, size)) != CL_SUCCESS) return rc;
  if (size) cl_copy(ptr, buffer->host + offset, size);
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_READ_BUFFER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWriteBuffer(cl_command_queue q, cl_mem buffer, cl_bool blocking_write, size_t offset, size_t size, const void *ptr,
                                                     cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  (void)blocking_write;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) return rc;
  if (!ptr) return CL_INVALID_VALUE;
  if (buffer->flags & (CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  if ((rc = check_region(buffer, offset, size)) != CL_SUCCESS) return rc;
  if (size) cl_copy(buffer->host + offset, ptr, size);
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_WRITE_BUFFER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyBuffer(cl_command_queue q, cl_mem src, cl_mem dst, size_t src_offset, size_t dst_offset, size_t size,
                                                    cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(src)) != CL_SUCCESS) return rc;
  if ((rc = check_buffer(dst)) != CL_SUCCESS) return rc;
  if ((rc = check_region(src, src_offset, size)) != CL_SUCCESS) return rc;
  if ((rc = check_region(dst, dst_offset, size)) != CL_SUCCESS) return rc;
  if (size && mem_root(src) == mem_root(dst)) {
    size_t sa = mem_root_offset(src) + src_offset, da = mem_root_offset(dst) + dst_offset;
    if (sa < da + size && da < sa + size) return CL_MEM_COPY_OVERLAP;
  }
  for (size_t i = 0; i < size; ++i) dst->host[dst_offset + i] = src->host[src_offset + i];
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_COPY_BUFFER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueFillBuffer(cl_command_queue q, cl_mem buffer, const void *pattern, size_t pattern_size, size_t offset, size_t size,
                                                    cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) return rc;
  if (!pattern) return CL_INVALID_VALUE;
  if (pattern_size != 1 && pattern_size != 2 && pattern_size != 4 && pattern_size != 8 && pattern_size != 16) return CL_INVALID_VALUE;
  if ((rc = check_region(buffer, offset, size)) != CL_SUCCESS) return rc;
  if ((offset % pattern_size) != 0 || (size % pattern_size) != 0) return CL_INVALID_VALUE;
  const unsigned char *pat = (const unsigned char *)pattern;
  for (size_t i = 0; i < size; ++i) buffer->host[offset + i] = pat[i % pattern_size];
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_FILL_BUFFER, event);
}

static cl_int rect_dims(const size_t *borigin, const size_t *horigin, const size_t *region, size_t brow_pitch, size_t bslice_pitch, size_t hrow_pitch,
                        size_t hslice_pitch, cl_mem m, size_t *bp_row, size_t *bp_slice, size_t *hp_row, size_t *hp_slice, size_t *bstart, size_t *hstart) {
  if (!region || !borigin || !horigin) return CL_INVALID_VALUE;
  for (int d = 0; d < 3; ++d)
    if (region[d] == 0) return CL_INVALID_VALUE;
  size_t br = brow_pitch ? brow_pitch : region[0];
  size_t bs = bslice_pitch ? bslice_pitch : br * region[1];
  size_t hr = hrow_pitch ? hrow_pitch : region[0];
  size_t hs = hslice_pitch ? hslice_pitch : hr * region[1];
  if (br < region[0] || hr < region[0]) return CL_INVALID_VALUE;
  size_t bsz, bend;
  if (add_overflow(bs, (region[2] - 1) * bs + 0, &bsz) || add_overflow(bsz, region[0], &bend)) return CL_INVALID_VALUE;
  size_t bs_start, bs_end;
  if (add_overflow(borigin[0], borigin[1] * br, &bs_start) || add_overflow(bs_start, borigin[2] * bs, &bs_start)) return CL_INVALID_VALUE;
  if (add_overflow(bs_start, bend, &bs_end) || bs_end > m->size) return CL_INVALID_VALUE;
  size_t h_end0, h_end1, h_end2;
  if (add_overflow(horigin[0], horigin[1] * hr, &h_end0) || add_overflow(h_end0, horigin[2] * hs, &h_end1)) return CL_INVALID_VALUE;
  if (add_overflow((region[2] - 1) * hs, (region[1] - 1) * hr, &h_end2) || add_overflow(h_end2, region[0], &h_end2) || add_overflow(h_end1, h_end2, &h_end2))
    return CL_INVALID_VALUE;
  if (bp_row) *bp_row = br;
  if (bp_slice) *bp_slice = bs;
  if (hp_row) *hp_row = hr;
  if (hp_slice) *hp_slice = hs;
  if (bstart) *bstart = bs_start;
  if (hstart) *hstart = h_end1;
  return CL_SUCCESS;
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueReadBufferRect(cl_command_queue q, cl_mem buffer, cl_bool blocking_read, const size_t *buffer_origin, const size_t *host_origin,
                                                       const size_t *region, size_t buffer_row_pitch, size_t buffer_slice_pitch, size_t host_row_pitch,
                                                       size_t host_slice_pitch, void *ptr, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  (void)blocking_read;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) return rc;
  if (!ptr) return CL_INVALID_VALUE;
  if (buffer->flags & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  size_t br, bs, hr, hs, bstart, hstart;
  if ((rc = rect_dims(buffer_origin, host_origin, region, buffer_row_pitch, buffer_slice_pitch, host_row_pitch, host_slice_pitch, buffer, &br, &bs, &hr, &hs,
                      &bstart, &hstart)) != CL_SUCCESS)
    return rc;
  unsigned char *h = (unsigned char *)ptr;
  for (size_t z = 0; z < region[2]; ++z)
    for (size_t y = 0; y < region[1]; ++y) {
      size_t bo = bstart + z * bs + y * br;
      size_t ho = hstart + z * hs + y * hr;
      cl_copy(h + ho, buffer->host + bo, region[0]);
    }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_READ_BUFFER_RECT, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWriteBufferRect(cl_command_queue q, cl_mem buffer, cl_bool blocking_write, const size_t *buffer_origin, const size_t *host_origin,
                                                        const size_t *region, size_t buffer_row_pitch, size_t buffer_slice_pitch, size_t host_row_pitch,
                                                        size_t host_slice_pitch, const void *ptr, cl_uint num_events_in_wait_list, const cl_event *event_wait_list,
                                                        cl_event *event) {
  (void)blocking_write;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) return rc;
  if (!ptr) return CL_INVALID_VALUE;
  if (buffer->flags & (CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  size_t br, bs, hr, hs, bstart, hstart;
  if ((rc = rect_dims(buffer_origin, host_origin, region, buffer_row_pitch, buffer_slice_pitch, host_row_pitch, host_slice_pitch, buffer, &br, &bs, &hr, &hs,
                      &bstart, &hstart)) != CL_SUCCESS)
    return rc;
  const unsigned char *h = (const unsigned char *)ptr;
  for (size_t z = 0; z < region[2]; ++z)
    for (size_t y = 0; y < region[1]; ++y) {
      size_t bo = bstart + z * bs + y * br;
      size_t ho = hstart + z * hs + y * hr;
      cl_copy(buffer->host + bo, h + ho, region[0]);
    }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_WRITE_BUFFER_RECT, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyBufferRect(cl_command_queue q, cl_mem src, cl_mem dst, const size_t *src_origin, const size_t *dst_origin,
                                                       const size_t *region, size_t src_row_pitch, size_t src_slice_pitch, size_t dst_row_pitch,
                                                       size_t dst_slice_pitch, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if ((rc = check_buffer(src)) != CL_SUCCESS) return rc;
  if ((rc = check_buffer(dst)) != CL_SUCCESS) return rc;
  size_t sbr, sbs, shr, shs, sstart, sdummy, dbr, dbs, dhr, dhs, dstart, ddummy;
  if ((rc = rect_dims(src_origin, src_origin, region, src_row_pitch, src_slice_pitch, src_row_pitch, src_slice_pitch, src, &sbr, &sbs, &shr, &shs, &sstart,
                      &sdummy)) != CL_SUCCESS)
    return rc;
  size_t zero_origin[3] = {0, 0, 0};
  if ((rc = rect_dims(dst_origin, zero_origin, region, dst_row_pitch, dst_slice_pitch, dst_row_pitch, dst_slice_pitch, dst, &dbr, &dbs, &dhr, &dhs, &dstart,
                      &ddummy)) != CL_SUCCESS)
    return rc;
  if (mem_root(src) == mem_root(dst)) {
    size_t sa = mem_root_offset(src) + sstart, da = mem_root_offset(dst) + dstart;
    size_t ssz = (region[2] - 1) * sbs + (region[1] - 1) * sbr + region[0];
    size_t dsz = (region[2] - 1) * dbs + (region[1] - 1) * dbr + region[0];
    if (sa < da + dsz && da < sa + ssz) return CL_MEM_COPY_OVERLAP;
  }
  for (size_t z = 0; z < region[2]; ++z)
    for (size_t y = 0; y < region[1]; ++y) {
      size_t so = sstart + z * sbs + y * sbr;
      size_t dof = dstart + z * dbs + y * dbr;
      cl_copy(dst->host + dof, src->host + so, region[0]);
    }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_COPY_BUFFER_RECT, event);
}

CL_API_ENTRY void *CL_API_CALL clEnqueueMapBuffer(cl_command_queue q, cl_mem buffer, cl_bool blocking_map, cl_map_flags map_flags, size_t offset, size_t size,
                                                  cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event, cl_int *errcode_ret) {
  (void)blocking_map;
  if (event) *event = NULL;
  if (!q) { if (errcode_ret) *errcode_ret = CL_INVALID_COMMAND_QUEUE; return NULL; }
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) { if (errcode_ret) *errcode_ret = rc; return NULL; }
  if ((rc = check_buffer(buffer)) != CL_SUCCESS) { if (errcode_ret) *errcode_ret = rc; return NULL; }
  if (map_flags == 0 || (map_flags & ~(CL_MAP_READ | CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) ||
      ((map_flags & CL_MAP_READ) && (map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)))) {
    if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
    return NULL;
  }
  if ((map_flags & CL_MAP_READ) && (buffer->flags & CL_MEM_HOST_WRITE_ONLY)) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  if ((map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) && (buffer->flags & CL_MEM_HOST_READ_ONLY)) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  if (buffer->flags & CL_MEM_HOST_NO_ACCESS) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  if ((rc = check_region(buffer, offset, size)) != CL_SUCCESS) { if (errcode_ret) *errcode_ret = rc; return NULL; }
  buffer->map_count++;
  rc = finish_enqueue(q, CL_SUCCESS, CL_COMMAND_MAP_BUFFER, event);
  if (rc != CL_SUCCESS) { buffer->map_count--; if (errcode_ret) *errcode_ret = rc; return NULL; }
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return buffer->host + offset;
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueUnmapMemObject(cl_command_queue q, cl_mem memobj, void *mapped_ptr, cl_uint num_events_in_wait_list,
                                                       const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!memobj || !memobj->host) return CL_INVALID_MEM_OBJECT;
  if (!mapped_ptr) return CL_INVALID_VALUE;
  if (memobj->map_count == 0) return CL_INVALID_VALUE;
  if (img_is_image(memobj)) {
    int found = -1;
    for (int i = 0; i < memobj->img_nmaps; ++i)
      if (memobj->img_maps[i].ptr == (unsigned char *)mapped_ptr) { found = i; break; }
    if (found < 0) return CL_INVALID_VALUE;
    ClImgMap *mp = &memobj->img_maps[found];
    if (mp->flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) {
      ClImgView v;
      v.img = memobj; v.mip = mp->mip; v.x = mp->x; v.y = mp->y; v.z = mp->z; v.layer = mp->layer;
      v.w = mp->w; v.h = mp->h; v.slices = mp->slices;
      img_host_to_canon(memobj, &v, mp->ptr, mp->row_pitch, mp->slice_pitch);
    }
    tcos_cl_free(mp->ptr);
    for (int i = found; i + 1 < memobj->img_nmaps; ++i) memobj->img_maps[i] = memobj->img_maps[i + 1];
    memobj->img_nmaps--;
  }
  memobj->map_count--;
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_UNMAP_MEM_OBJECT, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueMigrateMemObjects(cl_command_queue q, cl_uint num_mem_objects, const cl_mem *mem_objects, cl_mem_migration_flags flags,
                                                           cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (num_mem_objects == 0 || !mem_objects) return CL_INVALID_VALUE;
  if (flags & ~(CL_MIGRATE_MEM_OBJECT_HOST | CL_MIGRATE_MEM_OBJECT_CONTENT_UNDEFINED)) return CL_INVALID_VALUE;
  for (cl_uint i = 0; i < num_mem_objects; ++i)
    if ((rc = check_buffer(mem_objects[i])) != CL_SUCCESS) return rc;
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_MIGRATE_MEM_OBJECTS, event);
}

CL_API_ENTRY cl_int CL_API_CALL clEnqueueMarkerWithWaitList(cl_command_queue q, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_MARKER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueBarrierWithWaitList(cl_command_queue q, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_BARRIER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueMarker(cl_command_queue q, cl_event *event) { return clEnqueueMarkerWithWaitList(q, 0, NULL, event); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWaitForEvents(cl_command_queue q, cl_uint num_events, const cl_event *event_list) {
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  if (num_events == 0) return CL_INVALID_VALUE;
  return check_wait_events(num_events, event_list);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueBarrier(cl_command_queue q) { return clEnqueueBarrierWithWaitList(q, 0, NULL, NULL); }
CL_API_ENTRY cl_int CL_API_CALL clEnqueueNativeKernel(cl_command_queue q, void (CL_CALLBACK *user_func)(void *), void *args, size_t cb_args, cl_uint num_mem_objects,
                                                     const cl_mem *mem_list, const void **args_mem_loc, cl_uint num_events_in_wait_list, const cl_event *event_wait_list,
                                                     cl_event *event) {
  (void)user_func; (void)args; (void)cb_args; (void)num_mem_objects; (void)mem_list; (void)args_mem_loc;
  (void)num_events_in_wait_list; (void)event_wait_list;
  if (event) *event = NULL;
  return q ? CL_INVALID_OPERATION : CL_INVALID_COMMAND_QUEUE;
}

/* ---- images -------------------------------------------------------------------------------------------------------------- */
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage(cl_context context, cl_mem_flags flags, const cl_image_format *image_format, const cl_image_desc *image_desc, void *host_ptr,
                                              cl_int *errcode_ret) {
  if (!context) { if (errcode_ret) *errcode_ret = CL_INVALID_CONTEXT; return NULL; }
  if (!image_format) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_FORMAT_DESCRIPTOR; return NULL; }
  if (!image_desc) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  if (flags & ~(cl_mem_flags)(CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY | CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR |
                              CL_MEM_COPY_HOST_PTR | CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) {
    if (errcode_ret) *errcode_ret = CL_INVALID_VALUE;
    return NULL;
  }
  if ((flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) && !host_ptr) { if (errcode_ret) *errcode_ret = CL_INVALID_HOST_PTR; return NULL; }
  if (host_ptr && !(flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR))) { if (errcode_ret) *errcode_ret = CL_INVALID_HOST_PTR; return NULL; }
  if (!img_format_valid(image_format->image_channel_order, image_format->image_channel_data_type)) {
    if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_FORMAT_DESCRIPTOR;
    return NULL;
  }
  if (!img_type_supported(image_desc->image_type)) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  if (image_desc->buffer || image_desc->num_samples != 0) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  int is_array = image_desc->image_type == CL_MEM_OBJECT_IMAGE1D_ARRAY || image_desc->image_type == CL_MEM_OBJECT_IMAGE2D_ARRAY;
  int is_3d = image_desc->image_type == CL_MEM_OBJECT_IMAGE3D;
  size_t w = image_desc->image_width, h = image_desc->image_height, d = image_desc->image_depth;
  size_t array_size = image_desc->image_array_size;
  if (w == 0) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  switch (image_desc->image_type) {
    case CL_MEM_OBJECT_IMAGE1D:
      if (h > 1 || d > 1 || array_size > 1) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
      h = 1; d = 1; array_size = 0;
      break;
    case CL_MEM_OBJECT_IMAGE1D_ARRAY:
      if (h > 1 || d > 1 || array_size == 0 || array_size > CL_IMG_MAX_ARRAY_SIZE) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
      h = 1; d = 1;
      break;
    case CL_MEM_OBJECT_IMAGE2D:
      if (h == 0 || d > 1 || array_size > 1) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
      d = 1; array_size = 0;
      break;
    case CL_MEM_OBJECT_IMAGE2D_ARRAY:
      if (h == 0 || d > 1 || array_size == 0 || array_size > CL_IMG_MAX_ARRAY_SIZE) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
      d = 1;
      break;
    case CL_MEM_OBJECT_IMAGE3D:
      if (h == 0 || d == 0 || array_size > 1) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
      array_size = 0;
      break;
    default:
      if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR;
      return NULL;
  }
  size_t max2 = g_vk.max_image_dim[1] ? g_vk.max_image_dim[1] : 4096;
  size_t max3 = g_vk.max_image_dim[2] ? g_vk.max_image_dim[2] : 2048;
  if (is_3d) {
    if (w > max3 || h > max3 || d > max3) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
  } else if (w > max2 || h > max2) {
    if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE;
    return NULL;
  }
  size_t max_dim = w > h ? w : h;
  if (d > max_dim) max_dim = d;
  cl_uint max_levels = 1;
  for (size_t md = max_dim; md > 1; md >>= 1) ++max_levels;
  if (image_desc->num_mip_levels > max_levels || image_desc->num_mip_levels > CL_IMG_MAX_MIPS) {
    if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR;
    return NULL;
  }
  cl_uint nmips = image_desc->num_mip_levels ? image_desc->num_mip_levels : 1;
  if (nmips > 1 && host_ptr) { if (errcode_ret) *errcode_ret = CL_INVALID_HOST_PTR; return NULL; }
  size_t layers = is_array ? array_size : 1;
  size_t total_texels = 0;
  for (cl_uint l = 0; l < nmips; ++l) {
    size_t mw = w, mh = h, md = d;
    for (cl_uint i = 0; i < l; ++i) {
      if (mw > 1) mw >>= 1;
      if (mh > 1) mh >>= 1;
      if (md > 1) md >>= 1;
    }
    size_t t = mw;
    if (mh && t > (size_t)-1 / mh) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
    t *= mh;
    if (md && t > (size_t)-1 / md) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
    t *= md;
    if (is_array) {
      if (layers && t > (size_t)-1 / layers) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
      t *= layers;
    }
    if (total_texels > (size_t)-1 - t) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
    total_texels += t;
  }
  if (total_texels > (size_t)8 * 1024 * 1024) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_SIZE; return NULL; }
  size_t total_bytes = CL_IMG_HDR_BYTES + total_texels * 16;
  size_t bpp = 0;
  { int cb = 0, nc = 0; img_format_params(image_format->image_channel_order, image_format->image_channel_data_type, &cb, 0, 0, &nc); bpp = (size_t)cb * (size_t)nc; }
  size_t row = image_desc->image_row_pitch ? image_desc->image_row_pitch : w * bpp;
  if (row < w * bpp || row % bpp) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  size_t slice_rows = (image_desc->image_type == CL_MEM_OBJECT_IMAGE1D_ARRAY) ? 1 : h;
  if (slice_rows && row > (size_t)-1 / slice_rows) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  size_t slice_min = row * slice_rows;
  size_t slice = image_desc->image_slice_pitch ? image_desc->image_slice_pitch : slice_min;
  if (image_desc->image_type == CL_MEM_OBJECT_IMAGE1D || image_desc->image_type == CL_MEM_OBJECT_IMAGE2D) {
    if (image_desc->image_slice_pitch != 0) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  }
  if (slice < slice_min || slice % row) { if (errcode_ret) *errcode_ret = CL_INVALID_IMAGE_DESCRIPTOR; return NULL; }
  cl_mem_flags base_flags = flags & ~(cl_mem_flags)(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR);
  cl_mem m = mem_create(context, base_flags, total_bytes, NULL, errcode_ret, NULL, 0);
  if (!m) return NULL;
  m->flags = flags;
  m->type = image_desc->image_type;
  m->fmt = *image_format;
  m->img_w = w; m->img_h = h; m->img_d = d;
  m->img_array_size = image_desc->image_type == CL_MEM_OBJECT_IMAGE1D_ARRAY || image_desc->image_type == CL_MEM_OBJECT_IMAGE2D_ARRAY ? array_size : 0;
  m->img_layers = layers;
  m->img_mip_levels = image_desc->num_mip_levels;
  m->img_nmips = nmips;
  m->img_row_pitch = row; m->img_slice_pitch = slice;
  cl_zero(m->host, total_bytes);
  size_t off = CL_IMG_HDR_BYTES;
  for (cl_uint l = 0; l < nmips; ++l) {
    img_wr_le(m->host + (size_t)l * 4, 4, (cl_uint)off);
    size_t mw, mh, md;
    img_mip_dims(m, l, &mw, &mh, &md);
    off += mw * mh * md * layers * 16;
  }
  if (host_ptr) {
    ClImgView v;
    v.img = m; v.mip = 0; v.x = 0; v.y = 0; v.z = 0; v.layer = 0;
    v.w = w;
    v.h = is_3d || image_desc->image_type == CL_MEM_OBJECT_IMAGE2D || image_desc->image_type == CL_MEM_OBJECT_IMAGE2D_ARRAY ? h : 1;
    v.slices = is_3d ? d : (is_array ? array_size : 1);
    img_host_to_canon(m, &v, (const unsigned char *)host_ptr, row, slice);
  }
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return m;
}
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage2D(cl_context context, cl_mem_flags flags, const cl_image_format *image_format, size_t image_width, size_t image_height,
                                                size_t image_row_pitch, void *host_ptr, cl_int *errcode_ret) {
  cl_image_desc desc;
  cl_zero(&desc, sizeof desc);
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width = image_width;
  desc.image_height = image_height;
  desc.image_row_pitch = image_row_pitch;
  return clCreateImage(context, flags, image_format, &desc, host_ptr, errcode_ret);
}
CL_API_ENTRY cl_mem CL_API_CALL clCreateImage3D(cl_context context, cl_mem_flags flags, const cl_image_format *image_format, size_t image_width, size_t image_height,
                                                size_t image_depth, size_t image_row_pitch, size_t image_slice_pitch, void *host_ptr, cl_int *errcode_ret) {
  cl_image_desc desc;
  cl_zero(&desc, sizeof desc);
  desc.image_type = CL_MEM_OBJECT_IMAGE3D;
  desc.image_width = image_width;
  desc.image_height = image_height;
  desc.image_depth = image_depth;
  desc.image_row_pitch = image_row_pitch;
  desc.image_slice_pitch = image_slice_pitch;
  return clCreateImage(context, flags, image_format, &desc, host_ptr, errcode_ret);
}
static cl_int img_pitch_check(cl_mem m, const ClImgView *v, size_t row_pitch, size_t slice_pitch, size_t *row_out, size_t *slice_out) {
  size_t bpp = img_bpp(m);
  size_t min_row = v->w * bpp;
  size_t row = row_pitch ? row_pitch : min_row;
  if (row < min_row || row % bpp) return CL_INVALID_VALUE;
  size_t min_slice = row * v->h;
  if (m->type == CL_MEM_OBJECT_IMAGE1D || m->type == CL_MEM_OBJECT_IMAGE2D) {
    if (slice_pitch != 0) return CL_INVALID_VALUE;
  }
  size_t slice = slice_pitch ? slice_pitch : min_slice;
  if (slice < min_slice || slice % row) return CL_INVALID_VALUE;
  if (row_out) *row_out = row;
  if (slice_out) *slice_out = slice;
  return CL_SUCCESS;
}
CL_API_ENTRY void *CL_API_CALL clEnqueueMapImage(cl_command_queue q, cl_mem image, cl_bool blocking_map, cl_map_flags map_flags, const size_t *origin, const size_t *region,
                                                 size_t *image_row_pitch, size_t *image_slice_pitch, cl_uint num_events_in_wait_list, const cl_event *event_wait_list,
                                                 cl_event *event, cl_int *errcode_ret) {
  (void)blocking_map;
  if (event) *event = NULL;
  if (!q) { if (errcode_ret) *errcode_ret = CL_INVALID_COMMAND_QUEUE; return NULL; }
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) { if (errcode_ret) *errcode_ret = rc; return NULL; }
  if (!img_is_image(image)) { if (errcode_ret) *errcode_ret = CL_INVALID_MEM_OBJECT; return NULL; }
  if (map_flags == 0 || (map_flags & ~(CL_MAP_READ | CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) ||
      ((map_flags & CL_MAP_READ) && (map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)))) { if (errcode_ret) *errcode_ret = CL_INVALID_VALUE; return NULL; }
  if ((map_flags & CL_MAP_READ) && (image->flags & CL_MEM_HOST_WRITE_ONLY)) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  if ((map_flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) && (image->flags & CL_MEM_HOST_READ_ONLY)) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  if (image->flags & CL_MEM_HOST_NO_ACCESS) { if (errcode_ret) *errcode_ret = CL_INVALID_OPERATION; return NULL; }
  ClImgView v;
  rc = img_view_parse(image, origin, region, &v);
  if (rc != CL_SUCCESS) { if (errcode_ret) *errcode_ret = rc; return NULL; }
  if (image->img_nmaps >= CL_IMG_MAPS) { if (errcode_ret) *errcode_ret = CL_OUT_OF_RESOURCES; return NULL; }
  size_t bpp = img_bpp(image);
  size_t row = v.w * bpp;
  size_t slice = row * v.h;
  size_t total = slice * v.slices;
  unsigned char *tmp = (unsigned char *)tcos_cl_alloc(total ? total : 1);
  if (!tmp) { if (errcode_ret) *errcode_ret = CL_OUT_OF_HOST_MEMORY; return NULL; }
  if (!(map_flags & CL_MAP_WRITE_INVALIDATE_REGION)) img_canon_to_host(image, &v, tmp, row, slice);
  ClImgMap *mp = &image->img_maps[image->img_nmaps++];
  mp->ptr = tmp; mp->size = total; mp->flags = map_flags;
  mp->mip = v.mip; mp->x = v.x; mp->y = v.y; mp->z = v.z; mp->layer = v.layer;
  mp->w = v.w; mp->h = v.h; mp->slices = v.slices;
  mp->row_pitch = row; mp->slice_pitch = slice;
  image->map_count++;
  rc = finish_enqueue(q, CL_SUCCESS, CL_COMMAND_MAP_IMAGE, event);
  if (rc != CL_SUCCESS) { image->map_count--; image->img_nmaps--; tcos_cl_free(tmp); if (errcode_ret) *errcode_ret = rc; return NULL; }
  if (image_row_pitch) *image_row_pitch = row;
  if (image_slice_pitch) *image_slice_pitch = (image->type == CL_MEM_OBJECT_IMAGE3D || image->type == CL_MEM_OBJECT_IMAGE2D_ARRAY || image->type == CL_MEM_OBJECT_IMAGE1D_ARRAY) ? slice : 0;
  if (errcode_ret) *errcode_ret = CL_SUCCESS;
  return tmp;
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueReadImage(cl_command_queue q, cl_mem image, cl_bool blocking_read, const size_t *origin, const size_t *region, size_t row_pitch,
                                                   size_t slice_pitch, void *ptr, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  (void)blocking_read;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!img_is_image(image)) return CL_INVALID_MEM_OBJECT;
  if (!ptr) return CL_INVALID_VALUE;
  if (image->flags & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  ClImgView v;
  if ((rc = img_view_parse(image, origin, region, &v)) != CL_SUCCESS) return rc;
  size_t row, slice;
  if ((rc = img_pitch_check(image, &v, row_pitch, slice_pitch, &row, &slice)) != CL_SUCCESS) return rc;
  img_canon_to_host(image, &v, (unsigned char *)ptr, row, slice);
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_READ_IMAGE, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueWriteImage(cl_command_queue q, cl_mem image, cl_bool blocking_write, const size_t *origin, const size_t *region,
                                                    size_t row_pitch, size_t slice_pitch, const void *ptr, cl_uint num_events_in_wait_list,
                                                    const cl_event *event_wait_list, cl_event *event) {
  (void)blocking_write;
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!img_is_image(image)) return CL_INVALID_MEM_OBJECT;
  if (!ptr) return CL_INVALID_VALUE;
  if (image->flags & (CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) return CL_INVALID_OPERATION;
  ClImgView v;
  if ((rc = img_view_parse(image, origin, region, &v)) != CL_SUCCESS) return rc;
  size_t row, slice;
  if ((rc = img_pitch_check(image, &v, row_pitch, slice_pitch, &row, &slice)) != CL_SUCCESS) return rc;
  img_host_to_canon(image, &v, (const unsigned char *)ptr, row, slice);
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_WRITE_IMAGE, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyImage(cl_command_queue q, cl_mem src, cl_mem dst, const size_t *src_origin, const size_t *dst_origin, const size_t *region,
                                                   cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!img_is_image(src) || !img_is_image(dst)) return CL_INVALID_MEM_OBJECT;
  if (src->fmt.image_channel_order != dst->fmt.image_channel_order || src->fmt.image_channel_data_type != dst->fmt.image_channel_data_type) return CL_IMAGE_FORMAT_MISMATCH;
  ClImgView sv, dv;
  if ((rc = img_view_parse(src, src_origin, region, &sv)) != CL_SUCCESS) return rc;
  if ((rc = img_view_parse(dst, dst_origin, region, &dv)) != CL_SUCCESS) return rc;
  if (sv.w != dv.w || sv.h != dv.h || sv.slices != dv.slices) return CL_INVALID_VALUE;
  if (img_views_overlap(&sv, &dv)) return CL_MEM_COPY_OVERLAP;
  int sarr = img_is_array(src), darr = img_is_array(dst);
  int s3d = src->type == CL_MEM_OBJECT_IMAGE3D, d3d = dst->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < sv.slices; ++s)
    for (size_t y = 0; y < sv.h; ++y)
      for (size_t x = 0; x < sv.w; ++x) {
        cl_uint px[4];
        img_canon_get(src, sv.mip, sarr ? sv.layer + s : 0, sv.x + x, sv.y + y, s3d ? sv.z + s : 0, px);
        img_canon_put(dst, dv.mip, darr ? dv.layer + s : 0, dv.x + x, dv.y + y, d3d ? dv.z + s : 0, px);
      }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_COPY_IMAGE, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueFillImage(cl_command_queue q, cl_mem image, const void *fill_color, const size_t *origin, const size_t *region,
                                                   cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!img_is_image(image)) return CL_INVALID_MEM_OBJECT;
  if (!fill_color) return CL_INVALID_VALUE;
  ClImgView v;
  if ((rc = img_view_parse(image, origin, region, &v)) != CL_SUCCESS) return rc;
  cl_uint px[4];
  cl_copy(px, fill_color, 16);
  int arr = img_is_array(image), is3d = image->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < v.slices; ++s)
    for (size_t y = 0; y < v.h; ++y)
      for (size_t x = 0; x < v.w; ++x)
        img_canon_put(image, v.mip, arr ? v.layer + s : 0, v.x + x, v.y + y, is3d ? v.z + s : 0, px);
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_FILL_IMAGE, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyImageToBuffer(cl_command_queue q, cl_mem src_image, cl_mem dst_buffer, const size_t *src_origin, const size_t *region,
                                                           size_t dst_offset, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (!img_is_image(src_image) || check_buffer(dst_buffer) != CL_SUCCESS) return CL_INVALID_MEM_OBJECT;
  ClImgView v;
  if ((rc = img_view_parse(src_image, src_origin, region, &v)) != CL_SUCCESS) return rc;
  size_t bpp = img_bpp(src_image);
  size_t row = v.w * bpp;
  size_t slice = row * v.h;
  size_t total = slice * v.slices;
  if (dst_offset > dst_buffer->size || total > dst_buffer->size - dst_offset) return CL_INVALID_VALUE;
  int arr = img_is_array(src_image), is3d = src_image->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < v.slices; ++s)
    for (size_t y = 0; y < v.h; ++y)
      for (size_t x = 0; x < v.w; ++x) {
        cl_uint px[4];
        img_canon_get(src_image, v.mip, arr ? v.layer + s : 0, v.x + x, v.y + y, is3d ? v.z + s : 0, px);
        img_encode_pixel(src_image, px, dst_buffer->host + dst_offset + s * slice + y * row + x * bpp);
      }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_COPY_IMAGE_TO_BUFFER, event);
}
CL_API_ENTRY cl_int CL_API_CALL clEnqueueCopyBufferToImage(cl_command_queue q, cl_mem src_buffer, cl_mem dst_image, size_t src_offset, const size_t *dst_origin,
                                                           const size_t *region, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event) {
  if (event) *event = NULL;
  if (!q) return CL_INVALID_COMMAND_QUEUE;
  cl_int rc = check_wait_events(num_events_in_wait_list, event_wait_list);
  if (rc != CL_SUCCESS) return rc;
  if (check_buffer(src_buffer) != CL_SUCCESS || !img_is_image(dst_image)) return CL_INVALID_MEM_OBJECT;
  ClImgView v;
  if ((rc = img_view_parse(dst_image, dst_origin, region, &v)) != CL_SUCCESS) return rc;
  size_t bpp = img_bpp(dst_image);
  size_t row = v.w * bpp;
  size_t slice = row * v.h;
  size_t total = slice * v.slices;
  if (src_offset > src_buffer->size || total > src_buffer->size - src_offset) return CL_INVALID_VALUE;
  int arr = img_is_array(dst_image), is3d = dst_image->type == CL_MEM_OBJECT_IMAGE3D;
  for (size_t s = 0; s < v.slices; ++s)
    for (size_t y = 0; y < v.h; ++y)
      for (size_t x = 0; x < v.w; ++x) {
        cl_uint px[4];
        img_decode_pixel(dst_image, src_buffer->host + src_offset + s * slice + y * row + x * bpp, px);
        img_canon_put(dst_image, v.mip, arr ? v.layer + s : 0, v.x + x, v.y + y, is3d ? v.z + s : 0, px);
      }
  return finish_enqueue(q, CL_SUCCESS, CL_COMMAND_COPY_BUFFER_TO_IMAGE, event);
}

/* ---- SVM and extension entry points -------------------------------------------------------------------------------------- */
CL_API_ENTRY void *CL_API_CALL clSVMAlloc(cl_context context, cl_svm_mem_flags flags, size_t size, cl_uint alignment) {
  (void)context; (void)flags; (void)size; (void)alignment;
  return NULL;
}
CL_API_ENTRY void CL_API_CALL clSVMFree(cl_context context, void *svm_pointer) {
  (void)context; (void)svm_pointer;
}
CL_API_ENTRY void *CL_API_CALL clGetExtensionFunctionAddressForPlatform(cl_platform_id platform, const char *func_name) {
  (void)platform; (void)func_name;
  return NULL;
}
CL_API_ENTRY void *CL_API_CALL clGetExtensionFunctionAddress(const char *func_name) {
  (void)func_name;
  return NULL;
}
CL_API_ENTRY cl_int CL_API_CALL clSetPrintfCallback(cl_context context, void (CL_CALLBACK *pfn_notify)(cl_context, cl_uint, const char *, void *), void *user_data) {
  (void)pfn_notify; (void)user_data;
  return context ? CL_SUCCESS : CL_INVALID_CONTEXT;
}
