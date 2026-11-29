// SPDX-License-Identifier: MIT
// Fix 222 (tools/source-1.0.2/fixes/222-xna-context-and-xam-wait.patch, issue #82, after fix 191):
//  1. RtlCaptureContext (fix 191's CapturedContextIar) looked for the caller's RtlCaptureContext
//     import thunk in the import library named "xboxkrnl.exe", but XexModule::SetupLibraryImports
//     stores the base name ("xboxkrnl"), so the captured iar was always lr (xenia-edge af8d14693).
//  2. XAM WaitForSingleObjectEx built its timeout in guest byte order in a host variable that
//     NtWaitForSingleObjectEx read unswapped (no finite timeout ever expired) and returned -1
//     after every wait; XapiFormatTimeOut returned a host address (xenia-canary 2fb4247c71).
//
// The check runs:
//  (a) the REAL XObject::MsToTimeoutTicks (inline in the assembled xobject.h): INFINITE is none,
//      0 ms is 0 ticks, n ms is -10000 * n, up to 0xFFFFFFFE without overflow, and the ticks read
//      back through TimeoutTicksToMs's relative branch (whose text the tree must still have) as n;
//  (b) the old and the new timeout hand-over with the real xe::be<uint64_t>: the old path (a
//      guest-order store into a host variable, read natively) gives NtWaitForSingleObjectEx a
//      byte-swapped value for every finite timeout but 0 (100 ms reads as ~19 days), the new path
//      gives exactly MsToTimeoutTicks; XapiFormatTimeOut's guest buffer holds the ticks in guest
//      order;
//  (c) the real XFAILED / X_STATUS values (xenia/xbox.h) for the Win32 results the new
//      WaitForSingleObjectEx passes through (WAIT_OBJECT_0, WAIT_ABANDONED, WAIT_IO_COMPLETION,
//      WAIT_TIMEOUT) and the failures it turns into -1 with the last error set;
//  (d) the REAL utf8::find_base_name_from_guest_path and utf8::equal_case (utf8.cc built in): the
//      name SetupLibraryImports stores for "xboxkrnl.exe" (any case, any guest path) is matched by
//      the new comparison and never by the old one, and other libraries ("xam.xex", "xbdm.xex",
//      "xboxkrnl_ext.dll") are not matched; a scan shaped like CapturedContextIar's then finds the
//      RtlCaptureContext thunk (ordinal 0x119) instead of returning lr;
//  (e) the assembled tree: CapturedContextIar's comparison and include, SetupLibraryImports'
//      base name, XapiFormatTimeOut's guest address, WaitForSingleObjectEx's host timeout, its
//      ALERTED loop and its XFAILED-only -1, WaitForSingleObject forwarding, and
//      NtWaitForSingleObjectEx reading the timeout as a host value.
// A tree without fix 222 (no XObject::MsToTimeoutTicks) is skipped, unless its SOURCES.json lists
// fix 222 as applied (then it fails). Built against the assembled 1.0.2 tree and run from its root
// (run-fix-checks.sh).
#undef NDEBUG
#include <cstddef>
#if defined(_WIN32)
// xenia/base/memory.h names posix_memalign for every compiler but MSVC (zig/MinGW on Windows).
extern "C" int posix_memalign(void** pointer, size_t alignment, size_t size);
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "xenia/base/byte_order.h"
#include "xenia/kernel/xobject.h"
#include "xenia/xbox.h"

// The real name helpers XexModule::SetupLibraryImports and XModule::Matches use.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wcharacter-conversion"
#endif
#include "xenia/base/utf8.cc"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace {

using xe::X_STATUS;

int failures = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      ++failures;                                                       \
    }                                                                   \
  } while (0)

std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("FAIL: missing file %s\n", path.c_str());
    ++failures;
    return std::string();
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// From `signature` to the first line that is a lone "}" (the function's end).
std::string Body(const std::string& text, const char* signature, const char* where) {
  const size_t begin = text.find(signature);
  if (begin == std::string::npos) {
    std::printf("FAIL: missing '%s' in %s\n", signature, where);
    ++failures;
    return std::string();
  }
  size_t end = text.find("\n}\n", begin);
  if (end == std::string::npos) end = text.size();
  return text.substr(begin, end - begin);
}

void ExpectHas(const std::string& text, const char* needle, const char* where) {
  if (text.find(needle) == std::string::npos) {
    std::printf("FAIL: missing '%s' in %s\n", needle, where);
    ++failures;
  }
}

void ExpectNotHas(const std::string& text, const char* needle, const char* where) {
  if (text.find(needle) != std::string::npos) {
    std::printf("FAIL: unexpected '%s' in %s\n", needle, where);
    ++failures;
  }
}

