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

// The kernel-to-user interface of nouveau (docs/Hardware/Nvidia/MemoryAndFifo.md section 17), as the Linux DRM emulation of this OS
// needs it to run Mesa's NVIDIA drivers unchanged: the ioctl numbers and the exact structure layouts, and every rule of the document for
// GETPARAM, CHANNEL_ALLOC, GEM_NEW / GEM_INFO / GEM_CPU_PREP, VM_INIT, the VM_BIND header and syncs, EXEC (with its GPFIFO entries),
// SVM_BIND headers and GET_ZCULL_INFO. GEM_PUSHBUF is in NvMemFifoUapiPushbuf.hpp, the VM_BIND operations in NvMemFifoUapiVm.hpp.
//
// Errors are the Linux errno values the document gives (NvMemFifoErrno, positive here; the ioctl returns the negated value). Where the
// document leaves a rule open, the decision is listed in the status file under "Open gaps". Nothing here copies to or from user memory:
// the caller copies a structure in with nvmf_uapi_load and out with nvmf_uapi_store, so a structure is never read twice from user memory.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "the nouveau structures are little-endian and copied as bytes");

// The Linux errno values of section 17.
enum class NvMemFifoErrno : int32_t {
  Ok = 0,
  Enoent = 2,
  Enomem = 12,
  Efault = 14,
  Ebusy = 16,
  Enodev = 19,
  Einval = 22,
  Enospc = 28,
  Enosys = 38,
};
const char* nvmf_errno_name(NvMemFifoErrno error);

// ---- Ioctls (17.1) ----

inline constexpr uint32_t kNvmfDrmCommandBase = 0x40;
inline constexpr uint32_t kNvmfDrmEventNvif = 0x80000000u;   // DRM_NOUVEAU_EVENT_NVIF

enum class NvMemFifoIoctl : uint8_t {
  GetParam = 0x00, SetParam = 0x01, ChannelAlloc = 0x02, ChannelFree = 0x03, GrObjAlloc = 0x04, NotifierObjAlloc = 0x05,
  GpuObjFree = 0x06, Nvif = 0x07, SvmInit = 0x08, SvmBind = 0x09, VmInit = 0x10, VmBind = 0x11, Exec = 0x12, GetZcullInfo = 0x13,
  GemNew = 0x40, GemPushbuf = 0x41, GemCpuPrep = 0x42, GemCpuFini = 0x43, GemInfo = 0x44,
};

// Linux _IOC directions: write = user to kernel, read = kernel to user.
enum class NvMemFifoIoctlDirection : uint8_t { None = 0, Write = 1, Read = 2, ReadWrite = 3 };

struct NvMemFifoIoctlInfo {
  NvMemFifoIoctl number;
  const char* name;
  NvMemFifoIoctlDirection direction;
  uint16_t size;           // the structure's size; 0 for the deprecated and internal ioctls the document gives no structure for
  bool offered;            // false: deprecated (SETPARAM, GROBJ_ALLOC, NOTIFIEROBJ_ALLOC, GPUOBJ_FREE) or NVIF, answered -EINVAL
};

// The row of table 17.1 for a driver ioctl number (0x00-0x44), or null for a number the table does not list.
const NvMemFifoIoctlInfo* nvmf_ioctl_info(uint32_t number);
// The full Linux ioctl request code: direction << 30 | size << 16 | 'd' << 8 | (DRM_COMMAND_BASE + number). Zero for an ioctl without a
// structure.
uint32_t nvmf_ioctl_code(const NvMemFifoIoctlInfo& info);
// Decodes a request code: the ioctl it names when type, number, direction and size all match an offered row of table 17.1. Einval for
// anything else (another type, a deprecated or unknown number, a size or direction that differs).
[[nodiscard]] NvMemFifoErrno nvmf_ioctl_decode(uint32_t code, const NvMemFifoIoctlInfo** out);

// ---- Structures (17.1-17.5), exactly as the uAPI lays them out ----

