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


// The development machine's GPU for the assistant's engine: the few calls of IGraphicsDevice that src/Ai/GpuTensorDevice.cpp makes, on the host's Vulkan driver.
// The shaders go the way they go in the kernel's Venus device: TGSI text, compiled to SPIR-V by src/Graphics/Graphics3D/Venus/TgsiSpirv.cpp.
#pragma once
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Ai/GpuTensorDevice.hpp"
#include "Graphics/Graphics3D/Venus/TgsiSpirv.hpp"
#define VK_NO_PROTOTYPES
#include "vulkan/vulkan_core.h"

#define HOST_VK_FUNCTIONS(X) \
  X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(CreateDevice) X(GetDeviceQueue) X(CreateBuffer) \
  X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout) \
  X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateComputePipelines) X(DestroyPipeline) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
  X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
  X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdDispatch) X(CmdPipelineBarrier) X(QueueSubmit) X(QueueWaitIdle) X(DestroyDevice) X(DestroyInstance)

namespace host_gpu {

struct Vk {
#define X(name) PFN_vk##name name = nullptr;
  HOST_VK_FUNCTIONS(X)
#undef X
  VkInstance instance = nullptr;
  VkPhysicalDevice physical = nullptr;
  VkDevice device = nullptr;
  VkQueue queue = nullptr;
  VkPhysicalDeviceMemoryProperties memory{};
  char name[256] = {};
  uint32_t family = 0;
  bool discrete = false;

  bool open() {
    void* library = dlopen("libvulkan.so.1", RTLD_NOW);
    const auto get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
    if (!get) return false;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "ai test", 1, "ai test", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    if (!create || create(&ici, nullptr, &instance) != VK_SUCCESS) return false;
#define X(n) n = reinterpret_cast<PFN_vk##n>(get(instance, "vk" #n));
    HOST_VK_FUNCTIONS(X)
#undef X
    VkPhysicalDevice list[8];
    uint32_t count = 8;
    EnumeratePhysicalDevices(instance, &count, list);
    const char* wanted = getenv("AI_GPU");      // (part of the name of the device to use)
    for (uint32_t i = 0; i < count; ++i) {
      VkPhysicalDeviceProperties p;
      GetPhysicalDeviceProperties(list[i], &p);
      if (wanted ? !strstr(p.deviceName, wanted) : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || (physical && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) continue;
      physical = list[i];
      discrete = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
      snprintf(name, sizeof(name), "%s", p.deviceName);
    }
    if (!physical) return false;
    GetPhysicalDeviceMemoryProperties(physical, &memory);
    VkQueueFamilyProperties families[8];
    count = 8;
    GetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkPhysicalDeviceFeatures features{};
    features.robustBufferAccess = VK_TRUE;      // (as the Venus device asks for)
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi, 0, nullptr, 0, nullptr, &features};
    if (CreateDevice(physical, &di, nullptr, &device) != VK_SUCCESS) return false;
    GetDeviceQueue(device, family, 0, &queue);
    return true;
  }
  int memory_type(uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags prefer) const {
    int found = -1;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
      const VkMemoryPropertyFlags f = memory.memoryTypes[i].propertyFlags;
      if (!(bits >> i & 1) || (f & need) != need) continue;
      if ((f & prefer) == prefer) return static_cast<int>(i);
      if (found < 0) found = static_cast<int>(i);
    }
    return found;
  }
};

class Buffer final : public graphics::IBuffer {
 public:
  Buffer(Vk& vk, uint64_t size, uint32_t usage) : vk_(vk), size_(size) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    if (vk.CreateBuffer(vk.device, &bi, nullptr, &buffer) != VK_SUCCESS) return;
    VkMemoryRequirements req;
    vk.GetBufferMemoryRequirements(vk.device, buffer, &req);
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size,
                            static_cast<uint32_t>(vk.memory_type(req.memoryTypeBits, visible, usage & graphics::kBufferGpuOnly ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT))};
    void* map = nullptr;
    if (vk.AllocateMemory(vk.device, &mi, nullptr, &memory_) != VK_SUCCESS || vk.BindBufferMemory(vk.device, buffer, memory_, 0) != VK_SUCCESS ||
        vk.MapMemory(vk.device, memory_, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
      return;
    map_ = static_cast<uint8_t*>(map);
  }
  ~Buffer() {
    vk_.DestroyBuffer(vk_.device, buffer, nullptr);
    if (memory_) vk_.FreeMemory(vk_.device, memory_, nullptr);
  }
  uint64_t size() const override { return size_; }
  ByteView map() override { return ByteView(map_, map_ ? size_ : 0); }
  void unmap() override {}
  VkBuffer buffer = nullptr;

 private:
  Vk& vk_;
  uint64_t size_;
  VkDeviceMemory memory_ = nullptr;
  uint8_t* map_ = nullptr;
};

