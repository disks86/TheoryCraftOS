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

#include "Document/Pdf/Reader/PdfImage.hpp"

#include "Document/Pdf/Reader/ImageDecoders.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"

namespace document::pdf {

namespace {

// The samples of a picture, a row at a time from the top, as pixels.
class Source {
 public:
  Source(File& file) : file_(file), allocator_(file.allocator()), data_(allocator_), expanded_(allocator_), row_(allocator_), table_(allocator_), jpeg_(allocator_), jp2_(allocator_) {}

  bool no_memory = false;
  uint32_t width = 0, height = 0;
  bool stencil = false, interpolate = false;
  Object mask, soft_mask;
  bool own_alpha = false;   // JPEG 2000 with opacity of its own

  // `part`: which one: the picture itself, or a mask (whose colour space is grey whatever it says).
  bool open(const Object& object, const ConstByteView* raw, const Dictionary* resources, bool gray, uint32_t show_width, uint32_t show_height);
  // Multiplied by the alpha, as far as the picture itself says what that is.
  void row(uint32_t y, ArrayView<uint32_t> out);

 private:
  bool open_jpeg(const Object& parameters);
  bool prepare_colors(const Dictionary* d, bool gray);
  uint32_t color(const uint16_t* samples);

  File& file_;
  allocators::IAllocator& allocator_;
  ByteBuffer data_, expanded_;   // as the filters left it; out of a fax or JBIG2
  ConstByteView bytes_;          // whichever of them holds the samples
  List<uint8_t> row_;
  SharedPointer<ColorSpace> space_;
  uint32_t components_ = 1, bits_ = 8;
  uint64_t stride_ = 0;
  List<uint32_t> table_;   // one component: the colour of every value; several: what was converted lately
  bool direct_ = false;    // samples are red, green and blue
  double low_[ColorSpace::kMaxComponents] = {}, step_[ColorSpace::kMaxComponents] = {};
  bool keyed_ = false;
  uint32_t key_low_[ColorSpace::kMaxComponents] = {}, key_high_[ColorSpace::kMaxComponents] = {};
  hardware::JpegDecoder jpeg_;
  Jpeg2000Image jp2_;
  enum class From : uint8_t { Data, Jpeg, Jpeg2000 } from_ = From::Data;
  enum class Transform : uint8_t { None, Ycc, Ycck } transform_ = Transform::None;
};

constexpr uint64_t kColorCache = 1u << 13;   // pairs of samples and colour

bool Source::open_jpeg(const Object& parameters) {
  if (!jpeg_.decode(data_.view(), true)) return false;
  from_ = From::Jpeg;
  width = jpeg_.width();
  height = jpeg_.height();
  components_ = jpeg_.component_count();
  bits_ = 8;
  stride_ = uint64_t{width} * components_;
  int64_t convert = file_.get(parameters.as_dictionary(), "ColorTransform").as_int(-1);
  if (jpeg_.adobe_transform() >= 0) convert = jpeg_.adobe_transform();
  else if (components_ == 3 && jpeg_.component_id(0) == 'R' && jpeg_.component_id(1) == 'G' && jpeg_.component_id(2) == 'B') convert = 0;
  if (convert < 0) convert = components_ == 3;
  transform_ = convert == 0 ? Transform::None : components_ == 3 ? Transform::Ycc : components_ == 4 ? Transform::Ycck : Transform::None;
  data_.clear();
  if (!row_.resize(stride_)) [[unlikely]] return !(no_memory = true);
  return true;
}

bool Source::open(const Object& object, const ConstByteView* raw, const Dictionary* resources, bool gray, uint32_t show_width, uint32_t show_height) {
  const Dictionary* d = object.as_dictionary();
  if (!d) return false;
  const int64_t w = file_.get(d, "Width", "W").as_int(), h = file_.get(d, "Height", "H").as_int();
  stencil = !gray && file_.get(d, "ImageMask", "IM").as_bool();
  interpolate = file_.get(d, "Interpolate", "I").as_bool();
  ImageCodec codec = ImageCodec::None;
  Object parameters;
  const bool decoded = raw ? file_.decode(d, *raw, &data_, &codec, &parameters) : file_.decode(object, &data_, &codec, &parameters);
  if (!decoded) [[unlikely]] return !(no_memory = true);
  if (codec != ImageCodec::Jpeg && codec != ImageCodec::Jpeg2000) {
    if (w <= 0 || h <= 0 || w > 1 << 24 || h > 1 << 24 || static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > kMaxImagePixels) return false;
    width = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
  }
  bits_ = static_cast<uint32_t>(file_.get(d, "BitsPerComponent", "BPC").as_int(stencil ? 1 : 8));
  if (stencil) bits_ = 1;
  if (bits_ != 1 && bits_ != 2 && bits_ != 4 && bits_ != 8 && bits_ != 16) return false;
  Object space = file_.get(d, "ColorSpace", "CS");
  if (!gray && !stencil && !space.is_null()) space_ = ColorSpace::parse(file_, space, resources);
  components_ = space_ ? space_->components() : 1;
  bytes_ = data_.view();
  switch (codec) {
    case ImageCodec::None: break;
    case ImageCodec::Jpeg:
      if (!open_jpeg(parameters)) return false;
      break;
    case ImageCodec::CcittFax: {
      const Dictionary* p = parameters.as_dictionary();
      FaxParameters fax;
      fax.k = static_cast<int32_t>(file_.get(p, "K").as_int() > 0 ? 1 : file_.get(p, "K").as_int() < 0 ? -1 : 0);
      fax.byte_align = file_.get(p, "EncodedByteAlign").as_bool();
      fax.end_of_block = file_.get(p, "EndOfBlock").as_bool(true);
      fax.black_is_one = file_.get(p, "BlackIs1").as_bool();
      const int64_t columns = file_.get(p, "Columns").as_int(1728), rows = file_.get(p, "Rows").as_int(0);
      if (columns < 1 || columns > 1 << 20) return false;
      fax.columns = static_cast<uint32_t>(columns);
      fax.rows = rows > 0 && rows < 1 << 24 ? static_cast<uint32_t>(rows) : height;
      if (!decode_fax(data_.view(), fax, &expanded_)) [[unlikely]] return !(no_memory = true);
      // (rows as wide as the filter says, which had better be what the picture says)
      stride_ = (uint64_t{fax.columns} + 7) / 8;
      bytes_ = expanded_.view();
      bits_ = 1;
      components_ = 1;
      break;
    }
    case ImageCodec::Jbig2: {
      ByteBuffer globals(allocator_);
      const Object shared = file_.get(parameters.as_dictionary(), "JBIG2Globals");
      if (shared.is_stream() && !file_.decode(shared, &globals)) [[unlikely]] return !(no_memory = true);
      if (!decode_jbig2(allocator_, globals.view(), data_.view(), width, height, &expanded_)) return false;
      for (uint8_t& b : expanded_.writable_view()) b = static_cast<uint8_t>(~b);   // black is 0 here
      bytes_ = expanded_.view();
      bits_ = 1;
      components_ = 1;
      break;
    }
    case ImageCodec::Jpeg2000: {
      uint32_t reduce = 0;
      while (reduce < 5 && show_width != 0 && show_height != 0 && w > 0 && h > 0 && (static_cast<uint64_t>(w) >> (reduce + 1)) >= show_width && (static_cast<uint64_t>(h) >> (reduce + 1)) >= show_height) ++reduce;
      if (!decode_jpeg2000(allocator_, data_.view(), reduce, &jp2_)) return false;
      from_ = From::Jpeg2000;
      width = jp2_.width;
      height = jp2_.height;
      bits_ = 8;
      data_.clear();
      const uint32_t colors = jp2_.components - (jp2_.alpha >= 0);
      if (!space_ && !stencil) {
        // What the file says, as long as it has the components for that.
        using Colors = Jpeg2000Image::Colors;
        uint32_t wanted = jp2_.colors == Colors::Gray ? 1 : jp2_.colors == Colors::Rgb || jp2_.colors == Colors::Ycc ? 3 : colors == 4 ? 4 : colors < 3 ? 1 : 3;
        if (gray || wanted > jp2_.components) wanted = 1;
        space_ = ColorSpace::device(allocator_, wanted);
        if (!space_) [[unlikely]] return !(no_memory = true);
        components_ = space_->components();
        if (jp2_.colors == Jpeg2000Image::Colors::Ycc && components_ == 3) transform_ = Transform::Ycc;
      }
      if (components_ > jp2_.components) return false;
      own_alpha = jp2_.alpha >= 0 && !gray && file_.get(d, "SMaskInData").as_int() != 0;
      stride_ = uint64_t{width} * components_;
      if (!row_.resize(stride_)) [[unlikely]] return !(no_memory = true);
      break;
    }
  }
  if (width == 0 || height == 0) return false;
  if (stride_ == 0) stride_ = (uint64_t{width} * components_ * bits_ + 7) / 8;
  if (!gray && !stencil && !raw) {
    mask = file_.get(d, "Mask");
    soft_mask = file_.get(d, "SMask");
  }
  return prepare_colors(d, gray);
}

bool Source::prepare_colors(const Dictionary* d, bool gray) {
  const double full = static_cast<double>((1u << bits_) - 1);
  const Object decode = file_.get(d, "Decode", "D");
  const Array* a = decode.as_array();
  if (stencil) {
    // 0 is painted, unless /Decode turns it round.
    const bool turned = a && file_.get(a, 0).as_number() > 0.5;
    if (!table_.resize(2)) [[unlikely]] return !(no_memory = true);
    table_[turned ? 1 : 0] = 0xFF000000u;
    return true;
  }
  if (!space_ || space_->components() != components_ || space_->kind() == ColorSpace::Kind::Pattern) {
    if (components_ == 2) return false;
    space_ = ColorSpace::device(allocator_, components_);
    if (!space_) return false;
  }
  bool plain = true;
  for (uint32_t i = 0; i < components_; ++i) {
    double low = 0, high = 1;
    space_->default_decode(i, bits_, &low, &high);
    if (a && a->count() >= 2 * uint64_t{components_}) {
      const double l = file_.get(a, 2 * uint64_t{i}).as_number(), h = file_.get(a, 2 * uint64_t{i} + 1).as_number();
      plain &= l == low && h == high;
      low = l;
      high = h;
    }
    low_[i] = low;
    step_[i] = (high - low) / full;
  }
  if (!gray && mask.is_array()) {
    keyed_ = true;
    for (uint32_t i = 0; i < components_; ++i) {
      const int64_t l = file_.get(mask.as_array(), 2 * uint64_t{i}).as_int(), h = file_.get(mask.as_array(), 2 * uint64_t{i} + 1).as_int(-1);
      key_low_[i] = l < 0 ? 0 : static_cast<uint32_t>(l);
      key_high_[i] = h < 0 ? 0 : static_cast<uint32_t>(h);
      if (h < 0) keyed_ = false;
    }
  }
  direct_ = plain && space_->kind() == ColorSpace::Kind::Rgb && bits_ == 8 && !keyed_;
  if (components_ == 1 && bits_ <= 8) {
    const uint32_t values = 1u << bits_;
    if (!table_.resize(values)) [[unlikely]] return !(no_memory = true);
    for (uint32_t v = 0; v < values; ++v) {
      const double c = low_[0] + v * step_[0];
      table_[v] = keyed_ && v >= key_low_[0] && v <= key_high_[0] ? 0 : 0xFF000000u | space_->to_rgb(&c);
    }
  } else if (!direct_) {
    if (!table_.resize(kColorCache * 2)) [[unlikely]] return !(no_memory = true);
  }
  return true;
}

// 0xFFRRGGBB of one pixel of several samples.
uint32_t Source::color(const uint16_t* samples) {
  uint64_t slot = 0;
  uint32_t packed = 0;
  const bool cached = components_ <= 4 && bits_ <= 8;
  if (cached) {
    for (uint32_t i = 0; i < components_; ++i) packed = packed << 8 | samples[i];
    slot = (packed * 2654435761u >> 19) * 2;
    if (table_[slot + 1] >> 24 != 0 && table_[slot] == packed) return table_[slot + 1];
  }
  double c[ColorSpace::kMaxComponents];
  for (uint32_t i = 0; i < components_; ++i) c[i] = low_[i] + samples[i] * step_[i];
  const uint32_t rgb = 0xFF000000u | space_->to_rgb(c);
  if (cached) {
    table_[slot] = packed;
    table_[slot + 1] = rgb;
  }
  return rgb;
}

void Source::row(uint32_t y, ArrayView<uint32_t> out) {
  ConstByteView samples;
  if (from_ == From::Jpeg) {
    (void)jpeg_.output_components(y, row_.view());
  } else if (from_ == From::Jpeg2000) {
    const uint64_t at = uint64_t{y} * width * jp2_.components;
    for (uint32_t x = 0; x < width; ++x)
      for (uint32_t c = 0; c < components_; ++c) row_[uint64_t{x} * components_ + c] = jp2_.samples[at + uint64_t{x} * jp2_.components + c];
    // (numbers of colours are not to be scaled)
    if (jp2_.bits < 8 && space_ && space_->kind() == ColorSpace::Kind::Indexed)
      for (uint8_t& v : row_.view()) v = static_cast<uint8_t>((v * ((1u << jp2_.bits) - 1) + 127) / 255);
  }
  if (transform_ != Transform::None) {
    const ArrayView<uint8_t> r = row_.view();
    const auto clamp = [](int32_t v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (uint64_t i = 0; i + components_ <= r.size(); i += components_) {
      const int32_t l = r[i], u = r[i + 1] - 128, v = r[i + 2] - 128;
      const uint8_t red = clamp(l + ((91881 * v + 32768) >> 16)), green = clamp(l - ((22554 * u + 46802 * v + 32768) >> 16)), blue = clamp(l + ((116130 * u + 32768) >> 16));
      const uint8_t inks = transform_ == Transform::Ycck ? 255 : 0;   // (what comes out of the conversion of YCCK is what the inks leave)
      r[i] = red ^ inks;
      r[i + 1] = green ^ inks;
      r[i + 2] = blue ^ inks;
    }
  }
  if (from_ != From::Data) samples = row_.view();
  else if (uint64_t{y} * stride_ < bytes_.size()) samples = bytes_.dropped(uint64_t{y} * stride_).at_most(stride_);
  const auto sample = [&](uint64_t i) -> uint32_t {   // the i-th of the row; what is missing at the end of damaged data is 0
    if (bits_ == 8) return i < samples.size() ? samples[i] : 0;
    if (bits_ == 16) return 2 * i + 1 < samples.size() ? uint32_t{samples[2 * i]} << 8 | samples[2 * i + 1] : 0;
    const uint64_t bit = i * bits_;
    return bit / 8 < samples.size() ? samples[bit / 8] >> (8 - bits_ - bit % 8) & ((1u << bits_) - 1) : 0;
  };
  if (samples.empty()) {   // the data ended before: nothing is painted
    out.fill(0);
    return;
  }
  if (components_ == 1 && bits_ <= 8) {
    for (uint32_t x = 0; x < width; ++x) out[x] = table_[sample(x)];
  } else if (direct_) {
    for (uint32_t x = 0; x < width; ++x) out[x] = 0xFF000000u | sample(uint64_t{x} * 3) << 16 | sample(uint64_t{x} * 3 + 1) << 8 | sample(uint64_t{x} * 3 + 2);
  } else {
    uint16_t s[ColorSpace::kMaxComponents];
    for (uint32_t x = 0; x < width; ++x) {
      bool masked = keyed_;
      for (uint32_t c = 0; c < components_; ++c) {
        const uint32_t v = sample(uint64_t{x} * components_ + c);
        s[c] = static_cast<uint16_t>(v);
        masked &= v >= key_low_[c] && v <= key_high_[c];
      }
      out[x] = masked ? 0 : color(s);
    }
  }
  if (own_alpha) {
    const uint64_t at = uint64_t{y} * width * jp2_.components + static_cast<uint32_t>(jp2_.alpha);
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t alpha = jp2_.samples[at + uint64_t{x} * jp2_.components];
      out[x] = jp2_.alpha_multiplied ? alpha << 24 | (out[x] & 0xFFFFFF) : premultiply(out[x], alpha);
    }
  }
}

// The picture at another size: smaller by averaging what falls into each pixel, bigger by repeating.
bool resize(Source& source, uint32_t width, uint32_t height, allocators::IAllocator& allocator, List<uint32_t>* out) {
  List<uint32_t> row(allocator);
  List<float> sums(allocator);
  struct Share {
    uint32_t to;      // the pixel this one goes to; the rest goes to the next
    float first, rest;
  };
  List<Share> shares(allocator);
  if (!out->resize(uint64_t{width} * height) || !row.resize(source.width)) [[unlikely]] return false;
  const bool narrower = width < source.width, lower = height < source.height;
  if (!narrower && !lower) {
    uint32_t last = UINT32_MAX;
    for (uint32_t y = 0; y < height; ++y) {
      const uint32_t from = static_cast<uint32_t>(uint64_t{y} * source.height / height);
      if (from != last) source.row(from, row.view());
      last = from;
      const ArrayView<uint32_t> to = out->view().subview(uint64_t{y} * width, width);
      if (width == source.width) (void)to.copy_from(ArrayView<const uint32_t>(row.view()));
      else
        for (uint32_t x = 0; x < width; ++x) to[x] = row[uint64_t{x} * source.width / width];
    }
    return true;
  }
  if (!sums.resize(uint64_t{width} * 4) || !shares.resize(source.width)) [[unlikely]] return false;
  if (narrower) {
    const double by = static_cast<double>(width) / source.width;
    for (uint32_t x = 0; x < source.width; ++x) {
      const double from = x * by, to = (x + 1) * by;
      uint32_t i = static_cast<uint32_t>(from);
      i = i < width ? i : width - 1;
      const double inside = to > i + 1 && i + 1 < width ? i + 1 - from : to - from;
      shares[x] = {i, static_cast<float>(inside), static_cast<float>(to - from - inside)};
    }
  }
  const double down = lower ? static_cast<double>(height) / source.height : 1;
  const uint32_t rows = lower ? source.height : height;
  const auto add = [&](float weight) {
    if (!narrower) {
      for (uint32_t x = 0; x < width; ++x) {
        const uint32_t p = row[uint64_t{x} * source.width / width];
        float* s = sums.view().subview(uint64_t{x} * 4, 4).data();
        for (uint32_t c = 0; c < 4; ++c) s[c] += static_cast<float>(p >> (8 * c) & 255) * weight;
      }
      return;
    }
    const ArrayView<float> all = sums.view();
    for (uint32_t x = 0; x < source.width; ++x) {
      const uint32_t p = row[x];
      if (p == 0) continue;
      const Share& share = shares[x];
      float* s = all.subview(uint64_t{share.to} * 4, 4).data();
      const float w = share.first * weight;
      for (uint32_t c = 0; c < 4; ++c) s[c] += static_cast<float>(p >> (8 * c) & 255) * w;
      if (share.rest > 0) {
        float* next = all.subview((uint64_t{share.to} + 1) * 4, 4).data();
        for (uint32_t c = 0; c < 4; ++c) next[c] += static_cast<float>(p >> (8 * c) & 255) * share.rest * weight;
      }
    }
  };
  uint32_t y = 0;
  const auto flush = [&] {
    const ArrayView<uint32_t> to = out->view().subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x) {
      uint32_t p = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        const float v = sums[uint64_t{x} * 4 + c] + 0.5f;
        p |= (v >= 255 ? 255u : static_cast<uint32_t>(v)) << (8 * c);
      }
      to[x] = p;
    }
    sums.view().fill(0);
    ++y;
  };
  for (uint32_t from = 0; from < rows && y < height; ++from) {
    source.row(lower ? from : static_cast<uint32_t>(uint64_t{from} * source.height / height), row.view());
    const double top = from * down, bottom = (from + 1) * down;
    if (bottom >= y + 1 - 1e-9) {
      add(static_cast<float>(y + 1 - top));
      const double rest = bottom - (y + 1);
      flush();
      if (rest > 1e-9 && y < height) add(static_cast<float>(rest));
    } else {
      add(static_cast<float>(bottom - top));
    }
  }
  if (y < height) flush();
  return true;
}

}  // namespace

