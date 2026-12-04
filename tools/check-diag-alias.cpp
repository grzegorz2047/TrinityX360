// SPDX-License-Identifier: MIT
// Fix 273 (xbox360ps5/diag_switch.hpp): the old switch files as aliases in diag.txt.
// Each switch site asks diag::AliasText first; only when a diag line names the switch does it
// parse that text instead of its file. This check drives copies of the three site shapes in the
// patch (a char buffer read with fread, a string read in chunks, readback-keys' stamp) on a
// temporary data root:
//  (a) no diag line: the site gets the old file's bytes exactly (also files longer than the
//      site's buffer, binary bytes, an empty file, no file), so the old parsers see what they saw;
//  (b) a diag line: the site gets the lines as written, joined with '\n', and the from text;
//      longer than the site's buffer: cut there, logged once per generation;
//  (c) readback-keys: a change of the diag lines is a new stamp (re-parsed like a changed file),
//      and going back to the file is one too;
//  (d) the title: diag-<ID>.txt and [ID] sections follow SetTitle; "file present" for presets:
//      a diag line counts as the file (memexport-batch off in diag.txt = no preset);
//  (e) threads reading AliasText while the diag thread publishes changes only ever see whole
//      texts that some version of the file said.
// tools/check-diag-sites.py checks that the assembled tree's sites have these shapes.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 273, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include("xbox360ps5/diag_switch.hpp")
#include "xbox360ps5/diag_switch.hpp"
#define HAVE_FIX273 1
#else
#define HAVE_FIX273 0
#endif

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
  if (!in) return std::string();
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

#if HAVE_FIX273
namespace diag = xbox360ps5::diag;
namespace fs = std::filesystem;

std::vector<std::string> logged;
std::atomic<int> sink_calls{0};
void Sink(const char* line) {
  sink_calls.fetch_add(1);
  logged.push_back(line);
}
size_t Count(const std::string& part) {
  size_t n = 0;
  for (const std::string& l : logged) n += l.find(part) != std::string::npos;
  return n;
}

fs::path root;
int64_t wall = 0;
uint64_t mono = 1000000000ull;
int64_t serial = 0;
diag::Clock Tick() {
  mono += 1000000000ull;
  ++wall;
  diag::Clock c;
  c.mono_ns = mono;
  c.wall_s = wall;
  return c;
}
void Write(const std::string& name, const std::string& text) {
  {
    std::ofstream out(root / name, std::ios::binary | std::ios::trunc);
    out << text;
  }
  struct stat info;
  ::stat((root / name).string().c_str(), &info);
  const auto now = fs::last_write_time(root / name);
  fs::last_write_time(root / name, now + std::chrono::seconds(wall - (++serial % 2) - int64_t(info.st_mtime)));
}
void Remove(const std::string& name) {
  std::error_code e;
  fs::remove(root / name, e);
}
void Fresh(const std::string& title = "") {
  diag::testing::Reset();
  logged.clear();
  diag::SetSink(&Sink);
  std::error_code e;
  fs::remove_all(root, e);
  fs::create_directories(root);
  std::ofstream(root / "t") << "x";
  struct stat info;
  ::stat((root / "t").string().c_str(), &info);
  wall = int64_t(info.st_mtime) + 10;
  diag::Load(root.string().c_str(), title, Tick());
}

