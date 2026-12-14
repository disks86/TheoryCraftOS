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

// Host-side tests for the laptop makers' hotkey drivers: each one against a DSDT assembled byte by byte that behaves the way the vendor's
// firmware does (as Linux's drivers expect it), plus the ACPI-WMI _WDG parser with truncated and bit-flipped input.
#include <utility>
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Hardware/Platform/Laptop/LaptopChargeLimit.hpp"
#include "SystemBattery.hpp"
#include "Hardware/Platform/Laptop/LaptopHotkeys.hpp"

#include "AcpiTestSupport.hpp"

namespace K = hardware::key;
namespace PK = hardware::platform_key;

// --- More AML
static Bytes ret(const Bytes& v) { return cat({b({0xA4}), v}); }
static Bytes iff(const Bytes& predicate, const Bytes& body) { return cat({b({0xA0}), pkg(cat({predicate, body}))}); }
static Bytes lequal(const Bytes& a, const Bytes& c) { return cat({b({0x93}), a, c}); }
static Bytes add(const Bytes& a, const Bytes& c, const Bytes& target) { return cat({b({0x72}), a, c, target}); }
static Bytes multiply(const Bytes& a, const Bytes& c, const Bytes& target) { return cat({b({0x77}), a, c, target}); }
static Bytes increment(const Bytes& target) { return cat({b({0x75}), target}); }
static Bytes buffer_obj(const Bytes& data) { return cat({b({0x11}), pkg(cat({num(data.size()), data}))}); }
static Bytes str(const char* s) { Bytes r = b({0x0D}); while (*s) r.push_back(static_cast<uint8_t>(*s++)); r.push_back(0); return r; }
static Bytes create_dword(const Bytes& source, uint8_t index, const char* name) { return cat({b({0x8A}), source, num(index), path(name)}); }
static Bytes create_byte(const Bytes& source, uint8_t index, const char* name) { return cat({b({0x8C}), source, num(index), path(name)}); }
static Bytes deref_index(const Bytes& source, uint8_t index) { return cat({b({0x83, 0x88}), source, num(index), b({0x00})}); }
static const Bytes kArg0 = b({0x68}), kArg1 = b({0x69}), kArg2 = b({0x6A}), kArg3 = b({0x6B});
static Bytes le32(uint32_t v) { return b({static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}); }
static Bytes guid(const WmiGuid& g) { return Bytes(g.bytes, g.bytes + 16); }
static Bytes wdg_entry(const WmiGuid& g, uint8_t id0, uint8_t id1, uint8_t instances, uint8_t flags) { return cat({guid(g), b({id0, id1, instances, flags})}); }

// A machine whose DSDT is `aml` (in \_SB).
struct Machine {
  TestAllocator alloc;
  FakeHost host;
  FakePorts ports;
  Bytes dsdt, fadt;
  AcpiEvents events{host, ports, alloc};
  explicit Machine(const Bytes& aml) : dsdt(make_table("DSDT", scope("\\_SB", aml))), fadt(make_fadt()) {
    const ConstByteView tables[1] = {ConstByteView(dsdt.data(), dsdt.size())};
    CHECK(events.initialize(tables, 1, ConstByteView(fadt.data(), fadt.size())));
  }
  AmlInterpreter& vm() { return events.interpreter(); }
  uint64_t value(const char* p) { uint64_t v = ~0ull; CHECK(vm().evaluate_integer(p, &v)); return v; }
  Node* node(const char* p) { return vm().find(p); }
};

struct Keys {
  std::vector<std::pair<uint8_t, bool>> got;
  static void sink(void* c, uint8_t key, bool pressed) { static_cast<Keys*>(c)->got.push_back({key, pressed}); }
  bool tap(uint8_t key) const { return got.size() == 2 && got[0] == std::make_pair(key, true) && got[1] == std::make_pair(key, false); }
};

// --- ACPI-WMI

static void test_wmi_parse() {
  constexpr WmiGuid g = wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492");
  const uint8_t expected[16] = {0x94, 0x59, 0xBB, 0x9D, 0x97, 0xA9, 0xDA, 0x11, 0xB0, 0x12, 0xB6, 0x22, 0xA1, 0xEF, 0x54, 0x92};
  CHECK(memcmp(g.bytes, expected, 16) == 0);
  CHECK(wmi_guid("5fb7f034-2c63-45e9-be91-3d44e2c707e4") == wmi_guid("5FB7F034-2C63-45E9-BE91-3D44E2C707E4"));
  const Bytes wdg = cat({wdg_entry(g, 0xD0, 0, 1, 8), wdg_entry(wmi_guid("5FB7F034-2C63-45E9-BE91-3D44E2C707E4"), 'A', 'A', 2, 2)});
  WmiBlock blocks[4];
  CHECK(wmi_parse_wdg(ConstByteView(wdg.data(), wdg.size()), nullptr, blocks, 4) == 2);
  CHECK(blocks[0].notify_id == 0xD0 && blocks[0].flags == 8 && blocks[1].object_id[0] == 'A' && blocks[1].instances == 2 && blocks[1].flags == 2);
  CHECK(wmi_parse_wdg(ConstByteView(wdg.data(), wdg.size()), nullptr, blocks, 1) == 1);   // (the capacity)
  CHECK(wmi_parse_wdg(ConstByteView(wdg.data(), 39), nullptr, blocks, 4) == 1);           // (a partial entry is ignored)
  CHECK(wmi_parse_wdg(ConstByteView(), nullptr, blocks, 4) == 0);
  for (size_t n = 0; n <= wdg.size(); ++n) CHECK(wmi_parse_wdg(ConstByteView(wdg.data(), n), nullptr, blocks, 4) == n / 20);
  for (size_t bit = 0; bit < wdg.size() * 8; ++bit) {
    Bytes f = wdg;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(wmi_parse_wdg(ConstByteView(f.data(), f.size()), nullptr, blocks, 4) == 2);
  }
}

// --- Dell (moved onto AcpiWmi)

static Bytes words(std::initializer_list<uint16_t> w) { Bytes r; for (uint16_t v : w) { r.push_back(static_cast<uint8_t>(v)); r.push_back(static_cast<uint8_t>(v >> 8)); } return r; }

