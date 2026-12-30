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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEncode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoDecode.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
namespace enc = vmthd::nvenc;
namespace jpg = vmthd::nvjpg;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;
constexpr uint32_t kNone = 0xffffffffu;

// The engine's class bit (the index into vmthd::<engine>::kClasses), or false for a class of another engine or outside the companion.
bool class_bit(uint16_t cls, NvTuringVideoEngine engine, uint32_t* bit) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(cls, &vc) || vc.engine != engine) [[unlikely]] return false;
  *bit = vc.mask_bit;
  return true;
}

bool in(uint32_t mask, uint32_t bit) { return ((mask >> bit) & 1u) != 0; }

// The address as the methods carry it: 256-byte aligned, below 2^40, shifted right by 8 (see the header).
bool offset256(uint64_t address, uint32_t* out) {
  if ((address & 0xffu) != 0 || address >= kAddressLimit) [[unlikely]] return false;
  *out = static_cast<uint32_t>(address >> 8);
  return true;
}

// One way a buffer is reached on the classes of `mask`: the method of element 0, the number of elements and their stride.
struct Route {
  uint8_t buffer;
  uint32_t method;
  uint32_t mask;
  uint32_t count;
  uint32_t stride;
};

using NB = NvTuringNvencBuffer;
constexpr uint8_t b(NB buffer) { return static_cast<uint8_t>(buffer); }

static_assert(enc::kSetInRefPic15Luma == enc::kSetInRefPic0Luma + 4 * 15 && enc::kSetInRefPic15Chroma == enc::kSetInRefPic0Chroma + 4 * 15);
static_assert(enc::kSetInRefPic15LumaClasses == enc::kSetInRefPic0LumaClasses &&
              enc::kSetInRefPic15ChromaClasses == enc::kSetInRefPic0ChromaClasses);
static_assert(enc::kSetPerCoreSetOutBitstreamStride == enc::kSetPerCoreSetCoreIndexStride &&
              enc::kSetPerCoreSetInTileDataStride == enc::kSetPerCoreSetCoreIndexStride);

