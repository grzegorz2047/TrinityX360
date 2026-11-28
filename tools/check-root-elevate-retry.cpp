// SPDX-License-Identifier: MIT
// Fix 210 (tools/source-1.0.2/fixes/210-root-elevate-reliability.patch, issue #94):
// Host check for reliable root elevation at launch:
//  (a) IsTransientError / ShouldTryResidentFallback / SettleLimitMs / RetryDelayMs / BackendName;
//  (b) No 8 s wait on failure: ECONNREFUSED, ENOENT, EPERM, EPROTO, EINVAL return immediately with
//      0 retries (on permanent errors) and waited_ms == 0;
//  (c) Transient EBUSY / EACCES / EAGAIN / ECONNRESET / ETIMEDOUT / EPIPE retry up to
//      kTransientMaxTries with bounded backoff (150/300/500 ms) so quick restarts succeed on the
//      first launch instead of falling back ~1 in 5 starts;
//  (d) Exhausted transient retries still return with waited_ms == 0 and skip the resident fallback;
//  (e) Resident Lapy daemon fallback (/download0/elevate_proc -> backend=lapy-resident) is tried
//      only when elfldr:9021 is unreachable (ECONNREFUSED) or helper missing (ENOENT);
//  (f) Settle polling runs ONLY after a backend reports success and is capped at kSettleTimeoutCapMs;
//  (g) Assembled tree preserves all fix-186f / LGPL-2.1 / MIT safety invariants.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh).
#undef NDEBUG
#define XBOX360PS5_ELEVATE_PROBE_NO_SYSTEM 1
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/elevate_probe.hpp"

namespace {
namespace fs = std::filesystem;
namespace ep = xbox360ps5::elevate_probe;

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

struct ReliableFakeOps {
  std::string switch_text = "on\n";
  unsigned uid = 1, euid = 1;
  bool data_ok = true;
  // Scripted elfldr outcomes per call (1st, 2nd, ...). After the vector ends, last entry repeats.
  std::vector<ep::ElevateResult> elfldr_script;
  int elevate_calls = 0;
  // Optional delay (in settle poll steps) before euid flips to 0 after helper_ok == true.
  int settle_polls_before_root = 0;
  int settle_polls_seen = 0;
  bool helper_flipped_root = false;
  // Resident daemon fake.
  bool resident_called = false;
  bool resident_ok = false;
  int resident_wait_ms = 0;
  // Recorded sleeps & order.
  std::vector<int> sleeps;
  std::vector<std::string> order;

