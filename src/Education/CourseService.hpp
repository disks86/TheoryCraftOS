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

// The work behind the Education window: the channels that are here, downloads, the learners and what they have done, with threads of its own which exist only while
// there is something to fetch. The window asks for things and shows status(); `changed` (called on one of the threads, or in the caller) says that something is
// new. Without threads (kernel::running() is false: the tests) everything is done at once in the caller.
//
// What is still to be fetched is kept on disk: after a restart, or when the network is gone, resume() goes on where it stopped.
#pragma once
#include <stdint.h>
#include "Education/Catalog.hpp"
#include "Education/CoursePages.hpp"
#include "Education/Classroom.hpp"
#include "Education/CourseStore.hpp"
#include "Education/Learners.hpp"
#include "Kernel/Sync.hpp"

namespace education {

struct EducationHost {
  filesystem::IFileSystem* files = nullptr;
  INetwork* network = nullptr;      // null: nothing can be downloaded. Used by one thread at a time
  INetwork* lists = nullptr;        // another one for the list of channels, so that it can be asked for during a long download; null: it waits for its end
  Clock clock;
  uint64_t (*today)(void* context) = nullptr;      // seconds since 1970; null: not known
  void (*changed)(void* context) = nullptr;
  void* context = nullptr;
};

struct EducationStatus {
  explicit EducationStatus(allocators::IAllocator& a) : job(a), result(a), detail(a) {}
  String job;                            // what is being fetched; "": nothing
  Phase phase = Phase::Idle;
  uint64_t done = 0, total = 0, speed = 0;
  uint32_t waiting = 0;                  // behind it, or left from before
  bool stopped = false;                  // something waits, but nothing is done about it: resume()
  String result, detail;                 // how the last one ended; "": nothing to say
  bool failed = false;
  bool asking = false;                   // for the list of channels
  // These go up with every change of the channels or files here, the list of channels, the learners or what they did, and the classes.
  uint32_t courses_serial = 0, offers_serial = 0, learners_serial = 0, classes_serial = 0;
};

// What there is in a topic (or a channel), without what this system cannot show.
struct Amount {
  uint32_t things = 0, here = 0;         // things to learn from, and how many of them are on this computer
  uint32_t done = 0, begun = 0;          // by the learner, of those that are there at all
  uint32_t cannot_show = 0;
  uint64_t bytes = 0, missing = 0;       // of all files, each counted once, and of those that are not here
};

struct LearnerInfo {
  explicit LearnerInfo(allocators::IAllocator& a) : name(a) {}
  Id id;
  String name;
  uint32_t done = 0, begun = 0;
  uint64_t seconds = 0, last = 0;
};
using LearnerList = List<UniquePointer<LearnerInfo>>;

// For teachers.
struct ClassInfo {
  explicit ClassInfo(allocators::IAllocator& a) : name(a) {}
  Id id;
  String name;
  uint32_t members = 0;
};
using ClassList = List<UniquePointer<ClassInfo>>;

struct PlanInfo {
  explicit PlanInfo(allocators::IAllocator& a) : title(a) {}
  Id id;
  String title;
  bool quiz = false, chosen = false;     // chosen: the questions of the quiz are, and what it is made of stays
  Stage stage = Stage::Draft;
  uint32_t parts = 0, questions = 0;
  uint32_t members = 0, finished = 0;    // of the class, and those who are through with it
};
using PlanList = List<UniquePointer<PlanInfo>>;

// How one learner did with all of a lesson or quiz, or all learners with one part of it.
struct ReportLine {
  explicit ReportLine(allocators::IAllocator& a) : name(a) {}
  Id id;
  String name;
  Kind kind = Kind::Other;               // of the part
  uint32_t done = 0, of = 0;             // things finished or questions answered, or learners who did
  uint32_t right = 0, begun = 0;
  bool over = false;                     // a learner who is through with it
  uint64_t seconds = 0, last = 0;
};
using ReportList = List<UniquePointer<ReportLine>>;

// What a learner was given.
struct Assigned {
  explicit Assigned(allocators::IAllocator& a) : title(a), from(a) {}
  Id id;
  String title, from;                    // from: the class
  bool quiz = false, tried = false, over = false;
  uint32_t done = 0, of = 0, right = 0;
};
using AssignedList = List<UniquePointer<Assigned>>;

class CourseService final : public ICourses {
 public:
  static constexpr uint32_t kMaxWaiting = 500, kMostFound = 300, kMostRecent = 12, kMaxLearners = 500;
  using Channels = List<SharedPointer<Channel>>;

