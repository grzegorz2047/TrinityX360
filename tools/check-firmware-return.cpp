// SPDX-License-Identifier: MIT
// Fix 276 (tools/source-1.0.2/fixes/276-hal-return-to-firmware.patch): the guest's
// HalReturnToFirmware leaves like XamLoaderTerminateTitle (Ps5TitleEnd, then
// XamModule::restart_hook back to the launcher) instead of exit(0); XamModule::exit_hook
// (log flushed, LoadExec("exit")) only when there is no hook or the restart is refused, and
// the old exit(0) only when that is missing or refused too.
//
//   check-firmware-return        run from an assembled tree's root
//
//  (a) the REAL xbox360ps5::firmware_return::Leave with fake steps that record their order; a
//      step that "leaves" throws, as a LoadExec that works never returns: a working restart
//      ends it (no exit, no exit(0)); a refused restart goes on to the exit hook; no restart
//      hook goes straight to it; a refused exit hook, or none, ends in exit(0); every fallback
//      says so in the log; the title's end is logged first in every case;
//  (b) the tree: xboxkrnl_hal.cc calls firmware_return::Leave with xam::Ps5TitleEnd (PS5),
//      XamModule::restart_hook and XamModule::exit_hook, and its only exit(0) is the last
//      resort's; xam_info.cc's Ps5TitleEnd is no longer static and xam_module.h declares it and
//      exit_hook; canary_game_main.cpp sets exit_hook to flush the log and LoadExec("exit"),
//      after restart_hook is set.
// Skipped on a tree without xbox360ps5/firmware_return.hpp; fails instead when SOURCES.json
// lists fix 276 as applied.
#undef NDEBUG
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/firmware_return.hpp")
#define HAVE_FIX276 1
#include "xbox360ps5/firmware_return.hpp"
#else
#define HAVE_FIX276 0
#endif

