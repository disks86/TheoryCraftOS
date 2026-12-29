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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraph.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint64_t kPage = 0x1000;

uint64_t page_round(uint64_t bytes) { return (bytes + (kPage - 1)) & ~(kPage - 1); }

// The kernel channel the golden context is generated on: no software object, the smallest ring and push buffer.
NvFermiChannelConfig golden_channel_config() {
  NvFermiChannelConfig config;
  config.gpfifo_entries = 16;
  config.push_bytes = 0x1000;
  config.software_object = false;
  return config;
}

}  // namespace

const char* nvf_graph_step_name(NvFermiGraphStep step) {
  switch (step) {
    case NvFermiGraphStep::None: return "none";
    case NvFermiGraphStep::Firmware: return "firmware";
    case NvFermiGraphStep::Buffers: return "global buffers";
    case NvFermiGraphStep::Init: return "init sequence";
    case NvFermiGraphStep::Channel: return "golden-context channel";
    case NvFermiGraphStep::Golden: return "golden context";
    case NvFermiGraphStep::Done: return "done";
  }
  return "?";
}

NvFermiGrInitParams NvFermiGraph::init_params() const {
  NvFermiGrInitParams params;
  params.mmu_wr = memory_.mmu_wr();
  params.mmu_rd = memory_.mmu_rd();
  params.firmware = NvFermiCtxFirmware::Nvidia;
  return params;
}

NvFermiStatus NvFermiGraph::fail(NvFermiGraphStep step, NvFermiStatus status) {
  if (golden_channel_ < kNvfChannels) {
    (void)fifo_.destroy_channel(golden_channel_);
    golden_channel_ = kNvfChannels;
  }
  release_globals();
  golden_.clear();
  failed_ = step;
  ready_ = false;
  return status;
}

NvFermiStatus NvFermiGraph::start(driver::IFirmwareSource& source, const NvFermiGrTopology& topology) {
  if (ready_) return NvFermiStatus::Ok;
  failed_ = NvFermiGraphStep::None;
  missing_.clear();
  info_ = NvFermiCtxInfo{};
  if (topology.tpc_total == 0) [[unlikely]] return fail(NvFermiGraphStep::Buffers, NvFermiStatus::BadArgument);
  topology_ = topology;

  // 8.2: NVIDIA's firmware (the built-in images are the G6 gap).
  const NvFermiStatus read = nvf_ctx_read_nvidia_firmware(source, chip_.chipset, &firmware_, &missing_);
  if (read != NvFermiStatus::Ok) return fail(NvFermiGraphStep::Firmware, read);   // (NoFirmware: not installed, an ordinary outcome)

  // 11.2 item 2: the global buffers, once for every channel. VRAM blocks are page aligned, more than the 0x100 / 0x1000 asked for.
  zbc_.set_defaults();
  attrib_bytes_ = page_round(nvf_gr_attrib_buffer_bytes(chip_, topology_));
  const uint64_t sizes[3] = {kNvfPagePoolBytes, page_round(kNvfBundleBytes), attrib_bytes_};
  uint64_t* const targets[3] = {&page_pool_, &bundle_, &attrib_};
  for (uint32_t i = 0; i < 3; ++i) {
    nv_memfifo::NvMemFifoVramRequest request;
    request.bytes = sizes[i];
    request.page_bytes = kPage;
    const Optional<nv_memfifo::NvMemFifoVramBlock> block = memory_.allocate_vram(request);
    if (!block.has_value()) [[unlikely]] return fail(NvFermiGraphStep::Buffers, NvFermiStatus::NoSpace);
    *targets[i] = block.value().address;
  }

  // 7.6 steps 1-17: the init sequence and the firmware with its context size.
  NvFermiStatus status = nvf_gr_bring_up(chip_, topology_, zbc_, init_params(), firmware_.images(), 0, bar0_, time_, &info_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiGraphStep::Init, status);

  // 11.3 on a kernel channel.
  status = generate_golden();
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;   // (generate_golden failed through fail())
  failed_ = NvFermiGraphStep::Done;
  ready_ = true;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiGraph::generate_golden() {
  uint32_t id = kNvfChannels;
  NvFermiStatus status = fifo_.create_channel(golden_channel_config(), &id);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiGraphStep::Channel, status);
  golden_channel_ = id;
  NvFermiGoldenParams params;
  params.firmware = NvFermiCtxFirmware::Nvidia;
  params.context_bytes = info_.context_bytes;
  params.instance = fifo_.channel_instance(id);
  Mappings mappings;   // (they go with the channel's address space when it is destroyed below)
  status = map_globals(id, mappings, &params.globals);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiGraphStep::Channel, status);
  // Step 5: 0x80000 + context_size bytes the CPU can read (instance memory), mapped into the channel.
  const uint64_t bytes = uint64_t{kNvfGoldenDummyBytes} + info_.context_bytes;
  const Optional<NvFermiInstanceBlock> buffer = memory_.instance().allocate(bytes, kPage, true);
  if (!buffer.has_value()) [[unlikely]] return fail(NvFermiGraphStep::Channel, NvFermiStatus::NoSpace);
  status = map_vram(id, buffer.value().vram, page_round(bytes), true, mappings, &params.buffer_va);
  if (status == NvFermiStatus::Ok) {
    params.buffer = buffer.value().view;
    golden_.clear();
    if (!golden_.put_zeros(info_.context_bytes)) [[unlikely]] {
      status = NvFermiStatus::NoSpace;
    } else {
      NvFermiFecs fecs(bar0_, time_, NvFermiCtxFirmware::Nvidia);
      status = nvf_gr_golden_generate(chip_, topology_, params, *this, fecs, bar0_, time_, golden_.writable_view());
    }
  }
  // The channel and its buffer are not needed after the save (the image was copied out); the buffer's mapping goes with the channel.
  (void)fifo_.destroy_channel(id);
  golden_channel_ = kNvfChannels;
  (void)memory_.instance().release(buffer.value().vram);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiGraphStep::Golden, status);
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiGraph::bind_graph_context(uint64_t va) {
  return fifo_.bind_engine_context(golden_channel_, NvFermiEngine::Graph, va);
}