  CourseService(allocators::IAllocator& allocator, const EducationHost& host);
  ~CourseService();
  CourseService(const CourseService&) = delete;
  CourseService& operator=(const CourseService&) = delete;
  // Reads what is here (for large channels on a thread: they appear one by one). To be called once, before anything else.
  void start();

  [[nodiscard]] bool status(EducationStatus* out) const;
  // The channels that are here, sorted by name.
  [[nodiscard]] bool channels(Channels* out) const;
  SharedPointer<Channel> channel(const Id& id) const;
  // use(offers): must be quick and call nothing here.
  template <class F>
  void with_offers(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const ChannelOffers&>(offers_).view());
  }
  // Whether something of the channel is being fetched or waits for it, and for this very topic or thing.
  bool is_waiting(const Id& channel) const;
  bool is_waiting(const Id& channel, const Id& node) const;
  Amount amount(const Channel& channel, uint32_t node) const;
  bool is_here(const Lesson& lesson) const;
  // Things whose titles have all the words, in all channels.
  [[nodiscard]] bool search(StringView words, List<Lesson>* out) const;
  // What the learner began and has not finished, the last one first.
  [[nodiscard]] bool recent(List<Lesson>* out) const;

  // The commands. False: not possible (no network, too many, not there, already asked for).
  bool refresh_offers();
  bool add_channel(const Id& id, StringView name);        // its table of contents; also a newer version of one that is here
  bool download(const Channel& channel, uint32_t node);   // what is missing of a topic, or one thing
  bool import_folder(StringView path);                    // a drive or folder that Kolibri wrote
  bool resume();
  void cancel();                                          // the one in progress; those waiting go on
  void cancel_all();
  // Deletes the files of a topic or a thing; what is also in another channel, or elsewhere in this one, stays. No page of them may be open (CoursePages::let_go()).
  bool remove(const Channel& channel, uint32_t node);
  // Forgets the channel and deletes its files, except those that others have too. What was learned stays.
  bool remove_channel(const Id& id);

  // The learners. There is always one.
  [[nodiscard]] bool learners(LearnerList* out) const;
  Id learner() const;
  bool choose_learner(const Id& id);
  [[nodiscard]] bool add_learner(StringView name, Id* id);      // and chooses it
  [[nodiscard]] bool rename_learner(const Id& id, StringView name);
  [[nodiscard]] bool remove_learner(const Id& id);
  // "I have finished this", and "I want to begin again".
  bool finish(const Lesson& lesson);
  bool forget(const Lesson& lesson);

  // For teachers (ClassService.cpp). Like the learners, the classes belong to everybody who uses this computer. What is asked for of a class or a lesson that is gone
  // is false.
  [[nodiscard]] bool classes(ClassList* out) const;
  [[nodiscard]] bool add_class(StringView name, Id* id);
  [[nodiscard]] bool rename_class(const Id& id, StringView name);
  [[nodiscard]] bool remove_class(const Id& id);                  // with its lessons and quizzes, and what was answered in those
  bool is_member(const Id& of, const Id& learner) const;
  [[nodiscard]] bool set_member(const Id& of, const Id& learner, bool on);
  // Lessons (things of the courses in an order) and quizzes (questions of exercises). They are drafts until they are given to the class.
  [[nodiscard]] bool plans(const Id& of, PlanList* out) const;
  [[nodiscard]] bool add_plan(const Id& of, StringView title, bool quiz, Id* id);
  [[nodiscard]] bool rename_plan(const Id& id, StringView title);
  [[nodiscard]] bool remove_plan(const Id& id);
  // One thing, or all in a topic; only exercises go into a quiz. What is in it already is not added again. Not possible for a quiz that was given.
  [[nodiscard]] bool add_to_plan(const Id& id, const Lesson& what, uint32_t* added);
  [[nodiscard]] bool remove_part(const Id& id, uint32_t index);
  [[nodiscard]] bool move_part(const Id& id, uint32_t index, bool down);
  [[nodiscard]] bool set_questions(const Id& id, uint32_t count);      // how many a quiz is to have
  enum class Given : uint8_t { Ok, NotThere, Empty, NoQuestions, NotSaved };      // NoQuestions: none of its exercises is on this computer, or can be checked
  Given give(const Id& id);                                       // also once more, after it was closed
  bool close_plan(const Id& id);
  // One line for each learner of the class, or for each part (for a quiz that was given: each question).
  [[nodiscard]] bool report_learners(const Id& plan, ReportList* out) const;
  [[nodiscard]] bool report_parts(const Id& plan, ReportList* out) const;
  // For the learner: what there is to do, and the things in a lesson (those whose course is here).
  [[nodiscard]] bool assigned(AssignedList* out) const;
  [[nodiscard]] bool lessons_of(const Id& plan, String* title, List<Lesson>* out);

