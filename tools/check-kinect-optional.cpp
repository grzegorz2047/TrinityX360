// Host check of fix 241 (issue #110): the phone as Kinect for a game whose Kinect is optional, per
// game (include/xbox360ps5/kinect_optional.hpp).
//  (a) the rule: what the XEX system flags say (required 0x40 wins over supported 0x80; none; no
//      header), from the loaded module's flags and from a raw XEX2 header; VirtualKinect for
//      required / supported with the setting on / supported with it off / none; the option is
//      listed only on the sheet of a game whose Kinect is optional; the per-game key's value through
//      game-settings/<TITLE ID>.txt (written and read the way SaveGameOverrides and
//      LoadGameOverrides do, the wiring below checks they still do); the NUI Troubleshooter hint
//      once per game start; the start line;
//  (b) the tree: every gate of the virtual Kinect that asked KinectRequiredTitle (fix 57) asks
//      VirtualKinectTitle now (PsCamDeviceRequest, BindSkeletonSource, BindVirtualKinectEarly,
//      EstimatedHandsHandler, VirtualNuiMode, BoundNuiPlayer, NuiHudCheck, XMsg FE/2B002 and
//      FE/2C009, VirtualMicOn; fix 162f's rule through VirtualKinectGame); what stays "required
//      only" is the explicit list below (xam_avatar.cc's two avatar answers; the launcher's
//      Requires Kinect cache and its question at launch); the option's row, where it is listed, the
//      setting read before the launch, the start line, the troubleshooter's hint and notice;
//  (c) with the language folder as argument: each of the 16 language files has the option's name,
//      its help and the notice (one %s); Polish "Telefon jako Kinect (Kinect opcjonalny)".
// A tree without fix 241 (assemble.py --skip-fix 241) has no kinect_optional.hpp: nothing to
// check, unless its SOURCES.json lists fix 241 as applied (then the header is missing: a failure).
#undef NDEBUG
#if !__has_include("xbox360ps5/kinect_optional.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  // An applied fix is a "patch": entry; fixes_skipped lists the bare path.
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/241-kinect-optional.patch\"") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 241 as applied, but the tree has no xbox360ps5/kinect_optional.hpp\n");
    return 1;
  }
  std::printf("skip check-kinect-optional (fix 241 left out of this tree)\n");
  return 0;
}
#else
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "xbox360ps5/kinect_optional.hpp"

namespace {
namespace fs = std::filesystem;
namespace ko = xbox360ps5::kinect_optional;
using S = ko::Support;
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

size_t Count(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != npos; at = text.find(what, at + 1)) ++n;
  return n;
}

// A function's text: from its signature to the first "\n}" at the start of a line.
std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == npos) return {};
  const size_t end = text.find("\n}", at);
  return text.substr(at, end == npos ? npos : end - at);
}

// A XEX2 header with these optional headers (key, value), as the file starts.
std::vector<uint8_t> Header(const std::vector<std::pair<uint32_t, uint32_t>>& entries) {
  std::vector<uint8_t> h(0x18 + entries.size() * 8 + 16, 0);
  auto put = [&h](size_t at, uint32_t v) {
    h[at] = uint8_t(v >> 24), h[at + 1] = uint8_t(v >> 16), h[at + 2] = uint8_t(v >> 8), h[at + 3] = uint8_t(v);
  };
  put(0, 0x58455832);  // "XEX2"
  put(0x14, uint32_t(entries.size()));
  for (size_t n = 0; n < entries.size(); ++n) put(0x18 + n * 8, entries[n].first), put(0x18 + n * 8 + 4, entries[n].second);
  return h;
}

// game-settings/<TITLE ID>.txt as launcher.cpp's SaveGameOverrides writes it ("key=value" lines)
// and its ReadValues reads it (a CR dropped, '#' lines and lines without '=' skipped, atoi).
void Save(const fs::path& path, const std::map<std::string, int>& own) {
  std::ofstream output(path, std::ios::trunc);
  for (const auto& [key, value] : own) output << key << "=" << value << "\n";
}
std::map<std::string, int> Load(const fs::path& path) {
  std::map<std::string, int> values;
  std::ifstream input(path);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t split = line.find('=');
    if (split == std::string::npos || line.front() == '#') continue;
    values[line.substr(0, split)] = std::atoi(line.c_str() + split + 1);
  }
  return values;
}

