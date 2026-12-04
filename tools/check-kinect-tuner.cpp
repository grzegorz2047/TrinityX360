// Host check of fix 256 (issue #110): the Kinect Tuner of a game the phone serves as its Kinect
// (include/xbox360ps5/kinect_tuner.hpp).
//  (a) the rule: XamShowNuiTroubleshooterUI is answered as a tuner that opened and closed (no
//      dialog) only while the virtual Kinect serves the game with Camera motion on AND its camera is
//      open; every other case keeps the stock dialog; the notice once per game start, the log lines
//      capped per game start, both reset by BeginGame; the log line's fields;
//  (b) the tree: xam_ui.cc's troubleshooter asks the rule after fix 241's hint and before the stock
//      dialog, with VirtualNuiMode's inputs (VirtualKinectTitle and motion::enabled) and the
//      camera's state, returns success without the dialog, and the hardware-required window still
//      goes through it; canary_game_main.cpp sets the notice (a console notification with the
//      English key below) and calls BeginGame next to fix 241's, right before the launch;
//  (c) with the language folder as argument: each of the 16 language files has the notice;
//      Polish "Kinect Tuner nie jest potrzebny: telefon jest Kinectem tej gry. ...".
// A tree without fix 256 (assemble.py --skip-fix 256) has no kinect_tuner.hpp: nothing to check,
// unless its SOURCES.json lists fix 256 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/kinect_tuner.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/256-kinect-tuner.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 256 as applied, but the tree has no xbox360ps5/kinect_tuner.hpp\n");
    return 1;
  }
  std::printf("skip check-kinect-tuner (fix 256 left out of this tree)\n");
  return 0;
}
#else
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "xbox360ps5/kinect_tuner.hpp"

namespace {
namespace fs = std::filesystem;
namespace kt = xbox360ps5::kinect_tuner;
constexpr size_t npos = std::string::npos;

int failures = 0;

void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  const std::string text = s.str();
  std::string out;  // CRLF files compared as LF
  out.reserve(text.size());
  for (size_t n = 0; n < text.size(); ++n)
    if (!(text[n] == '\r' && n + 1 < text.size() && text[n + 1] == '\n')) out += text[n];
  return out;
}

bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != npos; }

size_t Count(const std::string& text, const std::string& needle) {
  size_t n = 0;
  for (size_t at = text.find(needle); at != npos; at = text.find(needle, at + needle.size())) ++n;
  return n;
}

// A function's body: from its signature to the first line that is just "}".
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == npos) return {};
  const size_t end = text.find("\n}\n", at);
  return end == npos ? std::string() : text.substr(at, end - at + 3);
}

constexpr const char* kNotice =
    "Kinect Tuner is not needed: the phone is this game's Kinect. Adjust the camera on the phone page.";

void CheckRule() {
  // Only a served game with its camera open gets the closed tuner.
  Expect(kt::Decide(true, true) == kt::Answer::tuner_closed, "(a) served, camera open: the tuner, no dialog");
  Expect(kt::Decide(true, false) == kt::Answer::stock_dialog, "(a) served, camera not open yet: the stock dialog");
  Expect(kt::Decide(false, true) == kt::Answer::stock_dialog,
         "(a) not served (no virtual Kinect, or Camera motion off): the stock dialog");
  Expect(kt::Decide(false, false) == kt::Answer::stock_dialog, "(a) nothing: the stock dialog");
  Expect(kt::kHardwareRequiredFlags == 0x00400000, "(a) the hardware-required window's flags");

  // The notice once per game start; the calls count from 1 and the log stops after kMaxLogLines.
  kt::BeginGame();
  Expect(kt::TakeNotice(), "(a) the first call of a game start gives the notice");
  Expect(!kt::TakeNotice() && !kt::TakeNotice(), "(a) once per game start");
  uint32_t logged = 0, last = 0;
  for (int n = 0; n < 50; ++n) {
    last = kt::CountCall();
    if (kt::Logged(last)) ++logged;
  }
  Expect(last == 50 && logged == kt::kMaxLogLines && kt::kMaxLogLines == 20, "(a) 20 log lines per game start, calls counted");
  kt::BeginGame();
  Expect(kt::TakeNotice() && kt::CountCall() == 1 && kt::Logged(1), "(a) the next game start: notice and lines again");

  // The log line.
  const std::string first = kt::LogLine(0xFF, 0, 0, 1);
  Expect(Has(first, "Kinect (fix 256): the game opened the Kinect Tuner (NUI Troubleshooter, user FF, "
                    "tracking id 00000000, flags 00000000, call 1); the phone is its Kinect and its camera "
                    "is open: answered as a tuner that opened and closed, no dialog"),
         "(a) the log line: " + first);
  Expect(!Has(first, "last line"), "(a) an early line does not say it is the last");
  const std::string hw = kt::LogLine(0xFF, 0, kt::kHardwareRequiredFlags, kt::kMaxLogLines);
  Expect(Has(hw, "flags 00400000, call 20, the last line of this game start)"), "(a) the 20th line says it is the last: " + hw);
  Expect(Has(kt::LogLine(0x1FF, 0x12345678, 1, 2), "user FF, tracking id 12345678, flags 00000001, call 2"),
         "(a) the fields as hex");
}

