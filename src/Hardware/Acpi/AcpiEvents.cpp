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

#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

bool acpi_parse_fadt(ConstByteView table, AcpiFadt* out) {
  // (offsets of the ACPI specification's FADT: all inside the 1.0 part, which every revision has)
  if (table.size() < 96 || table[0] != 'F' || table[1] != 'A' || table[2] != 'C' || table[3] != 'P') return false;
  ByteReader r(table);
  r.skip(46);
  AcpiFadt f;
  f.sci_interrupt = r.le16();
  f.smi_command = r.le32();
  f.acpi_enable = r.u8();
  f.acpi_disable = r.u8();
  r.skip(2);                      // S4BIOS_REQ, PSTATE_CNT
  const uint32_t pm1a_event = r.le32();
  r.skip(4);                      // PM1b_EVT_BLK
  const uint32_t pm1a_control = r.le32();
  r.skip(4 + 4 + 4);              // PM1b_CNT_BLK, PM2_CNT_BLK, PM_TMR_BLK
  const uint32_t gpe0_block = r.le32(), gpe1_block = r.le32();
  f.pm1_event_length = r.u8();
  r.skip(1 + 1 + 1);              // PM1_CNT_LEN, PM2_CNT_LEN, PM_TMR_LEN
  f.gpe0_length = r.u8();
  f.gpe1_length = r.u8();
  f.gpe1_base = r.u8();
  if (table.size() >= 116) {      // (the flags, in every FADT of revision 1 and later)
    r.skip(112 - 95);
    f.flags = r.le32();
  }
  if (!r.ok() || pm1a_event > 0xFFFF || pm1a_control > 0xFFFF || gpe0_block > 0xFFFF || gpe1_block > 0xFFFF || f.smi_command > 0xFFFF) return false;   // (I/O ports)
  f.pm1a_event.address = pm1a_event;
  f.pm1a_control.address = pm1a_control;
  f.gpe0_block.address = gpe0_block;
  f.gpe1_block.address = gpe1_block;
  // The extended fields (generic address structures: space 0 memory or 1 I/O port, address at +4) of ACPI 2.0 and later override the old ones when they name something.
  struct Extended { uint32_t offset; AcpiAddress* into; };
  const Extended extended[4] = {{148, &f.pm1a_event}, {172, &f.pm1a_control}, {220, &f.gpe0_block}, {232, &f.gpe1_block}};
  if (table.size() >= 244) {
    for (const Extended& e : extended) {
      ByteReader g(table.subview(e.offset, 12));
      const uint8_t space = g.u8();
      g.skip(3);
      const uint64_t address = g.le32() | (static_cast<uint64_t>(g.le32()) << 32);
      if (!g.ok() || address == 0) continue;
      if (space == 0) { e.into->address = address; e.into->memory = true; }
      else if (space == 1 && address <= 0xFFFF) { e.into->address = address; e.into->memory = false; }
    }
  }
  *out = f;
  return true;
}

bool AcpiEvents::initialize(const ConstByteView* tables, uint32_t count, ConstByteView fadt) {
  if (!vm_.root() || !acpi_parse_fadt(fadt, &fadt_)) return false;
  if ((!fadt_.gpe0_block.valid() || fadt_.gpe0_length < 2) && (!fadt_.gpe1_block.valid() || fadt_.gpe1_length < 2)) return false;   // no events to wait for
  uint32_t loaded = 0;
  for (uint32_t i = 0; i < count; ++i)
    if (vm_.load_table(tables[i])) ++loaded;
  ready_ = loaded != 0;
  return ready_;
}

bool AcpiEvents::initialize(const AcpiTables& acpi) {
  ConstByteView tables[kMaxTables];
  uint32_t count = 0;
  const ConstByteView dsdt = acpi.dsdt();
  if (dsdt.empty()) return false;
  tables[count++] = dsdt;
  for (uint32_t i = 0; count < kMaxTables; ++i) {
    const ConstByteView ssdt = acpi.find_nth("SSDT", i);
    if (ssdt.empty()) break;
    tables[count++] = ssdt;
  }
  return initialize(tables, count, acpi.find("FACP"));
}

