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
#include "Education/CoursePages.hpp"
#include "Ai/Value.hpp"
#include "Browser/WebUrl.hpp"
#include "Document/Xps/XpsXml.hpp"
#include "Education/Catalog.hpp"
#include "Education/H5p.hpp"
#include "Education/PageText.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace {

constexpr StringView kTexScript =
#include "Education/Player/TexScript.inc"
    ;
constexpr StringView kMarkdownScript =
#include "Education/Player/MarkdownScript.inc"
    ;
constexpr StringView kAlgebraScript =
#include "Education/Player/AlgebraScript.inc"
    ;
constexpr StringView kGraphScript =
#include "Education/Player/GraphScript.inc"
    ;
constexpr StringView kWidgetScript =
#include "Education/Player/WidgetScript.inc"
    ;
constexpr StringView kExerciseScript =
#include "Education/Player/ExerciseScript.inc"
    ;
constexpr StringView kQuizScript =
#include "Education/Player/QuizScript.inc"
    ;
constexpr StringView kMediaScript =
#include "Education/Player/MediaScript.inc"
    ;
constexpr StringView kPlayerStyle =
#include "Education/Player/PlayerStyle.inc"
    ;

struct Part {
  StringView path, text;
};
constexpr Part kScripts[] = {{"player/tex.js", kTexScript},       {"player/markdown.js", kMarkdownScript}, {"player/algebra.js", kAlgebraScript},  {"player/graph.js", kGraphScript},
                             {"player/widget.js", kWidgetScript}, {"player/exercise.js", kExerciseScript}, {"player/quiz.js", kQuizScript},
                             {"player/media.js", kMediaScript}};

constexpr StringView kScheme = "https://", kLessonDomain = ".lesson.internal", kAppDomain = ".app.internal", kQuizDomain = ".quiz.internal";
constexpr StringView kHtml = "text/html; charset=utf-8", kJson = "application/json; charset=utf-8", kScriptType = "text/javascript; charset=utf-8", kStyleType = "text/css; charset=utf-8";
constexpr uint32_t kMostQuestions = 5000, kMostSeconds = 120, kMostChapters = 5000;

