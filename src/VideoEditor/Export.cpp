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

#include "VideoEditor/Export.hpp"

namespace videoedit {

namespace {

constexpr uint32_t kAacBlock = 1024;
constexpr uint32_t kWavHeader = 44;

void put_le32(uint8_t* p, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

}  // namespace

const char* export_status_text(ExportStatus status) {
  switch (status) {
    case ExportStatus::Ok: return "";
    case ExportStatus::Empty: return "There is nothing to export: the timeline is empty.";
    case ExportStatus::NoEncoder: return "This machine cannot encode video of this size, or sound at this sample rate.";
    case ExportStatus::OutOfMemory: return "There is not enough memory.";
    case ExportStatus::WriteFailed: return "The file could not be written. The disk may be full.";
    case ExportStatus::TooLong: return "The sound is too long for a WAV file (4 GB at most).";
    case ExportStatus::BadSettings: return "The export settings are not valid.";
  }
  return "";
}

Exporter::Exporter(allocators::IAllocator& allocator, const MediaServices& services, media::IByteSink& sink)
    : allocator_(allocator),
      sink_(sink),
      project_(allocator),
      renderer_(allocator, services),
      canvas_(allocator),
      aac_(allocator),
      writer_(sink, allocator),
      sample_(allocator),
      sps_(allocator),
      pps_(allocator),
      asc_(allocator),
      held_(allocator),
      held_sizes_(allocator),
      pcm_(allocator),
      wav_(allocator) {}

Exporter::~Exporter() = default;

ExportStatus Exporter::begin(const Project& project, const ExportSettings& settings) {
  if (settings.quality < 1 || settings.quality > 100 || settings.first < 0 || settings.end < 0 || settings.audio_bitrate < 16000 ||
      settings.audio_bitrate > 512000 || static_cast<uint8_t>(settings.format) > 1) [[unlikely]]
    return ExportStatus::BadSettings;
  String copy(allocator_);
  if (!project.to_xml(&copy)) [[unlikely]] return ExportStatus::OutOfMemory;
  const Status read = project_.from_xml(copy.view());
  if (read != Status::Ok) [[unlikely]] return read == Status::OutOfMemory ? ExportStatus::OutOfMemory : ExportStatus::BadSettings;
  settings_ = settings;
  first_ = settings.first;
  end_ = settings.end ? settings.end : project_.duration();
  if (end_ <= first_) return ExportStatus::Empty;
  at_ = first_;
  const ProjectSettings& s = project_.settings();
  if (settings.format == ExportFormat::Wav) {
    const uint8_t header[kWavHeader] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
    uint8_t h[kWavHeader];
    for (uint32_t i = 0; i < kWavHeader; ++i) h[i] = i < sizeof(header) ? header[i] : 0;
    put_le32(h + 24, s.sample_rate);
    put_le32(h + 28, s.sample_rate * 4);
    h[32] = 4;    // block align
    h[34] = 16;   // bits
    h[36] = 'd', h[37] = 'a', h[38] = 't', h[39] = 'a';
    if (!sink_.write(0, ConstByteView(h, kWavHeader))) return ExportStatus::WriteFailed;
    return ExportStatus::Ok;
  }
  if (!canvas_.resize(uint64_t{s.width} * s.height)) [[unlikely]] return ExportStatus::OutOfMemory;
  hardware::SystemVideoCodecs* codecs = renderer_.sources().services().codecs;
  if (!codecs) return ExportStatus::NoEncoder;
  hardware::EncoderConfig config;
  config.codec = hardware::VideoCodec::H264;
  config.width = s.width;
  config.height = s.height;
  config.input = hardware::PixelFormat::Bgra8888;
  config.fps_numerator = s.fps_num;
  config.fps_denominator = s.fps_den;
  config.quality = settings.quality;
  const uint32_t two_seconds = 2 * s.fps_num / s.fps_den;   // a picture to start from every two seconds
  config.keyframe_interval = two_seconds ? two_seconds : 1;
  config.b_frames = 0;   // (the pictures come out in the order they go in: the file needs no reordering table)
  encoder_ = codecs->create_encoder(config);
  if (!encoder_) return ExportStatus::NoEncoder;
  if (settings.sound) {
    if (!aac_.init(s.sample_rate, 2, settings.audio_bitrate) || !aac_.audio_specific_config(&asc_)) return ExportStatus::NoEncoder;
  }
  return ExportStatus::Ok;
}

ExportStatus Exporter::start_file(ConstByteView sps, ConstByteView pps) {
  const ProjectSettings& s = project_.settings();
  ByteBuffer avcc(allocator_);
  if (!media::make_avcc(sps, pps, &avcc)) [[unlikely]] return ExportStatus::NoEncoder;
  video_track_ = writer_.add_video_track(s.width, s.height, s.fps_num, s.fps_den, avcc.view());
  if (video_track_ == media::Mp4Writer::kNoTrack) [[unlikely]] return ExportStatus::BadSettings;
  if (settings_.sound) {
    audio_track_ = writer_.add_audio_track(s.sample_rate, 2, asc_.view(), settings_.audio_bitrate, media::AacEncoder::delay_frames());
    if (audio_track_ == media::Mp4Writer::kNoTrack) [[unlikely]] return ExportStatus::BadSettings;
  }
  if (!writer_.begin()) return ExportStatus::WriteFailed;
  started_ = true;
  return ExportStatus::Ok;
}

ExportStatus Exporter::video_packets() {
  hardware::VideoPacket packet;
  while (encoder_->receive(&packet)) {
    sample_.clear();
    if (!media::annexb_to_avcc(packet.data, &sample_, &sps_, &pps_)) [[unlikely]] return ExportStatus::NoEncoder;
    if (!started_) {
      if (sps_.size() == 0 || pps_.size() == 0) [[unlikely]] return ExportStatus::NoEncoder;   // (the first picture must carry the parameter sets)
      const ExportStatus s = start_file(sps_.view(), pps_.view());
      if (s != ExportStatus::Ok) [[unlikely]] return s;
      // The sound encoded before the file began.
      uint64_t at = 0;
      for (const uint32_t size : held_sizes_) {
        if (!writer_.add_sample(audio_track_, held_.view().subview(at, size), true)) [[unlikely]] return ExportStatus::WriteFailed;
        at += size;
      }
      held_.clear();
      held_sizes_.clear();
    }
    if (sample_.size() == 0) continue;   // (only parameter sets)
    if (!writer_.add_sample(video_track_, sample_.view(), packet.keyframe)) [[unlikely]] return ExportStatus::WriteFailed;
  }
  return ExportStatus::Ok;
}

// Encodes the whole blocks of the sound waiting in pcm_ (and with `final`, the rest, padded with silence).
ExportStatus Exporter::encode_sound(bool final) {
  uint64_t frames = pcm_.count() / 2;
  if (final) {
    // AAC gives its sound one block late: a block of silence more brings the last of it out; then up to a whole block.
    const uint64_t total = frames + kAacBlock;
    const uint64_t padded = (total + kAacBlock - 1) / kAacBlock * kAacBlock;
    if (!pcm_.resize(padded * 2)) [[unlikely]] return ExportStatus::OutOfMemory;
    pcm_.view().subview(frames * 2).fill(0);
    frames = padded;
  }
  const uint64_t blocks = frames / kAacBlock;
  ByteBuffer block(allocator_);
  for (uint64_t b = 0; b < blocks; ++b) {
    block.clear();
    if (!aac_.encode_block(pcm_.view().subview(b * kAacBlock * 2, kAacBlock * 2), &block)) [[unlikely]] return ExportStatus::OutOfMemory;
    if (started_) {
      if (!writer_.add_sample(audio_track_, block.view(), true)) [[unlikely]] return ExportStatus::WriteFailed;
    } else if (!held_.append(block.view()) || !held_sizes_.push_back(static_cast<uint32_t>(block.size()))) [[unlikely]] {
      return ExportStatus::OutOfMemory;
    }
  }
  // What is left of the last block waits for the next frame.
  const uint64_t used = blocks * kAacBlock * 2, rest = pcm_.count() - used;
  for (uint64_t i = 0; i < rest; ++i) pcm_[i] = pcm_[used + i];
  if (!pcm_.resize(rest)) [[unlikely]] return ExportStatus::OutOfMemory;
  return ExportStatus::Ok;
}

ExportStatus Exporter::sound_for(int64_t frame) {
  const int64_t from = sample_of_frame(project_, frame), to = sample_of_frame(project_, frame + 1);
  const uint64_t count = static_cast<uint64_t>(to - from) * 2;
  const uint64_t old = pcm_.count();
  if (!pcm_.resize(old + count)) [[unlikely]] return ExportStatus::OutOfMemory;
  if (!renderer_.render_sound(project_, from, pcm_.view().subview(old, count))) [[unlikely]] return ExportStatus::OutOfMemory;
  missing_ += renderer_.missing();
  return ExportStatus::Ok;
}

ExportStatus Exporter::step() {
  if (done_ || failed_) [[unlikely]] return failed_ ? ExportStatus::BadSettings : ExportStatus::Ok;
  auto fail = [&](ExportStatus s) {
    failed_ = true;
    return s;
  };
  const ProjectSettings& s = project_.settings();
  if (at_ >= end_) {
    const ExportStatus f = finish();
    if (f != ExportStatus::Ok) [[unlikely]] return fail(f);
    done_ = true;
    return ExportStatus::Ok;
  }
  if (settings_.format == ExportFormat::Wav) {
    pcm_.clear();
    ExportStatus r = sound_for(at_);
    if (r != ExportStatus::Ok) [[unlikely]] return fail(r);
    const uint64_t bytes = pcm_.count() * 2;
    if (wav_bytes_ + bytes > UINT32_MAX - kWavHeader) [[unlikely]] return fail(ExportStatus::TooLong);
    wav_.clear();
    for (const int16_t v : pcm_) {
      if (!wav_.put8(static_cast<uint8_t>(v)) || !wav_.put8(static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8))) [[unlikely]] return fail(ExportStatus::OutOfMemory);
    }
    if (!sink_.write(kWavHeader + wav_bytes_, wav_.view())) [[unlikely]] return fail(ExportStatus::WriteFailed);
    wav_bytes_ += bytes;
    ++at_;
    return ExportStatus::Ok;
  }
  graphics::Surface canvas;
  canvas.pixels = canvas_.view();
  canvas.width = canvas.pitch = s.width;
  canvas.height = s.height;
  if (!renderer_.render_frame(project_, at_, canvas)) [[unlikely]] return fail(ExportStatus::OutOfMemory);
  missing_ += renderer_.missing();
  hardware::VideoFrame frame;
  frame.format = {s.width, s.height, hardware::PixelFormat::Bgra8888};
  const ConstByteView bytes = words_as_bytes(ArrayView<const uint32_t>(canvas_.view()));
  frame.plane[0] = bytes.data();
  frame.stride[0] = s.width * 4;
  frame.pts_us = project_.frame_to_us(at_ - first_);
  for (uint32_t tries = 0;; ++tries) {
    const hardware::SubmitResult r = encoder_->submit(frame);
    if (r == hardware::SubmitResult::Accepted) break;
    if (r == hardware::SubmitResult::Invalid || tries > 0) [[unlikely]] return fail(ExportStatus::NoEncoder);
    const ExportStatus drained = video_packets();   // (Full: what it holds goes out first)
    if (drained != ExportStatus::Ok) [[unlikely]] return fail(drained);
  }
  ExportStatus r = video_packets();
  if (r != ExportStatus::Ok) [[unlikely]] return fail(r);
  if (settings_.sound) {
    r = sound_for(at_);
    if (r == ExportStatus::Ok) r = encode_sound(false);
    if (r != ExportStatus::Ok) [[unlikely]] return fail(r);
  }
  ++at_;
  return ExportStatus::Ok;
}

ExportStatus Exporter::finish() {
  if (settings_.format == ExportFormat::Wav) {
    uint8_t size[4];
    put_le32(size, static_cast<uint32_t>(wav_bytes_ + kWavHeader - 8));
    if (!sink_.write(4, ConstByteView(size, 4))) return ExportStatus::WriteFailed;
    put_le32(size, static_cast<uint32_t>(wav_bytes_));
    if (!sink_.write(40, ConstByteView(size, 4))) return ExportStatus::WriteFailed;
    return ExportStatus::Ok;
  }
  encoder_->flush();
  ExportStatus r = video_packets();
  if (r != ExportStatus::Ok) return r;
  if (!started_) [[unlikely]] return ExportStatus::NoEncoder;   // (the encoder gave no picture at all)
  if (settings_.sound) {
    r = encode_sound(true);
    if (r != ExportStatus::Ok) return r;
  }
  return writer_.finish() ? ExportStatus::Ok : ExportStatus::WriteFailed;
}

}  // namespace videoedit