bool AcpiEvents::acpi_mode() { return fadt_.pm1a_control.valid() && (in16(fadt_.pm1a_control) & kScienable) != 0; }

bool AcpiEvents::enable_acpi_mode() {
  if (!ready_ || !fadt_.pm1a_control.valid()) return false;
  if (acpi_mode()) return true;
  if (fadt_.smi_command == 0 || fadt_.acpi_enable == 0) return false;   // (a machine that is always in ACPI mode has neither)
  ports_.out8(static_cast<uint16_t>(fadt_.smi_command), fadt_.acpi_enable);
  for (uint32_t waited = 0; waited < 3000000; waited += 1000) {
    if (acpi_mode()) return true;
    ports_.delay_us(1000);
  }
  return false;
}

// --- finding the device

bool AcpiEvents::is_within(const acpi::Node* ancestor, const acpi::Node* device) const {
  for (uint32_t depth = 0; device && depth < 64; ++depth) {
    if (device == ancestor) return true;
    device = vm_.parent(device);
  }
  return false;
}

bool AcpiEvents::find_in(acpi::Node* parent, const IPciBus& pci, uint8_t bus, PciAddress wanted, uint32_t depth, acpi::Node** found) {
  if (depth > 8) return false;
  for (acpi::Node* child = vm_.first_child(parent); child; child = vm_.next_sibling(child)) {
    if (!vm_.is_device(child)) continue;
    uint64_t adr = 0;
    acpi::Node* adr_node = vm_.find("_ADR", child);
    if (!adr_node || vm_.parent(adr_node) != child || !vm_.evaluate_integer(adr_node, &adr)) continue;
    const PciAddress here = {bus, static_cast<uint8_t>((adr >> 16) & 0x1F), static_cast<uint8_t>(adr & 7)};
    if (here.bus == wanted.bus && here.device == wanted.device && here.function == wanted.function) {
      *found = child;
      return true;
    }
    // a bridge: its secondary bus (header type 1)
    const uint32_t header = pci.read32(here, 0x0C), buses = pci.read32(here, 0x18);
    if (((header >> 16) & 0x7F) == 1) {
      const uint8_t secondary = static_cast<uint8_t>(buses >> 8);
      if (secondary != 0 && secondary != bus && find_in(child, pci, secondary, wanted, depth + 1, found)) return true;
    }
  }
  return false;
}

acpi::Node* AcpiEvents::find_pci_device(const IPciBus& pci, PciAddress address) {
  if (!ready_) return nullptr;
  // the root bridges: devices with the PCI Express or PCI root bridge ids, on the bus _BBN says (0 without one)
  struct Walker {
    AcpiEvents& self;
    const IPciBus& pci;
    PciAddress wanted;
    acpi::Node* found = nullptr;
    void visit(acpi::Node* node, uint32_t depth) {
      if (found || depth > 6) return;
      for (acpi::Node* child = self.vm_.first_child(node); child && !found; child = self.vm_.next_sibling(child)) {
        if (self.vm_.is_device(child) && (self.vm_.device_has_id(child, "PNP0A08") || self.vm_.device_has_id(child, "PNP0A03"))) {
          uint64_t bus = 0;
          acpi::Node* bbn = self.vm_.find("_BBN", child);
          if (bbn && self.vm_.parent(bbn) == child) self.vm_.evaluate_integer(bbn, &bus);
          self.find_in(child, pci, static_cast<uint8_t>(bus), wanted, 0, &found);
        } else {
          visit(child, depth + 1);
        }
      }
    }
  } walker{*this, pci, address};
  walker.visit(vm_.root(), 0);
  return walker.found;
}