// The buffer site, as patched (readback-deliver, resolve-slots, memexport-cpu, fence-wait,
// draw-memo with 512; memexport-batch with 1024; vfs-delete with 64).
template <size_t kSize>
bool BufferSite(const char* name, const std::string& file, std::string* got_text, std::string* from_text) {
  std::string diag_text;
  const char* diag_from = nullptr;
  uint32_t diag_gen = 0;
  const bool diag_line = diag::AliasText(name, &diag_text, &diag_from, &diag_gen);
  const std::string legacy = (root / file).string();
  const char* const path = diag_line ? diag_from : legacy.c_str();
  if (FILE* f = diag_line ? nullptr : std::fopen(path, "rb"); diag_line || f) {
    char text[kSize] = {};
    const size_t got = diag_line ? diag::CopyText(diag_text, text, sizeof(text) - 1, name, diag_gen)
                                 : std::fread(text, 1, sizeof(text) - 1, f);
    if (f) std::fclose(f);
    *got_text = std::string(text, got);
    *from_text = path;
    return true;
  }
  return false;
}
// The old buffer site, before fix 273.
template <size_t kSize>
bool OldBufferSite(const std::string& file, std::string* got_text) {
  const std::string legacy = (root / file).string();
  if (FILE* f = std::fopen(legacy.c_str(), "rb")) {
    char text[kSize] = {};
    const size_t got = std::fread(text, 1, sizeof(text) - 1, f);
    std::fclose(f);
    *got_text = std::string(text, got);
    return true;
  }
  return false;
}
// The chunked site (async-submit: whole file; content-checked: up to 4096 bytes).
bool ChunkSite(const char* name, const std::string& file, bool limit, std::string* out) {
  std::string diag_text;
  const char* diag_from = nullptr;
  uint32_t diag_gen = 0;
  const bool diag_line = diag::AliasText(name, &diag_text, &diag_from, &diag_gen);
  const std::string legacy = (root / file).string();
  const char* const path = diag_line ? diag_from : legacy.c_str();
  if (FILE* f = diag_line ? nullptr : std::fopen(path, "rb"); diag_line || f) {
    std::string text;
    char chunk[512];
    size_t got;
    while (f && (got = std::fread(chunk, 1, sizeof(chunk), f)) > 0 && (!limit || text.size() < 4096)) {
      text.append(chunk, got);
    }
    if (f) std::fclose(f);
    if (diag_line) {
      if (limit) diag::Capped(text = std::move(diag_text), 4096, name, diag_gen);
      else text = std::move(diag_text);
    }
    *out = text;
    return true;
  }
  return false;
}
bool OldChunkSite(const std::string& file, bool limit, std::string* out) {
  const std::string legacy = (root / file).string();
  if (FILE* f = std::fopen(legacy.c_str(), "rb")) {
    std::string text;
    char chunk[512];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0 && (!limit || text.size() < 4096)) {
      text.append(chunk, got);
    }
    std::fclose(f);
    *out = text;
    return true;
  }
  return false;
}

void CheckLegacyBytes() {
  Fresh();
  std::string bin;
  for (int i = 0; i < 2000; ++i) bin += char(i * 37 % 256);
  const std::vector<std::string> contents = {"", "spin\n", "spin\r\ncap-ms 5\r\n# x\r\n", bin,
                                             std::string(511, 'a'), std::string(512, 'b'),
                                             std::string(5000, 'c')};
  for (size_t i = 0; i < contents.size(); ++i) {
    Write("fence-wait.txt", contents[i]);
    std::string now, old, from;
    const bool a = BufferSite<512>("fence-wait", "fence-wait.txt", &now, &from);
    const bool b = OldBufferSite<512>("fence-wait.txt", &old);
    Expect(a && b && now == old && from == (root / "fence-wait.txt").string(),
           "(a) no diag line: the 512 site reads the old file's bytes, case " + std::to_string(i));
    const bool c = BufferSite<64>("vfs-delete", "fence-wait.txt", &now, &from);
    const bool d = OldBufferSite<64>("fence-wait.txt", &old);
    Expect(c && d && now == old, "(a) the 64 site too, case " + std::to_string(i));
    std::string x, y;
    Expect(ChunkSite("content-checked", "fence-wait.txt", true, &x) &&
               OldChunkSite("fence-wait.txt", true, &y) && x == y,
           "(a) the chunked site with its 4096 limit, case " + std::to_string(i));
    Expect(ChunkSite("async-submit", "fence-wait.txt", false, &x) &&
               OldChunkSite("fence-wait.txt", false, &y) && x == y,
           "(a) the chunked site without a limit, case " + std::to_string(i));
  }
  Remove("fence-wait.txt");
  std::string now, from;
  Expect(!BufferSite<512>("fence-wait", "fence-wait.txt", &now, &from), "(a) no file, no diag line: nothing");
  // A diag line for another switch does not change this one.
  Write("fence-wait.txt", "spin\n");
  Write("diag.txt", "resolve-slots 8\n");
  diag::Poll(Tick());
  Expect(BufferSite<512>("fence-wait", "fence-wait.txt", &now, &from) && now == "spin\n",
         "(a) a line for another switch: this one still reads its file");
}

