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

#include "PipeWire/PulseServer.hpp"
#include "Utility/ByteStream.hpp"

namespace pipewire {

using pulse::Cvolume;
using pulse::ChannelMap;
using pulse::SampleSpec;
using pulse::TagReader;
using pulse::TagWriter;

namespace {

// pulsecore/native-common.h
enum : uint32_t {
  kError = 0, kReply = 2, kCreatePlaybackStream = 3, kDeletePlaybackStream = 4, kCreateRecordStream = 5, kDeleteRecordStream = 6, kExit = 7, kAuth = 8,
  kSetClientName = 9, kLookupSink = 10, kLookupSource = 11, kDrainPlaybackStream = 12, kStat = 13, kGetPlaybackLatency = 14, kCreateUploadStream = 15,
  kDeleteUploadStream = 16, kFinishUploadStream = 17, kPlaySample = 18, kRemoveSample = 19, kGetServerInfo = 20, kGetSinkInfo = 21,
  kGetSinkInfoList = 22, kGetSourceInfo = 23, kGetSourceInfoList = 24, kGetModuleInfo = 25, kGetModuleInfoList = 26, kGetClientInfo = 27,
  kGetClientInfoList = 28, kGetSinkInputInfo = 29, kGetSinkInputInfoList = 30, kGetSourceOutputInfo = 31, kGetSourceOutputInfoList = 32,
  kGetSampleInfo = 33, kGetSampleInfoList = 34, kSubscribe = 35, kSetSinkVolume = 36, kSetSinkInputVolume = 37, kSetSourceVolume = 38,
  kSetSinkMute = 39, kSetSourceMute = 40, kCorkPlaybackStream = 41, kFlushPlaybackStream = 42, kTriggerPlaybackStream = 43, kSetDefaultSink = 44,
  kSetDefaultSource = 45, kSetPlaybackStreamName = 46, kSetRecordStreamName = 47, kKillClient = 48, kKillSinkInput = 49, kKillSourceOutput = 50,
  kLoadModule = 51, kUnloadModule = 52, kGetRecordLatency = 57, kCorkRecordStream = 58, kFlushRecordStream = 59, kPrebufPlaybackStream = 60,
  kRequest = 61, kOverflow = 62, kUnderflow = 63, kPlaybackStreamKilled = 64, kRecordStreamKilled = 65, kSubscribeEvent = 66, kMoveSinkInput = 67,
  kMoveSourceOutput = 68, kSetSinkInputMute = 69, kSuspendSink = 70, kSuspendSource = 71, kSetPlaybackStreamBufferAttr = 72,
  kSetRecordStreamBufferAttr = 73, kUpdatePlaybackStreamSampleRate = 74, kUpdateRecordStreamSampleRate = 75, kUpdateRecordStreamProplist = 80,
  kUpdatePlaybackStreamProplist = 81, kUpdateClientProplist = 82, kRemoveRecordStreamProplist = 83, kRemovePlaybackStreamProplist = 84,
  kRemoveClientProplist = 85, kStarted = 86, kExtension = 87, kGetCardInfo = 88, kGetCardInfoList = 89, kSetCardProfile = 90, kSetSinkPort = 96,
  kSetSourcePort = 97, kSetSourceOutputVolume = 98, kSetSourceOutputMute = 99, kSetPortLatencyOffset = 100, kEnableSrbchannel = 101,
  kDisableSrbchannel = 102, kRegisterMemfdShmid = 103, kSendObjectMessage = 104,
};

// pulse/def.h errors
enum : uint32_t {
  kErrAccess = 1, kErrCommand = 2, kErrInvalid = 3, kErrExist = 4, kErrNoEntity = 5, kErrProtocol = 7, kErrVersion = 17, kErrTooLarge = 18,
  kErrNotSupported = 19, kErrNoExtension = 21, kErrIo = 25,
};

constexpr uint32_t kTagNone = 0xFFFFFFFFu;
constexpr uint32_t kVersionMask = 0x0000FFFFu;
constexpr const char* kSinkName = "tcos_output.stereo";
constexpr const char* kSourceName = "tcos_input.stereo";
constexpr const char* kMonitorName = "tcos_output.stereo.monitor";
constexpr uint32_t kMonitorFlag = 1u << 24;      // (a monitor source's index is its sink's with this bit, as pipewire-pulse numbers them)
constexpr uint8_t kPositionMono = 0, kPositionLeft = 1, kPositionRight = 2;
constexpr uint32_t kSinkFlags = 0x1 | 0x2 | 0x4;      // hardware volume, latency, hardware
constexpr uint32_t kSinkStateRunning = 0, kSinkStateIdle = 1, kSinkStateSuspended = 2;
constexpr uint64_t kSinkLatencyUs = 50000;
constexpr uint64_t kSourceLatencyUs = 10000;
constexpr uint32_t kMaxFragmentsPerTick = 8;

uint32_t ms_bytes(const SampleSpec& spec, uint32_t ms) {
  const uint64_t frames = uint64_t{spec.rate} * ms / 1000;
  return static_cast<uint32_t>(frames * spec.frame_size());
}

uint32_t round_frames(uint32_t bytes, uint32_t frame) {
  if (frame == 0) return bytes;
  bytes -= bytes % frame;
  return bytes < frame ? frame : bytes;
}

bool to_pcm_format(const SampleSpec& spec, PcmFormat* out) {
  SampleFormat f;
  switch (spec.format) {
    case pulse::kU8: f = SampleFormat::U8; break;
    case pulse::kAlaw: f = SampleFormat::Alaw; break;
    case pulse::kUlaw: f = SampleFormat::Ulaw; break;
    case pulse::kS16Le: f = SampleFormat::S16Le; break;
    case pulse::kS16Be: f = SampleFormat::S16Be; break;
    case pulse::kFloat32Le: f = SampleFormat::F32Le; break;
    case pulse::kFloat32Be: f = SampleFormat::F32Be; break;
    case pulse::kS32Le: f = SampleFormat::S32Le; break;
    case pulse::kS32Be: f = SampleFormat::S32Be; break;
    case pulse::kS24Le: f = SampleFormat::S24Le; break;
    case pulse::kS24Be: f = SampleFormat::S24Be; break;
    case pulse::kS24_32Le: f = SampleFormat::S24_32Le; break;
    default: return false;
  }
  out->format = f;
  out->rate = spec.rate;
  out->channels = spec.channels;
  return out->valid();
}

SampleSpec to_spec(const PcmFormat& f) {
  SampleSpec s;
  switch (f.format) {
    case SampleFormat::U8: s.format = pulse::kU8; break;
    case SampleFormat::Alaw: s.format = pulse::kAlaw; break;
    case SampleFormat::Ulaw: s.format = pulse::kUlaw; break;
    case SampleFormat::S16Be: s.format = pulse::kS16Be; break;
    case SampleFormat::S24Le: s.format = pulse::kS24Le; break;
    case SampleFormat::S24Be: s.format = pulse::kS24Be; break;
    case SampleFormat::S24_32Le: s.format = pulse::kS24_32Le; break;
    case SampleFormat::S32Le: s.format = pulse::kS32Le; break;
    case SampleFormat::S32Be: s.format = pulse::kS32Be; break;
    case SampleFormat::F32Le: case SampleFormat::F64Le: s.format = pulse::kFloat32Le; break;
    case SampleFormat::F32Be: s.format = pulse::kFloat32Be; break;
    default: s.format = pulse::kS16Le; break;
  }
  s.channels = static_cast<uint8_t>(f.channels > pulse::kChannelsMax ? pulse::kChannelsMax : f.channels);
  s.rate = f.rate;
  return s;
}

ChannelMap default_map(uint8_t channels) {
  ChannelMap m;
  m.channels = channels;
  if (channels == 1) m.positions[0] = kPositionMono;
  else
    for (uint8_t i = 0; i < channels && i < pulse::kChannelsMax; ++i) m.positions[i] = static_cast<uint8_t>(i < 2 ? kPositionLeft + i : i + 1);
  return m;
}

Cvolume flat_volume(uint8_t channels, uint32_t v) {
  Cvolume c;
  c.channels = channels;
  for (uint8_t i = 0; i < channels && i < pulse::kChannelsMax; ++i) c.values[i] = v;
  return c;
}

void put_be32(ByteView v, uint64_t at, uint32_t x) {
  v[at] = uint8_t(x >> 24);
  v[at + 1] = uint8_t(x >> 16);
  v[at + 2] = uint8_t(x >> 8);
  v[at + 3] = uint8_t(x);
}

void drop_front(ByteBuffer& b, uint64_t n) {
  if (n >= b.size()) { b.clear(); return; }
  ByteView all = b.writable_view();
  all.copy_from(ConstByteView(all).subview(n));
  b.truncate(b.size() - n);
}

float cube_root(float x) {
  if (!(x > 0.0f)) return 0.0f;
  float r = x < 1.0f ? 1.0f : x;
  for (int i = 0; i < 24; ++i) r = r - (r * r * r - x) / (3.0f * r * r);
  return r;
}

}  // namespace

float pulse_volume_to_linear(uint32_t volume) {
  const float v = static_cast<float>(volume) / static_cast<float>(pulse::kVolumeNorm);
  return v * v * v;
}

uint32_t linear_to_pulse_volume(float linear) {
  if (!(linear > 0.0f)) return 0;
  const float v = cube_root(linear) * static_cast<float>(pulse::kVolumeNorm) + 0.5f;
  return v >= static_cast<float>(pulse::kVolumeMax) ? pulse::kVolumeMax : static_cast<uint32_t>(v);
}

PulseServer::PulseServer(Graph& graph, allocators::IAllocator& allocator)
    : graph_(graph), allocator_(allocator), clients_(allocator), snapshot_(allocator), modules_(allocator) {}

PulseServer::~PulseServer() {
  for (UniquePointer<Client>& c : clients_.view()) graph_.remove_client(c->graph_client);
  for (UniquePointer<Module>& m : modules_.view()) destroy_module_nodes(*m);
  if (restore_) restore_->flush();
}

// ---- modules ----------------------------------------------------------------------------------------------------------------------------------------

bool parse_module_arguments(StringView text, Properties* out) {
  // (PulseAudio's names for properties, as pipewire-pulse maps them)
  static const char* const kKeyMap[][2] = {{"device.description", "node.description"}, {"device.bus_path", "device.bus-path"},
                                           {"sysfs.path", "device.sysfs.path"}, {"device.form_factor", "device.form-factor"},
                                           {"device.icon_name", "device.icon-name"}, {"device.intended_roles", "device.intended-roles"},
                                           {"media.icon_name", "media.icon-name"}, {"application.icon_name", "application.icon-name"}};
  uint64_t i = 0;
  const uint64_t n = text.size();
  auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; };
  String key(out->allocator()), value(out->allocator());
  while (true) {
    while (i < n && space(text[i])) ++i;
    if (i >= n) return true;
    const uint64_t key_start = i;
    while (i < n && text[i] != '=' && !space(text[i])) ++i;
    if (i >= n || text[i] != '=' || i == key_start) return false;      // (a key without a value)
    if (!key.assign(text.substr(key_start, i - key_start))) [[unlikely]] return false;
    ++i;
    char end = ' ';
    if (i < n && (text[i] == '"' || text[i] == '\'')) end = text[i++];
    value.clear();
    bool closed = end == ' ';
    while (i < n) {
      char ch = text[i];
      if (end == ' ' ? space(ch) : ch == end) {
        closed = true;
        ++i;
        break;
      }
      if (ch == '\\') {
        if (++i >= n) return false;
        ch = text[i];
      }
      if (!value.append(StringView(&ch, 1))) [[unlikely]] return false;
      ++i;
    }
    if (!closed) return false;      // (a quote not closed)
    StringView k = key.view();
    for (const auto& pair : kKeyMap)
      if (k == StringView(pair[0])) k = StringView(pair[1]);
    if (!out->set(k, value.view())) return false;
  }
}

void PulseServer::destroy_module_nodes(Module& m) {
  // its streams first (they record from and play into its nodes), then the nodes
  m.loops.clear();
  m.echo = UniquePointer<EchoCancelLoop>();
  m.rtp_send = UniquePointer<RtpSender>();
  m.rtp_recv = UniquePointer<RtpReceiver>();
  m.pipe_sink = UniquePointer<PipeSink>();
  m.pipe_source = UniquePointer<PipeSource>();
  if (m.node && graph_.is_virtual(m.node)) graph_.destroy_node(m.node);
  if (m.extra && graph_.is_virtual(m.extra)) graph_.destroy_node(m.extra);
  m.node = m.extra = 0;
}

void PulseServer::prune_modules() {
  // (forgets the ones whose sink or source went another way; what is left of them goes with them)
  for (uint64_t k = modules_.count(); k > 0; --k) {
    Module& m = *modules_[k - 1];
    if ((m.node && !graph_.is_virtual(m.node)) || (m.extra && !graph_.is_virtual(m.extra))) {
      destroy_module_nodes(m);
      modules_.remove_at(k - 1);
    }
  }
}

uint32_t PulseServer::module_of(uint32_t node) {
  for (const UniquePointer<Module>& m : modules_.view())
    if (m->node == node || (m->extra && m->extra == node)) return m->index;
  return pulse::kInvalidIndex;
}