SharedPointer<Bitmap> load_image(File& file, const Object& object, const ConstByteView* raw, const Dictionary* resources, uint32_t width, uint32_t height, bool* no_memory) {
  allocators::IAllocator& allocator = file.allocator();
  UniquePointer<Source> source = UniquePointer<Source>::make(allocator, file), mask;
  SharedPointer<Bitmap> bitmap = SharedPointer<Bitmap>::make(allocator, allocator);
  if (!source || !bitmap) [[unlikely]] {
    *no_memory = true;
    return {};
  }
  if (!source->open(object, raw, resources, false, width, height)) {
    *no_memory |= source->no_memory;
    return {};
  }
  Object matte;
  bool hard = false;
  if (!source->own_alpha && (source->soft_mask.is_stream() || source->mask.is_stream())) {
    hard = !source->soft_mask.is_stream();
    const Object& which = hard ? source->mask : source->soft_mask;
    mask = UniquePointer<Source>::make(allocator, file);
    if (!mask) [[unlikely]] {
      *no_memory = true;
      return {};
    }
    if (!mask->open(which, nullptr, resources, !hard, width, height)) {
      *no_memory |= mask->no_memory;
      mask.reset();
    } else if (!hard) {
      matte = file.get(which.as_dictionary(), "Matte");
    }
  }
  const auto size = [](uint32_t shown, uint32_t a, uint32_t b) {
    const uint32_t most = a > b ? a : b;
    return shown == 0 ? 1 : shown < most ? shown : most;
  };
  bitmap->width = size(width, source->width, mask ? mask->width : 0);
  bitmap->height = size(height, source->height, mask ? mask->height : 0);
  bitmap->full_width = source->width;
  bitmap->full_height = source->height;
  bitmap->stencil = source->stencil;
  bitmap->interpolate = source->interpolate;
  if (!resize(*source, bitmap->width, bitmap->height, allocator, &bitmap->pixels)) [[unlikely]] {
    *no_memory = true;
    return {};
  }
  if (!mask) return bitmap;
  List<uint32_t> alpha(allocator);
  if (!resize(*mask, bitmap->width, bitmap->height, allocator, &alpha)) [[unlikely]] {
    *no_memory = true;
    return {};
  }
  uint32_t background = 0;
  bool has_matte = false;
  if (const Array* a = matte.as_array(); a && a->count() >= 1 && a->count() <= 4) {
    // (in the picture's colour space; what it is in the device space of as many components is as near as the pixels here allow)
    if (const SharedPointer<ColorSpace> space = ColorSpace::device(allocator, static_cast<uint32_t>(a->count()))) {
      double c[4] = {};
      for (uint64_t i = 0; i < a->count(); ++i) c[i] = file.get(a, i).as_number();
      background = space->to_rgb(c);
      has_matte = true;
    }
  }
  for (uint64_t i = 0; i < alpha.count(); ++i) {
    // A stencil mask paints where it is 0, which is where its alpha is; a soft one is as opaque as it is bright.
    const uint32_t a = hard ? alpha[i] >> 24 : alpha[i] & 255;
    uint32_t& p = bitmap->pixels[i];
    if (has_matte && a != 0) {   // the colours were mixed with the background already: c = m + (c' - m) / a
      uint32_t rgb = 0;
      for (uint32_t shift = 0; shift < 24; shift += 8) {
        const int32_t m = static_cast<int32_t>(background >> shift & 255), v = m + (static_cast<int32_t>(p >> shift & 255) - m) * 255 / static_cast<int32_t>(a);
        rgb |= static_cast<uint32_t>(v < 0 ? 0 : v > 255 ? 255 : v) << shift;
      }
      p = (p & 0xFF000000u) | rgb;
    }
    p = multiply_255(p >> 24, a) << 24 | (premultiply(p & 0xFFFFFF, a) & 0xFFFFFF);
  }
  return bitmap;
}

