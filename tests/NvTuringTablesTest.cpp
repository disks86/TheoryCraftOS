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

// Spot checks of the tables generate_tables.py writes from the companions of docs/Hardware/Nvidia/TuringAndLater.md (Commands, Mmu,
// Qmd, Descriptors, Formats, Registers, HostRegisters, VideoMethods, VideoStructures): method offsets, strides, per-class masks, field
// positions and enumerations, register offsets, arrays and ranges, structure layouts, with the companions' numbers as literals.
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringQmd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"
#include "Utility/StringView.hpp"

using namespace hardware::nv_turing;

namespace {

void host_methods() {
  namespace h = mthd::host;
  CHECK(sizeof(h::kClasses) / sizeof(h::kClasses[0]) == 6);
  CHECK(h::kSetObject == 0x0000 && h::kSemExecute == 0x006c);
  CHECK(h::sem_execute::kOperation.shift == 0 && h::sem_execute::kOperation.bits == 3);
  CHECK(h::sem_execute::operation::kRelease == 1 && h::sem_execute::operation::kReduction == 6);
  CHECK(h::sem_execute::kAcquireSwitchTsg.shift == 12);
  CHECK(mthd::defined_in(h::kClasses, h::kSemaphoreaClasses, 0xc46f));
  CHECK(!mthd::defined_in(h::kClasses, h::kSemaphoreaClasses, 0xc96f));
  CHECK(!mthd::defined_in(h::kClasses, h::kSetObjectClasses, 0x1234));
}

void class_methods() {
  namespace t = mthd::threed;
  CHECK(t::kCallMmeMacro == 0x3800 && t::kCallMmeMacroStride == 8);
  CHECK(mthd::at(t::kCallMmeMacro, t::kCallMmeMacroStride, 3) == 0x3818);
  CHECK(t::kSetMmeShadowScratch == 0x3400 && t::kSetMmeShadowScratchStride == 4);
  CHECK(sizeof(t::kClasses) / sizeof(t::kClasses[0]) == 7);
  namespace c = mthd::compute;
  CHECK(c::kLaunchDma == 0x01b0);
  CHECK(c::launch_dma::kDstMemoryLayout.shift == 0 && c::launch_dma::kDstMemoryLayout.bits == 1);
  CHECK(c::launch_dma::dst_memory_layout::kPitch == 1);
  CHECK(c::launch_dma::kCompletionType.shift == 4 && c::launch_dma::kCompletionType.bits == 2);
  CHECK(c::launch_dma::completion_type::kReleaseSemaphore == 2);
  CHECK(c::launch_dma::kReductionOp.shift == 13 && c::launch_dma::kReductionOp.bits == 3);
  CHECK(c::launch_dma::kCompletionType.place(2) == 0x20);
  CHECK(c::launch_dma::kCompletionType.take(0x20) == 2);
  CHECK(mthd::i2m::kLaunchDma == 0x01b0);
  CHECK(mthd::copy::kLaunchDma == 0x0300);
  CHECK(sizeof(mthd::copy::kClasses) / sizeof(mthd::copy::kClasses[0]) == 6);
  CHECK(mthd::nvdec::kClasses[0] == 0xc5b0);
}

void kind_tables() {
  CHECK(sizeof(kinds::kTu102Names) / sizeof(kinds::kTu102Names[0]) == 243);
  CHECK(sizeof(kinds::kGh100Names) / sizeof(kinds::kGh100Names[0]) == 16);
  CHECK(StringView(kinds::kTu102Names[0].name) == StringView("PITCH"));
  for (const kinds::KindName& k : kinds::kGh100Names) {
    // The 16 Hopper kinds are the first 16 TU102 kinds, unchanged.
    bool found = false;
    for (const kinds::KindName& t : kinds::kTu102Names) found |= t.value == k.value && StringView(t.name) == StringView(k.name);
    CHECK(found);
    CHECK(k.value <= 0xf);
  }
  CHECK(kinds::kGenericMemory == 0x6 && kinds::kGenericMemoryCompressible == 0x8 && kinds::kInvalid == 0x7);
  CHECK(kinds::kZ24s8CompressibleDisablePlc == 0xe && kinds::kSmskedMessage == 0xf);
}

// The four QMD layouts as the Qmd companion prints them (bit ranges, word sizes, indexed strides, enumerations).
void qmd_tables() {
  CHECK(qmd::v02_02::kWords == 64 && qmd::v03_00::kWords == 64 && qmd::v04_00::kWords == 96 && qmd::v05_00::kWords == 96);
  // QMDV02_02: 583:580 QMD_MAJOR_VERSION, 579:576 QMD_VERSION, 656:648 REGISTER_COUNT_V, 1087:1075 + 64*i CONSTANT_BUFFER_SIZE_SHIFTED4(i).
  CHECK(qmd::v02_02::kQmdMajorVersion.lo == 580 && qmd::v02_02::kQmdMajorVersion.bits == 4);
  CHECK(qmd::v02_02::kQmdVersion.lo == 576 && qmd::v02_02::kQmdVersion.bits == 4);
  CHECK(qmd::v02_02::kRegisterCountV.lo == 648 && qmd::v02_02::kRegisterCountV.bits == 9);
  CHECK(qmd::v02_02::kConstantBufferSizeShifted4.lo == 1075 && qmd::v02_02::kConstantBufferSizeShifted4.bits == 13 &&
        qmd::v02_02::kConstantBufferSizeShifted4.stride == 64);
  CHECK(qmd::v02_02::kShaderLocalMemoryCrsSize.lo == 992 && qmd::v02_02::kShaderLocalMemoryCrsSize.bits == 24);
  CHECK(qmd::v02_02::kProgramAddressUpper.lo == 1568 && qmd::v02_02::kProgramAddressUpper.bits == 17);
  CHECK(qmd::v02_02::dependent_qmd_type::kGrid == 1 && qmd::v02_02::api_visible_call_limit::kNoCheck == 1);
  // QMDV03_00: DEPENDENT_QMD0_ACTION 515:513 with QMD_INVALIDATE_COPY_SCHEDULE = 3, QMD_DECREMENT_DEPENDENCE = 4.
  CHECK(qmd::v03_00::kDependentQmd0Action.lo == 513 && qmd::v03_00::kDependentQmd0Action.bits == 3);
  CHECK(qmd::v03_00::dependent_qmd0_action::kQmdInvalidateCopySchedule == 3 &&
        qmd::v03_00::dependent_qmd0_action::kQmdDecrementDependence == 4);
  CHECK(qmd::v03_00::kRelease0StructureSize.lo == 830 && qmd::v03_00::release0_structure_size::kSemaphoreOneWord == 1);
  // QMDV04_00: GRID_WIDTH 1055:1024, RELEASE_ENABLE(i) 320 + 16*i, CONSTANT_BUFFER_ADDR_LOWER_SHIFTED6(i) 1567:1536 + 64*i.
  CHECK(qmd::v04_00::kGridWidth.lo == 1024 && qmd::v04_00::kGridWidth.bits == 32);
  CHECK(qmd::v04_00::kReleaseEnable.lo == 320 && qmd::v04_00::kReleaseEnable.stride == 16);
  CHECK(qmd::v04_00::kConstantBufferAddrLowerShifted6.lo == 1536 && qmd::v04_00::kConstantBufferAddrLowerShifted6.stride == 64);
  CHECK(qmd::v04_00::kDependentQmdEnable.lo == 368 && qmd::v04_00::kDependentQmdEnable.stride == 5);
  // QMDV05_00: QMD_TYPE 153:151 (GRID_CTA = 2), PROGRAM_ADDRESS_LOWER_SHIFTED4 1055:1024, SHARED_MEMORY_SIZE_SHIFTED7 1162:1152.
  CHECK(qmd::v05_00::kQmdType.lo == 151 && qmd::v05_00::kQmdType.bits == 3 && qmd::v05_00::qmd_type::kGridCta == 2);
  CHECK(qmd::v05_00::kProgramAddressLowerShifted4.lo == 1024);
  CHECK(qmd::v05_00::kSharedMemorySizeShifted7.lo == 1152 && qmd::v05_00::kSharedMemorySizeShifted7.bits == 11);
  CHECK(qmd::v05_00::kConstantBufferValid.lo == 1856 && qmd::v05_00::kConstantBufferValid.stride == 4);
  CHECK(qmd::v05_00::kDependentQmdPointer.lo == 384 && qmd::v05_00::kDependentQmdPointer.stride == 32);
  CHECK(qmd::v05_00::kOuterGet.lo == 3040 && qmd::v05_00::kOuterGet.bits == 31);
}

void descriptor_tables() {
  namespace bl = desc::texhead_bl;
  CHECK(bl::kWords == 8 && desc::sphv4t1::kWords == 32 && desc::texsamp::kWords == 8);
  CHECK(bl::kHeaderVersion.lo == 85 && bl::kHeaderVersion.bits == 3 && bl::header_version::kSelectBlocklinear == 3);
  CHECK(bl::kAddressBits31to9.lo == 41 && bl::kAddressBits31to9.bits == 23);
  CHECK(bl::components::kSizesA8b8g8r8 == 0x8 && bl::components::kSizesCsBitfieldSize == 0x7f);
  CHECK(bl::texture_type::kCubemapArray == 0x8 && bl::multi_sample_count::kMode4x2Vc24 == 0xb);
  CHECK(desc::texhead_v2_bl::kHeaderVersion.lo == 124 && desc::texhead_v2_bl::kHeaderVersion.bits == 4);
  CHECK(desc::texhead_v2_bl::kDataType.lo == 108 && desc::texhead_v2_bl::data_type::kTexDataTypeZfs == 0xa);
  CHECK(desc::texhead_v2_1drt::components::kSizes1dA8b8g8r8Srgb == 0x32);
  // The colour-key layouts take the value lists of the layouts without colour key.
  CHECK(desc::texhead_blck::components::kSizesA8b8g8r8 == 0x8);
  CHECK(desc::texhead_v2_1dsb::components::kSizes1dR32 == 0xf);
  // Sampler words: TEXSAMP1 bits 5:4 MIN_FILTER is absolute bit 36; TEXSAMP7 BORDER_COLOR_A is word 7.
  CHECK(desc::texsamp::kMinFilter.lo == 36 && desc::texsamp::kMinFilter.bits == 2);
  CHECK(desc::texsamp::kBorderColorA.lo == 224 && desc::texsamp::kBorderColorA.bits == 32);
  CHECK(desc::texsamp::max_anisotropy::kAniso16To1 == 7);
  CHECK(desc::sphv4t1::kSphType.lo == 0 && desc::sphv4t1::sph_type::kType01Vtg == 1);
  CHECK(desc::sphv4t1::kGenericImapX.lo == 192 && desc::sphv4t1::kGenericImapX.stride == 4);
  CHECK(desc::sphv4t2::sph_type::kType02Ps == 2);
}

void format_tables() {
  CHECK(kNvTuringFormatCount == 228);
  const NvTuringFormatInfo& rgba = kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kR8g8b8a8Unorm)];
  CHECK(StringView(rgba.name) == StringView("R8G8B8A8_UNORM"));
  CHECK(rgba.color_target == 0xd5 && rgba.depth_target == 0 && rgba.components_v1 == 0x08 && rgba.components_v2 == 0x08);
  CHECK(rgba.type_count == 4 && rgba.types_v1[0] == 2 && rgba.type_v2 == 0);
  CHECK(rgba.swizzle[0] == 2 && rgba.swizzle[1] == 3 && rgba.swizzle[2] == 4 && rgba.swizzle[3] == 5);
  CHECK((rgba.caps & kNvTuringFormatColor) && (rgba.caps & kNvTuringFormatStorage) && !(rgba.caps & kNvTuringFormatDepth));
  const NvTuringFormatInfo& srgb = kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kR8g8b8a8Srgb)];
  CHECK(srgb.components_1d_raw == 0x32);   // the sRGB variant of the 1D raw typed components (11.5)
  const NvTuringFormatInfo& z = kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kZ24UnormS8Uint)];
  CHECK(z.depth_target == 0x16 && z.color_target == 0 && z.type_v2 == 8 && (z.caps & kNvTuringFormatDepth));
  // R8_UINT: R001 with an integer first type uses IN_ONE_INT; R32_FLOAT IN_ONE_FLOAT.
  CHECK(kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kR8Uint)].swizzle[3] == 6);
  CHECK(kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kR32Float)].swizzle[3] == 7);
  CHECK(kNvTuringFormats[static_cast<uint32_t>(NvTuringFormat::kAstc4x4)].min_hw == NvTuringFormatMinHw::TegraOnly);
  uint32_t buffers = 0;
  for (const NvTuringFormatInfo& f : kNvTuringFormats) {
    if (f.caps & kNvTuringFormatBuffer) {
      ++buffers;
      CHECK(f.components_1d_raw != 0);
    }
    CHECK(f.swizzle[0] <= 7 && f.swizzle[0] != 1);
  }
  CHECK(buffers > 40);
}

