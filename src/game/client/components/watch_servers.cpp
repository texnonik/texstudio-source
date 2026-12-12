// TexStudio: this part is not in the public source (the author's own tools); only empty functions so it builds.
#include "watch_servers.h"
#include <base/fs.h>
#include <base/hash.h>
#include <base/io.h>
#include <base/net.h>
#include <base/process.h>
#include <base/str.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/math.h>
#include <base/time.h>
#include <engine/client.h>
#include <engine/map.h>
#include <engine/graphics.h>
#include <engine/serverbrowser.h>
#include <engine/storage.h>
#include <engine/console.h>
#include <engine/shared/config.h>
#include <engine/shared/protocol.h>
#include <engine/textrender.h>
#include <game/client/gameclient.h>
#include <generated/protocol7.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
bool CWatchServers::OwnTools()
{
	return {};
}
void CWatchServers::OnShutdown()
{
}
void CWatchServers::StopHelpers()
{
}
void CWatchServers::StopHelperOf(const std::string &Address)
{
}
void CWatchServers::OnStateChange(int NewState, int OldState)
{
}
std::vector<CWatchServers::SGhostEntry> CWatchServers::Ghosts() const
{
	return {};
}
bool CWatchServers::NearestGhost(vec2 Pos, int *pHelper, int *pId, float *pDistance) const
{
	return {};
}
void CWatchServers::UpdateFollow()
{
}
void CWatchServers::UpdateScreenSettings()
{
}
void CWatchServers::OnUpdate()
{
}
void CWatchServers::UpdateChild()
{
}
void CWatchServers::OnNewSnapshot()
{
}
void CWatchServers::OnMessage(int MsgType, void *pRawMsg)
{
}
void CWatchServers::UpdateMain()
{
}
void CWatchServers::StartHelper(const std::string &Address)
{
}
bool CWatchServers::SpecGhostTyped(const char *pLine)
{
	return {};
}
void CWatchServers::UpdateSpecGhost()
{
}
bool CWatchServers::JumpTyped(const char *pLine)
{
	return {};
}
void CWatchServers::UpdateAway()
{
}
bool CWatchServers::SayToOthers(const char *pLine)
{
	return {};
}
void CWatchServers::ReceiveTees()
{
}
void CWatchServers::OnRender()
{
}
void CWatchServers::ClearNameTexts()
{
}
void CWatchServers::OnWindowResize()
{
}