bool AcpiEvents::proximity_domain(acpi::Node* device, uint32_t* node) {
  kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());
  if (!ready_ || !device || !node) return false;
  for (acpi::Node* at = device; at; at = vm_.parent(at)) {
    acpi::Node* pxm = vm_.find("_PXM", at);
    uint64_t value = 0;
    if (pxm && vm_.parent(pxm) == at && vm_.evaluate_integer(pxm, &value) && value <= 0xFFFFFFFFu) {
      *node = static_cast<uint32_t>(value);
      return true;
    }
  }
  return false;
}

// --- wake events

bool AcpiEvents::wake_source(acpi::Node* device, WakeSource* out) {
  kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());     // other threads use the interpreter too (brightness, sensors): what is read from it stays whole
  if (!ready_ || !device) return false;
  acpi::Node* prw = vm_.find("_PRW", device);
  if (!prw || vm_.parent(prw) != device) return false;
  acpi::Value package;
  if (!vm_.evaluate(prw, nullptr, 0, &package) || package.kind != acpi::ValueKind::Package || package.length < 2) return false;
  acpi::Value first = package.elements[0];
  if (first.kind == acpi::ValueKind::Package) {                        // { GPE block device, number }
    if (first.length < 2) return false;
    first = first.elements[1];
  }
  const acpi::Value state = package.elements[1];
  if (first.kind != acpi::ValueKind::Integer || state.kind != acpi::ValueKind::Integer) return false;   // (an SCI-style bit of a PM1 block is not supported)
  out->gpe = static_cast<uint32_t>(first.integer);
  out->deepest_state = static_cast<uint8_t>(state.integer);
  return first.integer < 0x10000;
}

bool AcpiEvents::locate(uint32_t gpe, AcpiAddress* status_port, AcpiAddress* enable_port, uint8_t* bit) const {
  struct Block { AcpiAddress port; uint32_t length, base; };
  const Block blocks[2] = {{fadt_.gpe0_block, fadt_.gpe0_length, 0}, {fadt_.gpe1_block, fadt_.gpe1_length, fadt_.gpe1_base}};
  for (const Block& block : blocks) {
    const uint32_t registers = block.length / 2;                       // (the status registers first, the enable registers after them)
    if (!block.port.valid() || registers == 0 || registers > kMaxBlockBytes || gpe < block.base || gpe - block.base >= registers * 8) continue;
    const uint32_t index = (gpe - block.base) / 8;
    *status_port = block.port.at(index);
    *enable_port = block.port.at(registers + index);
    *bit = static_cast<uint8_t>(1u << ((gpe - block.base) % 8));
    return true;
  }
  return false;
}

bool AcpiEvents::enable_wake(acpi::Node* device) {
  kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());     // other threads use the interpreter too (brightness, sensors): what is read from it stays whole
  WakeSource source;
  AcpiAddress status, enable;
  uint8_t bit = 0;
  if (!wake_source(device, &source) || !locate(source.gpe, &status, &enable, &bit)) return false;
  for (uint32_t i = 0; i < wake_count_; ++i)
    if (wake_[i].device == device) return true;
  if (wake_count_ >= kMaxWake) [[unlikely]] return false;
  acpi::Node* psw = vm_.find("_PSW", device);
  if (psw && vm_.parent(psw) == device) {
    acpi::Value on;
    on.kind = acpi::ValueKind::Integer;
    on.integer = 1;
    vm_.evaluate(psw, &on, 1, nullptr);
  }
  wake_[wake_count_++] = Wake{device, source.gpe};
  out8(status, bit);                                            // (a stale event would wake us at once)
  out8(enable, static_cast<uint8_t>(in8(enable) | bit));
  return true;
}

