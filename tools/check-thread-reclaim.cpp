// Host check of fix 272 (issue #112): a host thread that nobody joins is detached when its thread
// object goes away (include/xbox360ps5/thread_reclaim.hpp, xenia/base/threading_posix.cc).
//  (a) the state: an object that never started a thread (or adopted one) claims nothing; a started
//      thread is joined by the first waiter or detached by its object, exactly once; the log line's
//      counts;
//  (b) on POSIX hosts, real threads with the core's protocol (Started after pthread_create, the
//      waiter's post_execution joins on its claim, the object's destructor detaches on its claim):
//      2000 threads that end without a wait, their objects released before, after and on the
//      thread itself (as XThread's DisownSelf), all start under an address-space budget that holds
//      six of their stacks; the same run without the destructor's detach (as before fix 272) runs
//      out of threads; a waited thread is joined once and not detached; 2000 races of a waiter
//      against the object's release end each thread exactly once;
//  (c) the tree: threading_posix.cc includes the header, claims the join in post_execution, marks
//      the thread started after pthread_create succeeded, detaches it in the thread object's
//      destructor and logs the counts; no joined_ flag is left.
// A tree without fix 272 (assemble.py --skip-fix 272) has no thread_reclaim.hpp: nothing to check,
// unless its SOURCES.json lists fix 272 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/thread_reclaim.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/272-thread-reclaim.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 272 as applied, but the tree has no xbox360ps5/thread_reclaim.hpp\n");
    return 1;
  }
  std::printf("skip check-thread-reclaim (fix 272 left out of this tree)\n");
  return 0;
}
#else
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/thread_reclaim.hpp"

#if !defined(_WIN32) && __has_include(<pthread.h>) && __has_include(<sys/resource.h>)
#define CHECK_THREADS 1
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#else
#define CHECK_THREADS 0
#endif

