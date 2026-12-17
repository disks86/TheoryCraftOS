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

// Hands what is in the courses to the browser's page view, as if everything in them were a web site of its own:
//
//   https://<number of the node>.lesson.internal/     the page made here around an exercise, a video, a recording or slides
//   https://<number of the quiz>.quiz.internal/       the page made here around the questions of a quiz that a teacher gave
//   https://<number of the node>.app.internal/<path>  what is in the package of an interactive app, of a book or of an H5P activity
//
// The programs in an app come from outside and are not trusted: they have an address of their own, so that they reach neither other things in the courses nor what
// the learner has done. Only the pages made here may tell what was learned, and an H5P activity that it is finished. Nothing else can be reached through this: every other address is refused, whatever a
// page asks for, so learning never touches the network.
#pragma once
#include "Browser/IPageLoader.hpp"
#include "Education/CourseStore.hpp"
#include "Education/Learners.hpp"
#include "Kernel/Sync.hpp"
#include "Media/Zip.hpp"

namespace education {

// Something in a channel.
struct Lesson {
  SharedPointer<Channel> channel;
  uint32_t index = 0;
  const Node& node() const { return channel->node(index); }
  StringView title() const { return channel->title(index); }
  ArrayView<const ContentFile> files() const { return channel->files(node()); }
};

// What a learner did.
struct Report {
  enum class What : uint8_t { Answered, Played, Read, Used, Finished };
  What what = What::Used;
  bool right = false;                    // Answered
  uint32_t seconds = 0;                  // Played, Used: more of them
  uint32_t length = 0;                   // Played: of the whole, in seconds; Read: the pages there are
  uint32_t seen = 0;                     // Read: the pages read
  uint32_t place = 0;                    // Played, Read: where the learner is
};

// A quiz as the learner sees it.
struct Quiz {
  struct Question {
    explicit Question(allocators::IAllocator& a) : item(a), title(a) {}
    Id node;                             // the exercise it is from
    String item, title;                  // its name there, and the exercise's
  };
  explicit Quiz(allocators::IAllocator& a) : title(a), questions(a) {}
  String title;
  List<UniquePointer<Question>> questions;
  QuizTry tried;
  bool over = false;                     // handed in, or closed by the teacher: no more answers
};

// The questions of an exercise.
class ExerciseFile {
 public:
  explicit ExerciseFile(allocators::IAllocator& a) : allocator_(a), names_(a) {}
  ~ExerciseFile();
  // False if it is not here or cannot be read.
  [[nodiscard]] bool open(CourseStore& store, const Lesson& lesson);
  ArrayView<const String> names() const { return names_.view(); }
  // Whether the player can show all of the question and tell a right answer from a wrong one.
  bool can_check(StringView name);

 private:
  struct Opened;
  allocators::IAllocator& allocator_;
  UniquePointer<Opened> opened_;
  List<String> names_;
};

// Where the courses are found (CourseService). Used by several threads at once.
class ICourses {
 public:
  virtual CourseStore& store() = 0;
  // False if there is no such thing in the channels that are here.
  [[nodiscard]] virtual bool lesson(const Id& node, Lesson* out) = 0;
  // How far the learner is with it.
  virtual Study study(const Lesson& lesson) const = 0;
  // Adds to it; *now is how it stands then. False if it could not be kept.
  [[nodiscard]] virtual bool report(const Lesson& lesson, const Report& report, Study* now) = 0;
  // A quiz that the learner was given. False if there is none of that number, or not for this one.
  [[nodiscard]] virtual bool quiz(const Id& id, Quiz* out) = 0;
  // An answer to one of its questions; a later one takes its place. False if the quiz is over, or it could not be kept.
  [[nodiscard]] virtual bool quiz_answer(const Id& id, uint32_t question, bool right) = 0;
  [[nodiscard]] virtual bool quiz_finish(const Id& id) = 0;

 protected:
  constexpr ICourses() = default;
  ~ICourses() = default;
};

// How something is shown.
enum class Look : uint8_t {
  Nothing,       // it is not here, or this system cannot show it
  Page,          // by the page view, at lesson_address()
  Pdf,           // by the viewer of PDF documents
};
// `file` is what is shown: the document, the package, the video. May be null.
[[nodiscard]] Look look_of(const CourseStore& store, const Lesson& lesson, const ContentFile** file);
[[nodiscard]] bool lesson_address(const Lesson& lesson, String* out);
// The node an address of this kind belongs to. False for any other address.
[[nodiscard]] bool parse_address(allocators::IAllocator& allocator, StringView address, Id* node);
[[nodiscard]] bool quiz_address(const Id& quiz, String* out);
[[nodiscard]] bool parse_quiz_address(allocators::IAllocator& allocator, StringView address, Id* quiz);

class CoursePages final : public browser::IPageLoader {
 public:
  static constexpr uint64_t kMaxBodyBytes = 96u << 20;
  static constexpr uint32_t kPackages = 3;

  CoursePages(ICourses& courses, allocators::IAllocator& allocator) : courses_(courses), allocator_(allocator) {}
  bool exchange(const browser::NetRequest& request, browser::NetResponse* response) override;
  bool fetch(StringView address, browser::PageResult* result) override;
  bool post(StringView address, StringView content_type, StringView body, browser::PageResult* result) override;
  UniquePointer<media::IByteSource> open_source(const browser::NetRequest& request) override;
  // Closes the packages that were read last, so that their files can be deleted.
  void let_go();

 private:
  struct Address;
  struct Package;
  bool parse(StringView url, Address* out) const;
  bool is_allowed(const browser::NetRequest& request, const Address& address) const;
  SharedPointer<Package> package(const ContentFile& file);
  bool from_package(Package& package, StringView path, browser::NetResponse* r);
  bool exercise_page(const Lesson& lesson, Package& package, browser::NetResponse* r);
  bool media_page(const Lesson& lesson, browser::NetResponse* r);
  bool app_page(const Lesson& lesson, const ContentFile& file, const Address& address, browser::NetResponse* r);
  bool h5p_pages(const browser::NetRequest& request, const Lesson& lesson, const ContentFile& file, const Address& address, browser::NetResponse* r);
  bool book_page(const Lesson& lesson, Package& package, StringView path, browser::NetResponse* r);
  bool lesson_page(const browser::NetRequest& request, const Lesson& lesson, const Address& address, browser::NetResponse* r);
  bool quiz_pages(const browser::NetRequest& request, const Address& address, browser::NetResponse* r);
  bool quiz_page(const Quiz& quiz, browser::NetResponse* r);
  bool take_report(const browser::NetRequest& request, const Lesson& lesson, bool answer, browser::NetResponse* r);

  ICourses& courses_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;                            // of the next two
  SharedPointer<Package> packages_[kPackages];    // the ones used last
  uint32_t next_ = 0;
};

}  // namespace education
