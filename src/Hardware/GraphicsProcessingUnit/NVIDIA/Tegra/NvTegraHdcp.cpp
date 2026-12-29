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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdcp.hpp"
#include "Crypto/Crypto.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using driver::ResourceStatus;
using namespace hdcp_reg;

// The receiver's HDCP port on DDC (12.13: 0x74 in the 8-bit form) and its registers (HDCP 1.4; the document names Bksv, Ri', Aksv, Ainfo, An, V',
// BCAPS, BSTATUS and the KSV FIFO with these offsets).
constexpr uint8_t kDdcAddress = 0x74 >> 1;
constexpr uint32_t kRxBksv = 0x00, kRxRi = 0x08, kRxAksv = 0x10, kRxAinfo = 0x15, kRxAn = 0x18, kRxVprime = 0x20, kRxBcaps = 0x40, kRxBstatus = 0x41,
                   kRxKsvFifo = 0x43;
// BCAPS bits (HDCP 1.4 2.6): REPEATER (the document's bit 6), READY (the KSV list is ready), 1.1_FEATURES; Ainfo ENABLE_1.1_FEATURES.
constexpr uint8_t kBcapsRepeater = 0x40, kBcapsReady = 0x20, kBcapsHdcp11 = 0x02, kAinfoHdcp11 = 0x02;
// BSTATUS / Binfo (HDCP 1.4 2.6, the document's DP Binfo bits 7 and 11): DEVICE_COUNT 6:0, MAX_DEVS_EXCEEDED, DEPTH 10:8, MAX_CASCADE_EXCEEDED.
constexpr uint16_t kBstatusCount = 0x7f, kBstatusDevsExceeded = 0x80, kBstatusCascadeExceeded = 0x800;

// DisplayPort HDCP 1.3 DPCD addresses (12.13).
constexpr uint32_t kDpBksv = 0x68000, kDpR0 = 0x68005, kDpAksv = 0x68007, kDpAn = 0x6800c, kDpBcaps = 0x68028, kDpBstatus = 0x68029;
constexpr uint8_t kDpBcapsCapable = 0x01, kDpBcapsRepeater = 0x02;
constexpr uint8_t kDpBstatusLinkFailure = 0x04, kDpBstatusReauth = 0x08;

// CMODE (12.13): READ_S 1, READ_M 2 in bits 1:0; TMDS0_LINK0 bit 4.
constexpr uint32_t kCmodeReadS = 1, kCmodeReadM = 2, kCmodeTmds0Link0 = 1u << 4;
constexpr uint32_t kSprimeStatusCs = 1u << 6;   // SPRIME_MSB
constexpr uint32_t kLoadHdcpKey = 1u << 8;      // KEY_HDCP_KEY_TRIG
constexpr uint32_t kKeyDebugBusy = 1u << 0;     // KEY_DEBUG0 bit 0 (key load step 4)

// The timing of 12.13.
constexpr uint32_t kCtrlPolls = 13, kCtrlPollUs = 10;
constexpr uint64_t kKeySettleUs = 20'000, kAnSettleUs = 25'000, kR0SettleUs = 100'000, kPrimeSettleUs = 50'000;
constexpr uint32_t kR0Tries = 3;
constexpr uint64_t kRepeaterPollUs = 100'000;

constexpr uint64_t kKsvMask = (uint64_t{1} << 40) - 1;

uint64_t join(uint32_t msb, uint32_t lsb) { return uint64_t{msb} << 32 | lsb; }

void put_le(uint64_t value, ByteView out) {
  for (uint8_t& b : out) {
    b = static_cast<uint8_t>(value);
    value >>= 8;
  }
}

// Clears key material so that the compiler cannot drop the stores as dead.
void wipe(ArrayView<uint32_t> words) {
  for (uint32_t& w : words) __atomic_store_n(&w, 0u, __ATOMIC_RELAXED);
}

}  // namespace

// --- KFUSE