namespace {

int failures = 0;

#define CHECK(cond, ...)                                     \
  do {                                                       \
    if (!(cond)) {                                           \
      std::printf("FAIL line %d: %s: ", __LINE__, #cond);    \
      std::printf(__VA_ARGS__);                              \
      std::printf("\n");                                     \
      ++failures;                                            \
    }                                                        \
  } while (0)

namespace tr = xbox360ps5::thread_reclaim;

void CheckState() {
  const uint64_t joined0 = tr::joined_count.load();
  const uint64_t detached0 = tr::detached_count.load();
  {
    // Not started (pthread_create failed) or adopted: never joined, never detached.
    tr::State s{tr::kNotOurs};
    CHECK(!tr::ClaimJoin(s), "a thread that never started was claimed for a join");
    CHECK(tr::ClaimDetach(s) == 0, "a thread that never started was claimed for a detach");
    CHECK(s.load() == tr::kNotOurs, "state %u", unsigned(s.load()));
  }
  {
    // A waiter first: joined once, then neither a second join nor the object's detach.
    tr::State s{tr::kNotOurs};
    tr::Started(s);
    CHECK(s.load() == tr::kOpen, "Started left state %u", unsigned(s.load()));
    CHECK(tr::ClaimJoin(s), "the first waiter did not claim the join");
    CHECK(!tr::ClaimJoin(s), "a second waiter claimed the join too");
    CHECK(tr::ClaimDetach(s) == 0, "the object detached a joined thread");
    CHECK(s.load() == tr::kJoining, "state %u", unsigned(s.load()));
  }
  {
    // The object first: detached once, no join afterwards.
    tr::State s{tr::kNotOurs};
    tr::Started(s);
    const uint64_t n = tr::ClaimDetach(s);
    CHECK(n == detached0 + 1, "ClaimDetach returned %llu, expected %llu", (unsigned long long)n,
          (unsigned long long)(detached0 + 1));
    CHECK(tr::ClaimDetach(s) == 0, "a second detach claim");
    CHECK(!tr::ClaimJoin(s), "a waiter claimed a join of a detached thread");
    CHECK(s.load() == tr::kDetached, "state %u", unsigned(s.load()));
  }
  CHECK(tr::joined_count.load() == joined0 + 1, "joins counted %llu",
        (unsigned long long)(tr::joined_count.load() - joined0));
  CHECK(tr::detached_count.load() == detached0 + 1, "detaches counted %llu",
        (unsigned long long)(tr::detached_count.load() - detached0));
  // The log's line: the first, then every 256th.
  CHECK(tr::WorthALine(1) && tr::WorthALine(256) && tr::WorthALine(512) && tr::WorthALine(1024),
        "the first and every 256th detach get a line");
  CHECK(!tr::WorthALine(0) && !tr::WorthALine(2) && !tr::WorthALine(255) && !tr::WorthALine(257),
        "other counts get no line");
}

#if CHECK_THREADS
// The core's protocol (threading_posix.cc, PosixCondition<Thread>), without the rest of it.
std::atomic<uint64_t> joins{0};
std::atomic<uint64_t> detaches{0};
bool detach_in_destructor = true;  // false: as before fix 272

struct Obj {
  pthread_t thread{};
  tr::State reclaim{tr::kNotOurs};
  std::mutex mutex;
  std::condition_variable cond;
  bool signaled = false;

  bool Start(void* (*routine)(void*), void* arg, size_t stack_size) {
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    if (stack_size) pthread_attr_setstacksize(&attr, stack_size);
    const int rc = pthread_create(&thread, &attr, routine, arg);
    pthread_attr_destroy(&attr);
    if (rc != 0) return false;
    tr::Started(reclaim);
    return true;
  }
  void Signal() {
    std::lock_guard<std::mutex> lock(mutex);
    signaled = true;
    cond.notify_all();
  }
  // A wait the thread satisfied, then post_execution.
  void Wait() {
    {
      std::unique_lock<std::mutex> lock(mutex);
      cond.wait(lock, [this] { return signaled; });
    }
    PostExecution();
  }
  void PostExecution() {
    if (tr::ClaimJoin(reclaim)) {
      CHECK(pthread_join(thread, nullptr) == 0, "pthread_join failed");
      joins.fetch_add(1);
    }
  }
  ~Obj() {
    if (!detach_in_destructor) return;
    if (tr::ClaimDetach(reclaim)) {
      CHECK(pthread_detach(thread) == 0, "pthread_detach failed");
      detaches.fetch_add(1);
    }
  }
};

constexpr int kThreads = 2000;
constexpr size_t kBigStack = size_t(128) << 20;

struct Job {
  std::atomic<int> go{0};
  std::atomic<int> done{0};
  Obj* release_on_thread = nullptr;  // the thread releases its own object (XThread's DisownSelf)
};

void* JobRoutine(void* arg) {
  auto* job = static_cast<Job*>(arg);
  while (!job->go.load(std::memory_order_acquire)) sched_yield();
  if (job->release_on_thread) delete job->release_on_thread;
  job->done.store(1, std::memory_order_release);
  return nullptr;
}

void SleepMs(int ms) {
  timespec t{0, long(ms) * 1000000L};
  nanosleep(&t, nullptr);
}

// 2000 threads that end with no wait on them. Returns the index of the first thread that could not
// be created within 3 s, or kThreads when all were. Each thread's stack is kBigStack, under an
// address-space limit that holds about six of them.
int FireAndForget() {
  {
    long pages = 0;
    std::ifstream statm("/proc/self/statm");
    statm >> pages;
    rlimit limit{};
    const rlim_t budget = rlim_t(pages) * rlim_t(sysconf(_SC_PAGESIZE)) + rlim_t(6) * kBigStack + (rlim_t(64) << 20);
    limit.rlim_cur = budget;
    limit.rlim_max = budget;
    if (setrlimit(RLIMIT_AS, &limit) != 0) {
      std::printf("note: setrlimit(RLIMIT_AS) failed (errno %d); the budget is not enforced\n", errno);
    }
  }
  for (int i = 0; i < kThreads; ++i) {
    auto* job = new Job;
    auto* obj = new Obj;
    const int how = i % 3;  // 0: released while running, 1: after it ended, 2: by the thread itself
    if (how == 2) job->release_on_thread = obj;
    bool started = false;
    for (int tries = 0; tries < 3000 && !(started = obj->Start(JobRoutine, job, kBigStack)); ++tries) {
      SleepMs(1);
    }
    if (!started) {
      delete obj;
      delete job;
      return i;
    }
    if (how == 0) {
      delete obj;  // the guest closed the handle while the thread runs
      job->go.store(1, std::memory_order_release);
    } else {
      job->go.store(1, std::memory_order_release);
    }
    while (!job->done.load(std::memory_order_acquire)) sched_yield();
    if (how == 1) delete obj;  // the handle closed after the thread ended
    delete job;
  }
  return kThreads;
}

// Runs FireAndForget in a child process (its own address-space limit), with or without the
// destructor's detach. Returns the child's count of threads created.
int FireAndForgetInChild(bool detach) {
  std::fflush(stdout);
  const pid_t pid = fork();
  if (pid == 0) {
    detach_in_destructor = detach;
    const int created = FireAndForget();
    std::fflush(stdout);
    _exit(created == kThreads ? 0 : (failures ? 2 : 3));
  }
  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status)) return -1;
  switch (WEXITSTATUS(status)) {
    case 0: return kThreads;
    case 3: return 0;  // ran out of threads
    default: return -2;
  }
}