struct NvMemFifoUapiGetParam { uint64_t param; uint64_t value; };
struct NvMemFifoUapiSubchannel { uint32_t handle; uint32_t grclass; };
struct NvMemFifoUapiChannelAlloc {
  uint32_t fb_ctxdma_handle;
  uint32_t tt_ctxdma_handle;
  int32_t channel;
  uint32_t pushbuf_domains;
  uint32_t notifier_handle;
  NvMemFifoUapiSubchannel subchan[8];
  uint32_t nr_subchan;
};
struct NvMemFifoUapiChannelFree { int32_t channel; };
struct NvMemFifoUapiNotifierObjAlloc { uint32_t channel; uint32_t handle; uint32_t size; uint32_t offset; };
struct NvMemFifoUapiSvmInit { uint64_t unmanaged_addr; uint64_t unmanaged_size; };
struct NvMemFifoUapiSvmBind {
  uint64_t header;
  uint64_t va_start;
  uint64_t va_end;
  uint64_t npages;
  uint64_t stride;
  uint64_t result;
  uint64_t reserved0;
  uint64_t reserved1;
};
struct NvMemFifoUapiVmInit { uint64_t kernel_managed_addr; uint64_t kernel_managed_size; };
struct NvMemFifoUapiVmBind {
  uint32_t op_count;
  uint32_t flags;
  uint32_t wait_count;
  uint32_t sig_count;
  uint64_t wait_ptr;
  uint64_t sig_ptr;
  uint64_t op_ptr;
};
struct NvMemFifoUapiVmBindOp {
  uint32_t op;
  uint32_t flags;
  uint32_t handle;
  uint32_t pad;
  uint64_t addr;
  uint64_t bo_offset;
  uint64_t range;
};
struct NvMemFifoUapiSync { uint32_t flags; uint32_t handle; uint64_t timeline_value; };
struct NvMemFifoUapiExec {
  uint32_t channel;
  uint32_t push_count;
  uint32_t wait_count;
  uint32_t sig_count;
  uint64_t wait_ptr;
  uint64_t sig_ptr;
  uint64_t push_ptr;
};
struct NvMemFifoUapiExecPush { uint64_t va; uint32_t va_len; uint32_t flags; };
// Twelve u32 in the order of 17.5: width/height alignment, aliquots, region header sizes, subregion count and alignment, ctxsw size and
// alignment.
struct NvMemFifoUapiZcullInfo {
  uint32_t width_align_pixels;
  uint32_t height_align_pixels;
  uint32_t pixel_squares_by_aliquots;
  uint32_t aliquot_total;
  uint32_t zcull_region_byte_multiplier;
  uint32_t zcull_region_header_size;
  uint32_t zcull_subregion_header_size;
  uint32_t subregion_count;
  uint32_t subregion_width_align_pixels;
  uint32_t subregion_height_align_pixels;
  uint32_t ctxsw_size;
  uint32_t ctxsw_align;
};
struct NvMemFifoUapiGemInfo {
  uint32_t handle;
  uint32_t domain;
  uint64_t size;
  uint64_t offset;
  uint64_t map_handle;
  uint32_t tile_mode;
  uint32_t tile_flags;
};
struct NvMemFifoUapiGemNew { NvMemFifoUapiGemInfo info; uint32_t channel_hint; uint32_t align; };
struct NvMemFifoUapiPresumed { uint32_t valid; uint32_t domain; uint64_t offset; };
struct NvMemFifoUapiPushbufBo {
  uint64_t user_priv;
  uint32_t handle;
  uint32_t read_domains;
  uint32_t write_domains;
  uint32_t valid_domains;
  NvMemFifoUapiPresumed presumed;
};
struct NvMemFifoUapiPushbufReloc {
  uint32_t reloc_bo_index;
  uint32_t reloc_bo_offset;
  uint32_t bo_index;
  uint32_t flags;
  uint32_t data;
  uint32_t vor;
  uint32_t tor;
};
struct NvMemFifoUapiPushbufPush { uint32_t bo_index; uint32_t pad; uint64_t offset; uint64_t length; };
struct NvMemFifoUapiGemPushbuf {
  uint32_t channel;
  uint32_t nr_buffers;
  uint64_t buffers;
  uint32_t nr_relocs;
  uint32_t nr_push;
  uint64_t relocs;
  uint64_t push;
  uint32_t suffix0;
  uint32_t suffix1;
  uint64_t vram_available;
  uint64_t gart_available;
};
struct NvMemFifoUapiCpuPrep { uint32_t handle; uint32_t flags; };
struct NvMemFifoUapiCpuFini { uint32_t handle; };