namespace {
bool parse_number(StringView text, uint32_t* out) {
  uint64_t v = 0;
  if (text.empty() || text.size() > 9) return false;
  for (char ch : text) {
    if (ch < '0' || ch > '9') return false;
    v = v * 10 + uint64_t(ch - '0');
  }
  *out = uint32_t(v);
  return true;
}
// A channel map's channels ("mono", "stereo", or positions separated by commas); 0 when empty.
uint32_t map_channels(StringView map) {
  if (map.empty()) return 0;
  if (map == StringView("mono")) return 1;
  if (map == StringView("stereo")) return 2;
  uint32_t n = 1;
  for (char ch : map) n += ch == ',';
  return n;
}
// Whether a stereo map has right before left ("front-right,front-left", "right,left").
bool map_reversed(StringView map) {
  const uint64_t comma = map.find(',');
  return comma != StringView::npos && map.first(comma).find("right") != StringView::npos && map.substr(comma + 1).find("left") != StringView::npos;
}
bool all_known(const Properties& args, ArrayView<const char* const> valid) {
  for (uint64_t k = 0; k < args.count(); ++k) {
    bool known = false;
    for (const char* v : valid) known |= args.at(k).key.view() == StringView(v);
    if (!known) return false;
  }
  return true;
}
}  // namespace

// A virtual sink (source) of a module's arguments: sink_name (source_name; else `default_name`), sink_properties (source_properties), channels (else
// the channel map's, else stereo; wider ones stereo), rate; the description the properties' device.description, else "<name> Audio/Sink sink"
// ("<name> Audio/Source source", as pipewire-pulse names them).
uint32_t PulseServer::module_node(const Properties& args, bool source, const char* default_name, uint32_t* error) {
  Properties props(allocator_);
  const char* const name_key = source ? "source_name" : "sink_name";
  const char* const props_key = source ? "source_properties" : "sink_properties";
  props.set("node.name", args.has(name_key) && !args.get(name_key).empty() ? args.get(name_key) : StringView(default_name));
  if (args.has(props_key) && !parse_module_arguments(args.get(props_key), &props)) {
    *error = kErrInvalid;
    return 0;
  }
  uint32_t channels = 0, rate = hardware::kAudioSampleRate;
  if (args.has("channels") && (!parse_number(args.get("channels"), &channels) || channels == 0 || channels > pulse::kChannelsMax)) {
    *error = kErrInvalid;
    return 0;
  }
  if (args.has("rate") && (!parse_number(args.get("rate"), &rate) || rate < audio::StreamFormat::kMinRate || rate > audio::StreamFormat::kMaxRate)) {
    *error = kErrInvalid;
    return 0;
  }
  if (channels == 0) channels = map_channels(args.get("channel_map"));
  if (channels == 0) channels = 2;
  if (channels > 2) channels = 2;
  if (!props.has("node.description")) {
    String d(allocator_);
    d.append(props.get("node.name"));
    d.append(props.get("node.name").empty() ? "" : " ");
    d.append(source ? "Audio/Source source" : "Audio/Sink sink");
    props.set("node.description", d.view());
  }
  props.set("media.class", source ? "Audio/Source/Virtual" : "Audio/Sink");
  props.set("factory.name", "support.null-audio-sink");
  const uint32_t node = graph_.create_virtual_node(graph_.native_client_id(), props, channels, rate);      // (the kernel's: it stays)
  if (!node) *error = kErrInvalid;
  return node;
}

