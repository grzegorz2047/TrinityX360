// SPDX-License-Identifier: MIT
// Fix 227 (tools/source-1.0.2/fixes/227-display-request-4k.patch): the presenter asks VK_KHR_display
// for VideoOut's 3840x2160, not for the window surface's 1920x1080. PS5_Mesa 7b59ef27c1b (pinned
// through PS5_Vulkan fde9e379) lists a mode for each buffer size VideoOut takes, the largest first:
// 3840x2160, 2560x1440 and 1920x1080 at 59.94 Hz, each after a 119.88 Hz mode of the same size
// when the title declares high-frame-rate output. CreateDisplaySurface takes the mode nearest to
// the request, so the surface's size would pick the 1080p mode.
//  (a) platform/ps5/vulkan_platform.cpp's CreateDisplaySurface, built here against a fake driver
//      with that mode list (and each mode's plane taking only its own size, as the driver does),
//      given display_request.hpp's size: a 60 Hz (or 59.94 Hz) request picks 3840x2160@59.94; a
//      120 Hz request picks 3840x2160@119.88 where it is listed and 3840x2160@59.94 where it is
//      not; the single mode of PS5_Mesa 504adad still gives 3840x2160@59.94. The fake is proven
//      to tell sizes apart: the surface's 1920x1080 picks the 1080p mode on the new list;
//  (b) the tree: vulkan_presenter.cc includes display_request.hpp and its KHR_display case passes
//      kDisplayRequestWidth and kDisplayRequestHeight to CreateDisplaySurface, not the surface's
//      new_surface_width and new_surface_height.
// Built against the assembled 1.0.2 tree and run from its root (run-fix-checks.sh, with the
// core's third_party/Vulkan-Headers/include added for this check).
#undef NDEBUG
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if __has_include("xbox360ps5/display_request.hpp")
#include "xbox360ps5/display_request.hpp"
#include "../platform/ps5/vulkan_platform.cpp"
#define CHECK_HAS_FIX227 1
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
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

#ifdef CHECK_HAS_FIX227
template <typename T>
T Handle(uintptr_t value) {
  return reinterpret_cast<T>(value);
}

struct FakeMode {
  uint32_t width, height, refresh;
};
std::vector<FakeMode> modes;
VkDisplayModeKHR created_mode{};

template <typename T>
VkResult Output(uint32_t* count, T* output, const std::vector<T>& values) {
  if (!output) {
    *count = static_cast<uint32_t>(values.size());
    return VK_SUCCESS;
  }
  uint32_t n = *count < values.size() ? *count : static_cast<uint32_t>(values.size());
  for (uint32_t i = 0; i < n; ++i) output[i] = values[i];
  *count = n;
  return n == values.size() ? VK_SUCCESS : VK_INCOMPLETE;
}

constexpr uintptr_t kDisplay = 4, kFirstMode = 0x100, kSurface = 8;