  std::string read_text(const std::string&) {
    order.push_back("read_text");
    return switch_text;
  }
  unsigned getuid() { return uid; }
  unsigned geteuid() {
    if (helper_flipped_root && settle_polls_seen >= settle_polls_before_root) return 0;
    return euid;
  }
  bool data_write(const std::string&) {
    order.push_back("data_write");
    return data_ok;
  }
  void sleep_ms(int ms) {
    sleeps.push_back(ms);
    if (helper_flipped_root) ++settle_polls_seen;
  }
  ep::ElevateResult elevate_request(long) {
    order.push_back("elevate_request");
    const size_t idx = size_t(elevate_calls);
    ++elevate_calls;
    ep::ElevateResult r;
    if (!elfldr_script.empty()) {
      r = elfldr_script[idx < elfldr_script.size() ? idx : elfldr_script.size() - 1];
    }
    r.attempted = true;
    if (r.ok) {
      if (settle_polls_before_root == 0) euid = 0;
      else helper_flipped_root = true;
    }
    return r;
  }
  bool resident_request(long, int, int& waited_ms) {
    order.push_back("resident_request");
    resident_called = true;
    waited_ms += resident_wait_ms;
    if (resident_ok) euid = 0;
    return resident_ok;
  }
};

void CheckHelpers() {
  Expect(ep::IsTransientError(EBUSY), "(a) EBUSY is transient");
  Expect(ep::IsTransientError(EAGAIN), "(a) EAGAIN is transient");
  Expect(ep::IsTransientError(EACCES), "(a) EACCES (legacy APPLY_FAILED) is transient");
  Expect(ep::IsTransientError(ECONNRESET), "(a) ECONNRESET is transient");
  Expect(ep::IsTransientError(ETIMEDOUT), "(a) ETIMEDOUT is transient");
  Expect(ep::IsTransientError(EPIPE), "(a) EPIPE is transient");
  Expect(ep::IsTransientError(EINTR), "(a) EINTR is transient");

  Expect(!ep::IsTransientError(ECONNREFUSED), "(a) ECONNREFUSED is permanent (no retry)");
  Expect(!ep::IsTransientError(ENOENT), "(a) ENOENT is permanent (no retry)");
  Expect(!ep::IsTransientError(EPERM), "(a) EPERM is permanent (no retry)");
  Expect(!ep::IsTransientError(EINVAL), "(a) EINVAL is permanent (no retry)");
  Expect(!ep::IsTransientError(EFBIG), "(a) EFBIG is permanent (no retry)");
  Expect(!ep::IsTransientError(ESRCH), "(a) ESRCH is permanent (no retry)");
  Expect(!ep::IsTransientError(EPROTO), "(a) EPROTO is permanent (no retry)");

  Expect(ep::ShouldTryResidentFallback(ECONNREFUSED), "(a) ECONNREFUSED tries resident fallback");
  Expect(ep::ShouldTryResidentFallback(ENOENT), "(a) ENOENT tries resident fallback");
  Expect(!ep::ShouldTryResidentFallback(EBUSY), "(a) EBUSY does not try resident fallback");
  Expect(!ep::ShouldTryResidentFallback(EPERM), "(a) EPERM does not try resident fallback");
  Expect(!ep::ShouldTryResidentFallback(EPROTO), "(a) EPROTO does not try resident fallback");

  Expect(ep::SettleLimitMs(false, 8000) == 0, "(a) failed helper waits 0 ms (no 8 s stall)");
  Expect(ep::SettleLimitMs(true, 8000) == ep::kSettleTimeoutCapMs, "(a) settle wait capped at 2000 ms");
  Expect(ep::SettleLimitMs(true, 500) == 500, "(a) smaller timeout_ms respected");
  Expect(ep::SettleLimitMs(true, 0) == 0, "(a) zero timeout_ms stays 0");

  Expect(ep::RetryDelayMs(1) == 150 && ep::RetryDelayMs(2) == 300 && ep::RetryDelayMs(3) == 500,
         "(a) bounded backoff delays 150/300/500 ms");
  Expect(std::string(ep::BackendName(ep::Backend::kLapyResident)) == "lapy-resident",
         "(a) resident backend name");
  Expect(ep::ResidentRequestPayload(1234) == "{\"PID\":1234}\n", "(a) resident request JSON payload");
  Expect(ep::ResidentResultPayload(true) == "DATA_OK=1 OPEN_ERRNO=0\n", "(a) resident result payload ok");
  Expect(ep::ResidentResultPayload(false) == "DATA_OK=0 OPEN_ERRNO=13\n", "(a) resident result payload fail");
}

void CheckNoEightSecondWait() {
  // Permanent error (EPERM / EPROTO / EINVAL): 1 attempt, 0 retries, 0 sleeps, 0 waited_ms, no resident fallback.
  for (int err : {EPERM, EPROTO, EINVAL, EFBIG, ESRCH}) {
    ep::AttemptCounter().store(0);
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, err}};
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 77);
    Expect(r.outcome == ep::Outcome::kNotElevated && r.backend == ep::Backend::kNone &&
               o.elevate_calls == 1 && r.tries == 1 && o.sleeps.empty() && r.waited_ms == 0 &&
               !o.resident_called && r.helper_errno == err,
           "(b) permanent error returns immediately with 0 retries and 0 ms wait (errno=" +
               std::to_string(err) + ")");
  }

  // ECONNREFUSED when no resident daemon answers: 1 elfldr call, 0 retries, tries resident once, no 8 s stall.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, ECONNREFUSED}};
    o.resident_ok = false;
    o.resident_wait_ms = 0;
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 78);
    Expect(r.outcome == ep::Outcome::kNotElevated && r.backend == ep::Backend::kNone &&
               o.elevate_calls == 1 && r.tries == 1 && o.sleeps.empty() && o.resident_called &&
               r.waited_ms == 0 && r.helper_errno == ECONNREFUSED,
           "(b) ECONNREFUSED: 0 elfldr retries, checks resident once, 0 settle stall");
  }
}

void CheckTransientRetries() {
  // Typical 1-in-5 quick-restart EBUSY: fails try 1 (EBUSY), succeeds try 2 after 150 ms backoff.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, EBUSY}, {true, true, 0}};
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 80);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyElfldr &&
               r.helper_completed && r.elevated_after && o.elevate_calls == 2 && r.tries == 2 &&
               o.sleeps.size() == 1 && o.sleeps[0] == 150 && r.waited_ms == 0 && !o.resident_called,
           "(c) EBUSY on try 1 succeeds on try 2 after 150 ms");
  }

  // Legacy EACCES then ECONNRESET then success on try 3 (150 ms + 300 ms).
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, EACCES}, {true, false, ECONNRESET}, {true, true, 0}};
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 81);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyElfldr &&
               o.elevate_calls == 3 && r.tries == 3 && o.sleeps.size() == 2 && o.sleeps[0] == 150 &&
               o.sleeps[1] == 300 && !o.resident_called,
           "(c) EACCES + ECONNRESET succeed on try 3");
  }

  // Persistent EBUSY exhausts all kTransientMaxTries (4), sleeps 150+300+500 ms, waited_ms == 0, no resident fallback.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, EBUSY}};
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 82);
    Expect(r.outcome == ep::Outcome::kNotElevated && r.backend == ep::Backend::kNone &&
               !r.helper_completed && r.helper_errno == EBUSY && o.elevate_calls == ep::kTransientMaxTries &&
               r.tries == ep::kTransientMaxTries && o.sleeps.size() == 3 &&
               o.sleeps[0] == 150 && o.sleeps[1] == 300 && o.sleeps[2] == 500 &&
               r.waited_ms == 0 && !o.resident_called,
           "(d) exhausted EBUSY retries stop at 4 with 0 settle wait and skip resident fallback");
  }
}

