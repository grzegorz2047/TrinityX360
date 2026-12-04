// Host check of fix 258 (issue #111): the phone camera page shows which player the phone is
// (port/phone_camera_page.hpp; fix 257 sends ,"player":N in the console's answer to each frame
// and "phones" in the status).
//  (a) the texts: "Player 1", "Player 2", the two-phone hint and the third phone's message in each
//      of the page's languages (English, Portuguese, Spanish, Polish); Polish "Gracz 1" ...;
//  (b) the page: a status line for the player under the banner; the label from the frame's answer
//      (the current session's only), after the re-centre and the picture were read from it; the
//      hint with two phones (the status's "phones") or as player 2; nothing without phones; a
//      third phone's refusal (409 players_full) shown instead of a label, and not as a lost
//      console; Disconnect clears it; player 2's page leaves the pad re-centre and the camera
//      picture of the status to player 1's.
// A tree without fix 258 (assemble.py --skip-fix 258) has no label: nothing to check, unless its
// SOURCES.json lists fix 258 as applied (then the label is missing: a failure).
#undef NDEBUG
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace {
constexpr size_t npos = std::string::npos;
int failures = 0;
void Expect(bool ok, const std::string& what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
std::string Read(const std::string& path) {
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

// One language's object of the page's TEXT: from "\"<lang>\":{" to its closing "\"}" (texts hold
// "{0}" placeholders, never "\"}").
std::string Language(const std::string& text_line, const std::string& lang) {
  const size_t at = text_line.find("\"" + lang + "\":{\"intro\"");
  if (at == npos) return {};
  const size_t end = text_line.find("\"}", at);
  return end == npos ? std::string() : text_line.substr(at, end - at + 2);
}

void CheckTexts(const std::string& page) {
  const size_t at = page.find("const TEXT = {");
  const std::string line = at == npos ? std::string() : page.substr(at, page.find('\n', at) - at);
  Expect(!line.empty(), "(a) the page's TEXT");
  const char* keys[] = {"\"player_1\":\"", "\"player_2\":\"", "\"two_phones_hint\":\"", "\"players_full\":\""};
  for (const char* lang : {"en", "pt", "es", "pl"}) {
    const std::string words = Language(line, lang);
    for (const char* key : keys)
      Expect(Has(words, key), std::string("(a) language ") + lang + " has " + key);
  }
  const std::string en = Language(line, "en"), pl = Language(line, "pl");
  Expect(Has(en, "\"player_1\":\"Player 1\"") && Has(en, "\"player_2\":\"Player 2\"") &&
             Has(en, "\"two_phones_hint\":\"Two phones: point this phone at its own player only; player 2 stands to the "
                     "left of player 1.\"") &&
             Has(en, "\"players_full\":\"Two phones already send players 1 and 2: this phone is not used.\""),
         "(a) English");
  Expect(Has(pl, "\"player_1\":\"Gracz 1\"") && Has(pl, "\"player_2\":\"Gracz 2\"") &&
             Has(pl, "\"two_phones_hint\":\"Dwa telefony: skieruj ten telefon tylko na jego gracza; gracz 2 stoi po lewej "
                     "stronie gracza 1.\"") &&
             Has(pl, "\"players_full\":\"Dwa telefony już wysyłają graczy 1 i 2: ten telefon nie jest używany.\""),
         "(a) Polish: Gracz 1, Gracz 2, Dwa telefony ...");
}

void CheckPage(const std::string& page) {
  Expect(Has(page, "<span id=\"detail\"></span></div>\n<p id=\"player\" role=\"status\" hidden></p>\n"),
         "(b) the player's line under the banner");
  Expect(Has(page, "const playerLine = $('player');") && Has(page, "let player = 0, phones = 0, playersFull = false;"),
         "(b) the page's player state");
  Expect(Has(page, "const text = playersFull ? T('players_full') : player ? T('player_' + player) +\n"
                   "    (phones >= 2 || player === 2 ? ' · ' + T('two_phones_hint') : '') : '';") &&
             Has(page, "playerLine.textContent = text; playerLine.hidden = !text;"),
         "(b) the label: the third phone's message, else Player N and the hint with two phones or as player 2");
  const size_t answer = page.find("const answer = await response.json().catch(() => null);");
  const size_t recentre = page.find("recentring.note(answer, performance.now());", answer);
  const size_t said = page.find("const said = Number(answer?.player) || 0;", answer);
  Expect(answer != npos && recentre != npos && said != npos && recentre < said,
         "(b) the player read from the frame's answer, after the re-centre (fix 107's order kept)");
  Expect(Has(page, "if (target === motionSession && said && (said !== player || playersFull)) { player = said; "
                   "playersFull = false; showPlayer(); }"),
         "(b) only the current session's answer names this phone's player");
  const size_t not_ok = page.find("if (!response.ok) {");
  const size_t full = page.find("if (response.status === 409 && result.error === 'players_full') {", not_ok);
  const size_t lost = page.find("setPairing(afterFrame(state.pairing, response.status, result.error));", not_ok);
  Expect(not_ok != npos && full != npos && lost != npos && full < lost &&
             Has(page, "if (target === motionSession && !playersFull) { playersFull = true; player = 0; showPlayer(); }"),
         "(b) a third phone's refusal: the message, and not a lost console");
  Expect(Has(page, "phones = Number(json.phones) || 0;\n    if (!phones) { player = 0; playersFull = false; }\n    showPlayer();"),
         "(b) the status's phones: the hint, and no label without phones");
  Expect(Has(page, "$('disconnect').onclick = () => { sendPose(null); paired = false; player = 0; playersFull = false; "
                   "showPlayer(); setPairing('disconnected'); };"),
         "(b) Disconnect clears the label");
  const size_t drop = page.find("if (json && player === 2) { delete json.recentre; delete json.picture; }");
  const size_t note = page.find("if (json) recentring.note(json, performance.now());");
  Expect(drop != npos && note != npos && drop < note, "(b) player 2's page leaves the status's re-centre and picture to player 1");
}

}  // namespace

int main() {
  const std::string page = Read("port/phone_camera_page.hpp");
  if (page.empty()) {
    std::printf("FAIL: port/phone_camera_page.hpp read (run from the tree's root)\n");
    return 1;
  }
  if (!Has(page, "\"player_1\":")) {
    const std::string sources = Read("SOURCES.json");
    if (Has(sources, "\"patch\": \"tools/source-1.0.2/fixes/258-kinect-phone-player-label.patch\"")) {
      std::printf("FAIL: SOURCES.json lists fix 258 as applied, but the page has no player label\n");
      return 1;
    }
    std::printf("skip check-kinect-phone-player-label (fix 258 left out of this tree)\n");
    return 0;
  }
  CheckTexts(page);
  CheckPage(page);
  if (failures) {
    std::printf("check-kinect-phone-player-label: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-kinect-phone-player-label: ok\n");
  return 0;
}