static_assert(sizeof(NvMemFifoUapiGetParam) == 16);
static_assert(sizeof(NvMemFifoUapiChannelAlloc) == 88 && offsetof(NvMemFifoUapiChannelAlloc, subchan) == 20 &&
              offsetof(NvMemFifoUapiChannelAlloc, nr_subchan) == 84);
static_assert(sizeof(NvMemFifoUapiChannelFree) == 4);
static_assert(sizeof(NvMemFifoUapiNotifierObjAlloc) == 16);
static_assert(sizeof(NvMemFifoUapiSvmInit) == 16);
static_assert(sizeof(NvMemFifoUapiSvmBind) == 64);
static_assert(sizeof(NvMemFifoUapiVmInit) == 16);
static_assert(sizeof(NvMemFifoUapiVmBind) == 40 && offsetof(NvMemFifoUapiVmBind, wait_ptr) == 16);
static_assert(sizeof(NvMemFifoUapiVmBindOp) == 40 && offsetof(NvMemFifoUapiVmBindOp, addr) == 16);
static_assert(sizeof(NvMemFifoUapiSync) == 16);
static_assert(sizeof(NvMemFifoUapiExec) == 40 && offsetof(NvMemFifoUapiExec, wait_ptr) == 16);
static_assert(sizeof(NvMemFifoUapiExecPush) == 16);
static_assert(sizeof(NvMemFifoUapiZcullInfo) == 48);
static_assert(sizeof(NvMemFifoUapiGemInfo) == 40 && offsetof(NvMemFifoUapiGemInfo, tile_mode) == 32);
static_assert(sizeof(NvMemFifoUapiGemNew) == 48);
static_assert(sizeof(NvMemFifoUapiPushbufBo) == 40 && offsetof(NvMemFifoUapiPushbufBo, presumed) == 24);
static_assert(sizeof(NvMemFifoUapiPushbufReloc) == 28);
static_assert(sizeof(NvMemFifoUapiPushbufPush) == 24);
static_assert(sizeof(NvMemFifoUapiGemPushbuf) == 64 && offsetof(NvMemFifoUapiGemPushbuf, suffix0) == 40 &&
              offsetof(NvMemFifoUapiGemPushbuf, vram_available) == 48);
static_assert(sizeof(NvMemFifoUapiCpuPrep) == 8);
static_assert(sizeof(NvMemFifoUapiCpuFini) == 4);

// A structure from bytes copied in from user memory: false unless `bytes` is exactly its size.
template <class T>
[[nodiscard]] bool nvmf_uapi_load(ConstByteView bytes, T* out) {
  if (bytes.size() != sizeof(T)) [[unlikely]] return false;
  return bytes_of(*out).copy_from(bytes);
}
// A structure into the bytes copied back out: false unless `bytes` is exactly its size.
template <class T>
[[nodiscard]] bool nvmf_uapi_store(const T& value, ByteView bytes) {
  if (bytes.size() != sizeof(T)) [[unlikely]] return false;
  return bytes.copy_from(bytes_of(value));
}
// Element `index` of an array of structures copied in as bytes (the buffers, relocs and pushes of GEM_PUSHBUF, the ops of VM_BIND, ...).
template <class T>
[[nodiscard]] bool nvmf_uapi_element(ConstByteView array, uint64_t index, T* out) {
  if (index >= array.size() / sizeof(T)) [[unlikely]] return false;
  return bytes_of(*out).copy_from(array.subview(index * sizeof(T), sizeof(T)));
}