void CheckResidentAndSettle() {
  // ECONNREFUSED on 9021 -> resident Lapy daemon grants root.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, ECONNREFUSED}};
    o.resident_ok = true;
    o.resident_wait_ms = 100;
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 90);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyResident &&
               r.elevated_after && o.elevate_calls == 1 && o.resident_called && r.waited_ms == 100,
           "(e) ECONNREFUSED falls back to resident Lapy daemon and logs lapy-resident");
  }

  // ENOENT (missing /app0/lapy.elf) -> resident Lapy daemon grants root.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, false, ENOENT}};
    o.resident_ok = true;
    o.resident_wait_ms = 50;
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 91);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyResident &&
               r.elevated_after && o.resident_called,
           "(e) ENOENT falls back to resident Lapy daemon");
  }

  // Helper returns ok, kernel credential takes 2 poll steps (200 ms) to become visible.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, true, 0}};
    o.settle_polls_before_root = 2;
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 92);
    Expect(r.outcome == ep::Outcome::kElevated && r.backend == ep::Backend::kLapyElfldr &&
               r.waited_ms == 2 * ep::kPollStepMs && o.sleeps.size() == 2,
           "(f) settle poll runs only after helper ok and stops as soon as euid == 0");
  }

  // Helper returns ok, euid never becomes 0 -> settle poll stops at kSettleTimeoutCapMs (2000 ms), NOT 8000 ms.
  ep::AttemptCounter().store(0);
  {
    ReliableFakeOps o;
    o.elfldr_script = {{true, true, 0}};
    o.settle_polls_before_root = 9999;
    const ep::Result r = ep::RunReliable(o, "/data/homebrew/PPSA83600", 93);
    Expect(r.outcome == ep::Outcome::kNotElevated && r.waited_ms == ep::kSettleTimeoutCapMs &&
               r.waited_ms < ep::kTimeoutMsDefault,
           "(f) settle poll capped at 2000 ms, never stalls 8000 ms");
  }
}

void CheckTree() {
  const std::string h = Read("include/xbox360ps5/elevate_probe.hpp");
  const std::string c = Read("port/vendor/lapy/lapy_elevation_client.c");
  Expect(!h.empty() && !c.empty(), "(g) assembled files present");
  Expect(c.find("case LAPY_ELEVATION_APPLY_FAILED: return EBUSY;") != std::string::npos,
         "(g) LGPL client maps LAPY_ELEVATION_APPLY_FAILED to EBUSY");
  Expect(h.find("IsTransientError(") != std::string::npos &&
             h.find("SettleLimitMs(") != std::string::npos &&
             h.find("ShouldTryResidentFallback(") != std::string::npos &&
             h.find("TryResidentLapy(") != std::string::npos,
         "(g) AttemptEarly wires transient retries, settle cap and resident Lapy fallback");
  Expect(h.find("BackendName(r.backend)") != std::string::npos,
         "(g) outcome log names which backend answered");
  Expect(h.find("::umask(") == std::string::npos && h.find("O_CREAT") == std::string::npos &&
             h.find("::fsync(") == std::string::npos,
         "(g) still zero raw POSIX file syscalls (fix 186f)");
  Expect(h.find("HijackerCommand") == std::string::npos && h.find("0xDEADBEEF") == std::string::npos &&
             h.find("sigaction") == std::string::npos && h.find("EtahenJailbreakLogged") == std::string::npos,
         "(g) still zero etaHEN 9028 ptrace-hijack code");
}
}  // namespace

int main() {
  CheckHelpers();
  CheckNoEightSecondWait();
  CheckTransientRetries();
  CheckResidentAndSettle();
  if (fs::exists("include/xbox360ps5/elevate_probe.hpp")) CheckTree();
  else std::printf("note: no assembled tree here, tree checks skipped\n");
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("root elevate retry: all checks passed\n");
  return 0;
}
