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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {

namespace {

using S = NvGspDeviceStatus;

NvGspDeviceResult fail(S status) {
  NvGspDeviceResult result;
  result.status = status;
  return result;
}

// Reads one image into a fresh buffer. False when the chip does not use the image with this version (`*used` false) or the source has
// no such file (`*used` true, `name` set).
bool read_image(driver::IFirmwareSource& source, allocators::IAllocator& allocator, const NvGspChip& chip, NvGspVersion version, NvGspImage image,
                UniquePointer<ByteBuffer>& file, NvGspFirmwareName* name, bool* used, bool* no_memory) {
  *used = nv_gsp_firmware_name(chip, version, image, name);
  *no_memory = false;
  if (!*used) return false;
  file = UniquePointer<ByteBuffer>::make(allocator, allocator);
  if (!file) [[unlikely]] {
    *no_memory = true;
    return false;
  }
  if (!source.read(name->view(), *file)) {   // an absent file is an ordinary outcome (another version may have it)
    file.reset();
    return false;
  }
  return true;
}

void copy_text(char* out, uint64_t capacity, StringView a, StringView b) {
  uint64_t at = 0;
  for (char c : a) {
    if (at + 1 >= capacity) break;
    out[at++] = c;
  }
  for (char c : b) {
    if (at + 1 >= capacity) break;
    out[at++] = c;
  }
  out[at] = '\0';
}

}  // namespace

const char* nv_gsp_device_status_name(NvGspDeviceStatus status) {
  switch (status) {
    case S::Ok: return "running";
    case S::BadArgument: return "bad argument";
    case S::NotGspChip: return "not a GSP-RM chip";
    case S::Prepare: return "GPU not ready (GFW boot, WPR2 or flush page)";
    case S::NoFirmware: return "no firmware";
    case S::BadFirmware: return "malformed firmware";
    case S::Layout: return "VRAM too small for WPR2";
    case S::NoFwsec: return "no FWSEC in the VBIOS";
    case S::OutOfMemory: return "out of memory";
    case S::Rpc: return "boot RPCs failed";
    case S::Boot: return "booter boot failed";
    case S::Fsp: return "FSP boot failed";
    case S::PostInit: return "GSP-RM did not finish its boot";
    case S::BadReply: return "RM reported no usable VRAM";
    case S::Objects: return "RM client failed";
  }
  return "unknown";
}

// --- NvGspFirmwareSet

bool NvGspFirmwareSet::load(driver::IFirmwareSource& source, const NvGspChip& chip, NvGspVersion version, NvGspFirmwareName* missing,
                            NvGspFirmwareError* error) {
  release();
  *missing = NvGspFirmwareName{};
  *error = NvGspFirmwareError::None;
  bool used = false, no_memory = false;
  // A required image: absent or malformed ends the load with its name.
  auto required = [&](NvGspImage image, UniquePointer<ByteBuffer>& file) -> bool {
    if (read_image(source, allocator_, chip, version, image, file, missing, &used, &no_memory)) return true;
    if (no_memory) [[unlikely]] *error = NvGspFirmwareError::OutOfMemory;
    return false;
  };
  auto fail_parse = [&](NvGspFirmwareError parsed, NvGspImage image) {
    *error = parsed;
    (void)nv_gsp_firmware_name(chip, version, image, missing);
    release();
    return false;
  };
  if (!required(NvGspImage::Gsp, rm_file_) || !required(NvGspImage::Bootloader, bootloader_file_)) {
    release();
    return false;
  }
  NvGspFirmwareError parsed = nv_gsp_parse_rm_image(rm_file_->view(), chip, version, &rm_);
  if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::Gsp);
  parsed = nv_gsp_parse_bootloader(bootloader_file_->view(), &bootloader_);
  if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::Bootloader);
  if (chip.booter()) {
    if (!required(NvGspImage::BooterLoad, booter_load_file_) || !required(NvGspImage::BooterUnload, booter_unload_file_)) {
      release();
      return false;
    }
    parsed = nv_gsp_parse_hs_image(booter_load_file_->view(), &booter_load_);
    if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::BooterLoad);
    parsed = nv_gsp_parse_hs_image(booter_unload_file_->view(), &booter_unload_);
    if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::BooterUnload);
    // FWSEC with descriptor v2 (Turing, and GA100 for FWSEC-SB) needs the generic falcon bootloader: the repackaged 570.144 file first,
    // then the original acr/bl.bin (Turing only).
    if (chip.turing() || chip.family == NvGspFamily::Ga100) {
      NvGspFirmwareName first_name;
      bool found = read_image(source, allocator_, chip, version, NvGspImage::GenericBootloader570, generic_bootloader_file_, &first_name, &used, &no_memory);
      if (no_memory) [[unlikely]] {
        *error = NvGspFirmwareError::OutOfMemory;
        release();
        return false;
      }
      NvGspImage which = NvGspImage::GenericBootloader570;
      if (!found) {
        found = read_image(source, allocator_, chip, version, NvGspImage::GenericBootloaderAcr, generic_bootloader_file_, missing, &used, &no_memory);
        which = NvGspImage::GenericBootloaderAcr;
        if (no_memory) [[unlikely]] *error = NvGspFirmwareError::OutOfMemory;
        if (!found && !used) *missing = first_name;   // GA100 has no acr/bl.bin: name the 570.144 file
      }
      if (!found) {
        release();
        return false;
      }
      parsed = nv_gsp_parse_generic_bootloader(generic_bootloader_file_->view(), &generic_bootloader_);
      if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, which);
      has_generic_bootloader_ = true;
    }
    // The AD10x scrubber exists for 570.144 only; the layout decides whether it must run (8.5.4).
    if (read_image(source, allocator_, chip, version, NvGspImage::Scrubber, scrubber_file_, missing, &used, &no_memory)) {
      parsed = nv_gsp_parse_hs_image(scrubber_file_->view(), &scrubber_);
      if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::Scrubber);
      has_scrubber_ = true;
    } else if (no_memory) [[unlikely]] {
      *error = NvGspFirmwareError::OutOfMemory;
      release();
      return false;
    }
    *missing = NvGspFirmwareName{};
  } else {
    if (!required(NvGspImage::Fmc, fmc_file_)) {
      release();
      return false;
    }
    parsed = nv_gsp_parse_fmc(fmc_file_->view(), chip, &fmc_);
    if (parsed != NvGspFirmwareError::None) [[unlikely]] return fail_parse(parsed, NvGspImage::Fmc);
  }
  version_ = version;
  loaded_ = true;
  return true;
}

