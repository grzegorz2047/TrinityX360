// SPDX-License-Identifier: MIT
// Fix 210 (tools/source-1.0.2/fixes/210-root-elevate-reliability.patch, issue #94): "Unlimited write
// speed (root)" on the first start. On 1.0.8-work-fix184 (session A, 15 starts) 4 requests failed, each
// with the helper's target_preflight error=16 (target_state threads=2 cred_refs=2: the app's second
// thread had not taken its credential reference yet), which the client gave as EACCES, and every failed
// start then polled euid for timeout_ms (8 s) before the launcher. Here, on a fake clock, the
// orchestration AttemptEarly runs on the console (RunReliable with SystemOps):
//  (a) only EBUSY (the client's APPLY_FAILED) is asked again, after 150 then 300 ms, at most 3 requests,
//      and never once the first request is kRetryBudgetMs (1.5 s) old;
//  (b) a timeout (ETIMEDOUT, EAGAIN), a refusal (EACCES: ROLLBACK_FAILED, INVALID_REQUEST, ...), no
//      backend (ECONNREFUSED) or a missing helper (ENOENT) is never repeated and costs no wait;
//  (c) euid 0 is checked between requests (a granted request whose answer was lost stops the retries);
//  (d) after a confirmed request euid is polled for at most 2 s (timeout_ms if lower), after a failed
//      one not at all;
//  (e) the gate (setting, pre-fix-165 setting, switch file), the per-process cap, already root;
//  (f) the boot.log line for each outcome;
//  (g) the assembled tree: AttemptEarly is RunReliable with the real operations (no loop of its own),
//      the LGPL client maps APPLY_FAILED to EBUSY with its modification notice, no resident-daemon
//      fallback, still no raw POSIX file calls (186f).
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#define XBOX360PS5_ELEVATE_PROBE_NO_SYSTEM 1
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/elevate_probe.hpp"

namespace {
namespace fs = std::filesystem;
namespace ep = xbox360ps5::elevate_probe;
const std::string kRoot = "/data/homebrew/PPSA83600";

int failures = 0;
void Expect(bool cond, const std::string& what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}
std::string Read(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream t;
  t << f.rdbuf();
  return t.str();
}

// One scripted ELV1 request: how it ends and how long it takes on the fake clock.
struct Step {
  bool ok = false;
  int err = 0;
  int ms = 40;
  bool grants_root = false;  // euid 0 after it, whatever it answered
};

struct FakeOps {
  std::map<std::string, std::string> files;
  unsigned euid = 1;
  std::vector<Step> script;  // the last step repeats
  int requests = 0;
  int settle_polls_before_root = 0;  // after a granted request: polls before euid reads 0
  bool pending_root = false;
  int polls = 0;
  int64_t now = 1000;
  std::vector<int> sleeps;
  std::vector<std::string> order;

