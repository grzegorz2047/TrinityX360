// SPDX-License-Identifier: MIT
// Fix 269 (xbox360ps5/texture_set_memo.hpp, the word "textures" in draw-memo.txt): a draw whose
// used texture fetch constants hold an earlier draw's words in the same submission gets that
// draw's bindings back instead of TextureCache::RequestTextures working them out again.
//  (a) MakeKey: the used slots' 6 words in slot order, more slots than an entry holds refused;
//  (b) Find/Slot/Clear: the same words hit; another word, mask, submission (a submission
//      boundary), generation (bindings reset, scaled-resolve marks changed) or epoch (textures
//      destroyed) misses; the oldest entry is replaced; Clear forgets;
//  (c) a model of the texture cache: random fetch-constant writes from a few texture sets (A, B,
//      A, ...), CPU writes into textures (the "outdated" flag, then a reset of every binding),
//      resolves (scaled marks), destroyed textures and submission ends; every draw's bindings with
//      the memo equal the bindings worked out again, and the memo hits often;
//  (d) the switch word and the 30 s line's texture part;
//  (e) the assembled tree: RequestTextures looks up before the outdated flag is taken and skips
//      the lookup while it is up, gives back bindings and the backend's views and marks the
//      slots in sync, keeps an entry only when nothing moved and every bound texture exists and is
//      up to date; the generation moves in ResetTextureBindings, MarkRangeAsResolved and the
//      scaled-resolve watch; BeginSubmission clears; the Vulkan cache saves and restores its two
//      views; the command processor passes the switch and takes the numbers every 30 s.
// Runs from the assembled 1.0.2 tree's root (run-fix-checks.sh). Skipped on a tree without
// fix 269, but fails when SOURCES.json lists it.
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/texture_set_memo.hpp")
#include "xbox360ps5/texture_set_memo.hpp"
#include "xbox360ps5/draw_memo.hpp"
#define HAVE_FIX269 1
#else
#define HAVE_FIX269 0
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

#if HAVE_FIX269
namespace tsm = xbox360ps5::texture_set_memo;

struct FakeBinding {
  uint32_t key;      // 0 = invalid
  const void* texture;
};
struct FakeImpl {
  uint64_t view;
};
using M = tsm::Memo<FakeBinding, FakeImpl, 8, 8>;

void CheckKeys() {
  uint32_t fetch[32 * 6];
  for (uint32_t i = 0; i < 32 * 6; ++i) fetch[i] = 1000 + i;
  M::Key k;
  Expect(M::MakeKey(0b1010, fetch, 5, 6, 7, k) && k.count == 2 && k.mask == 0b1010 &&
             k.words[0] == 1006 && k.words[5] == 1011 && k.words[6] == 1018 &&
             k.words[11] == 1023 && k.words[12] == 0 && k.submission == 5 &&
             k.generation == 6 && k.epoch == 7,
         "(a) the used slots' words in slot order");
  Expect(M::MakeKey(0xFF, fetch, 0, 0, 0, k) && k.count == 8, "(a) eight slots fit");
  Expect(!M::MakeKey(0x1FF, fetch, 0, 0, 0, k), "(a) nine slots are refused");
  Expect(M::MakeKey(0, fetch, 0, 0, 0, k) && k.count == 0, "(a) no textures");
}

void CheckFind() {
  uint32_t fetch[32 * 6] = {};
  for (uint32_t i = 0; i < 32 * 6; ++i) fetch[i] = i * 7;
  M memo;
  M::Key k;
  M::MakeKey(0b11, fetch, 10, 1, 1, k);
  Expect(memo.Find(k) == nullptr, "(b) empty misses");
  M::Entry& e = memo.Slot(k);
  e.bindings[0] = {11, &e};
  e.impls[0] = {99};
  e.valid = true;
  M::Key same;
  M::MakeKey(0b11, fetch, 10, 1, 1, same);
  const M::Entry* hit = memo.Find(same);
  Expect(hit && hit->bindings[0].key == 11 && hit->impls[0].view == 99, "(b) the same words hit");
  M::Key other;
  fetch[7] ^= 1;
  M::MakeKey(0b11, fetch, 10, 1, 1, other);
  Expect(memo.Find(other) == nullptr, "(b) a changed word misses");
  fetch[7] ^= 1;
  M::MakeKey(0b101, fetch, 10, 1, 1, other);
  Expect(memo.Find(other) == nullptr, "(b) another mask misses");
  M::MakeKey(0b11, fetch, 11, 1, 1, other);
  Expect(memo.Find(other) == nullptr, "(b) the next submission misses");
  M::MakeKey(0b11, fetch, 10, 2, 1, other);
  Expect(memo.Find(other) == nullptr, "(b) a moved generation misses");
  M::MakeKey(0b11, fetch, 10, 1, 2, other);
  Expect(memo.Find(other) == nullptr, "(b) a moved epoch misses");
  // Eight more entries replace the oldest.
  for (uint32_t i = 0; i < 8; ++i) {
    fetch[0] = 5000 + i;
    M::Key n;
    M::MakeKey(0b1, fetch, 10, 1, 1, n);
    M::Entry& ne = memo.Slot(n);
    ne.valid = true;
  }
  fetch[0] = 0;
  M::MakeKey(0b11, fetch, 10, 1, 1, same);
  Expect(memo.Find(same) == nullptr, "(b) the oldest entry is replaced");
  fetch[0] = 5007;
  M::Key last;
  M::MakeKey(0b1, fetch, 10, 1, 1, last);
  Expect(memo.Find(last) != nullptr, "(b) the newest stays");
  memo.Clear();
  Expect(memo.Find(last) == nullptr, "(b) Clear forgets");
}