  // Videos in a lower resolution where there is one; materials for teachers are shown; how large pages are shown, in percent.
  bool small_videos() const;
  void set_small_videos(bool on);
  bool teaching() const;
  void set_teaching(bool on);
  uint32_t zoom() const;
  void set_zoom(uint32_t percent);

  CourseStore& store() override { return store_; }
  [[nodiscard]] bool lesson(const Id& node, Lesson* out) override;
  Study study(const Lesson& lesson) const override;
  [[nodiscard]] bool report(const Lesson& lesson, const Report& report, Study* now) override;
  [[nodiscard]] bool quiz(const Id& id, Quiz* out) override;
  [[nodiscard]] bool quiz_answer(const Id& id, uint32_t question, bool right) override;
  [[nodiscard]] bool quiz_finish(const Id& id) override;

 private:
  struct Job {
    enum class Kind : uint8_t { Files, Index, Import, Offers };
    explicit Job(allocators::IAllocator& a) : nodes(a), title(a) {}
    Kind kind = Kind::Files;
    Id channel;
    List<Id> nodes;      // Files: the topics and things
    String title;        // also the path of an import
  };
  struct Files;      // (a set of files with their sizes)

  bool post(UniquePointer<Job> job);
  uint32_t lane_of(const Job& job) const { return host_.lists && job.kind == Job::Kind::Offers; }
  void wake(uint32_t lane);
  static void fetcher_main(void* self) { static_cast<CourseService*>(self)->work(0); }
  static void lists_main(void* self) { static_cast<CourseService*>(self)->work(1); }
  void work(uint32_t lane);
  // Whether the job is over, for better or worse; false: it stays for resume().
  bool do_files(Job& job);
  bool do_index(Job& job);
  bool do_import(Job& job);
  void do_offers();
  void read_channels();
  bool put_channel(SharedPointer<Channel> channel);
  bool node_wanted(const Channel& channel, uint32_t index) const;      // it can be shown, and is not for teachers alone
  // Adds the files that are needed to show things from `first` up to `end`.
  [[nodiscard]] bool collect(const Channel& channel, uint32_t first, uint32_t end, bool small, Files* out) const;
  bool remove_files(const Channel& channel, uint32_t first, uint32_t end);
  bool save_queue() const;
  void load_queue();
  bool save_settings() const;
  void load_settings();
  bool save_learner(const Id& id) const;
  Learner* current() const;      // (with the lock)
  Learner* learner_of(const Id& id) const;
  Id fresh_id();
  static bool comes_before(StringView a, StringView b);      // in a list of names
  void load_classes();
  bool save_classes();
  bool forget_quizzes(ArrayView<const Id> quizzes);
  bool choose_questions(ArrayView<const Id> exercises, uint32_t wanted, List<UniquePointer<QuizQuestion>>* out);
  bool change_quiz(const Id& id, uint32_t question, bool right, bool finish);
  const Plan* find_plan(const Id& id, const SchoolClass** of) const;      // (with the lock)
  static bool may_change(const Plan& plan) { return plan.questions.empty(); }
  static uint32_t parts_done(const Plan& plan, const Learner& who);
  static bool is_over(const Plan& plan, const Learner& who);
  static bool is_shown(const SchoolClass& of, const Plan& plan, const Learner& who);
  bool change_study(const Lesson& lesson, void (*change)(Study&, const Lesson&, const Report&), const Report& report, Study* now);
  void finished(StringView title, Result result, StringView detail, StringView good);
  void courses_changed();
  void tell() const { if (host_.changed) host_.changed(host_.context); }
  static void on_progress(void* self, const Progress&) { static_cast<CourseService*>(self)->tell(); }

  allocators::IAllocator& allocator_;
  EducationHost host_;
  CourseStore store_;
  database::sqlite::FileRegistry registry_;

  mutable kernel::Mutex lock_;      // of everything up to the next comment
  EducationStatus status_;
  Channels channels_;
  ChannelOffers offers_;
  List<UniquePointer<Learner>> learners_;
  Id learner_;
  Classroom classroom_;
  List<UniquePointer<Job>> jobs_;
  UniquePointer<Job> busy_;         // what lane 0 is at
  bool paused_ = false, working_[2] = {}, closing_ = false, reading_ = false;
  bool small_videos_ = false, teaching_ = false;
  uint32_t zoom_ = 100;
  uint64_t dice_ = 0;

  mutable kernel::Mutex save_lock_;      // one save at a time; taken before lock_
  uint32_t threads_ = 0;            // running (atomic)
  Progress progress_[2];            // of the lanes
};

}  // namespace education