// The structure field writer: fields inside one word, across a word boundary, 64-bit wide, indexed; every refusal.
void struct_fields() {
  uint32_t words[4] = {0, 0, 0, 0};
  ArrayView<uint32_t> view(words);
  CHECK(nv_turing_struct_set(view, StructField{4, 8, 0}, 0xab));
  CHECK(words[0] == 0xab0);
  CHECK(nv_turing_struct_set(view, StructField{28, 8, 0}, 0x5a));   // bits 35:28 cross into word 1
  CHECK(words[0] == 0xa0000ab0u && words[1] == 0x5);
  uint64_t got = 0;
  CHECK(nv_turing_struct_get(ArrayView<const uint32_t>(words), StructField{28, 8, 0}, &got) && got == 0x5a);
  CHECK(nv_turing_struct_set(view, StructField{64, 64, 0}, 0x0123456789abcdefull));
  CHECK(words[2] == 0x89abcdefu && words[3] == 0x01234567u);
  CHECK(nv_turing_struct_get(ArrayView<const uint32_t>(words), StructField{64, 64, 0}, &got) && got == 0x0123456789abcdefull);
  CHECK(nv_turing_struct_set(view, StructField{40, 2, 4}, 3, 2));    // index 2: bits 49:48
  CHECK((words[1] >> 16 & 3u) == 3);
  const uint32_t before[4] = {words[0], words[1], words[2], words[3]};
  CHECK(!nv_turing_struct_set(view, StructField{4, 8, 0}, 0x100));        // too wide
  CHECK(!nv_turing_struct_set(view, StructField{4, 8, 0}, 1, 1));         // index on a field without stride
  CHECK(!nv_turing_struct_set(view, StructField{120, 9, 0}, 1));          // runs past the end
  CHECK(!nv_turing_struct_set(view, StructField{120, 2, 8}, 1, 1));       // index 1 lies outside
  CHECK(!nv_turing_struct_set(view, StructField{0, 0, 0}, 0));            // empty field
  CHECK(!nv_turing_struct_get(ArrayView<const uint32_t>(words), StructField{127, 2, 0}, &got));
  for (int i = 0; i < 4; ++i) CHECK(words[i] == before[i]);
  NvTuringStructWriter writer(view);
  writer.set(StructField{0, 4, 0}, 9);
  CHECK(writer.ok());
  writer.set(StructField{0, 4, 0}, 16);
  CHECK(!writer.ok());
}