bool NvTegraKfuse::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.registers || !config.time) [[unlikely]] return false;
  if (config.registers->length() < uint64_t{kfuse_reg::CG1} + 4) [[unlikely]] return false;
  config_ = config;
  initialized_ = true;
  return true;
}

// 12.13: the clock on; PD = 0; 2 us; KEYADDR = AUTOINC; STATE.DONE every 10 ms, 50 times at most; CRCPASS; 144 words of KEYS; PD = 1.
int NvTegraKfuse::read_keys(ArrayView<uint32_t> out) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (out.size() != kKfuseKeyWords) [[unlikely]] return E::kEinval;
  driver::IRegisterSpace& r = *config_.registers;
  driver::IResourceControl* resources = config_.resources;
  if (resources) {
    const ResourceStatus s = resources->clock_enable(*config_.device, "kfuse");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] return s == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
  }
  r.write32(kfuse_reg::PD, 0);
  config_.time->delay_us(2);
  r.write32(kfuse_reg::KEYADDR, kfuse_reg::KEYADDR_AUTOINC);
  uint32_t state = 0;
  bool done = false;
  for (uint32_t i = 0; i < 50 && !done; ++i) {
    if (i != 0) config_.time->delay_us(10'000);
    state = r.read32(kfuse_reg::STATE);
    done = (state & kfuse_reg::STATE_DONE) != 0;
  }
  int result = 0;
  if (!done) [[unlikely]] {
    result = E::kEtimedout;
  } else if (!(state & kfuse_reg::STATE_CRCPASS)) [[unlikely]] {
    result = E::kEio;
  } else {
    for (uint32_t& word : out) word = r.read32(kfuse_reg::KEYS);
    ++reads_;
  }
  r.write32(kfuse_reg::PD, kfuse_reg::PD_POWERED_DOWN);
  if (resources) (void)resources->clock_disable(*config_.device, "kfuse");
  if (result != 0) wipe(out);
  return result;
}

// --- tables and helpers

const NvTegraHdcpWords& hdcp_words(NvTegraHdcpPort port) {
  switch (port) {
    case NvTegraHdcpPort::HdmiBlock: return kHdmiWords;
    case NvTegraHdcpPort::SorTmds: return kSorTmdsWords;
    case NvTegraHdcpPort::SorDp: return kSorDpWords;
  }
  return kHdmiWords;
}

const NvTegraHdcpWords& hdcp_key_words(NvTegraHdcpPort port) { return port == NvTegraHdcpPort::HdmiBlock ? kHdmiWords : kSorTmdsWords; }

bool hdcp_ksv_valid(uint64_t ksv) {
  // A population count without a library call (the kernel may be built without the CPU's count instruction).
  uint64_t x = ksv & kKsvMask;
  x = x - ((x >> 1) & 0x5555555555555555ull);
  x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
  x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
  const uint64_t count = (x * 0x0101010101010101ull) >> 56;
  return (ksv >> 40) == 0 && count == 20;
}

uint64_t hdcp_ksv_from_bytes(ConstByteView bytes) {
  uint64_t ksv = 0;
  const uint64_t n = bytes.size() < kHdcpKsvBytes ? bytes.size() : kHdcpKsvBytes;
  for (uint64_t i = n; i-- > 0;) ksv = ksv << 8 | bytes[i];
  return ksv;
}

bool hdcp_vprime_matches(ConstByteView ksv_list, uint16_t bstatus, uint64_t m0, ConstByteView vprime) {
  if (vprime.size() != 20 || ksv_list.size() % kHdcpKsvBytes != 0) [[unlikely]] return false;
  crypto::Hasher sha(crypto::HashKind::Sha1);
  sha.update(ksv_list);
  const uint8_t status[2] = {static_cast<uint8_t>(bstatus), static_cast<uint8_t>(bstatus >> 8)};
  sha.update(ConstByteView(status, 2));
  uint8_t m[8];
  put_le(m0, ByteView(m, 8));
  sha.update(ConstByteView(m, 8));
  uint8_t digest[20];
  sha.finish(digest);
  // H0..H4 are big-endian words in the digest; V' sends each word least significant byte first.
  uint8_t expected[20];
  for (uint32_t word = 0; word < 5; ++word) {
    for (uint32_t byte = 0; byte < 4; ++byte) expected[word * 4 + byte] = digest[word * 4 + 3 - byte];
  }
  return crypto::equal_constant_time(expected, vprime.data(), 20);
}