void CheckWiring() {
  const std::string k = ".deps/xenia-canary/src/xenia/kernel/";
  const std::string ui = Read(k + "xam/xam_ui.cc");
  Expect(!ui.empty(), "(b) xam_ui.cc read (run from the tree's root)");
  const std::string trouble = Body(ui, "dword_result_t XamShowNuiTroubleshooterUI_entry(dword_t user_index,");
  Expect(!trouble.empty(), "(b) XamShowNuiTroubleshooterUI_entry found");
  Expect(Has(ui, "#include \"xbox360ps5/kinect_tuner.hpp\"") && Has(ui, "#include \"xbox360ps5/motion_input.hpp\""),
         "(b) xam_ui.cc includes kinect_tuner.hpp and motion_input.hpp");
  const size_t hint = trouble.find("TakeTroubleshooterHint"), decide = trouble.find("xbox360ps5::kinect_tuner::Decide("),
               headless = trouble.find("if (cvars::headless)"), dialog = trouble.find("\"NUI Troubleshooter\",");
  Expect(hint != npos && decide != npos && headless != npos && dialog != npos && hint < decide && decide < headless &&
             headless < dialog,
         "(b) the rule after fix 241's hint, before the headless return and the stock dialog");
  const std::string block = decide == npos || headless == npos ? std::string() : trouble.substr(decide, headless - decide);
  Expect(Has(block, "xbox360ps5::motion::enabled.load() && VirtualKinectTitle(kernel_state())") &&
             Has(block, "xbox360ps5::motion::guest_camera_open.load()"),
         "(b) the rule's inputs: VirtualNuiMode's (Camera motion and VirtualKinectTitle) and the camera's state");
  Expect(Has(block, "== xbox360ps5::kinect_tuner::Answer::tuner_closed") &&
             Has(block, "xbox360ps5::kinect_tuner::CountCall()") &&
             Has(block, "xbox360ps5::kinect_tuner::Logged(call)") &&
             Has(block, "xbox360ps5::kinect_tuner::LogLine(uint32_t(user_index), uint32_t(tracking_id), uint32_t(flags), call)") &&
             Has(block, "xbox360ps5::kinect_tuner::TakeNotice() && xbox360ps5::kinect_tuner::notice") &&
             Has(block, "xbox360ps5::kinect_tuner::notice();") && Has(block, "return X_ERROR_SUCCESS;"),
         "(b) the closed tuner: counted, logged, the notice once, success without the dialog");
  Expect(!Has(block, "ShowMessageBox") && !Has(block, "is_xam_dialog_present_"),
         "(b) the closed tuner shows nothing and does not hold the system interface up");
  Expect(Has(Body(ui, "dword_result_t XamShowNuiHardwareRequiredUI_entry(unknown_t unk1) {"),
             "return XamShowNuiTroubleshooterUI_entry(0xff, 0, 0x400000);"),
         "(b) the hardware-required window still goes through the troubleshooter");

  const std::string gm = Read("src/canary_game_main.cpp");
  Expect(!gm.empty(), "(b) canary_game_main.cpp read");
  const std::string notice = Body(gm, "static void KinectTunerNotice() {");
  Expect(Has(notice, std::string("Tr(\"") + kNotice + "\")") && Has(notice, "xbox360ps5::Notify("),
         "(b) the notice: a console notification with the English key");
  Expect(Has(gm, "xbox360ps5::kinect_tuner::notice = &KinectTunerNotice;  // fix 256"), "(b) main sets the notice");
  Expect(Has(gm, "#include \"xbox360ps5/kinect_tuner.hpp\""), "(b) canary_game_main.cpp includes kinect_tuner.hpp");
  const size_t begin241 = gm.find("xbox360ps5::kinect_optional::BeginGame("),
               begin256 = gm.find("xbox360ps5::kinect_tuner::BeginGame();  // fix 256");
  Expect(Count(gm, "xbox360ps5::kinect_tuner::BeginGame();") == 1 && begin241 != npos && begin256 != npos &&
             begin256 < begin241 && begin241 - begin256 < 400,
         "(b) BeginGame once, right before fix 241's (which stays right before the launch)");
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  std::string key = "\n";
  for (const char* c = kNotice; *c; ++c) key += *c == ' ' ? std::string("\\s") : std::string(1, *c);
  key += " = ";
  for (const char* lang : kLangs) {
    const std::string text = "\n" + Read(folder / (std::string(lang) + ".txt"));
    const size_t at = text.find(key);
    const size_t end = at == npos ? npos : text.find('\n', at + 1);
    const std::string value = at == npos || end == npos ? std::string() : text.substr(at + key.size(), end - at - key.size());
    Expect(!value.empty() && value.find('%') == npos, std::string("(c) language ") + lang + " has the notice");
  }
  const std::string pl = "\n" + Read(folder / "pl.txt");
  Expect(Has(pl, key + "Kinect\\sTuner\\snie\\sjest\\spotrzebny:\\stelefon\\sjest\\sKinectem\\stej\\sgry."),
         "(c) Polish: Kinect Tuner nie jest potrzebny: telefon jest Kinectem tej gry. ...");
}

}  // namespace

int main(int argc, char** argv) {
  CheckRule();
  CheckWiring();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-kinect-tuner: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-kinect-tuner: ok\n");
  return 0;
}
#endif
