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

// What the assistant (src/Ai, src/Desktop/AssistantWindow) gets from this kernel: the machine's neural unit and GPU to compute with, the CPU's wide registers,
// the clock, the network and a description of the computer.
#pragma once
#include "Ai/Assistant.hpp"
#include "Ai/HttpModelNetwork.hpp"
#include "Allocators/Allocator.hpp"
#include "Graphics/GraphicsPool.hpp"
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"

class SystemAssistant {
 public:
  struct Parts {
    hardware::ICentralProcessingUnit* cpu = nullptr;
    hardware::INeuralProcessingUnit* npu = nullptr;
    graphics::GraphicsPool* graphics = nullptr;
    uint64_t memory = 0;                                // bytes of RAM in the machine
    const network::TlsConfig* tls = nullptr;
    uint64_t (*unix_seconds)(void*) = nullptr;          // (UTC; 0: not known)
  };
  // Everything in `parts` must outlive this, and this the desktop.
  SystemAssistant(allocators::Allocator& allocator, const Parts& parts) : allocator_(allocator), parts_(parts), downloads_(allocator, parts.tls), pages_(allocator, parts.tls) {}

  // For Desktop::set_assistant_host(), which adds the file system.
  ai::AssistantHost host();

 private:
  static bool hardware(void* self, ai::ComputeHardware* out);
  static void release_hardware(void* self);
  static bool now(void* self, ai::TemplateClock* out);
  static uint64_t seconds(void* self);
  static bool describe(void* self, String* out);

  allocators::Allocator& allocator_;
  Parts parts_;
  ai::HttpModelNetwork downloads_, pages_;
  graphics::RenderLease gpu_;
};