void AcpiEvents::disable_wake(acpi::Node* device) {
  kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());     // other threads use the interpreter too (brightness, sensors): what is read from it stays whole
  for (uint32_t i = 0; i < wake_count_; ++i) {
    if (wake_[i].device != device) continue;
    AcpiAddress status, enable;
    uint8_t bit = 0;
    bool shared = false;                                               // (another device on the same event keeps it armed)
    for (uint32_t k = 0; k < wake_count_; ++k) shared = shared || (k != i && wake_[k].gpe == wake_[i].gpe);
    if (!shared && locate(wake_[i].gpe, &status, &enable, &bit)) out8(enable, static_cast<uint8_t>(in8(enable) & ~bit));
    acpi::Node* psw = vm_.find("_PSW", device);
    if (psw && vm_.parent(psw) == device) {
      acpi::Value off;
      off.kind = acpi::ValueKind::Integer;
      off.integer = 0;
      vm_.evaluate(psw, &off, 1, nullptr);
    }
    wake_[i] = wake_[--wake_count_];
    wake_[wake_count_] = Wake();
    return;
  }
}

// --- events

void AcpiEvents::deliver() {
  // The listeners are called by poll() once it has let go of the interpreter: they post notices and change the brightness, which take locks of the interface that another thread
  // may hold while it waits for the interpreter. Here the news is only queued.
  acpi::Node* nodes[kMaxNotifies];
  uint32_t values[kMaxNotifies], count = bridge_.count;
  for (uint32_t i = 0; i < count; ++i) {
    nodes[i] = bridge_.nodes[i];
    values[i] = bridge_.values[i];
  }
  bridge_.count = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (values[i] != 0x80) continue;                                      // (a button's own event: pressed, or the lid moved)
    for (uint32_t k = 0; k < button_count_; ++k)
      if (buttons_[k].device == nodes[i]) button_pressed(buttons_[k].kind);
  }
  for (uint32_t i = 0; i < count; ++i) queue_news(false, AcpiButton::Power, false, nodes[i], values[i]);
}

void AcpiEvents::queue_news(bool button, AcpiButton kind, bool open, acpi::Node* node, uint32_t value) {
  if (deferred_count_ == kMaxDeferred) return;                            // (more than a poll can produce: dropped)
  deferred_[deferred_count_++] = Deferred{button, kind, open, node, value};
}

void AcpiEvents::flush_news() {
  Deferred news[kMaxDeferred];
  uint32_t count;
  {
    kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());
    count = deferred_count_;
    for (uint32_t i = 0; i < count; ++i) news[i] = deferred_[i];
    deferred_count_ = 0;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Deferred& n = news[i];
    if (n.button) {
      if (buttons_listener_) buttons_listener_->on_button(n.kind, n.open);
      continue;
    }
    if (listener_) listener_->on_notify(n.node, n.value);
    for (IAcpiNotifyListener* more : more_listeners_)
      if (more) more->on_notify(n.node, n.value);
  }
}

static char hex_digit(uint32_t v) { return static_cast<char>(v < 10 ? '0' + v : 'A' + (v - 10)); }

void AcpiEvents::handle(uint32_t gpe, AcpiAddress status_port, AcpiAddress enable_port, uint8_t bit) {
  ++handled_;
  if (ec_node_ && gpe == ec_gpe_) {
    handle_ec(status_port, enable_port, bit);
    return;
  }
  // \_GPE._Lxx (level: the source stays until the method has dealt with it, so the event is masked meanwhile) or ._Exx (edge: acknowledged first)
  char name[16] = {'\\', '_', 'G', 'P', 'E', '.', '_', 'L', hex_digit((gpe >> 4) & 0xF), hex_digit(gpe & 0xF), 0};
  acpi::Node* method = gpe < 0x100 ? vm_.find(name) : nullptr;
  bool level = true;
  if (!method) {
    name[7] = 'E';
    method = gpe < 0x100 ? vm_.find(name) : nullptr;
    level = false;
  }
  if (!method) {                                                       // nothing answers it: silence it, or it would fire for ever
    ++unanswered_;
    out8(enable_port, static_cast<uint8_t>(in8(enable_port) & ~bit));
    out8(status_port, bit);
    return;
  }
  if (level) out8(enable_port, static_cast<uint8_t>(in8(enable_port) & ~bit));
  else out8(status_port, bit);
  vm_.evaluate(method, nullptr, 0, nullptr);
  if (level) {
    out8(status_port, bit);
    out8(enable_port, static_cast<uint8_t>(in8(enable_port) | bit));
  }
  deliver();
}