NvFermiStatus NvFermiGraph::unbind_graph_context() { return fifo_.unbind_engine_context(golden_channel_, NvFermiEngine::Graph); }

void NvFermiGraph::Mappings::undo(NvFermiMemory& memory, NvFermiFifo& fifo, uint32_t id) {
  NvFermiVm* vm = fifo.channel_vm(id);
  for (uint32_t i = count; i-- > 0;) {
    if (vm != nullptr) (void)memory.unmap(*vm, entries[i].va, entries[i].bytes, entries[i].mapped);
    (void)fifo.release_va(id, entries[i].va);
  }
  count = 0;
}

NvFermiStatus NvFermiGraph::map_vram(uint32_t id, uint64_t vram, uint64_t bytes, bool privileged, Mappings& mappings, uint64_t* va) {
  if (mappings.count >= Mappings::kMax) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiVm* vm = fifo_.channel_vm(id);
  if (vm == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  const Optional<uint64_t> at = fifo_.allocate_va(id, bytes, kPage);
  if (!at.has_value()) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiMapping mapping;
  mapping.va = at.value();
  mapping.bytes = bytes;
  mapping.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  mapping.physical = vram;
  mapping.page_shift = 12;   // 11.2: 4 KiB pages
  mapping.kind = 0;          // pitch, uncompressed
  mapping.privileged = privileged;
  NvFermiMapped mapped;
  const NvFermiStatus status = memory_.map(*vm, mapping, &mapped);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    (void)fifo_.release_va(id, at.value());
    return status;
  }
  mappings.entries[mappings.count++] = {at.value(), bytes, mapped};
  *va = at.value();
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiGraph::map_globals(uint32_t id, Mappings& mappings, NvFermiGrGlobals* out) {
  NvFermiStatus status = map_vram(id, page_pool_, kNvfPagePoolBytes, true, mappings, &out->page_pool_va);
  if (status == NvFermiStatus::Ok) status = map_vram(id, bundle_, page_round(kNvfBundleBytes), true, mappings, &out->bundle_va);
  if (status == NvFermiStatus::Ok) status = map_vram(id, attrib_, attrib_bytes_, false, mappings, &out->attrib_va);
  return status;
}

void NvFermiGraph::release_globals() {
  uint64_t* const blocks[3] = {&page_pool_, &bundle_, &attrib_};
  for (uint64_t* block : blocks) {
    if (*block != 0) (void)memory_.release_vram(*block);
    *block = 0;
  }
  attrib_bytes_ = 0;
}

void NvFermiGraph::stop() {
  for (uint32_t id = 0; id < kNvfChannels; ++id) forget(id);
  if (golden_channel_ < kNvfChannels) {
    (void)fifo_.destroy_channel(golden_channel_);
    golden_channel_ = kNvfChannels;
  }
  release_globals();
  golden_.clear();
  ready_ = false;
}

NvFermiStatus NvFermiGraph::attach(uint32_t id) {
  if (!ready_ || id >= kNvfChannels || contexts_[id].used || fifo_.channel_state(id) != NvFermiChannelState::Live) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  Context context;
  Mappings mappings;
  NvFermiGrGlobals globals;
  NvFermiStatus status = map_globals(id, mappings, &globals);
  NvFermiPatchList list;
  if (status == NvFermiStatus::Ok) status = nvf_gr_patch_list(chip_, topology_, globals, &list);
  // 11.2 items 1 and 3: the image (a copy of the golden one) and the patch buffer, in instance memory so the CPU can fill them.
  if (status == NvFermiStatus::Ok) {
    const Optional<NvFermiInstanceBlock> image = memory_.instance().allocate(info_.context_bytes, kPage, false);
    const Optional<NvFermiInstanceBlock> patch = memory_.instance().allocate(kNvfPatchListBytes, kPage, false);
    if (image.has_value()) context.image = image.value();
    if (patch.has_value()) context.patch = patch.value();
    if (!image.has_value() || !patch.has_value()) [[unlikely]] status = NvFermiStatus::NoSpace;
  }
  uint64_t patch_va = 0;
  if (status == NvFermiStatus::Ok) status = map_vram(id, context.patch.vram, kNvfPatchListBytes, true, mappings, &patch_va);
  if (status == NvFermiStatus::Ok) status = map_vram(id, context.image.vram, page_round(info_.context_bytes), true, mappings, &context.image_va);
  if (status == NvFermiStatus::Ok) {
    status = nvf_gr_fill_channel_context(NvFermiCtxFirmware::Nvidia, golden_.view(), list, patch_va, context.image.view, context.patch.view);
  }
  // RAMFC 0x210/0x214 = VA | 4, then the BAR flush that also pushes the CPU's writes above to VRAM (5.5).
  if (status == NvFermiStatus::Ok) status = fifo_.bind_engine_context(id, NvFermiEngine::Graph, context.image_va);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    mappings.undo(memory_, fifo_, id);
    if (context.image.view.data() != nullptr) (void)memory_.instance().release(context.image.vram);
    if (context.patch.view.data() != nullptr) (void)memory_.instance().release(context.patch.vram);
    return status;
  }
  context.used = true;
  contexts_[id] = context;
  ++live_contexts_;
  return NvFermiStatus::Ok;
}

