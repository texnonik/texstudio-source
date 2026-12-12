// TexStudio: Windows Firewall rules for the TexStudio programs, so Windows doesn't ask "Allow access?"
// every time a co-create / game server starts. Kept apart from collab.cpp because of the Windows headers.
#include "texstudio_firewall.h"

#include <base/str.h>

#if defined(CONF_FAMILY_WINDOWS)
#include <base/windows.h>

#include <windows.h>
#include <shellapi.h>

#include <string>

static const char *const s_apFirewallPrograms[] = {"texstudio.exe", "DDNet-EditorServer.exe", "DDNet-Server.exe", "TexStudio-Both-Servers.exe", "TexStudio-CoCreate-Server.exe", "TexStudio-Game-Server.exe"};

// runs netsh hidden and returns its exit code (-1 = could not run / took too long)
static int RunHidden(const std::wstring &CommandLine)
{
	STARTUPINFOW StartupInfo = {};
	StartupInfo.cb = sizeof(StartupInfo);
	StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
	StartupInfo.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION ProcessInfo = {};
	std::wstring Line = CommandLine;
	if(!CreateProcessW(nullptr, Line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &StartupInfo, &ProcessInfo))
		return -1;
	DWORD ExitCode = (DWORD)-1;
	if(WaitForSingleObject(ProcessInfo.hProcess, 5000) == WAIT_OBJECT_0)
		GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
	else
		TerminateProcess(ProcessInfo.hProcess, 1);
	CloseHandle(ProcessInfo.hProcess);
	CloseHandle(ProcessInfo.hThread);
	return (int)ExitCode;
}

bool TexStudioFirewallRulesPresent()
{
	// the two servers are what Windows asks about; the rule names are the same as Allow-TexStudio-Servers-Firewall.bat's
	for(const char *pProgram : {"DDNet-EditorServer.exe", "DDNet-Server.exe"})
	{
		char aCommand[256];
		str_format(aCommand, sizeof(aCommand), "netsh advfirewall firewall show rule name=\"TexStudio %s\"", pProgram);
		if(RunHidden(windows_utf8_to_wide(aCommand)) != 0)
			return false;
	}
	return true;
}

void *TexStudioFirewallAddRules(const char *pFolder)
{
	// one cmd.exe as administrator (the one Windows "Yes"): for each program, its old rules go (also block rules
	// from a "Cancel" in the Allow access window, which would win over an allow rule), then one allow rule
	std::string Commands = "/c";
	bool First = true;
	for(const char *pProgram : s_apFirewallPrograms)
	{
		char aPath[1024];
		str_format(aPath, sizeof(aPath), "%s\\%s", pFolder, pProgram);
		char aCommand[2600];
		str_format(aCommand, sizeof(aCommand),
			"%s netsh advfirewall firewall delete rule name=all program=\"%s\" & netsh advfirewall firewall delete rule name=\"TexStudio %s\" & netsh advfirewall firewall add rule name=\"TexStudio %s\" dir=in action=allow program=\"%s\" enable=yes profile=any protocol=any",
			First ? "" : " &", aPath, pProgram, pProgram, aPath);
		Commands += aCommand;
		First = false;
	}
	const std::wstring WideCommands = windows_utf8_to_wide(Commands.c_str());
	SHELLEXECUTEINFOW Info = {};
	Info.cbSize = sizeof(Info);
	Info.fMask = SEE_MASK_NOCLOSEPROCESS;
	Info.lpVerb = L"runas";
	Info.lpFile = L"cmd.exe";
	Info.lpParameters = WideCommands.c_str();
	Info.nShow = SW_HIDE;
	if(!ShellExecuteExW(&Info) || Info.hProcess == nullptr)
		return nullptr; // "No" in Windows' administrator question
	return Info.hProcess;
}

bool TexStudioFirewallDone(void *pHandle)
{
	if(pHandle == nullptr)
		return true;
	if(WaitForSingleObject((HANDLE)pHandle, 0) == WAIT_TIMEOUT)
		return false;
	CloseHandle((HANDLE)pHandle);
	return true;
}

#else

bool TexStudioFirewallRulesPresent()
{
	return true;
}

void *TexStudioFirewallAddRules(const char *pFolder)
{
	return nullptr;
}

bool TexStudioFirewallDone(void *pHandle)
{
	return true;
}

#endif