// --- the transmitter

// --- links

bool NvTegraHdmiHdcpLink::hdcp_capable() const { return hdmi_.initialized(); }

bool NvTegraHdmiHdcpLink::link_enabled() const { return hdmi_.enabled(); }

// 5.5: among the SORs the host drives, HDCP is on Tegra210 "sor1" only; nvdisplay leaves it to the TSEC firmware (12.13).
bool NvTegraSorHdcpLink::hdcp_capable() const { return sor_.initialized() && sor_.chip().hdcp && !sor_.chip().nvdisplay; }

bool NvTegraSorHdcpLink::link_enabled() const { return sor_.enabled(); }

NvTegraHdcpPort NvTegraSorHdcpLink::hdcp_port() const { return sor_.hdmi() ? NvTegraHdcpPort::SorTmds : NvTegraHdcpPort::SorDp; }

bool NvTegraHdcp::initialize(const Config& config) {
  if (initialized_ || !config.registers || !config.time || !config.kfuse || !config.link) [[unlikely]] return false;
  if (!config.link->hdcp_capable()) [[unlikely]] return false;
  const bool block = config.link->hdcp_port() == NvTegraHdcpPort::HdmiBlock;
  if (block ? !config.ddc : !config.ddc && !config.aux) [[unlikely]] return false;
  const uint32_t highest = block ? kHdmiWords.key_skey_index : kSorTmdsWords.key_skey_index;
  if (config.registers->length() < (uint64_t{highest} + 1) * 4) [[unlikely]] return false;
  config_ = config;
  initialized_ = true;
  (void)status_.assign("off");
  return true;
}

uint32_t NvTegraHdcp::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraHdcp::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

// 12.13: CTRL is polled 13 times, 10-15 us apart, for any of `bits`.
bool NvTegraHdcp::wait_ctrl(uint32_t bits, uint32_t* last) {
  const uint32_t ctrl = hdcp_words(port_).ctrl;
  for (uint32_t i = 0; i < kCtrlPolls; ++i) {
    if (i != 0) config_.time->delay_us(kCtrlPollUs);
    const uint32_t value = read(ctrl);
    if (last) *last = value;
    if (value & bits) return true;
  }
  return false;
}

int NvTegraHdcp::fail(const char* step, int error) {
  status_.clear();
  (void)status_.append("hdcp: ");
  (void)status_.append(step);
  return error;
}

bool NvTegraHdcp::rx_read(uint32_t offset, ByteView out) {
  if (port_ == NvTegraHdcpPort::SorDp) return config_.aux && config_.aux->dpcd_read(offset, out);
  if (!config_.ddc) [[unlikely]] return false;
  uint8_t start = static_cast<uint8_t>(offset);
  II2cBus::Message messages[2];
  messages[0].address = kDdcAddress;
  messages[0].data = ByteView(&start, 1);
  messages[1].address = kDdcAddress;
  messages[1].read = true;
  messages[1].data = out;
  return config_.ddc->transfer(ArrayView<II2cBus::Message>(messages, 2));
}

bool NvTegraHdcp::rx_write(uint32_t offset, ConstByteView data) {
  if (port_ == NvTegraHdcpPort::SorDp) return config_.aux && config_.aux->dpcd_write(offset, data);
  if (!config_.ddc || data.size() > 8) [[unlikely]] return false;
  uint8_t bytes[9] = {static_cast<uint8_t>(offset)};
  if (!ByteView(bytes + 1, 8).copy_from(data)) [[unlikely]] return false;
  II2cBus::Message message;
  message.address = kDdcAddress;
  message.data = ByteView(bytes, 1 + data.size());
  return config_.ddc->transfer(ArrayView<II2cBus::Message>(&message, 1));
}