void NvGspFirmwareSet::release_boot_files() {
  rm_ = NvGspRmImage{};
  rm_file_.reset();
  const uint32_t app_version = bootloader_.app_version;
  bootloader_ = NvGspBootloader{};
  bootloader_.app_version = app_version;
  bootloader_file_.reset();
}

void NvGspFirmwareSet::release() {
  rm_ = NvGspRmImage{};
  bootloader_ = NvGspBootloader{};
  booter_load_ = booter_unload_ = scrubber_ = NvGspHsImage{};
  fmc_ = NvGspFmcImage{};
  generic_bootloader_ = NvGspGenericBootloader{};
  rm_file_.reset();
  bootloader_file_.reset();
  booter_load_file_.reset();
  booter_unload_file_.reset();
  fmc_file_.reset();
  generic_bootloader_file_.reset();
  scrubber_file_.reset();
  has_generic_bootloader_ = has_scrubber_ = loaded_ = false;
}

// --- events

void NvGspDevice::EventAdapter::on_post_event(const NvGspPostEvent& event) {
  NvGspRoutedEvent routed;
  if (device_.client_ && device_.client_->route_event(event, &routed)) {
    if (device_.handler_) device_.handler_->on_notification(routed);
    return;
  }
  __atomic_add_fetch(&device_.unrouted_, 1, __ATOMIC_RELAXED);   // RM's own clients, or an event object already freed
}

void NvGspDevice::EventAdapter::on_rc_triggered(const NvGspRcTriggered& rc) {
  uint32_t channel = 0;
  if (device_.channels_.mark_dead(rc, &channel) && device_.handler_) device_.handler_->on_channel_error(channel, rc);
}

void NvGspDevice::EventAdapter::on_mmu_fault_queued() {
  if (device_.handler_) device_.handler_->on_mmu_fault_queued();
}

void NvGspDevice::EventAdapter::on_os_error(const NvGspOsErrorLog& log) {
  if (device_.handler_) device_.handler_->on_os_error(log);
}

// --- the device

