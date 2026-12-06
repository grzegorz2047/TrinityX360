// SPDX-License-Identifier: MIT
// Fix 292c: the guide's log line "Guide: <key> set to <choice> at <fps> FPS, kept for <scope>"
// printed the option's choice key as written in the option table, with its "||context" (the
// console run of 1.0.10-work-fix292b: "Guide: draw_memo set to Off||plural at 0.0 FPS, kept for
// 545407F2"; readback, vibration, interface sounds and others did the same). The interface was
// right (Tr drops the context); only the log was not. The line now prints SourceUiText of the
// choice: the English without "||context". Checked here:
//  (a) SourceUiText drops the context of every choice in src/launcher.cpp's option table that
//      has one, and leaves a choice without one as it is;
//  (b) the tree: the guide's line passes the choice through SourceUiText, and no guide log line
//      prints option.choices[...] raw.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh).
#undef NDEBUG
#include <cstdio>
#include <cstring>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#include "xbox360ps5/i18n.hpp"

namespace {

int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string ReadText(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str())
    if (c != '\r') out += c;
  return out;
}

void CheckChoices(const std::string& launcher) {
  // Every quoted "Word||context" in the option table's choice lists.
  const std::regex quoted("\"([^\"\\\\]*\\|\\|[a-zA-Z]+)\"");
  std::set<std::string> keys;
  for (auto it = std::sregex_iterator(launcher.begin(), launcher.end(), quoted); it != std::sregex_iterator(); ++it)
    keys.insert((*it)[1].str());
  Expect(keys.count("Off||plural") && keys.count("Off||feminine") && keys.count("On||feminine"),
         "(a) the option table's context keys are found (" + std::to_string(keys.size()) + ")");
  for (const std::string& key : keys) {
    const std::string shown = xbox360ps5::SourceUiText(key.c_str());
    Expect(shown == key.substr(0, key.find("||")) && shown.find('|') == std::string::npos,
           "(a) " + key + " is logged as " + key.substr(0, key.find("||")));
  }
  Expect(std::strcmp(xbox360ps5::SourceUiText("Fast"), "Fast") == 0 &&
             std::strcmp(xbox360ps5::SourceUiText("On (recommended parts)"), "On (recommended parts)") == 0,
         "(a) a choice without a context stays as it is");
}

void CheckTree(const std::string& main) {
  Expect(main.find("XELOGW(\"Guide: {} set to {} at {:.1f} FPS, kept for {}\", option.key,\n"
                   "                         xbox360ps5::SourceUiText(option.choices[size_t(value)]),") !=
             std::string::npos,
         "(b) the guide's line prints the choice without its context");
  Expect(!std::regex_search(main, std::regex("XELOGW\\(\"Guide: [^\\n]*\\n?[^\\n]*[^(]option\\.choices\\[size_t\\(value\\)\\], fps")),
         "(b) no guide line prints option.choices[...] raw");
}

}  // namespace

int main() {
  const std::string launcher = ReadText("src/launcher.cpp");
  const std::string main = ReadText("src/canary_game_main.cpp");
  Expect(!launcher.empty() && !main.empty(), "the tree's launcher.cpp and canary_game_main.cpp");
  CheckChoices(launcher);
  CheckTree(main);
  if (failures) {
    std::printf("check-guide-log-choice: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: the guide's log line without \"||context\" (fix 292c)\n");
  return 0;
}