uint32_t PulseServer::load_module(StringView name, StringView arguments, uint32_t* error) {
  *error = 0;
  prune_modules();
  enum class Kind { NullSink, Loopback, RemapSink, VirtualSink, CombineSink, RemapSource, VirtualSource, EchoCancel, AlwaysSink, SwitchOnConnect,
                    StreamRestoreModule, RtpSend, RtpRecv, PipeSink, PipeSource };
  // the modules there are, and the arguments each takes (pipewire-pulse's; a module refuses others)
  static const char* const kNullSink[] = {"sink_name", "sink_properties", "format", "rate", "channels", "channel_map"};
  static const char* const kLoopback[] = {"source", "sink", "latency_msec", "channels", "rate", "format", "channel_map", "remix", "source_dont_move",
                                          "sink_dont_move", "adjust_time", "max_latency_msec", "fast_adjust_threshold_msec", "sink_input_properties",
                                          "source_output_properties"};
  static const char* const kRemapSink[] = {"sink_name", "master", "channels", "channel_map", "master_channel_map", "remix", "sink_properties", "format",
                                           "rate", "resample_method"};
  static const char* const kVirtualSink[] = {"sink_name", "sink_properties", "master", "channels", "channel_map", "use_volume_sharing",
                                             "force_flat_volume"};
  static const char* const kCombine[] = {"sink_name", "slaves", "sink_properties", "channels", "channel_map", "rate", "format", "adjust_time",
                                         "resample_method"};
  static const char* const kRemapSource[] = {"source_name", "source_properties", "master", "master_channel_map", "format", "rate", "channels",
                                             "channel_map", "resample_method", "remix"};
  static const char* const kVirtualSource[] = {"source_name", "source_properties", "master", "uplink_sink", "channels", "channel_map",
                                               "use_volume_sharing", "force_flat_volume"};
  static const char* const kEchoCancel[] = {"source_name", "source_properties", "source_master", "sink_name", "sink_properties", "sink_master", "rate",
                                            "channels", "channel_map", "aec_method", "aec_args", "format", "adjust_time", "adjust_threshold",
                                            "autoloaded", "save_aec", "use_volume_sharing", "use_master_format"};
  static const char* const kAlwaysSink[] = {"sink_name"};
  static const char* const kSwitchOnConnect[] = {"only_from_unavailable", "ignore_virtual", "blocklist"};
  static const char* const kRtpSend[] = {"source", "format", "channels", "rate", "destination_ip", "source_ip", "port", "mtu", "loop", "ttl",
                                         "inhibit_auto_suspend", "stream_name", "enable_opus"};
  static const char* const kRtpRecv[] = {"sink", "sap_address", "latency_msec"};
  static const char* const kPipeSink[] = {"file", "sink_name", "sink_properties", "format", "rate", "channels", "channel_map",
                                          "use_system_clock_for_timing"};
  static const char* const kPipeSource[] = {"file", "source_name", "source_properties", "format", "rate", "channels", "channel_map"};
  static const char* const kStreamRestore[] = {"restore_device", "restore_volume", "restore_muted", "on_hotplug", "on_rescue", "fallback_table"};
  struct Entry {
    const char* name;
    Kind kind;
    ArrayView<const char* const> args;
    bool once;      // (loaded at most once, as pipewire-pulse's load_once)
  };
#define TCOS_ARGS(a) ArrayView<const char* const>(a, sizeof a / sizeof a[0])
  const Entry kModules[] = {
      {"module-null-sink", Kind::NullSink, TCOS_ARGS(kNullSink), false},
      {"module-loopback", Kind::Loopback, TCOS_ARGS(kLoopback), false},
      {"module-remap-sink", Kind::RemapSink, TCOS_ARGS(kRemapSink), false},
      {"module-virtual-sink", Kind::VirtualSink, TCOS_ARGS(kVirtualSink), false},
      {"module-combine-sink", Kind::CombineSink, TCOS_ARGS(kCombine), false},
      {"module-remap-source", Kind::RemapSource, TCOS_ARGS(kRemapSource), false},
      {"module-virtual-source", Kind::VirtualSource, TCOS_ARGS(kVirtualSource), false},
      {"module-echo-cancel", Kind::EchoCancel, TCOS_ARGS(kEchoCancel), false},
      {"module-always-sink", Kind::AlwaysSink, TCOS_ARGS(kAlwaysSink), true},
      {"module-switch-on-connect", Kind::SwitchOnConnect, TCOS_ARGS(kSwitchOnConnect), true},
      {"module-stream-restore", Kind::StreamRestoreModule, TCOS_ARGS(kStreamRestore), true},
      {"module-rtp-send", Kind::RtpSend, TCOS_ARGS(kRtpSend), false},
      {"module-rtp-recv", Kind::RtpRecv, TCOS_ARGS(kRtpRecv), false},
      {"module-pipe-sink", Kind::PipeSink, TCOS_ARGS(kPipeSink), false},
      {"module-pipe-source", Kind::PipeSource, TCOS_ARGS(kPipeSource), false},
  };
#undef TCOS_ARGS
  const Entry* entry = nullptr;
  for (const Entry& e : kModules)
    if (name == StringView(e.name)) entry = &e;
  if (!entry) {
    *error = kErrNoEntity;      // (as pipewire-pulse answers a module it does not have)
    return 0;
  }
  const Kind kind = entry->kind;
  Properties args(allocator_);
  if (!parse_module_arguments(arguments, &args) || !all_known(args, entry->args)) {
    *error = kErrInvalid;
    return 0;
  }
  if (entry->once)
    for (const UniquePointer<Module>& m : modules_.view())
      if (m->name.view() == name) {
        *error = kErrExist;
        return 0;
      }
  if (modules_.count() >= kMaxModules) {
    *error = kErrTooLarge;
    return 0;
  }
  UniquePointer<Module> m = UniquePointer<Module>::make(allocator_, allocator_);
  if (!m || !m->name.assign(name) || !m->arguments.assign(arguments)) {
    *error = kErrTooLarge;
    return 0;
  }
  // a failure after a node was made takes what was made with it
  auto fail = [&](uint32_t e) {
    destroy_module_nodes(*m);
    *error = e;
    return 0u;
  };
  // a loopback of the kernel's from a source (or a sink's monitor, or a virtual source) into a sink (0 the speakers, or a virtual node)
  auto add_loop = [&](Loopback::From from, uint32_t to, uint32_t channels, uint32_t latency_ms, bool swap, StringView what) {
    UniquePointer<Loopback> loop = UniquePointer<Loopback>::make(allocator_, graph_, allocator_);
    return loop && loop->open(graph_.native_client_id(), from, to, channels, latency_ms, swap, what) && m->loops.push_back(util::move(loop));
  };
  // a sink by name (empty or @DEFAULT_SINK@: the speakers) as a loopback's target: 0 the speakers, a virtual sink's node; false when there is none
  auto sink_target = [&](StringView sink_name, uint32_t* to) {
    const uint32_t found = find_sink(pulse::kInvalidIndex, sink_name.empty() ? StringView("@DEFAULT_SINK@") : sink_name, false);
    if (!found) return false;
    *to = found == graph_.sink_id() ? 0 : found;
    return true;
  };
  // a source by name (empty: the default source) as a loopback's origin
  auto source_origin = [&](StringView source_name, Loopback::From* from) {
    bool monitor = false;
    uint32_t of_sink = 0;
    if (!find_source(pulse::kInvalidIndex, source_name.empty() ? StringView("@DEFAULT_SOURCE@") : source_name, false, &monitor, &of_sink)) return false;
    *from = Loopback::From{monitor, monitor && of_sink != graph_.sink_id() ? of_sink : 0};
    return true;
  };
  auto channels_of = [&](uint32_t node) {
    uint32_t channels = 2;
    graph_.visit(node, [&](const GraphObject& o) { channels = o.format.channels == 1 ? 1 : 2; });
    return channels;
  };
  switch (kind) {
    case Kind::NullSink:
      m->node = module_node(args, false, "null-sink", error);
      if (!m->node) return 0;
      break;
    case Kind::Loopback: {
      // source (default: the default source) to sink (default: the speakers), latency_msec, mono or stereo
      Loopback::From from;
      uint32_t to = 0, latency = Loopback::kDefaultLatencyMs, channels = 2;
      if (!source_origin(args.get("source"), &from) || !sink_target(args.get("sink"), &to)) return fail(kErrNoEntity);
      if (args.has("latency_msec") && (!parse_number(args.get("latency_msec"), &latency) || latency == 0 || latency > Loopback::kMaxLatencyMs)) [[unlikely]]
        return fail(kErrInvalid);
      if (args.has("channels") && (!parse_number(args.get("channels"), &channels) || channels == 0 || channels > pulse::kChannelsMax)) [[unlikely]]
        return fail(kErrInvalid);
      if (channels > 2) channels = 2;
      if (!add_loop(from, to, channels, latency, false, "loopback")) [[unlikely]] return fail(kErrInvalid);
      break;
    }
    case Kind::RemapSink: case Kind::VirtualSink: {
      // a sink whose audio goes on into its master (remap-sink: its channels swapped when the maps say so)
      uint32_t master = 0;
      if (!sink_target(args.get("master"), &master)) return fail(kErrNoEntity);
      m->node = module_node(args, false, kind == Kind::RemapSink ? "remapped" : "vsink", error);
      if (!m->node) return 0;
      const bool swap = kind == Kind::RemapSink && map_reversed(args.get("channel_map")) != map_reversed(args.get("master_channel_map"));
      if (!add_loop(Loopback::From{true, m->node}, master, channels_of(m->node), 50, swap, kind == Kind::RemapSink ? "remap-sink" : "virtual-sink")) [[unlikely]]
        return fail(kErrInvalid);
      break;
    }
    case Kind::CombineSink: {
      // a sink whose audio goes on into each of its slaves (slaves: sink names separated by commas; none said: the speakers and every virtual sink)
      List<uint32_t> targets(allocator_);
      const StringView slaves = args.get("slaves");
      if (slaves.empty()) {
        targets.push_back(0);
        List<uint32_t> virtuals(allocator_);
        graph_.virtual_sinks(&virtuals);
        for (uint32_t v : virtuals.view()) targets.push_back(v);
      } else {
        StringView rest = slaves;
        while (!rest.empty()) {
          const uint64_t comma = rest.find(',');
          const StringView one = comma == StringView::npos ? rest : rest.first(comma);
          rest = comma == StringView::npos ? StringView() : rest.substr(comma + 1);
          uint32_t to = 0;
          if (one.empty()) continue;
          if (!sink_target(one, &to)) return fail(kErrNoEntity);
          targets.push_back(to);
        }
      }
      if (targets.empty() || targets.count() > 8) [[unlikely]] return fail(kErrInvalid);
      m->node = module_node(args, false, "combined", error);
      if (!m->node) return 0;
      for (uint32_t to : targets.view())
        if (!add_loop(Loopback::From{true, m->node}, to, 2, 50, false, "combine-sink")) [[unlikely]] return fail(kErrInvalid);
      break;
    }
    case Kind::RemapSource: case Kind::VirtualSource: {
      // a source that hears its master (remap-source: its channels swapped when the maps say so); virtual-source's uplink_sink: a sink whose
      // audio the source hears too (what plays into it is "sent up" through the source)
      Loopback::From from;
      if (!source_origin(args.get("master"), &from)) return fail(kErrNoEntity);
      String default_name(allocator_);
      if (kind == Kind::RemapSource) {
        // (pulseaudio's default: "<master>.remapped")
        default_name.append(args.get("master").empty() ? StringView("source") : args.get("master"));
        default_name.append(".remapped");
      } else {
        default_name.append("vsource");
      }
      m->node = module_node(args, true, default_name.c_str(), error);
      if (!m->node) return 0;
      const bool swap = kind == Kind::RemapSource && map_reversed(args.get("channel_map")) != map_reversed(args.get("master_channel_map"));
      if (!add_loop(from, m->node, channels_of(m->node), 50, swap, kind == Kind::RemapSource ? "remap-source" : "virtual-source")) [[unlikely]]
        return fail(kErrInvalid);
      if (kind == Kind::VirtualSource && !args.get("uplink_sink").empty()) {
        Properties uplink(allocator_);
        uplink.set("sink_name", args.get("uplink_sink"));
        if (args.has("channels")) uplink.set("channels", args.get("channels"));
        m->extra = module_node(uplink, false, "uplink", error);
        if (!m->extra) [[unlikely]] return fail(*error ? *error : kErrInvalid);
        if (!add_loop(Loopback::From{true, m->extra}, m->node, channels_of(m->node), 50, false, "virtual-source uplink")) [[unlikely]] return fail(kErrInvalid);
      }
      break;
    }
    case Kind::EchoCancel: {
      // a sink (into sink_master) and a source (source_master with the sink's audio taken out of it)
      Loopback::From mic;
      uint32_t master = 0;
      if (!source_origin(args.get("source_master"), &mic) || !sink_target(args.get("sink_master"), &master)) return fail(kErrNoEntity);
      const StringView method = args.get("aec_method");
      if (!method.empty() && method != StringView("webrtc") && method != StringView("null") && method != StringView("nlms")) [[unlikely]]
        return fail(kErrNotSupported);
      // what follows the canceller: webrtc's defaults (a high pass, noise and residual echo suppression, the extended filter; no gain control), or for
      // nlms the filter alone; aec_args sets them, by pulseaudio's names or pipewire's webrtc.* ones (others are taken and not used, as webrtc does)
      EchoCanceller::Options options;
      bool extended = method.empty() || method == StringView("webrtc");
      if (extended) options.high_pass_filter = options.noise_suppression = options.echo_suppression = true;
      if (args.has("aec_args")) {
        Properties aec(allocator_);
        if (!parse_module_arguments(args.get("aec_args"), &aec)) [[unlikely]] return fail(kErrInvalid);
        bool bad = false;
        auto flag = [&](StringView value) {
          if (value == StringView("1") || value == StringView("true") || value == StringView("yes") || value == StringView("on")) return true;
          if (!(value == StringView("0") || value == StringView("false") || value == StringView("no") || value == StringView("off"))) bad = true;
          return false;
        };
        for (uint64_t k = 0; k < aec.count(); ++k) {
          StringView key = aec.at(k).key.view();
          const StringView value = aec.at(k).value.view(), prefix("webrtc.");
          if (key.size() > prefix.size() && key.first(prefix.size()) == prefix) key = key.substr(prefix.size());
          if (key == StringView("high_pass_filter")) options.high_pass_filter = flag(value);
          else if (key == StringView("noise_suppression")) options.noise_suppression = flag(value);
          else if (key == StringView("echo_suppression")) options.echo_suppression = flag(value);
          else if (key == StringView("gain_control") || key == StringView("analog_gain_control") || key == StringView("digital_gain_control"))
            options.gain_control = flag(value) || options.gain_control;
          else if (key == StringView("extended_filter")) extended = flag(value);
        }
        if (bad) [[unlikely]] return fail(kErrInvalid);
      }
      Properties sink_args(allocator_), source_args(allocator_);
      for (uint64_t k = 0; k < args.count(); ++k) {
        const StringView key = args.at(k).key.view(), value = args.at(k).value.view();
        if (key == StringView("sink_name") || key == StringView("sink_properties")) sink_args.set(key, value);
        if (key == StringView("source_name") || key == StringView("source_properties")) source_args.set(key, value);
        if (key == StringView("channels") || key == StringView("channel_map")) {
          sink_args.set(key, value);
          source_args.set(key, value);
        }
      }
      m->extra = module_node(sink_args, false, "echo-cancel-sink", error);
      if (!m->extra) return 0;
      m->node = module_node(source_args, true, "echo-cancel-source", error);
      if (!m->node) [[unlikely]] return fail(*error ? *error : kErrInvalid);
      m->echo = UniquePointer<EchoCancelLoop>::make(allocator_, graph_, allocator_);
      if (!m->echo || !m->echo->open(graph_.native_client_id(), mic, master, m->extra, m->node, channels_of(m->node), method == StringView("null"), options,
                                     extended ? 2 * EchoCanceller::kDefaultPartitions : EchoCanceller::kDefaultPartitions)) [[unlikely]]
        return fail(kErrInvalid);
      break;
    }
    case Kind::RtpSend: {
      // a source (default: the speakers' monitor, as PulseAudio's) recorded and sent: format s16be (L16), ulaw or alaw; destination_ip, port, mtu
      if (!rtp_network_) [[unlikely]] return fail(kErrNotSupported);
      if (args.get("enable_opus") == StringView("true") || args.get("enable_opus") == StringView("1")) [[unlikely]] return fail(kErrNotSupported);
      Loopback::From from{true, 0};
      if (args.has("source") && !source_origin(args.get("source"), &from)) return fail(kErrNoEntity);
      RtpSender::Options o;
      const StringView format = args.get("format");
      o.encoding = format.empty() || format == StringView("s16be") ? StringView("L16") : format == StringView("ulaw") ? StringView("PCMU")
                   : format == StringView("alaw") ? StringView("PCMA") : StringView();
      if (o.encoding.empty()) [[unlikely]] return fail(kErrNotSupported);
      uint32_t number = 0;
      if (args.has("rate") && (!parse_number(args.get("rate"), &number) || number < 1000 || number > 192000)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("rate")) o.rate = number;
      if (args.has("channels") && (!parse_number(args.get("channels"), &number) || number < 1 || number > 2)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("channels")) o.channels = number;
      if (o.encoding != StringView("L16") && !args.has("rate")) o.rate = 8000;      // (mu-law and A-law are telephone audio: 8 kHz mono)
      if (o.encoding != StringView("L16") && !args.has("channels")) o.channels = 1;
      if (args.has("destination_ip") && !rtp::parse_address(args.get("destination_ip"), &o.destination)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("port") && (!parse_number(args.get("port"), &number) || number == 0 || number > 65535)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("port")) o.port = static_cast<uint16_t>(number);
      if (args.has("mtu") && (!parse_number(args.get("mtu"), &number) || number < 128 || number > 9000)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("mtu")) o.mtu = number;
      o.stream_name = args.get("stream_name");
      m->rtp_send = UniquePointer<RtpSender>::make(allocator_, graph_, *rtp_network_, allocator_);
      rtp_seed_ = rtp_seed_ * 1664525u + 1013904223u + static_cast<uint32_t>(graph_.now_ns());
      if (!m->rtp_send || !m->rtp_send->open(graph_.native_client_id(), from, o, rtp_seed_)) [[unlikely]] return fail(kErrInvalid);
      break;
    }
    case Kind::RtpRecv: {
      // the streams announced on sap_address (224.0.0.56 by default) played into a sink (default: the speakers), latency_msec queued (500)
      if (!rtp_network_) [[unlikely]] return fail(kErrNotSupported);
      uint32_t to = 0, latency = 500;
      network::Ipv4Address sap = rtp::kSapAddress;
      if (!sink_target(args.get("sink"), &to)) return fail(kErrNoEntity);
      if (args.has("sap_address") && !rtp::parse_address(args.get("sap_address"), &sap)) [[unlikely]] return fail(kErrInvalid);
      if (args.has("latency_msec") && (!parse_number(args.get("latency_msec"), &latency) || latency < 10 || latency > 5000)) [[unlikely]] return fail(kErrInvalid);
      m->rtp_recv = UniquePointer<RtpReceiver>::make(allocator_, graph_, *rtp_network_, allocator_);
      if (!m->rtp_recv || !m->rtp_recv->open(graph_.native_client_id(), to, sap, latency)) [[unlikely]] return fail(kErrInvalid);
      break;
    }
    case Kind::PipeSink: case Kind::PipeSource: {
      // a virtual sink whose audio goes into the named pipe `file` (default /tmp/music.output), or a virtual source fed from one (/tmp/music.input),
      // made when missing; raw PCM in `format` (default s16le), rate (48000) and channels (2: at most two, as every virtual node here)
      if (!pipe_files_) [[unlikely]] return fail(kErrNotSupported);
      const bool sink = kind == Kind::PipeSink;
      PcmFormat format{SampleFormat::S16Le, hardware::kAudioSampleRate, 2};
      if (args.has("format") && !pulse_format_named(args.get("format"), &format.format)) [[unlikely]] return fail(kErrNotSupported);
      if (args.has("rate") && (!parse_number(args.get("rate"), &format.rate) || format.rate < audio::StreamFormat::kMinRate ||
                               format.rate > audio::StreamFormat::kMaxRate)) [[unlikely]]
        return fail(kErrInvalid);
      uint32_t channels = 0;
      if (args.has("channels") && (!parse_number(args.get("channels"), &channels) || channels == 0 || channels > pulse::kChannelsMax)) [[unlikely]]
        return fail(kErrInvalid);
      if (channels == 0) channels = map_channels(args.get("channel_map"));
      if (channels > 2) [[unlikely]] return fail(kErrNotSupported);
      if (channels) format.channels = channels;
      const StringView file = args.get("file").empty() ? StringView(sink ? "/tmp/music.output" : "/tmp/music.input") : args.get("file");
      UniquePointer<IPipeFile> pipe = pipe_files_->open(file);
      if (!pipe) [[unlikely]] return fail(kErrIo);
      Properties node_args(allocator_);
      for (uint64_t k = 0; k < args.count(); ++k) {
        const StringView key = args.at(k).key.view();
        if (key != StringView("file") && key != StringView("format") && key != StringView("use_system_clock_for_timing"))
          node_args.set(key, args.at(k).value.view());
      }
      if (!node_args.has("channels")) {
        String n(allocator_);
        n.append_uint(format.channels);
        node_args.set("channels", n.view());
      }
      m->node = module_node(node_args, !sink, sink ? "fifo_output" : "fifo_input", error);
      if (!m->node) return 0;
      if (sink) {
        m->pipe_sink = UniquePointer<pipewire::PipeSink>::make(allocator_, graph_, allocator_);
        if (!m->pipe_sink || !m->pipe_sink->open(graph_.native_client_id(), m->node, format, util::move(pipe))) [[unlikely]] return fail(kErrInvalid);
      } else {
        m->pipe_source = UniquePointer<pipewire::PipeSource>::make(allocator_, graph_, allocator_);
        if (!m->pipe_source || !m->pipe_source->open(graph_.native_client_id(), m->node, format, util::move(pipe))) [[unlikely]] return fail(kErrInvalid);
      }
      break;
    }
    case Kind::StreamRestoreModule:
      // the remembered volumes, from the storage; streams get them from the next tick
      restore_ = UniquePointer<StreamRestore>::make(allocator_, graph_, allocator_, restore_storage_);
      if (!restore_) [[unlikely]] return fail(kErrTooLarge);
      restore_->load();
      break;
    case Kind::AlwaysSink:
      // (the speakers' sink is always there, mixer or not: there is never a moment without a sink to fall back to)
    case Kind::SwitchOnConnect:
      // (the one sink and source follow the hardware themselves: the mixer moves to a newly plugged device and the capture hub to a new
      // microphone, so streams go there already; with ignore_virtual, its default, new virtual devices are not switched to either)
      break;
  }
  m->index = next_module_++ | kModuleFlag;
  const uint32_t index = m->index;
  if (kind == Kind::StreamRestoreModule) restore_module_ = index;
  if (!modules_.push_back(util::move(m))) {
    // (the module could not be kept: what it made goes; m still holds it when push_back fails)
    if (m) destroy_module_nodes(*m);
    *error = kErrTooLarge;
    return 0;
  }
  return index;
}

bool PulseServer::unload_module(uint32_t index) {
  prune_modules();
  for (uint64_t k = 0; k < modules_.count(); ++k) {
    if (modules_[k]->index != index) continue;
    if (index == restore_module_ && restore_) {      // (what changed is written before it goes)
      restore_->flush();
      restore_ = UniquePointer<StreamRestore>();
      restore_module_ = 0;
    }
    destroy_module_nodes(*modules_[k]);
    modules_.remove_at(k);
    return true;
  }
  return false;
}