// 12.13 key load, steps 1-5, from the KFUSE words.
int NvTegraHdcp::load_keys() {
  uint32_t keys[kKfuseKeyWords];
  const int error = config_.kfuse->read_keys(ArrayView<uint32_t>(keys));
  if (error != 0) [[unlikely]] return fail("KFUSE read failed", error);
  const NvTegraHdcpWords& k = hdcp_key_words(port_);
  driver::IRegisterSpace& r = *config_.registers;
  driver::ITimeSource& time = *config_.time;
  int result = 0;
  write(k.key_ctrl, KEY_CTRL_LOCAL_KEYS);
  write(k.key_ctrl, KEY_CTRL_PKEY_RELOAD_TRIGGER | KEY_CTRL_LOCAL_KEYS);
  if (!r.poll32(uint64_t{k.key_ctrl} * 4, KEY_CTRL_PKEY_LOADED, KEY_CTRL_PKEY_LOADED, time, 100, 1)) [[unlikely]] {
    result = fail("PKEY_LOADED did not come", E::kEtimedout);
  }
  if (result == 0) {
    write(k.key_skey_index, 0);
    if (!r.poll32(uint64_t{k.key_debug0} * 4, kKeyDebugBusy, 0, time, 5'000, 1'000)) [[unlikely]] result = fail("key logic busy", E::kEtimedout);
  }
  for (uint32_t group = 0; result == 0 && group < kKfuseKeyWords / 4; ++group) {
    write(k.key_hdcp_key_0, keys[group * 4 + 0]);
    write(k.key_hdcp_key_1, keys[group * 4 + 1]);
    write(k.key_hdcp_key_2, keys[group * 4 + 2]);
    write(k.key_hdcp_key_3, keys[group * 4 + 3]);
    write(k.key_hdcp_key_trig, kLoadHdcpKey);
    write(k.key_ctrl, KEY_CTRL_LOCAL_KEYS | KEY_CTRL_WRITE16 | (group != 0 ? KEY_CTRL_AUTOINC : 0));
    if (!r.poll32(uint64_t{k.key_ctrl} * 4, KEY_CTRL_WRITE16, 0, time, 100, 1)) [[unlikely]] result = fail("key write did not finish", E::kEtimedout);
  }
  wipe(ArrayView<uint32_t>(keys));
  return result;
}

void NvTegraHdcp::write_bksv(uint64_t ksv, bool repeater) {
  const NvTegraHdcpWords& w = hdcp_words(port_);
  write(w.bksv_lsb, static_cast<uint32_t>(ksv));
  write(w.bksv_msb, static_cast<uint32_t>((ksv & kKsvMask) >> 32) | (repeater ? 1u << 31 : 0));
}

// 12.13 steps 3 and 4: RUN, An and Aksv.
int NvTegraHdcp::start_cipher() {
  const NvTegraHdcpWords& w = hdcp_words(port_);
  write(w.ctrl, read(w.ctrl) | CTRL_RUN);
  uint32_t ctrl = 0;
  if (!wait_ctrl(CTRL_AN_VALID | CTRL_SROM_ERR, &ctrl)) [[unlikely]] return fail("An did not become valid", E::kEtimedout);
  if (ctrl & CTRL_SROM_ERR) [[unlikely]] return fail("the keys did not load (SROM_ERR)", E::kEio);
  config_.time->delay_us(kAnSettleUs);
  aksv_ = join(read(w.aksv_msb), read(w.aksv_lsb)) & kKsvMask;
  an_ = join(read(w.an_msb), read(w.an_lsb));
  if (!hdcp_ksv_valid(aksv_)) [[unlikely]] return fail("Aksv is not a valid KSV", E::kEio);
  return 0;
}

bool NvTegraHdcp::revoked(uint64_t ksv) const {
  bool found = false;
  for (uint32_t i = 0; i < revoked_count_; ++i) found |= revoked_[i] == ksv;
  return found;
}