// XObject::TimeoutTicksToMs (xobject.cc, protected and not linked here) for the relative ticks
// MsToTimeoutTicks makes; (e) checks the tree still has exactly this branch.
uint32_t RelativeTicksToMs(int64_t timeout_ticks) {
  return (uint32_t)(-timeout_ticks / 10000);
}

const uint32_t kTimeouts[] = {0u,     1u,      2u,       10u,       16u,        33u,
                              100u,   250u,    1000u,    5000u,     60000u,     3600000u,
                              0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFDu, 0xFFFFFFFEu};

// --- (a) the real MsToTimeoutTicks --------------------------------------------------------------
template <class X>
void CheckMsToTimeoutTicks() {
  const std::optional<int64_t> infinite = X::MsToTimeoutTicks(0xFFFFFFFFu);
  CHECK(!infinite.has_value());
  CHECK(X::MsToTimeoutTicks(0u).value() == 0);
  CHECK(X::MsToTimeoutTicks(1u).value() == -10000);
  CHECK(X::MsToTimeoutTicks(100u).value() == -1000000);
  CHECK(X::MsToTimeoutTicks(0xFFFFFFFEu).value() == -int64_t(0xFFFFFFFEu) * 10000);
  for (uint32_t ms : kTimeouts) {
    const std::optional<int64_t> ticks = X::MsToTimeoutTicks(ms);
    CHECK(ticks.has_value());
    if (!ticks) continue;
    CHECK(*ticks <= 0);                           // relative (or 0: poll)
    CHECK(*ticks == int64_t(-10000) * int64_t(ms));  // no 32-bit overflow
    CHECK(RelativeTicksToMs(*ticks) == ms);       // what XObject::Wait waits
  }
  std::puts("(a) XObject::MsToTimeoutTicks: ok");
}

// --- (b) old vs new timeout hand-over -----------------------------------------------------------
// Old WaitForSingleObjectEx: XapiFormatTimeOut_entry(&timeout, ms) built a guest-pointer param
// (PrimitivePointerParam<uint64_t>, a xe::be<uint64_t>*) over the host variable and stored
// through it; NtWaitForSingleObjectEx then read *timeout_ptr as a host uint64_t.
uint64_t OldHandOver(uint32_t ms) {
  uint64_t timeout = 0;
  auto* as_guest = reinterpret_cast<xe::be<uint64_t>*>(&timeout);
  *as_guest = static_cast<int64_t>(-10000) * ms;
  return timeout;
}

template <class X>
void CheckHandOver() {
  int swapped = 0;
  for (uint32_t ms : kTimeouts) {
    const int64_t want = *X::MsToTimeoutTicks(ms);
    // New: a host variable with the host value, as NtWaitForSingleObjectEx reads it.
    uint64_t timeout_ticks = static_cast<uint64_t>(want);
    const uint64_t* timeout_ptr = &timeout_ticks;
    CHECK(static_cast<int64_t>(*timeout_ptr) == want);
    // Old: byte-swapped for every finite timeout but 0.
    const uint64_t old_value = OldHandOver(ms);
    if (ms == 0) {
      CHECK(old_value == 0);
    } else {
      CHECK(static_cast<int64_t>(old_value) != want);
      ++swapped;
    }
    // XapiFormatTimeOut: the guest's LARGE_INTEGER holds the ticks in guest order.
    uint8_t guest_buffer[8] = {};
    *reinterpret_cast<xe::be<uint64_t>*>(guest_buffer) = static_cast<uint64_t>(want);
    CHECK(static_cast<int64_t>(xe::load_and_swap<uint64_t>(guest_buffer)) == want);
  }
  CHECK(swapped == int(sizeof(kTimeouts) / sizeof(kTimeouts[0])) - 1);
  // The header's example: 100 ms (-1000000 ticks) was read as 0xC0BDF0FFFFFFFFFF, a relative
  // wait of about 19 days after TimeoutTicksToMs' 32-bit cut.
  CHECK(OldHandOver(100) == 0xC0BDF0FFFFFFFFFFull);
  const uint32_t old_ms = RelativeTicksToMs(static_cast<int64_t>(OldHandOver(100)));
  CHECK(old_ms > 18u * 24 * 3600 * 1000 && old_ms < 20u * 24 * 3600 * 1000);
  std::puts("(b) timeout hand-over (old byte-swapped, new host value, guest buffer): ok");
}

// --- (c) wait statuses ----------------------------------------------------------------------------
// What the new WaitForSingleObjectEx returns for a status NtWaitForSingleObjectEx gives back after
// its ALERTED loop ((e) checks the tree has exactly this shape).
uint32_t XamWaitResult(X_STATUS result, bool* set_last_error) {
  *set_last_error = false;
  if (XFAILED(result)) {
    *set_last_error = true;
    return uint32_t(-1);
  }
  return result;
}