void CheckDiagText() {
  Fresh();
  Write("fence-wait.txt", "off\n");
  Write("diag.txt", "fence-wait SPIN   # A/B\r\nfence-wait cap-ms 5\nreadback-deliver wait-key 0E338000\n"
                    "readback-deliver wait-key 0F05C000\n");
  diag::Poll(Tick());
  std::string got, from;
  Expect(BufferSite<512>("fence-wait", "fence-wait.txt", &got, &from) && got == "SPIN   # A/B\ncap-ms 5" &&
             from == "diag.txt line 1 (+1 more)",
         "(b) the lines as written, joined with a newline, and the from text: '" + got + "' " + from);
  Expect(BufferSite<512>("readback-deliver", "readback-deliver.txt", &got, &from) &&
             got == "wait-key 0E338000\nwait-key 0F05C000",
         "(b) a repeatable word on several lines, in order");
  // Longer than the site reads: cut, logged once per generation.
  Write("diag.txt", "vfs-delete " + std::string(100, 'i') + "\n");
  diag::Poll(Tick());
  Expect(BufferSite<64>("vfs-delete", "vfs-delete.txt", &got, &from) && got == std::string(63, 'i'),
         "(b) cut at the site's buffer");
  BufferSite<64>("vfs-delete", "vfs-delete.txt", &got, &from);
  Expect(Count("vfs-delete: the diag lines are longer than the 63 bytes") == 1, "(b) the cut logged once");
  Write("diag.txt", "vfs-delete " + std::string(99, 'j') + "\n");
  diag::Poll(Tick());
  BufferSite<64>("vfs-delete", "vfs-delete.txt", &got, &from);
  Expect(Count("vfs-delete: the diag lines are longer than the 63 bytes") == 2, "(b) logged again for a new text");
  std::string text;
  Write("diag.txt", "content-checked " + std::string(5000, 'k') + "\n");
  diag::Poll(Tick());
  Expect(!ChunkSite("content-checked", "content-checked.txt", true, &text),
         "(b) a diag line over 512 characters is ignored like any long line");
  // event-pulse: its first 64 bytes, as the file was read.
  Write("diag.txt", "event-pulse " + std::string(70, 'o') + "\n");
  diag::Poll(Tick());
  std::string ep;
  uint32_t gen = 0;
  Expect(diag::AliasText("event-pulse", &ep, nullptr, &gen), "(b) event-pulse line");
  diag::Capped(ep, 64, "event-pulse", gen);
  Expect(ep.size() == 64, "(b) event-pulse capped at 64 bytes");
}

void CheckReadbackKeysStamp() {
  Fresh();
  Write("readback-keys.txt", "default fast\n");
  auto stamp = [](std::string* found, std::string* text) {
    long long s = -1;
    std::string diag_text;
    const char* diag_from = nullptr;
    uint32_t diag_gen = 0;
    const bool diag_line = diag::AliasText("readback-keys", &diag_text, &diag_from, &diag_gen);
    found->clear();
    if (diag_line) {
      *found = diag_from;
      s = -2 - (long long)diag_gen;
    }
    for (const std::string& path : {(root / "readback-keys.txt").string()}) {
      if (diag_line) break;
      struct stat info;
      if (::stat(path.c_str(), &info) == 0) {
        *found = path;
        s = (long long)info.st_mtime * 1000003LL + (long long)info.st_size;
        break;
      }
    }
    *text = diag_line ? diag_text : ReadText((root / "readback-keys.txt").string().c_str());
    return s;
  };
  std::string found, text;
  const long long s0 = stamp(&found, &text);
  Expect(s0 >= 0 && text == "default fast\n", "(c) the file's stamp without diag lines");
  Write("diag.txt", "readback-keys default full\nreadback-keys 0E338000/4194304 fast\n");
  diag::Poll(Tick());
  const long long s1 = stamp(&found, &text);
  Expect(s1 < -1 && found == "diag.txt line 1 (+1 more)" && text == "default full\n0E338000/4194304 fast",
         "(c) diag lines: their own stamp, one rule per line");
  Write("diag.txt", "readback-keys default full\nreadback-keys 0E338000/4194304 full\n");
  diag::Poll(Tick());
  const long long s2 = stamp(&found, &text);
  Expect(s2 != s1 && s2 < -1, "(c) a change of the lines is a new stamp");
  Write("diag.txt", "# none\n");
  diag::Poll(Tick());
  Expect(stamp(&found, &text) == s0, "(c) back to the file's stamp");
}

