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

#include "Document/Pdf/Reader/PdfDocument.hpp"

#include "Document/Pdf/Reader/PdfText.hpp"

namespace document::pdf {

namespace {

bool read_box(File& file, const Object& object, Box* out) {
  const Array* a = object.as_array();
  if (!a || a->count() < 4) return false;
  double v[4];
  for (uint32_t i = 0; i < 4; ++i) {
    v[i] = file.get(a, i).as_number();
    if (!(v[i] > -1e6 && v[i] < 1e6)) return false;
  }
  *out = {v[0] < v[2] ? v[0] : v[2], v[1] < v[3] ? v[1] : v[3], v[0] < v[2] ? v[2] : v[0], v[1] < v[3] ? v[3] : v[1]};
  return out->x1 - out->x0 > 0.01 && out->y1 - out->y0 > 0.01;
}

}  // namespace

// ---- Opening, and the pages

OpenResult PdfDocument::open(StringView password) {
  pages_.clear();
  numbers_.clear();
  const OpenResult result = file_.open(password.bytes());
  if (result != OpenResult::Ok) return result;
  ::Dictionary<uint32_t, bool> seen(allocator_);
  if (!add_pages(file_.catalog()->get("Pages"), {}, 0, &seen)) [[unlikely]] return OpenResult::OutOfMemory;
  if (pages_.count() == 0) {   // a tree that leads nowhere: whatever calls itself a page
    for (uint32_t i = 1; i < file_.object_count(); ++i) {
      const Object o = file_.load(i);
      if (file_.get(o.as_dictionary(), "Type").is_name("Page") && !add_page(o, i, {})) [[unlikely]] return OpenResult::OutOfMemory;
    }
  }
  if (pages_.count() == 0) return OpenResult::Damaged;
  read_visibility();
  return OpenResult::Ok;
}

bool PdfDocument::add_pages(const Object& node, const Inherited& from, uint32_t depth, ::Dictionary<uint32_t, bool>* seen) {
  const uint32_t number = node.as_reference().number;
  if (depth > kMaxDepth || pages_.count() >= kMaxPages) return true;
  if (number != 0) {
    if (seen->contains(number)) return true;
    if (!seen->put(number, true)) [[unlikely]] return false;
  }
  const Object whole = file_.resolve(node);
  const Dictionary* d = whole.as_dictionary();
  if (!d) return true;
  const Object kids = file_.get(d, "Kids");
  if (!kids.is_array() || file_.get(d, "Type").is_name("Page")) return add_page(whole, number, from);
  Inherited mine = from;
  if (const Object v = file_.get(d, "Resources"); !v.is_null()) mine.resources = v;
  if (const Object v = file_.get(d, "MediaBox"); !v.is_null()) mine.media = v;
  if (const Object v = file_.get(d, "CropBox"); !v.is_null()) mine.crop = v;
  if (const Object v = file_.get(d, "Rotate"); !v.is_null()) mine.rotate = v;
  for (uint64_t i = 0; i < kids.as_array()->count(); ++i)
    if (!add_pages((*kids.as_array())[i], mine, depth + 1, seen)) [[unlikely]] return false;
  return true;
}

bool PdfDocument::add_page(const Object& object, uint32_t number, const Inherited& from) {
  const Dictionary* d = object.as_dictionary();
  const auto own = [&](StringView key, const Object& inherited) {
    const Object v = file_.get(d, key);
    return v.is_null() ? inherited : v;
  };
  Page page;
  page.dictionary = object;
  page.resources = own("Resources", from.resources);
  if (!read_box(file_, own("MediaBox", from.media), &page.box)) page.box = {0, 0, 612, 792};
  if (Box crop; read_box(file_, own("CropBox", from.crop), &crop)) {
    const Box both{crop.x0 > page.box.x0 ? crop.x0 : page.box.x0, crop.y0 > page.box.y0 ? crop.y0 : page.box.y0, crop.x1 < page.box.x1 ? crop.x1 : page.box.x1, crop.y1 < page.box.y1 ? crop.y1 : page.box.y1};
    if (both.x1 - both.x0 > 0.01 && both.y1 - both.y0 > 0.01) page.box = both;
  }
  const int64_t turned = own("Rotate", from.rotate).as_int() / 90 % 4;
  page.turned = static_cast<uint32_t>(turned < 0 ? turned + 4 : turned);
  const double unit = file_.get(d, "UserUnit").as_number(1);
  page.unit = unit >= 0.01 && unit <= 1000 ? unit : 1;
  if (number != 0 && !numbers_.contains(number) && !numbers_.put(number, static_cast<uint32_t>(pages_.count()))) [[unlikely]] return false;
  return pages_.push_back(page);
}

void PdfDocument::page_size(uint32_t index, double* width, double* height) const {
  *width = 612;
  *height = 792;
  if (index >= pages_.count()) return;
  const Page& p = pages_[index];
  const double w = (p.box.x1 - p.box.x0) * p.unit, h = (p.box.y1 - p.box.y0) * p.unit;
  *width = p.turned % 2 ? h : w;
  *height = p.turned % 2 ? w : h;
}

Matrix PdfDocument::to_display(const Page& p) const {
  const double u = p.unit;
  switch (p.turned) {
    case 1: return {0, u, u, 0, -p.box.y0 * u, -p.box.x0 * u};
    case 2: return {-u, 0, 0, u, p.box.x1 * u, -p.box.y0 * u};
    case 3: return {0, -u, -u, 0, p.box.y1 * u, p.box.x1 * u};
    default: return {u, 0, 0, -u, -p.box.x0 * u, p.box.y1 * u};
  }
}

bool PdfDocument::render(uint32_t index, double scale, const IRect& area, const ICancel* cancel, Canvas* canvas) {
  if (index >= pages_.count() || area.empty() || !canvas->begin(area.x1 - area.x0, area.y1 - area.y0, 0xFFFFFFFFu)) [[unlikely]] return false;
  const Page page = pages_[index];
  const Matrix m = to_display(page).then(Matrix::scale(scale, scale)).then(Matrix::translate(-area.x0, -area.y0));
  bool incomplete = false;
  {
    UniquePointer<ContentRunner> runner = UniquePointer<ContentRunner>::make(allocator_, file_, cache_, canvas, nullptr, this, cancel);
    if (!runner) [[unlikely]] return false;
    runner->run_page(page.dictionary.as_dictionary()->get("Contents"), page.resources, m);
    incomplete = runner->incomplete() || runner->cancelled();
  }
  draw_annotations(page, m, cancel, canvas, &incomplete);
  return !incomplete;
}

bool PdfDocument::text(uint32_t index, const ICancel* cancel, PageText* out) {
  out->clear();
  if (index >= pages_.count()) return false;
  const Page page = pages_[index];
  UniquePointer<ContentRunner> runner = UniquePointer<ContentRunner>::make(allocator_, file_, cache_, nullptr, out, this, cancel);
  if (!runner) [[unlikely]] return false;
  runner->run_page(page.dictionary.as_dictionary()->get("Contents"), page.resources, to_display(page));
  return !runner->incomplete() && !runner->cancelled() && out->complete();
}

// ---- Optional content (8.11)

void PdfDocument::read_visibility() {
  hidden_.clear();
  const Object properties = file_.get(file_.catalog(), "OCProperties");
  const Object standard = file_.get(properties.as_dictionary(), "D");
  const Dictionary* d = standard.as_dictionary();
  all_hidden_ = file_.get(d, "BaseState").is_name("OFF");
  const auto each = [&](const Object& list, bool hide) {
    if (const Array* a = list.as_array())
      for (uint64_t i = 0; i < a->count(); ++i)
        if (const uint32_t number = (*a)[i].as_reference().number) (void)hidden_.put(number, hide);   // (without memory for it a layer is as the rest are)
  };
  each(file_.get(d, "OFF"), true);
  each(file_.get(d, "ON"), false);
  // What the groups say of themselves about being viewed.
  const Object usage = file_.get(d, "AS");
  for (uint64_t i = 0; usage.is_array() && i < usage.as_array()->count(); ++i) {
    const Object use = file_.get(usage.as_array(), i);
    if (!file_.get(use.as_dictionary(), "Event").is_name("View")) continue;
    const Object groups = file_.get(use.as_dictionary(), "OCGs");
    for (uint64_t k = 0; groups.is_array() && k < groups.as_array()->count(); ++k) {
      const Object& reference = (*groups.as_array())[k];
      const Object group = file_.resolve(reference), says = file_.get(group.as_dictionary(), "Usage"), view = file_.get(says.as_dictionary(), "View"), state = file_.get(view.as_dictionary(), "ViewState");
      if (state.is_name() && reference.is_reference()) (void)hidden_.put(reference.as_reference().number, state.is_name("OFF"));
    }
  }
}

bool PdfDocument::group_visible(const Object& group) {
  const bool* hidden = group.is_reference() ? hidden_.find(group.as_reference().number) : nullptr;
  return !(hidden ? *hidden : all_hidden_);
}

bool PdfDocument::expression(const Object& e, uint32_t depth) {
  const Object whole = file_.resolve(e);
  const Array* a = whole.as_array();
  if (!a) return group_visible(e);
  if (depth > 16) return true;
  const Object op = file_.get(a, 0);
  if (op.is_name("Not")) return !expression((*a)[1], depth + 1);
  const bool all = op.is_name("And");
  for (uint64_t i = 1; i < a->count(); ++i)
    if (expression((*a)[i], depth + 1) != all) return !all;
  return all;
}

bool PdfDocument::visible(const Object& content) {
  const Object whole = file_.resolve(content);
  const Dictionary* d = whole.as_dictionary();
  if (!file_.get(d, "Type").is_name("OCMD")) return group_visible(content);
  if (const Object& e = d->get("VE"); !e.is_null()) return expression(e, 0);
  const Object& groups = d->get("OCGs");
  const Object list = file_.resolve(groups), policy = file_.get(d, "P");
  if (!list.is_array()) return list.is_null() || group_visible(groups);
  uint64_t on = 0, off = 0;
  for (uint64_t i = 0; i < list.as_array()->count(); ++i) {
    const Object& g = (*list.as_array())[i];
    if (file_.resolve(g).is_null()) continue;
    const bool seen = group_visible(g);
    on += seen;
    off += !seen;
  }
  if (on + off == 0) return true;
  return policy.is_name("AllOn") ? off == 0 : policy.is_name("AnyOff") ? off != 0 : policy.is_name("AllOff") ? on == 0 : on != 0;
}

// ---- Annotations (12.5)

void PdfDocument::draw_annotations(const Page& page, const Matrix& m, const ICancel* cancel, Canvas* canvas, bool* incomplete) {
  const Object all = file_.get(page.dictionary.as_dictionary(), "Annots");
  const Array* a = all.as_array();
  for (uint64_t i = 0; a && i < a->count() && !(cancel && cancel->cancelled()); ++i) {
    const Object annotation = file_.get(a, i);
    const Dictionary* d = annotation.as_dictionary();
    const Object kind = file_.get(d, "Subtype");
    constexpr int64_t kHidden = 2, kNoView = 32;
    if (!d || (file_.get(d, "F").as_int() & (kHidden | kNoView)) || kind.is_name("Popup")) continue;
    if (const Object& content = d->get("OC"); !content.is_null() && !visible(content)) continue;
    Object appearances = file_.get(d, "AP"), normal = file_.get(appearances.as_dictionary(), "N");
    if (normal.is_dictionary() && !normal.is_stream()) normal = file_.get(normal.as_dictionary(), file_.get(d, "AS").text_view());
    Box box;
    const bool placed = read_box(file_, file_.get(d, "Rect"), &box);
    UniquePointer<ContentRunner> runner = UniquePointer<ContentRunner>::make(allocator_, file_, cache_, canvas, nullptr, this, cancel);
    if (!runner) [[unlikely]] {
      *incomplete = true;
      return;
    }
    if (normal.is_stream()) {
      if (placed) runner->run_appearance(normal, {box.x0, box.y0, box.x1, box.y1}, m);
    } else if (!appearances.is_dictionary()) {
      ByteBuffer content(allocator_);
      Object resources;
      if (!make_appearance(d, kind.text_view(), &content, &resources)) [[unlikely]] *incomplete = true;
      const Object blend = file_.get(d, "BM");
      runner->run_content(content.view(), resources, m, kind.is_name("Highlight") ? Blend::Multiply : blend_named(blend.text_view()), file_.get(d, "CA").as_number(1));
    }
    *incomplete |= runner->incomplete() || runner->cancelled();
  }
}

// What an annotation without an appearance of its own looks like, as content in the page's space.
bool PdfDocument::make_appearance(const Dictionary* d, StringView kind, ByteBuffer* out, Object* resources) {
  ByteBuffer& content = *out;
  bool ok = true;
  const auto text = [&](StringView s) { ok = ok && content.append(s.bytes()); };
  const auto number = [&](double v) {   // three decimals are enough for a page
    String s(allocator_);
    const int64_t whole = static_cast<int64_t>((v < 0 ? -v : v) * 1000 + 0.5);
    const char decimals[4] = {'.', static_cast<char>('0' + whole / 100 % 10), static_cast<char>('0' + whole / 10 % 10), static_cast<char>('0' + whole % 10)};
    ok = ok && (v >= 0 || s.push_back('-')) && s.append_uint(static_cast<uint64_t>(whole / 1000)) && s.append(StringView(decimals, 4)) && s.push_back(' ') && content.append(s.view().bytes());
  };
  const auto color = [&](const Object& object, bool stroke) {
    const Array* a = object.as_array();
    if (!a || (a->count() != 1 && a->count() != 3 && a->count() != 4)) return false;
    for (uint64_t i = 0; i < a->count(); ++i) number(file_.get(a, i).as_number());
    text(a->count() == 1 ? (stroke ? "G " : "g ") : a->count() == 3 ? (stroke ? "RG " : "rg ") : (stroke ? "K " : "k "));
    return true;
  };
  Box box;
  if (!read_box(file_, file_.get(d, "Rect"), &box)) return true;
  const Object border = file_.get(d, "Border"), style = file_.get(d, "BS"), shade = file_.get(d, "C");
  double width = 1;
  if (border.is_array()) width = file_.get(border.as_array(), 2).as_number();
  if (style.is_dictionary()) width = file_.get(style.as_dictionary(), "W").as_number(1);
  const Object dashes = style.is_dictionary() ? (file_.get(style.as_dictionary(), "S").is_name("D") ? file_.get(style.as_dictionary(), "D") : Object()) : file_.get(border.as_array(), 3);
  const auto pen = [&] {
    number(width);
    text("w ");
    if (const Array* a = dashes.as_array(); a && a->count() != 0) {
      text("[");
      for (uint64_t i = 0; i < a->count() && i < 8; ++i) number(file_.get(a, i).as_number());
      text("] 0 d ");
    } else if (file_.get(style.as_dictionary(), "S").is_name("D")) {
      text("[3] 0 d ");
    }
  };
  const auto points = [&](const Object& list, bool closed) {
    const Array* a = list.as_array();
    for (uint64_t i = 0; a && i + 1 < a->count(); i += 2) {
      number(file_.get(a, i).as_number());
      number(file_.get(a, i + 1).as_number());
      text(i == 0 ? "m " : "l ");
    }
    if (closed) text("h ");
  };
  if (kind.equals("Link")) {
    // Only where the file asks for a frame: most do not mean the one that the standard gives them.
    if (width > 0 && (border.is_array() || style.is_dictionary()) && shade.is_array() && shade.as_array()->count() != 0) {
      (void)color(shade, true);
      pen();
      number(box.x0 + width / 2), number(box.y0 + width / 2), number(box.x1 - box.x0 - width), number(box.y1 - box.y0 - width);
      text("re S");
    }
    return ok;
  }
  if (kind.equals("Highlight") || kind.equals("Underline") || kind.equals("StrikeOut") || kind.equals("Squiggly")) {
    const Object quads = file_.get(d, "QuadPoints");
    const bool fill = kind.equals("Highlight");
    if (!color(shade, !fill)) return ok;
    for (uint64_t i = 0; quads.is_array() && i + 7 < quads.as_array()->count(); i += 8) {
      double p[8];   // top left, top right, bottom left, bottom right (as every program writes them)
      for (uint32_t k = 0; k < 8; ++k) p[k] = file_.get(quads.as_array(), i + k).as_number();
      if (fill) {
        number(p[0]), number(p[1]), text("m "), number(p[2]), number(p[3]), text("l "), number(p[6]), number(p[7]), text("l "), number(p[4]), number(p[5]), text("l h f ");
        continue;
      }
      const double up = kind.equals("StrikeOut") ? 0.45 : 0.08, thick = (p[1] - p[5] < 0 ? p[5] - p[1] : p[1] - p[5]) * 0.06;
      number(thick > 0.3 ? thick : 0.3), text("w ");
      number(p[4] + (p[0] - p[4]) * up), number(p[5] + (p[1] - p[5]) * up), text("m "), number(p[6] + (p[2] - p[6]) * up), number(p[7] + (p[3] - p[7]) * up), text("l S ");
    }
    return ok;
  }
  const bool square = kind.equals("Square"), circle = kind.equals("Circle"), polygon = kind.equals("Polygon"), open = kind.equals("PolyLine") || kind.equals("Line") || kind.equals("Ink");
  if (square || circle || polygon || open) {
    const bool filled = !open && color(file_.get(d, "IC"), false), stroked = color(shade, true) && width > 0;
    if (!filled && !stroked) return ok;
    pen();
    if (square) {
      number(box.x0 + width / 2), number(box.y0 + width / 2), number(box.x1 - box.x0 - width), number(box.y1 - box.y0 - width);
      text("re ");
    } else if (circle) {
      const double rx = (box.x1 - box.x0 - width) / 2, ry = (box.y1 - box.y0 - width) / 2, cx = (box.x0 + box.x1) / 2, cy = (box.y0 + box.y1) / 2, k = 0.5522847498;
      number(cx + rx), number(cy), text("m ");
      const auto quarter = [&](double ax, double ay, double bx, double by) {   // from one end of an axis to the next
        number(cx + rx * (ax + k * bx)), number(cy + ry * (ay + k * by)), number(cx + rx * (bx + k * ax)), number(cy + ry * (by + k * ay)), number(cx + rx * bx), number(cy + ry * by), text("c ");
      };
      quarter(1, 0, 0, 1), quarter(0, 1, -1, 0), quarter(-1, 0, 0, -1), quarter(0, -1, 1, 0);
      text("h ");
    } else if (kind.equals("Ink")) {
      const Object strokes = file_.get(d, "InkList");
      for (uint64_t i = 0; strokes.is_array() && i < strokes.as_array()->count(); ++i) points(file_.get(strokes.as_array(), i), false);
    } else {
      points(file_.get(d, kind.equals("Line") ? "L" : "Vertices"), polygon);
    }
    text(filled && stroked ? "B" : filled ? "f" : "S");
    return ok;
  }
  if (kind.equals("Widget")) {   // a field that was filled in by a program that left the drawing to the viewer
    const auto field = [&](StringView key) {
      const Dictionary* at = d;
      Object holder, value;
      for (uint32_t depth = 0; at && depth < 16; ++depth) {
        value = file_.get(at, key);
        if (!value.is_null()) break;
        holder = file_.get(at, "Parent");
        at = holder.as_dictionary();
      }
      return value;
    };
    const Object form = file_.get(file_.catalog(), "AcroForm"), value = field("V");
    Object appearance = field("DA");
    if (appearance.is_null()) appearance = file_.get(form.as_dictionary(), "DA");
    if (!value.is_string() || !appearance.is_string() || !(field("FT").is_name("Tx") || field("FT").is_name("Ch"))) return ok;
    *resources = file_.get(form.as_dictionary(), "DR");
    const double height = box.y1 - box.y0, size = height * 0.7 < 12 ? height * 0.7 : 12;
    Parser parser(allocator_, appearance.bytes());
    Object o, last, before;
    text("q ");
    number(box.x0), number(box.y0), number(box.x1 - box.x0), number(height), text("re W n BT ");
    double chosen = size;
    while (parser.next(&o, false)) {   // the font with the size 0 means one that fits
      if (o.is_keyword("Tf") && last.as_number() > 0) chosen = last.as_number();
      before = last;
      last = o;
    }
    ok = ok && content.append(appearance.bytes());
    if (before.is_name() || last.is_keyword("Tf") || chosen == size) {
      Parser again(allocator_, appearance.bytes());
      Object font;
      while (again.next(&o, false))
        if (o.is_name()) font = o;
      if (font.is_name()) text(" /"), ok = ok && content.append(font.bytes()), text(" "), number(chosen), text("Tf ");
    }
    number(box.x0 + 2), number(box.y0 + (height - chosen) / 2 + chosen * 0.22), text("Td <");
    constexpr char kDigits[] = "0123456789ABCDEF";
    const ConstByteView said = value.bytes();
    const bool wide = said.size() >= 2 && said[0] == 0xFE && said[1] == 0xFF;
    for (uint64_t i = wide ? 3 : 0; i < said.size(); i += wide ? 2 : 1) {
      const char pair[2] = {kDigits[said[i] >> 4], kDigits[said[i] & 15]};
      text(StringView(pair, 2));
    }
    text("> Tj ET Q");
  }
  return ok;
}

// ---- Names, places and links

Object PdfDocument::find_name(const Object& node, ConstByteView name, uint32_t depth) {
  const Object whole = file_.resolve(node);
  const Dictionary* d = whole.as_dictionary();
  if (!d || depth > kMaxDepth) return {};
  const auto order = [](ConstByteView a, ConstByteView b) {
    for (uint64_t i = 0; i < a.size() && i < b.size(); ++i)
      if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
  };
  const Object names = file_.get(d, "Names");
  if (const Array* a = names.as_array())
    for (uint64_t i = 0; i + 1 < a->count(); i += 2)
      if (order(file_.get(a, i).bytes(), name) == 0) return file_.get(a, i + 1);
  const Object kids = file_.get(d, "Kids");
  if (const Array* a = kids.as_array())
    for (uint64_t i = 0; i < a->count(); ++i) {
      const Object kid = file_.get(a, i), limits = file_.get(kid.as_dictionary(), "Limits");
      if (limits.is_array() && (order(name, file_.get(limits.as_array(), 0).bytes()) < 0 || order(name, file_.get(limits.as_array(), 1).bytes()) > 0)) continue;
      const Object found = find_name(kid, name, depth + 1);
      if (!found.is_null()) return found;
    }
  return {};
}

Object PdfDocument::named_destination(const Object& name) {
  const Object names = file_.get(file_.catalog(), "Names"), tree = file_.get(names.as_dictionary(), "Dests");
  Object found = name.is_string() ? find_name(tree, name.bytes(), 0) : Object();
  if (found.is_null()) {
    const Object old = file_.get(file_.catalog(), "Dests");
    found = file_.get(old.as_dictionary(), name.text_view());
  }
  return found;
}

Destination PdfDocument::destination_of(const Object& object, uint32_t depth) {
  Destination to;
  Object o = file_.resolve(object);
  if (depth > 4) return to;
  if (o.is_string() || o.is_name()) return destination_of(named_destination(o), depth + 1);
  if (o.is_dictionary()) return destination_of(o.as_dictionary()->get("D"), depth + 1);
  const Array* a = o.as_array();
  if (!a || a->count() == 0) return to;
  const Object& page = (*a)[0];
  if (page.is_reference()) {
    const uint32_t* index = numbers_.find(page.as_reference().number);
    if (index) to.page = *index;
  } else if (page.is_integer() && page.as_int() >= 0 && page.as_int() < page_count()) {   // (meant for other files, but used)
    to.page = static_cast<uint32_t>(page.as_int());
  }
  if (to.page == Destination::kNowhere) return to;
  const Object fit = file_.get(a, 1);
  const StringView kind = fit.text_view();
  Object left, top;
  if (kind.equals("XYZ")) {
    left = file_.get(a, 2);
    top = file_.get(a, 3);
    to.zoom = file_.get(a, 4).as_number();
  } else if (kind.equals("FitH") || kind.equals("FitBH")) {
    to.fit = Destination::Fit::Width;
    top = file_.get(a, 2);
  } else if (kind.equals("FitV") || kind.equals("FitBV")) {
    to.fit = Destination::Fit::Height;
    left = file_.get(a, 2);
  } else if (kind.equals("FitR")) {
    left = file_.get(a, 2);
    top = file_.get(a, 5);
  } else {
    to.fit = Destination::Fit::Page;
  }
  const Page& p = pages_[to.page];
  const Point at = to_display(p).apply({left.is_number() ? left.as_number() : p.box.x0, top.is_number() ? top.as_number() : p.box.y1});
  to.has_x = p.turned % 2 ? top.is_number() : left.is_number();
  to.has_y = p.turned % 2 ? left.is_number() : top.is_number();
  to.x = at.x;
  to.y = at.y;
  return to;
}

bool PdfDocument::action_of(const Dictionary* d, Action* out) {
  Object target = d ? d->get("Dest") : Object();
  if (target.is_null()) {
    const Object action = file_.get(d, "A");
    const Dictionary* a = action.as_dictionary();
    const Object kind = file_.get(a, "S");
    if (kind.is_name("URI")) {
      out->kind = Action::Kind::Web;
      return append_text_string(file_.get(a, "URI").bytes(), &out->address);
    }
    if (kind.is_name("GoToR") || kind.is_name("Launch")) {
      Object name = file_.get(a, "F");
      if (name.is_dictionary()) name = file_.get(name.as_dictionary(), "UF", "F");
      out->kind = Action::Kind::File;
      const Object there = file_.get(a, "D");      // (in the other file, so only its number says which page)
      const Object page = file_.get(there.as_array(), 0);
      if (page.is_number() && page.as_int() > 0 && page.as_int() < int64_t{UINT32_MAX}) out->destination.page = static_cast<uint32_t>(page.as_int());
      return append_text_string(name.bytes(), &out->address);
    }
    if (kind.is_name("Named")) {
      const Object name = file_.get(a, "N");
      out->kind = name.is_name("NextPage") ? Action::Kind::NextPage : name.is_name("PrevPage") ? Action::Kind::PreviousPage : name.is_name("FirstPage") ? Action::Kind::FirstPage : name.is_name("LastPage") ? Action::Kind::LastPage : Action::Kind::None;
      return true;
    }
    if (!kind.is_name("GoTo")) return true;
    target = a->get("D");
  }
  out->destination = destination_of(target);
  if (out->destination.page != Destination::kNowhere) out->kind = Action::Kind::Go;
  return true;
}

bool PdfDocument::links(uint32_t index, List<Link>* out) {
  out->clear();
  if (index >= pages_.count()) return true;
  const Page page = pages_[index];
  const Matrix m = to_display(page);
  const Object all = file_.get(page.dictionary.as_dictionary(), "Annots");
  const Array* a = all.as_array();
  for (uint64_t i = 0; a && i < a->count(); ++i) {
    const Object annotation = file_.get(a, i);
    const Dictionary* d = annotation.as_dictionary();
    Box box;
    if (!file_.get(d, "Subtype").is_name("Link") || (file_.get(d, "F").as_int() & 2) || !read_box(file_, file_.get(d, "Rect"), &box)) continue;
    Link link(allocator_);
    if (!action_of(d, &link.action)) [[unlikely]] return false;
    if (link.action.kind == Action::Kind::None) continue;
    const Point p = m.apply({box.x0, box.y0}), q = m.apply({box.x1, box.y1});
    link.box = {p.x < q.x ? p.x : q.x, p.y < q.y ? p.y : q.y, p.x < q.x ? q.x : p.x, p.y < q.y ? q.y : p.y};
    if (!out->push_back(static_cast<Link&&>(link))) [[unlikely]] return false;
  }
  return true;
}

bool PdfDocument::outline(List<OutlineItem>* out) {
  out->clear();
  const Object root = file_.get(file_.catalog(), "Outlines");
  ::Dictionary<uint32_t, bool> seen(allocator_);
  // Children before the next one, without calling itself: what is left to visit waits here.
  struct Waiting {
    Object item;
    uint32_t level;
  };
  List<Waiting> waiting(allocator_);
  if (root.is_dictionary() && !waiting.push_back({root.as_dictionary()->get("First"), 0})) [[unlikely]] return false;
  while (waiting.count() != 0 && out->count() < 100000) {
    const Waiting next = waiting[waiting.count() - 1];
    (void)waiting.remove_at(waiting.count() - 1);
    const uint32_t number = next.item.as_reference().number;
    if (number != 0 && seen.contains(number)) continue;
    if (number != 0 && !seen.put(number, true)) [[unlikely]] return false;
    const Object whole = file_.resolve(next.item);
    const Dictionary* d = whole.as_dictionary();
    if (!d || number == 0) continue;
    OutlineItem item(allocator_);
    item.level = next.level;
    item.open = file_.get(d, "Count").as_int() > 0;
    item.has_children = d->has("First") && next.level < kMaxDepth;
    if (!append_text_string(file_.get(d, "Title").bytes(), &item.title) || !action_of(d, &item.action) || !out->push_back(static_cast<OutlineItem&&>(item))) [[unlikely]] return false;
    if (d->has("Next") && !waiting.push_back({d->get("Next"), next.level})) [[unlikely]] return false;
    if (d->has("First") && next.level < kMaxDepth && !waiting.push_back({d->get("First"), next.level + 1})) [[unlikely]] return false;
  }
  return true;
}

bool PdfDocument::title(String* out) {
  out->clear();
  const Object info = file_.get(file_.trailer(), "Info");
  return append_text_string(file_.get(info.as_dictionary(), "Title").bytes(), out);
}

// The entry of the number tree that begins last at or before the page.
Object PdfDocument::find_label(const Object& node, uint32_t page, uint32_t* first, uint32_t depth) {
  const Object whole = file_.resolve(node);
  const Dictionary* d = whole.as_dictionary();
  Object best;
  if (!d || depth > kMaxDepth) return best;
  const Object numbers = file_.get(d, "Nums");
  if (const Array* a = numbers.as_array())
    for (uint64_t i = 0; i + 1 < a->count(); i += 2) {
      const int64_t from = file_.get(a, i).as_int(-1);
      if (from < 0 || from > page || (!best.is_null() && from < *first)) continue;
      best = file_.get(a, i + 1);
      *first = static_cast<uint32_t>(from);
    }
  const Object kids = file_.get(d, "Kids");
  if (const Array* a = kids.as_array())
    for (uint64_t i = 0; i < a->count(); ++i) {
      uint32_t from = 0;
      const Object found = find_label((*a)[i], page, &from, depth + 1);
      if (found.is_null() || (!best.is_null() && from < *first)) continue;
      best = found;
      *first = from;
    }
  return best;
}

bool PdfDocument::page_label(uint32_t page, String* out) {
  out->clear();
  uint32_t first = 0;
  const Object label = find_label(file_.get(file_.catalog(), "PageLabels"), page, &first, 0);
  const Dictionary* d = label.as_dictionary();
  if (!d) return out->append_uint(uint64_t{page} + 1);
  if (!append_text_string(file_.get(d, "P").bytes(), out)) [[unlikely]] return false;
  const int64_t start = file_.get(d, "St").as_int(1);
  const uint64_t n = (start > 0 && start < INT32_MAX ? static_cast<uint64_t>(start) : 1) + (page - first);
  const Object style = file_.get(d, "S");
  if (style.is_name("D")) return out->append_uint(n);
  if ((style.is_name("r") || style.is_name("R")) && n < 5000) {
    constexpr StringView kDigits[] = {"m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
    constexpr uint32_t kValues[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
    uint64_t left = n;
    for (uint32_t i = 0; i < 13; ++i)
      for (; left >= kValues[i]; left -= kValues[i])
        for (const char c : kDigits[i])
          if (!out->push_back(style.is_name("R") ? static_cast<char>(c - 32) : c)) [[unlikely]] return false;
    return true;
  }
  if (style.is_name("a") || style.is_name("A")) {   // a to z, then aa to zz
    const char c = static_cast<char>((style.is_name("a") ? 'a' : 'A') + (n - 1) % 26);
    for (uint64_t i = 0; i <= (n - 1) / 26 && i < 64; ++i)
      if (!out->push_back(c)) [[unlikely]] return false;
    return true;
  }
  return style.is_null() || out->append_uint(n);
}

}  // namespace document::pdf