// 12.13 step 7 (and the DP step 5, and the re-check of step 10): the transmitter's Ri against the receiver's, three tries; 0 never matches.
bool NvTegraHdcp::check_r0(bool dp) {
  const uint32_t ri_word = hdcp_words(port_).ri;
  for (uint32_t attempt = 0; attempt < kR0Tries; ++attempt) {
    uint8_t rx[2] = {};
    if (!rx_read(dp ? kDpR0 : kRxRi, ByteView(rx, 2))) continue;
    const uint32_t receiver = uint32_t{rx[0]} | uint32_t{rx[1]} << 8;
    const uint32_t transmitter = read(ri_word) & 0xffff;
    if (transmitter != 0 && transmitter == receiver) return true;
  }
  return false;
}

// M0 for the V' check (12.13 step 9): CMODE = TMDS0_LINK0 | READ_M; the Cksv write starts the computation; MPRIME_VALID; 50 ms; MPRIME.
bool NvTegraHdcp::read_m0(uint64_t* m0) {
  const NvTegraHdcpWords& w = hdcp_words(port_);
  write(w.cn_lsb, 0);
  write(w.cn_msb, 0);
  write(w.cmode, kCmodeTmds0Link0 | kCmodeReadM);
  write(w.cksv_lsb, 0);
  write(w.cksv_msb, 0);
  if (!wait_ctrl(CTRL_MPRIME_VALID, nullptr)) [[unlikely]] return false;
  config_.time->delay_us(kPrimeSettleUs);
  *m0 = join(read(w.mprime_msb), read(w.mprime_lsb));
  return true;
}

// 12.13 step 9: the repeater's KSV list and V'.
int NvTegraHdcp::verify_repeater() {
  driver::ITimeSource& time = *config_.time;
  const uint64_t start = time.now_us();
  bool ready = false;
  for (;;) {
    uint8_t bcaps = 0;
    if (rx_read(kRxBcaps, ByteView(&bcaps, 1)) && (bcaps & kBcapsReady)) {
      ready = true;
      break;
    }
    if (time.now_us() - start >= kHdcpRepeaterReadyUs) break;
    time.delay_us(kRepeaterPollUs);
  }
  if (!ready) [[unlikely]] return fail("the repeater's KSV list did not become ready", E::kEtimedout);
  uint8_t status[2] = {};
  if (!rx_read(kRxBstatus, ByteView(status, 2))) [[unlikely]] return fail("BSTATUS read failed", E::kEio);
  bstatus_ = static_cast<uint16_t>(status[0] | status[1] << 8);
  if (bstatus_ & (kBstatusDevsExceeded | kBstatusCascadeExceeded)) [[unlikely]] return fail("the repeater topology is too large", E::kEio);
  device_count_ = bstatus_ & kBstatusCount;
  depth_ = bstatus_ >> 8 & 0x7;
  const ByteView list(ksv_list_, uint64_t{device_count_} * kHdcpKsvBytes);
  if (device_count_ != 0 && !rx_read(kRxKsvFifo, list)) [[unlikely]] return fail("KSV FIFO read failed", E::kEio);
  for (uint32_t i = 0; i < device_count_; ++i) {
    const uint64_t ksv = hdcp_ksv_from_bytes(list.subview(uint64_t{i} * kHdcpKsvBytes, kHdcpKsvBytes));
    if (!hdcp_ksv_valid(ksv)) [[unlikely]] return fail("a downstream KSV is not a valid KSV", E::kEio);
    if (revoked(ksv)) [[unlikely]] return fail("a downstream KSV is revoked", E::kEperm);
  }
  uint8_t vprime[20] = {};
  if (!rx_read(kRxVprime, ByteView(vprime, 20))) [[unlikely]] return fail("V' read failed", E::kEio);
  uint64_t m0 = 0;
  if (!read_m0(&m0)) [[unlikely]] return fail("M0 did not become valid", E::kEtimedout);
  if (!hdcp_vprime_matches(list, bstatus_, m0, ConstByteView(vprime, 20))) [[unlikely]] return fail("V' does not match", E::kEio);
  return 0;
}