// (c): the texture cache's protocol as RequestTextures follows it.
struct Model {
  std::mt19937 rng{269};
  uint32_t fetch[32 * 6] = {};
  // A texture per key (the key: the slot's first word); destroyed ones get new objects.
  std::map<uint32_t, int> textures;  // key -> object id
  std::map<int, bool> outdated;
  int next_id = 1;
  bool became_outdated = false;
  uint64_t generation = 1, epoch = 1, submission = 1;
  FakeBinding bound[32] = {};
  bool memo_on;
  bool honor_flag;  // false: a broken memo that ignores the "outdated" flag (the control)
  M memo;
  uint64_t hits = 0, stores = 0;
  Model(bool on, bool honor = true) : memo_on(on), honor_flag(honor) {}

  int FindOrCreate(uint32_t key) {
    auto it = textures.find(key);
    if (it != textures.end()) return it->second;
    const int id = next_id++;
    textures[key] = id;
    outdated[id] = true;
    return id;
  }
  // The full path: re-key every used slot, load out-of-date data.
  void Full(uint32_t mask) {
    if (became_outdated) {
      became_outdated = false;
      ++generation;  // ResetTextureBindings
    }
    for (uint32_t s = 0; s < 32; ++s) {
      if (!(mask & (1u << s))) continue;
      const uint32_t key = fetch[s * 6];
      if (!key) {
        bound[s] = {0, nullptr};
        continue;
      }
      const int id = FindOrCreate(key);
      outdated[id] = false;  // LoadTexturesData
      bound[s] = {key, reinterpret_cast<const void*>(uintptr_t(id))};
    }
  }
  void Request(uint32_t mask) {
    if (!memo_on) {
      Full(mask);
      return;
    }
    M::Key k;
    const uint64_t gen = generation;
    if ((!honor_flag || !became_outdated) &&
        M::MakeKey(mask, fetch, submission, gen, epoch, k)) {
      if (const M::Entry* e = memo.Find(k)) {
        uint32_t n = 0;
        for (uint32_t s = 0; s < 32; ++s) {
          if (mask & (1u << s)) bound[s] = e->bindings[n++];
        }
        ++hits;
        return;
      }
      Full(mask);
      if (generation == gen && !became_outdated) {
        M::Entry& e = memo.Slot(k);
        uint32_t n = 0;
        for (uint32_t s = 0; s < 32; ++s) {
          if (mask & (1u << s)) e.bindings[n++] = bound[s];
        }
        e.valid = true;
        ++stores;
      }
      return;
    }
    Full(mask);
  }
};

