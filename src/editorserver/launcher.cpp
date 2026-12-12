/* TexStudio: TexStudio-CoCreate-Server.exe / TexStudio-Game-Server.exe / TexStudio-Both-Servers.exe start
   DDNet-EditorServer.exe from the same folder with "--mode cocreate|game|both" (settings in cocreate_server.cfg there) */
#include <windows.h>

#include <cstdio>
#include <string>

#if LAUNCH_MODE == 0
static const wchar_t *const MODE = L"cocreate";
#elif LAUNCH_MODE == 1
static const wchar_t *const MODE = L"game";
#else
static const wchar_t *const MODE = L"both";
#endif

int main()
{
	wchar_t aPath[4096];
	const DWORD Length = GetModuleFileNameW(nullptr, aPath, sizeof(aPath) / sizeof(aPath[0]));
	std::wstring Dir(aPath, Length);
	Dir = Dir.substr(0, Dir.find_last_of(L"\\/"));
	std::wstring Command = L"\"" + Dir + L"\\DDNet-EditorServer.exe\" --mode " + MODE;
	STARTUPINFOW StartupInfo = {};
	StartupInfo.cb = sizeof(StartupInfo);
	PROCESS_INFORMATION ProcessInfo = {};
	if(!CreateProcessW(nullptr, Command.data(), nullptr, nullptr, FALSE, 0, nullptr, Dir.c_str(), &StartupInfo, &ProcessInfo))
	{
		std::printf("Could not start DDNet-EditorServer.exe (it must be in the same folder). Press Enter.\n");
		std::getchar();
		return 1;
	}
	WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
	DWORD ExitCode = 0;
	GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
	CloseHandle(ProcessInfo.hProcess);
	CloseHandle(ProcessInfo.hThread);
	if(ExitCode != 0)
	{
		// keep the window open so the message can be read
		std::printf("\nThe server stopped (code %lu). Press Enter to close.\n", (unsigned long)ExitCode);
		std::getchar();
	}
	return (int)ExitCode;
}
