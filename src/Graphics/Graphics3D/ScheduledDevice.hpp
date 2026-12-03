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

// A graphics device that many threads share, with the GPU scheduler in front of it (docs/GpuScheduling.md). The GPU drivers behind the devices keep state (object
// ids, the command stream being built, fences) and are not thread-safe, so every call into the real device is made by one thread at a time, as with LockedDevice -
// but who goes next is the scheduler's choice, not the order of arrival: the waiting thread of the client that has had the least of the GPU for its weight and
// class (a process, or a kernel thread that draws, such as the desktop's renderer). The time a thread spends inside is charged to its client. Recording into a
// command buffer is not gated - a command buffer belongs to one user.
//
// On a device that schedules by itself (IGraphicsDevice::hardware_queues) the scheduler runs in hardware mode: a submit is handed to the client's hardware queue
// (submit_on_queue) and the gate is passed in the order of arrival, since the GPU does the sharing.
#pragma once
#include "GpuScheduler/GpuScheduler.hpp"
#include "GpuScheduler/GpuThread.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Sync.hpp"

namespace graphics {

class ScheduledDevice final : public IGraphicsDevice, private gpusched::IDeferredWork {
 public:
  ScheduledDevice(IGraphicsDevice& inner, allocators::IAllocator& allocator, const gpusched::Config& config = gpusched::Config{}) : inner_(inner), scheduler_(allocator) {
    scheduler_.configure(config, inner.hardware_queues());
    inner_.set_deferred_work_sink(this);
  }
  ~ScheduledDevice() { inner_.set_deferred_work_sink(nullptr); }
  ScheduledDevice(const ScheduledDevice&) = delete;
  ScheduledDevice& operator=(const ScheduledDevice&) = delete;

  DeviceInfo info() const override { return inner_.info(); }
  uint32_t format_caps(Format format) const override { return inner_.format_caps(format); }
  uint32_t max_image_dimension() const override { return inner_.max_image_dimension(); }
  IBuffer* create_buffer(uint64_t size, uint32_t usage) override { Pass p(*this); return inner_.create_buffer(size, usage); }
  void destroy_buffer(IBuffer* buffer) override { Pass p(*this); inner_.destroy_buffer(buffer); }
  IImage* create_image(const ImageDesc& desc) override { Pass p(*this); return inner_.create_image(desc); }
  void destroy_image(IImage* image) override { Pass p(*this); inner_.destroy_image(image); }
  IShaderModule* create_shader_module(const ShaderModuleDesc& desc) override { Pass p(*this); return inner_.create_shader_module(desc); }
  void destroy_shader_module(IShaderModule* module) override { Pass p(*this); inner_.destroy_shader_module(module); }
  IPipeline* create_graphics_pipeline(const GraphicsPipelineDesc& desc) override { Pass p(*this); return inner_.create_graphics_pipeline(desc); }
  IPipeline* create_compute_pipeline(const IShaderModule* shader) override { Pass p(*this); return inner_.create_compute_pipeline(shader); }
  void destroy_pipeline(IPipeline* pipeline) override { Pass p(*this); inner_.destroy_pipeline(pipeline); }
  ICommandBuffer* create_command_buffer() override { Pass p(*this); return inner_.create_command_buffer(); }
  void destroy_command_buffer(ICommandBuffer* commands) override { Pass p(*this); inner_.destroy_command_buffer(commands); }
  void interrupt_clock() override { inner_.interrupt_clock(); }
  bool submit(ICommandBuffer* commands) override {
    {
      Pass p(*this);
      const uint32_t queue = scheduler_.hardware_queue(p.client(), gpusched::clock_ns());   // (0 in software mode)
      if (queue) return inner_.submit_on_queue(queue, commands);
      if (!inner_.submit_start(commands)) [[unlikely]] return false;
    }
    // (outside the gate: a device that replays the recording on its own thread is waited for here, and the other clients' calls go on meanwhile)
    return inner_.submit_finish(commands);
  }
  bool submit_on_queue(uint32_t queue, ICommandBuffer* commands) override { Pass p(*this); return inner_.submit_on_queue(queue, commands); }
  uint32_t last_submit_failure() const override { return inner_.last_submit_failure(); }
  bool present(IImage* image) override {
    if (inner_.presents_alongside()) return inner_.present(image);   // (it waits for the GPU with no lock that the device's other callers need: not through the gate)
    Pass p(*this);
    return inner_.present(image);
  }
  bool presents_alongside() const override { return inner_.presents_alongside(); }
  bool buffers_in_place() const override { return inner_.buffers_in_place(); }
  gpusched::IScheduler* scheduler() override { return &scheduler_; }
  gpusched::IHardwareQueues* hardware_queues() override { return inner_.hardware_queues(); }

 private:
  // The device made the calling thread wait for work it was left to finish on its own: the wait is the time of the client whose work it was. It is charged to
  // that client here, and taken off what the calling thread's own client is charged - by the gate when this call's Pass ends, or by whoever charges the whole
  // piece of work the thread is running (both read kernel::Thread::gpu_gate_wait_ns).
  void waited_for(gpusched::ClientId owner, uint64_t wait_ns) override {
    if (wait_ns == 0) return;   // (the work was done already)
    scheduler_.charge_client(owner, wait_ns, gpusched::clock_ns());
    if (kernel::Thread* t = kernel::current_thread()) t->gpu_gate_wait_ns += wait_ns;
  }

  // The scheduler's lock: the kernel's wait-list lock, a spinlock that masks interrupts on this core while held.
  class Lock {
   public:
    void lock() { flags_ = kernel::detail::lock_list(&list_); }
    void unlock() { kernel::detail::unlock_list(&list_, flags_); }

   private:
    kernel::WaitList list_;   // (only its lock word is used)
    uint64_t flags_ = 0;
  };
  struct Waiter final : gpusched::GateWaiter {
    kernel::Event event;
    // (Event::set holds the event's lock to its last access, and wait() takes the same lock: the waiter cannot leave while set() is still in it)
    void grant() override { event.set(); }
  };
  // One call into the device: through the gate on the way in, out of it (and charged) on the way out.
  class Pass {
   public:
    explicit Pass(ScheduledDevice& device) : device_(device), caller_(gpusched::caller()) {
      Waiter waiter;
      kernel::Thread* t = kernel::current_thread();
      if (!device_.scheduler_.enter(caller_.client, caller_.class_hint, waiter, gpusched::clock_ns())) {
        waiter.event.wait();
        if (t) t->gpu_gate_wait_ns += waiter.waited_ns;
      }
      waits_at_entry_ = t ? t->gpu_gate_wait_ns : 0;
    }
    ~Pass() {
      // (what the thread waited for other clients' deferred work while inside is theirs: waited_for)
      const kernel::Thread* t = kernel::current_thread();
      const uint64_t foreign = t && t->gpu_gate_wait_ns > waits_at_entry_ ? t->gpu_gate_wait_ns - waits_at_entry_ : 0;
      device_.scheduler_.leave(gpusched::clock_ns(), !caller_.accounted, foreign);
    }
    Pass(const Pass&) = delete;
    Pass& operator=(const Pass&) = delete;
    gpusched::ClientId client() const { return caller_.client; }

   private:
    ScheduledDevice& device_;
    gpusched::Caller caller_;
    uint64_t waits_at_entry_ = 0;   // (the thread's count of waits when it got in)
  };

  IGraphicsDevice& inner_;
  gpusched::Scheduler<Lock> scheduler_;
};

}  // namespace graphics