uint64_t RunModel(bool honor_flag, bool print) {
  Model with(true, honor_flag), without(false);
  std::mt19937 rng(2690);
  const uint32_t sets[4][3] = {{11, 12, 13}, {21, 22, 0}, {31, 12, 33}, {41, 42, 43}};
  uint64_t draws = 0, wrong = 0;
  for (int step = 0; step < 100000; ++step) {
    const uint32_t op = rng() % 100;
    if (op < 40) {
      const uint32_t set = rng() % 4;
      for (uint32_t s = 0; s < 3; ++s) {
        with.fetch[s * 6] = without.fetch[s * 6] = sets[set][s];
        with.fetch[s * 6 + 1] = without.fetch[s * 6 + 1] = set;  // other words
      }
    } else if (op < 42) {
      // A CPU write into a texture: its watch marks it out of date and raises the flag.
      for (Model* m : {&with, &without}) {
        auto it = m->textures.find(sets[rng() % 4][0]);
        if (it != m->textures.end()) {
          m->outdated[it->second] = true;
          m->became_outdated = true;
        }
      }
    } else if (op < 43) {
      with.generation++;  // a resolve (MarkRangeAsResolved)
      without.generation++;
    } else if (op < 44) {
      for (Model* m : {&with, &without}) {  // textures destroyed (fix 104's epoch)
        m->textures.clear();
        m->epoch++;
        m->generation++;  // ResetTextureBindings
        for (FakeBinding& b : m->bound) b = {0, nullptr};
      }
    } else if (op < 48) {
      with.submission++;
      without.submission++;
      with.memo.Clear();  // BeginSubmission
    } else {
      const uint32_t mask = 0b111;
      with.Request(mask);
      without.Request(mask);
      ++draws;
      for (uint32_t s = 0; s < 3; ++s) {
        const bool same_key = with.bound[s].key == without.bound[s].key;
        // The same texture object for the key (ids differ between the two models only by
        // creation order, so compare whether each is up to date and keyed the same).
        const int wid = int(uintptr_t(with.bound[s].texture));
        const int oid = int(uintptr_t(without.bound[s].texture));
        const bool up_to_date = (!wid || !with.outdated[wid]) && (!oid || !without.outdated[oid]);
        wrong += !same_key || !up_to_date || (wid == 0) != (oid == 0);
      }
    }
  }
  if (print) {
    std::printf("  model: %llu draws, %llu hits, %llu entries kept, %llu wrong\n",
                (unsigned long long)draws, (unsigned long long)with.hits,
                (unsigned long long)with.stores, (unsigned long long)wrong);
    Expect(with.hits > draws / 4, "(c) the memo hits often in an A/B/A pattern");
  }
  return wrong;
}

void CheckModel() {
  Expect(RunModel(true, true) == 0,
         "(c) with the memo every draw's bindings equal the full path's");
  Expect(RunModel(false, false) > 0,
         "(c) a memo ignoring the outdated flag would bind stale textures (the model bites)");
}

void CheckSwitch() {
  namespace dm = xbox360ps5::draw_memo;
  const std::string t = "textures";
  const dm::Settings s = dm::Parse(t.data(), t.size());
  Expect(s.on(dm::kTextures) && !s.on(dm::kState) && s.not_understood == 0,
         "(d) the word textures");
  Expect((dm::KnownPieces() & dm::kTextures) != 0, "(d) all includes textures");
  dm::Stats st;
  st.texture_hits = 300;
  st.texture_misses = 100;
  st.texture_stores = 90;
  st.texture_refused = 10;
  st.texture_skipped = 5;
  const std::string line = dm::SummaryLine(st, s, 30.0);
  Expect(line.find("fix 269, textures on") != std::string::npos &&
             line.find("texture bindings: 300 hits / 100 misses (75%), 90 kept, 10 not kept, 5 "
                       "not looked up") != std::string::npos,
         "(d) the 30 s line: " + line);
}

std::string Body(const std::string& text, const std::string& signature) {
  const size_t at = text.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t end = text.find("\n}\n", at);
  return end == std::string::npos ? std::string() : text.substr(at, end - at);
}
void InOrder(const std::string& text, const std::vector<std::string>& parts,
             const std::string& what) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t next = text.find(p, at);
    if (next == std::string::npos) {
      Expect(false, "(e) " + what + ": \"" + p + "\" not found in order");
      return;
    }
    at = next + p.size();
  }
}