// Every NVENC address method of the companion, from the generated table (offsets and the classes that define them).
constexpr Route kNvencRoutes[] = {
    {b(NB::RefLuma), enc::kSetInRefPic0Luma, enc::kSetInRefPic0LumaClasses, kNvTuringNvencReferences, 4},
    {b(NB::RefChroma), enc::kSetInRefPic0Chroma, enc::kSetInRefPic0ChromaClasses, kNvTuringNvencReferences, 4},
    {b(NB::Av1ProbabilityIn), enc::kSetInAv1ProbabilityData, enc::kSetInAv1ProbabilityDataClasses, 1, 0},
    {b(NB::Av1ProbabilityOut), enc::kSetOutAv1ProbabilityData, enc::kSetOutAv1ProbabilityDataClasses, 1, 0},
    {b(NB::EntropyAboveCtx), enc::kSetIoentropyAboveCtxData, enc::kSetIoentropyAboveCtxDataClasses, 1, 0},
    {b(NB::EntropyAboveMv), enc::kSetIoentropyAboveMvData, enc::kSetIoentropyAboveMvDataClasses, 1, 0},
    {b(NB::DeblockTopRow), enc::kSetIodeblockToprow, enc::kSetIodeblockToprowClasses, 1, 0},
    {b(NB::DeblockLeftColumn), enc::kSetIodeblockLeftcolumn, enc::kSetIodeblockLeftcolumnClasses, 1, 0},
    {b(NB::CdefLeftColumn), enc::kSetIocdefLeftcolumn, enc::kSetIocdefLeftcolumnClasses, 1, 0},
    {b(NB::LrLeftColumn), enc::kSetIolrLeftcolumn, enc::kSetIolrLeftcolumnClasses, 1, 0},
    {b(NB::SsimRdoInputDenorm), enc::kSetInSsimrdoInputDenorm, enc::kSetInSsimrdoInputDenormClasses, 1, 0},
    {b(NB::SsimRdoOutputDenorm), enc::kSetInSsimrdoOutputDenorm, enc::kSetInSsimrdoOutputDenormClasses, 1, 0},
    {b(NB::Vp9Probability), enc::kSetInVp9ProbabilityData, enc::kSetInVp9ProbabilityDataClasses, 1, 0},
    {b(NB::Vp9Probability), enc::kSetInVp9ProbabilityDataC5B7, enc::kSetInVp9ProbabilityDataC5B7Classes, 1, 0},
    {b(NB::Vp9CurTemporal), enc::kSetInVp9CurTemporalData, enc::kSetInVp9CurTemporalDataClasses, 1, 0},
    {b(NB::Vp9CurTemporal), enc::kSetInVp9CurTemporalDataC5B7, enc::kSetInVp9CurTemporalDataC5B7Classes, 1, 0},
    {b(NB::Vp9RefTemporal), enc::kSetInVp9RefTemporalData, enc::kSetInVp9RefTemporalDataClasses, 1, 0},
    {b(NB::Vp9RefTemporal), enc::kSetInVp9RefTemporalDataC5B7, enc::kSetInVp9RefTemporalDataC5B7Classes, 1, 0},
    {b(NB::Vp9CombinedLine), enc::kSetInVp9CombinedlineBuf, enc::kSetInVp9CombinedlineBufClasses, 1, 0},
    {b(NB::Vp9CombinedLine), enc::kSetInVp9CombinedlineBufC5B7, enc::kSetInVp9CombinedlineBufC5B7Classes, 1, 0},
    {b(NB::Vp9FilterLine), enc::kSetInVp9FilterlineBuf, enc::kSetInVp9FilterlineBufClasses, 1, 0},
    {b(NB::Vp9FilterLine), enc::kSetInVp9FilterlineBufC5B7, enc::kSetInVp9FilterlineBufC5B7Classes, 1, 0},
    {b(NB::Vp9FilterColLine), enc::kSetInVp9FiltercollineBuf, enc::kSetInVp9FiltercollineBufClasses, 1, 0},
    {b(NB::Vp9FilterColLine), enc::kSetInVp9FiltercollineBufC5B7, enc::kSetInVp9FiltercollineBufC5B7Classes, 1, 0},
    {b(NB::Vp9MocompLuma), enc::kSetInVp9MocompPicLuma, enc::kSetInVp9MocompPicLumaClasses, 1, 0},
    {b(NB::Vp9MocompLuma), enc::kSetInVp9MocompPicLumaC5B7, enc::kSetInVp9MocompPicLumaC5B7Classes, 1, 0},
    {b(NB::Vp9MocompChroma), enc::kSetInVp9MocompPicChroma, enc::kSetInVp9MocompPicChromaClasses, 1, 0},
    {b(NB::Vp9MocompChroma), enc::kSetInVp9MocompPicChromaC5B7, enc::kSetInVp9MocompPicChromaC5B7Classes, 1, 0},
    {b(NB::PerCoreBitstream), enc::kSetPerCoreSetOutBitstream, enc::kSetPerCoreSetOutBitstreamClasses, kNvTuringNvencMaxCores,
     enc::kSetPerCoreSetOutBitstreamStride},
    {b(NB::PerCoreVp9Counter), enc::kSetPerCoreSetOutVp9CounterData, enc::kSetPerCoreSetOutVp9CounterDataClasses, kNvTuringNvencMaxCores,
     enc::kSetPerCoreSetOutVp9CounterDataStride},
    {b(NB::PerCoreTileData), enc::kSetPerCoreSetInTileData, enc::kSetPerCoreSetInTileDataClasses, kNvTuringNvencMaxCores,
     enc::kSetPerCoreSetInTileDataStride},
    {b(NB::Vp8RefLastLuma), enc::kSetInRefPicLastLuma, enc::kSetInRefPicLastLumaClasses, 1, 0},
    {b(NB::Vp8RefGoldenLuma), enc::kSetInRefPicGoldenLuma, enc::kSetInRefPicGoldenLumaClasses, 1, 0},
    {b(NB::Vp8RefAltrefLuma), enc::kSetInRefPicAltrefLuma, enc::kSetInRefPicAltrefLumaClasses, 1, 0},
    {b(NB::Vp8RefLastChroma), enc::kSetInRefPicLastChroma, enc::kSetInRefPicLastChromaClasses, 1, 0},
    {b(NB::Vp8RefGoldenChroma), enc::kSetInRefPicGoldenChroma, enc::kSetInRefPicGoldenChromaClasses, 1, 0},
    {b(NB::Vp8RefAltrefChroma), enc::kSetInRefPicAltrefChroma, enc::kSetInRefPicAltrefChromaClasses, 1, 0},
    {b(NB::Vp8EncStatus), enc::kSetIoVp8EncStatus, enc::kSetIoVp8EncStatusClasses, 1, 0},
    {b(NB::BitstreamResidual), enc::kSetOutBitstreamRes, enc::kSetOutBitstreamResClasses, 1, 0},
    {b(NB::Vp9CounterData), enc::kSetOutVp9CounterData, enc::kSetOutVp9CounterDataClasses, 1, 0},
    {b(NB::UcodeState), enc::kSetUcodeState, enc::kSetUcodeStateClasses, 1, 0},
    {b(NB::UcodeState), enc::kSetUcodeStateC5B7, enc::kSetUcodeStateC5B7Classes, 1, 0},
    {b(NB::EncryptParams), enc::kSetOutEncryptParams, enc::kSetOutEncryptParamsClasses, 1, 0},
    {b(NB::RcData), enc::kSetInRcdata, enc::kSetInRcdataClasses, 1, 0},
    {b(NB::PictureSetup), enc::kSetInDrvPicSetup, enc::kSetInDrvPicSetupClasses, 1, 0},
    {b(NB::CeaHints), enc::kSetInCeahintsData, enc::kSetInCeahintsDataClasses, 1, 0},
    {b(NB::EncodeStatus), enc::kSetOutEncStatus, enc::kSetOutEncStatusClasses, 1, 0},
    {b(NB::Bitstream), enc::kSetOutBitstream, enc::kSetOutBitstreamClasses, 1, 0},
    {b(NB::History), enc::kSetIohistory, enc::kSetIohistoryClasses, 1, 0},
    {b(NB::RcProcess), enc::kSetIoRcProcess, enc::kSetIoRcProcessClasses, 1, 0},
    {b(NB::ColocIn), enc::kSetInColocData, enc::kSetInColocDataClasses, 1, 0},
    {b(NB::ColocOut), enc::kSetOutColocData, enc::kSetOutColocDataClasses, 1, 0},
    {b(NB::OutRefLuma), enc::kSetOutRefPicLuma, enc::kSetOutRefPicLumaClasses, 1, 0},
    {b(NB::CurrentPicture), enc::kSetInCurPic, enc::kSetInCurPicClasses, 1, 0},
    {b(NB::MepredIn), enc::kSetInMepredData, enc::kSetInMepredDataClasses, 1, 0},
    {b(NB::MepredOut), enc::kSetOutMepredData, enc::kSetOutMepredDataClasses, 1, 0},
    {b(NB::CurrentChromaU), enc::kSetInCurPicChromaU, enc::kSetInCurPicChromaUClasses, 1, 0},
    {b(NB::CurrentChromaV), enc::kSetInCurPicChromaV, enc::kSetInCurPicChromaVClasses, 1, 0},
    {b(NB::QpMap), enc::kSetInQpMap, enc::kSetInQpMapClasses, 1, 0},
    {b(NB::OutRefChroma), enc::kSetOutRefPicChroma, enc::kSetOutRefPicChromaClasses, 1, 0},
    {b(NB::PartitionBuffer), enc::kSetInPartitionBuf, enc::kSetInPartitionBufClasses, 1, 0},
    {b(NB::CurPic1TaskStatus), enc::kSetInCurPic1TaskStatus, enc::kSetInCurPic1TaskStatusClasses, 1, 0},
    {b(NB::CurPic2TaskStatus), enc::kSetInCurPic2TaskStatus, enc::kSetInCurPic2TaskStatusClasses, 1, 0},
    {b(NB::CurPicTaskStatus), enc::kSetInCurPicTaskStatus, enc::kSetInCurPicTaskStatusClasses, 1, 0},
    {b(NB::RefPicTaskStatus), enc::kSetInRefPicTaskStatus, enc::kSetInRefPicTaskStatusClasses, 1, 0},
    {b(NB::OutTaskStatus), enc::kSetOutTaskStatus, enc::kSetOutTaskStatusClasses, 1, 0},
    {b(NB::MvHintsTaskStatus), enc::kSetInMvHintsTaskStatus, enc::kSetInMvHintsTaskStatusClasses, 1, 0},
    {b(NB::OutScaleRefLuma), enc::kSetOutScaleRefPicLuma, enc::kSetOutScaleRefPicLumaClasses, 1, 0},
    {b(NB::OutScaleRefChroma), enc::kSetOutScaleRefPicChroma, enc::kSetOutScaleRefPicChromaClasses, 1, 0},
    {b(NB::OfsErrorPropagation), enc::kSetIoOfsErrorPropagation, enc::kSetIoOfsErrorPropagationClasses, 1, 0},
    {b(NB::DebugStatus), enc::kSetIoDebugStatus, enc::kSetIoDebugStatusClasses, 1, 0},
    {b(NB::LambdaMap), enc::kSetInLambdaMap, enc::kSetInLambdaMapClasses, 1, 0},
    {b(NB::HybridResult), enc::kSetOutHybridRes, enc::kSetOutHybridResClasses, 1, 0},
};