NvGspDevice::NvGspDevice(const NvGspDeviceConfig& config)
    : bar0_(config.bar0),
      time_(config.time),
      allocator_(*config.allocator),
      config_(config),
      firmware_(*config.allocator),
      rm_image_(*config.allocator),
      radix3_(*config.allocator),
      libos_(*config.allocator),
      queue_(*config.allocator),
      channels_(*config.allocator),
      suspend_resume_(*config.allocator) {}

void NvGspDevice::set_status(const NvGspDeviceResult& result) {
  if ((result.status == S::NoFirmware || result.status == S::BadFirmware) && result.firmware.length != 0) {
    copy_text(status_buffer_, sizeof(status_buffer_), result.status == S::NoFirmware ? StringView("no firmware: ") : StringView("malformed firmware: "),
              result.firmware.view());
    status_text_ = status_buffer_;
    return;
  }
  status_text_ = nv_gsp_device_status_name(result.status);
}

NvGspDeviceResult NvGspDevice::boot() {
  if (bar0_ == nullptr || time_ == nullptr || config_.firmware == nullptr || state() != NvGspDeviceState::Stopped ||
      !nv_gsp_system_info_valid(config_.system)) [[unlikely]] {
    return fail(S::BadArgument);
  }
  NvGspDeviceResult result = boot_steps();
  if (result.ok()) {
    set_state(NvGspDeviceState::Running);
    set_status(result);
    return result;
  }
  if (recover(result)) {
    release_all();
  } else {
    result.needs_reset = true;
    set_state(NvGspDeviceState::Failed);
  }
  set_status(result);
  return result;
}

NvGspDeviceResult NvGspDevice::boot_steps() {
  firmware_started_ = rm_started_ = false;
  // 1.2: the chip from BOOT_42.
  const uint32_t boot42 = bar0_->read32(reg::kBoot42);
  chip_ = boot42 == 0xffffffffu ? nullptr : nv_gsp_find_chip(boot42);
  if (chip_ == nullptr) [[unlikely]] return fail(S::NotGspChip);
  const NvGspChip& chip = *chip_;
  gsp_ = UniquePointer<NvGspFalcon>::make(allocator_, *bar0_, *time_, reg::kGspFalcon, chip.riscv_ga102());
  if (chip.booter()) sec2_ = UniquePointer<NvGspFalcon>::make(allocator_, *bar0_, *time_, reg::kSec2Falcon, chip.riscv_ga102());
  if (!gsp_ || (chip.booter() && !sec2_)) [[unlikely]] return fail(S::OutOfMemory);

  // 7.2 step 2 comes first among the inputs: without FWSEC a booter chip can neither boot nor unload.
  if (chip.booter()) {
    const NvGspFwsecStatus found = nv_gsp_fwsec_find(config_.fwsec_section, config_.pcat_length, config_.fwsec_table_pointer, &fwsec_);
    if (found != NvGspFwsecStatus::Ok) [[unlikely]] {
      NvGspDeviceResult result = fail(S::NoFwsec);
      result.fwsec = found;
      return result;
    }
    has_fwsec_ = true;
  }

  // 7 and 7.2 step 1: the GPU's own boot finished, WPR2 not left set; 7.1 step 1: the flush page before any falcon reset.
  NvGspPrepareStatus prepared = nv_gsp_wait_gfw_boot(chip, *bar0_, *time_);
  if (prepared == NvGspPrepareStatus::Ok && chip.booter()) prepared = nv_gsp_check_wpr2_clear(*bar0_);
  if (prepared == NvGspPrepareStatus::Ok) prepared = flush_page_.setup(allocator_, chip, *bar0_);
  if (prepared != NvGspPrepareStatus::Ok) [[unlikely]] {
    NvGspDeviceResult result = fail(prepared == NvGspPrepareStatus::OutOfMemory ? S::OutOfMemory : S::Prepare);
    result.prepare = prepared;
    return result;
  }

  NvGspDeviceResult result = load_firmware();
  if (!result.ok()) [[unlikely]] return result;
  result = build_memory();
  if (!result.ok()) [[unlikely]] return result;
  result = start_firmware();
  if (!result.ok()) [[unlikely]] return result;
  rm_started_ = true;   // the RISC-V core runs GSP-RM: from here on it is unloaded, not just torn down

  // 7.5 steps 1 to 4.
  const NvGspPostInitResult init = nv_gsp_post_init(*rpc_, *router_, *gsp_, *time_, &info_);
  if (!init.ok()) [[unlikely]] {
    result = fail(S::PostInit);
    result.init = init;
    return result;
  }
  // 8.5.3: on FMC chips the FMC chose the offsets; record them in the host's metadata (the S/R size depends on them) and the layout.
  if (!chip.booter() && info_.fw_wpr_layout_valid) {
    layout_.non_wpr_heap_offset = info_.fw_non_wpr_heap_offset;
    layout_.frts_offset = info_.fw_frts_offset;
    nv_gsp_record_fw_wpr_layout(NvGspFwWprLayout{info_.fw_non_wpr_heap_offset, info_.fw_frts_offset}, wpr_meta_.view());
    wpr_meta_.clean();
  }
  // 9.4: the VRAM the host may use, and RM's reserved area below the non-WPR heap.
  if (!nv_gsp_vram_layout(info_.static_info, layout_.non_wpr_heap_offset, &vram_)) [[unlikely]] return fail(S::BadReply);

  // 7.5 step 5: the bootloader copy and the image files are no longer needed. The libos page stays (resume, 15.3).
  bootloader_copy_.release();
  firmware_.release_boot_files();

  // 7.5 step 6.
  const NvGspRmResult created = client_->create(config_.client_index, config_.client_name);
  if (!created.ok()) [[unlikely]] {
    result = fail(S::Objects);
    result.rm = created;
    return result;
  }
  return NvGspDeviceResult{};
}