// 12.13 authentication over DDC, steps 1-9.
int NvTegraHdcp::authenticate_hdmi() {
  const NvTegraHdcpWords& w = hdcp_words(port_);
  driver::ITimeSource& time = *config_.time;
  // 1.
  uint8_t bcaps = 0;
  if (!rx_read(kRxBcaps, ByteView(&bcaps, 1))) [[unlikely]] return fail("the receiver does not answer on DDC", E::kEio);
  repeater_ = (bcaps & kBcapsRepeater) != 0;
  hdcp11_ = (bcaps & kBcapsHdcp11) != 0;
  write_bksv(0, repeater_);
  // 2-4.
  int error = load_keys();
  if (error != 0) [[unlikely]] return error;
  time.delay_us(kKeySettleUs);
  error = start_cipher();
  if (error != 0) [[unlikely]] return error;
  // 5.
  uint8_t bytes[8];
  if (hdcp11_) {
    const uint8_t ainfo = kAinfoHdcp11;
    if (!rx_write(kRxAinfo, ConstByteView(&ainfo, 1))) [[unlikely]] return fail("Ainfo write failed", E::kEio);
  }
  put_le(an_, ByteView(bytes, 8));
  if (!rx_write(kRxAn, ConstByteView(bytes, 8))) [[unlikely]] return fail("An write failed", E::kEio);
  put_le(aksv_, ByteView(bytes, kHdcpKsvBytes));
  if (!rx_write(kRxAksv, ConstByteView(bytes, kHdcpKsvBytes))) [[unlikely]] return fail("Aksv write failed", E::kEio);
  if (!rx_read(kRxBksv, ByteView(bytes, kHdcpKsvBytes))) [[unlikely]] return fail("Bksv read failed", E::kEio);
  bksv_ = hdcp_ksv_from_bytes(ConstByteView(bytes, kHdcpKsvBytes));
  if (!hdcp_ksv_valid(bksv_)) [[unlikely]] return fail("Bksv is not a valid KSV", E::kEio);
  if (revoked(bksv_)) [[unlikely]] return fail("Bksv is revoked", E::kEperm);
  // 6.
  write_bksv(bksv_, repeater_);
  if (!wait_ctrl(CTRL_R0_VALID, nullptr)) [[unlikely]] return fail("R0 did not become valid", E::kEtimedout);
  time.delay_us(kR0SettleUs);
  // 7, 8.
  if (!check_r0(false)) [[unlikely]] return fail("R0 does not match R0'", E::kEio);
  write(w.ctrl, read(w.ctrl) | CTRL_CRYPT_ENABLED | (hdcp11_ ? CTRL_ONEONE_ENABLED : 0));
  // 9.
  if (repeater_) return verify_repeater();
  return 0;
}