struct Ending {
  StringView ending, type;
};
constexpr Ending kEndings[] = {
    {"html", kHtml}, {"htm", kHtml}, {"xhtml", "application/xhtml+xml; charset=utf-8"}, {"js", kScriptType}, {"mjs", kScriptType}, {"css", kStyleType}, {"json", kJson}, {"svg", "image/svg+xml"},
    {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"}, {"ico", "image/x-icon"}, {"bmp", "image/bmp"}, {"mp4", "video/mp4"}, {"m4v", "video/mp4"},
    {"webm", "video/webm"}, {"mp3", "audio/mpeg"}, {"m4a", "audio/mp4"}, {"ogg", "audio/ogg"}, {"oga", "audio/ogg"}, {"wav", "audio/wav"}, {"vtt", "text/vtt; charset=utf-8"}, {"txt", "text/plain; charset=utf-8"},
    {"xml", "text/xml; charset=utf-8"}, {"woff", "font/woff"}, {"woff2", "font/woff2"}, {"ttf", "font/ttf"}, {"otf", "font/otf"}, {"wasm", "application/wasm"}, {"pdf", "application/pdf"},
};

StringView type_of(StringView path) {
  const uint64_t dot = path.rfind('.');
  if (dot != StringView::npos)
    for (const Ending& e : kEndings)
      if (e.ending.equals_ignore_case(path.without_prefix(dot + 1))) return e.type;
  return "application/octet-stream";
}

StringView last_part(StringView path) { return path.rfind('/') == StringView::npos ? path : path.without_prefix(path.rfind('/') + 1); }

bool answer(uint32_t status, StringView type, StringView body, browser::NetResponse* r) {
  r->status = status;
  r->body.clear();
  return r->reason.assign(status == 200 ? StringView("OK") : StringView("No")) && r->headers.assign("Content-Type: ") && r->headers.append(type) && r->headers.append("\r\n") && r->body.append(body.bytes());
}

bool go_to(StringView address, browser::NetResponse* r) {
  return answer(302, kHtml, {}, r) && r->headers.assign("Location: ") && r->headers.append(address) && r->headers.append("\r\n");
}

// A page that says why there is nothing to see.
bool message(uint32_t status, StringView title, StringView text, browser::NetResponse* r) {
  String page(r->allocator);
  return page.assign("<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>") && append_escaped(title, &page) && page.append("</title></head><body style=\"font-family:sans-serif;margin:24px\"><h1>") &&
         append_escaped(title, &page) && page.append("</h1><p>") && append_escaped(text, &page) && page.append("</p></body></html>") && answer(status, kHtml, page, r);
}
bool damaged(browser::NetResponse* r) { return message(500, "This cannot be read", "Its file is damaged, or the disk reported an error. Delete it and download it again.", r); }

bool not_here(browser::NetResponse* r) { return message(404, "This is not on this computer", "Download it to use it.", r); }

bool append_script(StringView path, String* out) { return out->append("<script src=\"/") && out->append(path) && out->append("\"></script>"); }

double part_of(const Study& s) { return static_cast<double>(s.part) / Study::kWhole; }

bool progress_json(allocators::IAllocator& a, const Study& s, ai::Value* out) {
  ai::Value recent = ai::Value::array(a);
  for (uint32_t i = s.recent_count(); i-- > 0;)
    if (!recent.push(ai::Value::boolean(s.recent >> i & 1))) [[unlikely]] return false;
  return out->set("progress", ai::Value::number(part_of(s))) && out->set("complete", ai::Value::boolean(s.complete)) && out->set("recent", recent);
}

// Which questions of a quiz have an answer; and, when it is over, which are right.
bool marks_json(allocators::IAllocator& a, const Quiz& quiz, ai::Value* out) {
  ai::Value answered = ai::Value::array(a), right = ai::Value::array(a);
  for (uint32_t i = 0; i < quiz.questions.count() && i < QuizTry::kMaxQuestions; ++i) {
    const bool is = quiz.tried.answered >> i & 1;
    if (!answered.push(ai::Value::boolean(is)) || !right.push(ai::Value::boolean(is && (quiz.tried.right >> i & 1)))) [[unlikely]] return false;
  }
  return out->set("answered", answered) && out->set("over", ai::Value::boolean(quiz.over)) && (!quiz.over || out->set("right", right));
}

const ContentFile* first_of(const Lesson& lesson, ContentFile::Role role) {
  for (const ContentFile& f : lesson.files())
    if (f.role == role) return &f;
  return nullptr;
}

// A file on the disk for the decoders; reads from several threads are put in a row.
class FileByteSource final : public media::IByteSource {
 public:
  explicit FileByteSource(UniquePointer<filesystem::IFile> file) : file_(util::move(file)) {}
  uint64_t size() const override { return file_->size(); }
  uint64_t read(uint64_t offset, ByteView out) override {
    kernel::ScopedMutex guard(lock_);
    uint64_t got = 0;
    return file_->read(offset, out, &got) == filesystem::Status::Ok ? got : 0;
  }

 private:
  kernel::Mutex lock_;
  UniquePointer<filesystem::IFile> file_;
};

class FileZipSource final : public media::IZipSource {
 public:
  explicit FileZipSource(UniquePointer<filesystem::IFile> file) : file_(util::move(file)) {}
  uint64_t size() const override { return file_->size(); }
  [[nodiscard]] bool read(uint64_t offset, ByteView out) override {
    uint64_t got = 0;
    return file_->read(offset, out, &got) == filesystem::Status::Ok && got == out.size();
  }

 private:
  UniquePointer<filesystem::IFile> file_;
};

// `path` seen from the file `base` ("OEBPS/content.opf", "text/one.xhtml" -> "OEBPS/text/one.xhtml"). False if it leads out of the package.
bool join_path(StringView base, StringView path, String* out) {
  String decoded(out->allocator());
  const uint64_t mark = path.find('#');
  if (!browser::WebUrl::percent_decode(mark == StringView::npos ? path : path.first(mark), &decoded)) return false;
  out->clear();
  const uint64_t slash = base.rfind('/');
  StringView rest[] = {slash == StringView::npos ? StringView() : base.first(slash), decoded.view()}, step;
  for (StringView& r : rest) {
    while (r.next_token('/', &step)) {
      if (step.empty() || step == ".") continue;
      if (step == "..") {
        if (out->empty()) return false;
        const uint64_t end = out->view().rfind('/');
        out->truncate(end == StringView::npos ? 0 : end);
        continue;
      }
      if ((!out->empty() && !out->push_back('/')) || !out->append(step)) [[unlikely]] return false;
    }
  }
  return !out->empty();
}

bool address_of(const Id& node, StringView domain, String* out) { return out->assign(kScheme) && append_id(node, out) && out->append(domain) && out->push_back('/'); }

}  // namespace

struct CoursePages::Address {
  explicit Address(allocators::IAllocator& a) : path(a) {}
  Id node;
  bool app = false, quiz = false;      // (quiz: `node` is its number)
  String path;      // decoded, without the leading slash
};

// The archive an app, a book or an exercise is in.
struct CoursePages::Package {
  Package(allocators::IAllocator& a, const Id& number, UniquePointer<filesystem::IFile> file) : md5(number), source(util::move(file)), zip(a, source), chapters(a) {}
  Id md5;
  FileZipSource source;
  media::ZipReader zip;
  kernel::Mutex lock;            // of the two, and of what follows
  List<String> chapters;         // of a book, in order
  bool looked = false;           // for them

  const media::ZipEntry* find(StringView path) const {
    if (const media::ZipEntry* e = zip.find(path)) return e;
    // (the pictures of exercises are sometimes in another folder than is said)
    const StringView name = last_part(path);
    for (const media::ZipEntry& e : zip.entries())
      if (!name.empty() && last_part(e.name.view()) == name) return &e;
    return nullptr;
  }
  bool read_chapters(allocators::IAllocator& a);
};