  std::string read_text(const std::string& path) {
    order.push_back("read:" + path);
    auto it = files.find(path);
    return it == files.end() ? std::string() : it->second;
  }
  unsigned geteuid() {
    if (pending_root && polls >= settle_polls_before_root) euid = 0;
    return euid;
  }
  bool data_write(const std::string&) {
    order.push_back("data_write");
    return true;
  }
  ep::ElevateResult elevate_request(long) {
    order.push_back("request");
    const Step s = script.empty() ? Step{} : script[size_t(requests) < script.size() ? requests : script.size() - 1];
    ++requests;
    now += s.ms;
    if (s.grants_root || s.ok) {
      if (settle_polls_before_root == 0) euid = 0;
      else pending_root = true;
    }
    ep::ElevateResult r;
    r.attempted = true;
    r.ok = s.ok;
    r.err = s.ok ? 0 : s.err;
    return r;
  }
  void sleep_ms(int ms) {
    sleeps.push_back(ms);
    now += ms;
    if (pending_root) ++polls;
  }
  int64_t now_ms() { return now; }
};

FakeOps SettingOn(std::vector<Step> script) {
  FakeOps o;
  o.files[ep::SettingsFile(kRoot)] = "language=pl\nunlimited_write=1\n";
  o.script = std::move(script);
  return o;
}
ep::Result Go(FakeOps& o) {
  ep::AttemptCounter().store(0);
  return ep::RunReliable(o, kRoot, 4242);
}
int SleptMs(const FakeOps& o) {
  int t = 0;
  for (int s : o.sleeps) t += s;
  return t;
}

void Helpers() {
  Expect(ep::RetryAfter(EBUSY), "(a) EBUSY (the helper's busy preflight) is asked again");
  for (int err : {EACCES, ETIMEDOUT, EAGAIN, EWOULDBLOCK, ECONNREFUSED, ECONNRESET, EPIPE, EINTR, EPROTO,
                  ESRCH, EPERM, ENOENT, EINVAL, EFBIG, EIO})
    Expect(!ep::RetryAfter(err), "(a)(b) errno " + std::to_string(err) + " is not asked again");
  Expect(ep::RetryDelayMs(1) == 150 && ep::RetryDelayMs(2) == 300, "(a) 150 then 300 ms between requests");
  Expect(ep::kMaxRequests == 3 && ep::kRetryBudgetMs == 1500, "(a) at most 3 requests within 1.5 s");
  Expect(ep::SettleLimitMs(false, 8000) == 0, "(d) a failed request: no wait (was timeout_ms, 8 s)");
  Expect(ep::SettleLimitMs(true, 8000) == 2000 && ep::SettleLimitMs(true, 500) == 500 &&
             ep::SettleLimitMs(true, 0) == 0,
         "(d) a confirmed request: at most 2 s, or timeout_ms if lower");
}

void Retries() {
  {  // The session-A race: busy once, granted on the second request.
    FakeOps o = SettingOn({{false, EBUSY, 40}, {true, 0, 40}});
    const ep::Result r = Go(o);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyElfldr && r.requests == 2 &&
               o.sleeps.size() == 1 && o.sleeps[0] == 150 && r.waited_ms == 0 && r.request_ms == 230,
           "(a) EBUSY then granted: 2 requests, 150 ms apart, no settle wait");
  }
  {  // Busy every time: 3 requests, 150 + 300 ms, then UID 1 at once.
    FakeOps o = SettingOn({{false, EBUSY, 40}});
    const ep::Result r = Go(o);
    Expect(r.outcome == ep::Outcome::kNotElevated && r.backend == ep::Backend::kNone && r.requests == 3 &&
               r.helper_errno == EBUSY && o.sleeps == std::vector<int>({150, 300}) && r.waited_ms == 0 &&
               r.request_ms == 570,
           "(a) EBUSY three times: 3 requests in 570 ms, then running at UID 1 with no wait");
  }
  {  // Slow busy answers: the budget stops the retries.
    FakeOps o = SettingOn({{false, EBUSY, 700}});
    const ep::Result r = Go(o);
    Expect(r.requests == 2 && o.sleeps == std::vector<int>({150}) && r.request_ms == 1550,
           "(a) a request of 700 ms: asked once more (850 ms < 1.5 s), not a third time (1550 + 300 ms)");
    FakeOps o2 = SettingOn({{false, EBUSY, 1400}});
    const ep::Result r2 = Go(o2);
    Expect(r2.requests == 1 && o2.sleeps.empty(), "(a) a first request of 1.4 s: not asked again (1.4 + 0.15 s)");
  }
}

void NoRetry() {
  // (b) Timeouts: the client's 5 s socket timeouts never multiply (the PR's first version: up to 4 x 5 s).
  for (int err : {ETIMEDOUT, EAGAIN}) {
    FakeOps o = SettingOn({{false, err, 5000}});
    const ep::Result r = Go(o);
    Expect(r.requests == 1 && o.sleeps.empty() && r.waited_ms == 0 && r.outcome == ep::Outcome::kNotElevated,
           "(b) a timeout (errno " + std::to_string(err) + ") is not repeated and adds no wait");
  }
  // Refusals (EACCES now means ROLLBACK_FAILED, INVALID_REQUEST, UNSUPPORTED_*, PROTOCOL_ERROR), no
  // backend, no helper, target mismatch, prepare failed, a broken connection.
  for (int err : {EACCES, ECONNREFUSED, ENOENT, ESRCH, EPERM, EPROTO, ECONNRESET, EPIPE, EFBIG, EINVAL}) {
    FakeOps o = SettingOn({{false, err, 5}});
    const ep::Result r = Go(o);
    Expect(r.requests == 1 && o.sleeps.empty() && r.waited_ms == 0 && r.helper_errno == err &&
               r.outcome == ep::Outcome::kNotElevated,
           "(b) errno " + std::to_string(err) + ": one request, no retry, no 8 s wait");
  }
  {  // A failed request whose errno is 0 counts as EIO, not as success.
    FakeOps o = SettingOn({{false, 0, 5}});
    const ep::Result r = Go(o);
    Expect(r.helper_errno == EIO && r.requests == 1 && !r.elevated_after, "(b) no errno: EIO, not elevated");
  }
}

