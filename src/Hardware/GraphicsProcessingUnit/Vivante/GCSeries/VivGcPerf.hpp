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

// Performance counters of a GC core (GCSeries.md section 15 "Performance counters", section 17 PM_QUERY_DOM / PM_QUERY_SIG and the
// submission's perf-monitor requests).
//
// Domains and signals, in the document's order (their index is the id user space passes):
//   3D: HI, PE, SH, PA, SE, RA, TX, MC          2D: PE          VG: none
// A signal is read one of three ways: a direct register (HI's byte counters), the cycle counters (whose register depends on the model:
// GC880, GC2000 and GC2100 count total cycles in MC_PROFILE_CYCLE_COUNTER and idle cycles nowhere, so IDLE_CYCLES reads total cycles there),
// or a profile selector: the selector shifted into the domain's field is written as the whole MC_PROFILE_CONFIGn (the other domains' fields
// become 0), then the domain's MC_PROFILE_*_READ is read. A "per pipe" signal is read once per pixel pipe with that pipe selected in
// HI_CLOCK_CONTROL.DEBUG_PIXEL_PIPE and the values summed (32-bit, wrapping like the hardware counters); pipe 0 is selected again
// afterwards, since leaving another one selected can hang the core.
//
// Two lists exist side by side, as in the reference interface: the query list of a core (its 3D domains if it has PIPE_3D, then its 2D
// domain if it has PIPE_2D, numbered together), and the list of an exec state (3D or 2D alone), which a request of a submission indexes.
//
// Sampling happens at the ring's sync points (VivGcGpu): the core is stopped at an END, so nothing else touches these registers. Not
// synchronized: the owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRing.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

enum class PerfRead : uint8_t {
  Profile,       // selector into MC_PROFILE_CONFIGn, then the domain's read register
  Direct,        // a register of its own
  TotalCycles,   // HI_PROFILE_TOTAL_CYCLES, or MC_PROFILE_CYCLE_COUNTER on GC880/GC2000/GC2100
  IdleCycles,    // HI_PROFILE_IDLE_CYCLES, or HI_PROFILE_TOTAL_CYCLES on GC880/GC2000/GC2100
};

struct PerfSignal {
  const char* name;
  PerfRead read;
  bool per_pipe;
  uint32_t config;     // MC_PROFILE_CONFIGn (Profile)
  driver::RegisterField field;   // the domain's field in it (Profile)
  uint32_t selector;   // the value written into the field (Profile)
  uint32_t reg;        // the register read (Profile, Direct)
};

struct PerfDomain {
  const char* name;
  ArrayView<const PerfSignal> signals;
};

inline constexpr uint32_t kPerfQueryDomainEnd = 0xFF;      // PM_QUERY_DOM: iter after the last domain
inline constexpr uint32_t kPerfQuerySignalEnd = 0xFFFF;    // PM_QUERY_SIG: iter after the last signal
inline constexpr uint32_t kMaxPerfRequests = 128;          // section 17: nr_pmrs at most 128
inline constexpr uint32_t kPerfPre = 1, kPerfPost = 2;     // request flags

// The domains of an exec state (Pipe::ThreeD, Pipe::TwoD); an empty view for anything else (VG has none).
ArrayView<const PerfDomain> perf_domains(Pipe exec_state);
// The query list of a core: its 3D domains (PIPE_3D) followed by its 2D domain (PIPE_2D).
uint32_t perf_query_domain_count(const VivGcIdentity& identity);
const PerfDomain* perf_query_domain(const VivGcIdentity& identity, uint32_t index);

// PM_QUERY_DOM: `iter` is the domain asked for; on success `id` = iter, the name and signal count are filled and `next` is the next index,
// or kPerfQueryDomainEnd after the last. False (EINVAL): iter is past the core's domains.
struct PerfDomainInfo {
  uint32_t id = 0;
  uint32_t next = 0;
  uint32_t signal_count = 0;
  const char* name = nullptr;
};
[[nodiscard]] bool perf_query_domain_info(const VivGcIdentity& identity, uint32_t iter, PerfDomainInfo* out);
// PM_QUERY_SIG: `domain` indexes the core's query list, `iter` its signals; `next` is the next index or kPerfQuerySignalEnd after the
// last. False (EINVAL): no such domain or signal.
struct PerfSignalInfo {
  uint32_t id = 0;
  uint32_t next = 0;
  const char* name = nullptr;
};
[[nodiscard]] bool perf_query_signal_info(const VivGcIdentity& identity, uint32_t domain, uint32_t iter, PerfSignalInfo* out);

// One request of a submission (section 17 drm_etnaviv_gem_submit_pmr, in-kernel form). The result buffer is the caller's and must stay
// valid until the job's fence is signalled (done or failed).
struct VivGcPerfRequest {
  uint32_t flags = 0;          // kPerfPre: sampled before the stream; kPerfPost: after it (exactly one of them; see check)
  uint32_t domain = 0;         // index into perf_domains(exec state)
  uint32_t signal = 0;
  uint32_t sequence = 0;       // written to word 0 of `buffer` after the POST samples of the job
  ArrayView<uint32_t> buffer;  // the result buffer
  uint32_t read_offset = 0;    // the word the value goes to; not 0 (word 0 holds the sequence)
};

enum class PerfRequestError : uint8_t { None, BadFlags, BadDomain, BadSignal, BadOffset, TooMany };
const char* perf_request_error_name(PerfRequestError error);
// The checks of a submission: flags only PRE and POST, the domain and signal exist for the exec state, read_offset non-zero and inside the
// buffer (as a word index), at most kMaxPerfRequests.
[[nodiscard]] PerfRequestError check_perf_requests(ArrayView<const VivGcPerfRequest> requests, Pipe exec_state);

// Reads one signal (summed over the pixel pipes when it is per pipe, with pipe 0 selected again afterwards).
uint32_t perf_sample(VivGcHardware& hardware, const PerfSignal& signal);
// The sync-point work (section 15, Linux order). Before the job: module clock gating off, then every request whose flags are exactly PRE
// sampled into its buffer. After it: every request whose flags are exactly POST sampled, module clock gating on again, then each request's
// sequence written to word 0 of its buffer (with release order, so the values are visible first). False: a request does not fit the
// exec state's lists (cannot happen after check_perf_requests).
[[nodiscard]] bool perf_sample_pre(VivGcHardware& hardware, ArrayView<const VivGcPerfRequest> requests, Pipe exec_state);
[[nodiscard]] bool perf_sample_post(VivGcHardware& hardware, ArrayView<const VivGcPerfRequest> requests, Pipe exec_state);

}  // namespace hardware::viv_gc