// The order of the parts of an EPUB: META-INF/container.xml names the package document, whose <spine> lists items of its <manifest>.
bool CoursePages::Package::read_chapters(allocators::IAllocator& a) {
  constexpr uint64_t kMost = 16u << 20;
  constexpr uint32_t kNone = document::xps::XmlTree::kNone;
  looked = true;
  ByteBuffer text(a);
  String opf(a);
  const media::ZipEntry* e = zip.find("META-INF/container.xml");
  if (!e || !zip.extract(*e, kMost, &text)) return false;
  {
    document::xps::XmlTree tree(a);
    StringView path;
    if (tree.parse(StringView(text.view())) != document::xps::Status::Ok) return false;
    const uint32_t roots = tree.child(tree.root(), "rootfiles"), first = roots == kNone ? kNone : tree.child(roots, "rootfile");
    if (first == kNone || !tree.attribute(first, "full-path", &path) || !opf.assign(path)) return false;
  }
  text.clear();
  e = zip.find(opf);
  if (!e || !zip.extract(*e, kMost, &text)) return false;
  document::xps::XmlTree tree(a);
  if (tree.parse(StringView(text.view())) != document::xps::Status::Ok) return false;
  const uint32_t manifest = tree.child(tree.root(), "manifest"), spine = tree.child(tree.root(), "spine");
  if (manifest == kNone || spine == kNone) return false;
  for (uint32_t i = tree.first_child(spine); i != kNone && chapters.count() < kMostChapters; i = tree.next_sibling(i)) {
    StringView wanted, id, href;
    if (!tree.is(i, "itemref") || !tree.attribute(i, "idref", &wanted)) continue;
    for (uint32_t m = tree.first_child(manifest); m != kNone; m = tree.next_sibling(m)) {
      if (!tree.attribute(m, "id", &id) || id != wanted || !tree.attribute(m, "href", &href)) continue;
      String path(a);
      if (join_path(opf, href, &path) && zip.find(path) && !chapters.push_back(util::move(path))) [[unlikely]] return false;
      break;
    }
  }
  return !chapters.empty();
}

Look look_of(const CourseStore& store, const Lesson& lesson, const ContentFile** file) {
  *file = nullptr;
  if (!can_show(lesson.node().kind)) return Look::Nothing;
  if (lesson.node().kind == Kind::Slideshow) {
    bool all = first_of(lesson, ContentFile::Role::Slide) != nullptr;
    for (const ContentFile& f : lesson.files()) all = all && (f.role != ContentFile::Role::Slide || store.has(f.md5));
    return all ? Look::Page : Look::Nothing;
  }
  for (const ContentFile& f : lesson.files()) {
    if ((f.role != ContentFile::Role::Main && f.role != ContentFile::Role::Smaller) || !store.has(f.md5)) continue;
    // (the better picture, if both are here)
    if (!*file || f.role == ContentFile::Role::Main) *file = &f;
  }
  if (!*file) return Look::Nothing;
  return (*file)->type == FileType::Pdf ? Look::Pdf : Look::Page;
}

bool lesson_address(const Lesson& lesson, String* out) {
  const Kind kind = lesson.node().kind;
  return address_of(lesson.node().id, kind == Kind::App || kind == Kind::Document || kind == Kind::H5p ? kAppDomain : kLessonDomain, out);
}

bool CoursePages::parse(StringView text, Address* out) const {
  browser::WebUrl url(allocator_);
  if (!browser::WebUrl::parse(allocator_, text, nullptr, &url) || url.scheme != "https") return false;
  const StringView host = url.host.view();
  out->app = host.ends_with(kAppDomain);
  out->quiz = host.ends_with(kQuizDomain);
  if (!out->app && !out->quiz && !host.ends_with(kLessonDomain)) return false;
  const StringView path = url.path.view().starts_with('/') ? url.path.view().without_prefix(1) : url.path.view();
  return parse_id(host.without_suffix(out->app ? kAppDomain.size() : out->quiz ? kQuizDomain.size() : kLessonDomain.size()), &out->node) && browser::WebUrl::percent_decode(path, &out->path);
}

bool quiz_address(const Id& quiz, String* out) { return address_of(quiz, kQuizDomain, out); }
bool parse_quiz_address(allocators::IAllocator& a, StringView address, Id* quiz) {
  browser::WebUrl url(a);
  return browser::WebUrl::parse(a, address, nullptr, &url) && url.scheme == "https" && url.host.view().ends_with(kQuizDomain) &&
         parse_id(url.host.view().without_suffix(kQuizDomain.size()), quiz);
}
bool parse_address(allocators::IAllocator& a, StringView address, Id* node) {
  browser::WebUrl url(a);
  if (!browser::WebUrl::parse(a, address, nullptr, &url) || url.scheme != "https") return false;
  const StringView host = url.host.view();
  const StringView domain = host.ends_with(kAppDomain) ? kAppDomain : kLessonDomain;
  return host.ends_with(domain) && parse_id(host.without_suffix(domain.size()), node);
}

bool CoursePages::is_allowed(const browser::NetRequest& request, const Address& address) const {
  if (request.initiator.empty()) return true;
  Address page(allocator_);
  return parse(request.initiator, &page) && page.node == address.node && page.app == address.app && page.quiz == address.quiz;
}

SharedPointer<CoursePages::Package> CoursePages::package(const ContentFile& file) {
  kernel::ScopedMutex guard(lock_);
  for (const SharedPointer<Package>& p : packages_)
    if (p && p->md5 == file.md5) return p;
  UniquePointer<filesystem::IFile> opened;
  if (!courses_.store().open(file.md5, file.type, &opened)) return {};
  SharedPointer<Package> p = SharedPointer<Package>::make(allocator_, allocator_, file.md5, util::move(opened));
  if (!p || !p->zip.open()) return {};
  packages_[next_] = p;
  next_ = (next_ + 1) % kPackages;
  return p;
}

void CoursePages::let_go() {
  kernel::ScopedMutex guard(lock_);
  for (SharedPointer<Package>& p : packages_) p = SharedPointer<Package>();
}

