/* TexStudio: players of other servers with the same name, shown in this client */
#ifndef GAME_CLIENT_COMPONENTS_WATCH_SERVERS_H
#define GAME_CLIENT_COMPONENTS_WATCH_SERVERS_H

#include <base/process.h>
#include <base/types.h>

#include <engine/textrender.h>
#include <game/client/component.h>
#include <engine/shared/protocol.h>
#include <generated/protocol.h>

#include <memory>
#include <string>
#include <vector>

class CManagedTeeRenderInfo;

class CWatchServers : public CComponent
{
public:
	struct STee
	{
		CNetObj_Character m_Prev;
		CNetObj_Character m_Cur;
		char m_aName[16];
		char m_aSkin[24];
		int m_UseCustomColor;
		int m_ColorBody;
		int m_ColorFeet;
		int m_Id;
	};

	int Sizeof() const override { return sizeof(*this); }
	void OnUpdate() override;
	void OnRender() override;
	void OnNewSnapshot() override;
	void OnShutdown() override;
	void OnWindowResize() override;
	void OnStateChange(int NewState, int OldState) override;
	void OnMessage(int MsgType, void *pRawMsg) override; // helper: chat lines with "texnonik" go to the main client

	struct SGhostEntry
	{
		int m_Helper;
		int m_Id;
		char m_aName[16];
	};
	std::vector<SGhostEntry> Ghosts() const;
	void FollowGhost(int Helper, int Id) { m_FollowHelper = Helper; m_FollowId = Id; }
	void StopFollow() { m_FollowHelper = -1; }
	bool IsFollowingAny() const { return m_FollowHelper >= 0; }
	bool NearestGhost(vec2 Pos, int *pHelper, int *pId, float *pDistance) const;
	bool IsFollowing(int Helper, int Id) const { return m_FollowHelper == Helper && m_FollowId == Id; }

	const std::vector<std::string> &Mentioned() const { return m_vMentioned; } // who wrote "texnonik" on other servers, newest first
	int NumShown() const { return (int)m_vShown.size(); }
	int NumHelpers() const { return (int)m_vHelpers.size(); }
	int NumWaiting() const { return (int)m_vQueue.size(); }
	const char *Status() const { return m_aStatus; } // what the helpers do now / found in the last search (settings page)
	bool SayToOthers(const char *pLine); // main client chat ">>name message": said on the server where that player is
	bool SpecGhostTyped(const char *pLine); // main client chat "/spec name" with a player of another server: spectate and follow that ghost
	bool JumpTyped(const char *pLine);
	bool IsAway() const { return m_Away; }
	bool OwnTools(); // pack_tools_on.txt: the user's own copy
	void FindNow() { m_NextPick = 0; m_LastBrowserRefresh = 0; } // look for servers now (the settings button)
	void ConnectAll() { StopHelpers(); FindNow(); } // the old helpers leave first, then every server gets a new one

private:
	struct SHelper
	{
		PROCESS m_Process = INVALID_PROCESS;
		std::string m_Address;
		int m_Index = 0;
		NETADDR m_From = {};
		bool m_KnowFrom = false;
		bool m_NotedSilent = false; // logged once: runs but never answered
		bool m_KeyLogged = false;
		bool m_SameMap = false; // its server plays the same map (same file) as ours: only then its tees are shown
		int64_t m_Started = 0;
	};
	struct SShown
	{
		int m_Helper;
		STee m_Tee;
		int64_t m_Received;
		std::shared_ptr<CManagedTeeRenderInfo> m_pRenderInfo;
		char m_aSkinUsed[24];
		int m_aColorsUsed[3];
	};

	NETSOCKET m_Socket = nullptr;
	int m_Port = 0;
	std::vector<SHelper> m_vHelpers;
	std::vector<SShown> m_vShown;
	struct SNameText
	{
		std::string m_Label;
		bool m_Solid;
		STextContainerIndex m_Index;
		float m_Width;
		int64_t m_Used;
	};
	std::vector<SNameText> m_vNameTexts;
	void ClearNameTexts();
	int64_t m_NextPick = 0;
	int64_t m_LastChildUpdate = 0; // helper: the last UpdateChild (a long gap = it was busy loading)
	int64_t m_NextParentCheck = 0;
	int64_t m_SayWaitUntil = 0; // after >>name message: no line came back by then = nobody with that name
	bool m_SayAnswered = true;
	std::vector<std::string> m_vMentioned;
	int m_SpecGhostHelper = -1;
	int m_SpecGhostId = -1;
	int m_SpecPlayer = -1; // or a player here (several with the same name)
	int64_t m_SpecGhostUntil = 0;
	int64_t m_SpecGhostNextTry = 0;
	void UpdateSpecGhost();
	bool m_Away = false;
	int m_AwayIndex = 0;
	std::string m_HomeAddress, m_AwayAddress;
	int64_t m_SwitchUntil = 0; // "/N" or "/b" is connecting: leaving the old server doesn't stop the helpers
	void StopHelperOf(const std::string &Address);
	int64_t m_AwayNextSpec = 0;
	int m_AwaySpecTries = 0;
	void UpdateAway();
	int64_t m_NextStart = 0; // the next helper from m_vQueue starts then (one every 2 s)
	std::vector<std::string> m_vQueue; // servers waiting for their helper
	char m_aStatus[256] = "Helpers are OFF.";
	int64_t m_NextAlive = 0;
	int64_t m_LastBrowserRefresh = 0;
	std::vector<std::string> m_vIndexAddress; // server N (the [N] over its players) = m_vIndexAddress[N - 1]
	std::string m_MapKey;
	int m_FollowHelper = -1, m_FollowId = -1; // the ghost the camera follows (in free view)
	struct SStopping
	{
		PROCESS m_Process;
		int64_t m_KillTime;
	};
	std::vector<SStopping> m_vStopping; // told to leave: they disconnect from their servers themselves, killed if they don't
	int m_LastScreenIndex = 0; // 4 screens: each screen has its own watch settings (screens/watch_N.cfg)
	int m_aNormalWatch[3] = {};
	char m_aNormalExtra[256] = "";
	char m_aWrittenWatch[512] = "";
	void UpdateScreenSettings();
	void UpdateFollow(); // our map (name + hash): another map = all helpers go and are picked again
	void UpdateMain();
	void StartHelper(const std::string &Address);
	void StopHelpers();
	void ReceiveTees();

	NETSOCKET m_ChildSocket = nullptr;
	int64_t m_LastAlive = 0;
	int64_t m_NextHello = 0;
	int64_t m_NextSpecTry = 0;
	int64_t m_aSkidTime[MAX_CLIENTS] = {}; // helper: the last skid sound of each tee (at most 10 a second, like CEffects)
	int m_SpecTries = 0;
	bool m_ShowAllSent = false;
	bool m_ChildWasOnline = false;
	std::string m_ChildMapKey; // the helper's map when it joined: when its server changes the map, it leaves
	void UpdateChild();
};

#endif
