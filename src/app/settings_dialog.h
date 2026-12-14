#pragma once

#include "common/types.h"
#include <functional>

namespace qs {

// Show a clean native modal settings dialog for QuickSnip.
// Returns true if user clicked Save/OK and updated outSettings.
bool showSettingsDialog(HINSTANCE hInst, HWND ownerHwnd, AppSettings& inOutSettings);

} // namespace qs