static void test_dell() {
  const Bytes two = words({3, 0x10, 0x57, 0x150, 2, 0, 0xE006});
  const Bytes wdg = wdg_entry(wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492"), 0xD0, 0, 1, 8);
  Machine m(cat({device("WMI0", cat({name_def("_HID", num(0x140CD041)), name_def("_WDG", buffer_obj(wdg)), name_def("WEON", num(0)),
                                     method("_WED", 1, ret(buffer_obj(two))), method("WED0", 1, store(kArg0, path("WEON")))}))}));
  AcpiWmi wmi(m.vm());
  CHECK(wmi.scan() == 1);
  Keys keys;
  DellWmiHotkeys dell(wmi, Keys::sink, &keys, true);
  CHECK(dell.scan() == 1);
  CHECK(m.value("\\_SB.WMI0.WEON") == 1);                                         // (WExx(1): the event enabled)
  dell.on_notify(m.node("\\_SB.WMI0"), 0xD0);
  CHECK(keys.got.size() == 4 && keys.got[0].first == K::kBrightnessDown && keys.got[2].first == K::kBrightnessUp);   // (mic mute: the firmware's)
  keys.got.clear();
  dell.on_notify(m.node("\\_SB.WMI0"), 0xD1);
  CHECK(keys.got.empty());
}

// --- Intel HID event filter

static Bytes intel_hid_device(uint64_t mode, bool with_dsm, uint64_t hebc) {
  Bytes body = cat({name_def("_HID", str("INT33D5")), name_def("HDSV", num(0xFF)), name_def("BTLV", num(0)), name_def("BTEV", num(0)), name_def("HDEV", num(0)),
                    name_def("DSMF", num(0)), name_def("DSMA", num(0)),
                    method("HDMM", 0, ret(num(mode))), method("HDSM", 1, store(kArg0, path("HDSV"))), method("BTNL", 0, cat({store(num(1), path("BTLV")), ret(num(0))})),
                    method("HEBC", 0, ret(num(hebc))), method("BTNC", 0, ret(num(0x1F))), method("BTNE", 1, store(kArg0, path("BTEV"))),
                    method("HDEM", 0, ret(path("HDEV"))), method("SETE", 1, store(kArg0, path("HDEV")))});
  if (with_dsm) {
    // Functions 2 (HDMM), 3 (HDSM) and 4 (HDEM) through the _DSM: HDMM 0, HDEM 17 (volume up), HDSM keeps its argument in DSMA.
    body = cat({body, method("_DSM", 4, cat({iff(lequal(kArg2, num(0)), ret(buffer_obj(b({0x1D, 0x00})))),
                                             iff(lequal(kArg2, num(2)), ret(num(0))),
                                             iff(lequal(kArg2, num(3)), cat({store(kArg2, path("DSMF")), store(deref_index(kArg3, 0), path("DSMA")), ret(num(1))})),
                                             iff(lequal(kArg2, num(4)), ret(num(17))), ret(num(0))}))});
  }
  return device("HIDD", body);
}

static void test_intel_hid() {
  {
    Machine m(intel_hid_device(0, false, 0));
    Keys keys;
    IntelHidEvents hid(m.vm(), Keys::sink, &keys, true);
    CHECK(hid.initialize() && !hid.has_button_array() && hid.dsm_functions() == 0);
    CHECK(m.value("\\_SB.HIDD.HDSV") == 1 && m.value("\\_SB.HIDD.BTLV") == 1 && m.value("\\_SB.HIDD.BTEV") == 0);
    Node* dev = m.node("\\_SB.HIDD");
    const std::pair<uint64_t, uint8_t> cases[] = {{16, K::kMute}, {17, K::kVolumeUp}, {18, K::kVolumeDown}, {19, K::kBrightnessUp}, {20, K::kBrightnessDown},
                                                  {15, K::kMediaPlayPause}, {14, K::kMediaStop}, {9, PK::kPower}, {11, PK::kSleep}, {3, K::kNumLock}, {6, K::kPageUp}};
    for (const auto& c : cases) {
      CHECK(intel_hid_event_key(c.first) == c.second);
      Value v;                                        // HDEM's answer set through the table's SETE, then the event
      v.kind = ValueKind::Integer;
      v.integer = c.first;
      CHECK(m.vm().evaluate(m.node("\\_SB.HIDD.SETE"), &v, 1, nullptr));
      keys.got.clear();
      hid.on_notify(dev, 0xC0);
      CHECK(keys.tap(c.second));
    }
    Value zero;
    zero.kind = ValueKind::Integer;
    CHECK(m.vm().evaluate(m.node("\\_SB.HIDD.SETE"), &zero, 1, nullptr));
    for (uint64_t i : {0ull, 1ull, 2ull, 8ull, 13ull, 27ull, 1000ull}) CHECK(intel_hid_event_key(i) == 0);
    keys.got.clear();
    hid.on_notify(dev, 0xC0);                          // HDEM returns 0: nothing
    CHECK(keys.got.empty());
    hid.on_notify(dev, 0xCE);                          // without the array: the power button, press and release apart
    hid.on_notify(dev, 0xCF);
    CHECK(keys.tap(PK::kPower));
    keys.got.clear();
    hid.on_notify(dev, 0xC4);                          // (array codes without the array)
    hid.on_notify(m.node("\\_SB"), 0xCE);              // (another device)
    CHECK(keys.got.empty());
    hid.shutdown();
    CHECK(m.value("\\_SB.HIDD.HDSV") == 0);
  }
  {
    Machine m(intel_hid_device(0, true, 0x20000));     // through the _DSM, with the five-button array
    Keys keys;
    IntelHidEvents hid(m.vm(), Keys::sink, &keys, false);
    CHECK(hid.initialize() && hid.has_button_array() && hid.dsm_functions() == 0x1D);
    CHECK(m.value("\\_SB.HIDD.DSMF") == 3 && m.value("\\_SB.HIDD.DSMA") == 1);   // (HDSM went through the _DSM, its argument in a package)
    CHECK(m.value("\\_SB.HIDD.HDSV") == 0xFF);
    CHECK(m.value("\\_SB.HIDD.BTEV") == 0x1F && m.value("\\_SB.HIDD.BTLV") == 1);   // (BTNE(BTNC) by name: not in the _DSM's bitmap)
    Node* dev = m.node("\\_SB.HIDD");
    hid.on_notify(dev, 0xC0);                          // HDEM through the _DSM: 17
    CHECK(keys.tap(K::kVolumeUp));
    keys.got.clear();
    hid.on_notify(dev, 0xC6);
    CHECK(keys.tap(K::kVolumeDown));
    keys.got.clear();
    hid.on_notify(dev, 0xC7);                          // (the release is ignored)
    hid.on_notify(dev, 0xC8);                          // (rotation lock)
    hid.on_notify(dev, 0xCC);                          // (tablet mode)
    CHECK(keys.got.empty());
    hid.on_notify(dev, 0xCE);
    CHECK(keys.tap(PK::kPower));
    keys.got.clear();
    hid.on_notify(dev, 0xC2);
    CHECK(keys.tap(K::kLeftGui));
  }
  {
    Machine m(intel_hid_device(1, false, 0));          // not in simple mode
    Keys keys;
    IntelHidEvents hid(m.vm(), Keys::sink, &keys, true);
    CHECK(!hid.initialize() && !hid.device());
    CHECK(m.value("\\_SB.HIDD.HDSV") == 0xFF);
  }
  {
    Machine m(device("HIDD", cat({name_def("_HID", str("INTC1070")), name_def("_STA", num(0)), method("HDMM", 0, ret(num(0))), method("HDSM", 1, ret(num(0)))})));
    Keys keys;
    IntelHidEvents hid(m.vm(), Keys::sink, &keys, true);
    CHECK(!hid.initialize());                          // (absent)
  }
}

static void test_intel_vbtn() {
  Machine m(device("VBTN", cat({name_def("_HID", str("INT33D6")), name_def("VBDV", num(0)), method("VBDL", 0, store(num(1), path("VBDV")))})));
  Keys keys;
  IntelVirtualButtons vbtn(m.vm(), Keys::sink, &keys);
  CHECK(vbtn.initialize() && m.value("\\_SB.VBTN.VBDV") == 1);
  Node* dev = m.node("\\_SB.VBTN");
  vbtn.on_notify(dev, 0xC2);
  vbtn.on_notify(dev, 0xC3);
  CHECK(keys.tap(K::kLeftGui));
  keys.got.clear();
  vbtn.on_notify(dev, 0xC0);
  CHECK(keys.tap(PK::kPower));
  keys.got.clear();
  vbtn.on_notify(dev, 0xC1);
  vbtn.on_notify(dev, 0xCC);
  vbtn.on_notify(dev, 0xC8);
  CHECK(keys.got.empty());
  vbtn.on_notify(dev, 0xC4);
  CHECK(keys.tap(K::kVolumeUp));

  Machine switches(device("VBTN", cat({name_def("_HID", str("INT33D6")), method("VGBS", 0, ret(num(0x40)))})));
  IntelVirtualButtons none(switches.vm(), Keys::sink, &keys);
  CHECK(!none.initialize());                          // (switches only: nothing to report here)
}

// --- HP

// The BIOS block's WMAA: keeps the method id, command type and first data byte of each call; answers the hotkey query with `hotkey`, the
// feature query with success when `feature_2008`, everything else with "unknown command type".
static Bytes hp_device(uint32_t hotkey, bool feature_2008, const Bytes& event) {
  const Bytes wdg = cat({wdg_entry(wmi_guid("95F24279-4D7B-4334-9387-ACCDC67EF61C"), 0x80, 0, 1, 8), wdg_entry(wmi_guid("5FB7F034-2C63-45E9-BE91-3D44E2C707E4"), 'A', 'A', 1, 2)});
  const Bytes ok_int = buffer_obj(cat({le32(0x55434553), le32(0), le32(hotkey)}));
  const Bytes unknown = buffer_obj(cat({le32(0), le32(4)}));
  const Bytes wmaa = cat({create_dword(kArg2, 0, "SIGN"), create_dword(kArg2, 4, "CMND"), create_dword(kArg2, 8, "CMTY"), create_byte(kArg2, 16, "DAT0"),
                          store(kArg1, path("LMID")), store(path("CMTY"), path("LQRY")), increment(path("CALL")),
                          iff(lequal(path("CMTY"), num(0x09)), cat({store(path("DAT0"), path("WDAT")), store(path("CMND"), path("WCMD")), ret(buffer_obj(cat({le32(0), le32(0)})))})),
                          iff(lequal(path("CMTY"), num(0x0C)), ret(ok_int)),
                          feature_2008 ? iff(lequal(path("CMTY"), num(0x0B)), ret(ok_int)) : Bytes(),
                          ret(unknown)});
  return device("WMID", cat({name_def("_HID", str("PNP0C14")), name_def("_UID", num(0)), name_def("_WDG", buffer_obj(wdg)),
                             name_def("LMID", num(0)), name_def("LQRY", num(0)), name_def("CALL", num(0)), name_def("WDAT", num(0)), name_def("WCMD", num(0)),
                             method("WMAA", 3, wmaa), method("_WED", 1, ret(buffer_obj(event)))}));
}

static void test_hp() {
  uint32_t id = 0, data = 0;
  const Bytes eight = cat({le32(4), le32(0x1234)}), sixteen = cat({le32(0x1D), le32(0), le32(0x270), le32(0)});
  CHECK(hp_wmi_parse_event(ConstByteView(eight.data(), 8), &id, &data) && id == 4 && data == 0x1234);
  CHECK(hp_wmi_parse_event(ConstByteView(sixteen.data(), 16), &id, &data) && id == 0x1D && data == 0x270);
  for (size_t n = 0; n <= sixteen.size(); ++n) CHECK(hp_wmi_parse_event(ConstByteView(sixteen.data(), n), &id, &data) == (n == 8 || n == 16));
  CHECK(hp_wmi_key(0x02) == K::kBrightnessUp && hp_wmi_key(0x03) == K::kBrightnessDown && hp_wmi_key(0x270) == PK::kMicMute && hp_wmi_key(0x21A9) == 0);
  {
    Machine m(hp_device(0x270, false, eight));        // the bezel button: the key comes from the hotkey query
    AcpiWmi wmi(m.vm());
    CHECK(wmi.scan() == 2);
    Keys keys;
    HpWmiHotkeys hp(wmi, Keys::sink, &keys, true);
    CHECK(hp.initialize() && !hp.zero_insize_support());
    CHECK(m.value("\\_SB.WMID.WCMD") == 0);           // (not a 2008 BIOS: nothing written)
    hp.on_notify(m.node("\\_SB.WMID"), 0x80);
    CHECK(keys.tap(PK::kMicMute));
    CHECK(m.value("\\_SB.WMID.LQRY") == 0x0C && m.value("\\_SB.WMID.LMID") == 2);   // (four bytes wanted: method 2)
    keys.got.clear();
    hp.on_notify(m.node("\\_SB.WMID"), 0x81);
    CHECK(keys.got.empty());
    uint8_t out[8];
    CHECK(hp.query(0x0C, HpWmiHotkeys::kRead, ConstByteView(), ByteView(out)) == 0 && out[0] == 0x70 && out[1] == 0x02 && out[4] == 0);   // (zero-padded)
    CHECK(m.value("\\_SB.WMID.LMID") == 3);
    CHECK(hp.query(0x55, HpWmiHotkeys::kRead, ConstByteView(), ByteView(out)) == HpWmiHotkeys::kReturnUnknownCommandType);
    uint8_t big[5000];
    CHECK(hp.query(0x0C, HpWmiHotkeys::kRead, ConstByteView(), ByteView(big)) < 0);                              // (over 4096)
  }
  {
    Machine m(hp_device(0x02, true, cat({le32(0x1D), le32(0), le32(0), le32(0)})));   // a 2008 BIOS; the OMEN event without data
    AcpiWmi wmi(m.vm());
    (void)wmi.scan();
    Keys keys;
    HpWmiHotkeys hp(wmi, Keys::sink, &keys, false);
    CHECK(hp.initialize());
    CHECK(m.value("\\_SB.WMID.WCMD") == 2 && m.value("\\_SB.WMID.WDAT") == 0x6E);    // (write 0x6E to query 9)
    hp.on_notify(m.node("\\_SB.WMID"), 0x80);
    CHECK(keys.got.empty());                          // (brightness up: left to the video extensions)
  }
  {
    Machine m(hp_device(0, false, cat({le32(0x1D), le32(0), le32(0x03), le32(0)})));  // the OMEN event with its key in the data
    AcpiWmi wmi(m.vm());
    (void)wmi.scan();
    Keys keys;
    HpWmiHotkeys hp(wmi, Keys::sink, &keys, true);
    CHECK(hp.initialize());
    const uint64_t calls = m.value("\\_SB.WMID.CALL");
    hp.on_notify(m.node("\\_SB.WMID"), 0x80);
    CHECK(keys.tap(K::kBrightnessDown) && m.value("\\_SB.WMID.CALL") == calls);    // (no query needed)
  }
}

// --- Lenovo

static void test_thinkpad() {
  CHECK(thinkpad_hotkey_key(3, false) == PK::kSleep && thinkpad_hotkey_key(26, false) == PK::kMicMute && thinkpad_hotkey_key(15, false) == 0 &&
        thinkpad_hotkey_key(15, true) == K::kBrightnessUp && thinkpad_hotkey_key(16, true) == K::kBrightnessDown && thinkpad_hotkey_key(22, true) == 0);
  const uint32_t mask = (1u << 3) | (1u << 15) | (1u << 16) | (1u << 20) | (1u << 26);
  // MHKP hands out 0x101B (mic mute), 0x1010 (brightness up), 0x6011 (a thermal event), 0x1004 (Fn+F4), then 0.
  const Bytes mhkp = cat({increment(path("MPC")), iff(lequal(path("MPC"), num(1)), ret(num(0x101B))), iff(lequal(path("MPC"), num(2)), ret(num(0x1010))),
                          iff(lequal(path("MPC"), num(3)), ret(num(0x6011))), iff(lequal(path("MPC"), num(4)), ret(num(0x1004))), ret(num(0))});
  const Bytes hkey = device("HKEY", cat({name_def("_HID", str("LEN0068")), name_def("MPC", num(0)), name_def("MSUM", num(0)), name_def("MCNT", num(0)), name_def("HKCV", num(0)),
                                         name_def("MHAA", num(0xFF)),
                                         method("MHKV", 0, ret(num(0x200))), method("MHKA", 1, cat({store(kArg0, path("MHAA")), ret(num(mask))})),
                                         method("MHKM", 2, cat({increment(path("MCNT")), multiply(kArg0, kArg1, b({0x60})), add(path("MSUM"), b({0x60}), path("MSUM"))})),
                                         method("MHKC", 1, store(kArg0, path("HKCV"))), method("MHKP", 0, mhkp)}));
  {
    Machine m(device("EC0", hkey));
    Keys keys;
    ThinkPadHotkeys tp(m.vm(), Keys::sink, &keys, false);
    CHECK(tp.initialize() && tp.version() == 0x200 && tp.available_mask() == mask);
    CHECK(m.value("\\_SB.EC0.HKEY.MHAA") == 1);                                  // (version 2: MHKA(1))
    CHECK(m.value("\\_SB.EC0.HKEY.MCNT") == 5 && m.value("\\_SB.EC0.HKEY.MSUM") == 4 + 27);   // (Fn+F4 and mic mute on; brightness and volume left to the firmware)
    CHECK(tp.enabled_mask() == ((1u << 3) | (1u << 26)) && m.value("\\_SB.EC0.HKEY.HKCV") == 1);
    Node* dev = m.node("\\_SB.EC0.HKEY");
    tp.on_notify(dev, 0x81);                                                       // (not 0x80: nothing read)
    CHECK(keys.got.empty() && m.value("\\_SB.EC0.HKEY.MPC") == 0);
    tp.on_notify(dev, 0x80);
    CHECK(keys.got.size() == 4 && keys.got[0].first == PK::kMicMute && keys.got[2].first == PK::kSleep);
    CHECK(m.value("\\_SB.EC0.HKEY.MPC") == 5);
    tp.shutdown();
    CHECK(m.value("\\_SB.EC0.HKEY.HKCV") == 0);
  }
  {
    Machine m(device("EC0", hkey));
    Keys keys;
    ThinkPadHotkeys tp(m.vm(), Keys::sink, &keys, true);                          // no video extensions: the brightness keys are ours
    CHECK(tp.initialize() && m.value("\\_SB.EC0.HKEY.MSUM") == 4 + 16 + 17 + 27);
    tp.on_notify(m.node("\\_SB.EC0.HKEY"), 0x80);
    CHECK(keys.got.size() == 6 && keys.got[2].first == K::kBrightnessUp);
  }
  {
    Machine m(device("HKEY", cat({name_def("_HID", str("IBM0068")), name_def("HKCV", num(0)), method("MHKC", 1, store(kArg0, path("HKCV"))),
                                  method("MHKP", 0, ret(num(0)))})));
    Keys keys;
    ThinkPadHotkeys tp(m.vm(), Keys::sink, &keys, false);
    CHECK(tp.initialize() && tp.available_mask() == ThinkPadHotkeys::kDefaultMask && tp.enabled_mask() == ThinkPadHotkeys::kDefaultMask);
  }
}

static void test_ideapad() {
  // VPCW(1, cmd) picks the register; VPCR(1) is the busy flag (busy once, then 0); VPCR(0) the data: VPC1 0x00, VPC2 0x01 (bit 8: mic mute).
  const Bytes vpc = device("VPC0", cat({name_def("_HID", str("VPC2004")), name_def("VCMD", num(0)), name_def("BUSY", num(0)), name_def("V2", num(1)),
                                         method("_CFG", 0, ret(num(0x1234))),
                                         method("VPCW", 2, iff(lequal(kArg0, num(1)), cat({store(kArg1, path("VCMD")), store(num(1), path("BUSY"))}))),
                                         method("VPCR", 1, cat({iff(lequal(kArg0, num(1)), cat({iff(lequal(path("BUSY"), num(1)), cat({store(num(0), path("BUSY")), ret(num(1))})), ret(num(0))})),
                                                                iff(lequal(path("VCMD"), num(0x1A)), ret(path("V2"))), ret(num(0))}))}));
  Machine m(vpc);
  Keys keys;
  static uint32_t waited;
  waited = 0;
  IdeaPadHotkeys ideapad(m.vm(), Keys::sink, &keys, [](uint32_t us) { waited += us; });
  CHECK(ideapad.initialize());
  ideapad.on_notify(m.node("\\_SB.VPC0"), 0x80);
  CHECK(keys.tap(PK::kMicMute) && waited == 2 * 200);
  uint64_t data = 0;
  CHECK(ideapad.read_ec(0x10, &data) && data == 0);

  Machine stuck(device("VPC0", cat({name_def("_HID", str("VPC2004")), method("_CFG", 0, ret(num(1))), method("VPCW", 2, ret(num(0))), method("VPCR", 1, ret(num(1)))})));
  IdeaPadHotkeys slow(stuck.vm(), Keys::sink, &keys, nullptr);
  CHECK(slow.initialize() && !slow.read_ec(0x10, &data));                          // (the controller never answers: 200 ms, then a failure)

  Machine nocfg(device("VPC0", cat({name_def("_HID", str("VPC2004")), method("VPCW", 2, ret(num(0))), method("VPCR", 1, ret(num(0)))})));
  IdeaPadHotkeys absent(nocfg.vm(), Keys::sink, &keys, nullptr);
  CHECK(!absent.initialize());
}

// --- ASUS

static void test_asus() {
  CHECK(asus_wmi_key(0x2F) == K::kBrightnessUp && asus_wmi_key(0x2E) == K::kBrightnessDown && asus_wmi_key(0x30) == K::kVolumeUp && asus_wmi_key(0x32) == K::kMute &&
        asus_wmi_key(0x45) == K::kMediaPlayPause && asus_wmi_key(0x7C) == PK::kMicMute && asus_wmi_key(0x6B) == 0 && asus_wmi_key(0x11) == 0);
  const Bytes wdg = cat({wdg_entry(wmi_guid("0B3CBB35-E3C2-45ED-91C2-4C5A6D195D1C"), 0xFF, 0, 1, 8), wdg_entry(wmi_guid("97845ED0-4E6D-11DE-8A39-0800200C9A66"), 'B', 'D', 1, 2)});
  // WMBD keeps the method id and the first argument; SPEC answers 0x00080009, INIT 0, the rest "unsupported". _WED returns AEVT.
  const Bytes wmbd = cat({create_dword(kArg2, 0, "IIA0"), create_dword(kArg2, 4, "IIA1"), store(kArg1, path("AMID")), store(path("IIA1"), path("AA1")), increment(path("ACNT")),
                          iff(lequal(kArg1, num(0x43455053)), ret(num(0x00080009))), iff(lequal(kArg1, num(0x54494E49)), ret(num(0))), ret(num(0xFFFFFFFE))});
  Machine m(device("ATKD", cat({name_def("_HID", str("PNP0C14")), name_def("_UID", str("ATK")), name_def("_WDG", buffer_obj(wdg)), name_def("AMID", num(0)), name_def("AA1", num(0)),
                                name_def("ACNT", num(0)), name_def("AEVT", num(0x1007C)), method("WMBD", 3, wmbd), method("_WED", 1, ret(path("AEVT")))})));
  AcpiWmi wmi(m.vm());
  CHECK(wmi.scan() == 2);
  Keys keys;
  AsusWmiHotkeys asus(wmi, Keys::sink, &keys, false);
  CHECK(asus.initialize() && asus.spec() == 0x00080009 && asus.functions() == 0);
  CHECK(m.value("\\_SB.ATKD.ACNT") == 3 && m.value("\\_SB.ATKD.AMID") == 0x4E554653);   // (INIT, SPEC(0, 9), SFUN)
  Node* dev = m.node("\\_SB.ATKD");
  asus.on_notify(dev, 0xFF);
  CHECK(keys.tap(PK::kMicMute));                                                   // (0x1007C & 0xFFFF)
  keys.got.clear();
  asus.on_notify(dev, 0xFE);
  CHECK(keys.got.empty());
  uint32_t r = 0;
  CHECK(!asus.evaluate(0x53545344, 0x00120057, 0, 0, &r));                         // (unsupported)
}

static void test_asus_brightness() {
  const Bytes wdg = wdg_entry(wmi_guid("0B3CBB35-E3C2-45ED-91C2-4C5A6D195D1C"), 0xD2, 0, 1, 8);
  Machine m(device("ATKD", cat({name_def("_HID", str("PNP0C14")), name_def("_WDG", buffer_obj(wdg)), method("_WED", 1, ret(num(0x2F)))})));
  AcpiWmi wmi(m.vm());
  (void)wmi.scan();
  Keys keys;
  AsusWmiHotkeys with(wmi, Keys::sink, &keys, true), without(wmi, Keys::sink, &keys, false);
  CHECK(with.initialize() && without.initialize());                               // (no management block: still the events)
  without.on_notify(m.node("\\_SB.ATKD"), 0xD2);
  CHECK(keys.got.empty());
  with.on_notify(m.node("\\_SB.ATKD"), 0xD2);
  CHECK(keys.tap(K::kBrightnessUp));
}

// --- All of them, and the keyboard they feed

static void test_laptop_hotkeys() {
  const Bytes thinkpad = device("HKEY", cat({name_def("_HID", str("LEN0268")), name_def("HKCV", num(0)), name_def("MPC", num(0)), method("MHKC", 1, store(kArg0, path("HKCV"))),
                                             method("MHKP", 0, cat({increment(path("MPC")), iff(lequal(path("MPC"), num(1)), ret(num(0x1004))), ret(num(0))}))}));
  Machine m(cat({thinkpad, intel_hid_device(0, false, 0), device("VBTN", cat({name_def("_HID", str("INT33D6")), method("VBDL", 0, ret(num(0)))}))}));
  struct Context {
    LaptopKeyboard keyboard;
    uint32_t sleeps = 0;
  } context;
  LaptopHotkeys hotkeys(m.vm(), [](void* c, uint8_t k, bool pressed) {
    Context* x = static_cast<Context*>(c);
    if (k == PK::kSleep) { x->sleeps += pressed; return; }
    (void)x->keyboard.post(k, pressed);
  }, &context, true, nullptr);
  CHECK(hotkeys.initialize() == (LaptopHotkeys::kThinkPad | LaptopHotkeys::kIntelHid | LaptopHotkeys::kIntelVirtualButtons));
  CHECK(strcmp(LaptopHotkeys::driver_name(LaptopHotkeys::kThinkPad), "ThinkPad HKEY") == 0);
  CHECK(m.value("\\_SB.HKEY.HKCV") == 1);
  CHECK(m.events.add_listener(&hotkeys));
  hotkeys.on_notify(m.node("\\_SB.HKEY"), 0x80);
  CHECK(context.sleeps == 1);
  hotkeys.on_notify(m.node("\\_SB.VBTN"), 0xC4);
  hotkeys.on_notify(m.node("\\_SB.VBTN"), 0xC2);                                  // (Windows key down ...)
  KeyEvent e;
  CHECK(context.keyboard.poll(&e) && e.usage == K::kVolumeUp && e.pressed);
  CHECK(context.keyboard.poll(&e) && e.usage == K::kVolumeUp && !e.pressed);
  CHECK(context.keyboard.poll(&e) && e.usage == K::kLeftGui && e.pressed);
  CHECK(context.keyboard.modifiers() == modifier::kLeftGui);
  CHECK(!context.keyboard.poll(&e));
  context.keyboard.release_all();                                                   // (... and the keyboard taken away: it is let go)
  CHECK(context.keyboard.poll(&e) && e.usage == K::kLeftGui && !e.pressed && context.keyboard.modifiers() == 0);
  for (uint32_t i = 0; i < LaptopKeyboard::kCapacity; ++i) CHECK(context.keyboard.post(K::kMute, i % 2 == 0));
  CHECK(!context.keyboard.post(K::kMute, true));                                   // (full)
  uint32_t n = 0;
  while (context.keyboard.poll(&e)) ++n;
  CHECK(n == LaptopKeyboard::kCapacity);
  hotkeys.shutdown();
  CHECK(m.value("\\_SB.HKEY.HKCV") == 0 && m.value("\\_SB.HIDD.HDSV") == 0 && hotkeys.drivers() == 0);

  Machine empty(device("DEV0", name_def("_HID", str("PNP0C0A"))));
  LaptopHotkeys nothing(empty.vm(), nullptr, nullptr, true, nullptr);
  CHECK(nothing.initialize() == 0);
}

// --- Battery charge limits

static Bytes band(const Bytes& a, const Bytes& c) { return cat({b({0x7B}), a, c, b({0x00})}); }
static Bytes bor(const Bytes& a, const Bytes& c) { return cat({b({0x7D}), a, c, b({0x00})}); }

// HKEY with BCTG / BCSG (supported, individually addressed when `individual`) and BCCS / BCSS that keep the low byte; LCSS keeps the last
// BCSS argument, NCSS counts the BCSS calls. With `lazy` BCSS never takes the value (a firmware that does not).
static Bytes thinkpad_battery(bool individual, bool lazy, uint32_t stop_flags = 0x100) {
  return device("HKEY", cat({name_def("_HID", str("LEN0068")), name_def("STRT", num(90)), name_def("STOP", num(0)), name_def("LCSS", num(0)), name_def("NCSS", num(0)),
                             method("BCTG", 1, ret(bor(path("STRT"), num(individual ? 0x300 : 0x100)))),
                             method("BCSG", 1, ret(bor(path("STOP"), num(stop_flags)))),
                             method("BCCS", 1, cat({store(band(kArg0, num(0xFF)), path("STRT")), ret(num(0))})),
                             method("BCSS", 1, cat({store(kArg0, path("LCSS")), increment(path("NCSS")), lazy ? Bytes() : store(band(kArg0, num(0xFF)), path("STOP")), ret(num(0))}))}));
}

static void test_thinkpad_charge_limit() {
  static uint32_t delays;
  delays = 0;
  {
    Machine m(thinkpad_battery(true, false));
    ThinkPadChargeLimit tp(m.vm(), [](uint32_t) { ++delays; });
    CHECK(tp.initialize() && tp.battery_count() == 2 && tp.takes_percent());
    Optional<ChargeLimitState> s = tp.state();
    CHECK(s && !s->limited && s->stop_percent && *s->stop_percent == 100);       // (0: the default, 100 %)
    CHECK(tp.start_threshold(1) && *tp.start_threshold(1) == 90);
    CHECK(tp.set_limit(80));
    CHECK(m.value("\\_SB.HKEY.STOP") == 80 && m.value("\\_SB.HKEY.STRT") == 0);  // (the start threshold, 90, would have been above the stop)
    CHECK(m.value("\\_SB.HKEY.LCSS") == ((2u << 8) | 80) && m.value("\\_SB.HKEY.NCSS") == 2);   // (both batteries, the id in bits 8-9)
    s = tp.state();
    CHECK(s && s->limited && *s->stop_percent == 80 && delays == 0);
    CHECK(tp.set_limit(100) && m.value("\\_SB.HKEY.STOP") == 0);                 // (100 is written as 0)
    CHECK(!tp.set_limit(19) && !tp.set_limit(101) && m.value("\\_SB.HKEY.NCSS") == 4);
  }
  {
    Machine m(thinkpad_battery(false, true));                                    // one battery; a firmware that does not take the value
    ThinkPadChargeLimit tp(m.vm(), [](uint32_t) { ++delays; });
    CHECK(tp.initialize() && tp.battery_count() == 1);
    CHECK(!tp.set_limit(60) && delays == 1);                                     // (read back, again after 500 ms, then refused)
  }
  {
    Machine m(thinkpad_battery(false, false, 0x80000000));                       // BCSG flags an error
    ThinkPadChargeLimit tp(m.vm(), nullptr);
    CHECK(!tp.initialize());
  }
  {
    Machine m(thinkpad_battery(false, false, 0));                                // no "supported" bit
    ThinkPadChargeLimit tp(m.vm(), nullptr);
    CHECK(!tp.initialize());
  }
}

static void test_ideapad_charge_limit() {
  // GBMD returns MODE (bit 17 rapid charge supported, bit 2 rapid on, bit 5 conservation on); SBMC changes it and logs each argument as a
  // hex digit in LOG.
  const Bytes sbmc = cat({store(add(multiply(path("LOG"), num(16), b({0x00})), kArg0, b({0x00})), path("LOG")),
                          iff(lequal(kArg0, num(8)), store(band(path("MODE"), num(0xFFFFFFFB)), path("MODE"))),
                          iff(lequal(kArg0, num(7)), store(bor(path("MODE"), num(0x4)), path("MODE"))),
                          iff(lequal(kArg0, num(3)), store(bor(path("MODE"), num(0x20)), path("MODE"))),
                          iff(lequal(kArg0, num(5)), store(band(path("MODE"), num(0xFFFFFFDF)), path("MODE")))});
  Machine m(device("VPC0", cat({name_def("_HID", str("VPC2004")), name_def("MODE", num(0x20004)), name_def("LOG", num(0)),
                                method("GBMD", 0, ret(path("MODE"))), method("SBMC", 1, sbmc)})));
  IdeaPadChargeLimit ideapad(m.vm());
  CHECK(ideapad.initialize() && ideapad.rapid_charge_supported() && !ideapad.takes_percent());
  Optional<ChargeLimitState> s = ideapad.state();
  CHECK(s && !s->limited && !s->stop_percent);
  CHECK(ideapad.set_limit(80));
  CHECK(m.value("\\_SB.VPC0.MODE") == 0x20020 && m.value("\\_SB.VPC0.LOG") == 0x83);   // (rapid charge off, then conservation on)
  s = ideapad.state();
  CHECK(s && s->limited);
  CHECK(ideapad.set_limit(100) && m.value("\\_SB.VPC0.MODE") == 0x20000 && m.value("\\_SB.VPC0.LOG") == 0x835);
  CHECK(!ideapad.set_limit(5));

  Machine plain(device("VPC0", cat({name_def("_HID", str("VPC2004")), name_def("MODE", num(0)), name_def("LOG", num(0)), method("GBMD", 0, ret(path("MODE"))), method("SBMC", 1, sbmc)})));
  IdeaPadChargeLimit older(plain.vm());
  CHECK(older.initialize() && !older.rapid_charge_supported());
  CHECK(older.set_limit(50) && plain.value("\\_SB.VPC0.LOG") == 0x3);              // (no rapid charge: only conservation on)

  Machine none(device("VPC0", cat({name_def("_HID", str("VPC2004")), method("GBMD", 0, ret(num(0)))})));
  IdeaPadChargeLimit absent(none.vm());
  CHECK(!absent.initialize());                                                     // (no SBMC)
}

// An ASUS WMI device whose WMBD answers the status method `status_method` for RSOC with `status`, and DEVS by keeping the value in RSOC.
static Bytes asus_battery(const char* uid, uint32_t status_method, uint32_t status) {
  const Bytes wdg = wdg_entry(wmi_guid("97845ED0-4E6D-11DE-8A39-0800200C9A66"), 'B', 'D', 1, 2);
  const Bytes wmbd = cat({create_dword(kArg2, 0, "IIA0"), create_dword(kArg2, 4, "IIA1"),
                          iff(lequal(kArg1, num(status_method)), iff(lequal(path("IIA0"), num(0x00120057)), ret(num(status)))),
                          iff(lequal(kArg1, num(0x53564544)), iff(lequal(path("IIA0"), num(0x00120057)), cat({store(path("IIA1"), path("RSOC")), ret(num(1))}))),
                          ret(num(0xFFFFFFFE))});
  return device("ATKD", cat({name_def("_HID", str("PNP0C14")), name_def("_UID", str(uid)), name_def("_WDG", buffer_obj(wdg)), name_def("RSOC", num(0)), method("WMBD", 3, wmbd)}));
}

static void test_asus_charge_limit() {
  {
    Machine m(asus_battery("ATK", 0x53545344, 0x00010000));
    AcpiWmi wmi(m.vm());
    (void)wmi.scan();
    AsusChargeLimit asus(wmi);
    CHECK(asus.initialize() && asus.status_method() == 0x53545344);
    CHECK(!asus.state());                                                          // (the firmware cannot be asked)
    CHECK(asus.set_limit(60) && m.value("\\_SB.ATKD.RSOC") == 60);
    Optional<ChargeLimitState> s = asus.state();
    CHECK(s && s->limited && *s->stop_percent == 60);
    CHECK(asus.set_limit(100) && m.value("\\_SB.ATKD.RSOC") == 100 && !asus.state()->limited);
    CHECK(!asus.set_limit(101) && !asus.set_limit(0));
  }
  {
    Machine m(asus_battery("ASUSWMI", 0x53544344, 0x00010001));                    // ("ASUSWMI": DCTS)
    AcpiWmi wmi(m.vm());
    (void)wmi.scan();
    AsusChargeLimit asus(wmi);
    CHECK(asus.initialize() && asus.status_method() == 0x53544344 && asus.set_limit(80));
  }
  for (uint32_t status : {0x00000000u, 0x00000001u, 0xFFFFFFFFu}) {                // (no presence bit; ~0 means no device)
    Machine m(asus_battery("ATK", 0x53545344, status));
    AcpiWmi wmi(m.vm());
    (void)wmi.scan();
    AsusChargeLimit asus(wmi);
    CHECK(!asus.initialize());
  }
}

static void test_laptop_charge_limit() {
  Machine m(thinkpad_battery(false, false));
  LaptopChargeLimit limits(m.vm(), nullptr);
  ILaptopChargeLimit* control = limits.initialize();
  CHECK(control && strcmp(control->name(), "ThinkPad") == 0 && control->set_limit(75) && m.value("\\_SB.HKEY.STOP") == 75);

  Machine asus(asus_battery("ATK", 0x53545344, 0x00010000));
  LaptopChargeLimit asus_limits(asus.vm(), nullptr);
  CHECK(asus_limits.initialize() && strcmp(asus_limits.control()->name(), "ASUS") == 0);

  Machine none(device("DEV0", name_def("_HID", str("PNP0C0A"))));
  LaptopChargeLimit nothing(none.vm(), nullptr);
  CHECK(!nothing.initialize() && !nothing.control());
}

// The desktop's battery: the charge from the reader, the limit from the firmware, and the store keeps what the firmware took.
struct MemoryStore final : IChargeLimitStore {
  Optional<uint8_t> kept;
  int stores = 0;
  Optional<uint8_t> load() override { return kept; }
  bool store(uint8_t percent) override { ++stores; kept = percent; return true; }
};

static void test_system_battery() {
  MemoryStore store;
  SystemBattery none(store);
  CHECK(!none.status().present && !none.charge_limit().available && !none.set_charge_limit(80) && !none.restore());

  Machine m(thinkpad_battery(false, false));
  ThinkPadChargeLimit tp(m.vm(), nullptr);
  CHECK(tp.initialize());
  SystemBattery battery(store);
  static desktop::TaskBattery reading;
  reading.present = true;
  reading.percent = 64;
  reading.state = desktop::ChargeState::Discharging;
  battery.set_status_reader([](void*) { return reading; }, nullptr);
  battery.set_control(&tp);
  CHECK(battery.status().present && battery.status().percent == 64);
  desktop::BatteryChargeLimit l = battery.charge_limit();
  CHECK(l.available && l.takes_percent && l.known && !l.limited && l.percent == 100 && l.minimum == 20 && strcmp(l.source, "ThinkPad") == 0);
  CHECK(!battery.restore());                                                  // (nothing kept yet)
  CHECK(battery.set_charge_limit(70) && m.value("\\_SB.HKEY.STOP") == 70 && store.kept && *store.kept == 70);
  l = battery.charge_limit();
  CHECK(l.known && l.limited && l.percent == 70);
  CHECK(!battery.set_charge_limit(10) && !battery.set_charge_limit(101) && store.stores == 1);
  // A firmware that forgot it (a power cycle): restore() gives it back.
  CHECK(battery.set_charge_limit(100) && m.value("\\_SB.HKEY.STOP") == 0 && *store.kept == 100);
  store.kept = static_cast<uint8_t>(60);
  CHECK(battery.restore() && m.value("\\_SB.HKEY.STOP") == 60);

  // A firmware that cannot be asked (ASUS): the last value set is what it reports.
  Machine asus(asus_battery("ATK", 0x53545344, 0x00010000));
  AcpiWmi wmi(asus.vm());
  (void)wmi.scan();
  AsusChargeLimit asus_limit(wmi);
  CHECK(asus_limit.initialize());
  SystemBattery asus_battery(store);
  asus_battery.set_control(&asus_limit);
  CHECK(!asus_battery.charge_limit().known);
  CHECK(asus_battery.set_charge_limit(55) && asus_battery.charge_limit().known && asus_battery.charge_limit().percent == 55);

  // A firmware that refuses: nothing is kept.
  Machine lazy(thinkpad_battery(false, true));
  ThinkPadChargeLimit lazy_tp(lazy.vm(), nullptr);
  CHECK(lazy_tp.initialize());
  SystemBattery refused(store);
  refused.set_control(&lazy_tp);
  const int before = store.stores;
  CHECK(!refused.set_charge_limit(70) && store.stores == before);
}

int main() {
  test_wmi_parse();
  test_dell();
  test_intel_hid();
  test_intel_vbtn();
  test_hp();
  test_thinkpad();
  test_ideapad();
  test_asus();
  test_asus_brightness();
  test_laptop_hotkeys();
  test_thinkpad_charge_limit();
  test_ideapad_charge_limit();
  test_asus_charge_limit();
  test_laptop_charge_limit();
  test_system_battery();
  if (g_failed) {
    printf("LaptopHotkeysTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("LaptopHotkeysTest: all passed\n");
  return 0;
}