// The extensions: module-stream-restore's (pa_ext_stream_restore_*), while it is loaded. [index or name of the module] [subcommand] ...
void PulseServer::extension(Client& c, uint32_t tag, TagReader& t) {
  enum : uint32_t { kTest = 0, kRead = 1, kWrite = 2, kDelete = 3, kSubscribeRestore = 4 };
  uint32_t index = 0, sub = 0;
  StringView name;
  bool null_name = true;
  if (!t.u32(&index) || !t.string(&name, &null_name) || !t.u32(&sub)) [[unlikely]] return send_error(c, tag, kErrProtocol);
  const bool restore = restore_ && ((!null_name && name == StringView("module-stream-restore")) || (null_name && index == restore_module_));
  if (!restore) [[unlikely]] return send_error(c, tag, kErrNoExtension);
  switch (sub) {
    case kTest: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter(c.outbox).u32(StreamRestore::kFormatVersion);      // (the extension's version: 1)
      end_command(c, m);
      return;
    }
    case kRead: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      for (const UniquePointer<RestoreEntry>& e : restore_->entries().view()) {
        pulse::ChannelMap map;
        pulse::Cvolume volume;
        map.channels = volume.channels = e->channels > pulse::kChannelsMax ? uint8_t(pulse::kChannelsMax) : e->channels;
        for (uint32_t i = 0; i < map.channels; ++i) {
          map.positions[i] = e->positions[i];
          volume.values[i] = e->volumes[i];
        }
        w.string(e->name.view());
        w.channel_map(map);
        w.cvolume(volume);
        if (e->device.empty()) w.string_null();
        else w.string(e->device.view());
        w.boolean(e->mute);
      }
      end_command(c, m);
      return;
    }
    case kWrite: {
      uint32_t mode = 0;
      bool apply = false;
      if (!t.u32(&mode) || !t.boolean(&apply) || mode > 2) [[unlikely]] return send_error(c, tag, kErrInvalid);
      List<UniquePointer<RestoreEntry>> entries(allocator_);
      while (!t.at_end()) {
        UniquePointer<RestoreEntry> e = UniquePointer<RestoreEntry>::make(allocator_, allocator_);
        StringView entry_name, device;
        bool null_device = true;
        pulse::ChannelMap map;
        pulse::Cvolume volume;
        bool mute = false;
        if (!e || !t.string(&entry_name) || !t.channel_map(&map) || !t.cvolume(&volume) || !t.string(&device, &null_device) || !t.boolean(&mute)) [[unlikely]]
          return send_error(c, tag, kErrProtocol);
        // (a volume and its map must agree, as libpulse checks; a name must be there)
        if (entry_name.empty() || entry_name.size() > StreamRestore::kMaxNameBytes || (volume.channels && map.channels != volume.channels)) [[unlikely]]
          return send_error(c, tag, kErrInvalid);
        if (entries.count() >= StreamRestore::kMaxEntries || !e->name.assign(entry_name) || !e->device.assign(null_device ? StringView() : device)) [[unlikely]]
          return send_error(c, tag, kErrTooLarge);
        e->channels = volume.channels;
        for (uint32_t i = 0; i < volume.channels && i < RestoreEntry::kMaxChannels; ++i) {
          e->positions[i] = map.positions[i];
          e->volumes[i] = volume.values[i];
        }
        e->mute = mute;
        entries.push_back(util::move(e));
      }
      List<const RestoreEntry*> pointers(allocator_);
      for (const UniquePointer<RestoreEntry>& e : entries.view()) pointers.push_back(e.get());
      if (!restore_->write(static_cast<StreamRestore::Mode>(mode), pointers.view(), apply)) [[unlikely]] return send_error(c, tag, kErrInvalid);
      send_simple_reply(c, tag);
      send_restore_events();
      return;
    }
    case kDelete: {
      while (!t.at_end()) {
        StringView entry_name;
        if (!t.string(&entry_name)) [[unlikely]] return send_error(c, tag, kErrProtocol);
        restore_->remove(entry_name);
      }
      send_simple_reply(c, tag);
      send_restore_events();
      return;
    }
    case kSubscribeRestore: {
      bool enabled = false;
      if (!t.boolean(&enabled)) [[unlikely]] return send_error(c, tag, kErrProtocol);
      c.restore_events = enabled;
      return send_simple_reply(c, tag);
    }
    default: return send_error(c, tag, kErrNotSupported);
  }
}

void PulseServer::send_restore_events() {
  // (EXTENSION with no tag: the module, its name, EVENT)
  for (UniquePointer<Client>& c : clients_.view()) {
    if (!c->restore_events || c->closing) continue;
    const uint64_t m = begin_command(*c, kExtension, kTagNone);
    TagWriter w(c->outbox);
    w.u32(restore_module_);
    w.string("module-stream-restore");
    w.u32(5);
    end_command(*c, m);
  }
}

void PulseServer::fill_module(TagWriter& w, uint32_t version, const Module& m) {
  w.u32(m.index);
  w.string(m.name.view());
  w.string(m.arguments.view());
  w.u32(pulse::kInvalidIndex);      // n_used
  if (version < 15) {
    w.boolean(false);      // auto unload
  } else {
    Properties props(allocator_);
    props.set("module.author", "TheoryCraftOS");
    const StringView n = m.name.view();
    props.set("module.description", n == StringView("module-null-sink")           ? "A null sink (support.null-audio-sink)"
                                    : n == StringView("module-loopback")          ? "Loopback from source to sink"
                                    : n == StringView("module-remap-sink")        ? "Remap sink channels"
                                    : n == StringView("module-virtual-sink")      ? "Virtual sink"
                                    : n == StringView("module-combine-sink")      ? "Combine multiple sinks into a single sink"
                                    : n == StringView("module-remap-source")      ? "Remap source channels"
                                    : n == StringView("module-virtual-source")    ? "Virtual source"
                                    : n == StringView("module-echo-cancel")       ? "Acoustic echo canceller"
                                    : n == StringView("module-always-sink")       ? "Always keeps at least one sink loaded"
                                    : n == StringView("module-switch-on-connect") ? "Switch to new devices on connect"
                                    : n == StringView("module-stream-restore")    ? "Automatically restore the volume/mute/device state of streams"
                                    : n == StringView("module-rtp-send")          ? "Read data from source and send it to the network"
                                    : n == StringView("module-rtp-recv")          ? "Receive data from a network via RTP/SAP/SDP"
                                    : n == StringView("module-pipe-sink")         ? "Pipe sink"
                                    : n == StringView("module-pipe-source")       ? "Pipe source"
                                                                                  : "");
    w.proplist(props);
  }
}

PulseServer::Client* PulseServer::find(uint32_t handle) {
  for (UniquePointer<Client>& c : clients_.view())
    if (c->handle == handle) return c.get();
  return nullptr;
}

PulseServer::Stream* PulseServer::stream(Client& c, uint32_t channel, bool record) {
  for (UniquePointer<Stream>& s : c.streams.view())
    if (s->channel == channel && (s->record.get() != nullptr) == record) return s.get();
  return nullptr;
}

uint32_t PulseServer::open_client(uint64_t pid) {
  if (clients_.count() >= kMaxClients) return 0;
  UniquePointer<Client> c = UniquePointer<Client>::make(allocator_, allocator_);
  if (!c) return 0;
  c->handle = next_handle_++;
  if (next_handle_ == 0) next_handle_ = 1;
  c->pid = pid;
  c->graph_client = graph_.add_client(Origin::Linux, pid, "protocol-pulse", "pipewire-pulse");
  if (!c->graph_client) return 0;
  const uint32_t handle = c->handle;
  if (!clients_.push_back(util::move(c))) return 0;
  return handle;
}

void PulseServer::close_client(uint32_t handle) {
  for (uint64_t i = 0; i < clients_.count(); ++i)
    if (clients_[i]->handle == handle) {
      graph_.remove_client(clients_[i]->graph_client);      // (its streams stop with it)
      clients_.remove_at(i);
      return;
    }
}

bool PulseServer::take_output(uint32_t handle, ByteBuffer* out) {
  Client* c = find(handle);
  if (!c) return true;
  if (c->outbox.size()) {
    if (!out->append(c->outbox.view())) return true;
    c->outbox.clear();
  }
  return c->closing;
}

void PulseServer::receive(uint32_t handle, ConstByteView bytes) {
  Client* c = find(handle);
  if (!c || c->closing) return;
  if (bytes.size() > uint64_t{kMaxPacket} + kDescriptorSize - c->inbox.size() || !c->inbox.append(bytes)) {
    c->closing = true;
    return;
  }
  uint64_t at = 0;
  const ConstByteView in = c->inbox.view();
  while (!c->closing && in.size() - at >= kDescriptorSize) {
    ByteReader d(in.subview(at, kDescriptorSize));
    const uint32_t length = d.be32(), channel = d.be32(), offset_hi = d.be32(), offset_lo = d.be32(), flags = d.be32();
    if (length > kMaxPacket) {
      c->closing = true;
      break;
    }
    if (length > in.size() - at - kDescriptorSize) break;
    const int64_t offset = static_cast<int64_t>(uint64_t{offset_hi} << 32 | offset_lo);
    packet(*c, channel, in.subview(at + kDescriptorSize, length), offset, flags);
    at += kDescriptorSize + uint64_t{length};
  }
  drop_front(c->inbox, at);
  if (c->outbox.size() > kMaxOutbox) c->closing = true;
}

void PulseServer::packet(Client& c, uint32_t channel, ConstByteView payload, int64_t offset, uint32_t flags) {
  (void)offset;
  (void)flags;      // (seek modes: audio is appended as it comes)
  if (channel == kCommandChannel) command(c, payload);
  else if (c.authorized) audio(c, channel, payload);
  else c.closing = true;
}

// ---- packets out -----------------------------------------------------------------------------------------------------------------------------------

uint64_t PulseServer::begin_command(Client& c, uint32_t command, uint32_t tag) {
  const uint64_t start = c.outbox.size();
  c.outbox.put_zeros(kDescriptorSize);
  ByteView d = c.outbox.writable_view();
  if (d.size() >= start + kDescriptorSize) put_be32(d, start + 4, kCommandChannel);
  TagWriter w(c.outbox);
  w.u32(command);
  w.u32(tag);
  return start;
}

void PulseServer::end_command(Client& c, uint64_t start) {
  ByteView d = c.outbox.writable_view();
  if (d.size() < start + kDescriptorSize) return;
  put_be32(d, start, static_cast<uint32_t>(d.size() - start - kDescriptorSize));
}

void PulseServer::send_error(Client& c, uint32_t tag, uint32_t error) {
  const uint64_t m = begin_command(c, kError, tag);
  TagWriter(c.outbox).u32(error);
  end_command(c, m);
}

void PulseServer::send_simple_reply(Client& c, uint32_t tag) { end_command(c, begin_command(c, kReply, tag)); }

// ---- commands --------------------------------------------------------------------------------------------------------------------------------------

bool PulseServer::is_sink_name(StringView name) const { return name == StringView(kSinkName) || name == StringView("@DEFAULT_SINK@"); }
bool PulseServer::is_source_name(StringView name) const {
  if (name == StringView("@DEFAULT_SOURCE@")) return graph_.source_id() || graph_.mixer();      // (the monitor when there is no microphone)
  return graph_.source_id() && name == StringView(kSourceName);
}

uint32_t PulseServer::virtual_sink_named(StringView name) const {
  const uint32_t node = graph_.find_node(name);
  return node && graph_.is_virtual_sink(node) ? node : 0;
}

uint32_t PulseServer::virtual_source_named(StringView name) const {
  const uint32_t node = graph_.find_node(name);
  return node && graph_.is_virtual_source(node) ? node : 0;
}

uint32_t PulseServer::index_of_source(bool monitor, uint32_t of_sink) const {
  if (!monitor) return graph_.source_id();
  if (!of_sink) of_sink = graph_.sink_id();
  return graph_.is_virtual_source(of_sink) ? of_sink : of_sink | kMonitorFlag;
}

uint32_t PulseServer::find_sink(uint32_t index, StringView name, bool null_name) const {
  if (!null_name && !name.empty()) {
    if (is_sink_name(name)) return graph_.sink_id();
    return virtual_sink_named(name);
  }
  if (index == graph_.sink_id() && index != 0) return index;
  return index != pulse::kInvalidIndex && graph_.is_virtual_sink(index) ? index : 0;
}

bool PulseServer::find_source(uint32_t index, StringView name, bool null_name, bool* monitor, uint32_t* of_sink) const {
  const uint32_t source = graph_.source_id(), monitor_index = graph_.sink_id() | kMonitorFlag;
  const bool have_monitor = graph_.mixer() != nullptr;
  uint32_t ignored = 0;
  if (!of_sink) of_sink = &ignored;
  *of_sink = graph_.sink_id();
  // a virtual sink's monitor: "<name>.monitor", the sink's own name (as pipewire-pulse allows), or its index with the monitor flag
  // a virtual source: its node.name, or its index (recorded as a monitor of its node is)
  if (const uint32_t v = !null_name && !name.empty() ? virtual_source_named(name) : 0) {
    *monitor = true;
    *of_sink = v;
    return true;
  }
  if ((null_name || name.empty()) && index != pulse::kInvalidIndex && !(index & kMonitorFlag) && graph_.is_virtual_source(index)) {
    *monitor = true;
    *of_sink = index;
    return true;
  }
  if (!null_name && !name.empty()) {
    StringView base = name;
    const StringView suffix(".monitor");
    if (base.size() > suffix.size() && base.substr(base.size() - suffix.size()) == suffix) base = base.substr(0, base.size() - suffix.size());
    if (const uint32_t v = virtual_sink_named(base)) {
      *monitor = true;
      *of_sink = v;
      return true;
    }
  } else if (index != pulse::kInvalidIndex && (index & kMonitorFlag) && graph_.is_virtual_sink(index & ~kMonitorFlag)) {
    *monitor = true;
    *of_sink = index & ~kMonitorFlag;
    return true;
  }
  if (!null_name && !name.empty()) {
    if (name == StringView(kMonitorName) || name == StringView("@DEFAULT_MONITOR@")) {
      *monitor = true;
      return have_monitor;
    }
    if (name == StringView("@DEFAULT_SOURCE@")) {
      *monitor = !source;
      return source || have_monitor;
    }
    *monitor = false;
    return source && name == StringView(kSourceName);
  }
  *monitor = index == monitor_index;
  return (*monitor && have_monitor) || (source && index == source);
}