NvGspDeviceResult NvGspDevice::load_firmware() {
  NvGspVersion versions[2];
  uint32_t count = 0;
  if (config_.version.has_value()) {
    versions[0] = config_.version.value_or(NvGspVersion::R570);
    count = versions[0] == NvGspVersion::R570 || chip_->supports_r535 ? 1 : 0;
  } else {
    count = nv_gsp_versions_for(*chip_, versions);
  }
  NvGspDeviceResult first = fail(S::NoFirmware);
  bool have_first = false;
  for (uint32_t i = 0; i < count; ++i) {
    NvGspFirmwareName missing;
    NvGspFirmwareError error = NvGspFirmwareError::None;
    if (firmware_.load(*config_.firmware, *chip_, versions[i], &missing, &error)) return NvGspDeviceResult{};
    if (error == NvGspFirmwareError::OutOfMemory) [[unlikely]] return fail(S::OutOfMemory);
    if (!have_first) {
      first = fail(error == NvGspFirmwareError::None ? S::NoFirmware : S::BadFirmware);
      first.firmware = missing;
      first.firmware_error = error;
      have_first = true;
    }
  }
  return first;
}

NvGspDeviceResult NvGspDevice::build_memory() {
  const NvGspChip& chip = *chip_;
  const NvGspVersion version = firmware_.version();
  const NvGspRmImage& rm = firmware_.rm();
  const NvGspBootloader& bootloader = firmware_.bootloader();
  app_version_ = bootloader.app_version;

  // 7.1 step 2 and 8.5: the layout of the version's heap and the images.
  fb_inputs_ = nv_gsp_read_fb_inputs(*bar0_, chip);
  const NvGspLayoutError laid = chip.booter()
                                    ? nv_gsp_compute_booter_layout(chip, version, fb_inputs_, bootloader.image.size(), rm.image.size(), config_.heap_override_mib, &layout_)
                                    : nv_gsp_compute_fmc_layout(chip, fb_inputs_, bootloader.image.size(), rm.image.size(), config_.heap_override_mib, &layout_);
  if (laid != NvGspLayoutError::None) [[unlikely]] {
    NvGspDeviceResult result = fail(S::Layout);
    result.layout = laid;
    return result;
  }

  // 8.4: the RM image in page-granular memory and its radix-3 table; the signature and the bootloader in contiguous DMA memory.
  if (!rm_image_.allocate(rm.image.size()) || !rm_image_.write(0, rm.image) || !radix3_.build(rm_image_)) [[unlikely]] return fail(S::OutOfMemory);
  rm_image_.clean();
  if (!signature_copy_.allocate(allocator_, rm.signature.size(), 256) || !bootloader_copy_.allocate(allocator_, bootloader.image.size(), 4096) ||
      !wpr_meta_.allocate(allocator_, kWprMetaBytes, 4096)) [[unlikely]] {
    return fail(S::OutOfMemory);
  }
  // (Both buffers are at least as large as what is copied: allocate() rounds up.)
  if (!signature_copy_.view().copy_from(rm.signature) || !bootloader_copy_.view().copy_from(bootloader.image)) [[unlikely]] return fail(S::OutOfMemory);
  signature_copy_.clean();
  bootloader_copy_.clean();
  NvGspWprMetaSources sources;
  sources.radix3_address = radix3_.level0_address();
  sources.radix3_bytes = rm.image.size();
  sources.bootloader_address = bootloader_copy_.bus();
  sources.bootloader_bytes = bootloader.image.size();
  sources.bootloader_code_offset = bootloader.monitor_code_offset;
  sources.bootloader_data_offset = bootloader.monitor_data_offset;
  sources.bootloader_manifest_offset = bootloader.manifest_offset;
  sources.signature_address = signature_copy_.bus();
  sources.signature_bytes = rm.signature.size();
  nv_gsp_fill_wpr_meta(version, layout_, sources, wpr_meta_.view());
  wpr_meta_.clean();

  // 8.6, 10.1: libos arguments, logs, the shared queues and the RM arguments that name them.
  if (!libos_.allocate() || !queue_.allocate(nv_gsp_rpc_number(version, Rpc::ContinuationRecord))) [[unlikely]] return fail(S::OutOfMemory);
  libos_.write_rm_arguments(version, queue_.geometry(), false);

  rpc_ = UniquePointer<NvGspRpc>::make(allocator_, allocator_, queue_, version, *bar0_, *time_);
  router_ = UniquePointer<NvGspEventRouter>::make(allocator_, version, *bar0_, *time_);
  if (!rpc_ || !router_) [[unlikely]] return fail(S::OutOfMemory);
  client_ = UniquePointer<NvGspRmClient>::make(allocator_, *rpc_);
  if (!client_) [[unlikely]] return fail(S::OutOfMemory);
  NvGspSequencerContext sequencer;
  sequencer.gsp = gsp_.get();
  sequencer.sec2 = sec2_.get();
  sequencer.libos_address = libos_.arguments_address();
  sequencer.app_version = app_version_;
  router_->set_sequencer_context(sequencer);
  router_->set_handler(&adapter_);
  rpc_->set_event_sink(router_.get());

  // 7.1 step 5: the two boot RPCs, queued before GSP starts.
  NvGspRegistry registry(allocator_);
  if (!registry.add_defaults()) [[unlikely]] return fail(S::OutOfMemory);
  if (!config_.registry_dwords.empty() && !registry.set_user_dwords(config_.registry_dwords)) [[unlikely]] return fail(S::BadArgument);
  const NvGspRpcStatus queued = nv_gsp_send_boot_rpcs(*rpc_, config_.system, registry);
  if (queued != NvGspRpcStatus::Ok) [[unlikely]] {
    NvGspDeviceResult result = fail(queued == NvGspRpcStatus::OutOfMemory ? S::OutOfMemory : S::Rpc);
    result.rpc = queued;
    return result;
  }
  return NvGspDeviceResult{};
}

