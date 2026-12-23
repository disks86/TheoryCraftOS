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

// register_qcom_aic(): the Cloud AI 100 family as a driver unit (docs/Hardware/Qualcomm/CloudAi100.md 1.1, 7.1). The description matches vendor
// 0x17cb with the four device IDs of 1.1, any class; the instance is a QcomAicDevice, which does the whole of 7.1 to 7.8 in start() and fails it
// cleanly (the function left as found) when the SBL image cannot be read yet: the x86-64 host offers the function again after the file system
// is mounted (contract section 12).
//
// What it offers upward: neural_processing_unit(), the QcomAicNpu adapter, while the card is ONLINE. It reports the card's NSPs and DDR (one NNC
// STATUS after every start and resume) and computes nothing itself: the card runs only networks compiled by Qualcomm's compiler, so every
// operation of the interface goes to the fallback unit the system gives (QcomAicNpu.hpp, gap G-NPU). Compiled networks are run through the
// device object's services.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNpu.hpp"

namespace hardware::qcom_aic {

void register_qcom_aic(driver::DriverRegistry& registry);

namespace {

class QcomAicInstance final : public driver::IDriverInstance {
 public:
  explicit QcomAicInstance(const driver::DriverBindContext& context)
      : name_(name_of(context.pci_device.device_id)),
        device_(context.services, context.pci_device, QcomAicDevice::Options{}),
        npu_(name_, device_, *context.services.time, *context.services.allocator) {}
  ~QcomAicInstance() { stop(); }
  QcomAicInstance(const QcomAicInstance&) = delete;
  QcomAicInstance& operator=(const QcomAicInstance&) = delete;

  const char* name() const override { return name_; }
  const char* status() const override { return device_.status(); }
  bool start() override {
    if (!device_.start()) [[unlikely]] return false;
    refresh_npu();
    return true;
  }
  void stop() override {
    npu_.forget();
    device_.stop();
  }
  bool suspend() override {
    if (!device_.suspend()) return false;   // refused while busy: the card stays as it was
    npu_.forget();
    return true;
  }
  bool resume() override {
    if (!device_.resume()) [[unlikely]] return false;
    refresh_npu();
    return true;
  }
  INeuralProcessingUnit* neural_processing_unit() override { return device_.online() ? &npu_ : nullptr; }

  QcomAicDevice& device() { return device_; }
  QcomAicNpu& npu() { return npu_; }

 private:
  static const char* name_of(uint16_t device_id) {
    const DeviceId* id = find_device(kVendorQualcomm, device_id);
    return id ? id->name : "Qualcomm Cloud AI 100";
  }

  // The card is ONLINE but its STATUS did not come: the adapter reports 0 NSPs and 0 bytes until the next start or resume (the device works
  // all the same; the adapter computes nothing on the card either way).
  void refresh_npu() {
    if (npu_.refresh() != CommandStatus::Ok) [[unlikely]] npu_.forget();
  }

  const char* name_;
  QcomAicDevice device_;
  QcomAicNpu npu_;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.is_pci() || !services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!find_device(context.pci_device.vendor_id, context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<QcomAicInstance>(*services.allocator, context);
}

}  // namespace

void register_qcom_aic(driver::DriverRegistry& registry) {
  // 1.1: every AIC100 SKU is 0xa100; 0xa080 is the AIC080; 0xa110 the AIC200 and 0xa111 its virtual function. No class filter: the card's
  // class code is not given by the document.
  static constexpr driver::PciMatch kDevices[] = {
      {kVendorQualcomm, 0xa100, 0xFFFF, 0xFF, 0xFF},
      {kVendorQualcomm, 0xa080, 0xFFFF, 0xFF, 0xFF},
      {kVendorQualcomm, 0xa110, 0xFFFF, 0xFF, 0xFF},
      {kVendorQualcomm, 0xa111, 0xFFFF, 0xFF, 0xFF},
  };
  driver::DriverDescription description;
  description.name = "qcom-aic100";
  description.kind = driver::DriverKind::NeuralProcessingUnit;
  description.pci = kDevices;
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::qcom_aic