bool CoursePages::from_package(Package& package, StringView path, browser::NetResponse* r) {
  kernel::ScopedMutex guard(package.lock);
  const media::ZipEntry* e = package.find(path);
  if (!e || e->directory()) return message(404, "This is not in the package", "The makers of the course left it out, or the link has a mistake.", r);
  if (!answer(200, type_of(e->name), {}, r)) [[unlikely]] return false;
  return package.zip.extract(*e, kMaxBodyBytes, &r->body) || damaged(r);
}

UniquePointer<media::IByteSource> CoursePages::open_source(const browser::NetRequest& request) {
  UniquePointer<media::IByteSource> none;
  Address address(allocator_);
  Lesson lesson;
  // (What an app plays is in its package, and fetched whole.)
  if (!parse(request.url, &address) || address.app || !address.path.view().starts_with("media.") || !is_allowed(request, address) || !courses_.lesson(address.node, &lesson)) return none;
  const ContentFile* file = nullptr;
  UniquePointer<filesystem::IFile> opened;
  if (look_of(courses_.store(), lesson, &file) != Look::Page || !file || !courses_.store().open(file->md5, file->type, &opened)) return none;
  return UniquePointer<FileByteSource>::make(allocator_, util::move(opened));
}

// --- The questions of an exercise

namespace {

constexpr uint64_t kMostJson = 16u << 20;

// The names of those that are really in the package.
bool read_names(allocators::IAllocator& a, media::ZipReader& zip, List<String>* out) {
  ByteBuffer text(a);
  const media::ZipEntry* e = zip.find("exercise.json");
  if (!e || !zip.extract(*e, kMostJson, &text)) return false;
  const ai::Value exercise = ai::parse_json(a, StringView(text.view()));
  const ai::Value& all = exercise.get("all_assessment_items");
  String file(a);
  for (uint64_t i = 0; i < all.size() && i < kMostQuestions; ++i) {
    const StringView item = all.at(i).as_text();
    if (item.empty() || !file.assign(item) || !file.append(".json") || !zip.find(file)) continue;
    String name(a);
    if (!name.assign(item) || !out->push_back(util::move(name))) [[unlikely]] return false;
  }
  return true;
}

// The parts of questions (widgets of Perseus) that have an answer which Player/*WidgetScript.inc can check, and those that only show something. Any other makes a
// question unfit for a quiz: what somebody writes freely, and programs that are not in the course.
constexpr StringView kChecked[] = {"input-number", "numeric-input", "expression", "radio", "dropdown", "categorizer", "label-image", "sorter", "matcher", "orderer", "matrix", "table", "group",
                                   "grapher", "interactive-graph", "plotter", "number-line", "unit-input", "lights-puzzle", "transformer", "fill-in-the-blank"};
constexpr StringView kShown[] = {"image", "explanation", "definition", "measurer", "interaction", "molecule", "molecule-renderer", "reaction-diagram", "simulator", "passage", "passage-ref",
                                 "passage-ref-target", "video", "phet-simulation", "python-program", "deprecated-standin"};

bool is_among(StringView name, ArrayView<const StringView> names) {
  for (const StringView n : names)
    if (n == name) return true;
  return false;
}

// Adds the parts that are checked; false if one of them cannot be.
bool count_checked(const ai::Value& content, uint32_t depth, uint32_t* checked) {
  const ai::Value& widgets = content.get("widgets");
  if (!widgets.is_object()) return true;
  for (uint64_t i = 0; i < widgets.size(); ++i) {
    const ai::Value& w = widgets.at(i);
    if (w.get("static").as_bool() || (w.get("graded").is_bool() && !w.get("graded").as_bool())) continue;
    const StringView kind = w.get("type").as_text();
    if (is_among(kind, {kShown, sizeof kShown / sizeof kShown[0]})) continue;
    if (!is_among(kind, {kChecked, sizeof kChecked / sizeof kChecked[0]})) return false;
    if (kind == "group") {
      if (depth == 0 || !count_checked(w.get("options"), depth - 1, checked)) return false;
    } else {
      ++*checked;
    }
  }
  return true;
}

}  // namespace

struct ExerciseFile::Opened {
  Opened(allocators::IAllocator& a, UniquePointer<filesystem::IFile> file) : source(util::move(file)), zip(a, source) {}
  FileZipSource source;
  media::ZipReader zip;
};
ExerciseFile::~ExerciseFile() = default;

bool ExerciseFile::open(CourseStore& store, const Lesson& lesson) {
  const ContentFile* file = nullptr;
  UniquePointer<filesystem::IFile> opened;
  names_.clear();
  if (lesson.node().kind != Kind::Exercise || look_of(store, lesson, &file) != Look::Page || !file || !store.open(file->md5, file->type, &opened)) return false;
  opened_ = UniquePointer<Opened>::make(allocator_, allocator_, util::move(opened));
  return opened_ && opened_->zip.open() && read_names(allocator_, opened_->zip, &names_);
}

bool ExerciseFile::can_check(StringView name) {
  String path(allocator_);
  ByteBuffer text(allocator_);
  const media::ZipEntry* e = opened_ && path.assign(name) && path.append(".json") ? opened_->zip.find(path) : nullptr;
  if (!e || !opened_->zip.extract(*e, kMostJson, &text)) return false;
  const ai::Value item = ai::parse_json(allocator_, StringView(text.view()));
  uint32_t checked = 0;
  return count_checked(item.get("question"), 4, &checked) && checked != 0;
}