class Module final : public graphics::IShaderModule {
 public:
  graphics::ShaderStage stage() const override { return graphics::ShaderStage::Compute; }
  VkShaderModule module = nullptr;
  VkDescriptorSetLayout sets = nullptr;
  VkPipelineLayout layout = nullptr;
};
class Pipeline final : public graphics::IPipeline {
 public:
  VkPipeline pipeline = nullptr;
  const Module* module = nullptr;
};

constexpr uint32_t kRing = 1 << 20, kSets = 1024, kStorage = 4;

class Commands final : public graphics::ICommandBuffer {
 public:
  explicit Commands(Vk& vk) : ring_(vk, kRing, 0), vk_(vk) {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, vk.family};
    vk.CreateCommandPool(vk.device, &pi, nullptr, &pool_);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    vk.AllocateCommandBuffers(vk.device, &ai, &commands);
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSets}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSets * kStorage}};
    VkDescriptorPoolCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, kSets, 2, sizes};
    vk.CreateDescriptorPool(vk.device, &di, nullptr, &sets_);
  }
  ~Commands() {
    vk_.DestroyDescriptorPool(vk_.device, sets_, nullptr);
    vk_.DestroyCommandPool(vk_.device, pool_, nullptr);
  }
  void begin() override {
    vk_.ResetDescriptorPool(vk_.device, sets_, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    ok_ = vk_.BeginCommandBuffer(commands, &bi) == VK_SUCCESS;
    at_ = 0;
  }
  void bind_compute_pipeline(const graphics::IPipeline* p) override { pipeline_ = static_cast<const Pipeline*>(p); }
  void bind_storage_buffer(uint32_t slot, graphics::IBuffer* b, uint64_t offset, uint64_t size) override {
    if (slot < kStorage) storage_[slot] = {static_cast<Buffer*>(b)->buffer, offset, size};
  }
  void push_constants(const void* data, uint32_t size) override {
    at_ = (at_ + 255) & ~255u;
    if (size % 16 || at_ + 256 > kRing) return void(ok_ = false);
    memcpy(ring_.map().data() + at_, data, size);
    constants_ = {ring_.buffer, at_, 256};
    at_ += size;
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override {
    VkDescriptorSet set = nullptr;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, sets_, 1, &pipeline_->module->sets};
    if (vk_.AllocateDescriptorSets(vk_.device, &ai, &set) != VK_SUCCESS) return void(ok_ = false);
    VkWriteDescriptorSet writes[1 + kStorage];
    uint32_t n = 0;
    writes[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &constants_, nullptr};
    for (uint32_t i = 0; i < kStorage; ++i)
      if (storage_[i].buffer) writes[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, graphics::tgsi::binding_storage(0, i), 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &storage_[i], nullptr};
    vk_.UpdateDescriptorSets(vk_.device, n, writes, 0, nullptr);
    vk_.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_->pipeline);
    vk_.CmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_->module->layout, 0, 1, &set, 0, nullptr);
    vk_.CmdDispatch(commands, x, y, z);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    vk_.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }
  bool end() override { return vk_.EndCommandBuffer(commands) == VK_SUCCESS && ok_; }

  void begin_render_pass(const graphics::RenderPassBegin&) override {}
  void bind_pipeline(const graphics::IPipeline*) override {}
  void bind_vertex_buffer(graphics::IBuffer*, uint64_t) override {}
  void bind_index_buffer(graphics::IBuffer*, graphics::IndexType, uint64_t) override {}
  void bind_texture(uint32_t, graphics::IImage*, const graphics::SamplerDesc&) override {}
  void set_viewport(const graphics::Viewport&) override {}
  void set_scissor(const graphics::Rect2D&) override {}
  void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void draw_indexed(uint32_t, uint32_t, int32_t, uint32_t, uint32_t) override {}
  void set_primitive_topology(graphics::PrimitiveTopology) override {}
  void end_render_pass() override {}

  VkCommandBuffer commands = nullptr;

 private:
  Buffer ring_;
  Vk& vk_;
  VkCommandPool pool_ = nullptr;
  VkDescriptorPool sets_ = nullptr;
  const Pipeline* pipeline_ = nullptr;
  VkDescriptorBufferInfo storage_[kStorage] = {}, constants_ = {};
  uint32_t at_ = 0;
  bool ok_ = false;
};