void CheckRule() {
  // The flags of the loaded executable (kinect_title.h KinectSupportOf).
  Expect(ko::FromFlags(false, 0xC0) == S::none, "(a) no system flags: none");
  Expect(ko::FromFlags(true, 0) == S::none, "(a) neither flag: none");
  Expect(ko::FromFlags(true, 0x40) == S::required, "(a) 0x40: required (Kinect Sports, DBZ for Kinect)");
  Expect(ko::FromFlags(true, 0x80) == S::supported, "(a) 0x80: supported (Child of Eden 5553084C, Forza Horizon)");
  Expect(ko::FromFlags(true, 0xC0) == S::required, "(a) both: required wins");
  Expect(ko::FromFlags(true, 0x400 | 0x80) == S::supported, "(a) other flags ignored");
  // The same from a raw header (covers.cpp GameKinectSupport).
  const auto coe = Header({{0x00010001, 0x1234}, {0x00030100, 0x00000080}});
  const auto ks = Header({{0x00030100, 0x00000040}});
  const auto plain = Header({{0x00030100, 0x00000400}});
  const auto no_flags = Header({{0x00010001, 0x80}});
  Expect(ko::FromXexHeader(coe.data(), coe.size()) == S::supported, "(a) header: supported");
  Expect(ko::FromXexHeader(ks.data(), ks.size()) == S::required, "(a) header: required");
  Expect(ko::FromXexHeader(plain.data(), plain.size()) == S::none, "(a) header: neither flag");
  Expect(ko::FromXexHeader(no_flags.data(), no_flags.size()) == S::none, "(a) header without system flags 32");
  Expect(ko::FromXexHeader(nullptr, 0) == S::none, "(a) no header");
  auto bad = coe;
  bad[0] = 'Y';
  Expect(ko::FromXexHeader(bad.data(), bad.size()) == S::none, "(a) not XEX2");
  Expect(ko::FromXexHeader(coe.data(), 0x18 + 8) == S::none, "(a) a header cut short is read no further");
  // THE rule.
  Expect(ko::VirtualKinect(S::required, false) && ko::VirtualKinect(S::required, true),
         "(a) required: always served (as fix 57)");
  Expect(ko::VirtualKinect(S::supported, true), "(a) supported with Phone as Kinect on: served");
  Expect(!ko::VirtualKinect(S::supported, false), "(a) supported with it off: not served (as before)");
  Expect(!ko::VirtualKinect(S::none, true) && !ko::VirtualKinect(S::none, false), "(a) none: never served");
  // Where the option is listed.
  Expect(ko::Listed(ko::kKey, true, S::supported), "(a) listed on an optional-Kinect game's sheet");
  Expect(!ko::Listed(ko::kKey, true, S::required) && !ko::Listed(ko::kKey, true, S::none),
         "(a) not on a required or non-Kinect game's sheet");
  Expect(!ko::Listed(ko::kKey, false, S::supported) && !ko::Listed(ko::kKey, false, S::none),
         "(a) never on the general page or the phone page");
  Expect(ko::Listed("motion_phone", false, S::none) && ko::Listed("draw_scale", true, S::required),
         "(a) the other options are listed as before");
  Expect(std::string(ko::kKey) == "kinect_optional" && std::string(ko::kLabel) == "Phone as Kinect (optional Kinect)",
         "(a) the key and the label");
}

void CheckOverrides() {
  std::map<std::string, int> own;
  Expect(!ko::OptedIn(own), "(a) off by default (no entry)");
  ko::SetOptedIn(own, true);
  Expect(ko::OptedIn(own) && own.at("kinect_optional") == 1, "(a) on: kinect_optional=1");
  own["draw_scale"] = 0;
  const fs::path file = fs::temp_directory_path() / "check-kinect-optional-5553084C.txt";
  Save(file, own);
  const std::string written = Read(file);
  Expect(written == "draw_scale=0\nkinect_optional=1\n", "(a) the file has kinect_optional=1 (" + written + ")");
  auto back = Load(file);
  Expect(ko::OptedIn(back) && back.at("draw_scale") == 0, "(a) read back: on, the other options kept");
  ko::SetOptedIn(back, false);
  Expect(!ko::OptedIn(back) && !back.count("kinect_optional") && back.count("draw_scale"),
         "(a) off: the key left out of the file");
  Save(file, back);
  Expect(!ko::OptedIn(Load(file)) && Read(file) == "draw_scale=0\n", "(a) read back: off");
  {
    std::ofstream(file, std::ios::trunc) << "# notes\r\nkinect_optional=2\r\n";
    Expect(!ko::OptedIn(Load(file)), "(a) a value other than 1 is not on");
    std::ofstream(file, std::ios::trunc) << "kinect_optional=1\r\n";
    Expect(ko::OptedIn(Load(file)), "(a) a CRLF file is read too");
  }
  std::error_code error;
  fs::remove(file, error);
}