bool CoursePages::exercise_page(const Lesson& lesson, Package& package, browser::NetResponse* r) {
  ai::Value state = ai::Value::object(allocator_), names = ai::Value::array(allocator_);
  {
    kernel::ScopedMutex guard(package.lock);
    List<String> all(allocator_);
    if (!read_names(allocator_, package.zip, &all)) return damaged(r);
    for (const String& name : all)
      if (!names.push(ai::Value::text(allocator_, name))) [[unlikely]] return false;
  }
  if (names.size() == 0) return message(500, "There are no questions in this exercise", "Its makers left them out, or its file is damaged.", r);
  const Node& node = lesson.node();
  const Study study = courses_.study(lesson);
  Mastery goal = node.mastery;
  if (goal.right == 0) goal = {3, 5};
  String text(allocator_), page(allocator_);
  const bool row = goal.right == goal.of;
  if (!text.assign("Get ") || !text.append_uint(goal.right) || (row ? !text.append(goal.right == 1 ? " question right" : " questions in a row right") : !text.append(" of the last ") || !text.append_uint(goal.of) || !text.append(" questions right"))) [[unlikely]] return false;
  // Where it begins: somewhere else every time.
  const uint64_t seed = mix_hash(courses_.store().clock().now() ^ node.id.low) & 0x7FFFFFFF;
  if (!state.set_text("title", lesson.title()) || !state.set("items", names) || !state.set("randomize", ai::Value::boolean(node.random)) || !state.set_text("goal", text) ||
      !state.set("needed", ai::Value::integer(goal.of)) || !state.set("seed", ai::Value::integer(static_cast<int64_t>(seed))) || !progress_json(allocator_, study, &state)) [[unlikely]] return false;
  if (!page.assign("<!DOCTYPE html><html lang=\"") || !append_escaped(lesson.channel->language(node.language), &page) || !page.append("\"><head><meta charset=\"utf-8\"><title>") || !append_escaped(lesson.title(), &page) ||
      !page.append("</title><link rel=\"stylesheet\" href=\"/player/style.css\"></head><body><header><h1 id=\"title\"></h1><div class=\"goal-row\"><span id=\"goal\"></span><span id=\"dots\" role=\"img\"></span>"
                   "<span class=\"track\"><span id=\"bar\"></span></span><span id=\"part\"></span></div></header><main><div id=\"question\"></div><div id=\"hints\"></div></main>"
                   "<footer><button type=\"button\" id=\"check\" class=\"main\">Check</button><button type=\"button\" id=\"hint\">Get a hint</button>"
                   "<button type=\"button\" id=\"next\" hidden>Next question</button><div id=\"said\" role=\"status\"></div></footer><script type=\"application/json\" id=\"state\">") ||
      !append_state(state, &page) || !page.append("</script>")) [[unlikely]] return false;
  for (const Part& p : kScripts)
    if (p.path != "player/media.js" && p.path != "player/quiz.js" && !append_script(p.path, &page)) [[unlikely]] return false;
  return page.append("</body></html>") && answer(200, kHtml, page, r);
}

bool CoursePages::media_page(const Lesson& lesson, browser::NetResponse* r) {
  const Kind kind = lesson.node().kind;
  ai::Value state = ai::Value::object(allocator_), subtitles = ai::Value::array(allocator_), slides = ai::Value::array(allocator_);
  String text(allocator_), page(allocator_);
  const ContentFile* file = nullptr;
  if (look_of(courses_.store(), lesson, &file) != Look::Page) return not_here(r);
  uint32_t number = 0;
  for (const ContentFile& f : lesson.files()) {
    const uint32_t mine = number++;
    if ((f.role != ContentFile::Role::Subtitles && f.role != ContentFile::Role::Slide) || !courses_.store().has(f.md5)) continue;
    ai::Value one = ai::Value::object(allocator_);
    if (!text.assign("/part-") || !text.append_uint(mine) || !text.push_back('.') || !text.append(file_ending(f.type)) || !one.set_text("address", text)) [[unlikely]] return false;
    text.clear();
    const StringView code = lesson.channel->language(f.language);
    if (f.role == ContentFile::Role::Slide) {
      if (!one.set_text("text", "") || !slides.push(one)) [[unlikely]] return false;
    } else if (!append_language(code, &text) || !one.set_text("code", code) || !one.set_text("name", text) || !subtitles.push(one)) {
      return false;
    }
  }
  const Study study = courses_.study(lesson);
  if (file && (!text.assign("/media.") || !text.append(file_ending(file->type)) || !state.set_text("source", text))) [[unlikely]] return false;
  if (!state.set_text("kind", kind == Kind::Slideshow ? "slides" : kind == Kind::Audio ? "audio" : "video") || !state.set_text("title", lesson.title()) || !state.set("subtitles", subtitles) || !state.set("slides", slides) ||
      !state.set("place", ai::Value::integer(study.place)) || !progress_json(allocator_, study, &state)) [[unlikely]] return false;
  return page.assign("<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>") && append_escaped(lesson.title(), &page) &&
         page.append("</title><link rel=\"stylesheet\" href=\"/player/style.css\"></head><body><header><h1 id=\"title\"></h1><div class=\"goal-row\"><span class=\"track\"><span id=\"bar\"></span></span><span id=\"part\"></span></div></header>"
                     "<main><div id=\"media\"></div><div id=\"said\" role=\"status\"></div><p>") &&
         append_escaped(lesson.channel->text(lesson.node().description), &page) && page.append("</p></main><script type=\"application/json\" id=\"state\">") && append_state(state, &page) && page.append("</script>") &&
         append_script("player/media.js", &page) && page.append("</body></html>") && answer(200, kHtml, page, r);
}