VKAPI_ATTR VkResult VKAPI_CALL Displays(VkPhysicalDevice, uint32_t* n, VkDisplayPropertiesKHR* p) {
  VkDisplayPropertiesKHR property{};
  property.display = Handle<VkDisplayKHR>(kDisplay);
  property.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  return Output(n, p, std::vector{property});
}
VKAPI_ATTR VkResult VKAPI_CALL Planes(VkPhysicalDevice, uint32_t* n, VkDisplayPlanePropertiesKHR* p) {
  VkDisplayPlanePropertiesKHR plane{};
  return Output(n, p, std::vector{plane});
}
VKAPI_ATTR VkResult VKAPI_CALL SupportedDisplays(VkPhysicalDevice, uint32_t, uint32_t* n,
                                                 VkDisplayKHR* p) {
  return Output(n, p, std::vector{Handle<VkDisplayKHR>(kDisplay)});
}
VKAPI_ATTR VkResult VKAPI_CALL Modes(VkPhysicalDevice, VkDisplayKHR, uint32_t* n,
                                     VkDisplayModePropertiesKHR* p) {
  std::vector<VkDisplayModePropertiesKHR> listed;
  for (size_t i = 0; i < modes.size(); ++i) {
    VkDisplayModePropertiesKHR mode{};
    mode.displayMode = Handle<VkDisplayModeKHR>(kFirstMode + i);
    mode.parameters.visibleRegion = {modes[i].width, modes[i].height};
    mode.parameters.refreshRate = modes[i].refresh;
    listed.push_back(mode);
  }
  return Output(n, p, listed);
}
// As PS5_Mesa 7b59ef27c1b: a mode's buffers fill the screen, so the plane's source and
// destination are exactly that mode's size, at position 0.
VKAPI_ATTR VkResult VKAPI_CALL Capabilities(VkPhysicalDevice, VkDisplayModeKHR mode, uint32_t,
                                            VkDisplayPlaneCapabilitiesKHR* p) {
  *p = {};
  const size_t index = reinterpret_cast<uintptr_t>(mode) - kFirstMode;
  if (index >= modes.size()) return VK_ERROR_INITIALIZATION_FAILED;
  const VkExtent2D extent{modes[index].width, modes[index].height};
  p->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
  p->minSrcExtent = p->maxSrcExtent = p->minDstExtent = p->maxDstExtent = extent;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSurface(VkInstance, const VkDisplaySurfaceCreateInfoKHR* info,
                                             const VkAllocationCallbacks*, VkSurfaceKHR* surface) {
  created_mode = info->displayMode;
  *surface = Handle<VkSurfaceKHR>(kSurface);
  return VK_SUCCESS;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Gipa(VkInstance, const char* name) {
  const std::string n = name;
  if (n == "vkGetPhysicalDeviceDisplayPropertiesKHR")
    return reinterpret_cast<PFN_vkVoidFunction>(&Displays);
  if (n == "vkGetDisplayModePropertiesKHR") return reinterpret_cast<PFN_vkVoidFunction>(&Modes);
  if (n == "vkGetPhysicalDeviceDisplayPlanePropertiesKHR")
    return reinterpret_cast<PFN_vkVoidFunction>(&Planes);
  if (n == "vkGetDisplayPlaneSupportedDisplaysKHR")
    return reinterpret_cast<PFN_vkVoidFunction>(&SupportedDisplays);
  if (n == "vkGetDisplayPlaneCapabilitiesKHR")
    return reinterpret_cast<PFN_vkVoidFunction>(&Capabilities);
  if (n == "vkCreateDisplayPlaneSurfaceKHR")
    return reinterpret_cast<PFN_vkVoidFunction>(&CreateSurface);
  return nullptr;
}

// PS5_Mesa 7b59ef27c1b's list: the largest size first, each size's 119.88 Hz mode first when
// high-frame-rate output is offered.
std::vector<FakeMode> SizedModes(bool high) {
  std::vector<FakeMode> list;
  for (const auto& size : {FakeMode{3840, 2160, 0}, FakeMode{2560, 1440, 0}, FakeMode{1920, 1080, 0}}) {
    if (high) list.push_back({size.width, size.height, 119880});
    list.push_back({size.width, size.height, 59940});
  }
  return list;
}

std::string Name(uint32_t width, uint32_t height, uint32_t refresh) {
  return std::to_string(width) + "x" + std::to_string(height) + "@" + std::to_string(refresh);
}

void Pick(const char* list, const std::vector<FakeMode>& listed, uint32_t width, uint32_t height,
          uint32_t refresh, uint32_t want_width, uint32_t want_height, uint32_t want_refresh) {
  modes = listed;
  created_mode = {};
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkExtent2D extent{};
  uint32_t chosen_refresh = 0;
  std::string error;
  const bool created = xbox360ps5::CreateDisplaySurface(
      &Gipa, Handle<VkInstance>(1), Handle<VkPhysicalDevice>(2), width, height, refresh, surface,
      extent, chosen_refresh, error);
  const std::string what = std::string(list) + ", request " + Name(width, height, refresh);
  Expect(created, what + ": surface created (" + error + ")");
  Expect(extent.width == want_width && extent.height == want_height && chosen_refresh == want_refresh,
         what + ": picks " + Name(want_width, want_height, want_refresh) + ", got " +
             Name(extent.width, extent.height, chosen_refresh));
  // The mode handed to vkCreateDisplayPlaneSurfaceKHR is the one reported.
  const size_t index = reinterpret_cast<uintptr_t>(created_mode) - kFirstMode;
  Expect(index < listed.size() && listed[index].width == want_width &&
             listed[index].height == want_height && listed[index].refresh == want_refresh,
         what + ": the surface is made in that mode");
  std::printf("%s: %s -> %s\n", list, Name(width, height, refresh).c_str(),
              Name(extent.width, extent.height, chosen_refresh).c_str());
}

void CheckModes() {
  using xbox360ps5::kDisplayRequestHeight;
  using xbox360ps5::kDisplayRequestWidth;
  Expect(kDisplayRequestWidth == 3840 && kDisplayRequestHeight == 2160,
         "display_request.hpp asks for 3840x2160");
  const uint32_t w = kDisplayRequestWidth, h = kDisplayRequestHeight;
  const auto sized = SizedModes(false), sized_high = SizedModes(true);
  const std::vector<FakeMode> single{{3840, 2160, 59940}};
  const std::vector<FakeMode> single_high{{3840, 2160, 119880}, {3840, 2160, 59940}};
  Pick("7b59 modes", sized, w, h, 60000, 3840, 2160, 59940);
  Pick("7b59 modes", sized, w, h, 59940, 3840, 2160, 59940);
  Pick("7b59 modes", sized, w, h, 120000, 3840, 2160, 59940);
  Pick("7b59 modes with 120 Hz", sized_high, w, h, 60000, 3840, 2160, 59940);
  Pick("7b59 modes with 120 Hz", sized_high, w, h, 120000, 3840, 2160, 119880);
  Pick("504adad mode", single, w, h, 60000, 3840, 2160, 59940);
  Pick("504adad modes with 120 Hz", single_high, w, h, 120000, 3840, 2160, 119880);
  // Why the fix exists, and proof that the fake tells sizes apart: the window's 1920x1080 would
  // take the 1080p mode on the new list.
  Pick("7b59 modes, the surface's size", sized, 1920, 1080, 60000, 1920, 1080, 59940);
}
#endif

void CheckPresenter() {
  const std::string path = ".deps/xenia-canary/src/xenia/ui/vulkan/vulkan_presenter.cc";
  const std::string source = ReadFile(path);
  Expect(!source.empty(), path + " read");
  Expect(source.find("#include \"xbox360ps5/display_request.hpp\"") != std::string::npos,
         "vulkan_presenter.cc includes display_request.hpp");
  const size_t start = source.find("case Surface::kTypeIndex_KhrDisplay:");
  Expect(start != std::string::npos, "vulkan_presenter.cc has the KHR_display case");
  if (start == std::string::npos) return;
  const size_t call = source.find("xbox360ps5::CreateDisplaySurface(", start);
  const size_t end = call == std::string::npos ? call : source.find(';', call);
  Expect(call != std::string::npos && end != std::string::npos,
         "the KHR_display case calls CreateDisplaySurface");
  if (call == std::string::npos || end == std::string::npos) return;
  const std::string args = source.substr(call, end - call);
  Expect(args.find("xbox360ps5::kDisplayRequestWidth") != std::string::npos &&
             args.find("xbox360ps5::kDisplayRequestHeight") != std::string::npos,
         "CreateDisplaySurface is asked for kDisplayRequestWidth x kDisplayRequestHeight");
  Expect(args.find("new_surface_width") == std::string::npos &&
             args.find("new_surface_height") == std::string::npos,
         "CreateDisplaySurface is not asked for the surface's size");
  Expect(args.find("requested_refresh") != std::string::npos,
         "CreateDisplaySurface still gets the requested refresh");
}

}  // namespace

int main() {
#ifndef CHECK_HAS_FIX227
  std::printf("skip: fix 227 (display_request.hpp) is not in this tree\n");
  return 0;
#else
  CheckModes();
  CheckPresenter();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("PASS: fix 227, the display is asked for 3840x2160 on every mode list\n");
  return 0;
#endif
}