// 12.13 DisplayPort sequence, steps 1-6 (no repeater: see the header).
int NvTegraHdcp::authenticate_dp() {
  const NvTegraHdcpWords& w = hdcp_words(port_);
  driver::ITimeSource& time = *config_.time;
  uint8_t bcaps = 0;
  if (!rx_read(kDpBcaps, ByteView(&bcaps, 1))) [[unlikely]] return fail("Bcaps read failed", E::kEio);
  if (!(bcaps & kDpBcapsCapable)) [[unlikely]] return fail("the sink has no HDCP", E::kEopnotsupp);
  repeater_ = (bcaps & kDpBcapsRepeater) != 0;
  // A DP repeater's V' check needs M0, which the DP transmitter has no host register for (12.13: the DP column has no CMODE or MPRIME); the
  // downstream driver hands that check to the TSEC firmware. Refused rather than encrypting a link whose topology was never verified.
  if (repeater_) [[unlikely]] return fail("DisplayPort repeaters need the TSEC firmware", E::kEopnotsupp);
  write_bksv(0, false);
  int error = load_keys();
  if (error != 0) [[unlikely]] return error;
  time.delay_us(kKeySettleUs);
  error = start_cipher();
  if (error != 0) [[unlikely]] return error;
  uint8_t bytes[8];
  put_le(an_, ByteView(bytes, 8));
  if (!rx_write(kDpAn, ConstByteView(bytes, 8))) [[unlikely]] return fail("An write failed", E::kEio);
  put_le(aksv_, ByteView(bytes, kHdcpKsvBytes));
  if (!rx_write(kDpAksv, ConstByteView(bytes, kHdcpKsvBytes))) [[unlikely]] return fail("Aksv write failed", E::kEio);
  if (!rx_read(kDpBksv, ByteView(bytes, kHdcpKsvBytes))) [[unlikely]] return fail("Bksv read failed", E::kEio);
  bksv_ = hdcp_ksv_from_bytes(ConstByteView(bytes, kHdcpKsvBytes));
  if (!hdcp_ksv_valid(bksv_)) [[unlikely]] return fail("Bksv is not a valid KSV", E::kEio);
  if (revoked(bksv_)) [[unlikely]] return fail("Bksv is revoked", E::kEperm);
  write_bksv(bksv_, false);
  if (!wait_ctrl(CTRL_R0_VALID, nullptr)) [[unlikely]] return fail("R0 did not become valid", E::kEtimedout);
  time.delay_us(kR0SettleUs);   // R0' must not be read sooner after Aksv
  if (!check_r0(true)) [[unlikely]] return fail("R0 does not match R0'", E::kEio);
  write(w.ctrl, read(w.ctrl) | CTRL_CRYPT_ENABLED);
  time.delay_us(kR0SettleUs);
  uint8_t status = 0;
  if (!rx_read(kDpBstatus, ByteView(&status, 1))) [[unlikely]] return fail("Bstatus read failed", E::kEio);
  if (status & (kDpBstatusLinkFailure | kDpBstatusReauth)) [[unlikely]] return fail("the sink reports a link integrity failure", E::kEio);
  return 0;
}

void NvTegraHdcp::stop_cipher() { write(hdcp_words(port_).ctrl, 0); }

int NvTegraHdcp::authenticate() {
  port_ = config_.link->hdcp_port();
  repeater_ = hdcp11_ = false;
  aksv_ = bksv_ = an_ = 0;
  device_count_ = depth_ = 0;
  bstatus_ = 0;
  __atomic_fetch_add(&authentications_, 1, __ATOMIC_RELAXED);
  stop_cipher();
  const int error = port_ == NvTegraHdcpPort::SorDp ? authenticate_dp() : authenticate_hdmi();
  if (error != 0) [[unlikely]] {
    stop_cipher();
    set_state(NvTegraHdcpState::Failed);
    __atomic_fetch_add(&failures_, 1, __ATOMIC_RELAXED);
    retry_us_ = config_.time->now_us() + kHdcpRetryUs;
    return error;
  }
  set_state(NvTegraHdcpState::Authenticated);
  checked_us_ = config_.time->now_us();
  (void)status_.assign(repeater_ ? "encrypted (repeater)" : "encrypted");
  return 0;
}

int NvTegraHdcp::enable() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (!config_.link->link_enabled()) [[unlikely]] return fail("the output is not enabled", E::kEinval);
  requested_ = true;
  return authenticate();
}

void NvTegraHdcp::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return;
  requested_ = false;
  if (state() != NvTegraHdcpState::Off && config_.link->link_enabled()) stop_cipher();
  set_state(NvTegraHdcpState::Off);
  (void)status_.assign("off");
}

bool NvTegraHdcp::check_link() {
  if (port_ != NvTegraHdcpPort::SorDp) return check_r0(false);
  uint8_t status = 0;
  return rx_read(kDpBstatus, ByteView(&status, 1)) && !(status & (kDpBstatusLinkFailure | kDpBstatusReauth));
}