void CheckStatuses() {
  struct Case {
    X_STATUS status;
    uint32_t win32;
    bool error;
  } cases[] = {
      {X_STATUS_SUCCESS, 0x00000000u, false},           // WAIT_OBJECT_0
      {X_STATUS_ABANDONED_WAIT_0, 0x00000080u, false},  // WAIT_ABANDONED
      {X_STATUS_USER_APC, 0x000000C0u, false},          // WAIT_IO_COMPLETION
      {X_STATUS_TIMEOUT, 0x00000102u, false},           // WAIT_TIMEOUT
      {X_STATUS_INVALID_HANDLE, 0xFFFFFFFFu, true},     // WAIT_FAILED
      {X_STATUS_UNSUCCESSFUL, 0xFFFFFFFFu, true},
      {X_STATUS_INVALID_PARAMETER, 0xFFFFFFFFu, true},
  };
  for (const Case& c : cases) {
    bool error = true;
    CHECK(XamWaitResult(c.status, &error) == c.win32);
    CHECK(error == c.error);
  }
  // The old code returned -1 and set the last error for every one of them.
  std::puts("(c) Win32 wait results from X_STATUS: ok");
}

// --- (d) import library names -------------------------------------------------------------------
struct ImportFn {
  uint32_t ordinal;
  uint32_t thunk_address;
};
struct ImportLib {
  std::string name;
  std::vector<ImportFn> imports;
};
constexpr uint32_t kRtlCaptureContext = 0x119;  // xboxkrnl_table.inc

bool NewMatch(const std::string& name) { return xe::utf8::equal_case(name, "xboxkrnl"); }
bool OldMatch(const std::string& name) { return name == "xboxkrnl.exe"; }

uint32_t CapturedIar(const std::vector<ImportLib>& libraries, uint32_t lr, bool (*match)(const std::string&)) {
  for (const auto& library : libraries) {
    if (!match(library.name)) continue;
    for (const auto& import : library.imports) {
      if (import.ordinal == kRtlCaptureContext && import.thunk_address) {
        return import.thunk_address;
      }
    }
  }
  return lr;
}

void CheckLibraryNames() {
  const char* kernel_names[] = {"xboxkrnl.exe", "XBOXKRNL.EXE", "Xboxkrnl.exe",
                                "\\Device\\Harddisk0\\xboxkrnl.exe", "xboxkrnl"};
  for (const char* raw : kernel_names) {
    const std::string stored = xe::utf8::find_base_name_from_guest_path(raw);
    CHECK(xe::utf8::equal_case(stored, "xboxkrnl"));
    CHECK(NewMatch(stored));
    CHECK(!OldMatch(stored));  // the old comparison never saw a stored name
  }
  const char* other_names[] = {"xam.xex", "xbdm.xex", "xboxkrnl_ext.dll", "NetCFUserMode.dll",
                               "xboxkrnlx.exe"};
  for (const char* raw : other_names) {
    const std::string stored = xe::utf8::find_base_name_from_guest_path(raw);
    CHECK(!NewMatch(stored));
  }
  const std::vector<ImportLib> libraries = {
      {xe::utf8::find_base_name_from_guest_path("xam.xex"), {{kRtlCaptureContext, 0x82001000u}}},
      {xe::utf8::find_base_name_from_guest_path("xboxkrnl.exe"),
       {{0x01, 0x82002000u}, {kRtlCaptureContext, 0x82002010u}, {0x120, 0x82002020u}}},
  };
  const uint32_t lr = 0x82345678u;
  CHECK(CapturedIar(libraries, lr, OldMatch) == lr);           // before: always lr
  CHECK(CapturedIar(libraries, lr, NewMatch) == 0x82002010u);  // the xboxkrnl thunk, not xam's
  const std::vector<ImportLib> no_thunk = {
      {"xboxkrnl", {{kRtlCaptureContext, 0u}}},  // a variable import has no thunk
  };
  CHECK(CapturedIar(no_thunk, lr, NewMatch) == lr);
  std::puts("(d) import library names (real utf8 helpers) and the thunk scan: ok");
}