int notices = 0;
void Notice() { ++notices; }

void CheckHint() {
  ko::troubleshooter_notice = &Notice;
  ko::BeginGame(false);
  Expect(!ko::phone_as_kinect.load(), "(a) BeginGame(false): off");
  Expect(!ko::TakeTroubleshooterHint(S::required, false), "(a) no hint for a required game");
  Expect(!ko::TakeTroubleshooterHint(S::none, false), "(a) no hint for a non-Kinect game");
  Expect(!ko::TakeTroubleshooterHint(S::supported, true), "(a) no hint with the setting on");
  Expect(ko::TakeTroubleshooterHint(S::supported, false), "(a) the hint for an optional-Kinect game with it off");
  Expect(!ko::TakeTroubleshooterHint(S::supported, false), "(a) once per game start");
  ko::BeginGame(true);
  Expect(ko::phone_as_kinect.load(), "(a) BeginGame(true): on");
  ko::BeginGame(false);
  Expect(ko::TakeTroubleshooterHint(S::supported, false), "(a) the next game start may give it again");
  ko::troubleshooter_notice = nullptr;
  // The start line.
  Expect(ko::StartLine("5553084C", S::supported, true, true) ==
             "Kinect (fix 241): 5553084C skeletal tracking supported; phone as Kinect on (per-game setting)",
         "(a) the start line, on");
  Expect(ko::StartLine("5553084C", S::supported, false, true) ==
             "Kinect (fix 241): 5553084C skeletal tracking supported; phone as Kinect off (per-game setting)",
         "(a) the start line, off");
  Expect(Has(ko::StartLine("5553084C", S::supported, true, false), "Camera motion (research) is off"),
         "(a) on without Camera motion: said");
  Expect(ko::StartLine("4D5308C9", S::required, false, true).empty() &&
             ko::StartLine("4D5307E6", S::none, false, true).empty(),
         "(a) no line for required or non-Kinect games");
}