void CheckTree() {
  const std::string tc = ReadText(".deps/xenia-canary/src/xenia/gpu/texture_cache.cc");
  const std::string tch = ReadText(".deps/xenia-canary/src/xenia/gpu/texture_cache.h");
  const std::string vt = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_texture_cache.cc");
  const std::string vth = ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_texture_cache.h");
  const std::string vk =
      ReadText(".deps/xenia-canary/src/xenia/gpu/vulkan/vulkan_command_processor.cc");
  Expect(!tc.empty() && !tch.empty() && !vt.empty() && !vth.empty() && !vk.empty(),
         "(e) the assembled tree's files");
  const std::string request = Body(tc, "void TextureCache::RequestTextures(");
  InOrder(request,
          {"if (binding_reuse_on_) {", "binding_reuse_generation_.load(",
           "texture_became_outdated_.load(std::memory_order_acquire) ||",
           "ReuseMemo::MakeKey(", "&regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0]",
           "current_submission_index_, reuse_generation, binding_epoch_,",
           "++binding_reuse_stats_.skipped;", "binding_reuse_.Find(reuse_key)",
           "texture_bindings_[slot] = entry->bindings[n];",
           "RestoreBindingImpl(slot, entry->impls[n]);",
           "texture_bindings_in_sync_ |= used_texture_mask;", "++binding_reuse_stats_.hits;",
           "return;", "++binding_reuse_stats_.misses;", "reuse_store = true;",
           "texture_became_outdated_.exchange(false", "LoadTexturesData(textures_to_load",
           "UpdateTextureBindingsImpl(bindings_changed);", "if (reuse_store) {",
           "binding_reuse_generation_.load(std::memory_order_acquire) ==",
           "reuse_generation &&", "!texture_became_outdated_.load(",
           "!texture->base_outdated_lockless()", "!texture->mips_outdated_lockless()",
           "IsSignedVersionSeparateForFormat(binding.key)", "binding.texture_signed",
           "binding_reuse_.Slot(reuse_key);", "entry.bindings[n] = texture_bindings_[slot];",
           "SaveBindingImpl(slot, entry.impls[n]);", "entry.valid = true;",
           "++binding_reuse_stats_.stores;", "++binding_reuse_stats_.refused;"},
          "RequestTextures' lookup, give-back and keep");
  InOrder(Body(tc, "void TextureCache::ResetTextureBindings("),
          {"MoveBindingReuseGeneration();", "binding.Reset();"},
          "ResetTextureBindings moves the generation");
  InOrder(Body(tc, "void TextureCache::MarkRangeAsResolved("),
          {"MoveBindingReuseGeneration();", "scaled_resolve_pages_",
           "RangeWrittenByGpu("},
          "MarkRangeAsResolved moves the generation");
  InOrder(Body(tc, "void TextureCache::ScaledResolveGlobalWatchCallback("),
          {"if (invalidated_by_gpu) {", "return;", "MoveBindingReuseGeneration();"},
          "the scaled-resolve watch moves the generation");
  InOrder(Body(tc, "void TextureCache::BeginSubmission("),
          {"current_submission_index_ = new_submission_index;", "binding_reuse_.Clear();"},
          "a new submission clears the entries");
  InOrder(tch,
          {"#include \"xbox360ps5/texture_set_memo.hpp\"", "void SetBindingReuse(bool on) {",
           "binding_reuse_.Clear();", "TakeBindingReuseStats()", "struct BindingImplWords {",
           "virtual void SaveBindingImpl(", "virtual void RestoreBindingImpl(",
           "void MoveBindingReuseGeneration() {", "bool binding_reuse_on_ = false;",
           "std::atomic<uint64_t> binding_reuse_generation_{1};",
           "texture_set_memo::Memo<TextureBinding, BindingImplWords> binding_reuse_;"},
          "the texture cache's switch, hooks and members (off by default)");
  InOrder(vt,
          {"void VulkanTextureCache::SaveBindingImpl(",
           "sizeof(VulkanTextureBinding) <= sizeof(BindingImplWords)",
           "&vulkan_texture_bindings_[fetch_constant_index]",
           "void VulkanTextureCache::RestoreBindingImpl(",
           "std::memcpy(&vulkan_texture_bindings_[fetch_constant_index], in.words"},
          "the Vulkan cache's views saved and restored");
  Expect(vth.find("void SaveBindingImpl(uint32_t fetch_constant_index,") != std::string::npos &&
             vth.find("void RestoreBindingImpl(uint32_t fetch_constant_index,") !=
                 std::string::npos,
         "(e) the Vulkan overrides declared");
  InOrder(Body(vk, "void VulkanCommandProcessor::DrawMemoRefresh() {"),
          {"DrawMemoReset();", "texture_cache_->SetBindingReuse(",
           "draw_memo_settings_.on(dm::kTextures)", "window >= 30.0",
           "texture_cache_->TakeBindingReuseStats();", "s.texture_hits = t.hits;",
           "dm::SummaryLine("},
          "the command processor passes the switch and takes the numbers");
  // The backend's usage step still runs after the base path on a hit.
  InOrder(Body(vt, "void VulkanTextureCache::RequestTextures("),
          {"TextureCache::RequestTextures(used_texture_mask);", "MarkAsUsed();",
           "SetUsage(VulkanTexture::Usage::kGuestShaderSampled)"},
          "the Vulkan usage step after either path");
}
#endif

}  // namespace

int main() {
#if HAVE_FIX269
  CheckKeys();
  CheckFind();
  CheckModel();
  CheckSwitch();
  CheckTree();
  if (failures) {
    std::printf("check-texture-set-memo: %d failures\n", failures);
    return 1;
  }
  std::printf("ok: texture-set memo (fix 269)\n");
  return 0;
#else
  const std::string sources = ReadText("SOURCES.json");
  if (sources.find("269-texture-set-memo") != std::string::npos) {
    std::printf(
        "FAIL: SOURCES.json lists fix 269 but xbox360ps5/texture_set_memo.hpp is missing\n");
    return 1;
  }
  std::printf("check-texture-set-memo: fix 269 left out, nothing to check\n");
  return 0;
#endif
}