void BetweenRequests() {
  // (c) Busy answer, but euid 0 anyway (the grant happened, the answer was lost): stop, elevated.
  Step lost{false, EBUSY, 40, true};
  FakeOps o = SettingOn({lost, {true, 0, 40}});
  const ep::Result r = Go(o);
  Expect(r.requests == 1 && o.sleeps.empty() && r.elevated_after && r.outcome == ep::Outcome::kElevated,
         "(c) euid 0 after a failed request: no second request, elevated");
}

void Settle() {
  {  // Confirmed, euid 0 two polls later.
    FakeOps o = SettingOn({{true, 0, 40}});
    o.settle_polls_before_root = 2;
    const ep::Result r = Go(o);
    Expect(r.elevated_after && r.waited_ms == 2 * ep::kPollStepMs && o.sleeps.size() == 2,
           "(d) confirmed: euid polled until it is 0 (200 ms)");
  }
  {  // Confirmed, euid never 0: 2 s, not 8 s.
    FakeOps o = SettingOn({{true, 0, 40}});
    o.settle_polls_before_root = 1 << 30;
    const ep::Result r = Go(o);
    Expect(!r.elevated_after && r.waited_ms == ep::kSettleCapMs && SleptMs(o) == ep::kSettleCapMs,
           "(d) confirmed but never euid 0: 2 s at most");
  }
  {  // timeout_ms from the switch file still lowers it.
    FakeOps o = SettingOn({{true, 0, 40}});
    o.files[ep::SwitchFile(kRoot)] = "on\ntimeout_ms=500\n";
    o.settle_polls_before_root = 1 << 30;
    const ep::Result r = Go(o);
    Expect(r.waited_ms == 500, "(d) timeout_ms=500: 500 ms");
  }
  {  // No backend (the old 8 s black screen): nothing waited.
    FakeOps o = SettingOn({{false, ECONNREFUSED, 3}});
    const ep::Result r = Go(o);
    Expect(r.waited_ms == 0 && SleptMs(o) == 0 && o.now - 1000 == 3, "(d) no backend: 3 ms in all, no wait");
  }
}

void Gate() {
  {
    FakeOps o;
    const ep::Result r = Go(o);
    Expect(r.outcome == ep::Outcome::kOff && o.requests == 0 && o.order.size() == 3,
           "(e) no setting, no switch: off, three files read, nothing else");
  }
  {
    FakeOps o;
    o.files[std::string(ep::kInternalStorage) + "/settings.txt"] = "unlimited_write=1\n";
    o.script = {{true, 0, 10}};
    Expect(Go(o).outcome == ep::Outcome::kElevated, "(e) the pre-fix-165 settings file turns it on");
  }
  {
    FakeOps o;
    o.files[ep::SwitchFile(kRoot)] = "on\n";
    o.script = {{true, 0, 10}};
    Expect(Go(o).outcome == ep::Outcome::kElevated, "(e) the developer switch file turns it on");
  }
  {
    FakeOps o = SettingOn({{true, 0, 10}});
    o.files[ep::SettingsFile(kRoot)] = "unlimited_write=0\n";
    Expect(Go(o).outcome == ep::Outcome::kOff && o.requests == 0, "(e) unlimited_write=0: off");
  }
  {
    FakeOps o = SettingOn({{true, 0, 10}});
    o.euid = 0;
    const ep::Result r = Go(o);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kAlready && o.requests == 0,
           "(e) already root: no request");
  }
  {
    ep::AttemptCounter().store(0);
    int made = 0, capped = 0;
    for (int i = 0; i < 5; ++i) {
      FakeOps o = SettingOn({{false, ECONNREFUSED, 1}});
      o.files[ep::SwitchFile(kRoot)] = "on\nattempts=2\n";
      const ep::Result r = ep::RunReliable(o, kRoot, 100 + i);
      if (r.outcome == ep::Outcome::kCapped) {
        ++capped;
        Expect(o.requests == 0, "(e) capped: no request");
      } else {
        ++made;
      }
    }
    Expect(made == 2 && capped == 3, "(e) at most max_attempts attempts per process");
    ep::AttemptCounter().store(0);
  }
}