// (b) The tree.
void CheckWiring() {
  const std::string k = ".deps/xenia-canary/src/xenia/kernel/";
  const std::string title = Read(k + "kinect_title.h"), cam = Read(k + "xboxkrnl/xboxkrnl_pscam.cc"),
                    xnui = Read(k + "xam/xam_nui.cc"), nui = Read(k + "nui.cc"), app = Read(k + "xam/apps/xam_app.cc"),
                    audio = Read(k + "xboxkrnl/xboxkrnl_audio.cc"), ui = Read(k + "xam/xam_ui.cc"),
                    avatar = Read(k + "xam/xam_avatar.cc");
  Expect(!title.empty() && !cam.empty() && !xnui.empty() && !nui.empty() && !app.empty() && !audio.empty() &&
             !ui.empty() && !avatar.empty(),
         "(b) the core files are read");
  // The shared predicate.
  Expect(Has(title, "#include \"xbox360ps5/kinect_optional.hpp\""), "(b) kinect_title.h includes kinect_optional.hpp");
  const std::string support = Body(title, "inline xbox360ps5::kinect_optional::Support KinectSupportOf(KernelState* kernel_state) {");
  Expect(Has(support, "xex->GetOptHeader(XEX_HEADER_SYSTEM_FLAGS_32, &flags);") &&
             Has(support, "return xbox360ps5::kinect_optional::FromFlags(has_flags, flags);"),
         "(b) KinectSupportOf reads the executable's system flags");
  const std::string rule = Body(title, "inline bool VirtualKinectTitle(KernelState* kernel_state) {");
  Expect(Has(rule, "xbox360ps5::kinect_optional::VirtualKinect(") && Has(rule, "KinectSupportOf(kernel_state)") &&
             Has(rule, "xbox360ps5::kinect_optional::phone_as_kinect.load()"),
         "(b) VirtualKinectTitle: VirtualKinect(support, the game's own setting)");
  // Every former KinectRequiredTitle gate asks VirtualKinectTitle.
  struct Gate {
    const std::string* text;
    const char* file;
    size_t uses;
  };
  for (const Gate& gate : {Gate{&cam, "xboxkrnl_pscam.cc", 4}, Gate{&xnui, "xam_nui.cc", 2}, Gate{&nui, "nui.cc", 1},
                           Gate{&app, "xam_app.cc", 2}, Gate{&audio, "xboxkrnl_audio.cc", 1}}) {
    Expect(Count(*gate.text, "KinectRequiredTitle(") == 0, std::string("(b) ") + gate.file + ": no KinectRequiredTitle left");
    Expect(Count(*gate.text, "VirtualKinectTitle(") == gate.uses,
           std::string("(b) ") + gate.file + ": " + std::to_string(gate.uses) + " gate(s) ask VirtualKinectTitle");
  }
  const std::string entry = Body(cam, "dword_result_t PsCamDeviceRequest_entry(dword_t request_ptr) {");
  Expect(Has(entry, "if (!VirtualKinectTitle(kernel_state())) return X_STATUS_UNSUCCESSFUL;") &&
             entry.find("VirtualKinectTitle") < entry.find("GetCameraDevice()->Request(request_ptr)"),
         "(b) PsCamDeviceRequest: the camera for every title the virtual Kinect serves");
  Expect(Has(Body(cam, "void BindSkeletonSource(KernelState* kernel_state) {"),
             "if (!VirtualKinectTitle(kernel_state)) return;"),
         "(b) BindSkeletonSource");
  Expect(Has(Body(cam, "void BindVirtualKinectEarly(KernelState* kernel_state) {"),
             "if (!xbox360ps5::motion::enabled.load() || !VirtualKinectTitle(kernel_state)) return;"),
         "(b) BindVirtualKinectEarly (with Camera motion, as before)");
  Expect(Has(Body(cam, "void EstimatedHandsHandler(cpu::ppc::PPCContext* context, KernelState* kernel) {"),
             "if (!VirtualKinectTitle(kernel) ||"),
         "(b) EstimatedHandsHandler");
  Expect(Has(Body(xnui, "bool VirtualNuiMode() {"),
             "return xbox360ps5::motion::enabled.load() && VirtualKinectTitle(kernel_state());"),
         "(b) VirtualNuiMode (with Camera motion)");
  Expect(Has(Body(xnui, "xbox360ps5::motion::NuiBinding BoundNuiPlayer() {"),
             "LiveNuiBinding(VirtualKinectTitle(kernel_state()),"),
         "(b) BoundNuiPlayer");
  Expect(Has(Body(nui, "uint32_t NUIController::NuiHudCheck(uint64_t tracking_id) {"),
             "!kinect_initialized && xbox360ps5::motion::enabled.load() &&\n      VirtualKinectTitle(KernelState::shared());"),
         "(b) NuiHudCheck (fix 118)");
  const size_t b002 = app.find("case 0x0002B002: {"), c009 = app.find("case 0x0002C009: {");
  const std::string gate = "if (xbox360ps5::motion::enabled.load() && VirtualKinectTitle(kernel_state_)) {";
  Expect(b002 != npos && app.find(gate, b002) < app.find("case 0x0002B003:", b002), "(b) XMsg FE/2B002");
  Expect(c009 != npos && app.find(gate, c009) != npos && app.find(gate, c009) - c009 < 200,
         "(b) XMsg FE/2C009 (the identity callback)");
  Expect(Has(Body(audio, "bool VirtualMicOn() {"),
             "cvars::kinect_microphone && xbox360ps5::motion::enabled.load() &&\n         VirtualKinectTitle(kernel_state());"),
         "(b) VirtualMicOn (fix 178)");
  // The required-only list: KinectRequiredTitle is left in kinect_title.h (its definition) and
  // xam_avatar.cc (XAvatarInitialize and XamAvatarGetAssets: Kinect-only avatar games), nowhere else.
  size_t elsewhere = 0;
  std::string where;
  for (const auto& file : fs::recursive_directory_iterator(".deps/xenia-canary/src/xenia")) {
    if (!file.is_regular_file()) continue;
    const std::string ext = file.path().extension().string();
    if (ext != ".cc" && ext != ".h" && ext != ".cpp" && ext != ".hpp" && ext != ".inc") continue;
    const std::string name = file.path().filename().string();
    if (name == "kinect_title.h" || name == "xam_avatar.cc") continue;
    if (Count(Read(file.path()), "KinectRequiredTitle(")) ++elsewhere, where += " " + name;
  }
  Expect(elsewhere == 0, "(b) KinectRequiredTitle only in kinect_title.h and xam_avatar.cc;" + where);
  Expect(Count(avatar, "KinectRequiredTitle(") == 2, "(b) xam_avatar.cc keeps its two required-only answers");
  Expect(Count(title, "KinectRequiredTitle(") == 1, "(b) kinect_title.h: the definition only");
  // The troubleshooter's hint.
  const std::string trouble = Body(ui, "dword_result_t XamShowNuiTroubleshooterUI_entry(dword_t user_index,");
  Expect(Has(ui, "#include \"xenia/kernel/kinect_title.h\""), "(b) xam_ui.cc includes kinect_title.h");
  Expect(Has(trouble, "xbox360ps5::kinect_optional::TakeTroubleshooterHint(") &&
             Has(trouble, "KinectSupportOf(kernel_state())") &&
             Has(trouble, "xbox360ps5::kinect_optional::troubleshooter_notice();") &&
             Has(trouble, "\"Kinect (fix 241): the game asked for its Kinect (NUI Troubleshooter") &&
             trouble.find("TakeTroubleshooterHint") < trouble.find("if (cvars::headless)") &&
             Has(trouble, "\"NUI Troubleshooter\","),
         "(b) the troubleshooter logs and notifies once, and still shows its dialog");
  // The title side.
  const std::string gm = Read("src/canary_game_main.cpp"), launcher = Read("src/launcher.cpp"),
                    covers = Read("src/covers.cpp"), covers_h = Read("include/xbox360ps5/covers.hpp"),
                    settings_h = Read("include/xbox360ps5/launcher.hpp"),
                    groups = Read("include/xbox360ps5/option_groups.hpp");
  Expect(Has(covers_h, "kinect_optional::Support GameKinectSupport(const std::filesystem::path& game);") &&
             Has(Body(covers, "kinect_optional::Support GameKinectSupport(const fs::path& game) {"),
                 "return kinect_optional::FromXexHeader(header.data(), header.size());"),
         "(b) covers: GameKinectSupport from the disc's header");
  Expect(Has(settings_h, "  int kinect_optional = 0;"), "(b) Settings::kinect_optional, 0 by default");
  Expect(Has(groups, "{\"kinect_optional\", Group::other, nullptr, nullptr},"), "(b) option_groups: Controls (other)");
  Expect(Has(launcher,
             "      {\"kinect_optional\", &S::kinect_optional, 3, W::launch, 0, true, \"Phone as Kinect (optional Kinect)\",\n"
             "       \"The phone serves as the Kinect in this game, where Kinect is optional. It needs Camera motion (research) on. Some games may hang with it: then turn it off.\",\n"
             "       off_on},"),
         "(b) the option's row: Controls, read at launch, off, per game");
  Expect(Has(Body(launcher, "void Launcher::OpenGameSheet(int tab) {"),
             "g_sheet_kinect = SheetKinectSupport(*Selected());"),
         "(b) the sheet knows its game's Kinect support");
  Expect(Has(Body(launcher, "static kinect_optional::Support SheetKinectSupport(const GameEntry& game) {"),
             "GameKinectSupport(game.path)"),
         "(b) read from the game's file, once");
  const std::string tree = Body(launcher, "std::vector<int> TreeRows(int category, int section, bool game) {");
  Expect(Count(tree, "kinect_optional::Listed(options[size_t(n)].key, game, g_sheet_kinect)") == 2,
         "(b) TreeRows lists it only where Listed says (sections and plain pages)");
  Expect(Has(launcher, "kinect_optional::Listed(option.key, true, g_sheet_kinect)) {  // fix 241"),
         "(b) the game sheet's option counts follow");
  Expect(Has(Body(launcher, "bool SaveGameOverrides(const std::string& title_id, const GameOverrides& overrides) {"),
             "for (const auto& [key, value] : overrides) output << key << \"=\" << value << \"\\n\";") &&
             Has(launcher, "values[line.substr(0, split)] = std::atoi(line.c_str() + split + 1);"),
         "(b) game-settings files are still key=value lines (the round trip above)");
  Expect(Has(gm, "if (!xbox360ps5::kinect_optional::Listed(option.key, false, xbox360ps5::kinect_optional::Support::none)) continue;"),
         "(b) not on the phone's settings page");
  // Read before the launch, logged after it.
  const size_t begin = gm.find("xbox360ps5::kinect_optional::BeginGame(xbox360ps5::kinect_optional::OptedIn(overrides));");
  const size_t launch = gm.find("status = emulator.LaunchPath(game);");
  Expect(begin != npos && launch != npos && begin < launch && launch - begin < 200,
         "(b) the game's own setting is set right before LaunchPath");
  const size_t line = gm.find("xbox360ps5::kinect_optional::StartLine(");
  Expect(line != npos && line > gm.find("XELOGI(\"GAME LAUNCH {:08X}\", status);") &&
             Has(gm, "xe::kernel::KinectSupportOf(emulator.kernel_state())") &&
             Has(gm, "if (!kinect_line.empty()) XELOGW(\"{}\", kinect_line);"),
         "(b) the start line from the executable as loaded");
  Expect(Has(gm, "xbox360ps5::kinect_optional::troubleshooter_notice = &OptionalKinectNotice;") &&
             Has(Body(gm, "static void OptionalKinectNotice() {"),
                 "Tr(\"This game can use the phone as Kinect: turn on %s in the game's settings, then start it again.\")") &&
             Has(Body(gm, "static void OptionalKinectNotice() {"), "Tr(\"Phone as Kinect (optional Kinect)\")") &&
             Has(Body(gm, "static void OptionalKinectNotice() {"), "xbox360ps5::Notify("),
         "(b) the troubleshooter's notice: a console notification naming the option");
  // Fix 162f's 1x rule follows the virtual Kinect's.
  Expect(Has(Body(gm, "static bool VirtualKinectGame(xbox360ps5::kinect_optional::Support support, const std::string& title_id) {"),
             "xbox360ps5::kinect_optional::OptedIn(xbox360ps5::LoadGameOverrides(title_id))"),
         "(b) VirtualKinectGame: the rule with the game's own setting");
  Expect(Count(gm, "NoteKinectTitle(") == 2 && Count(gm, "VirtualKinectGame(") == 3 && Count(gm, "GameRequiresKinect(") == 0,
         "(b) fix 162f's two notes go through VirtualKinectGame");
  // Required only, on purpose: the launcher's Requires Kinect cache (the Kinect shelf) and its question
  // to turn Camera motion on for a game that requires Kinect.
  Expect(Count(launcher, "GameRequiresKinect(") == 2 && Has(launcher, "GameRequiresKinect(launch_.path)) {") &&
             Has(launcher, "[](const std::filesystem::path& path) { return GameRequiresKinect(path); }"),
         "(b) the launcher's required-only uses: the shelf's cache and the question at launch");
}