// TuringAndLater.Registers.md and .HostRegisters.md.
void register_tables() {
  // GA100 per-runlist block: offsets relative to the runlist base, arrays with their counts.
  namespace rl = reg::ga100_runlist;
  CHECK(rl::kRunlistConfig == 0x0 && rl::kRunlistChannelConfig == 0x4 && rl::kRunlistDoorbellConfig == 0x8);
  CHECK(rl::runlist_channel_config::kNumChannelsLog2.shift == 0 && rl::runlist_channel_config::kNumChannelsLog2.bits == 4);
  CHECK(rl::runlist_channel_config::kChramBar0Offset.shift == 4 && rl::runlist_channel_config::kChramBar0Offset.bits == 28);
  CHECK(rl::runlist_doorbell_config::kId.shift == 16 && rl::runlist_doorbell_config::kId.bits == 16);
  CHECK(rl::runlist_config::l2_evict::kLast == 2);
  CHECK(rl::kRunlistPbdmaConfig.base == 0x10 && rl::kRunlistPbdmaConfig.stride == 4 && rl::kRunlistPbdmaConfig.count == 2);
  CHECK(rl::runlist_pbdma_config::kPbdmaBar0Offset.shift == 10 && rl::runlist_pbdma_config::kPbdmaBar0Offset.bits == 16);
  CHECK(rl::kRunlistVirtualChannelCfg.base == 0x300 && rl::kRunlistVirtualChannelCfg.count == 0x40);
  CHECK(rl::kRunlistIntCyaSpare == 0x44 && rl::runlist_int_cya_spare::kPrivLevelMask == 0x40);
  // A two-dimensional array: (0x208 + i*64 + j*4).
  CHECK(rl::kRunlistEngineStatusChannel.base == 0x208 && rl::kRunlistEngineStatusChannel.stride == 64 &&
        rl::kRunlistEngineStatusChannel.stride_j == 4);
  uint32_t offset = 0;
  CHECK(rl::kRunlistEngineStatusInst.at(2, &offset) && offset == 0x210 + 0x80);
  CHECK(!rl::kRunlistEngineStatusInst.at(3, &offset));                 // _SIZE_1 is 3
  CHECK(!rl::kRunlistEngineStatusInst.at(0, &offset, 1));              // no second index
  CHECK(rl::kRunlistEngineStatusChannel.at(1, &offset, 1) && offset == 0x208 + 64 + 4);
  // Fault identifiers: the referenced value tables are resolved into the fields.
  namespace f = reg::tu102_fault;
  CHECK(f::pfault_fault_type::kBits.shift == 0 && f::pfault_fault_type::kBits.bits == 5);
  CHECK(f::pfault_fault_type::bits::kPde == 0 && f::pfault_fault_type::bits::kAtomicViolation == 0xf);
  CHECK(f::pfault_access_type::bits::kPhysPrefetch == 0xb);
  CHECK(f::pfault_client::kBits.shift == 8 && f::pfault_client::kBits.bits == 7);
  CHECK(f::kPfaultMmuEngIdGraphics == 0x40 && f::kPfaultMmuEngIdCe0 == 0xf && f::kPfaultMmuEngIdBar1Fn0 == 0x80);
  CHECK(f::kPfaultMmuEngIdBar2Fn63 == 0xff);
  CHECK(reg::ga100_fault::pfault::kMmuEngIdGraphics == 0x40);
  CHECK(reg::gh100_fault::pfault::kMmuEngIdGraphics == 0x180);   // renumbered on Hopper
  // TU104 FIFO: channel RAM array of 4096 entries, the 11-bit runlist mask written as "11-1:0", indexed one-bit fields.
  namespace fifo = reg::tu104_fifo;
  CHECK(fifo::kPfifo.first == 0x2000 && fifo::kPfifo.last == 0x3fff && fifo::kPfifo.bytes() == 0x2000);
  CHECK(fifo::kPccsr.contains(0x800000) && !fifo::kPccsr.contains(0x810000));
  CHECK(fifo::kPccsrChannelInst.base == 0x800000 && fifo::kPccsrChannelInst.stride == 8 && fifo::kPccsrChannelInst.count == 4096);
  CHECK(fifo::kPccsrChannel.at(4095, &offset) && offset == 0x800004 + 4095 * 8);
  CHECK(!fifo::kPccsrChannel.at(4096, &offset));
  CHECK(fifo::pccsr_channel_inst::kPtr.shift == 0 && fifo::pccsr_channel_inst::kPtr.bits == 28);
  CHECK(fifo::pccsr_channel_inst::target::kSysMemNoncoherent == 3 && fifo::pccsr_channel_inst::kPtrAlignShift == 12);
  CHECK(fifo::pccsr_channel::kEnableSet.shift == 10 && fifo::pccsr_channel::kEnableClr.shift == 11);
  CHECK(fifo::kPfifoCfg2 == 0x200c && fifo::pfifo_cfg2::host_class_id::kValue == 50287);   // 0xc46f, Turing's host class
  CHECK(fifo::kPfifoRunlistPreempt == 0x2638);
  CHECK(fifo::pfifo_runlist_preempt::kRunlists.shift == 0 && fifo::pfifo_runlist_preempt::kRunlists.bits == 11);
  CHECK(fifo::pfifo_runlist_preempt::kRunlist.lo == 0 && fifo::pfifo_runlist_preempt::kRunlist.bits == 1 &&
        fifo::pfifo_runlist_preempt::kRunlist.stride == 1);
  CHECK(fifo::kPfifoRunlistBaseLo.base == 0x2b00 && fifo::kPfifoRunlistBaseLo.stride == 16);
  // PBDMA blocks: 12 on TU104 at a 0x2000 stride, 32 on GA100 at 0x800.
  CHECK(reg::tu104_pbdma::kPpbdmaGpBase.base == 0x40048 && reg::tu104_pbdma::kPpbdmaGpBase.stride == 0x2000 &&
        reg::tu104_pbdma::kPpbdmaGpBase.count == 12);
  CHECK(reg::ga100_pbdma::kPpbdmaGpBase.stride == 0x800 && reg::ga100_pbdma::kPpbdmaGpBase.count == 32);
  CHECK(reg::tu104_pbdma::kPpbdmaIntr0.base == 0x40108);
  // Memory structures: "w:h:l" is word w, bits h:l; "bits h:l" absolute; "(expr):(expr)" evaluated.
  namespace ram = reg::tu104_ram;
  CHECK(ram::kPramin.first == 0x700000 && ram::kPramin.last == 0x7fffff);
  CHECK(ram::kRaminBaseShift == 12 && ram::kRaminAllocSize == 4096);
  CHECK(ram::ramin::kRamfc.lo == 0 && ram::ramin::kRamfc.bits == 4096);
  CHECK(ram::ramin::kPageDirBaseTarget.lo == 128 * 32 && ram::ramin::kPageDirBaseTarget.bits == 2);
  CHECK(ram::ramin::kBigPageSize.lo == 128 * 32 + 11 && ram::ramin::big_page_size::k64kb == 1);
  CHECK(ram::ramin::kPageDirBaseHi.lo == 129 * 32 && ram::ramin::kPageDirBaseHi.bits == 32);
  CHECK(ram::kRaminEngineWfiVeid.lo == 134 * 32 && ram::kRaminEngineWfiVeid.bits == 6);
  CHECK(ram::kRaminEngMethodBufferAddrHi.lo == 137 * 32 && ram::kRaminEngMethodBufferAddrHi.bits == 49 - 1 - 32 + 1);
  CHECK(ram::ramin::kScPdbValid.lo == 166 * 32 && ram::ramin::kScPdbValid.stride == 1);
  CHECK(ram::ramin::kScPageDirBaseTarget.lo == 168 * 32 && ram::ramin::kScPageDirBaseTarget.stride == 4 * 32);
  CHECK(ram::kRamrlEntryIdMax == 4096 - 1 && reg::ga100_ram::kRamrlEntryIdMax == 2048 - 1);
  CHECK(ram::ramfc::kGpPut.lo == 0 && ram::ramfc::kGpGet.lo == 5 * 32);
  // MMU fault buffer entry: 32 bytes, VALID is bit 31 of word 7.
  namespace fb = reg::tu104_fault_buffer;
  CHECK(fb::kMmuFaultBufSize == 32);
  CHECK(fb::mmu_fault_buf_entry::kValid.lo == 7 * 32 + 31 && fb::mmu_fault_buf_entry::kValid.bits == 1);
  CHECK(fb::mmu_fault_buf_entry::kEngineId.lo == 6 * 32 && fb::mmu_fault_buf_entry::kEngineId.bits == 9);
  CHECK(fb::mmu_fault_buf_entry::kInst.lo == 12 && fb::mmu_fault_buf_entry::kInst.bits == 52);
  CHECK(fb::mmu_fault_buf_entry::kAddr.lo == 76 && fb::mmu_fault_buf_entry::kAddr.bits == 52);
  // Interrupt tree, usermode, device information, HUB MMU.
  CHECK(reg::tu104_ctrl::kCtrlCpuIntrTop.base == 0xb73400 && reg::tu104_ctrl::kCtrlCpuIntrTop.count == 64);
  CHECK(reg::tu104_usermode::kUsermodeNotifyChannelPending == 0x810090);
  CHECK(reg::tu104_usermode::usermode_cfg0::usermode_class_id::kValue == 0xc461);
  namespace top = reg::tu104_top;
  CHECK(top::kPtopDeviceInfo.base == 0x22700 && top::kPtopDeviceInfo.count == 64);
  CHECK(top::ptop_device_info::kEntry.shift == 0 && top::ptop_device_info::kEntry.bits == 2);
  CHECK(top::ptop_device_info::entry::kEngineType == 3 && top::ptop_device_info::type_enum::kGraphics == 0);
  CHECK(top::ptop_device_info::kDataPriBase.shift == 12 && top::ptop_device_info::kDataPriBase.bits == 12);
  CHECK(reg::tu104_hub_mmu::kPfbPriMmuInvalidate == 0x100cbc);
  CHECK(reg::tu104_hub_mmu::pfb_pri_mmu_invalidate::kCacheLevel.shift == 24 &&
        reg::tu104_hub_mmu::pfb_pri_mmu_invalidate::kCacheLevel.bits == 3);
  // Agreement with MemoryAndFifo's own constants for the same registers.
  CHECK(top::kPtopDeviceInfo.base == hardware::nv_memfifo::kNvmfPtopGk104);
  CHECK(top::kPtopDeviceInfo.count == hardware::nv_memfifo::kNvmfPtopGk104Words);
  CHECK(ram::kPramin.first == hardware::nv_memfifo::kNvmfPraminBase && ram::kPramin.bytes() == hardware::nv_memfifo::kNvmfPraminBytes);
}