NvGspDeviceResult NvGspDevice::start_firmware() {
  const NvGspChip& chip = *chip_;
  if (chip.booter()) {
    // 7.2 steps 3 to 7.
    NvGspBooterBootInputs inputs;
    inputs.chip = &chip;
    inputs.fwsec = NvGspFwsecInputs{config_.fwsec_section, &fwsec_, firmware_.generic_bootloader()};
    inputs.layout = &layout_;
    inputs.booter_load = &firmware_.booter_load();
    inputs.scrubber = firmware_.scrubber();
    inputs.wpr_meta_address = wpr_meta_.bus();
    inputs.libos_address = libos_.arguments_address();
    inputs.app_version = app_version_;
    firmware_started_ = true;   // FWSEC-FRTS changes the GPU (WPR2) from its first step on
    NvGspBooterStep step = NvGspBooterStep::None;
    const NvGspBootResult booted = nv_gsp_booter_boot(inputs, *gsp_, *sec2_, *bar0_, *time_, allocator_, &step);
    if (!booted.ok()) [[unlikely]] {
      NvGspDeviceResult result = fail(booted.status == NvGspBootStatus::OutOfMemory ? S::OutOfMemory : S::Boot);
      result.boot = booted;
      result.booter_step = step;
      return result;
    }
    return NvGspDeviceResult{};
  }
  // 7.3 steps 1 to 6, then 7.2 steps 6 and 7.
  const NvGspFspResult fsp = fsp_boot_.boot(chip, firmware_.fmc(), layout_, wpr_meta_.bus(), libos_.arguments_address(), *gsp_, *bar0_, *time_, allocator_);
  if (!fsp.ok()) [[unlikely]] {
    // Until FSP has taken the COT message nothing runs; a refused message (FspError) starts nothing either. A lost or garbled reply, or a
    // failure after the reply, leaves the FMC in an unknown state.
    switch (fsp.status) {
      case NvGspFspStatus::SecureBootTimeout:
      case NvGspFspStatus::QueueBusy:
      case NvGspFspStatus::BadMessage:
      case NvGspFspStatus::BadArgument:
      case NvGspFspStatus::OutOfMemory:
      case NvGspFspStatus::NotFspChip:
      case NvGspFspStatus::FspError:
        break;
      default:
        firmware_started_ = true;
        break;
    }
    NvGspDeviceResult result = fail(fsp.status == NvGspFspStatus::OutOfMemory ? S::OutOfMemory : S::Fsp);
    result.fsp = fsp;
    return result;
  }
  firmware_started_ = true;
  const NvGspBootResult started = nv_gsp_start_rm(*gsp_, *time_, app_version_);
  if (!started.ok()) [[unlikely]] {
    NvGspDeviceResult result = fail(S::Boot);
    result.boot = started;
    result.booter_step = NvGspBooterStep::StartRm;
    return result;
  }
  return NvGspDeviceResult{};
}