using JB = NvTuringNvjpgBuffer;
constexpr uint8_t b(JB buffer) { return static_cast<uint8_t>(buffer); }

static_assert(jpg::kSetPerCoreSetBitstreamStride == jpg::kSetPerCoreSetCoreIndexStride &&
              jpg::kSetPerCoreSetCurPicStride == jpg::kSetPerCoreSetCoreIndexStride &&
              jpg::kSetPerCoreSetCurPicChromaUStride == jpg::kSetPerCoreSetCoreIndexStride &&
              jpg::kSetPerCoreSetCurPicChromaVStride == jpg::kSetPerCoreSetCoreIndexStride);
// The last core's array element ends below SET_GP_TIMER, the next method of 0xc9d1 (kNvTuringNvjpgMaxCores).
static_assert(jpg::kSetPerCoreSetCurPicChromaV + jpg::kSetPerCoreSetCoreIndexStride * (kNvTuringNvjpgMaxCores - 1) < jpg::kSetGpTimer &&
              jpg::kSetPerCoreSetCoreIndex + jpg::kSetPerCoreSetCoreIndexStride * kNvTuringNvjpgMaxCores == jpg::kSetGpTimer);
// The NVENC per-core arrays of the last core end below SET_CONTROL_PARAMS, the next method 0xc9b7 defines.
static_assert(enc::kSetPerCoreSetInTileData + enc::kSetPerCoreSetCoreIndexStride * (kNvTuringNvencMaxCores - 1) < enc::kSetControlParams);

