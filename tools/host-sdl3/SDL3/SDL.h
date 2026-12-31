// SPDX-License-Identifier: MIT
// What xenia/base of UCL's core (docs/UCL-CORE.md) names from SDL3, for the host checks that compile
// it (check-gdfx-names.sh, check-content-create.sh, check-vfs-entry-lifetime.sh). The PS5 build has
// no SDL3, so assemble.py leaves the submodule out. The core loads the library at run time and looks
// the functions up by name; the checks show no message box, so nothing here is ever called. Written
// from the names' use there, not taken from SDL's own headers.
#pragma once
#include <cstdint>

struct SDL_Window;
struct SDL_MessageBoxColorScheme;
using SDL_MessageBoxFlags = uint32_t;
using SDL_MessageBoxButtonFlags = uint32_t;

constexpr SDL_MessageBoxFlags SDL_MESSAGEBOX_ERROR = 0x10;
constexpr SDL_MessageBoxFlags SDL_MESSAGEBOX_WARNING = 0x20;
constexpr SDL_MessageBoxFlags SDL_MESSAGEBOX_INFORMATION = 0x40;
constexpr SDL_MessageBoxFlags SDL_MESSAGEBOX_BUTTONS_LEFT_TO_RIGHT = 0x80;
constexpr SDL_MessageBoxButtonFlags SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT = 1;
constexpr SDL_MessageBoxButtonFlags SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT = 2;

struct SDL_MessageBoxButtonData {
  SDL_MessageBoxButtonFlags flags;
  int buttonID;
  const char* text;
};

struct SDL_MessageBoxData {
  SDL_MessageBoxFlags flags;
  SDL_Window* window;
  const char* title;
  const char* message;
  int numbuttons;
  const SDL_MessageBoxButtonData* buttons;
  const SDL_MessageBoxColorScheme* colorScheme;
};

extern "C" {
bool SDL_OpenURL(const char* url);
const char* SDL_GetError();
bool SDL_ShowMessageBox(const SDL_MessageBoxData* data, int* button_id);
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags flags, const char* title, const char* message,
                              SDL_Window* window);
}