// ---- Painting

namespace {

int32_t floor_pixel(double v) {
  v = v < -1e8 ? -1e8 : v > 1e8 ? 1e8 : v;
  const int32_t i = static_cast<int32_t>(v);
  return i > v ? i - 1 : i;
}

struct BitmapPaint final : IPaint {
  const Bitmap* bitmap;
  Matrix from_device;   // to the bitmap's pixels, the top left one at 0, 0
  bool smooth;

  uint32_t at(int32_t x, int32_t y) const {
    const int32_t w = static_cast<int32_t>(bitmap->width), h = static_cast<int32_t>(bitmap->height);
    x = x < 0 ? 0 : x >= w ? w - 1 : x;
    y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return bitmap->pixels[static_cast<uint64_t>(y) * bitmap->width + static_cast<uint64_t>(x)];
  }
  void colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) override {
    for (uint64_t i = 0; i < out.size(); ++i) {
      const Point p = from_device.apply({x0 + static_cast<double>(i) + 0.5, y + 0.5});
      if (!smooth) {
        out[i] = at(floor_pixel(p.x), floor_pixel(p.y));
        continue;
      }
      const double u = p.x - 0.5, v = p.y - 0.5;
      const int32_t ix = floor_pixel(u), iy = floor_pixel(v);
      const uint32_t fx = static_cast<uint32_t>((u - ix) * 256), fy = static_cast<uint32_t>((v - iy) * 256);
      if ((fx | fy) == 0) {
        out[i] = at(ix, iy);
        continue;
      }
      const uint32_t a = at(ix, iy), b = at(ix + 1, iy), c = at(ix, iy + 1), d = at(ix + 1, iy + 1);
      uint32_t r = 0;
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        const uint32_t top = (a >> shift & 255) * (256 - fx) + (b >> shift & 255) * fx, bottom = (c >> shift & 255) * (256 - fx) + (d >> shift & 255) * fx;
        r |= ((top * (256 - fy) + bottom * fy + 32768) >> 16) << shift;
      }
      out[i] = r;
    }
  }
};