void CheckTitle() {
  Fresh();
  Write("memexport-batch.txt", "on\n");
  Write("diag.txt", "[4D53085B]\nmemexport-batch off\n");
  diag::Poll(Tick());
  std::string got, from;
  Expect(BufferSite<1024>("memexport-batch", "memexport-batch.txt", &got, &from) && got == "on\n",
         "(d) another title: the section does not apply");
  diag::SetTitle("4D53085B");
  Expect(BufferSite<1024>("memexport-batch", "memexport-batch.txt", &got, &from) && got == "off" &&
             from == "diag.txt [4D53085B] line 2",
         "(d) the title's section, from SetTitle on");
  Remove("memexport-batch.txt");
  Expect(BufferSite<1024>("memexport-batch", "memexport-batch.txt", &got, &from),
         "(d) a diag line counts as the file being there (no title preset)");
  Write("diag-4D53085B.txt", "memexport-batch on\nmemexport-batch kick-idle on\n");
  diag::Poll(Tick());
  Expect(BufferSite<1024>("memexport-batch", "memexport-batch.txt", &got, &from) &&
             got == "on\nkick-idle on" && from == "diag-4D53085B.txt line 1 (+1 more)",
         "(d) diag-<ID>.txt wins");
  diag::SetTitle("545408A7");
  diag::Poll(Tick());
  Expect(!BufferSite<1024>("memexport-batch", "memexport-batch.txt", &got, &from),
         "(d) another game: no diag line, no file, the preset again");
}

void CheckThreads() {
  Fresh();
  std::set<std::string> allowed = {""};
  std::vector<std::string> versions;
  for (int i = 0; i < 40; ++i) {
    std::string v = "spin" + std::string(size_t(i % 7) * 20, 'x') + std::to_string(i);
    versions.push_back(v);
    allowed.insert(v);
  }
  std::atomic<bool> done{false};
  std::atomic<int> bad{0}, reads{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      while (!done.load()) {
        std::string text;
        const char* from = nullptr;
        if (diag::AliasText("fence-wait", &text, &from, nullptr)) {
          if (!allowed.count(text) || !from) bad.fetch_add(1);
        }
        reads.fetch_add(1);
      }
    });
  }
  for (const std::string& v : versions) {
    Write("diag.txt", "fence-wait " + v + "\n");
    diag::Poll(Tick());
  }
  done.store(true);
  for (std::thread& t : readers) t.join();
  Expect(bad.load() == 0 && reads.load() > 0, "(e) readers only see whole texts: " + std::to_string(bad.load()));
}
#endif

}  // namespace

int main() {
#if HAVE_FIX273
  root = fs::temp_directory_path() / ("check-diag-alias-" + std::to_string(::time(nullptr)));
  CheckLegacyBytes();
  CheckDiagText();
  CheckReadbackKeysStamp();
  CheckTitle();
  CheckThreads();
  std::error_code e;
  fs::remove_all(root, e);
#else
  if (ReadText("SOURCES.json").find("273-runtime-diag") != std::string::npos) {
    std::printf("FAIL: SOURCES.json lists fix 273, but xbox360ps5/diag_switch.hpp is missing\n");
    return 1;
  }
  std::printf("check-diag-alias: skipped (fix 273 left out)\n");
  return 0;
#endif
  if (failures) {
    std::printf("check-diag-alias: %d failures\n", failures);
    return 1;
  }
  std::printf("check-diag-alias: all checks passed\n");
  return 0;
}