// ---- Memory domains (17.3) ----

inline constexpr uint32_t kNvmfDomainCpu = 0x01;
inline constexpr uint32_t kNvmfDomainVram = 0x02;
inline constexpr uint32_t kNvmfDomainGart = 0x04;
inline constexpr uint32_t kNvmfDomainMappable = 0x08;
inline constexpr uint32_t kNvmfDomainCoherent = 0x10;
inline constexpr uint32_t kNvmfDomainNoShare = 0x20;
inline constexpr uint32_t kNvmfDomainAll = 0x3f;
inline constexpr uint32_t kNvmfTileNonContig = 0x8;

// ---- GETPARAM (17.2) ----

enum class NvMemFifoBusType : uint8_t { Agp = 0, Pci = 1, Pcie = 2, Soc = 3 };

enum : uint64_t {
  kNvmfParamPciVendor = 3, kNvmfParamPciDevice = 4, kNvmfParamBusType = 5, kNvmfParamFbSize = 8, kNvmfParamAgpSize = 9,
  kNvmfParamChipsetId = 11, kNvmfParamVmVramBase = 12, kNvmfParamGraphUnits = 13, kNvmfParamPtimerTime = 14, kNvmfParamHasBoUsage = 15,
  kNvmfParamHasPageflip = 16, kNvmfParamExecPushMax = 17, kNvmfParamVramBarSize = 18, kNvmfParamVramUsed = 19, kNvmfParamHasVmaTilemode = 20,
};

// What GETPARAM reports that the family unit knows and this unit does not. The values are read when asked, so the timer and the VRAM in
// use are current.
class INvMemFifoUapiDevice {
 public:
  virtual uint16_t pci_vendor() const = 0;
  virtual uint16_t pci_device() const = 0;
  virtual NvMemFifoBusType bus_type() const = 0;     // IGPs report the bus they sit on (PCI or PCIe)
  virtual uint64_t vram_for_buffers() const = 0;     // FB_SIZE
  virtual uint64_t gart_for_buffers() const = 0;     // AGP_SIZE
  virtual uint64_t bar1_bytes() const = 0;           // VRAM_BAR_SIZE
  virtual uint64_t vram_in_use() const = 0;          // VRAM_USED
  virtual uint64_t gpu_time_ns() = 0;                // PTIMER_TIME
  // GRAPH_UNITS in the format of the generation (the chip documents); empty when the family unit cannot read PGRAPH.
  virtual Optional<uint64_t> graph_units() = 0;

 protected:
  constexpr INvMemFifoUapiDevice() = default;
  ~INvMemFifoUapiDevice() = default;
};

// EXEC_PUSH_MAX: ib_max / 2 - 1 with ib_max = 1023 on GPFIFO channels (510); 0 before NV50.
uint32_t nvmf_uapi_exec_push_max(const NvMemFifoChip& chip);
// The value of a GETPARAM parameter; Einval for an unknown parameter (and for GRAPH_UNITS when the device cannot give it).
[[nodiscard]] NvMemFifoErrno nvmf_uapi_getparam(const NvMemFifoChip& chip, INvMemFifoUapiDevice& device, uint64_t param, uint64_t* value);

// ---- CHANNEL_ALLOC (17.3) ----

enum class NvMemFifoUapiEngine : uint8_t { Gr, Mspdec, Msppp, Msvld, Ce, Nvdec };
inline constexpr uint32_t kNvmfUapiEngineCount = 6;
inline constexpr uint32_t nvmf_uapi_engine_bit(NvMemFifoUapiEngine engine) { return 1u << static_cast<uint32_t>(engine); }