void CheckWaitedThread() {
  const uint64_t joins0 = joins.load(), detaches0 = detaches.load();
  auto* job = new Job;
  job->go.store(1);
  auto* obj = new Obj;
  CHECK(obj->Start(
            [](void* arg) -> void* {
              auto* o = static_cast<Obj*>(arg);
              o->Signal();
              return nullptr;
            },
            obj, 0),
        "a waited thread did not start");
  obj->Wait();
  obj->PostExecution();  // a second wait on the same handle
  delete obj;
  delete job;
  CHECK(joins.load() == joins0 + 1, "a waited thread was joined %llu times",
        (unsigned long long)(joins.load() - joins0));
  CHECK(detaches.load() == detaches0, "a joined thread was detached too");
}

// Threads ending while a waiter arrives (it holds its own reference, as a guest wait does) or while
// the handle is closed: every thread is joined by the waiter or detached by its object, once.
void CheckRaces() {
  const uint64_t joins0 = joins.load(), detaches0 = detaches.load();
  constexpr int kRaces = 2000;
  int waited = 0;
  for (int i = 0; i < kRaces; ++i) {
    auto obj = std::make_shared<Obj>();
    Obj* raw = obj.get();
    if (i & 1) {
      // No wait: the handle closes while the thread runs or has just ended (the thread does not
      // touch the object, which the guest's thread keeps alive in the core by its self-reference).
      CHECK(raw->Start(
                [](void*) -> void* {
                  sched_yield();
                  return nullptr;
                },
                nullptr, 0),
            "race %d: the thread did not start", i);
      if (i & 2) std::this_thread::yield();
      obj.reset();
      continue;
    }
    ++waited;
    CHECK(raw->Start(
              [](void* arg) -> void* {
                static_cast<Obj*>(arg)->Signal();
                return nullptr;
              },
              raw, 0),
          "race %d: the thread did not start", i);
    std::thread waiter([held = obj, i] {
      if (i & 2) std::this_thread::yield();
      held->Wait();
    });
    if (i & 4) std::this_thread::yield();
    obj.reset();  // the handle closed; the waiter's reference keeps the object
    waiter.join();
  }
  // Detached threads end on their own; give the last ones a moment before the process goes on.
  SleepMs(50);
  const uint64_t joined = joins.load() - joins0, detached = detaches.load() - detaches0;
  CHECK(joined == uint64_t(waited), "%llu of %d waited threads were joined", (unsigned long long)joined, waited);
  CHECK(detached == uint64_t(kRaces - waited), "%llu of %d unwaited threads were detached",
        (unsigned long long)detached, kRaces - waited);
  std::printf("races: %llu joined by a waiter, %llu detached by their object\n", (unsigned long long)joined,
              (unsigned long long)detached);
}
#endif  // CHECK_THREADS

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