void PulseServer::command(Client& c, ConstByteView payload) {
  TagReader t(payload);
  uint32_t cmd = 0, tag = 0;
  if (!t.u32(&cmd) || !t.u32(&tag)) {
    c.closing = true;
    return;
  }
  if (!c.authorized && cmd != kAuth) {
    send_error(c, tag, kErrAccess);
    return;
  }
  const uint32_t sink = graph_.sink_id(), source = graph_.source_id();
  auto invalid = [&] { send_error(c, tag, kErrProtocol); };
  switch (cmd) {
    case kAuth: {
      uint32_t version = 0;
      ConstByteView cookie;
      if (!t.u32(&version) || !t.arbitrary(&cookie)) [[unlikely]] return invalid();
      version &= kVersionMask;
      if (version < 8) {
        send_error(c, tag, kErrVersion);
        return;
      }
      c.version = version < kProtocolVersion ? version : kProtocolVersion;
      c.authorized = true;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter(c.outbox).u32(c.version);      // (no SHM / memfd flag: the audio comes in the packets)
      end_command(c, m);
      return;
    }
    case kSetClientName: {
      Properties props(allocator_);
      if (c.version >= 13) {
        if (!t.proplist(&props)) [[unlikely]] return invalid();
      } else {
        StringView name;
        if (!t.string(&name)) [[unlikely]] return invalid();
        props.set("application.name", name);
      }
      c.props.update(props, Properties::Mode::kReplace);
      graph_.update_client(c.graph_client, props, Properties::Mode::kReplace);
      const uint64_t m = begin_command(c, kReply, tag);
      if (c.version >= 13) TagWriter(c.outbox).u32(c.graph_client);
      end_command(c, m);
      return;
    }
    case kCreatePlaybackStream: create_playback(c, tag, t); return;
    case kDeletePlaybackStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      if (!stream(c, channel)) return send_error(c, tag, kErrNoEntity);
      delete_stream(c, channel, false);
      return send_simple_reply(c, tag);
    }
    case kDrainPlaybackStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      s->drains.push_back(tag);      // (answered by flow() once it has played out)
      flow(c, *s);
      return;
    }
    case kCorkPlaybackStream: {
      uint32_t channel = 0;
      bool cork = false;
      if (!t.u32(&channel) || !t.boolean(&cork)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      s->corked = cork;
      graph_.set_paused(s->node, cork);
      send_simple_reply(c, tag);
      if (!cork) flow(c, *s);
      return;
    }
    case kFlushPlaybackStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      s->pending.clear();
      s->pending_offset = 0;
      s->playback->flush();
      send_simple_reply(c, tag);
      flow(c, *s);
      return;
    }
    case kTriggerPlaybackStream: case kPrebufPlaybackStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      if (!stream(c, channel)) return send_error(c, tag, kErrNoEntity);
      return send_simple_reply(c, tag);
    }
    case kGetPlaybackLatency: {
      uint32_t channel = 0, sec = 0, usec = 0;
      if (!t.u32(&channel) || !t.timeval(&sec, &usec)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      const uint64_t played = s->playback->played_bytes();
      const uint64_t frame = s->spec.frame_size();
      const uint64_t queued = (s->pending.size() - s->pending_offset) + s->playback->buffered_bytes();
      const uint64_t queued_us = frame && s->spec.rate ? queued / frame * 1000000 / s->spec.rate : 0;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      w.usec(kSinkLatencyUs + queued_us);
      w.usec(0);
      w.boolean(!s->corked && s->started);
      w.timeval(sec, usec);
      w.timeval(sec, usec);      // (the same clock: client and server are one machine)
      w.s64(static_cast<int64_t>(s->write_index));
      w.s64(static_cast<int64_t>(played < s->write_index ? played : s->write_index));
      if (c.version >= 13) {
        w.u64(0);
        w.u64(played);
      }
      end_command(c, m);
      return;
    }
    case kSetPlaybackStreamBufferAttr: {
      uint32_t channel = 0, maxlength = 0, tlength = 0, prebuf = 0, minreq = 0;
      bool adjust = false, early = false;
      if (!t.u32(&channel) || !t.u32(&maxlength) || !t.u32(&tlength) || !t.u32(&prebuf) || !t.u32(&minreq)) [[unlikely]] return invalid();
      if (c.version >= 13 && !t.boolean(&adjust)) [[unlikely]] return invalid();
      if (c.version >= 14 && !t.boolean(&early)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      const uint32_t frame = s->spec.frame_size();
      if (tlength != 0xFFFFFFFFu && tlength) {
        const uint32_t lo = ms_bytes(s->spec, 20), hi = ms_bytes(s->spec, 2000);
        s->tlength = round_frames(tlength < lo ? lo : tlength > hi ? hi : tlength, frame);
      }
      if (minreq != 0xFFFFFFFFu && minreq) s->minreq = round_frames(minreq > s->tlength / 2 ? s->tlength / 2 : minreq, frame);
      if (s->maxlength < s->tlength) s->maxlength = s->tlength;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      w.u32(s->maxlength);
      w.u32(s->tlength);
      w.u32(s->prebuf);
      w.u32(s->minreq);
      if (c.version >= 13) w.usec(frame && s->spec.rate ? uint64_t{s->tlength} / frame * 1000000 / s->spec.rate : 0);
      end_command(c, m);
      return;
    }
    case kUpdatePlaybackStreamProplist: {
      uint32_t channel = 0, mode = 0;
      Properties props(allocator_);
      if (!t.u32(&channel) || !t.u32(&mode) || !t.proplist(&props)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      if (mode > 2) [[unlikely]] return send_error(c, tag, kErrInvalid);
      graph_.update_node(s->node, props, mode == 0 ? Properties::Mode::kReplace : static_cast<Properties::Mode>(mode));
      return send_simple_reply(c, tag);
    }
    case kRemovePlaybackStreamProplist: case kRemoveClientProplist: return send_simple_reply(c, tag);
    case kSetPlaybackStreamName: {
      uint32_t channel = 0;
      StringView name;
      if (!t.u32(&channel) || !t.string(&name)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel);
      if (!s) return send_error(c, tag, kErrNoEntity);
      Properties props(allocator_);
      props.set("media.name", name);
      graph_.update_node(s->node, props, Properties::Mode::kReplace);
      return send_simple_reply(c, tag);
    }
    case kUpdateClientProplist: {
      uint32_t mode = 0;
      Properties props(allocator_);
      if (!t.u32(&mode) || !t.proplist(&props)) [[unlikely]] return invalid();
      if (mode > 2) [[unlikely]] return send_error(c, tag, kErrInvalid);
      c.props.update(props, static_cast<Properties::Mode>(mode));
      graph_.update_client(c.graph_client, props, mode == 0 ? Properties::Mode::kReplace : static_cast<Properties::Mode>(mode));
      return send_simple_reply(c, tag);
    }
    case kGetServerInfo: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      w.string("PulseAudio (on PipeWire 1.4.0, TheoryCraftOS)");
      w.string("15.0.0");
      w.string("root");
      w.string("theorycraft");
      w.sample_spec(SampleSpec{pulse::kS16Le, 2, hardware::kAudioSampleRate});
      w.string(kSinkName);
      if (source) w.string(kSourceName);
      else if (graph_.mixer()) w.string(kMonitorName);      // (no microphone: the monitor, as pipewire-pulse does)
      else w.string_null();
      w.u32(0x7c05ae11);
      if (c.version >= 15) w.channel_map(default_map(2));
      end_command(c, m);
      return;
    }
    case kLookupSink: {
      StringView name;
      if (!t.string(&name)) [[unlikely]] return invalid();
      const uint32_t found = find_sink(pulse::kInvalidIndex, name, false);
      if (!found) return send_error(c, tag, kErrNoEntity);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter(c.outbox).u32(found);
      end_command(c, m);
      return;
    }
    case kGetSinkInfo: {
      uint32_t index = 0;
      StringView name;
      bool null_name = true;
      if (!t.u32(&index) || !t.string(&name, &null_name)) [[unlikely]] return invalid();
      const uint32_t found = find_sink(index, name, null_name);
      if (!found) return send_error(c, tag, kErrNoEntity);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      fill_sink(c, w, found);
      end_command(c, m);
      return;
    }
    case kGetSinkInfoList: {
      // the speakers, then the virtual sinks
      List<uint32_t> virtuals(allocator_);
      graph_.virtual_sinks(&virtuals);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      fill_sink(c, w, sink);
      for (uint32_t v : virtuals) fill_sink(c, w, v);
      end_command(c, m);
      return;
    }
    case kGetSinkInputInfo: case kGetClientInfo: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      bool found = false;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      graph_.visit(index, [&](const GraphObject& o) {
        if (cmd == kGetSinkInputInfo && o.type == ObjectType::Node && o.role == NodeRole::Playback) {
          fill_sink_input(c, w, o);
          found = true;
        } else if (cmd == kGetClientInfo && o.type == ObjectType::Client) {
          fill_client(c, w, o);
          found = true;
        }
      });
      if (!found) {
        c.outbox.truncate(m);
        return send_error(c, tag, kErrNoEntity);
      }
      end_command(c, m);
      return;
    }
    case kGetSinkInputInfoList: case kGetClientInfoList: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      graph_.for_each([&](const GraphObject& o) {
        if (cmd == kGetSinkInputInfoList && o.type == ObjectType::Node && o.role == NodeRole::Playback) fill_sink_input(c, w, o);
        else if (cmd == kGetClientInfoList && o.type == ObjectType::Client) fill_client(c, w, o);
      });
      end_command(c, m);
      return;
    }
    case kGetSourceInfoList: {
      // the microphone, the speakers' monitor, the virtual sinks' monitors, then the virtual sources
      List<uint32_t> virtuals(allocator_), sources(allocator_);
      graph_.virtual_sinks(&virtuals);
      graph_.virtual_sources(&sources);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      if (source) fill_source(c, w, false);
      if (graph_.mixer()) fill_source(c, w, true);
      for (uint32_t v : virtuals) fill_source(c, w, true, v);
      for (uint32_t v : sources) fill_source(c, w, true, v);
      end_command(c, m);
      return;
    }
    case kGetSourceInfo: {
      uint32_t index = 0, of_sink = 0;
      StringView name;
      bool null_name = true, monitor = false;
      if (!t.u32(&index) || !t.string(&name, &null_name)) [[unlikely]] return invalid();
      if (!find_source(index, name, null_name, &monitor, &of_sink)) return send_error(c, tag, kErrNoEntity);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      fill_source(c, w, monitor, of_sink);
      end_command(c, m);
      return;
    }
    case kLookupSource: {
      StringView name;
      bool monitor = false;
      uint32_t of_sink = 0;
      if (!t.string(&name)) [[unlikely]] return invalid();
      if (name.empty() || !find_source(pulse::kInvalidIndex, name, false, &monitor, &of_sink)) return send_error(c, tag, kErrNoEntity);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter(c.outbox).u32(index_of_source(monitor, of_sink));
      end_command(c, m);
      return;
    }
    case kGetSourceOutputInfo: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      bool found = false;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      graph_.visit(index, [&](const GraphObject& o) {
        if (o.type == ObjectType::Node && o.role == NodeRole::Capture) {
          fill_source_output(c, w, o);
          found = true;
        }
      });
      if (!found) {
        c.outbox.truncate(m);
        return send_error(c, tag, kErrNoEntity);
      }
      end_command(c, m);
      return;
    }
    case kGetSourceOutputInfoList: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      graph_.for_each([&](const GraphObject& o) {
        if (o.type == ObjectType::Node && o.role == NodeRole::Capture) fill_source_output(c, w, o);
      });
      end_command(c, m);
      return;
    }
    case kGetModuleInfoList: {
      prune_modules();
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      for (const UniquePointer<Module>& mod : modules_.view()) fill_module(w, c.version, *mod);
      end_command(c, m);
      return;
    }
    case kGetModuleInfo: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      prune_modules();
      for (const UniquePointer<Module>& mod : modules_.view()) {
        if (mod->index != index) continue;
        const uint64_t m = begin_command(c, kReply, tag);
        TagWriter w(c.outbox);
        fill_module(w, c.version, *mod);
        end_command(c, m);
        return;
      }
      return send_error(c, tag, kErrNoEntity);
    }
    case kLoadModule: {
      StringView name, arguments;
      bool null_name = false, null_args = false;
      if (!t.string(&name, &null_name) || !t.string(&arguments, &null_args)) [[unlikely]] return invalid();
      if (null_name) [[unlikely]] return send_error(c, tag, kErrInvalid);
      uint32_t error = 0;
      const uint32_t index = load_module(name, null_args ? StringView() : arguments, &error);
      if (!index) [[unlikely]] return send_error(c, tag, error ? error : kErrInvalid);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter(c.outbox).u32(index);
      end_command(c, m);
      return;
    }
    case kUnloadModule: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      return unload_module(index) ? send_simple_reply(c, tag) : send_error(c, tag, kErrNoEntity);
    }
    case kGetSampleInfoList: case kGetCardInfoList:
      return send_simple_reply(c, tag);
    case kGetSampleInfo: case kGetCardInfo: case kPlaySample: case kRemoveSample:
      return send_error(c, tag, kErrNoEntity);
    case kCreateRecordStream: create_record(c, tag, t); return;
    case kDeleteRecordStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      if (!stream(c, channel, true)) return send_error(c, tag, kErrNoEntity);
      delete_stream(c, channel, false);
      return send_simple_reply(c, tag);
    }
    case kCorkRecordStream: {
      uint32_t channel = 0;
      bool cork = false;
      if (!t.u32(&channel) || !t.boolean(&cork)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      s->corked = cork;
      graph_.set_paused(s->node, cork);
      return send_simple_reply(c, tag);
    }
    case kFlushRecordStream: {
      uint32_t channel = 0;
      if (!t.u32(&channel)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      s->record->flush();
      return send_simple_reply(c, tag);
    }
    case kGetRecordLatency: {
      uint32_t channel = 0, sec = 0, usec = 0;
      if (!t.u32(&channel) || !t.timeval(&sec, &usec)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      const uint64_t waiting = s->record->available_bytes();
      const uint64_t frame = s->spec.frame_size();
      const uint64_t waiting_us = frame && s->spec.rate ? waiting / frame * 1000000 / s->spec.rate : 0;
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      w.usec(0);                                   // monitor latency
      w.usec(kSourceLatencyUs + waiting_us);       // source latency and what waits to be sent
      w.boolean(!s->corked && graph_.has_input());
      w.timeval(sec, usec);
      w.timeval(sec, usec);
      w.s64(static_cast<int64_t>(s->write_index + waiting));      // write index: recorded
      w.s64(static_cast<int64_t>(s->write_index));                // read index: sent
      end_command(c, m);
      return;
    }
    case kSetRecordStreamBufferAttr: {
      uint32_t channel = 0, maxlength = 0, fragsize = 0;
      bool adjust = false, early = false;
      if (!t.u32(&channel) || !t.u32(&maxlength) || !t.u32(&fragsize)) [[unlikely]] return invalid();
      if (c.version >= 13 && !t.boolean(&adjust)) [[unlikely]] return invalid();
      if (c.version >= 14 && !t.boolean(&early)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      const uint32_t frame = s->spec.frame_size();
      if (fragsize != 0xFFFFFFFFu && fragsize) {
        const uint32_t lo = ms_bytes(s->spec, 5), hi = ms_bytes(s->spec, 250);
        s->fragsize = round_frames(fragsize < lo ? lo : fragsize > hi ? hi : fragsize, frame);
      }
      if (maxlength != 0xFFFFFFFFu && maxlength) s->maxlength = round_frames(maxlength < s->fragsize ? s->fragsize : maxlength, frame);
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      w.u32(s->maxlength);
      w.u32(s->fragsize);
      if (c.version >= 13) w.usec(frame && s->spec.rate ? uint64_t{s->fragsize} / frame * 1000000 / s->spec.rate : 0);
      end_command(c, m);
      return;
    }
    case kUpdateRecordStreamProplist: {
      uint32_t channel = 0, mode = 0;
      Properties props(allocator_);
      if (!t.u32(&channel) || !t.u32(&mode) || !t.proplist(&props)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      if (mode > 2) [[unlikely]] return send_error(c, tag, kErrInvalid);
      graph_.update_node(s->node, props, mode == 0 ? Properties::Mode::kReplace : static_cast<Properties::Mode>(mode));
      return send_simple_reply(c, tag);
    }
    case kRemoveRecordStreamProplist: return send_simple_reply(c, tag);
    case kSetRecordStreamName: {
      uint32_t channel = 0;
      StringView name;
      if (!t.u32(&channel) || !t.string(&name)) [[unlikely]] return invalid();
      Stream* s = stream(c, channel, true);
      if (!s) return send_error(c, tag, kErrNoEntity);
      Properties props(allocator_);
      props.set("media.name", name);
      graph_.update_node(s->node, props, Properties::Mode::kReplace);
      return send_simple_reply(c, tag);
    }
    case kSetSourceVolume: case kSetSourceMute: {
      uint32_t index = 0;
      StringView name;
      bool null_name = true, monitor = false;
      if (!t.u32(&index) || !t.string(&name, &null_name)) [[unlikely]] return invalid();
      uint32_t of_sink = 0;
      if (!find_source(index, name, null_name, &monitor, &of_sink)) return send_error(c, tag, kErrNoEntity);
      const bool virtual_source = monitor && graph_.is_virtual_source(of_sink);
      if (monitor && !virtual_source) return send_simple_reply(c, tag);      /* (the monitor has no volume of its own: it is what the sink plays) */
      const uint32_t target = virtual_source ? of_sink : source;      // (a virtual source's volume is what its recorders hear it at)
      float volume = 1.0f;
      bool mute = false;
      graph_.get_volume(target, &volume, &mute);
      if (cmd == kSetSourceVolume) {
        Cvolume v;
        if (!t.cvolume(&v) || v.channels == 0) [[unlikely]] return invalid();
        volume = pulse_volume_to_linear(v.max());
      } else if (!t.boolean(&mute)) [[unlikely]] {
        return invalid();
      }
      graph_.set_volume(target, volume, mute);
      return send_simple_reply(c, tag);
    }
    case kSetSourceOutputVolume: case kSetSourceOutputMute: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      float volume = 1.0f;
      bool mute = false;
      bool source_output = false;      // (a record stream of any kind, the native ones too)
      graph_.visit(index, [&](const GraphObject& o) { source_output = o.type == ObjectType::Node && o.role == NodeRole::Capture; });
      if (!source_output || !graph_.get_volume(index, &volume, &mute)) return send_error(c, tag, kErrNoEntity);
      if (cmd == kSetSourceOutputVolume) {
        Cvolume v;
        if (!t.cvolume(&v) || v.channels == 0) [[unlikely]] return invalid();
        volume = pulse_volume_to_linear(v.max());
      } else if (!t.boolean(&mute)) [[unlikely]] {
        return invalid();
      }
      graph_.set_volume(index, volume, mute);
      return send_simple_reply(c, tag);
    }
    case kKillSourceOutput: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      if (!graph_.record_of(index)) return send_error(c, tag, kErrNoEntity);
      graph_.destroy_node(index, false);
      return send_simple_reply(c, tag);
    }
    case kSubscribe: {
      uint32_t mask = 0;
      if (!t.u32(&mask)) [[unlikely]] return invalid();
      c.subscriptions = mask;
      graph_.snapshot(&c.known);
      return send_simple_reply(c, tag);
    }
    case kSetSinkVolume: case kSetSinkMute: {
      uint32_t index = 0;
      StringView name;
      bool null_name = true;
      if (!t.u32(&index) || !t.string(&name, &null_name)) [[unlikely]] return invalid();
      const uint32_t which = find_sink(index, name, null_name);
      if (!which) return send_error(c, tag, kErrNoEntity);
      float volume = 1.0f;
      bool mute = false;
      graph_.get_volume(which, &volume, &mute);
      if (cmd == kSetSinkVolume) {
        Cvolume v;
        if (!t.cvolume(&v) || v.channels == 0) [[unlikely]] return invalid();
        volume = pulse_volume_to_linear(v.max());
      } else if (!t.boolean(&mute)) [[unlikely]] {
        return invalid();
      }
      graph_.set_volume(which, volume, mute);
      return send_simple_reply(c, tag);
    }
    case kSetSinkInputVolume: case kSetSinkInputMute: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      float volume = 1.0f;
      bool mute = false;
      bool sink_input = false;      // (a playing stream of any kind; not the sink, the source or a record stream)
      graph_.visit(index, [&](const GraphObject& o) { sink_input = o.type == ObjectType::Node && o.role == NodeRole::Playback; });
      if (!sink_input || !graph_.get_volume(index, &volume, &mute)) return send_error(c, tag, kErrNoEntity);
      if (cmd == kSetSinkInputVolume) {
        Cvolume v;
        if (!t.cvolume(&v) || v.channels == 0) [[unlikely]] return invalid();
        // (two channels or more: the first two are front left and right, a balance; pavucontrol's balance slider)
        if (v.channels >= 2) graph_.set_balance(index, pulse_volume_to_linear(v.values[0]), pulse_volume_to_linear(v.values[1]), mute);
        else graph_.set_volume(index, pulse_volume_to_linear(v.max()), mute);
        return send_simple_reply(c, tag);
      } else if (!t.boolean(&mute)) [[unlikely]] {
        return invalid();
      }
      graph_.set_volume(index, volume, mute);
      return send_simple_reply(c, tag);
    }
    case kKillSinkInput: {
      uint32_t index = 0;
      if (!t.u32(&index)) [[unlikely]] return invalid();
      if (index == sink || !graph_.playback_of(index)) return send_error(c, tag, kErrNoEntity);
      graph_.destroy_node(index, false);
      return send_simple_reply(c, tag);
    }
    case kSetDefaultSink: case kSuspendSink: case kSetDefaultSource: case kSuspendSource: return send_simple_reply(c, tag);
    case kStat: {
      const uint64_t m = begin_command(c, kReply, tag);
      TagWriter w(c.outbox);
      for (int i = 0; i < 5; ++i) w.u32(0);
      end_command(c, m);
      return;
    }
    case kExtension: return extension(c, tag, t);
    case kCreateUploadStream: case kUpdatePlaybackStreamSampleRate: case kUpdateRecordStreamSampleRate: case kMoveSinkInput:
    case kMoveSourceOutput: case kSetSinkPort: case kSetSourcePort: case kSetCardProfile: case kSendObjectMessage:
      return send_error(c, tag, kErrNotSupported);
    case kExit: case kKillClient: return send_error(c, tag, kErrAccess);
    default: return send_error(c, tag, kErrCommand);
  }
}