bool near_zero(double v, double than) { return (v < 0 ? -v : v) < (than < 0 ? -than : than) * 1e-4 + 1e-9; }
double magnitude(double x, double y) { return xps::xps_sqrt(x * x + y * y); }

// The pixels a picture along the axes covers: every one it touches, so that neighbours leave no seam.
bool upright(const Matrix& m, IRect* out) {
  const bool straight = near_zero(m.m12, m.m11) && near_zero(m.m21, m.m22), turned = near_zero(m.m11, m.m12) && near_zero(m.m22, m.m21);
  if (!straight && !turned) return false;
  const Point a = m.apply({0, 0}), b = m.apply({1, 1});
  *out = {floor_pixel((a.x < b.x ? a.x : b.x) + 0.01), floor_pixel((a.y < b.y ? a.y : b.y) + 0.01), floor_pixel((a.x < b.x ? b.x : a.x) + 0.99), floor_pixel((a.y < b.y ? b.y : a.y) + 0.99)};
  out->x1 += out->x1 <= out->x0;
  out->y1 += out->y1 <= out->y0;
  return true;
}

}  // namespace

void size_on_device(const Matrix& m, uint32_t* width, uint32_t* height) {
  IRect r;
  double w = magnitude(m.m11, m.m12), h = magnitude(m.m21, m.m22);
  if (upright(m, &r)) {
    const bool turned = near_zero(m.m11, m.m12);
    w = turned ? r.y1 - r.y0 : r.x1 - r.x0;
    h = turned ? r.x1 - r.x0 : r.y1 - r.y0;
  }
  const auto whole = [](double v) { return v < 1 ? 1u : v > 1 << 24 ? 1u << 24 : static_cast<uint32_t>(v + 0.999); };
  *width = whole(w);
  *height = whole(h);
}