namespace {

int failures = 0;
void Expect(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool TreeApplied(const std::string& patch) {
  return ReadFile("SOURCES.json").find("\"patch\": \"tools/source-1.0.2/fixes/" + patch + "\"") !=
         std::string::npos;
}

size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
  return n;
}

#if HAVE_FIX276
namespace fr = xbox360ps5::firmware_return;

struct Left {};  // a step that left the process (LoadExec does not return when it works)

enum Hook { kNone, kWorks, kRefused };

struct Run {
  std::vector<std::string> order;
  std::vector<std::string> notes;
  bool left = false;
};

Run Simulate(Hook restart, Hook exit_app, bool title_end = true) {
  Run run;
  fr::Steps steps;
  if (title_end) steps.title_end = [&run] { run.order.push_back("title_end"); };
  if (restart != kNone) {
    steps.restart = [&run, restart] {
      run.order.push_back("restart");
      if (restart == kWorks) throw Left{};
    };
  }
  if (exit_app != kNone) {
    steps.exit_app = [&run, exit_app] {
      run.order.push_back("exit_app");
      if (exit_app == kWorks) throw Left{};
    };
  }
  steps.note = [&run](const std::string& text) { run.notes.push_back(text); };
  steps.process_exit = [&run] {
    run.order.push_back("exit(0)");
    throw Left{};
  };
  try {
    fr::Leave(steps);
  } catch (const Left&) {
    run.left = true;
  }
  return run;
}

std::string Join(const std::vector<std::string>& v) {
  std::string s;
  for (const auto& x : v) s += (s.empty() ? "" : ",") + x;
  return s;
}

bool Noted(const Run& run, const std::string& part) {
  for (const auto& n : run.notes)
    if (n.find(part) != std::string::npos && n.find("(fix 276)") != std::string::npos) return true;
  return false;
}

void CheckOrder() {
  struct Case {
    Hook restart, exit_app;
    const char* order;
  };
  const Case cases[] = {
      {kWorks, kWorks, "title_end,restart"},
      {kWorks, kNone, "title_end,restart"},
      {kRefused, kWorks, "title_end,restart,exit_app"},
      {kNone, kWorks, "title_end,exit_app"},
      {kRefused, kRefused, "title_end,restart,exit_app,exit(0)"},
      {kNone, kRefused, "title_end,exit_app,exit(0)"},
      {kRefused, kNone, "title_end,restart,exit(0)"},
      {kNone, kNone, "title_end,exit(0)"},
  };
  for (const Case& c : cases) {
    const Run run = Simulate(c.restart, c.exit_app);
    Expect(run.left, std::string("the process leaves (") + c.order + ")");
    Expect(Join(run.order) == c.order,
           std::string("order ") + Join(run.order) + ", expected " + c.order);
  }
  // A working restart leaves without a fallback note.
  Expect(Simulate(kWorks, kWorks).notes.empty(), "a working restart logs no fallback");
  // Each fallback is logged.
  const Run refused = Simulate(kRefused, kRefused);
  Expect(Noted(refused, "return to the launcher was refused") &&
             Noted(refused, "closing the app") && Noted(refused, "ending the process"),
         "a refused restart and a refused exit are logged");
  const Run no_hooks = Simulate(kNone, kNone);
  Expect(Noted(no_hooks, "no launcher to return to") && Noted(no_hooks, "ending the process"),
         "no hooks: logged before exit(0)");
  // No title_end step (non-PS5 builds): the rest is the same.
  Expect(Join(Simulate(kWorks, kNone, false).order) == "restart",
         "without Ps5TitleEnd a working restart is the only step");
  std::puts("decision order: ok");
}

void CheckTree() {
  const std::string core = ".deps/xenia-canary/src/xenia/kernel/";
  const std::string hal = ReadFile(core + "xboxkrnl/xboxkrnl_hal.cc");
  const std::string info = ReadFile(core + "xam/xam_info.cc");
  const std::string module = ReadFile(core + "xam/xam_module.h");
  const std::string main_cpp = ReadFile("src/canary_game_main.cpp");
  Expect(!hal.empty() && !info.empty() && !module.empty() && !main_cpp.empty(),
         "no assembled tree here");
  if (hal.empty() || info.empty() || module.empty() || main_cpp.empty()) return;

  Expect(hal.find("#include \"xbox360ps5/firmware_return.hpp\"") != std::string::npos &&
             hal.find("#include \"xenia/kernel/xam/xam_module.h\"") != std::string::npos,
         "xboxkrnl_hal.cc includes firmware_return.hpp and xam_module.h");
  Expect(hal.find("xbox360ps5::firmware_return::Leave(steps);") != std::string::npos,
         "HalReturnToFirmware calls firmware_return::Leave");
  Expect(hal.find("steps.title_end = [&exitMessage, routine] {") != std::string::npos &&
             hal.find("xam::Ps5TitleEnd(\"HalReturnToFirmware\", exitMessage, uint32_t(routine));") !=
                 std::string::npos,
         "HalReturnToFirmware logs its end through xam::Ps5TitleEnd (PS5)");
  Expect(hal.find("steps.restart = xam::XamModule::restart_hook;") != std::string::npos &&
             hal.find("steps.exit_app = xam::XamModule::exit_hook;") != std::string::npos,
         "HalReturnToFirmware takes XamModule::restart_hook, then XamModule::exit_hook");
  Expect(Count(hal, "exit(0);") == 1 &&
             hal.find("steps.process_exit = [] { exit(0); };") != std::string::npos,
         "xboxkrnl_hal.cc's only exit(0) is the last resort's");

  Expect(info.find("static void Ps5TitleEnd(") == std::string::npos &&
             info.find("\nvoid Ps5TitleEnd(const char* what, const std::string& path, uint32_t flags) {") !=
                 std::string::npos,
         "xam_info.cc's Ps5TitleEnd is shared (not static)");
  Expect(module.find("void Ps5TitleEnd(const char* what, const std::string& path, uint32_t flags);") !=
             std::string::npos,
         "xam_module.h declares Ps5TitleEnd");
  Expect(module.find("static inline std::function<void()> exit_hook;") != std::string::npos,
         "xam_module.h declares XamModule::exit_hook");

  const size_t restart_set = main_cpp.find("xe::kernel::xam::XamModule::restart_hook = [");
  const size_t exit_set = main_cpp.find("xe::kernel::xam::XamModule::exit_hook = [");
  Expect(restart_set != std::string::npos && exit_set != std::string::npos && exit_set > restart_set,
         "canary_game_main.cpp sets exit_hook after restart_hook");
  if (exit_set != std::string::npos) {
    const std::string hook = main_cpp.substr(exit_set, main_cpp.find("};", exit_set) - exit_set);
    const size_t flush = hook.find("xe::FlushLog();");
    const size_t load = hook.find("sceSystemServiceLoadExec(\"exit\", nullptr)");
    Expect(flush != std::string::npos && load != std::string::npos && flush < load,
           "exit_hook flushes the log, then LoadExec(\"exit\")");
  }
  std::puts("assembled tree: ok");
}
#endif

}  // namespace

int main() {
#if !HAVE_FIX276
  if (TreeApplied("276-hal-return-to-firmware.patch")) {
    std::puts("FAIL: SOURCES.json lists fix 276 as applied, but there is no "
              "xbox360ps5/firmware_return.hpp");
    return 1;
  }
  std::puts("skip check-firmware-return (fix 276 left out of this tree)");
  return 0;
#else
  CheckOrder();
  CheckTree();
  if (failures) {
    std::printf("FAIL: check-firmware-return (%d)\n", failures);
    return 1;
  }
  std::puts("PASS: check-firmware-return");
  return 0;
#endif
}