// The engine (runlist) a CHANNEL_ALLOC asks for. `engines_with_runlist` has nvmf_uapi_engine_bit set for each engine the GPU has a
// runlist for (before Kepler: GR only). Enosys for an unknown Kepler engine selector, Einval for a ~0 handle in another place or an engine
// without a runlist.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_channel_engine(const NvMemFifoChip& chip, uint32_t fb_ctxdma_handle, uint32_t tt_ctxdma_handle,
                                                      uint32_t engines_with_runlist, NvMemFifoUapiEngine* out);

struct NvMemFifoUapiChannelReply {
  uint32_t channel = 0;             // the hardware channel id
  uint32_t ring_domain = 0;         // before NV50: the domain of the kernel's ring (kNvmfDomainVram or kNvmfDomainGart)
  uint32_t notifier_handle = 0;     // the GEM handle of the 4 KiB GART notifier buffer
  uint32_t software_handle = 0;     // NV04 class (before Celsius): the handle of the software object bound to subchannel 1
};
inline constexpr uint32_t kNvmfSoftwareClass = 0x506e;
// Fills the output fields of CHANNEL_ALLOC (channel, pushbuf_domains, notifier_handle, subchan, nr_subchan); the input handles stay.
// Einval for a channel id the chip cannot use or a ring domain that is neither VRAM nor GART.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_channel_reply(const NvMemFifoChip& chip, const NvMemFifoUapiChannelReply& reply,
                                                     NvMemFifoUapiChannelAlloc* out);

// ---- The client (17.3, 17.4) ----

inline constexpr uint64_t kNvmfUapiVaEnd = uint64_t{1} << 47;

// One DRM file's choice between the legacy interface and VM_BIND/EXEC. VM_INIT must come before the first buffer or channel; the first
// buffer or channel without it fixes the client on the legacy interface for good. Not synchronized: the DRM file's lock serializes.
class NvMemFifoUapiClient {
 public:
  enum class Mode : uint8_t { Undecided, Legacy, VmBind };

  explicit NvMemFifoUapiClient(const NvMemFifoChip& chip) : chip_(chip) {}

  // Enosys after a buffer or channel was created, before NV50, or a second time; Einval for a range that overflows or ends above the VA
  // space (2^47, or the chip's VA bits when fewer).
  [[nodiscard]] NvMemFifoErrno vm_init(const NvMemFifoUapiVmInit& args);
  void buffer_created() { decide(); }
  void channel_created() { decide(); }

  Mode mode() const { return mode_; }
  bool vm_bind_enabled() const { return mode_ == Mode::VmBind; }
  uint64_t va_end() const;                                   // the end of the client's VA space
  uint64_t kernel_start() const { return kernel_start_; }
  uint64_t kernel_end() const { return kernel_end_; }
  // Whether [addr, addr + range) is a non-empty range inside the VA space and outside the kernel range.
  bool user_range(uint64_t addr, uint64_t range) const;

 private:
  void decide() {
    if (mode_ == Mode::Undecided) mode_ = Mode::Legacy;
  }
  NvMemFifoChip chip_;
  Mode mode_ = Mode::Undecided;
  uint64_t kernel_start_ = 0;
  uint64_t kernel_end_ = 0;
};

// ---- GEM_NEW and GEM_INFO (17.3) ----

// What one GPU page size can map (9.5: V may map VRAM, H host memory, C may be compressed).
struct NvMemFifoUapiPageCaps {
  bool exists = false;
  bool vram = false;
  bool host = false;
  bool compress = false;
};
// `big_page_bytes` is the big page size of GF100-GM20x (64 or 128 KiB); ignored by the other formats.
NvMemFifoUapiPageCaps nvmf_uapi_page_caps(const NvMemFifoChip& chip, uint32_t big_page_bytes, uint8_t page_shift);