constexpr Route kNvjpgRoutes[] = {
    {b(JB::PictureSetup), jpg::kSetInDrvPicSetup, jpg::kSetInDrvPicSetupClasses, 1, 0},
    {b(JB::Status), jpg::kSetOutStatus, jpg::kSetOutStatusClasses, 1, 0},
    {b(JB::Bitstream), jpg::kSetBitstream, jpg::kSetBitstreamClasses, 1, 0},
    {b(JB::Bitstream), jpg::kSetPerCoreSetBitstream, jpg::kSetPerCoreSetBitstreamClasses, kNvTuringNvjpgMaxCores,
     jpg::kSetPerCoreSetBitstreamStride},
    {b(JB::Picture), jpg::kSetCurPic, jpg::kSetCurPicClasses, 1, 0},
    {b(JB::Picture), jpg::kSetPerCoreSetCurPic, jpg::kSetPerCoreSetCurPicClasses, kNvTuringNvjpgMaxCores, jpg::kSetPerCoreSetCurPicStride},
    {b(JB::ChromaU), jpg::kSetCurPicChromaU, jpg::kSetCurPicChromaUClasses, 1, 0},
    {b(JB::ChromaU), jpg::kSetPerCoreSetCurPicChromaU, jpg::kSetPerCoreSetCurPicChromaUClasses, kNvTuringNvjpgMaxCores,
     jpg::kSetPerCoreSetCurPicChromaUStride},
    {b(JB::ChromaV), jpg::kSetCurPicChromaV, jpg::kSetCurPicChromaVClasses, 1, 0},
    {b(JB::ChromaV), jpg::kSetPerCoreSetCurPicChromaV, jpg::kSetPerCoreSetCurPicChromaVClasses, kNvTuringNvjpgMaxCores,
     jpg::kSetPerCoreSetCurPicChromaVStride},
    {b(JB::GpTimer), jpg::kSetGpTimer, jpg::kSetGpTimerClasses, 1, 0},
};

