#include "projectbrowser.h"

#include <engine/core/utility/buildinfo.h>

#include <windows.h>


#ifndef EDITOR
#error "The editor entry point requires the EDITOR build define."
#endif


#ifdef WIN32
_Use_decl_annotations_
int WINAPI wWinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPWSTR command_line, int /*nCmdShow*/)
{
	core::logBuildInfo();
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	return editor::runProjectBrowser(command_line);
}
#else
#error "The main() function is not implemented for the current platform."
#endif // WIN32