void Lines() {
  {
    FakeOps o = SettingOn({{false, EBUSY, 40}, {true, 0, 40}});
    const std::string line = ep::OutcomeLine(Go(o));
    Expect(line == "Unlimited write speed (fix 186): root granted (euid 0, 2 requests in 230 ms, waited 0 ms); "
                   "the per-app write limit is lifted.",
           "(f) granted line: " + line);
  }
  {
    FakeOps o = SettingOn({{false, ECONNREFUSED, 3}});
    const std::string line = ep::OutcomeLine(Go(o));
    Expect(line.find("could not elevate (client errno=" + std::to_string(ECONNREFUSED) + ", 1 request in 3 ms;") !=
                   std::string::npos &&
               line.find("running normally at UID 1.") != std::string::npos,
           "(f) failed line: " + line);
  }
  {
    FakeOps o = SettingOn({});
    o.euid = 0;
    Expect(ep::OutcomeLine(Go(o)) == "Unlimited write speed (fix 186): already running as root (euid 0).",
           "(f) already-root line");
    FakeOps off;
    Expect(ep::OutcomeLine(Go(off)).empty(), "(f) off: no line (silent)");
  }
}

std::string Body(const std::string& text, const std::string& head) {
  const size_t a = text.find(head);
  if (a == std::string::npos) return {};
  size_t depth = 0, i = text.find('{', a);
  for (; i < text.size(); ++i) {
    if (text[i] == '{') ++depth;
    if (text[i] == '}' && --depth == 0) break;
  }
  return text.substr(a, i - a + 1);
}

void Tree() {
  const std::string h = Read("include/xbox360ps5/elevate_probe.hpp");
  const std::string c = Read("port/vendor/lapy/lapy_elevation_client.c");
  Expect(!h.empty() && !c.empty(), "(g) assembled files present");
  const std::string early = Body(h, "inline Result AttemptEarly(");
  Expect(early.find("SystemOps ops;") != std::string::npos &&
             early.find("RunReliable(ops, data_root, (long)::getpid())") != std::string::npos &&
             early.find("OutcomeLine(r)") != std::string::npos,
         "(g) AttemptEarly runs RunReliable with the system operations and logs OutcomeLine");
  Expect(!early.empty() && early.find("while") == std::string::npos && early.find("for (") == std::string::npos &&
             early.find("lapy_elevation_request(") == std::string::npos &&
             early.find("sleep_for") == std::string::npos,
         "(g) AttemptEarly has no loop, wait or request of its own (the 8 s poll is gone)");
  const std::string ops = Body(h, "struct SystemOps {");
  Expect(ops.find("lapy_elevation_request((int32_t)pid, kHelperPath, nullptr)") != std::string::npos &&
             ops.find("(unsigned)::geteuid()") != std::string::npos && ops.find("DataWrite(path)") != std::string::npos &&
             ops.find("std::this_thread::sleep_for") != std::string::npos &&
             ops.find("std::chrono::steady_clock::now()") != std::string::npos,
         "(g) SystemOps: the LGPL client, geteuid, the std:: data probe, sleep and a steady clock");
  Expect(c.find("case LAPY_ELEVATION_APPLY_FAILED: return EBUSY;") != std::string::npos &&
             c.find("default: return EACCES;") != std::string::npos,
         "(g) the client gives APPLY_FAILED as EBUSY, the other refusals stay EACCES");
  Expect(c.find("SPDX-License-Identifier: LGPL-2.1-or-later") != std::string::npos &&
             c.find("2026-11-28 (fix 210)") != std::string::npos,
         "(g) the LGPL client keeps its licence and names fix 210's change (LGPL 2.1 section 2a)");
  Expect(h.find("download0/elevate_proc") == std::string::npos && h.find("Resident") == std::string::npos &&
             h.find("lapy_owned_result") == std::string::npos,
         "(g) no resident-daemon fallback");
  Expect(h.find("::umask(") == std::string::npos && h.find("O_CREAT") == std::string::npos &&
             h.find("::fsync(") == std::string::npos && h.find("::getuid(") == std::string::npos,
         "(g) still no raw ::umask/::open(O_CREAT)/::fsync/::getuid (186f)");
}
}  // namespace

int main() {
  Helpers();
  Retries();
  NoRetry();
  BetweenRequests();
  Settle();
  Gate();
  Lines();
  if (fs::exists("include/xbox360ps5/elevate_probe.hpp")) Tree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("root elevate retry: all checks passed\n");
  return 0;
}
