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

// Host test of the shared kernel-to-user layer (AmdgpuCore.md 17, Uapi.md, Kfd.md): spot values of the generated tables typed from
// the two documents (request codes, constants, enumerations, structure sizes and offsets), field reads and writes (widths, sign
// extension, arrays, truncated buffers, nested members), the ioctl plans of /dev/kfd and the render node with older and newer
// structure sizes, the argument buffer, the device-info flags, the tiling macros, and INFO READ_MMR_REG (decode, broadcast, bounds,
// allow list, short return buffer, every bit of the request flipped).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

using namespace hardware::amd_core;
namespace drm = hardware::amd_core::uapi::drm;
namespace kfd = hardware::amd_core::uapi::kfd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ByteView bv(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }
ConstByteView cv(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

void put(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get(const std::vector<uint8_t>& b, size_t at, int bytes) {
  uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}

void test_tables() {
  // Request codes as Kfd.md lists them.
  CHECK(kfd::kAmdkfdIocGetVersion == 0x80084B01u);
  CHECK(kfd::kAmdkfdIocCreateQueue == 0xC0604B02u);
  CHECK(kfd::kAmdkfdIocGetProcessApertures == 0x81904B06u);
  CHECK(kfd::kAmdkfdIocCreateProcess == 0x00004B27u);
  CHECK(kfd::kAmdkfdIocProfiler == 0xC0104B28u);
  CHECK(sizeof(kfd::kIoctls) / sizeof(kfd::kIoctls[0]) == 40);
  CHECK(kfd::kKfdIoctlMajorVersion == 1 && kfd::kKfdIoctlMinorVersion == 23);
  CHECK(kfd::kKfdSignalEventLimit == 4096);
  CHECK(kfd::kKfdIocAllocMemFlagsWritable == 0x80000000u);
  CHECK(kfd::kHsaIolinkFlagsNoAtomics32Bit == 4 && kfd::kHsaIolinkFlagsNoAtomics64Bit == 8);
  CHECK(kfd::kHsaDbgReserved == 0xFFFFFFFFFFFFF000ull);
  // KFD_EC_MASK(code) = bit code - 1.
  CHECK(kfd::kKfdEcMaskProcess == ((1ull << (0x30 - 1)) | (1ull << (0x31 - 1))));
  CHECK(kfd::kfd_dbg_trap_exception_code::kEcQueueNew == 0x1F);
  CHECK(kfd::kfd_ioctl_svm_location::kKfdIoctlSvmLocationUndefined == 0xFFFFFFFFu);
  CHECK(kfd::kfd_ioctl_create_queue_args::kSize == 96);
  CHECK(kfd::kfd_ioctl_create_queue_args::metadata_ring_size.offset == 0x5C);
  CHECK(kfd::kfd_ioctl_get_process_apertures_args::process_apertures.count == 7);
  CHECK(kfd::kfd_ioctl_get_process_apertures_args::process_apertures.element == 56);
  CHECK(kfd::kfd_ioctl_svm_args::attrs.count == 0 && kfd::kfd_ioctl_svm_args::attrs.offset == 0x18);
  CHECK(kfd::kfd_event_data::kSize == 48 && kfd::kfd_event_data::event_id.offset == 0x28);

  // The render node: DRM_IOWR('d', 0x40 + nr, size).
  CHECK(drm::kDrmIoctlAmdgpuGemCreate == 0xC0206440u);
  CHECK(drm::kDrmIoctlAmdgpuCs == 0xC0186444u);
  CHECK(drm::kDrmIoctlAmdgpuInfo == 0x40206445u);      // DRM_IOW
  CHECK(drm::kDrmIoctlAmdgpuGemVa == 0x40406448u);
  CHECK(drm::kDrmIoctlAmdgpuGemMetadata == 0xC1206446u);
  CHECK(drm::kDrmIoctlAmdgpuUserq == 0xC0486456u);
  CHECK(sizeof(drm::kIoctls) / sizeof(drm::kIoctls[0]) == 22);
  CHECK(drm::kAmdgpuGemDomainMask == 0x7F);
  CHECK(drm::kAmdgpuGemCreateGfx12Dcc == (1u << 16));
  CHECK(drm::kAmdgpuIdsFlagsModeMask == 0x300 && drm::kAmdgpuIdsFlagsModeShift == 8);
  CHECK(drm::kAmdgpuFamilyGc1200 == 152);
  CHECK(drm::kAmdgpuProcOptionsKfdSigbusDelayDisabled == 0xFFFFFFFFu);
  CHECK(drm::drm_amdgpu_info_device::kSize == 440);
  CHECK(drm::drm_amdgpu_info_device::cu_bitmap.count == 16 && drm::drm_amdgpu_info_device::cu_bitmap.offset == 0x38);
  CHECK(drm::drm_amdgpu_info_device::userq_ip_mask.offset == 0x1B4);
  CHECK(drm::drm_amdgpu_ctx_in::priority.is_signed);
  CHECK(drm::drm_amdgpu_info::read_mmr_reg_instance.offset == 0x18);
  CHECK(drm::drm_amdgpu_fence_to_handle::in_fence_seq_no.offset == 0x10);
  CHECK(!drm::drm_amdgpu_gem_create::in.scalar);
}

void test_fields() {
  std::vector<uint8_t> b(16, 0);
  const uapi::UapiField u32{4, 4, 4, 1, false, true};
  const uapi::UapiField s16{0, 2, 2, 1, true, true};
  const uapi::UapiField arr{8, 8, 2, 4, false, true};
  CHECK(uapi_put(bv(b), u32, 0x1122334455ull));
  CHECK(get(b, 4, 4) == 0x22334455u);   // the low bytes only
  CHECK(*uapi_get(cv(b), u32) == 0x22334455u);
  CHECK(uapi_put(bv(b), s16, 0xFFFE));
  CHECK(*uapi_get(cv(b), s16) == static_cast<uint64_t>(-2));
  CHECK(uapi_put(bv(b), s16, 0x7FFF) && *uapi_get(cv(b), s16) == 0x7FFF);
  for (uint32_t i = 0; i < 4; ++i) CHECK(uapi_put(bv(b), arr, 0x100 + i, i));
  CHECK(get(b, 14, 2) == 0x103);
  CHECK(!uapi_put(bv(b), arr, 1, 4));            // past the count
  CHECK(!uapi_get(cv(b), arr, 4));
  CHECK(!uapi_get(ConstByteView(b.data(), 7), u32));   // truncated
  CHECK(!uapi_put(ByteView(b.data(), 9), arr, 1, 1));
  const uapi::UapiField nested{0, 8, 8, 1, false, false};
  CHECK(!uapi_get(cv(b), nested));               // a structure member has no integer value
  CHECK(uapi_bytes(cv(b), nested).size() == 8);
  CHECK(uapi_bytes(ConstByteView(b.data(), 4), nested).size() == 0);
  const uapi::UapiField flex{12, 0, 4, 0, false, true};   // a flexible array: bounded by the buffer
  CHECK(uapi_put(bv(b), flex, 7, 0) && !uapi_put(bv(b), flex, 7, 1));
}

void test_plans() {
  IoctlPlan plan;
  CHECK(kfd_ioctl_plan(kfd::kAmdkfdIocCreateQueue, plan) == 0);
  CHECK(plan.ioctl->nr == 0x02 && plan.in_bytes == 96 && plan.out_bytes == 96 && plan.kernel_bytes == 96);
  // An older caller with a 64-byte structure: 64 bytes each way, a 96-byte buffer.
  CHECK(kfd_ioctl_plan(ioctl_encode(3, 64, 'K', 0x02), plan) == 0);
  CHECK(plan.in_bytes == 64 && plan.out_bytes == 64 && plan.kernel_bytes == 96);
  // A newer caller with 128 bytes: the buffer grows; the kernel's direction is used even if the caller claims none.
  CHECK(kfd_ioctl_plan(ioctl_encode(0, 128, 'K', 0x02), plan) == 0);
  CHECK(plan.in_bytes == 128 && plan.out_bytes == 128 && plan.kernel_bytes == 128);
  CHECK(kfd_ioctl_plan(kfd::kAmdkfdIocGetVersion, plan) == 0 && plan.in_bytes == 0 && plan.out_bytes == 8);
  CHECK(kfd_ioctl_plan(kfd::kAmdkfdIocSetEvent, plan) == 0 && plan.in_bytes == 8 && plan.out_bytes == 0);
  CHECK(kfd_ioctl_plan(kfd::kAmdkfdIocCreateProcess, plan) == 0 && plan.kernel_bytes == 0);
  CHECK(kfd_ioctl_plan(ioctl_encode(3, 8, 'K', 0x00), plan) == uapi_err::kEnotty);
  CHECK(kfd_ioctl_plan(ioctl_encode(3, 8, 'K', 0x29), plan) == uapi_err::kEnotty);

  CHECK(drm_ioctl_plan(drm::kDrmIoctlAmdgpuCs, plan) == 0 && plan.in_bytes == 24 && plan.out_bytes == 24);
  // INFO is write-only in the kernel's definition: nothing is copied back even when the caller asks for both.
  CHECK(drm_ioctl_plan(ioctl_encode(3, 32, 'd', 0x45), plan) == 0 && plan.in_bytes == 32 && plan.out_bytes == 0);
  // A caller that only reads gets nothing copied in.
  CHECK(drm_ioctl_plan(ioctl_encode(2, 24, 'd', 0x44), plan) == 0 && plan.in_bytes == 0 && plan.out_bytes == 24);
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'd', 0x44), plan) == 0 && plan.kernel_bytes == 24);
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'K', 0x44), plan) == uapi_err::kEnotty);
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'd', 0x0A), plan) == kDrmCoreIoctl);
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'd', 0xA0), plan) == kDrmCoreIoctl);
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'd', 0x4A), plan) == uapi_err::kEinval);   // a gap in the driver's numbers
  CHECK(drm_ioctl_plan(ioctl_encode(3, 16, 'd', 0x5C), plan) == uapi_err::kEinval);

  // The argument buffer.
  CHECK(kfd_ioctl_plan(ioctl_encode(3, 4, 'K', 0x02), plan) == 0);
  std::vector<uint8_t> user = {1, 2, 3, 4};
  std::vector<uint8_t> kernel(96, 0xCC);
  CHECK(ioctl_prepare_argument(plan, cv(user), bv(kernel)) == 0);
  CHECK(kernel[0] == 1 && kernel[3] == 4 && kernel[4] == 0 && kernel[95] == 0);
  CHECK(ioctl_result_bytes(plan, cv(kernel)).size() == 4);
  CHECK(ioctl_prepare_argument(plan, ConstByteView(user.data(), 3), bv(kernel)) == uapi_err::kEfault);
  CHECK(ioctl_prepare_argument(plan, cv(user), ByteView(kernel.data(), 95)) == uapi_err::kEinval);
  CHECK(kfd_ioctl_plan(kfd::kAmdkfdIocGetVersion, plan) == 0);
  std::fill(kernel.begin(), kernel.end(), 0xCC);
  CHECK(ioctl_prepare_argument(plan, ConstByteView(), bv(kernel)) == 0 && kernel[7] == 0 && kernel[8] == 0xCC);
}