void NvFermiGraph::forget(uint32_t id) {
  if (id >= kNvfChannels || !contexts_[id].used) return;
  Context& context = contexts_[id];
  (void)memory_.instance().release(context.image.vram);
  (void)memory_.instance().release(context.patch.vram);
  context = Context{};
  --live_contexts_;
}

bool NvFermiGraph::recover() {
  if (!ready_) [[unlikely]] return false;
  NvFermiGrRecovery recovery;
  recovery.topology = &topology_;
  recovery.zbc = &zbc_;
  recovery.init = init_params();
  recovery.images = firmware_.images();
  recovery.context_bytes = info_.context_bytes;
  NvFermiCtxInfo info;
  halt_failed_ = false;
  const NvFermiStatus status = nvf_gr_reset_recover(chip_, recovery, bar0_, time_, &info, &halt_failed_);
  ++recoveries_;
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    ready_ = false;   // the contexts stay until their channels go; no new one is attached
    return false;
  }
  return true;
}

bool NvFermiGraph::interrupt(NvFermiGrReport* report) {
  return nvf_gr_interrupt(bar0_, topology_, NvFermiFirmwareKind::Nvidia, report);
}

NvFermiStatus NvFermiGraph::zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index) {
  *index = 0;
  if (!ready_) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiStatus status = zbc_.add_color(format, ds, l2, index);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  NvFermiZbc::write_color(bar0_, *index, zbc_.color(*index));
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiGraph::zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index) {
  *index = 0;
  if (!ready_) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiStatus status = zbc_.add_depth(format, ds, l2, index);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  NvFermiZbc::write_depth(bar0_, *index, zbc_.depth(*index));
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