// How a bitmap gets to the pixels: stretched to whole ones if it lies along them.
struct Placement {
  IRect area;
  bool straight = false, any = false;
  Matrix m;
  BitmapPaint paint;
};
static Placement place(const Canvas& canvas, const Bitmap& bitmap, const Matrix& to_device, const IRect& clip) {
  Placement r;
  Matrix& m = r.m;
  IRect& area = r.area;
  m = to_device;
  if (bitmap.width == 0 || bitmap.height == 0) return r;
  r.straight = upright(to_device, &area);
  if (r.straight) {
    const double w = area.x1 - area.x0, h = area.y1 - area.y0;
    if (near_zero(m.m11, m.m12)) m = {0, m.m12 < 0 ? -h : h, m.m21 < 0 ? -w : w, 0, 0.0 + (m.m21 < 0 ? area.x1 : area.x0), 0.0 + (m.m12 < 0 ? area.y1 : area.y0)};
    else m = {m.m11 < 0 ? -w : w, 0, 0, m.m22 < 0 ? -h : h, 0.0 + (m.m11 < 0 ? area.x1 : area.x0), 0.0 + (m.m22 < 0 ? area.y1 : area.y0)};
  } else {
    Point low = m.apply({0, 0}), high = low;
    for (uint32_t corner = 1; corner < 4; ++corner) {
      const Point p = m.apply({static_cast<double>(corner & 1), static_cast<double>(corner >> 1)});
      low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
      high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
    }
    area = {floor_pixel(low.x), floor_pixel(low.y), floor_pixel(high.x) + 1, floor_pixel(high.y) + 1};
  }
  area = area.intersect(clip).intersect(canvas.bounds());
  r.paint.bitmap = &bitmap;
  // The bitmap's top row is at 1 in the unit square.
  const Matrix pixels_to_unit{1.0 / bitmap.width, 0, 0, -1.0 / bitmap.height, 0, 1};
  r.any = !area.empty() && pixels_to_unit.then(m).invert(&r.paint.from_device);
  const double grown = magnitude(m.m11, m.m12) / bitmap.full_width, taller = magnitude(m.m21, m.m22) / bitmap.full_height;
  r.paint.smooth = bitmap.interpolate || (grown < 4 && taller < 4);
  return r;
}