// --- the embedded controller

static bool ec_ports_of(const acpi::Value& crs, uint16_t* data, uint16_t* command) {
  if (crs.kind != acpi::ValueKind::Buffer) return false;
  uint16_t ports[2];
  uint32_t found = 0, at = 0;
  while (at < crs.length && found < 2) {
    const uint8_t tag = crs.bytes[at];
    if (tag & 0x80) {
      if (at + 3 > crs.length) [[unlikely]] return false;
      at += 3u + (crs.bytes[at + 1] | (uint32_t{crs.bytes[at + 2]} << 8));
      continue;
    }
    const uint32_t type = (tag >> 3) & 0xF, length = tag & 7;
    if (type == 0xF) break;
    if (at + 1 + length > crs.length) [[unlikely]] return false;
    if (type == 0x8 && length >= 7) ports[found++] = static_cast<uint16_t>(crs.bytes[at + 2] | (crs.bytes[at + 3] << 8));
    else if (type == 0x9 && length >= 3) ports[found++] = static_cast<uint16_t>(crs.bytes[at + 1] | (crs.bytes[at + 2] << 8));
    at += 1 + length;
  }
  if (found < 2) return false;
  *data = ports[0];
  *command = ports[1];
  return true;
}

bool AcpiEvents::enable_embedded_controller() {
  if (!ready_ || ec_node_) return ec_node_ != nullptr;
  // the controller device: PNP0C09 anywhere in the namespace (the first)
  struct Finder {
    acpi::AmlInterpreter& vm;
    acpi::Node* found = nullptr;
    void visit(acpi::Node* node, uint32_t depth) {
      if (found || depth > 8) return;
      for (acpi::Node* child = vm.first_child(node); child && !found; child = vm.next_sibling(child)) {
        if (vm.is_device(child) && vm.device_has_id(child, "PNP0C09")) found = child;
        else visit(child, depth + 1);
      }
    }
  } finder{vm_};
  finder.visit(vm_.root(), 0);
  acpi::Node* ec = finder.found;
  if (!ec) return false;
  acpi::Node* gpe_node = vm_.find("_GPE", ec);
  if (!gpe_node || vm_.parent(gpe_node) != ec) return false;
  acpi::Value gpe;
  if (!vm_.evaluate(gpe_node, nullptr, 0, &gpe)) return false;
  if (gpe.kind == acpi::ValueKind::Package && gpe.length >= 2) gpe = gpe.elements[1];      // { GPE block device, number }
  AcpiAddress status, enable;
  uint8_t bit = 0;
  if (gpe.kind != acpi::ValueKind::Integer || gpe.integer >= 0x100 || !locate(static_cast<uint32_t>(gpe.integer), &status, &enable, &bit)) return false;
  uint16_t data_port = 0x62, command_port = 0x66;                                            // (where PCs have it unless the tables say otherwise)
  acpi::Node* crs = vm_.find("_CRS", ec);
  acpi::Value ports;
  if (crs && vm_.parent(crs) == ec && vm_.evaluate(crs, nullptr, 0, &ports)) ec_ports_of(ports, &data_port, &command_port);
  host_.configure_ec(data_port, command_port);
  acpi::Node* reg = vm_.find("_REG", ec);
  if (reg && vm_.parent(reg) == ec) {
    acpi::Value args[2];
    args[0].kind = args[1].kind = acpi::ValueKind::Integer;
    args[0].integer = static_cast<uint64_t>(acpi::RegionSpace::EmbeddedControl);
    args[1].integer = 1;
    vm_.evaluate(reg, args, 2, nullptr);
  }
  ec_node_ = ec;
  ec_gpe_ = static_cast<uint32_t>(gpe.integer);
  out8(status, bit);
  out8(enable, static_cast<uint8_t>(in8(enable) | bit));
  // events the controller already holds raised the line before it was armed: look at once
  handle_ec(status, enable, bit);
  return true;
}

