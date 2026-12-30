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

// The video codec device of Ivy Bridge, Bay Trail and Haswell (hardware::IVideoCodecDevice; docs/Hardware/DriverArchitecture.md 4.6;
// status file I2): the sessions of the video (BSD) engine over one shared IntelGen7VideoEngine.
//
// create_decoder() serves the codecs whose session the unit has (info().decode_codecs; every one of them accelerated); another codec,
// or a session that could not be prepared, gives an empty pointer (the system's software device serves it). create_encoder() serves
// H.264 (IntelGen7AvcEncoder, I3: motion estimation on the render engine, packing on the video engine), the same way.
//
// Sessions share the engine (SharedPointer): one may outlive the device, and is then refused every picture (the engine is shut down
// with the device, and its address space with it). suspend() / resume() come from the instance's power path.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen7 {

class IntelGen7VideoDevice final : public IVideoCodecDevice {
 public:
  IntelGen7VideoDevice(allocators::IAllocator& allocator, IntelGen7Device& device, bool swizzle);
  ~IntelGen7VideoDevice() { shutdown(); }
  IntelGen7VideoDevice(const IntelGen7VideoDevice&) = delete;
  IntelGen7VideoDevice& operator=(const IntelGen7VideoDevice&) = delete;

  // IHardware
  const char* name() const override;
  // The engine's address space. False when the GT does not run or memory ran out (failure()).
  bool initialize() override;
  void shutdown() override;

  // IVideoCodecDevice
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override;

  void suspend();
  void resume();
  bool ready() const { return engine_ && engine_->ready(); }
  Gen7VideoFailure failure() const { return failure_; }
  // For tests: the engine the sessions share (null before initialize()).
  IntelGen7VideoEngine* engine() { return engine_.get(); }

 private:
  allocators::IAllocator& allocator_;
  IntelGen7Device& device_;
  bool swizzle_;
  SharedPointer<IntelGen7VideoEngine> engine_;
  VideoCodecInfo info_;
  Gen7VideoFailure failure_ = Gen7VideoFailure::None;
};

}  // namespace hardware::intel_gen7