void CheckLanguages(const fs::path& folder) {
  const char* kLangs[] = {"de", "en", "es", "es-419", "fr", "it", "ja", "ko",
                          "nl", "pl", "pt", "pt-BR", "ru", "tr", "zh-Hans", "zh-Hant"};
  const std::string label = "\nPhone\\sas\\sKinect\\s(optional\\sKinect) = ";
  const std::string about = "\nThe\\sphone\\sserves\\sas\\sthe\\sKinect\\sin\\sthis\\sgame,\\swhere\\sKinect\\sis\\soptional.";
  const std::string notice = "\nThis\\sgame\\scan\\suse\\sthe\\sphone\\sas\\sKinect:\\sturn\\son\\s%s\\sin\\sthe\\sgame's\\ssettings,\\sthen\\sstart\\sit\\sagain. = ";
  for (const char* lang : kLangs) {
    const std::string text = "\n" + Read(folder / (std::string(lang) + ".txt"));
    Expect(Has(text, label), std::string("(c) language ") + lang + " has the option's name");
    Expect(Has(text, about), std::string("(c) language ") + lang + " has its help");
    const size_t at = text.find(notice);
    const size_t end = at == npos ? npos : text.find('\n', at + 1);
    const std::string value = at == npos || end == npos ? std::string() : text.substr(at + notice.size(), end - at - notice.size());
    Expect(!value.empty() && value.find("%s") != npos && value.find('%') == value.rfind('%'),
           std::string("(c) language ") + lang + " has the notice with one %s");
  }
  const std::string pl = "\n" + Read(folder / "pl.txt");
  Expect(Has(pl, label + "Telefon\\sjako\\sKinect\\s(Kinect\\sopcjonalny)\n"), "(c) Polish: Telefon jako Kinect (Kinect opcjonalny)");
  const std::string en = "\n" + Read(folder / "en.txt");
  Expect(Has(en, label + "Phone\\sas\\sKinect\\s(optional\\sKinect)\n"), "(c) English keeps the name");
}

}  // namespace

int main(int argc, char** argv) {
  CheckRule();
  CheckOverrides();
  CheckHint();
  CheckWiring();
  if (argc > 1) CheckLanguages(argv[1]);
  if (failures) {
    std::printf("check-kinect-optional: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-kinect-optional: ok\n");
  return 0;
}
#endif