static char hex_digit_of(uint32_t v) { return static_cast<char>(v < 10 ? '0' + v : 'A' + (v - 10)); }

void AcpiEvents::handle_ec(AcpiAddress status_port, AcpiAddress enable_port, uint8_t bit) {
  out8(enable_port, static_cast<uint8_t>(in8(enable_port) & ~bit));       // (level: masked while the controller is asked)
  for (uint32_t i = 0; i < 16; ++i) {                                                      // (bounded: a stuck line would otherwise keep us here)
    uint8_t status = 0, event = 0;
    if (!host_.ec_status(&status) || !(status & 0x20)) break;
    if (!host_.ec_query(&event)) break;
    if (event == 0) continue;                                                              // (a spurious one; the line may still be up)
    ++ec_events_;
    char name[5] = {'_', 'Q', hex_digit_of(event >> 4), hex_digit_of(event & 0xF), 0};
    acpi::Node* method = vm_.find(name, ec_node_);
    if (method && vm_.parent(method) == ec_node_) vm_.evaluate(method, nullptr, 0, nullptr);
    deliver();
  }
  out8(status_port, bit);
  out8(enable_port, static_cast<uint8_t>(in8(enable_port) | bit));
}

// --- buttons

void AcpiEvents::find_buttons(acpi::Node* node, uint32_t depth) {
  if (depth > 8) return;
  for (acpi::Node* child = vm_.first_child(node); child && button_count_ < kMaxButtons; child = vm_.next_sibling(child)) {
    if (vm_.is_device(child)) {
      AcpiButton kind = AcpiButton::Power;
      bool is_button = true;
      if (vm_.device_has_id(child, "PNP0C0C")) kind = AcpiButton::Power;
      else if (vm_.device_has_id(child, "PNP0C0E")) kind = AcpiButton::Sleep;
      else if (vm_.device_has_id(child, "PNP0C0D")) kind = AcpiButton::Lid;
      else is_button = false;
      if (is_button) {
        buttons_[button_count_].device = child;
        buttons_[button_count_].kind = kind;
        ++button_count_;
        continue;
      }
    }
    find_buttons(child, depth + 1);
  }
}

uint32_t AcpiEvents::enable_buttons() {
  if (!ready_) return 0;
  if (button_count_ == 0) find_buttons(vm_.root(), 0);
  uint32_t reportable = 0;
  for (uint32_t i = 0; i < button_count_; ++i) {
    enable_wake(buttons_[i].device);                                                       // (a button that can wake the machine names an event; others have none)
    ++reportable;
  }
  // the fixed feature buttons: PWRBTN (bit 8) and SLPBTN (bit 9) of PM1 status, with their enables in the second half of the block
  if (fadt_.pm1a_event.valid() && fadt_.pm1_event_length >= 4) {
    const AcpiAddress status = fadt_.pm1a_event, enable = fadt_.pm1a_event.at(fadt_.pm1_event_length / 2);
    uint16_t enabled = in16(enable);
    if (!(fadt_.flags & AcpiFadt::kFlagPowerButtonControlMethod)) { enabled |= 1u << 8; fixed_power_ = true; ++reportable; }
    if (!(fadt_.flags & AcpiFadt::kFlagSleepButtonControlMethod)) { enabled |= 1u << 9; fixed_sleep_ = true; ++reportable; }
    out16(status, (1u << 8) | (1u << 9));                                                  // (a press from before we looked is old news)
    out16(enable, enabled);
  }
  return reportable;
}