void PulseServer::create_playback(Client& c, uint32_t tag, TagReader& t) {
  SampleSpec spec;
  ChannelMap map;
  Cvolume volume;
  uint32_t sink_index = 0, maxlength = 0, tlength = 0, prebuf = 0, minreq = 0, syncid = 0;
  StringView sink_name, legacy_name;
  bool corked = false, b = false, muted = false, volume_set = false, muted_set = false;
  Properties props(allocator_);
  auto invalid = [&] { send_error(c, tag, kErrProtocol); };
  if (c.version < 13 && !t.string(&legacy_name)) [[unlikely]] return invalid();
  if (!t.sample_spec(&spec) || !t.channel_map(&map) || !t.u32(&sink_index) || !t.string(&sink_name) || !t.u32(&maxlength) || !t.boolean(&corked) ||
      !t.u32(&tlength) || !t.u32(&prebuf) || !t.u32(&minreq) || !t.u32(&syncid) || !t.cvolume(&volume)) [[unlikely]]
    return invalid();
  if (c.version >= 12)
    for (int i = 0; i < 7; ++i)      // no_remap, no_remix, fix_format, fix_rate, fix_channels, no_move, variable_rate
      if (!t.boolean(&b)) [[unlikely]] return invalid();
  if (c.version >= 13 && (!t.boolean(&muted) || !t.boolean(&b) || !t.proplist(&props))) [[unlikely]] return invalid();      // muted, adjust_latency, proplist
  if (c.version >= 14 && (!t.boolean(&volume_set) || !t.boolean(&b))) [[unlikely]] return invalid();      // volume_set, early_requests
  if (c.version >= 15 && (!t.boolean(&muted_set) || !t.boolean(&b) || !t.boolean(&b))) [[unlikely]] return invalid();      // muted_set, dont_inhibit_auto_suspend, fail_on_suspend
  if (c.version >= 17 && !t.boolean(&b)) [[unlikely]] return invalid();      // relative_volume
  if (c.version >= 18 && !t.boolean(&b)) [[unlikely]] return invalid();      // passthrough
  if (c.version >= 21) {
    uint8_t formats = 0;
    if (!t.u8(&formats)) [[unlikely]] return invalid();
    for (uint8_t i = 0; i < formats; ++i) {
      uint8_t encoding = 0;
      Properties fp(allocator_);
      if (!t.format_info(&encoding, &fp)) [[unlikely]] return invalid();
    }
  }
  if (c.version < 13 && !legacy_name.empty()) props.set("media.name", legacy_name);
  if (!spec.valid()) [[unlikely]] return send_error(c, tag, kErrInvalid);
  if (map.channels == 0) map = default_map(spec.channels);
  if (map.channels != spec.channels) [[unlikely]] return send_error(c, tag, kErrInvalid);
  // the speakers, or a virtual sink the stream names
  const uint32_t to_sink = sink_index == pulse::kInvalidIndex && sink_name.empty() ? graph_.sink_id() : find_sink(sink_index, sink_name, sink_name.empty());
  if (!to_sink) return send_error(c, tag, kErrNoEntity);
  const uint32_t target = to_sink == graph_.sink_id() ? 0 : to_sink;
  PcmFormat format;
  if (!to_pcm_format(spec, &format)) [[unlikely]] return send_error(c, tag, kErrNotSupported);
  if (c.streams.count() >= kMaxStreamsPerClient) [[unlikely]] return send_error(c, tag, kErrTooLarge);

  // the client's own properties go to its streams too (application.name, .icon_name, ...)
  props.update(c.props, Properties::Mode::kMerge);
  props.set("client.api", "pipewire-pulse");
  SharedPointer<PlaybackStream> playback;
  const uint32_t node = graph_.create_playback(c.graph_client, format, props, &playback, target);
  if (!node) [[unlikely]] return send_error(c, tag, kErrTooLarge);

  UniquePointer<Stream> s = UniquePointer<Stream>::make(allocator_, allocator_);
  if (!s) [[unlikely]] {
    graph_.destroy_node(node);
    return send_error(c, tag, kErrTooLarge);
  }
  const uint32_t frame = spec.frame_size();
  s->channel = c.next_channel++;
  s->node = node;
  s->playback = playback;
  s->spec = spec;
  s->map = map;
  const uint32_t lo = ms_bytes(spec, 20), hi = ms_bytes(spec, 2000);
  s->tlength = round_frames(tlength == 0xFFFFFFFFu || tlength == 0 ? ms_bytes(spec, 200) : (tlength < lo ? lo : tlength > hi ? hi : tlength), frame);
  s->minreq = round_frames(minreq == 0xFFFFFFFFu || minreq == 0 ? s->tlength / 4 : (minreq > s->tlength / 2 ? s->tlength / 2 : minreq), frame);
  s->prebuf = prebuf == 0xFFFFFFFFu ? s->minreq : (prebuf > s->tlength ? s->tlength : prebuf);
  s->maxlength = maxlength == 0xFFFFFFFFu || maxlength < s->tlength ? s->tlength * 4 : maxlength;
  if (s->maxlength > kMaxPacket) s->maxlength = kMaxPacket < s->tlength ? s->tlength : kMaxPacket;
  s->requested = s->tlength;
  s->corked = corked;
  if (corked) graph_.set_paused(node, true);
  float linear = 1.0f;
  bool mute_now = false;
  graph_.get_volume(node, &linear, &mute_now);
  if ((c.version < 14 || volume_set) && volume.channels > 0) linear = pulse_volume_to_linear(volume.max());
  if (c.version < 15 || muted_set) mute_now = muted;
  graph_.set_volume(node, linear, mute_now);

  const uint64_t m = begin_command(c, kReply, tag);
  TagWriter w(c.outbox);
  w.u32(s->channel);
  w.u32(node);
  w.u32(s->requested);
  if (c.version >= 9) {
    w.u32(s->maxlength);
    w.u32(s->tlength);
    w.u32(s->prebuf);
    w.u32(s->minreq);
  }
  if (c.version >= 12) {
    w.sample_spec(spec);
    w.channel_map(map);
    w.u32(to_sink);
    if (target) {
      bool named = false;
      graph_.visit(target, [&](const GraphObject& o) { w.string(o.props.get("node.name")); named = true; });
      if (!named) w.string_null();
    } else {
      w.string(kSinkName);
    }
    w.boolean(false);
  }
  if (c.version >= 13) w.usec(uint64_t{s->tlength} / frame * 1000000 / spec.rate);
  if (c.version >= 21) {
    Properties none(allocator_);
    w.format_info(1, none);      // PCM
  }
  end_command(c, m);
  if (!c.streams.push_back(util::move(s))) graph_.destroy_node(node);
}