NvGspPowerContext NvGspDevice::power_context() {
  NvGspPowerContext context;
  context.chip = chip_;
  context.rpc = rpc_.get();
  context.gsp = gsp_.get();
  context.sec2 = sec2_.get();
  context.bar0 = bar0_;
  context.time = time_;
  context.allocator = &allocator_;
  if (has_fwsec_) context.fwsec = NvGspFwsecInputs{config_.fwsec_section, &fwsec_, firmware_.generic_bootloader()};
  if (chip_ && chip_->booter() && firmware_.loaded()) {
    context.booter_unload = &firmware_.booter_unload();
    context.booter_load = &firmware_.booter_load();
  }
  return context;
}

bool NvGspDevice::recover(NvGspDeviceResult& result) {
  if (!firmware_started_) return true;   // the GPU was not touched beyond reads and the flush page
  const NvGspChip& chip = *chip_;
  const NvGspPowerContext context = power_context();
  if (rm_started_ && context.valid()) {
    // GSP-RM runs (whether or not its INIT_DONE was seen): unload it properly (15.1), which also runs the booter teardown or waits for the
    // halt. If it does not answer, the message times out and the teardown still runs.
    NvGspRmClient* clients[1] = {client_.get()};
    result.teardown = nv_gsp_unload(context, ArrayView<NvGspRmClient* const>(clients, client_ ? 1 : 0));
  } else if (chip.booter() && firmware_.loaded()) {
    // GSP-RM never started: the booter teardown alone brings WPR2 down (15.1 step 4).
    NvGspTeardownInputs teardown;
    teardown.chip = &chip;
    teardown.fwsec = context.fwsec;
    teardown.booter_unload = &firmware_.booter_unload();
    result.teardown = nv_gsp_booter_teardown(teardown, NvGspTeardownMode::Unload, *gsp_, *sec2_, *bar0_, allocator_);
  } else {
    return false;   // an FMC chip whose FMC took the COT but GSP-RM never started: only a GPU reset stops it
  }
  if (chip.booter()) return nv_gsp_check_wpr2_clear(*bar0_) == NvGspPrepareStatus::Ok;
  return result.teardown.ok() || nv_gsp_wait_riscv_halt(*gsp_, *time_, kPowerPollUs).ok();
}

NvGspPowerResult NvGspDevice::unload() {
  NvGspPowerResult result;
  if (state() != NvGspDeviceState::Running) [[unlikely]] {
    result.status = NvGspPowerStatus::BadArgument;
    return result;
  }
  NvGspRmClient* clients[1] = {client_.get()};
  result = nv_gsp_unload(power_context(), ArrayView<NvGspRmClient* const>(clients, 1));
  const bool quiet = chip_->booter() ? nv_gsp_check_wpr2_clear(*bar0_) == NvGspPrepareStatus::Ok
                                     : result.ok() || nv_gsp_wait_riscv_halt(*gsp_, *time_, kPowerPollUs).ok();
  if (quiet) {
    release_all();
    status_text_ = "unloaded";
  } else {
    set_state(NvGspDeviceState::Failed);
    status_text_ = "unload failed: the GPU needs a reset";
  }
  return result;
}