void CheckTree() {
  const std::string src = Read(".deps/xenia-canary/src/xenia/base/threading_posix.cc");
  if (src.empty()) {
    std::printf("FAIL: no .deps/xenia-canary/src/xenia/base/threading_posix.cc (run from the tree's root)\n");
    ++failures;
    return;
  }
  CHECK(src.find("#include \"xbox360ps5/thread_reclaim.hpp\"") != std::string::npos, "the header is not included");
  CHECK(src.find("std::atomic<bool> joined_") == std::string::npos, "the old joined_ flag is still there");
  const size_t cls = src.find("class PosixCondition<Thread> final");
  CHECK(cls != std::string::npos, "no PosixCondition<Thread>");
  if (cls == std::string::npos) return;
  CHECK(src.find("xbox360ps5::thread_reclaim::State reclaim_{", cls) != std::string::npos, "no reclaim_ member");
  CHECK(src.find("xbox360ps5::thread_reclaim::kNotOurs}", cls) != std::string::npos,
        "reclaim_ does not start as kNotOurs");
  // Started only after pthread_create succeeded.
  const size_t create = src.find("if (pthread_create(&thread_, &attr, ThreadStartRoutine, start_data) != 0) {", cls);
  const size_t started = src.find("xbox360ps5::thread_reclaim::Started(reclaim_);", cls);
  CHECK(create != std::string::npos && started != std::string::npos && started > create,
        "Started(reclaim_) does not follow pthread_create");
  if (create != std::string::npos && started != std::string::npos) {
    const size_t fail_return = src.find("return false;", create);
    CHECK(fail_return < started, "Started(reclaim_) comes before the failure's return");
    CHECK(started - create < 300, "Started(reclaim_) is not right after pthread_create");
  }
  // The thread object's destructor detaches on its claim.
  const size_t dtor = src.find("~PosixCondition() override {", cls);
  const size_t dtor_end = src.find("bool Signal() override { return true; }", dtor);
  CHECK(dtor != std::string::npos && dtor_end != std::string::npos, "no destructor of PosixCondition<Thread>");
  if (dtor != std::string::npos && dtor_end != std::string::npos) {
    const std::string body = src.substr(dtor, dtor_end - dtor);
    const size_t claim = body.find("xbox360ps5::thread_reclaim::ClaimDetach(reclaim_)");
    CHECK(claim != std::string::npos, "the destructor does not claim the detach");
    CHECK(claim != std::string::npos && body.find("pthread_detach(thread_);", claim) != std::string::npos,
          "the destructor does not detach on its claim");
    CHECK(body.find("Threads (fix 272): {} host thread(s) detached when their object") != std::string::npos,
          "no log line");
    CHECK(body.find("xbox360ps5::thread_reclaim::WorthALine(detached)") != std::string::npos,
          "the log line is not limited");
  }
  // post_execution joins on its claim only.
  const size_t post = src.find("void post_execution() override {", cls);
  CHECK(post != std::string::npos, "no post_execution of PosixCondition<Thread>");
  if (post != std::string::npos) {
    const size_t join_claim = src.find("if (thread_ && xbox360ps5::thread_reclaim::ClaimJoin(reclaim_)) {", post);
    const size_t join = src.find("pthread_join(thread_, nullptr);", post);
    CHECK(join_claim != std::string::npos && join != std::string::npos && join_claim < join && join - join_claim < 120,
          "post_execution does not join on its claim");
  }
}

}  // namespace

int main() {
  CheckState();
#if CHECK_THREADS
  // Children first, before this process has threads of its own.
  const int fixed = FireAndForgetInChild(true);
  CHECK(fixed == kThreads, "with fix 272, %d of %d unwaited threads could be created", fixed, kThreads);
  const int before = FireAndForgetInChild(false);
  CHECK(before >= 0 && before < kThreads,
        "without the detach (as before fix 272) all %d unwaited threads were created: the budget does not "
        "hold (result %d)",
        kThreads, before);
  std::printf("unwaited threads: %d of %d created with fix 272; without it the run ran out (%d)\n", fixed,
              kThreads, before);
  CheckWaitedThread();
  CheckRaces();
#else
  std::printf("note: no POSIX threads on this host; the thread runs are left to Linux\n");
#endif
  CheckTree();
  if (failures) {
    std::printf("check-thread-reclaim: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-thread-reclaim: all passed\n");
  return 0;
}
#endif