void PulseServer::create_record(Client& c, uint32_t tag, TagReader& t) {
  SampleSpec spec;
  ChannelMap map;
  Cvolume volume;
  uint32_t source_index = 0, maxlength = 0, fragsize = 0, direct_on_input = 0;
  StringView source_name, legacy_name;
  bool corked = false, b = false, muted = false, volume_set = false, muted_set = false;
  Properties props(allocator_);
  auto invalid = [&] { send_error(c, tag, kErrProtocol); };
  if (c.version < 13 && !t.string(&legacy_name)) [[unlikely]] return invalid();
  if (!t.sample_spec(&spec) || !t.channel_map(&map) || !t.u32(&source_index) || !t.string(&source_name) || !t.u32(&maxlength) || !t.boolean(&corked) ||
      !t.u32(&fragsize)) [[unlikely]]
    return invalid();
  if (c.version >= 12)
    for (int i = 0; i < 7; ++i)      // no_remap, no_remix, fix_format, fix_rate, fix_channels, no_move, variable_rate
      if (!t.boolean(&b)) [[unlikely]] return invalid();
  if (c.version >= 13 && (!t.boolean(&b) || !t.boolean(&b) || !t.proplist(&props) || !t.u32(&direct_on_input))) [[unlikely]]
    return invalid();      // peak_detect, adjust_latency, proplist, direct_on_input
  if (c.version >= 14 && !t.boolean(&b)) [[unlikely]] return invalid();      // early_requests
  if (c.version >= 15 && (!t.boolean(&b) || !t.boolean(&b))) [[unlikely]] return invalid();      // dont_inhibit_auto_suspend, fail_on_suspend
  if (c.version >= 22) {
    uint8_t formats = 0;
    if (!t.u8(&formats)) [[unlikely]] return invalid();
    for (uint8_t i = 0; i < formats; ++i) {
      uint8_t encoding = 0;
      Properties fp(allocator_);
      if (!t.format_info(&encoding, &fp)) [[unlikely]] return invalid();
    }
    if (!t.cvolume(&volume) || !t.boolean(&muted) || !t.boolean(&volume_set) || !t.boolean(&muted_set) || !t.boolean(&b) || !t.boolean(&b)) [[unlikely]]
      return invalid();      // volume, muted, volume_set, muted_set, relative_volume, passthrough
  }
  if (c.version < 13 && !legacy_name.empty()) props.set("media.name", legacy_name);
  if (!spec.valid()) [[unlikely]] return send_error(c, tag, kErrInvalid);
  if (map.channels == 0) map = default_map(spec.channels);
  if (map.channels != spec.channels) [[unlikely]] return send_error(c, tag, kErrInvalid);
  bool monitor = false;
  uint32_t of_sink = 0;
  if (!find_source(source_index == pulse::kInvalidIndex && source_name.empty() ? graph_.source_id() : source_index, source_name, source_name.empty(), &monitor,
                   &of_sink)) {
    // (no source given and no microphone: the monitor)
    if (!(source_index == pulse::kInvalidIndex && source_name.empty() && graph_.mixer())) return send_error(c, tag, kErrNoEntity);
    monitor = true;
  }
  if (!monitor || !of_sink) of_sink = graph_.sink_id();
  const uint32_t from_virtual = monitor && of_sink != graph_.sink_id() ? of_sink : 0;
  const bool from_virtual_source = from_virtual && graph_.is_virtual_source(from_virtual);
  const uint32_t source = index_of_source(monitor, of_sink);
  if (direct_on_input != pulse::kInvalidIndex && direct_on_input != 0) [[unlikely]] return send_error(c, tag, kErrNotSupported);      // (recording one stream's output)
  PcmFormat format;
  if (!to_pcm_format(spec, &format)) [[unlikely]] return send_error(c, tag, kErrNotSupported);
  if (c.streams.count() >= kMaxStreamsPerClient) [[unlikely]] return send_error(c, tag, kErrTooLarge);

  props.update(c.props, Properties::Mode::kMerge);
  props.set("client.api", "pipewire-pulse");
  SharedPointer<RecordStream> record;
  const uint32_t node = graph_.create_record(c.graph_client, format, props, &record, monitor, from_virtual);
  if (!node) [[unlikely]] return send_error(c, tag, kErrTooLarge);
  UniquePointer<Stream> s = UniquePointer<Stream>::make(allocator_, allocator_);
  if (!s) [[unlikely]] {
    graph_.destroy_node(node);
    return send_error(c, tag, kErrTooLarge);
  }
  const uint32_t frame = spec.frame_size();
  s->channel = c.next_channel++;
  s->node = node;
  s->record = record;
  s->spec = spec;
  s->map = map;
  const uint32_t lo = ms_bytes(spec, 5), hi = ms_bytes(spec, 250);
  s->fragsize = round_frames(fragsize == 0xFFFFFFFFu || fragsize == 0 ? ms_bytes(spec, 50) : (fragsize < lo ? lo : fragsize > hi ? hi : fragsize), frame);
  const uint32_t ring = ms_bytes(spec, 500);
  s->maxlength = round_frames(maxlength == 0xFFFFFFFFu || maxlength < s->fragsize ? (ring > s->fragsize ? ring : s->fragsize) : maxlength, frame);
  s->corked = corked;
  if (corked) graph_.set_paused(node, true);
  float linear = 1.0f;
  bool mute_now = false;
  graph_.get_volume(node, &linear, &mute_now);
  if (c.version >= 22 && volume_set && volume.channels > 0) linear = pulse_volume_to_linear(volume.max());
  if (c.version >= 22 && muted_set) mute_now = muted;
  graph_.set_volume(node, linear, mute_now);

  const uint64_t m = begin_command(c, kReply, tag);
  TagWriter w(c.outbox);
  w.u32(s->channel);
  w.u32(node);
  if (c.version >= 9) {
    w.u32(s->maxlength);
    w.u32(s->fragsize);
  }
  if (c.version >= 12) {
    w.sample_spec(spec);
    w.channel_map(map);
    w.u32(source);
    if (from_virtual) {
      bool named = false;
      graph_.visit(from_virtual, [&](const GraphObject& o) {
        String monitor_name(allocator_);
        monitor_name.append(o.props.get("node.name"));
        if (!from_virtual_source) monitor_name.append(".monitor");      // (a virtual source is named as it is)
        w.string(monitor_name.view());
        named = true;
      });
      if (!named) w.string_null();
    } else {
      w.string(monitor ? kMonitorName : kSourceName);
    }
    w.boolean(false);
  }
  if (c.version >= 13) w.usec(kSourceLatencyUs);
  if (c.version >= 22) {
    Properties none(allocator_);
    w.format_info(1, none);      // PCM
  }
  end_command(c, m);
  if (!c.streams.push_back(util::move(s))) graph_.destroy_node(node);
}

void PulseServer::send_recorded(Client& c, Stream& s) {
  if (s.corked || !s.record) return;
  const uint64_t frame = s.spec.frame_size();
  for (uint32_t n = 0; n < kMaxFragmentsPerTick; ++n) {
    // a client that does not read gets no more: the microphone's ring drops the oldest audio instead of the outbox growing
    if (c.outbox.size() > kMaxOutbox / 2) return;
    if (s.record->available_bytes() < s.fragsize) return;
    const uint64_t start = c.outbox.size();
    if (!c.outbox.put_zeros(kDescriptorSize + uint64_t{s.fragsize})) return;
    ByteView all = c.outbox.writable_view();
    const uint32_t got = s.record->read(all.subview(start + kDescriptorSize, s.fragsize));
    const uint32_t whole = frame ? static_cast<uint32_t>(got - got % frame) : got;
    if (whole == 0) {
      c.outbox.truncate(start);
      return;
    }
    c.outbox.truncate(start + kDescriptorSize + whole);
    ByteView d = c.outbox.writable_view();
    put_be32(d, start, whole);
    put_be32(d, start + 4, s.channel);      // (offset 0, flags 0: PA_SEEK_RELATIVE)
    s.write_index += whole;
  }
}

void PulseServer::delete_stream(Client& c, uint32_t channel, bool killed) {
  for (uint64_t i = 0; i < c.streams.count(); ++i) {
    Stream& s = *c.streams[i];
    if (s.channel != channel) continue;
    if (killed) {
      const uint64_t m = begin_command(c, s.record ? kRecordStreamKilled : kPlaybackStreamKilled, kTagNone);
      TagWriter(c.outbox).u32(channel);
      end_command(c, m);
    } else {
      graph_.destroy_node(s.node, false);
    }
    c.streams.remove_at(i);
    return;
  }
}

// ---- audio and flow control ------------------------------------------------------------------------------------------------------------------------

void PulseServer::audio(Client& c, uint32_t channel, ConstByteView data) {
  Stream* s = stream(c, channel);
  if (!s) return;      // (a stream that was just deleted: its last packets are dropped)
  const uint64_t frame = s->spec.frame_size();
  const uint64_t held = s->pending.size() - s->pending_offset;
  if (held + data.size() > uint64_t{s->maxlength} + s->tlength) {
    // more than it was allowed to send: what does not fit is dropped (PulseAudio does the same)
    const uint64_t room = uint64_t{s->maxlength} + s->tlength > held ? uint64_t{s->maxlength} + s->tlength - held : 0;
    data = data.first(room - room % (frame ? frame : 1));
  }
  // keep the pending buffer short: what was taken goes first
  if (s->pending_offset > 0 && s->pending_offset * 2 >= s->pending.size()) {
    drop_front(s->pending, s->pending_offset);
    s->pending_offset = 0;
  }
  if (!s->pending.append(data)) return;
  s->write_index += data.size();
  s->requested = s->requested > data.size() ? s->requested - data.size() : 0;
  feed(*s);
}

void PulseServer::feed(Stream& s) {
  while (s.pending_offset < s.pending.size()) {
    const uint32_t taken = s.playback->write(s.pending.view().subview(s.pending_offset));
    if (taken == 0) break;
    s.pending_offset += taken;
  }
  if (s.pending_offset == s.pending.size()) {
    s.pending.clear();
    s.pending_offset = 0;
  }
}