void test_render_node() {
  CHECK(kRenderNodeVersionMajor == 3 && kRenderNodeVersionMinor == 65);
  DeviceInfoFlags f;
  CHECK(device_info_ids_flags(f) == 0);
  f.fusion = f.tmz = true;
  f.mode = VirtualizationMode::kVf;
  CHECK(device_info_ids_flags(f) == (0x01 | 0x04 | 0x100));
  f = DeviceInfoFlags{};
  f.preemption = f.conformant_trunc_coord = f.gang_submit = true;
  f.mode = VirtualizationMode::kPassthrough;
  CHECK(device_info_ids_flags(f) == (0x02 | 0x08 | 0x10 | 0x200));
  // Tiling: SWIZZLE_MODE is bits 4:0 (shift 0, mask 0x1F) in Uapi.md.
  CHECK(tiling_set(drm::kAmdgpuTilingSwizzleModeShift, drm::kAmdgpuTilingSwizzleModeMask, 0x3F) == 0x1F);
  CHECK(tiling_get(0x1F | (uint64_t{5} << drm::kAmdgpuTilingDccOffset256bShift), drm::kAmdgpuTilingDccOffset256bShift,
                   drm::kAmdgpuTilingDccOffset256bMask) == 5);
}

struct AllowList final : IReadMmrSource {
  uint32_t first = 0x2000, count = 4;
  uint32_t last_se = 0, last_sh = 0, reads = 0;
  bool read(uint32_t se, uint32_t sh, uint32_t offset, uint32_t* value) override {
    ++reads;
    last_se = se;
    last_sh = sh;
    if (offset < first || offset >= first + count) return false;
    *value = 0xA0000000u | offset;
    return true;
  }
};