// --- Quizzes

bool CoursePages::quiz_pages(const browser::NetRequest& request, const Address& address, browser::NetResponse* r) {
  const StringView path = address.path;
  Quiz quiz(allocator_);
  if (!courses_.quiz(address.node, &quiz)) return message(410, "This quiz is not here", "It was taken away, or it is for another learner.", r);
  if (request.method == "POST") {
    if (request.initiator.empty()) return answer(403, kJson, "{}", r);      // (only from the page itself)
    if (path == "answer") {
      const ai::Value said = ai::parse_json(allocator_, StringView(request.body));
      const int64_t question = said.get("question").as_int(-1);
      if (question < 0 || static_cast<uint64_t>(question) >= quiz.questions.count() || !said.get("correct").is_bool()) return answer(400, kJson, "{}", r);
      return answer(courses_.quiz_answer(address.node, static_cast<uint32_t>(question), said.get("correct").as_bool()) ? 200 : 409, kJson, "{}", r);
    }
    if (path != "finish") return answer(404, kJson, "{}", r);
    if ((!quiz.over && !courses_.quiz_finish(address.node)) || !courses_.quiz(address.node, &quiz)) return answer(409, kJson, "{}", r);
    ai::Value state = ai::Value::object(allocator_);
    String text(allocator_);
    return marks_json(allocator_, quiz, &state) && ai::write_json(state, ai::JsonStyle{}, &text) && answer(200, kJson, text, r);
  }
  if (path.empty()) return quiz_page(quiz, r);
  if (path == "player/style.css") return answer(200, kStyleType, kPlayerStyle, r);
  for (const Part& p : kScripts)
    if (p.path == path) return answer(200, kScriptType, p.text, r);
  // q<number>/files/<what is in the package of the exercise>
  constexpr StringView kFiles = "/files/";
  const uint64_t slash = path.find('/');
  uint64_t number = 0;
  if (!path.starts_with('q') || slash == StringView::npos || !path.first(slash).without_prefix(1).parse_uint(&number) || number >= quiz.questions.count() ||
      !path.without_prefix(slash).starts_with(kFiles)) return answer(404, "text/plain", {}, r);
  Lesson lesson;
  const ContentFile* file = nullptr;
  if (!courses_.lesson(quiz.questions[number]->node, &lesson) || lesson.node().kind != Kind::Exercise || look_of(courses_.store(), lesson, &file) != Look::Page || !file) return not_here(r);
  const SharedPointer<Package> p = package(*file);
  return p ? from_package(*p, path.without_prefix(slash + kFiles.size()), r) : not_here(r);
}

bool CoursePages::quiz_page(const Quiz& quiz, browser::NetResponse* r) {
  ai::Value state = ai::Value::object(allocator_), about = ai::Value::object(allocator_), questions = ai::Value::array(allocator_);
  for (const UniquePointer<Quiz::Question>& q : quiz.questions.view()) {
    ai::Value one = ai::Value::object(allocator_);
    if (!one.set_text("item", q->item) || !one.set_text("from", q->title) || !questions.push(one)) [[unlikely]] return false;
  }
  const uint64_t seed = mix_hash(courses_.store().clock().now()) & 0x7FFFFFFF;
  String page(allocator_);
  if (!marks_json(allocator_, quiz, &about) || !about.set("questions", questions) || !state.set_text("title", quiz.title) || !state.set("seed", ai::Value::integer(static_cast<int64_t>(seed))) ||
      !state.set("quiz", about)) [[unlikely]] return false;
  if (!page.assign("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>") || !append_escaped(quiz.title, &page) ||
      !page.append("</title><link rel=\"stylesheet\" href=\"/player/style.css\"></head><body><header><h1 id=\"title\"></h1><div class=\"goal-row\"><span id=\"goal\"></span><span id=\"part\"></span></div>"
                   "<div id=\"questions\"></div></header><main><div id=\"question\"></div></main><footer><button type=\"button\" id=\"back\">Back</button>"
                   "<button type=\"button\" id=\"next\" class=\"main\">Next</button><button type=\"button\" id=\"hand-in\">Hand In</button><div id=\"said\" role=\"status\"></div></footer>"
                   "<script type=\"application/json\" id=\"state\">") ||
      !append_state(state, &page) || !page.append("</script>")) [[unlikely]] return false;
  for (const Part& p : kScripts)
    if (p.path != "player/media.js" && !append_script(p.path, &page)) [[unlikely]] return false;
  return page.append("</body></html>") && answer(200, kHtml, page, r);
}

bool CoursePages::take_report(const browser::NetRequest& request, const Lesson& lesson, bool answered, browser::NetResponse* r) {
  const ai::Value said = ai::parse_json(allocator_, StringView(request.body));
  if (!said.is_object()) return answer(400, kJson, "{}", r);
  const auto number = [&said](StringView name, uint32_t most) {
    const double d = said.get(name).as_number();
    return d >= 1 ? d < most ? static_cast<uint32_t>(d) : most : 0u;
  };
  constexpr uint32_t kMostPlace = 1u << 24;
  Report report;
  if (answered != (lesson.node().kind == Kind::Exercise)) return answer(400, kJson, "{}", r);
  report.right = said.get("correct").as_bool() && !said.get("hinted").as_bool();
  report.seconds = number("seconds", kMostSeconds);
  report.place = number("place", kMostPlace);
  report.length = number("length", kMostPlace);
  report.seen = number("seen", kMostPlace);
  report.what = answered ? Report::What::Answered : lesson.node().kind == Kind::Slideshow ? Report::What::Read : Report::What::Played;
  Study now;
  if (!courses_.report(lesson, report, &now)) [[unlikely]] return answer(500, kJson, "{}", r);
  ai::Value state = ai::Value::object(allocator_);
  String text(allocator_);
  return progress_json(allocator_, now, &state) && ai::write_json(state, ai::JsonStyle{}, &text) && answer(200, kJson, text, r);
}