void PulseServer::flow(Client& c, Stream& s) {
  feed(s);
  if (!s.started && s.playback->played_bytes() > 0) {
    s.started = true;
    if (c.version >= 13) {
      const uint64_t m = begin_command(c, kStarted, kTagNone);
      TagWriter(c.outbox).u32(s.channel);
      end_command(c, m);
    }
  }
  const uint64_t held = s.pending.size() - s.pending_offset;
  const uint64_t buffered = held + s.playback->buffered_bytes();
  if (!s.corked && s.tlength > buffered + s.requested) {
    uint64_t missing = s.tlength - buffered - s.requested;
    const uint64_t frame = s.spec.frame_size();
    if (frame) missing -= missing % frame;
    if (missing >= s.minreq) {
      const uint64_t m = begin_command(c, kRequest, kTagNone);
      TagWriter w(c.outbox);
      w.u32(s.channel);
      w.u32(static_cast<uint32_t>(missing));
      end_command(c, m);
      s.requested += missing;
    }
  }
  if (s.drains.count() && held == 0 && s.playback->drained()) {
    for (uint32_t tag : s.drains) send_simple_reply(c, tag);
    s.drains.clear();
  }
}

// ---- introspection ---------------------------------------------------------------------------------------------------------------------------------

void PulseServer::fill_sink(Client& c, TagWriter& w, uint32_t sink) {
  graph_.visit(sink, [&](const GraphObject& o) {
    // the speakers, or a virtual sink (its node.name, "<name>.monitor" its monitor)
    const bool is_virtual = o.role == NodeRole::Virtual;
    const uint32_t channels = is_virtual && o.format.channels == 1 ? 1 : 2;
    String name(allocator_), monitor(allocator_);
    if (is_virtual) {
      name.append(o.props.get("node.name"));
      monitor.append(o.props.get("node.name"));
      monitor.append(".monitor");
    } else {
      name.append(kSinkName);
      monitor.append(kMonitorName);
    }
    w.u32(o.id);
    w.string(name.view());
    w.string(o.props.get("node.description"));
    w.sample_spec(SampleSpec{pulse::kS16Le, uint8_t(channels), is_virtual ? o.format.rate : hardware::kAudioSampleRate});
    w.channel_map(default_map(channels));
    w.u32(is_virtual ? module_of(o.id) : pulse::kInvalidIndex);      // module
    w.cvolume(flat_volume(channels, linear_to_pulse_volume(o.volume)));
    w.boolean(o.mute);
    w.u32(o.id | kMonitorFlag);       // monitor source
    w.string(monitor.view());
    w.usec(kSinkLatencyUs);
    w.string(is_virtual ? "tcos-null-sink" : "tcos-mixer");
    w.u32(kSinkFlags);
    if (c.version >= 13) {
      w.proplist(o.props);
      w.usec(kSinkLatencyUs);
    }
    if (c.version >= 15) {
      w.volume(pulse::kVolumeNorm);      // base volume
      w.u32(o.state == kNodeStateRunning ? kSinkStateRunning : kSinkStateIdle);
      w.u32(pulse::kVolumeNorm + 1);     // volume steps
      w.u32(pulse::kInvalidIndex);       // card
    }
    if (c.version >= 16) {
      w.u32(0);      // ports
      w.string_null();
    }
    if (c.version >= 21) {
      w.u8(1);
      Properties none(allocator_);
      w.format_info(1, none);
    }
  });
}

void PulseServer::fill_sink_input(Client& c, TagWriter& w, const GraphObject& o) {
  const SampleSpec spec = to_spec(o.format);
  w.u32(o.id);
  w.string(o.props.get("media.name"));
  w.u32(pulse::kInvalidIndex);      // module
  w.u32(o.client ? o.client : pulse::kInvalidIndex);
  w.u32(o.target ? o.target : graph_.sink_id());      // (a virtual sink it plays into, else the speakers)
  w.sample_spec(spec);
  w.channel_map(default_map(spec.channels));
  Cvolume volume = flat_volume(spec.channels, linear_to_pulse_volume(o.volume));
  if (spec.channels >= 2) {
    volume.values[0] = linear_to_pulse_volume(o.volume * o.balance_left);
    volume.values[1] = linear_to_pulse_volume(o.volume * o.balance_right);
  }
  w.cvolume(volume);
  w.usec(kSinkLatencyUs);
  w.usec(kSinkLatencyUs);
  w.string("speex-float-1");
  w.string(o.origin == Origin::Windows ? "tcos-winmm" : o.origin == Origin::Native ? "tcos-native" : "protocol-pulse");
  if (c.version >= 11) w.boolean(o.mute);
  if (c.version >= 13) w.proplist(o.props);
  if (c.version >= 19) w.boolean(o.state != kNodeStateRunning);
  if (c.version >= 20) {
    w.boolean(true);
    w.boolean(true);
  }
  if (c.version >= 21) {
    Properties none(allocator_);
    w.format_info(1, none);
  }
}

void PulseServer::fill_source(Client& c, TagWriter& w, bool monitor, uint32_t of_sink) {
  if (!of_sink) of_sink = graph_.sink_id();
  graph_.visit(monitor ? of_sink : graph_.source_id(), [&](const GraphObject& o) {
    const bool is_virtual = o.role == NodeRole::Virtual;
    // (a virtual source is shown as a source of its own: its name, its volume, a monitor of nothing)
    const bool own = !monitor || (is_virtual && o.virtual_source);
    String sink_name(allocator_), monitor_name(allocator_);
    sink_name.append(is_virtual ? o.props.get("node.name") : StringView(kSinkName));
    monitor_name.append(sink_name.view());
    monitor_name.append(".monitor");
    String description(allocator_);
    if (!own) description.append("Monitor of ");
    description.append(o.props.get("node.description"));
    w.u32(own ? o.id : o.id | kMonitorFlag);
    w.string(own ? (is_virtual ? o.props.get("node.name") : StringView(kSourceName)) : monitor_name.view());
    w.string(description.view());
    // (a virtual sink's monitor holds the sink's own rate and channels)
    const bool shaped = monitor && is_virtual;      // (a virtual source the same)
    const uint8_t channels = shaped && o.format.channels == 1 ? 1 : 2;
    w.sample_spec(SampleSpec{pulse::kS16Le, channels, shaped ? o.format.rate : hardware::kAudioSampleRate});
    w.channel_map(default_map(channels));
    w.u32(shaped ? module_of(o.id) : pulse::kInvalidIndex);      // module
    w.cvolume(flat_volume(channels, own ? linear_to_pulse_volume(o.volume) : pulse::kVolumeNorm));
    w.boolean(own ? o.mute : false);
    if (!own) {
      w.u32(o.id);                    // monitor of sink
      w.string(sink_name.view());
    } else {
      w.u32(pulse::kInvalidIndex);    // a microphone: monitor of nothing
      w.string_null();
    }
    w.usec(kSourceLatencyUs);
    w.string(is_virtual && o.virtual_source ? "tcos-null-source" : monitor ? "tcos-mixer" : "tcos-capture");
    // (the monitor: latency only, no volume or hardware of its own; a virtual source: latency and a volume of its own, no hardware)
    w.u32(is_virtual && o.virtual_source ? 0x2u | 0x20u : monitor ? 0x2u : kSinkFlags);
    if (c.version >= 13) {
      if (!own) {
        Properties props(allocator_);
        props.set("device.class", "monitor");
        props.set("device.description", description.view());
        props.set("node.name", monitor_name.view());
        props.set("media.class", "Audio/Source");
        w.proplist(props);
      } else {
        w.proplist(o.props);
      }
      w.usec(kSourceLatencyUs);
    }
    if (c.version >= 15) {
      w.volume(pulse::kVolumeNorm);
      const uint32_t state = monitor || is_virtual ? (o.state == kNodeStateRunning ? kSinkStateRunning : kSinkStateIdle)
                                     : (o.state == kNodeStateRunning ? kSinkStateRunning : o.state == kNodeStateSuspended ? kSinkStateSuspended : kSinkStateIdle);
      w.u32(state);
      w.u32(pulse::kVolumeNorm + 1);
      w.u32(pulse::kInvalidIndex);
    }
    if (c.version >= 16) {
      w.u32(0);
      w.string_null();
    }
    if (c.version >= 22) {
      w.u8(1);
      Properties none(allocator_);
      w.format_info(1, none);
    }
  });
}

void PulseServer::fill_source_output(Client& c, TagWriter& w, const GraphObject& o) {
  const SampleSpec spec = to_spec(o.format);
  w.u32(o.id);
  w.string(o.props.get("media.name"));
  w.u32(pulse::kInvalidIndex);      // module
  w.u32(o.client ? o.client : pulse::kInvalidIndex);
  // (inside the graph's lock: the node itself says whether it records a virtual source)
  w.u32(!o.monitor ? graph_.source_id() : o.virtual_source ? o.target : (o.target ? o.target : graph_.sink_id()) | kMonitorFlag);
  w.sample_spec(spec);
  w.channel_map(default_map(spec.channels));
  w.usec(kSourceLatencyUs);
  w.usec(kSourceLatencyUs);
  w.string("speex-float-1");
  w.string(o.origin == Origin::Windows ? "tcos-winmm" : o.origin == Origin::Native ? "tcos-native" : "protocol-pulse");
  if (c.version >= 13) w.proplist(o.props);
  if (c.version >= 19) w.boolean(o.state != kNodeStateRunning);
  if (c.version >= 22) {
    w.cvolume(flat_volume(spec.channels, linear_to_pulse_volume(o.volume)));
    w.boolean(o.mute);
    w.boolean(true);      // has volume
    w.boolean(true);      // volume writable
    Properties none(allocator_);
    w.format_info(1, none);
  }
}

void PulseServer::fill_client(Client& c, TagWriter& w, const GraphObject& o) {
  w.u32(o.id);
  w.string(o.props.get("application.name"));
  w.u32(pulse::kInvalidIndex);
  w.string(o.props.get("pipewire.protocol"));
  if (c.version >= 13) w.proplist(o.props);
}

void PulseServer::send_subscription_events(Client& c) {
  // facility (pulse/def.h: sink 0, sink input 2, client 5) and the masks that enable them
  constexpr uint32_t kSink = 0, kSource = 1, kSinkInput = 2, kSourceOutput = 3, kClientFacility = 5, kNew = 0x00, kChange = 0x10, kRemove = 0x20;
  auto facility_of = [&](const GraphEntry& e, uint32_t* out) {
    if (e.type == ObjectType::Client) *out = kClientFacility;
    else if (e.type != ObjectType::Node) return false;
    else if (e.role == NodeRole::Virtual) *out = e.virtual_source ? kSource : kSink;      // (a virtual sink: a sink; a virtual source: a source)
    else if (e.role == NodeRole::Sink) *out = kSink;
    else if (e.role == NodeRole::Source) *out = kSource;
    else if (e.role == NodeRole::Playback) *out = kSinkInput;
    else if (e.role == NodeRole::Capture) *out = kSourceOutput;
    else return false;
    return (c.subscriptions & (1u << *out)) != 0;
  };
  auto event = [&](uint32_t facility, uint32_t type, uint32_t index) {
    const uint64_t m = begin_command(c, kSubscribeEvent, kTagNone);
    TagWriter w(c.outbox);
    w.u32(facility | type);
    w.u32(index);
    end_command(c, m);
  };
  const ArrayView<const GraphEntry> was = c.known.view(), now = snapshot_.view();
  uint64_t i = 0, j = 0;
  uint32_t facility = 0;
  while (i < was.size() || j < now.size()) {
    if (j >= now.size() || (i < was.size() && was[i].id < now[j].id)) {
      if (facility_of(was[i], &facility)) event(facility, kRemove, was[i].id);
      ++i;
    } else if (i >= was.size() || now[j].id < was[i].id) {
      if (facility_of(now[j], &facility)) event(facility, kNew, now[j].id);
      ++j;
    } else {
      if (now[j].changed != was[i].changed && facility_of(now[j], &facility)) event(facility, kChange, now[j].id);
      ++i;
      ++j;
    }
  }
  c.known.clear();
  for (const GraphEntry& e : now) c.known.push_back(e);
}

void PulseServer::tick() {
  graph_.refresh();
  for (UniquePointer<Module>& m : modules_.view()) {      // (the modules' loopbacks: what was recorded on to where it goes)
    for (UniquePointer<Loopback>& loop : m->loops.view()) loop->pump();
    if (m->echo) m->echo->pump();
    if (m->rtp_send) m->rtp_send->pump(graph_.now_ns());
    if (m->rtp_recv) m->rtp_recv->pump(graph_.now_ns());
    if (m->pipe_sink) m->pipe_sink->pump();
    if (m->pipe_source) m->pipe_source->pump();
  }
  if (restore_ && restore_->tick(graph_.now_ns())) send_restore_events();
  const bool changed = graph_.serial() != last_serial_;
  if (changed) {
    last_serial_ = graph_.serial();
    graph_.snapshot(&snapshot_);
  }
  for (UniquePointer<Client>& p : clients_.view()) {
    Client& c = *p;
    if (c.closing) continue;
    // streams whose node is gone (killed from another client, pactl kill-sink-input)
    for (uint64_t i = c.streams.count(); i > 0; --i) {
      Stream& s = *c.streams[i - 1];
      if (s.record ? !graph_.record_of(s.node) : !graph_.playback_of(s.node)) delete_stream(c, s.channel, true);
    }
    for (UniquePointer<Stream>& s : c.streams.view()) {
      if (s->record) send_recorded(c, *s);
      else flow(c, *s);
    }
    if (changed && c.subscriptions) send_subscription_events(c);
    if (c.outbox.size() > kMaxOutbox) c.closing = true;
  }
}

}  // namespace pipewire