// TuringAndLater.VideoMethods.md and .VideoStructures.md.
void video_tables() {
  namespace dec = vmthd::nvdec;
  CHECK(sizeof(dec::kClasses) / sizeof(dec::kClasses[0]) == 4 && dec::kClasses[3] == 0xc9b0);
  CHECK(dec::kSetApplicationId == 0x0200 && dec::set_application_id::id::kH264 == 3 && dec::set_application_id::id::kDhke == 0x20);
  CHECK(dec::kSetControlParams == 0x0400 && dec::set_control_params::kCodecType.bits == 4);
  CHECK(dec::set_control_params::codec_type::kAv1 == 0xa);
  CHECK(dec::kSetContentInitialVector == 0x0c00 && dec::kSetContentInitialVectorStride == 4);
  CHECK(dec::kVp9SetHintDumpBufOffset == 0x05ec && dec::kVp9SetHintDumpBufOffsetClasses == 0x8);   // C9B0 only
  CHECK(dec::code::kCmnVldErrPdecReturnedError == 0x7101);
  // NVDEC as the Commands companion lists it agrees with the VideoMethods companion.
  CHECK(dec::kSetControlParams == mthd::nvdec::kSetControlParams);
  CHECK(dec::kSetNvdecStatusOffset == mthd::nvdec::kSetNvdecStatusOffset);
  CHECK(dec::kSetApplicationId == mthd::nvdec::kSetApplicationId);
  namespace enc = vmthd::nvenc;
  CHECK(sizeof(enc::kClasses) / sizeof(enc::kClasses[0]) == 3);
  CHECK(enc::kSetUcodeState == 0x0000 && enc::kSetUcodeStateClasses == 0x4);            // C9B7 moved it to 0
  CHECK(enc::kSetUcodeStateC5B7 == 0x050c && enc::kSetUcodeStateC5B7Classes == 0x3);    // C5B7 and C7B7
  CHECK(enc::code::kEncErrorH264BadMagic == 0x30000004);
  namespace jpg = vmthd::nvjpg;
  CHECK(jpg::kClasses[0] == 0xc9d1 && jpg::kClasses[1] == 0xe7d0 && jpg::kNop == 0x0100);
  // Structures.
  CHECK(vconst::kNvdecCodecH264 == 3 && vconst::kNvdecCodecAv1 == 0xa && vconst::kNvNvencDrvMagicValue == 0xc9b70006);
  CHECK(venum::vc1_fcm_e::kFcmFieldInterlace == 3 && venum::error_codes::kTotalErrCodes == 29);
  namespace ssm = vstruct::nvdec_ssm_s;
  CHECK(ssm::kBytes == 8 && ssm::kAlign == 4);
  CHECK(ssm::kBytesOfProtectedData.offset == 0 && ssm::kBytesOfProtectedData.bytes == 4);
  CHECK(ssm::kBytesOfClearData.lo == 32 && ssm::kBytesOfClearData.bits == 16 && ssm::kReserved.lo == 32 + 29);
  namespace h264 = vstruct::nvdec_h264_pic_s;
  CHECK(h264::kBytes == 764 && h264::kEncryptionParams.bytes == vstruct::nvdec_pass2_otf_s::kBytes);
  CHECK(h264::kEos.offset == 0x34 && h264::kEos.bytes == 16 && h264::kEos.elements == 16);
  CHECK(h264::kStreamLen.offset == 0x48 && h264::kPitchLuma.offset == 0x8c);
  CHECK(h264::kTileformat.lo == 0x6c * 8 && h264::kTileformat.bits == 2 && h264::kGobHeight.lo == 0x6c * 8 + 2);
  // A bit field in an 8-bit unit: nvdec_hevc_pic_s byte 0x40, bits 1:0.
  CHECK(vstruct::nvdec_hevc_pic_s::kTileformat.lo == 0x40 * 8 && vstruct::nvdec_hevc_pic_s::kTileformat.bits == 2);
  // A structure with an alias name.
  CHECK(vstruct::nvenc_me_control_s::kBytes == vstruct::nvenc_h264_me_control_s::kBytes &&
        vstruct::nvenc_h264_me_control_s::kBytes == 192);
  // A field written into a structure image through the generated position.
  uint32_t words[2] = {};
  CHECK(nv_turing_struct_set(ArrayView<uint32_t>(words), ssm::kCryptByteBlk, 0xa));
  CHECK(words[1] == 0xa00000u && words[0] == 0);
  CHECK(!nv_turing_struct_set(ArrayView<uint32_t>(words), ssm::kCryptByteBlk, 0x10));   // 4 bits
}

}  // namespace

int main() {
  host_methods();
  class_methods();
  kind_tables();
  qmd_tables();
  descriptor_tables();
  format_tables();
  struct_fields();
  register_tables();
  video_tables();
  return nvturingtest::report("NvTuringTablesTest");
}