class Device final : public graphics::IGraphicsDevice {
 public:
  explicit Device(allocators::IAllocator& allocator) : allocator_(allocator) { opened_ = vk_.open(); }
  ~Device() {
    if (vk_.device) vk_.DestroyDevice(vk_.device, nullptr);
    if (vk_.instance) vk_.DestroyInstance(vk_.instance, nullptr);
  }
  bool opened() const { return opened_; }
  uint64_t local_bytes() const {
    uint64_t most = 0;
    for (uint32_t i = 0; i < vk_.memory.memoryHeapCount; ++i)
      if ((vk_.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && vk_.memory.memoryHeaps[i].size > most) most = vk_.memory.memoryHeaps[i].size;
    return most;
  }

  graphics::DeviceInfo info() const override {
    graphics::DeviceInfo i{};
    i.name = vk_.name;
    i.accelerated = true;
    i.features = graphics::kFeatureCompute;
    return i;
  }
  graphics::IBuffer* create_buffer(uint64_t size, uint32_t usage) override {
    Buffer* b = new Buffer(vk_, size, usage);
    if (!b->map().empty()) return b;
    delete b;
    return nullptr;
  }
  void destroy_buffer(graphics::IBuffer* b) override { delete static_cast<Buffer*>(b); }
  graphics::IShaderModule* create_shader_module(const graphics::ShaderModuleDesc& desc) override {
    graphics::tgsi::Program program(allocator_);
    graphics::tgsi::ParseError error;
    graphics::tgsi::CompileOptions options;
    options.shared_bytes = desc.shared_memory_bytes;
    graphics::tgsi::CompileResult result(allocator_);
    if (!graphics::tgsi::parse(desc.tgsi, &program, &error)) return fprintf(stderr, "TGSI line %u: %s\n%s", error.line, error.message.c_str(), desc.tgsi), nullptr;
    if (!graphics::tgsi::compile_spirv(program, options, &result)) return fprintf(stderr, "SPIR-V line %u: %s\n%s", result.line, result.error.c_str(), desc.tgsi), nullptr;
    if (const char* path = getenv("AI_SHADER_DUMP")) {
      char file[300];
      snprintf(file, sizeof(file), "%s/%u.tgsi", path, ++dumped_);
      if (FILE* f = fopen(file, "w")) fputs(desc.tgsi, f), fclose(f);
    }
    Module* m = new Module;
    VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, result.words.count() * 4, result.words.view().data()};
    vk_.CreateShaderModule(vk_.device, &si, nullptr, &m->module);
    VkDescriptorSetLayoutBinding bindings[1 + kStorage] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    for (uint32_t i = 0; i < kStorage; ++i) bindings[1 + i] = {graphics::tgsi::binding_storage(0, i), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1 + kStorage, bindings};
    vk_.CreateDescriptorSetLayout(vk_.device, &li, nullptr, &m->sets);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &m->sets, 0, nullptr};
    vk_.CreatePipelineLayout(vk_.device, &pi, nullptr, &m->layout);
    return m;
  }
  void destroy_shader_module(graphics::IShaderModule* module) override {
    Module* m = static_cast<Module*>(module);
    vk_.DestroyPipelineLayout(vk_.device, m->layout, nullptr);
    vk_.DestroyDescriptorSetLayout(vk_.device, m->sets, nullptr);
    vk_.DestroyShaderModule(vk_.device, m->module, nullptr);
    delete m;
  }
  graphics::IPipeline* create_compute_pipeline(const graphics::IShaderModule* module) override {
    Pipeline* p = new Pipeline;
    p->module = static_cast<const Module*>(module);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
                                   {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, p->module->module, "main", nullptr}, p->module->layout, nullptr, 0};
    if (vk_.CreateComputePipelines(vk_.device, nullptr, 1, &ci, nullptr, &p->pipeline) == VK_SUCCESS) return p;
    delete p;
    return nullptr;
  }
  void destroy_pipeline(graphics::IPipeline* pipeline) override {
    Pipeline* p = static_cast<Pipeline*>(pipeline);
    vk_.DestroyPipeline(vk_.device, p->pipeline, nullptr);
    delete p;
  }
  graphics::ICommandBuffer* create_command_buffer() override { return new Commands(vk_); }
  void destroy_command_buffer(graphics::ICommandBuffer* c) override { delete static_cast<Commands*>(c); }
  bool submit(graphics::ICommandBuffer* c) override {
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &static_cast<Commands*>(c)->commands, 0, nullptr};
    return vk_.QueueSubmit(vk_.queue, 1, &si, nullptr) == VK_SUCCESS && vk_.QueueWaitIdle(vk_.queue) == VK_SUCCESS;
  }

  graphics::IImage* create_image(const graphics::ImageDesc&) override { return nullptr; }
  void destroy_image(graphics::IImage*) override {}
  graphics::IPipeline* create_graphics_pipeline(const graphics::GraphicsPipelineDesc&) override { return nullptr; }
  bool present(graphics::IImage*) override { return false; }

 private:
  allocators::IAllocator& allocator_;
  Vk vk_;
  bool opened_ = false;
  uint32_t dumped_ = 0;
};

}  // namespace host_gpu

class HostGpu {
 public:
  explicit HostGpu(allocators::IAllocator& allocator) : graphics_(allocator), tensors_(allocator, graphics_, graphics_.opened() ? graphics_.local_bytes() - graphics_.local_bytes() / 4 : 0) {}
  bool opened() const { return graphics_.opened(); }
  ai::GpuTensorDevice& tensor_device() { return tensors_; }

 private:
  host_gpu::Device graphics_;
  ai::GpuTensorDevice tensors_;
};
