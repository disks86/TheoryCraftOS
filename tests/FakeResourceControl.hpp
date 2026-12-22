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

// Host tests only: the clocks, resets, supplies and power domains of a pretend system-on-chip. Every call is written to a drivertest::EventLog as
// "<call> <device name> <resource name>[ <arguments>]" ("clock_enable npu@fdab0000 aclk", "clock_set_rate npu@fdab0000 npu 200000000",
// "power_on npu@fdab0000 ", "supply_set_voltage npu@fdab0000 npu 550000 950000"), so a test can assert the order of a bring-up, also against register
// writes that go to the same log. It keeps what a real platform keeps (enable counts, rates, which resets are held, voltages), and a test can make a
// named call fail.
#pragma once
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace drivertest {

class FakeResourceControl final : public hardware::driver::IResourceControl {
 public:
  using Device = hardware::driver::PlatformDevice;
  using Status = hardware::driver::ResourceStatus;
  using Kind = hardware::driver::PlatformReferenceKind;

  explicit FakeResourceControl(EventLog& log) : log_(log) {}

  // Called after every call that answered Ok, with the call's name ("clock_enable", "reset_assert", ...), the device and the resource's name: a test
  // board uses it to tell its device models that their clock, reset or power changed. It runs under this object's lock (calls may come from several
  // threads), so it must not call back into this object.
  std::function<void(const char* call, const Device& device, const std::string& resource)> observer;

  // With `strict` (the default) a resource the device's description does not list answers NotFound, as a real platform would.
  bool strict = true;
  // Disables and power-offs of something that was not on (a driver's bookkeeping error).
  uint32_t unbalanced = 0;

  // Makes the call `call` ("clock_enable", "power_on", ...) on the resource called `resource` (of any device; an empty `resource` matches every name)
  // answer `status` instead of happening: the next time only (`once`), or every time.
  void fail(const std::string& call, const std::string& resource, Status status, bool once = true) { std::lock_guard<std::recursive_mutex> guard(mutex_); failures_.push_back({call, resource, status, once}); }
  void clear_failures() { failures_.clear(); }

  // --- What the pretend platform holds. Keys are "<device name>/<resource name>".
  int enable_count(const Device& d, const std::string& clock) const { std::lock_guard<std::recursive_mutex> guard(mutex_); return get(clocks_, key(d, clock)); }
  uint64_t rate(const Device& d, const std::string& clock) const { return get(rates_, key(d, clock)); }
  void set_rate(const Device& d, const std::string& clock, uint64_t hertz) { rates_[key(d, clock)] = hertz; }
  bool in_reset(const Device& d, const std::string& reset) const { return get(resets_, key(d, reset)) != 0; }
  int supply_count(const Device& d, const std::string& supply) const { return get(supplies_, key(d, supply)); }
  uint32_t microvolts(const Device& d, const std::string& supply) const { return get(voltages_, key(d, supply)); }
  int power_count(const Device& d, const std::string& domain = "") const { std::lock_guard<std::recursive_mutex> guard(mutex_); return get(domains_, key(d, domain)); }
  bool powered(const Device& d, const std::string& domain = "") const { return power_count(d, domain) > 0; }
  // True if nothing is left on: every enable was matched by a disable.
  bool all_off() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (const auto* counts : {&clocks_, &supplies_, &domains_})
      for (const auto& entry : *counts)
        if (entry.second != 0) return false;
    return true;
  }

  Status clock_enable(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("clock_enable", d, name, Kind::Clock, clocks_, +1); }
  Status clock_disable(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("clock_disable", d, name, Kind::Clock, clocks_, -1); }
  Status clock_set_rate(const Device& d, StringView name, uint64_t hertz) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Status s = begin("clock_set_rate", d, name, Kind::Clock, " " + std::to_string(hertz));
    if (s == Status::Ok) rates_[key(d, text(name))] = hertz;
    return s;
  }
  uint64_t clock_rate(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return rate(d, text(name)); }

  Status reset_assert(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Status s = begin("reset_assert", d, name, Kind::Reset);
    if (s == Status::Ok) resets_[key(d, text(name))] = 1;
    notify(s, "reset_assert", d, name);
    return s;
  }
  Status reset_release(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Status s = begin("reset_release", d, name, Kind::Reset);
    if (s == Status::Ok) resets_[key(d, text(name))] = 0;
    notify(s, "reset_release", d, name);
    return s;
  }

  Status supply_enable(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("supply_enable", d, name, Kind::Supply, supplies_, +1); }
  Status supply_disable(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("supply_disable", d, name, Kind::Supply, supplies_, -1); }
  Status supply_set_voltage(const Device& d, StringView name, uint32_t min_microvolts, uint32_t max_microvolts) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Status s = begin("supply_set_voltage", d, name, Kind::Supply, " " + std::to_string(min_microvolts) + " " + std::to_string(max_microvolts));
    if (s != Status::Ok) return s;
    if (min_microvolts > max_microvolts) return Status::Failed;
    voltages_[key(d, text(name))] = min_microvolts;
    return Status::Ok;
  }

  Status power_on(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("power_on", d, name, Kind::PowerDomain, domains_, +1); }
  Status power_off(const Device& d, StringView name) override { std::lock_guard<std::recursive_mutex> guard(mutex_); return count("power_off", d, name, Kind::PowerDomain, domains_, -1); }

  Status set_bandwidth(const Device& d, StringView path, uint32_t average_kbps, uint32_t peak_kbps) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    return begin("set_bandwidth", d, path, Kind::Interconnect, " " + std::to_string(average_kbps) + " " + std::to_string(peak_kbps));
  }
  Status set_operating_point(const Device& d, uint64_t hertz, uint32_t microvolts) override { std::lock_guard<std::recursive_mutex> guard(mutex_);
    const std::string line = "set_operating_point " + text(d.name.view()) + " " + std::to_string(hertz) + " " + std::to_string(microvolts);
    log_.add(line);
    return failure("set_operating_point", "");
  }

 private:
  struct Failure {
    std::string call, resource;
    Status status;
    bool once;
  };
  static std::string text(StringView view) { return std::string(view.data(), view.size()); }
  static std::string key(const Device& d, const std::string& name) { return text(d.name.view()) + "/" + name; }
  template <class Map>
  static auto get(const Map& map, const std::string& k) -> typename Map::mapped_type {
    const auto found = map.find(k);
    return found == map.end() ? typename Map::mapped_type{} : found->second;
  }
  // The status a planned failure gives this call, Ok if none is planned.
  void notify(Status status, const char* call, const Device& d, StringView name) {
    if (status == Status::Ok && observer) observer(call, d, text(name));
  }
  Status failure(const std::string& call, const std::string& resource) {
    for (uint64_t i = 0; i < failures_.size(); ++i) {
      if (failures_[i].call != call || (!failures_[i].resource.empty() && failures_[i].resource != resource)) continue;
      const Status status = failures_[i].status;
      if (failures_[i].once) failures_.erase(failures_.begin() + static_cast<long>(i));
      return status;
    }
    return Status::Ok;
  }
  // Logs the call, then: does the device have the resource, and is the call planned to fail?
  Status begin(const char* call, const Device& d, StringView name, Kind kind, const std::string& arguments = "") {
    const std::string resource = text(name);
    log_.add(std::string(call) + " " + text(d.name.view()) + " " + resource + arguments);
    if (strict && !d.reference(kind, name)) return Status::NotFound;
    return failure(call, resource);
  }
  Status count(const char* call, const Device& d, StringView name, Kind kind, std::map<std::string, int>& counts, int change) {
    const Status s = begin(call, d, name, kind);
    if (s != Status::Ok) return s;
    int& value = counts[key(d, text(name))];
    if (value + change < 0) {
      ++unbalanced;
      return Status::Ok;
    }
    value += change;
    notify(Status::Ok, call, d, name);
    return Status::Ok;
  }

  mutable std::recursive_mutex mutex_;
  EventLog& log_;
  std::vector<Failure> failures_;
  std::map<std::string, int> clocks_, resets_, supplies_, domains_;
  std::map<std::string, uint64_t> rates_;
  std::map<std::string, uint32_t> voltages_;
};

}  // namespace drivertest