NvGspPowerResult NvGspDevice::suspend(INvGspPreservedMemory& preserved) {
  NvGspPowerResult result;
  if (state() != NvGspDeviceState::Running) [[unlikely]] {
    result.status = NvGspPowerStatus::BadArgument;
    return result;
  }
  NvGspSuspendInputs inputs;
  inputs.version = firmware_.version();
  inputs.wpr_meta = wpr_meta();
  inputs.static_info = &info_.static_info;
  inputs.rm_reserved = vram_.rm_reserved;
  inputs.raw_mode_comptag = info_.memsys_valid && info_.memsys.raw_mode_comptag;
  result = suspend_resume_.suspend(power_context(), inputs, preserved);
  if (result.ok() || suspend_resume_.suspended()) {
    set_state(NvGspDeviceState::Suspended);
    status_text_ = result.ok() ? "suspended" : "suspend failed after the unload: resume or reset";
  }
  return result;
}

NvGspPowerResult NvGspDevice::resume(INvGspPreservedMemory& preserved) {
  NvGspPowerResult result;
  // GB20x reads its BAR firewall in PCI configuration space first (15.3 step 2): without it nothing can be resumed, and nothing is touched.
  if (state() != NvGspDeviceState::Suspended || (chip_->family == NvGspFamily::Gb20x && config_.pci_config == nullptr)) [[unlikely]] {
    result.status = NvGspPowerStatus::BadArgument;
    return result;
  }
  NvGspResumeInputs inputs;
  inputs.libos = &libos_;
  inputs.queues = queue_.geometry();
  inputs.flush_page = &flush_page_;
  inputs.router = router_.get();
  inputs.sequencer.gsp = gsp_.get();
  inputs.sequencer.sec2 = sec2_.get();
  inputs.sequencer.libos_address = libos_.arguments_address();
  inputs.sequencer.app_version = app_version_;
  inputs.app_version = app_version_;
  inputs.pci_config = config_.pci_config;
  if (!chip_->booter()) {
    inputs.fsp_boot = &fsp_boot_;
    inputs.fmc = &firmware_.fmc();
  }
  result = suspend_resume_.resume(power_context(), inputs, preserved);
  if (result.ok()) {
    set_state(NvGspDeviceState::Running);
    status_text_ = "running";
  } else {
    set_state(NvGspDeviceState::Failed);
    status_text_ = "resume failed: the GPU needs a reset";
  }
  return result;
}

NvGspIrqResult NvGspDevice::service_interrupt() {
  if (state() != NvGspDeviceState::Running) return NvGspIrqResult{};
  return nv_gsp_service_interrupt(*gsp_, !chip_->turing());   // INTR_RETRIGGER exists from GA100 on (5.1)
}

NvGspRpcStatus NvGspDevice::drain() {
  if (state() != NvGspDeviceState::Running) [[unlikely]] return NvGspRpcStatus::NotInVersion;
  return rpc_->drain();
}

void NvGspDevice::release_all() {
  suspend_resume_.release();
  channels_.clear();
  client_.reset();
  if (rpc_) rpc_->set_event_sink(nullptr);
  router_.reset();
  rpc_.reset();
  queue_.release();
  libos_.release();
  wpr_meta_.release();
  signature_copy_.release();
  bootloader_copy_.release();
  radix3_.release();
  rm_image_.release();
  fsp_boot_.release();
  flush_page_.release();
  firmware_.release();
  gsp_.reset();
  sec2_.reset();
  chip_ = nullptr;
  has_fwsec_ = false;
  firmware_started_ = rm_started_ = false;
  info_.memsys_valid = info_.gsp_vector_valid = info_.fw_wpr_layout_valid = false;
  layout_ = NvGspWprLayout{};
  vram_ = NvGspVramLayout{};
  fb_inputs_ = NvGspFbInputs{};
  set_state(NvGspDeviceState::Stopped);
}

}  // namespace hardware::nv_gsp
