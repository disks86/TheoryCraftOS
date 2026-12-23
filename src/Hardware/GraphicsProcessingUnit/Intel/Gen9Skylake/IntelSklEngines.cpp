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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

intel_mem::ExeclistConfig execlist_config(Engine engine, ArrayView<uint32_t> status_page, uint64_t status_page_ggtt) {
  const EngineInfo& info = engine_info(engine);
  intel_mem::ExeclistConfig config;
  config.engine_class = info.engine_class;
  config.instance = info.instance;
  config.flavour = intel_mem::DriverFlavour::I915;
  config.status_page = status_page;
  config.status_page_ggtt = status_page_ggtt;
  return config;
}

}  // namespace

const char* engine_start_step_name(EngineStartStep step) {
  switch (step) {
    case EngineStartStep::None: return "none";
    case EngineStartStep::Execlists: return "execlist setup";
    case EngineStartStep::ErrorStatus: return "error status";
    case EngineStartStep::Workarounds: return "engine workarounds";
    case EngineStartStep::Whitelist: return "whitelist";
  }
  return "?";
}

IntelSklEngine::IntelSklEngine(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, Engine engine,
                               ArrayView<uint32_t> status_page, uint64_t status_page_ggtt)
    : uncore_(uncore), identity_(identity), engine_(engine), execlists_(uncore, execlist_config(engine, status_page, status_page_ggtt)) {
  engine_workarounds(identity_, engine_, workarounds_);
  whitelist_ok_ = intel_skl::whitelist(identity_, engine_, &whitelist_);
}

MemStatus IntelSklEngine::fail(EngineStartStep step, MemStatus status) {
  failed_step_ = step;
  started_ = false;
  return status;
}

MemStatus IntelSklEngine::start() {
  started_ = false;
  failed_step_ = EngineStartStep::None;
  bad_register_ = 0;
  // An engine the GT size does not have (VCS1 on GT1/GT2/LP): nothing is touched.
  if ((features_of(identity_).engines & engine_bit(engine_)) == 0) [[unlikely]] return fail(EngineStartStep::Execlists, MemStatus::Unsupported);
  // Steps 1 to 6 (and the software copy of the write pointer).
  uint32_t esr = 0;
  const MemStatus st = execlists_.start(&esr);
  last_esr_ = esr;
  if (st != MemStatus::Ok) [[unlikely]] return fail(EngineStartStep::Execlists, st);
  // Step 5: "check that ESR reads zero".
  if (esr != 0) [[unlikely]] return fail(EngineStartStep::ErrorStatus, MemStatus::Invalid);
  // Step 7: the engine's workaround list and whitelist (lost on engine reset), each read back.
  if (!workarounds_.ok()) [[unlikely]] return fail(EngineStartStep::Workarounds, MemStatus::Invalid);
  MemStatus wa = apply_workarounds(uncore_, workarounds_);
  if (wa == MemStatus::Ok) wa = verify_workarounds(uncore_, workarounds_, &bad_register_);
  if (wa != MemStatus::Ok) [[unlikely]] return fail(EngineStartStep::Workarounds, wa);
  if (!whitelist_ok_) [[unlikely]] return fail(EngineStartStep::Whitelist, MemStatus::Invalid);
  const MemStatus wl = apply_whitelist(uncore_, engine_, whitelist_);
  if (wl != MemStatus::Ok) [[unlikely]] return fail(EngineStartStep::Whitelist, wl);
  started_ = true;
  return MemStatus::Ok;
}

uint32_t context_pages(const IntelSklIdentity& identity, Engine engine) {
  const IntelSklFeatures features = features_of(identity);
  return (engine == Engine::Rcs0 ? features.render_context_pages : features.other_context_pages) + kContextGuardPages;
}

MemStatus gen9_context_setup(const IntelSklIdentity& identity, const IntelSklTopology& topology, const IntelSklContextConfig& config,
                             intel_mem::ContextSetup* out) {
  *out = intel_mem::ContextSetup{};
  (void)identity;
  const EngineInfo& info = engine_info(config.engine);
  const bool render = config.engine == Engine::Rcs0;
  if (config.indirect_batch_ggtt != 0) {
    if (!render) [[unlikely]] return MemStatus::BadArgument;
    if (indirect_ctx_slot(config.indirect_batch_ggtt, config.indirect_batch_bytes) == 0) [[unlikely]] return MemStatus::BadArgument;
  }
  out->engine_class = info.engine_class;
  out->instance = info.instance;
  out->flavour = intel_mem::DriverFlavour::I915;
  out->image_ggtt = config.image_ggtt;
  out->ring_ggtt = config.ring_ggtt;
  out->ring_size = config.ring_size;
  out->levels = 4;   // 4-level PPGTT: PDP0 holds the PML4
  out->root = config.pml4;
  out->power_clock_state = render ? topology.power_clock_state() : 0;
  out->indirect_context_batch = render ? config.indirect_batch_ggtt : 0;
  out->indirect_context_bytes = render ? config.indirect_batch_bytes : 0;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