std::vector<uint8_t> info_read_mmr(uint32_t offset, uint32_t count, uint32_t instance) {
  std::vector<uint8_t> b(drm::drm_amdgpu_info::kSize, 0);
  put(b, 0x08, 64, 4);   // return_size
  put(b, 0x0C, drm::kAmdgpuInfoReadMmrReg, 4);
  put(b, 0x10, offset, 4);
  put(b, 0x14, count, 4);
  put(b, 0x18, instance, 4);
  return b;
}

void test_read_mmr() {
  ReadMmrRequest r;
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0xFFFFFFFF)), r) == 0);
  CHECK(r.dword_offset == 0x2000 && r.count == 4 && r.se == kReadMmrBroadcast && r.sh == kReadMmrBroadcast);
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0x0103)), r) == 0 && r.se == 3 && r.sh == 1);
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0x0004)), r) == uapi_err::kEinval);   // SE 4
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0x0200)), r) == uapi_err::kEinval);   // SH 2
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0xFF00)), r) == 0 && r.se == 0 && r.sh == kReadMmrBroadcast);
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 128, 0)), r) == 0);
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 129, 0)), r) == uapi_err::kEinval);
  CHECK(read_mmr_decode(ConstByteView(info_read_mmr(0, 1, 0).data(), 0x1B), r) == uapi_err::kEfault);

  AllowList allow;
  std::vector<uint8_t> out(16, 0);
  uint32_t copy = 0;
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2000, 4, 0x0102)), r) == 0);
  CHECK(read_mmr_run(r, allow, 64, bv(out), &copy) == 0 && copy == 16);
  CHECK(get(out, 12, 4) == 0xA0002003u && allow.last_se == 2 && allow.last_sh == 1);
  CHECK(read_mmr_run(r, allow, 6, bv(out), &copy) == 0 && copy == 6);
  CHECK(read_mmr_run(r, allow, 64, ByteView(out.data(), 15), &copy) == uapi_err::kEinval);
  CHECK(read_mmr_decode(cv(info_read_mmr(0x2001, 4, 0)), r) == 0);
  allow.reads = 0;
  CHECK(read_mmr_run(r, allow, 64, bv(out), &copy) == uapi_err::kEfault && allow.reads == 4);   // stops at the first refused offset

  // Bit flips of the request words: decoding never fails other than with EINVAL and never reads past the structure.
  const std::vector<uint8_t> base = info_read_mmr(0x2000, 4, 0xFFFFFFFF);
  for (size_t bit = 0; bit < base.size() * 8; ++bit) {
    std::vector<uint8_t> b = base;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const int err = read_mmr_decode(cv(b), r);
    CHECK(err == 0 || err == uapi_err::kEinval);
    if (err == 0) CHECK(r.count <= kReadMmrMaxCount);
  }
}

}  // namespace

int main() {
  test_tables();
  test_fields();
  test_plans();
  test_render_node();
  test_read_mmr();
  if (g_failed != 0) {
    printf("AmdCoreUapiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreUapiTest: all passed\n");
  return 0;
}
