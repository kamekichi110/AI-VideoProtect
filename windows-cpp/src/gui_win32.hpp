// AI-VideoProtect Win32 GUI entry (Windows only).
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace aivp {

// Runs the GUI message loop; returns the process exit code.
int RunGui(HINSTANCE instance, int showCmd);

}  // namespace aivp
#endif  // _WIN32
