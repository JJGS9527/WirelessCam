#pragma once

#include <string>

namespace app {
// Starts a loopback-only view of the same native application. No browser
// endpoint is created for a regular desktop launch.
int runCodexPanel(const std::wstring& dataDir, const std::wstring& mediaDir, bool demo, bool demoIPhone, bool screen = false);
}  // namespace app
