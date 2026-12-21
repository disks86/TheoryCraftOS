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

// Reserved process ids of kernel-mode Dxgkrnl clients (in-kernel OpenGL, the browser's WebGL contexts, the 3D Test window and the
// kernel's self tests). They are outside the range of user process ids (process::kProcessIdLimit) and below 2^32, so Kernel::sync_key
// keys their fences in its cache. The work of a kernel client's context is charged to the drawing thread (gpusched::kThreadClient |
// thread id), not to its reserved process id.
#pragma once
#include <stdint.h>

namespace dxgk {

using ProcessId = uint64_t;

// The browser's WebGL contexts: one reserved process id per context, allocated by Kernel::open_webgl_client.
inline constexpr ProcessId kWebGlClientProcessBase = 0x7F000000;
inline constexpr uint32_t kWebGlClientProcessCount = 0x4000;   // (ids are multiples of 4)
inline constexpr ProcessId kWebGlClientProcessStep = 4;
// The 3D Test window: its Direct3D/Vulkan cube and its OpenGL cube are separate kernel clients.
inline constexpr ProcessId kGraphics3DTestProcess = 0x3D3D3D3D;
inline constexpr ProcessId kGraphics3DTestGlProcess = 0x3D3D3D3E;
// The kernel's self tests.
inline constexpr ProcessId kSelfTestProcess = 0x7FFFFFF0;
inline constexpr ProcessId kConformanceProcess = 0x7FFFFFF1;

static_assert(kWebGlClientProcessBase + uint64_t{kWebGlClientProcessCount} * kWebGlClientProcessStep <= uint64_t{1} << 32,
              "reserved kernel client process ids must fit in the query_sync cache key");
static_assert(kGraphics3DTestProcess < uint64_t{1} << 32 && kGraphics3DTestGlProcess < uint64_t{1} << 32 && kSelfTestProcess < uint64_t{1} << 32 &&
                  kConformanceProcess < uint64_t{1} << 32,
              "reserved kernel client process ids must fit in the query_sync cache key");

constexpr bool is_webgl_client_process(ProcessId pid) {
  return pid >= kWebGlClientProcessBase && pid < kWebGlClientProcessBase + uint64_t{kWebGlClientProcessCount} * kWebGlClientProcessStep &&
         (pid - kWebGlClientProcessBase) % kWebGlClientProcessStep == 0;
}

constexpr bool is_kernel_client_process(ProcessId pid) {
  return is_webgl_client_process(pid) || pid == kGraphics3DTestProcess || pid == kGraphics3DTestGlProcess || pid == kSelfTestProcess || pid == kConformanceProcess;
}

class Kernel;

// Opens and closes one reserved kernel-client process id. The kernel outlives the client.
class KernelClient {
 public:
  KernelClient() = default;
  ~KernelClient();
  KernelClient(const KernelClient&) = delete;
  KernelClient& operator=(const KernelClient&) = delete;

  // `pid` must be a reserved kernel-client process id (is_kernel_client_process).
  bool open(Kernel& kernel, ProcessId pid);
  void close();
  bool is_open() const { return kernel_ && pid_; }
  ProcessId pid() const { return pid_; }

 private:
  Kernel* kernel_ = nullptr;
  ProcessId pid_ = 0;
};

}  // namespace dxgk