void NvTegraHdcp::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !requested_) return;
  if (!config_.link->link_enabled()) {
    // The output went away: nothing of the transmitter is powered; authenticate again once it is back.
    set_state(NvTegraHdcpState::Off);
    (void)status_.assign("waiting for the output");
    return;
  }
  const uint64_t now = config_.time->now_us();
  switch (state()) {
    case NvTegraHdcpState::Off:
      (void)authenticate();
      return;
    case NvTegraHdcpState::Failed:
      if (now >= retry_us_) (void)authenticate();
      return;
    case NvTegraHdcpState::Authenticated:
      if (now - checked_us_ < kHdcpRecheckUs) return;
      checked_us_ = now;
      __atomic_fetch_add(&link_checks_, 1, __ATOMIC_RELAXED);
      if (check_link()) return;
      stop_cipher();
      set_state(NvTegraHdcpState::Failed);
      __atomic_fetch_add(&failures_, 1, __ATOMIC_RELAXED);
      retry_us_ = now + kHdcpRetryUs;
      (void)fail(port_ == NvTegraHdcpPort::SorDp ? "link integrity lost" : "Ri does not match Ri'", 0);
      return;
  }
}

int NvTegraHdcp::set_revocation_list(ArrayView<const uint64_t> ksvs) {
  kernel::ScopedMutex guard(mutex_);
  if (ksvs.size() > kHdcpMaxRevoked) [[unlikely]] return E::kEnospc;
  for (const uint64_t ksv : ksvs) {
    if (ksv >> 40) [[unlikely]] return E::kEinval;
  }
  uint32_t n = 0;
  for (const uint64_t ksv : ksvs) revoked_[n++] = ksv;
  revoked_count_ = n;
  return 0;
}

int NvTegraHdcp::read_sprime(uint64_t cn, uint64_t cksv, NvTegraHdcpSprime* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !out) [[unlikely]] return E::kEinval;
  if (state() != NvTegraHdcpState::Authenticated || !config_.link->link_enabled()) [[unlikely]] return E::kEinval;
  if (port_ == NvTegraHdcpPort::SorDp) [[unlikely]] return E::kEopnotsupp;
  const NvTegraHdcpWords& w = hdcp_words(port_);
  write(w.cn_lsb, static_cast<uint32_t>(cn));
  write(w.cn_msb, static_cast<uint32_t>(cn >> 32));
  write(w.cmode, kCmodeTmds0Link0 | kCmodeReadS);
  write(w.cksv_lsb, static_cast<uint32_t>(cksv));
  write(w.cksv_msb, static_cast<uint32_t>((cksv & kKsvMask) >> 32));
  if (!wait_ctrl(CTRL_SPRIME_VALID, nullptr)) [[unlikely]] return fail("S' did not become valid", E::kEtimedout);
  config_.time->delay_us(kPrimeSettleUs);
  const uint32_t msb = read(w.sprime_msb), lsb1 = read(w.sprime_lsb1), lsb2 = read(w.sprime_lsb2);
  NvTegraHdcpSprime s;
  s.status = (msb & 0xff) << 8 | lsb2 >> 24;
  s.kprime = uint64_t{lsb2 & 0xffffff} << 32 | lsb1;
  s.has_cs = (msb & kSprimeStatusCs) != 0;
  if (s.has_cs) s.cs = join(read(w.cs_msb), read(w.cs_lsb));
  s.dksv = join(read(w.dksv_msb), read(w.dksv_lsb)) & kKsvMask;
  if (!hdcp_ksv_valid(s.dksv)) [[unlikely]] return fail("Dksv is not a valid KSV", E::kEio);
  *out = s;
  return 0;
}

uint64_t NvTegraHdcp::downstream_ksv(uint32_t index) const {
  if (index >= device_count_) return 0;
  return hdcp_ksv_from_bytes(ConstByteView(ksv_list_).subview(uint64_t{index} * kHdcpKsvBytes, kHdcpKsvBytes));
}

}  // namespace hardware::nv_tegra