bool CoursePages::lesson_page(const browser::NetRequest& request, const Lesson& lesson, const Address& address, browser::NetResponse* r) {
  const StringView path = address.path;
  const bool exercise = lesson.node().kind == Kind::Exercise;
  if (request.method == "POST") {
    // (Only from the page itself: anybody's page can open this address with a form.)
    if (request.initiator.empty()) return answer(403, kJson, "{}", r);
    if (path == "attempt" || path == "progress") return take_report(request, lesson, path == "attempt", r);
    return answer(404, kJson, "{}", r);
  }
  if (path == "player/style.css") return answer(200, kStyleType, kPlayerStyle, r);
  for (const Part& p : kScripts)
    if (p.path == path) return answer(200, kScriptType, p.text, r);
  if (exercise) {
    const ContentFile* file = nullptr;
    if (look_of(courses_.store(), lesson, &file) != Look::Page || !file) return not_here(r);
    const SharedPointer<Package> p = package(*file);
    if (!p) return courses_.store().has(file->md5) ? damaged(r) : not_here(r);      // (deleted just now)
    constexpr StringView kFiles = "files/";
    if (path.empty()) return exercise_page(lesson, *p, r);
    return path.starts_with(kFiles) ? from_package(*p, path.without_prefix(kFiles.size()), r) : answer(404, kJson, "{}", r);
  }
  if (path.empty()) return media_page(lesson, r);
  constexpr StringView kPart = "part-";
  const uint64_t dot = path.find('.');
  uint64_t number = 0;
  if (path.starts_with(kPart) && dot != StringView::npos && path.first(dot).without_prefix(kPart.size()).parse_uint(&number) && number < lesson.files().size()) {
    const ContentFile& f = lesson.files()[number];
    UniquePointer<filesystem::IFile> file;
    uint64_t got = 0;
    if (f.bytes <= kMaxBodyBytes && courses_.store().open(f.md5, f.type, &file) && file->size() <= kMaxBodyBytes) {
      if (!answer(200, file_mime(f.type), {}, r) || !r->body.append_unwritten(file->size())) [[unlikely]] return false;
      return (file->read(0, r->body.writable_view(), &got) == filesystem::Status::Ok && got == r->body.size()) || damaged(r);
    }
  }
  return answer(404, "text/plain", {}, r);
}

// A book: its parts are shown one by one, with the way to the next one under them.
bool CoursePages::book_page(const Lesson& lesson, Package& package, StringView path, browser::NetResponse* r) {
  String target(allocator_), links(allocator_);
  uint64_t at = 0, count = 0;
  {
    kernel::ScopedMutex guard(package.lock);
    if (!package.looked && !package.read_chapters(allocator_)) return damaged(r);
    count = package.chapters.count();
    if (count == 0) return damaged(r);
    if (path.empty()) {
      const uint32_t place = courses_.study(lesson).place;
      const String& chapter = package.chapters[place < count ? place : 0];
      return address_of(lesson.node().id, kAppDomain, &target) && append_path(chapter, &target) && go_to(target, r);
    }
    while (at < count && package.chapters[at] != path) ++at;
    const auto link = [&](uint64_t to, StringView text) {
      String plain(allocator_);
      return plain.push_back('/') && append_path(package.chapters[to], &plain) && links.append(" <a href=\"") && append_escaped(plain, &links) && links.append("\">") && links.append(text) && links.append("</a> ");
    };
    if (at < count && (!links.append("<hr/><p style=\"text-align:center\">") || (at > 0 && !link(at - 1, "Back")) || !links.append("Part ") || !links.append_uint(at + 1) || !links.append(" of ") || !links.append_uint(count) ||
                       (at + 1 < count && !link(at + 1, "Next")) || !links.append("</p>"))) [[unlikely]] return false;
  }
  if (!from_package(package, path, r)) [[unlikely]] return false;
  if (at == count || r->status != 200) return true;
  Report report;
  report.what = Report::What::Read;
  report.place = static_cast<uint32_t>(at);
  report.seen = static_cast<uint32_t>(at + 1);
  report.length = static_cast<uint32_t>(count);
  Study now;
  (void)courses_.report(lesson, report, &now);      // (a book can be read even if that cannot be kept)
  const StringView text(r->body.view());
  const uint64_t found = text.find("</body>"), end = found < text.size() ? found : text.size();
  String page(allocator_);
  if (!page.assign(end < text.size() ? text.first(end) : text) || !page.append(links) || (end < text.size() && !page.append(text.without_prefix(end)))) [[unlikely]] return false;
  r->body.clear();
  return r->headers.assign("Content-Type: text/html; charset=utf-8\r\n") && r->body.append(page.view().bytes());
}