static bool outline_of(const Matrix& m, xps::Polygons* out) {
  const Point p[4] = {m.apply({0, 0}), m.apply({1, 0}), m.apply({1, 1}), m.apply({0, 1})};
  return out->add_contour(p, 4);
}

bool draw_bitmap(Canvas& canvas, const Bitmap& bitmap, const Matrix& to_device, const PaintState& state, allocators::IAllocator& allocator) {
  Placement p = place(canvas, bitmap, to_device, state.clip.rect);
  if (!p.any) return true;
  if (p.straight) return canvas.fill_rect(p.area, state, 0, &p.paint);
  xps::Polygons corners(allocator);
  return outline_of(p.m, &corners) && canvas.fill(corners, true, state, 0, &p.paint);
}

bool stencil_mask(Canvas& canvas, const Bitmap& bitmap, const Matrix& to_device, const Clip& clip, Mask* mask, allocators::IAllocator& allocator) {
  Placement p = place(canvas, bitmap, to_device, clip.rect);
  List<uint32_t> row(allocator);
  if (!mask->reset(p.any ? p.area : IRect(), 0) || !row.resize(mask->width())) [[unlikely]] return false;
  if (!p.any) return true;
  if (!p.straight) {
    xps::Polygons corners(allocator);
    if (!outline_of(p.m, &corners) || !canvas.rasterize(corners, true, mask)) [[unlikely]] return false;
  }
  for (int32_t y = p.area.y0; y < p.area.y1; ++y) {
    p.paint.colors(y, p.area.x0, row.view());
    const ArrayView<uint8_t> to = mask->row(y);
    for (uint64_t i = 0; i < to.size(); ++i) to[i] = static_cast<uint8_t>(p.straight ? row[i] >> 24 : multiply_255(to[i], row[i] >> 24));
  }
  return true;
}

}  // namespace document::pdf