template <uint64_t N>
uint32_t route(const Route (&routes)[N], uint8_t buffer, uint32_t class_bit, uint32_t index) {
  for (const Route& r : routes) {
    if (r.buffer == buffer && in(r.mask, class_bit)) return index < r.count ? r.method + r.stride * index : kNone;
  }
  return kNone;
}

// One method per binding, as one group; the bindings are resolved and their addresses checked before anything is written.
template <typename Binding, typename Resolve>
bool bind(mf::NvMemFifoPushWriter& push, ArrayView<const Binding> bindings, Resolve resolve) {
  if (bindings.empty()) [[unlikely]] return false;
  for (const Binding& binding : bindings) {
    uint32_t method = 0, value = 0;
    if (!resolve(binding, &method) || !offset256(binding.address, &value)) [[unlikely]] return false;
  }
  NvTuringPushGroup group(push);
  bool ok = true;
  for (const Binding& binding : bindings) {
    uint32_t method = 0, value = 0;
    ok = ok && resolve(binding, &method) && offset256(binding.address, &value) && push.method(kNvTuringVideoSubchannel, method, value);
  }
  return group.finish(ok);
}

// SET_TOTAL_CORE_NUM and the core indices, on the class that has them.
bool cores(mf::NvMemFifoPushWriter& push, ArrayView<const uint32_t> list, uint32_t max_cores, uint32_t total_method,
           uint32_t index_method, uint32_t stride) {
  if (list.empty() || list.size() > max_cores) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  bool ok = push.method(kNvTuringVideoSubchannel, total_method, static_cast<uint32_t>(list.size()));
  uint32_t slot = 0;
  for (const uint32_t core : list) {
    ok = ok && push.method(kNvTuringVideoSubchannel, index_method + stride * slot, core);
    ++slot;
  }
  return group.finish(ok);
}

// Element `index` of a structure member as a bit field of the word view (members of 1, 2, 4 or 8 bytes).
StructField element(const Member& member) {
  return StructField{static_cast<uint16_t>(member.offset * 8), static_cast<uint8_t>(member.bytes / member.elements * 8), 0};
}

uint64_t read_member(ArrayView<const uint32_t> words, const Member& member) {
  uint64_t v = 0;
  (void)nv_turing_struct_get(words, element(member), &v);   // the caller checked the view's size
  return v;
}

uint64_t read_field(ArrayView<const uint32_t> words, StructField field) {
  uint64_t v = 0;
  (void)nv_turing_struct_get(words, field, &v);
  return v;
}

struct SetupLayout {
  uint32_t bytes;
  Member magic;
  Member timeout;
};

SetupLayout setup_layout(NvTuringNvencCodec codec) {
  switch (codec) {
    case NvTuringNvencCodec::H264:
      return {vstruct::nvenc_h264_drv_pic_setup_s::kBytes, vstruct::nvenc_h264_drv_pic_setup_s::kMagic,
              vstruct::nvenc_h264_drv_pic_setup_s::kGptimerTimeoutVal};
    case NvTuringNvencCodec::H265:
      return {vstruct::nvenc_h265_drv_pic_setup_s::kBytes, vstruct::nvenc_h265_drv_pic_setup_s::kMagic,
              vstruct::nvenc_h265_drv_pic_setup_s::kGptimerTimeoutVal};
    case NvTuringNvencCodec::Av1:
      return {vstruct::nvenc_av1_drv_pic_setup_s::kBytes, vstruct::nvenc_av1_drv_pic_setup_s::kMagic,
              vstruct::nvenc_av1_drv_pic_setup_s::kGptimerTimeoutVal};
  }
  return {0, {0, 4, 1}, {0, 4, 1}};
}

void zero(ArrayView<uint32_t> words) {
  for (uint32_t& w : words) w = 0;
}

}  // namespace

// ---- NVENC ----

uint32_t nv_turing_nvenc_magic(NvTuringNvencInterface interface) {
  // 13.4, indexed by NvTuringNvencInterface.
  constexpr uint32_t kMagic[] = {0xc5b70006u, 0xc4b70006u, 0xc7b70006u, 0xc8b70006u, 0xc9b70006u};
  const uint32_t i = static_cast<uint32_t>(interface);
  return i < sizeof(kMagic) / sizeof(kMagic[0]) ? kMagic[i] : 0;
}

