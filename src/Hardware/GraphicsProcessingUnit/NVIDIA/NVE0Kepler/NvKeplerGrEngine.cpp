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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"

namespace hardware::nv_kepler {

namespace {

using S = NvKeplerStatus;
namespace mf = nv_memfifo;
namespace fal = nv_falcon;

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

// 8.1: the PGRAPH images and where each goes.
constexpr const char* kImageNames[4] = {"fuc409c", "fuc409d", "fuc41ac", "fuc41ad"};

bool describe_falcon_chip(uint16_t chipset, fal::NvFalconChip* out) { return fal::nv_falcon_chip(chipset, out); }

fal::NvFalconConfig falcon_config(const fal::NvFalconChip& chip, bool chip_ok, fal::NvFalconEngine engine, bool* ok) {
  fal::NvFalconConfig config;
  if (!chip_ok || fal::nv_falcon_config(chip, engine, fal::NvFalconEngineSpec{}, &config) != fal::NvFalconStatus::Ok) [[unlikely]] {
    *ok = false;
  }
  return config;
}

void name_into(char (&out)[48], const char* name) {
  uint32_t i = 0;
  for (; name[i] != '\0' && i + 1 < sizeof(out); ++i) out[i] = name[i];
  out[i] = '\0';
}

[[nodiscard]] S map_object(NvKeplerVm& vm, const NvKeplerObject& object, bool privileged, NvKeplerMapping* out) {
  NvKeplerMapRequest request;
  request.bytes = object.bytes;
  request.physical = object.address;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.page_shift = 12;
  request.privileged = privileged;
  return vm.map(request, out);
}

void unmap_if(NvKeplerVm& vm, NvKeplerMapping* mapping) {
  if (mapping->valid()) (void)vm.unmap(mapping);
  *mapping = NvKeplerMapping{};
}

void release_if(NvKeplerInstmem& instmem, NvKeplerObject* object) {
  if (object->valid()) (void)instmem.release(*object);
  *object = NvKeplerObject{};
}

}  // namespace

NvKeplerStatus nvk_status_from_falcon(fal::NvFalconStatus status) {
  switch (status) {
    case fal::NvFalconStatus::Ok: return S::Ok;
    case fal::NvFalconStatus::Timeout: return S::Timeout;
    case fal::NvFalconStatus::BadArgument: return S::BadArgument;
    case fal::NvFalconStatus::OutOfRange:
    case fal::NvFalconStatus::BadImage:
    case fal::NvFalconStatus::NoSignature:
    case fal::NvFalconStatus::FirmwareError:
    case fal::NvFalconStatus::Protocol: return S::BadFirmware;
    case fal::NvFalconStatus::NoFirmware: return S::NoFirmware;
    case fal::NvFalconStatus::Unsupported: return S::Unsupported;
    case fal::NvFalconStatus::DeviceLost: return S::DeviceLost;
    case fal::NvFalconStatus::OutOfMemory:
    case fal::NvFalconStatus::QueueFull: return S::OutOfMemory;
    case fal::NvFalconStatus::NotProbed:
    case fal::NvFalconStatus::PrivBlocked: return S::BadState;
  }
  return S::BadState;
}

Optional<uint32_t> nvk_fecs_instance_word(uint64_t instance_address) {
  if ((instance_address & (kPage - 1)) != 0 || instance_address >= (uint64_t{1} << 40)) [[unlikely]] return {};
  return kNvKeplerFecsCurrentValid | static_cast<uint32_t>(instance_address >> 12);
}

NvKeplerStatus nvk_gr_read_firmware(driver::IFirmwareSource& source, const NvKeplerChip& chip, NvKeplerGrFirmware* out) {
  if (!out) [[unlikely]] return S::BadArgument;
  out->missing[0] = '\0';
  ByteBuffer* images[4] = {&out->fecs_code, &out->fecs_data, &out->gpccs_code, &out->gpccs_data};
  for (uint32_t i = 0; i < 4; ++i) {
    char prefixed[64], plain[64];
    if (!nv_kepler_firmware_name(chip, kImageNames[i], true, ArrayView<char>(prefixed, sizeof(prefixed))) ||
        !nv_kepler_firmware_name(chip, kImageNames[i], false, ArrayView<char>(plain, sizeof(plain)))) [[unlikely]] {
      return S::BadArgument;
    }
    const StringView names[2] = {StringView(prefixed), StringView(plain)};
    if (!source.read_first(ArrayView<const StringView>(names, 2), *images[i])) {
      images[i]->clear();
      name_into(out->missing, plain);
      return S::NoFirmware;
    }
    if (images[i]->size() == 0 || (images[i]->size() & 3) != 0) [[unlikely]] {
      name_into(out->missing, plain);
      return S::BadFirmware;
    }
  }
  return S::Ok;
}

NvKeplerGrBuffers NvKeplerGrMappings::vas(uint32_t bundle_bytes) const {
  NvKeplerGrBuffers b;
  b.pagepool_va = pagepool.va;
  b.bundle_va = bundle.va;
  b.bundle_bytes = bundle_bytes;
  b.attrib_va = attrib.va;
  return b;
}

NvKeplerStatus nvk_gr_map_buffers(NvKeplerGrEngine& gr, NvKeplerVm& vm, NvKeplerGrMappings* out) {
  if (!out || !gr.pagepool().valid() || !gr.bundle().valid() || !gr.attrib().valid()) [[unlikely]] return S::BadState;
  NvKeplerGrMappings maps;
  // 11.2: the page pool and the bundle CB privileged, the attribute CB not (privileged only from GP100 on).
  S status = map_object(vm, gr.pagepool(), true, &maps.pagepool);
  if (status == S::Ok) status = map_object(vm, gr.bundle(), true, &maps.bundle);
  if (status == S::Ok) status = map_object(vm, gr.attrib(), false, &maps.attrib);
  if (status != S::Ok) [[unlikely]] {
    nvk_gr_unmap_buffers(vm, &maps);
    return status;
  }
  *out = maps;
  return S::Ok;
}

void nvk_gr_unmap_buffers(NvKeplerVm& vm, NvKeplerGrMappings* mappings) {
  unmap_if(vm, &mappings->attrib);
  unmap_if(vm, &mappings->bundle);
  unmap_if(vm, &mappings->pagepool);
}

// ---- NvKeplerGrEngine ----

NvKeplerGrEngine::NvKeplerGrEngine(allocators::IAllocator& allocator, NvKeplerFifoManager& fifo, const NvKeplerGrTopology& topology)
    : allocator_(allocator),
      fifo_(fifo),
      topology_(topology),
      falcon_ok_(describe_falcon_chip(fifo.chip().chipset, &falcon_chip_)),
      fecs_(fifo.instmem().bar0(), fifo.instmem().time(), falcon_config(falcon_chip_, falcon_ok_, fal::NvFalconEngine::Fecs, &falcon_ok_)),
      gpccs_(fifo.instmem().bar0(), fifo.instmem().time(), falcon_config(falcon_chip_, falcon_ok_, fal::NvFalconEngine::Gpccs, &falcon_ok_)),
      falcon_gr_(fecs_, gpccs_, falcon_chip_) {}

NvKeplerStatus NvKeplerGrEngine::start(const NvKeplerGrFirmware& firmware) {
  if (!fifo_.ready() || topology_.tpc_total == 0) [[unlikely]] return S::BadState;
  const Optional<uint32_t> runlist = fifo_.engine_runlist(NvKeplerEngineKind::Gr);
  if (!runlist.has_value() || !falcon_ok_) [[unlikely]] return S::BadState;
  if (!falcon_gr_.supported()) [[unlikely]] return S::Unsupported;
  // Kepler has no ACR (8.1): an empty code image would mean "already bootstrapped", which cannot be true here.
  if (firmware.fecs_code.size() == 0 || firmware.fecs_data.size() == 0 || firmware.gpccs_code.size() == 0 || firmware.gpccs_data.size() == 0)
      [[unlikely]] {
    return S::NoFirmware;
  }
  ready_ = false;
  fal::NvFalconGrImages images;
  images.fecs_code = firmware.fecs_code.view();
  images.fecs_data = firmware.fecs_data.view();
  images.gpccs_code = firmware.gpccs_code.view();
  images.gpccs_data = firmware.gpccs_data.view();
  fal::NvFalconGrSizes sizes;
  S status = nvk_status_from_falcon(falcon_gr_.start_external(images, &sizes));
  if (status != S::Ok) [[unlikely]] return status;
  if (sizes.context == 0 || sizes.context > kNvKeplerMaxContextBytes || (sizes.context & 3) != 0) [[unlikely]] return S::BadFirmware;
  const bool keep_golden = golden_ && golden_->size() != 0 && sizes.context == sizes_.context;
  // Contexts made from the old image cannot follow a firmware whose image has another size.
  if (!keep_golden && contexts_ != 0) [[unlikely]] return S::BadFirmware;
  sizes_ = sizes;
  const bool had_buffers = pagepool_.valid();
  if (!had_buffers) {
    status = allocate_buffers();
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (!keep_golden) {
    golden_.reset();
    status = build_golden(runlist.value());
    if (status != S::Ok) [[unlikely]] {
      golden_.reset();
      if (!had_buffers && !scratch_channel_) free_buffers();   // (a golden channel that could not be destroyed may still use them)
      return status;
    }
  }
  ready_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerGrEngine::stop() {
  if (contexts_ != 0) [[unlikely]] return S::BadState;
  ready_ = false;
  const S scratch = release_scratch();
  if (scratch != S::Ok) [[unlikely]] return scratch;
  free_buffers();
  golden_.reset();
  return S::Ok;
}

NvKeplerStatus NvKeplerGrEngine::suspend() {
  ready_ = false;
  if (!falcon_ok_) [[unlikely]] return S::BadState;
  return nvk_status_from_falcon(falcon_gr_.reset());
}

NvKeplerStatus NvKeplerGrEngine::allocate_buffers() {
  NvKeplerInstmem& im = fifo_.instmem();
  // 11.2 alignments are 0x100, 0x100 and 0x1000; every buffer is mapped with 4 KiB pages, so each is page aligned and sized.
  const Optional<NvKeplerObject> pagepool = im.allocate(kNvKeplerPagePoolBytes, kPage);
  const Optional<NvKeplerObject> bundle = pagepool.has_value() ? im.allocate(round_page(fifo_.chip().bundle_cb_bytes), kPage) : Optional<NvKeplerObject>();
  const Optional<NvKeplerObject> attrib =
      bundle.has_value() ? im.allocate(round_page(nvk_attrib_cb_bytes(topology_.tpc_total)), kPage) : Optional<NvKeplerObject>();
  if (!attrib.has_value()) [[unlikely]] {
    if (pagepool.has_value()) (void)im.release(pagepool.value());
    if (bundle.has_value()) (void)im.release(bundle.value());
    return S::OutOfMemory;
  }
  pagepool_ = pagepool.value();
  bundle_ = bundle.value();
  attrib_ = attrib.value();
  return S::Ok;
}

void NvKeplerGrEngine::free_buffers() {
  NvKeplerInstmem& im = fifo_.instmem();
  release_if(im, &attrib_);
  release_if(im, &bundle_);
  release_if(im, &pagepool_);
}

NvKeplerStatus NvKeplerGrEngine::release_scratch() {
  if (scratch_channel_) {
    const S destroyed = scratch_channel_->destroy();
    if (destroyed != S::Ok) [[unlikely]] return destroyed;   // the hardware may still use it: keep everything
    scratch_channel_.reset();
  }
  if (scratch_vm_) {
    nvk_gr_unmap_buffers(*scratch_vm_, &scratch_buffers_);
    unmap_if(*scratch_vm_, &scratch_map_);
    scratch_vm_->shutdown();
    scratch_vm_.reset();
  }
  release_if(fifo_.instmem(), &scratch_buffer_);
  return S::Ok;
}

NvKeplerStatus NvKeplerGrEngine::build_golden(uint32_t runlist) {
  NvKeplerInstmem& im = fifo_.instmem();
  // A golden channel left from a failed build is given back first (or still cannot be).
  S status = release_scratch();
  if (status != S::Ok) [[unlikely]] return status;
  scratch_vm_ = UniquePointer<NvKeplerVm>::make(allocator_, allocator_, im, nullptr);
  if (!scratch_vm_) [[unlikely]] return S::OutOfMemory;
  status = scratch_vm_->initialize();
  if (status == S::Ok) {
    scratch_channel_ = UniquePointer<NvKeplerChannel>::make(allocator_, fifo_, *scratch_vm_);
    if (!scratch_channel_) [[unlikely]] status = S::OutOfMemory;
  }
  if (status == S::Ok) {
    // The golden channel never submits work: the smallest ring and push buffer the channel takes.
    NvKeplerChannelConfig config;
    config.runlist = runlist;
    config.gpfifo_entries = 2;
    config.push_bytes = static_cast<uint32_t>(kPage);
    status = scratch_channel_->create(config);
  }
  if (status == S::Ok) status = nvk_gr_map_buffers(*this, *scratch_vm_, &scratch_buffers_);
  if (status == S::Ok) {
    // 11.5 step 5: 0x80000 + context-size bytes, mapped privileged (10.3: GR contexts are mapped privileged).
    const Optional<NvKeplerObject> buffer = im.allocate(round_page(kNvKeplerGoldenOffset + sizes_.context), kPage);
    if (!buffer.has_value()) [[unlikely]] {
      status = S::OutOfMemory;
    } else {
      scratch_buffer_ = buffer.value();
      status = map_object(*scratch_vm_, scratch_buffer_, true, &scratch_map_);
    }
  }
  if (status == S::Ok) status = golden_steps();
  const S released = release_scratch();
  return status != S::Ok ? status : released;
}

NvKeplerStatus NvKeplerGrEngine::golden_steps() {
  NvKeplerInstmem& im = fifo_.instmem();
  driver::IRegisterSpace& bar0 = im.bar0();
  driver::ITimeSource& time = im.time();
  NvKeplerChannel& channel = *scratch_channel_;
  const Optional<uint32_t> word = nvk_fecs_instance_word(channel.instance().address);
  if (!word.has_value()) [[unlikely]] return S::BadState;
  // The GR context pointer of the golden channel: buffer VA + 0x80000, virtual mode (10.3).
  S status = channel.bind_context(NvKeplerContextEngine::Gr, scratch_map_.va + kNvKeplerGoldenOffset);
  if (status != S::Ok) [[unlikely]] return status;
  // Steps 1-4.
  status = nvk_gr_golden_prepare(bar0, time);
  // Step 6, NVIDIA's firmware: BIND_POINTER, then the image header words.
  if (status == S::Ok) status = nvk_status_from_falcon(falcon_gr_.bind_pointer(word.value()));
  ByteView image;
  if (status == S::Ok && !scratch_buffer_.view.try_subview(kNvKeplerGoldenOffset, sizes_.context, &image)) [[unlikely]] status = S::BadState;
  if (status == S::Ok) {
    const bool written = mf::nvmf_store32(image, kNvKeplerCtxZcullMode, 1) && mf::nvmf_store32(image, kNvKeplerCtxZcullPtr, 0) &&
                         mf::nvmf_store32(image, kNvKeplerCtxPm, 0) && mf::nvmf_store32(image, kNvKeplerCtxPmPtr, 0);
    status = written ? im.flush() : S::BadState;
  }
  // Step 7, with the buffers at their VAs in the golden channel.
  if (status == S::Ok) status = nvk_gr_golden_state(bar0, time, fifo_.chip(), topology_, scratch_buffers_.vas(fifo_.chip().bundle_cb_bytes));
  // Step 8: WFI_GOLDEN_SAVE, then 0x409b00 bit 31 cleared.
  if (status == S::Ok) {
    status = nvk_status_from_falcon(falcon_gr_.wfi_golden_save(word.value()));
    if (status == S::Ok) (void)bar0.update32(fal::gr::kCurrentContext, kNvKeplerFecsCurrentValid, 0);
  }
  // Step 9: the image copied out; the pointer cleared whatever happened.
  if (status == S::Ok) {
    golden_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!golden_ || !golden_->append(ConstByteView(image))) [[unlikely]] {
      golden_.reset();
      status = S::OutOfMemory;
    }
  }
  const S cleared = channel.bind_context(NvKeplerContextEngine::Gr, 0);
  return status != S::Ok ? status : cleared;
}

// ---- NvKeplerGrContext ----

NvKeplerStatus NvKeplerGrContext::create() {
  if (live_ || !gr_.ready() || !channel_.live()) [[unlikely]] return S::BadState;
  const Optional<uint32_t> runlist = gr_.fifo().engine_runlist(NvKeplerEngineKind::Gr);
  if (!runlist.has_value() || channel_.runlist() != runlist.value()) [[unlikely]] return S::BadState;
  NvKeplerInstmem& im = gr_.fifo().instmem();
  const NvKeplerChip& chip = gr_.fifo().chip();
  S status = nvk_gr_map_buffers(gr_, vm_, &buffers_);
  if (status != S::Ok) [[unlikely]] return status;
  // The mmio list (11.5): 0x1000 bytes, 0x100 aligned (page aligned here, for its 4 KiB mapping), privileged.
  const Optional<NvKeplerObject> mmio = im.allocate(kNvKeplerMmioListBytes, kPage);
  if (!mmio.has_value()) [[unlikely]] status = S::OutOfMemory;
  if (status == S::Ok) {
    mmio_ = mmio.value();
    status = map_object(vm_, mmio_, true, &mmio_map_);
  }
  if (status == S::Ok) {
    NvKeplerMmioList list(mmio_.view.first(kNvKeplerMmioListBytes));
    status = nvk_gr_write_buffers(list, im.bar0(), chip, gr_.topology(), buffers_.vas(chip.bundle_cb_bytes));
    if (status == S::Ok && list.overflowed()) [[unlikely]] status = S::BadState;
    mmio_pairs_ = list.pairs();
  }
  // The context buffer: the golden image with the NVIDIA firmware's header words (11.5), mapped privileged and 4 KiB aligned (10.3).
  const uint32_t bytes = gr_.context_bytes();
  if (status == S::Ok) {
    const Optional<NvKeplerObject> context = im.allocate(round_page(bytes), kPage);
    if (!context.has_value()) [[unlikely]] status = S::OutOfMemory;
    else context_ = context.value();
  }
  if (status == S::Ok) {
    ByteView image;
    const uint64_t list_va = mmio_map_.va;
    const bool written = context_.view.try_subview(0, bytes, &image) && image.copy_from(gr_.golden()) &&
                         mf::nvmf_store32(image, kNvKeplerCtxSaveOps, 0) && mf::nvmf_store32(image, kNvKeplerCtxRestoreOps, 0) &&
                         mf::nvmf_store32(image, kNvKeplerCtxPatchCount, mmio_pairs_) &&
                         mf::nvmf_store32(image, kNvKeplerCtxPatchLo, static_cast<uint32_t>(list_va)) &&
                         mf::nvmf_store32(image, kNvKeplerCtxPatchHi, static_cast<uint32_t>(list_va >> 32)) &&
                         mf::nvmf_store32(image, kNvKeplerCtxZcullMode, 1) && mf::nvmf_store32(image, kNvKeplerCtxZcullPtr, 0) &&
                         mf::nvmf_store32(image, kNvKeplerCtxPm, 0) && mf::nvmf_store32(image, kNvKeplerCtxPmPtr, 0);
    if (!written) [[unlikely]] status = S::BadState;
  }
  if (status == S::Ok) status = map_object(vm_, context_, true, &context_map_);
  if (status == S::Ok) status = im.flush();
  if (status == S::Ok) {
    status = channel_.bind_context(NvKeplerContextEngine::Gr, context_map_.va);
    bound_ = status == S::Ok;
  }
  if (status != S::Ok) [[unlikely]] {
    release();
    return status;
  }
  live_ = true;
  ++gr_.contexts_;
  return S::Ok;
}

NvKeplerStatus NvKeplerGrContext::destroy() {
  if (!live_) return S::Ok;
  // The context pointer lives in the channel's instance block: while that block exists the engine may load this context.
  if (channel_.instance().valid()) [[unlikely]] return S::BadState;
  bound_ = false;
  release();
  live_ = false;
  --gr_.contexts_;
  return S::Ok;
}

void NvKeplerGrContext::release() {
  NvKeplerInstmem& im = gr_.fifo().instmem();
  if (bound_ && channel_.live()) (void)channel_.bind_context(NvKeplerContextEngine::Gr, 0);
  bound_ = false;
  unmap_if(vm_, &context_map_);
  unmap_if(vm_, &mmio_map_);
  nvk_gr_unmap_buffers(vm_, &buffers_);
  release_if(im, &context_);
  release_if(im, &mmio_);
  mmio_pairs_ = 0;
}

}  // namespace hardware::nv_kepler