bool CoursePages::app_page(const Lesson& lesson, const ContentFile& file, const Address& address, browser::NetResponse* r) {
  const SharedPointer<Package> p = package(file);
  if (!p) return courses_.store().has(file.md5) ? damaged(r) : not_here(r);      // (deleted just now)
  if (file.type == FileType::Epub) return book_page(lesson, *p, address.path, r);
  if (!address.path.empty()) return from_package(*p, address.path, r);
  // The page it starts with: index.html, or else the one closest to the top.
  const media::ZipEntry* first = p->zip.find("index.html");
  uint64_t least = ~uint64_t{0};
  for (const media::ZipEntry& e : p->zip.entries()) {
    if (first && e.name == "index.html") break;
    const StringView name = e.name.view();
    if (!name.ends_with(".html") && !name.ends_with(".htm")) continue;
    uint64_t depth = 0;
    for (const char c : name) depth += c == '/';
    if (depth < least) least = depth, first = &e;
  }
  String target(allocator_);
  if (!first) return damaged(r);
  return address_of(lesson.node().id, kAppDomain, &target) && append_path(first->name, &target) && go_to(target, r);
}

bool CoursePages::h5p_pages(const browser::NetRequest& request, const Lesson& lesson, const ContentFile& file, const Address& address, browser::NetResponse* r) {
  const StringView path = address.path;
  if (request.method == "POST") {
    // (Only from the activity's own page, and only about itself.)
    if (request.initiator.empty()) return answer(403, kJson, "{}", r);
    Report report;
    Study now;
    report.what = Report::What::Finished;
    if (!ai::parse_json(allocator_, StringView(request.body)).get("complete").as_bool()) return answer(400, kJson, "{}", r);
    return courses_.report(lesson, report, &now) ? answer(200, kJson, "{}", r) : answer(500, kJson, "{}", r);
  }
  if (path.starts_with(kH5pCorePath)) {
    for (const H5pFile& f : h5p_core())
      if (f.path == path.without_prefix(kH5pCorePath.size())) return answer(200, type_of(f.path), {}, r) && r->body.append(f.data);
    return answer(404, "text/plain", {}, r);
  }
  const SharedPointer<Package> p = package(file);
  if (!p) return courses_.store().has(file.md5) ? damaged(r) : not_here(r);      // (deleted just now)
  if (path.starts_with(kH5pPackagePath)) return from_package(*p, path.without_prefix(kH5pPackagePath.size()), r);
  if (!path.empty()) return answer(404, "text/plain", {}, r);
  String page(allocator_);
  {
    kernel::ScopedMutex guard(p->lock);
    if (!h5p_page(allocator_, p->zip, lesson.title(), lesson.channel->language(lesson.node().language), &page)) return damaged(r);
  }
  return answer(200, kHtml, page, r);
}

bool CoursePages::exchange(const browser::NetRequest& request, browser::NetResponse* r) {
  Address address(allocator_);
  Lesson lesson;
  r->headers.clear();
  r->redirected = r->opaque = false;
  if (!r->url.assign(request.url)) [[unlikely]] return false;
  if (!parse(request.url, &address)) {
    (void)r->error.assign("This is not part of the course. Education does not use the network to show courses.");
    return false;
  }
  if (!is_allowed(request, address)) return answer(403, "text/plain", {}, r);
  const bool post = request.method == "POST", head = request.method == "HEAD";
  const bool told = post && address.app && address.path == kH5pReport;      // (an activity says what was done with it, and an app may not)
  if ((!post || (address.app && !told)) && !head && !(request.method == "GET")) return answer(405, "text/plain", {}, r);
  if (address.quiz) return quiz_pages(request, address, r) && (!head || (r->body.clear(), true));
  if (!courses_.lesson(address.node, &lesson)) return message(410, "The course is not here any more", "It was deleted, or a newer version without this part took its place.", r);
  if (!address.app) {
    if (!lesson_page(request, lesson, address, r)) return false;
  } else {
    const ContentFile* file = nullptr;
    if (look_of(courses_.store(), lesson, &file) != Look::Page || !file || (file->type != FileType::Zip && file->type != FileType::Epub && file->type != FileType::H5p)) return not_here(r);
    if (!(file->type == FileType::H5p ? h5p_pages(request, lesson, *file, address, r) : told ? answer(405, "text/plain", {}, r) : app_page(lesson, *file, address, r))) return false;
  }
  if (head) r->body.clear();
  return true;
}

bool CoursePages::fetch(StringView address, browser::PageResult* result) {
  browser::NetResponse response(allocator_);
  browser::NetRequest request;
  String url(allocator_);
  if (!url.assign(address)) [[unlikely]] return false;
  for (uint32_t hop = 0; hop < 3; ++hop) {
    request.url = url;
    if (!exchange(request, &response)) {
      (void)result->error.assign(response.error);
      return false;
    }
    if (response.status != 302) break;
    constexpr StringView kLocation = "Location: ";
    if (!url.assign(response.headers.view().without_prefix(kLocation.size()).trimmed())) [[unlikely]] return false;
  }
  constexpr StringView kType = "Content-Type: ";
  result->status = response.status;
  result->body.clear();
  return result->final_address.assign(url) && result->content_type.assign(response.headers.view().without_prefix(kType.size()).trimmed()) && result->body.append(response.body.view());
}

bool CoursePages::post(StringView, StringView, StringView, browser::PageResult* result) {
  (void)result->error.assign("Nothing is sent from a course.");
  return false;
}

}  // namespace education