bool AcpiEvents::lid_open(bool* open) {
  kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());     // other threads use the interpreter too (brightness, sensors): what is read from it stays whole
  for (uint32_t i = 0; i < button_count_; ++i) {
    if (buttons_[i].kind != AcpiButton::Lid) continue;
    acpi::Node* lid = vm_.find("_LID", buttons_[i].device);
    uint64_t state = 0;
    if (!lid || vm_.parent(lid) != buttons_[i].device || !vm_.evaluate_integer(lid, &state)) return false;
    *open = state != 0;
    return true;
  }
  return false;
}

void AcpiEvents::button_pressed(AcpiButton kind) {
  if (!buttons_listener_) return;
  bool open = true;
  if (kind == AcpiButton::Lid && !lid_open(&open)) return;
  queue_news(true, kind, open, nullptr, 0);
}

void AcpiEvents::enable_rtc_event(bool on) {
  if (!ready_ || !fadt_.pm1a_event.valid() || fadt_.pm1_event_length < 4) return;
  const AcpiAddress status = fadt_.pm1a_event, enable = fadt_.pm1a_event.at(fadt_.pm1_event_length / 2);
  rtc_enabled_ = on;
  if (on) out16(status, 1u << 10);
  const uint16_t current = in16(enable);
  out16(enable, on ? static_cast<uint16_t>(current | (1u << 10)) : static_cast<uint16_t>(current & ~(1u << 10)));
}

void AcpiEvents::poll_fixed_buttons() {
  if (!fadt_.pm1a_event.valid() || fadt_.pm1_event_length < 4) return;
  const AcpiAddress status_port = fadt_.pm1a_event, enable_port = fadt_.pm1a_event.at(fadt_.pm1_event_length / 2);
  const uint16_t status = in16(status_port);
  const uint16_t pending = static_cast<uint16_t>(status & in16(enable_port));
  if (fixed_power_ && (pending & (1u << 8))) { out16(status_port, 1u << 8); button_pressed(AcpiButton::Power); }
  if (fixed_sleep_ && (pending & (1u << 9))) { out16(status_port, 1u << 9); button_pressed(AcpiButton::Sleep); }
  if (rtc_enabled_ && (pending & (1u << 10))) { out16(status_port, 1u << 10); ++rtc_alarms_; }
  // the global lock release and the wake status are only cleared: nothing here waits for them
  const uint16_t other = static_cast<uint16_t>(status & ((1u << 5) | (1u << 15)));
  if (other) { out16(status_port, other); ++pm1_other_; }
}

uint32_t AcpiEvents::poll() {
  uint32_t handled;
  {
    kernel::ScopedRecursiveMutex vm_guard(vm_.mutex());   // other threads use the interpreter too (brightness, sensors): what is read from it stays whole
    handled = poll_locked();
  }
  flush_news();
  return handled;
}

uint32_t AcpiEvents::poll_locked() {
  if (!ready_) return 0;
  uint32_t before = handled_;
  poll_fixed_buttons();
  struct Block { AcpiAddress port; uint32_t length, base; };
  const Block blocks[2] = {{fadt_.gpe0_block, fadt_.gpe0_length, 0}, {fadt_.gpe1_block, fadt_.gpe1_length, fadt_.gpe1_base}};
  for (const Block& block : blocks) {
    const uint32_t registers = block.length / 2;
    if (!block.port.valid() || registers == 0 || registers > kMaxBlockBytes) continue;
    for (uint32_t i = 0; i < registers; ++i) {
      const AcpiAddress status_port = block.port.at(i), enable_port = block.port.at(registers + i);
      const uint8_t pending = static_cast<uint8_t>(in8(status_port) & in8(enable_port));
      for (uint32_t bit = 0; bit < 8; ++bit)
        if (pending & (1u << bit)) handle(block.base + i * 8 + bit, status_port, enable_port, static_cast<uint8_t>(1u << bit));
    }
  }
  return handled_ - before;
}

}  // namespace hardware