// A buffer as GEM_NEW decided it.
struct NvMemFifoUapiBufferLayout {
  uint32_t domains = 0;          // the domain bits as given (placement and flags)
  uint64_t size = 0;             // rounded up to the page size
  uint64_t align = 0;            // the placement alignment: at least the page size
  uint8_t page_shift = 12;       // the GPU page size chosen
  uint8_t kind = 0;              // NV50+: the kind written into the PTEs (after a GF100+ compression fallback)
  uint8_t requested_kind = 0;
  uint8_t nv50_comp = 0;         // NV50 family: compression mode
  bool compressed = false;       // compression tags must back the buffer
  bool noncontig = false;
  uint8_t legacy_tiling = 0;     // NV04-NV4x: [2:0] 16-bpp, 32-bpp, zeta
  uint32_t tile_mode = 0;
};

// Validates GEM_NEW and picks the page size and kind: the largest page size that supports every requested placement domain (VRAM:
// VRAM-capable, GART: host-capable), the requested compression (only where `compression_available`, i.e. tags can be allocated) and is
// not larger than the buffer. A GF100+ compressed kind falls back to its uncompressed kind when no compression-capable size fits; an NV50
// compression request that cannot be honoured is refused. Einval for a zero size, an unknown domain bit, no placement domain, an
// alignment that is not a power of two, a tile_flags bit the generation does not define, or an invalid kind.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_gem_new(const NvMemFifoChip& chip, const NvMemFifoUapiGemNew& args, uint32_t big_page_bytes,
                                               bool compression_available, NvMemFifoUapiBufferLayout* out);
// tile_flags as GEM_INFO rebuilds them: the kind in [15:8] (GF100+) or [14:8] with the compression in [17:16] (NV50), the tiling bits
// (NV04-NV4x), and NONCONTIG.
uint32_t nvmf_uapi_tile_flags(const NvMemFifoChip& chip, const NvMemFifoUapiBufferLayout& layout);
// Fills a GEM_INFO (and GEM_NEW) reply. `placement_domain` is where the buffer is now (kNvmfDomainVram or kNvmfDomainGart), `gpu_va` its
// VA in the client's default address space (0 if none), `map_handle` its mmap offset.
void nvmf_uapi_gem_info(const NvMemFifoChip& chip, uint32_t handle, uint32_t placement_domain, const NvMemFifoUapiBufferLayout& layout,
                        uint64_t gpu_va, uint64_t map_handle, NvMemFifoUapiGemInfo* out);

// ---- GEM_CPU_PREP (17.3) ----

inline constexpr uint32_t kNvmfCpuPrepNoWait = 0x1;
inline constexpr uint32_t kNvmfCpuPrepWrite = 0x4;
struct NvMemFifoUapiCpuWait {
  bool no_wait = false;      // answer Ebusy instead of waiting
  bool for_write = false;    // wait for the GPU's readers too, not only its writers
};
NvMemFifoUapiCpuWait nvmf_uapi_cpu_prep(const NvMemFifoUapiCpuPrep& args);
// The answer once the caller knows whether the GPU still uses the buffer in the way `wait` names: Ok when idle, Ebusy when busy and
// NOWAIT was given. With waiting, the caller waits and then calls this with busy = false.
[[nodiscard]] inline NvMemFifoErrno nvmf_uapi_cpu_prep_result(const NvMemFifoUapiCpuWait& wait, bool busy) {
  return busy && wait.no_wait ? NvMemFifoErrno::Ebusy : NvMemFifoErrno::Ok;
}

// ---- Syncs, VM_BIND header, EXEC (17.4) ----

enum class NvMemFifoSyncType : uint8_t { Binary = 0, Timeline = 1 };
inline constexpr uint32_t kNvmfSyncTypeMask = 0xf;
// Einval for a type other than binary or timeline, or a flag bit outside [3:0]. The syncobj handle is looked up by the DRM layer.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_check_sync(const NvMemFifoUapiSync& sync, NvMemFifoSyncType* type);