// --- (e) the assembled tree ---------------------------------------------------------------------
void CheckAssembledTree() {
  const int failures_before = failures;
  const char* rtl_path = ".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_rtl.cc";
  const std::string rtl = ReadFile(rtl_path);
  ExpectHas(rtl, "#include \"xenia/base/utf8.h\"", rtl_path);
  const std::string iar = Body(rtl, "static uint32_t CapturedContextIar(uint32_t lr) {", rtl_path);
  ExpectHas(iar, "if (!xe::utf8::equal_case(library.name, \"xboxkrnl\")) {", rtl_path);
  ExpectNotHas(iar, "\"xboxkrnl.exe\"", rtl_path);
  ExpectHas(iar, "import.ordinal == ordinals::RtlCaptureContext", rtl_path);
  ExpectHas(iar, "return import.thunk_address;", rtl_path);
  ExpectHas(iar, "return lr;", rtl_path);
  ExpectHas(rtl, "xe::store_and_swap<uint32_t>(p + kContextIar, CapturedContextIar(lr));", rtl_path);

  const char* xex_path = ".deps/xenia-canary/src/xenia/cpu/xex_module.cc";
  const std::string xex = ReadFile(xex_path);
  const std::string setup = Body(xex, "bool XexModule::SetupLibraryImports(", xex_path);
  ExpectHas(setup, "auto base_name = utf8::find_base_name_from_guest_path(name);", xex_path);
  ExpectHas(setup, "library_info.name = base_name;", xex_path);

  const char* xobj_path = ".deps/xenia-canary/src/xenia/kernel/xobject.cc";
  const std::string xobj = ReadFile(xobj_path);
  const std::string to_ms = Body(xobj, "uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {", xobj_path);
  ExpectHas(to_ms, "return (uint32_t)(-timeout_ticks / 10000);", xobj_path);

  const char* xam_path = ".deps/xenia-canary/src/xenia/kernel/xam/xam_info.cc";
  const std::string xam = ReadFile(xam_path);
  const std::string format = Body(xam, "dword_result_t XapiFormatTimeOut_entry(lpqword_t result,", xam_path);
  ExpectHas(format, "auto timeout = XObject::MsToTimeoutTicks(dwMilliseconds);", xam_path);
  ExpectHas(format, "*result = static_cast<uint64_t>(*timeout);", xam_path);
  ExpectHas(format, "return result.guest_address();", xam_path);
  ExpectNotHas(format, "host_address()", xam_path);
  ExpectNotHas(xam, "qword_result_t XapiFormatTimeOut_entry", xam_path);
  const std::string wait = Body(xam, "dword_result_t WaitForSingleObjectEx_entry(dword_t hHandle,", xam_path);
  ExpectHas(wait, "auto timeout = XObject::MsToTimeoutTicks(dwMilliseconds);", xam_path);
  ExpectHas(wait, "uint64_t timeout_ticks = timeout ? static_cast<uint64_t>(*timeout) : 0;", xam_path);
  ExpectHas(wait, "uint64_t* timeout_ptr = timeout ? &timeout_ticks : nullptr;", xam_path);
  ExpectHas(wait, "while (bAlertable && result == X_STATUS_ALERTED) {", xam_path);
  ExpectHas(wait, "if (XFAILED(result)) {\n    RtlSetLastNTError_entry(result);\n    return -1;\n  }", xam_path);
  ExpectHas(wait, "  return result;", xam_path);
  ExpectNotHas(wait, "XapiFormatTimeOut_entry", xam_path);
  ExpectNotHas(wait, "result = -1;", xam_path);
  const std::string wait1 = Body(xam, "dword_result_t WaitForSingleObject_entry(dword_t hHandle,", xam_path);
  ExpectHas(wait1, "return WaitForSingleObjectEx_entry(hHandle, dwMilliseconds, 0);", xam_path);

  const char* thr_path = ".deps/xenia-canary/src/xenia/kernel/xboxkrnl/xboxkrnl_threading.cc";
  const std::string thr = ReadFile(thr_path);
  const std::string nt = Body(thr, "uint32_t NtWaitForSingleObjectEx(uint32_t object_handle, uint32_t wait_mode,", thr_path);
  ExpectHas(nt, "uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 0u;", thr_path);
  if (failures == failures_before) std::puts("(e) assembled tree wiring: ok");
}

template <class X>
constexpr bool kHasFix222 = requires { X::MsToTimeoutTicks(0u); };

bool TreeListsFix222() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str().find("\"tools/source-1.0.2/fixes/222-xna-context-and-xam-wait.patch\"") !=
         std::string::npos;
}

template <class X>
int Run() {
  if constexpr (!kHasFix222<X>) {
    if (TreeListsFix222()) {
      std::printf("FAIL: SOURCES.json lists fix 222 as applied, but xobject.h has no "
                  "XObject::MsToTimeoutTicks\n");
      return 1;
    }
    std::printf("skip check-xna-context-and-xam-wait (fix 222 left out of this tree)\n");
    return 0;
  } else {
    CheckMsToTimeoutTicks<X>();
    CheckHandOver<X>();
    CheckStatuses();
    CheckLibraryNames();
    CheckAssembledTree();
    if (failures) {
      std::printf("FAIL: check-xna-context-and-xam-wait (%d)\n", failures);
      return 1;
    }
    std::puts("PASS: check-xna-context-and-xam-wait");
    return 0;
  }
}

}  // namespace

int main() { return Run<xe::kernel::XObject>(); }