bool nv_turing_nvenc_magic_accepted(uint32_t magic, NvTuringNvencInterface interface) {
  const uint32_t expected = nv_turing_nvenc_magic(interface);
  return expected != 0 && (magic >> 8) == (expected >> 8);
}

uint32_t nv_turing_nvenc_setup_bytes(NvTuringNvencCodec codec) { return setup_layout(codec).bytes; }

uint32_t nv_turing_nvenc_application(NvTuringNvencCodec codec) {
  namespace id = enc::set_application_id::id;
  switch (codec) {
    case NvTuringNvencCodec::H264: return id::kNvencH264;
    case NvTuringNvencCodec::H265: return id::kNvencH265;
    case NvTuringNvencCodec::Av1: return id::kNvencAv1;
  }
  return 0;
}

bool nv_turing_nvenc_setup_begin(ArrayView<uint32_t> words, NvTuringNvencCodec codec, NvTuringNvencInterface interface,
                                 uint32_t gptimer_timeout) {
  const SetupLayout layout = setup_layout(codec);
  if (layout.bytes == 0 || words.size() != layout.bytes / 4) [[unlikely]] return false;
  zero(words);
  const uint32_t magic = nv_turing_nvenc_magic(interface);
  if (magic == 0 || gptimer_timeout == 0) [[unlikely]] return false;
  NvTuringStructWriter w(words);
  w.set(element(layout.magic), magic);
  w.set(element(layout.timeout), gptimer_timeout);
  if (!w.ok()) [[unlikely]] {
    zero(words);
    return false;
  }
  return true;
}

bool nv_turing_nvenc_setup_accepted(ArrayView<const uint32_t> words, NvTuringNvencCodec codec, NvTuringNvencInterface interface) {
  const SetupLayout layout = setup_layout(codec);
  if (layout.bytes == 0 || words.size() != layout.bytes / 4) [[unlikely]] return false;
  return nv_turing_nvenc_magic_accepted(static_cast<uint32_t>(read_member(words, layout.magic)), interface);
}

bool nv_turing_nvenc_buffer_method(uint16_t nvenc_class, NvTuringNvencBuffer buffer, uint32_t index, uint32_t* method) {
  uint32_t bit = 0;
  if (!class_bit(nvenc_class, NvTuringVideoEngine::Nvenc, &bit)) [[unlikely]] return false;
  const uint32_t m = route(kNvencRoutes, b(buffer), bit, index);
  if (m == kNone) [[unlikely]] return false;
  *method = m;
  return true;
}

bool nv_turing_nvenc_bind(mf::NvMemFifoPushWriter& push, uint16_t nvenc_class, ArrayView<const NvTuringNvencBinding> bindings) {
  return bind(push, bindings, [nvenc_class](const NvTuringNvencBinding& binding, uint32_t* method) {
    return nv_turing_nvenc_buffer_method(nvenc_class, binding.buffer, binding.index, method);
  });
}

bool nv_turing_nvenc_control(mf::NvMemFifoPushWriter& push, uint16_t nvenc_class, const NvTuringNvencControl& c) {
  namespace p = enc::set_control_params;
  uint32_t bit = 0;
  if (!class_bit(nvenc_class, NvTuringVideoEngine::Nvenc, &bit) || !in(enc::kSetControlParamsClasses, bit)) [[unlikely]] return false;
  // CODEC_TYPE: the headers name H264 = 3 only (status file, Open gaps).
  if (c.codec != NvTuringNvencCodec::H264 || c.subframe_mode > p::subframe_mode::kSliceOffsetsWithFlush || c.rate_control_mode > 0xff)
      [[unlikely]] {
    return false;
  }
  const uint32_t value = p::kCodecType.place(p::codec_type::kH264) | p::kToplevel.place(c.top_level) |
                         p::kForceOutPic.place(c.force_out_picture) | p::kForceOutCol.place(c.force_out_coloc) |
                         p::kMeonly.place(c.motion_estimation_only) | p::kSliceStatOn.place(c.slice_statistics) |
                         p::kGptimerOn.place(c.gptimer) | p::kStopProbUpdate.place(c.stop_probability_update) |
                         p::kDumpCycleCount.place(c.dump_cycle_count) | p::kMpecStatOn.place(c.mpec_statistics) |
                         p::kDebugMode.place(c.debug_mode) | p::kSubframeMode.place(c.subframe_mode) |
                         p::kRcstatWrite.place(c.rc_statistics_write) | p::kRcstatRead.place(c.rc_statistics_read) |
                         p::kEncryptOn.place(c.encrypt) | p::kRcmode.place(c.rate_control_mode);
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, enc::kSetControlParams, value));
}