inline constexpr uint32_t kNvmfVmBindRunAsync = 0x1;
inline constexpr uint32_t kNvmfVmBindOpMap = 0;
inline constexpr uint32_t kNvmfVmBindOpUnmap = 1;
inline constexpr uint32_t kNvmfVmBindSparse = 0x100;
// The VM_BIND header: Enosys unless the client chose VM_BIND; Einval for an unknown flag, or syncs without RUN_ASYNC.
[[nodiscard]] NvMemFifoErrno nvmf_uapi_check_vm_bind(const NvMemFifoUapiClient& client, const NvMemFifoUapiVmBind& args);

inline constexpr uint32_t kNvmfExecNoPrefetch = 0x1;

enum class NvMemFifoUapiChannelState : uint8_t { Unknown, Alive, Killed };

// Builds the GPFIFO entries of a list of pushes: one entry per push, with SET_PB_SEGMENT_EXTENDED_BASE control entries before a push whose
// address needs bits 40 and up (Volta and later, VA bits 40-56) and one at the end that sets the base back to 0 for the kernel's own
// entries. Before Volta an address at or above 2^40 is refused.
class NvMemFifoUapiGpBuilder {
 public:
  NvMemFifoUapiGpBuilder(const NvMemFifoChip& chip, ArrayView<NvMemFifoGpEntry> out) : chip_(chip), out_(out) {}
  // Einval for an empty or misaligned push, one longer than 0x7fffff bytes, or one crossing the end of the VA bits; Enospc when `out` is
  // full.
  [[nodiscard]] NvMemFifoErrno add(uint64_t va, uint64_t bytes, bool no_prefetch);
  [[nodiscard]] NvMemFifoErrno finish();
  uint64_t count() const { return count_; }
  // The most entries `pushes` pushes can need.
  static uint64_t worst_case(uint64_t pushes) { return pushes * 2 + 1; }

 private:
  [[nodiscard]] NvMemFifoErrno emit(const NvMemFifoGpEntry& entry);
  NvMemFifoChip chip_;
  ArrayView<NvMemFifoGpEntry> out_;
  uint64_t count_ = 0;
  uint32_t base_ = 0;
};

// The rules of EXEC, in the document's order: Enosys when the client did not VM_INIT or the chip has no GPFIFO channels, Enoent for an
// unknown channel, Enodev for a channel recovery killed, Einval for too many pushes, a push too long or a flag bit other than NO_PREFETCH.
// The syncs are checked with nvmf_uapi_check_sync. On Ok, `entries` holds the GPFIFO entries (sized NvMemFifoUapiGpBuilder::worst_case).
[[nodiscard]] NvMemFifoErrno nvmf_uapi_exec(const NvMemFifoChip& chip, const NvMemFifoUapiClient& client, NvMemFifoUapiChannelState channel,
                                            const NvMemFifoUapiExec& args, ArrayView<const NvMemFifoUapiExecPush> pushes,
                                            ArrayView<NvMemFifoGpEntry> entries, uint64_t* entry_count);

// ---- SVM (17.4) ----

struct NvMemFifoUapiSvmCommand {
  uint8_t command = 0;       // 0 MIGRATE
  uint8_t priority = 0;
  uint32_t target = 0;       // 0x80000000 GPU VRAM
};
inline constexpr uint32_t kNvmfSvmTargetVram = 0x80000000u;
// Decodes and checks an SVM_BIND header and range: Einval for a command other than MIGRATE, a target other than VRAM, header bits above
// 47, reserved words that are not 0, or an empty range or one not aligned to the CPU page size. Running the migration needs the CPU
// page-table mirroring the kernel's memory manager does not have (status file, open gaps).
[[nodiscard]] NvMemFifoErrno nvmf_uapi_check_svm_bind(const NvMemFifoUapiSvmBind& args, uint64_t cpu_page_bytes, NvMemFifoUapiSvmCommand* out);

}  // namespace hardware::nv_memfifo