bool nv_turing_nvenc_picture_index(mf::NvMemFifoPushWriter& push, uint16_t nvenc_class, uint32_t index) {
  uint32_t bit = 0;
  if (!class_bit(nvenc_class, NvTuringVideoEngine::Nvenc, &bit) || !in(enc::kSetPictureIndexClasses, bit)) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, enc::kSetPictureIndex, index));
}

bool nv_turing_nvenc_cores(mf::NvMemFifoPushWriter& push, uint16_t nvenc_class, ArrayView<const uint32_t> list) {
  uint32_t bit = 0;
  if (!class_bit(nvenc_class, NvTuringVideoEngine::Nvenc, &bit) || !in(enc::kSetTotalCoreNumClasses, bit) ||
      !in(enc::kSetPerCoreSetCoreIndexClasses, bit)) [[unlikely]] {
    return false;
  }
  return cores(push, list, kNvTuringNvencMaxCores, enc::kSetTotalCoreNum, enc::kSetPerCoreSetCoreIndex, enc::kSetPerCoreSetCoreIndexStride);
}

bool NvTuringNvencPicStatus::known_error() const { return ucode_error_status < venum::error_codes::kTotalErrCodes; }

bool nv_turing_nvenc_read_pic_status(ArrayView<const uint32_t> words, NvTuringNvencPicStatus* out) {
  namespace s = vstruct::nvenc_pic_stat_s;
  if (words.size() < s::kBytes / 4) [[unlikely]] return false;
  NvTuringNvencPicStatus r;
  r.picture_index = static_cast<uint32_t>(read_member(words, s::kPictureIndex));
  r.error_status = static_cast<uint32_t>(read_field(words, s::kErrorStatus));
  r.ucode_error_status = static_cast<uint32_t>(read_field(words, s::kUcodeErrorStatus));
  r.total_bit_count = static_cast<uint32_t>(read_member(words, s::kTotalBitCount));
  r.type1_bit_count = static_cast<uint32_t>(read_member(words, s::kType1BitCount));
  r.picture_type = static_cast<uint32_t>(read_member(words, s::kPicType));
  r.slices = static_cast<uint32_t>(read_member(words, s::kNumSlices));
  r.average_qp = static_cast<uint32_t>(read_member(words, s::kAvgqp));
  r.cycle_count = static_cast<uint32_t>(read_member(words, s::kCycleCount));
  r.hrd_fullness = static_cast<int32_t>(static_cast<uint32_t>(read_member(words, s::kHrdfullness)));
  r.bitstream_start = static_cast<uint32_t>(read_member(words, s::kBitstreamStartPos));
  r.last_valid_byte = static_cast<uint32_t>(read_member(words, s::kLastValidByteOffset));
  r.intra_macroblocks = static_cast<uint32_t>(read_member(words, s::kIntraMbCount));
  r.inter_macroblocks = static_cast<uint32_t>(read_member(words, s::kInterMbCount));
  r.min_qp = static_cast<uint32_t>(read_member(words, s::kActualMinQpUsed));
  r.max_qp = static_cast<uint32_t>(read_member(words, s::kActualMaxQpUsed));
  r.distortion_ssd = read_member(words, s::kTotalDistSsd);
  *out = r;
  return true;
}

// ---- NVJPG ----

uint32_t nv_turing_nvjpg_application(NvTuringNvjpgOperation operation) {
  return operation == NvTuringNvjpgOperation::Decode ? jpg::set_application_id::id::kNvjpgDecoder
                                                     : jpg::set_application_id::id::kNvjpgEncoder;
}

bool nv_turing_nvjpg_buffer_method(uint16_t nvjpg_class, NvTuringNvjpgBuffer buffer, uint32_t index, uint32_t* method) {
  uint32_t bit = 0;
  if (!class_bit(nvjpg_class, NvTuringVideoEngine::Nvjpg, &bit)) [[unlikely]] return false;
  const uint32_t m = route(kNvjpgRoutes, b(buffer), bit, index);
  if (m == kNone) [[unlikely]] return false;
  *method = m;
  return true;
}

bool nv_turing_nvjpg_bind(mf::NvMemFifoPushWriter& push, uint16_t nvjpg_class, ArrayView<const NvTuringNvjpgBinding> bindings) {
  return bind(push, bindings, [nvjpg_class](const NvTuringNvjpgBinding& binding, uint32_t* method) {
    return nv_turing_nvjpg_buffer_method(nvjpg_class, binding.buffer, binding.index, method);
  });
}

bool nv_turing_nvjpg_control(mf::NvMemFifoPushWriter& push, uint16_t nvjpg_class, const NvTuringNvjpgControl& c) {
  namespace p = jpg::set_control_params;
  uint32_t bit = 0;
  if (!class_bit(nvjpg_class, NvTuringVideoEngine::Nvjpg, &bit) || !in(jpg::kSetControlParamsClasses, bit)) [[unlikely]] return false;
  const uint32_t value = p::kGptimerOn.place(c.gptimer) | p::kDumpCycleCount.place(c.dump_cycle_count) | p::kDebugMode.place(c.debug_mode);
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, jpg::kSetControlParams, value));
}

bool nv_turing_nvjpg_picture_index(mf::NvMemFifoPushWriter& push, uint16_t nvjpg_class, uint32_t index) {
  uint32_t bit = 0;
  if (!class_bit(nvjpg_class, NvTuringVideoEngine::Nvjpg, &bit) || !in(jpg::kSetPictureIndexClasses, bit)) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, jpg::kSetPictureIndex, index));
}

bool nv_turing_nvjpg_cores(mf::NvMemFifoPushWriter& push, uint16_t nvjpg_class, ArrayView<const uint32_t> list) {
  uint32_t bit = 0;
  if (!class_bit(nvjpg_class, NvTuringVideoEngine::Nvjpg, &bit) || !in(jpg::kSetTotalCoreNumClasses, bit) ||
      !in(jpg::kSetPerCoreSetCoreIndexClasses, bit)) [[unlikely]] {
    return false;
  }
  return cores(push, list, kNvTuringNvjpgMaxCores, jpg::kSetTotalCoreNum, jpg::kSetPerCoreSetCoreIndex, jpg::kSetPerCoreSetCoreIndexStride);
}

bool nv_turing_nvjpg_pic_param_begin(ArrayView<uint32_t> words) {
  static_assert(vstruct::nvjpg_drv_pic_param_s::kBytes == kNvTuringNvjpgPicParamBytes);
  if (words.size() != kNvTuringNvjpgPicParamBytes / 4) [[unlikely]] return false;
  zero(words);
  return true;
}

bool nv_turing_nvjpg_read_status(ArrayView<const uint32_t> words, NvTuringNvjpgOperation operation, NvTuringNvjpgStatus* out) {
  namespace d = vstruct::nvjpg_dec_status;
  namespace e = vstruct::nvjpg_enc_status;
  static_assert(d::kBytes == kNvTuringNvjpgStatusBytes && e::kBytes == kNvTuringNvjpgStatusBytes);
  static_assert(d::kMcuX.offset == e::kMcuX.offset && d::kMcuY.offset == e::kMcuY.offset && d::kCycleCount.offset == e::kCycleCount.offset &&
                d::kErrorStatus.offset == e::kErrorStatus.offset);
  if (words.size() < kNvTuringNvjpgStatusBytes / 4) [[unlikely]] return false;
  NvTuringNvjpgStatus r;
  r.bytes = static_cast<uint32_t>(read_member(words, operation == NvTuringNvjpgOperation::Decode ? d::kBytesOffset : e::kBitstreamSize));
  r.mcu_x = static_cast<uint32_t>(read_member(words, d::kMcuX));
  r.mcu_y = static_cast<uint32_t>(read_member(words, d::kMcuY));
  r.cycle_count = static_cast<uint32_t>(read_member(words, d::kCycleCount));
  r.error_status = static_cast<uint32_t>(read_member(words, d::kErrorStatus));
  *out = r;
  return true;
}

}  // namespace hardware::nv_turing
