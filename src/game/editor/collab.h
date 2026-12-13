#ifndef GAME_EDITOR_COLLAB_H
#define GAME_EDITOR_COLLAB_H

#include "component.h"

#include <base/process.h>
#include <base/types.h>
#include <base/vmath.h>

#include <engine/shared/editor_protocol.h>

#include <game/client/lineinput.h>
#include <game/client/ui.h>
#include <game/client/ui_scrollregion.h>

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

// Connects the editor to a DDNet-EditorServer so that several mappers can edit one map together.
//
// Edits are not hooked individually. A shadow copy of the map is compared to the map regularly and the
// differences are sent as operations. The server orders all operations and sends them back to everybody,
// so all clients end up with the same result. Changes to the structure of the map (groups, layer
// properties, envelopes, images...) are sent as a complete copy of the map.
class CLayer;

class CEditorCollab : public CEditorComponent
{
public:
	~CEditorCollab() override;

	void OnUpdate() override;

	void DoToolbarButtons(CUIRect Rect);
	void RenderCursors();
	void RenderOverlay();
	// Returns true if saving is handled by the server instead of being a normal local save.
	bool OnSaveRequest();
	// The host's server takes over a map the host opens.
	void OnMapLoaded();
	// TexStudio: an admin drags edit areas for somebody on the map
	bool IsPickingArea() const { return m_PickAreaPeer >= 0; }
	// TexStudio: no clicks on the map while the Players window is open
	bool IsPlayersOpen() { return Ui()->IsPopupOpen(&m_PopupPlayersId); }
	// TexStudio: the map open now is a co-create map (the saved-steps undo would replace it for everybody)
	bool IsOnCollabMap();
	bool IsCollabMap(const CEditorMap *pMap) const;
	const char *ServerName() const { return m_aServerName; }
	bool IsOnline() const { return m_State == EState::ONLINE; }
	// TexStudio: online without the right to change the map's layers, images and groups (people with areas, no full rights)
	bool CannotAddLayers() const { return m_State == EState::ONLINE && (!(m_OwnFlags & EditorProtocol::PERM_EDIT_ALL) || AreasOnly()); }
	bool IsConnecting() const { return m_State == EState::CONNECTING || m_State == EState::AUTHENTICATING || m_State == EState::HOST_WAITING || m_State == EState::HOST_SAVING; }
	// TexStudio: "Saved by NAME at HH:MM" for the editor's top bar (empty when nobody saved yet or not on co-create)
	const char *LastSavedText() const { return m_State == EState::ONLINE ? m_aLastSaved : ""; }
	// TexStudio: the box (in this layer's tiles) to draw when only one zone is drawn; false = draw everything
	bool DrawLimit(const CEditorMap *pMap, const CLayer *pLayer, int &X0, int &Y0, int &X1, int &Y1) const;
	// TexStudio: the host logs in to the rcon of the game server it started (also called while playing)
	void UpdateGameRcon();
	bool OnOurGameServer() const; // TexStudio: the game client plays on this co-create server's game server
	void RenderGameGhosts(class CGameClient *pGameClient, const CScreenRect &GroupRect);
	void DoAreaPickInput(vec2 MouseWorld);
	bool DoAreaDeleteInput(vec2 MouseWorld);
	// TexStudio: the game tees drawn in the editor (positions where they last stood); your own can be dragged to teleport
	vec2 m_aGhostPos[MAX_CLIENTS];
	bool m_aGhostKnown[MAX_CLIENTS] = {};
	bool m_DraggingGhost = false;
	vec2 m_GhostDragPos = vec2(0.0f, 0.0f);
	bool m_GhostHovered = false;
	bool DoGhostDragInput(vec2 MouseWorld);
	static CUi::EPopupMenuFunctionResult PopupTeleport(void *pContext, CUIRect View, bool Active);
	// TexStudio: teleport spots: each person keeps their own spot per zone (editor/tele_spots.txt, this PC only);
	// without one a zone's spot is a free place standing on a block nearest its middle
	std::map<std::string, vec2> m_TeleSpots; // key: server name + tab + zone name, value: world position
	bool m_TeleSpotsLoaded = false;
	std::string m_SettingSpotFor; // zone whose spot the next left click on the map sets ("" = not setting)
	std::string TeleSpotKey(const std::string &Zone) const;
	void LoadTeleSpots();
	void SaveTeleSpots();
	bool ZoneBox(const std::string &Zone, EditorProtocol::SEditArea &Box) const;
	vec2 ZoneTeleSpot(const std::string &Zone, bool *pOwn = nullptr);
	void TeleportTo(vec2 World, const char *pPlayerName);
	void GlideToWorld(vec2 World);
	bool DoTeleSpotInput(vec2 MouseWorld);
	void RenderTeleSpots(const CScreenRect &GroupRect);
	bool IsMovingArea() const { return m_MovingArea || m_ResizingArea; }
	// TexStudio: several co-create servers at once, one connection object per server, each with its own map tab.
	// Index 0 is the editor's first one (old file names); the others use editor_collab/<name>_<index>.map
	void SetIndex(int Index);
	int Index() const { return m_Index; }
	bool IsIdle() const { return m_State == EState::OFFLINE; }
	const CEditorMap *CollabMap() const { return m_pCollabMap; }
	const char *ConnectedAddress() const { return m_aConnectedAddress; }
	// TexStudio: the password that joined this co-create server is also its game
	// server's password (not rcon/admin): connecting to that game server uses it
	// without asking again. True when pAddress is this server's game server.
	bool GamePasswordFor(const char *pAddress, char *pPassword, int PasswordSize) const;
	// join a server: in this connection when it is free, else in a new one (a new map tab, this one stays)
	void JoinNew(const char *pAddress);
	struct SShadowJob; // TexStudio: background shadow builder (defined in collab.cpp)
	struct SLayerShadow
	{
		std::vector<uint8_t> m_vData;
		std::vector<uint8_t> m_vExtra;
		// TexStudio: which layer this is (to find it again after layers moved), its kind and size
		const void *m_pLayer = nullptr;
		int m_Type = -1;
		bool m_Special = false; // game, front, tele, speedup, switch, tune
		int m_Width = 0, m_Height = 0;
	};

private:
	enum class EState
	{
		OFFLINE,
		HOST_WAITING, // TexStudio: creating a server in the background (ports of the stopped one freeing up)
		HOST_SAVING,
		CONNECTING,
		AUTHENTICATING,
		ONLINE,
	};

	enum class EUpload
	{
		NONE,
		SAVING,
		WAITING,
	};

	struct SConnectJob;

	struct SPeer
	{
		int m_Id;
		std::string m_Name;
		std::string m_Skin;
		bool m_CustomColors;
		unsigned m_ColorBody;
		unsigned m_ColorFeet;
		int m_Flags;
		std::set<std::string> m_Groups;
		std::vector<EditorProtocol::SEditArea> m_vAreas;
		float m_AreasSentTime = 0.0f; // TexStudio: when we last sent this person's areas
	};

	struct SBannedMapper
	{
		uint32_t m_Id;
		std::string m_Name;
	};

	struct SRemoteCursor
	{
		bool m_Active = false;
		vec2 m_Position = vec2(0.0f, 0.0f);
		vec2 m_Target = vec2(0.0f, 0.0f);
		int m_Type = 0;
		bool m_Away = false; // TexStudio: zzz over the tee
	};

	struct SServerEntry
	{
		std::string m_Address;
		std::string m_Name;
		bool m_Locked;
		int m_Players;
		int m_MaxPlayers;
		float m_LastSeen;
		char m_ButtonId;
		uint32_t m_RoomId = 0; // TexStudio: 0 = old server without an id
		int m_Rank = 0; // how good m_Address is (internet > home network > this computer > relay)
		float m_AddressSeen = 0.0f; // when m_Address last answered
	};

	EState m_State = EState::OFFLINE;
	int m_Index = 0;
	char m_aHostMap[64] = "editor_collab/host.map";
	char m_aHostConfig[64] = "editor_collab/host.cfg";
	char m_aReceivedMap[64] = "editor_collab/received.map";
	char m_aUploadMap[64] = "editor_collab/upload.map";
	char m_aSaveMap[64] = "editor_collab/save.map";
	NETSOCKET m_Socket = nullptr;
	std::shared_ptr<SConnectJob> m_pConnectJob;
	std::vector<uint8_t> m_vReceive;
	std::vector<uint8_t> m_vSend;
	size_t m_SendOffset = 0;
	char m_aError[256] = "";
	char m_aNotice[256] = "";
	float m_NoticeTime = -100.0f;

	int m_OwnId = -1;
	int m_OwnFlags = 0;
	std::set<std::string> m_OwnGroups;
	std::vector<EditorProtocol::SEditArea> m_vOwnAreas;
	// TexStudio: auto zones (server settings) and every zone of this map (m_Group = the person's name)
	EditorProtocol::SZoneSettings m_Zone;
	std::vector<EditorProtocol::SEditArea> m_vAllZones;
	int m_GrowAmount = 100;
	float m_LastRoomCheck = 0.0f;
	char m_ZoneOnButtonId;
	char m_AnyTeleButtonId;
	std::array<char, 8> m_aZoneButtonIds;
	std::array<char, 6> m_aGrowButtonIds;
	char m_ZoneAllCheckboxId;
	void SendZoneSettings(const EditorProtocol::SZoneSettings &Zone);
	void SendGrowZone(const std::string &Person, int Side);
	void HandleZoneMoves(EditorProtocol::CEditorUnpacker &Unpacker);
	// TexStudio: blocks (tiles + extra data of all parallax-100 tile layers, quads and sounds by their middle) moved from
	// one rectangle to a new top left; all are read first, then the old places cleared, then written
	struct SBlockMove
	{
		int m_X0, m_Y0, m_X1, m_Y1, m_NewX, m_NewY;
	};
	void MoveBlocks(const std::vector<SBlockMove> &vMoves);
	// TexStudio: dragging an area by its move button (hosts and admins): only an outline until the button is let go
	bool m_MovingArea = false;
	std::string m_MoveAreaPerson;
	EditorProtocol::SEditArea m_MoveArea{"", 0, 0, 0, 0};
	vec2 m_MoveStartWorld = vec2(0, 0);
	ivec2 m_MoveDelta = ivec2(0, 0);
	ivec2 SnapAreaMove(ivec2 Delta) const;
	void ApplyAreaMove();
	bool AreaMoveBlocked(char *pReason, int ReasonSize) const;
	// TexStudio: dragging an area's edges (1 left, 2 right, 4 top, 8 bottom) to resize it (hosts and admins)
	bool m_ResizingArea = false;
	int m_ResizeEdges = 0;
	std::string m_ResizePerson;
	EditorProtocol::SEditArea m_ResizeArea, m_ResizeNew;
	float m_AreaPixel = 0.0f; // world units per screen pixel when the areas were drawn
public:
	char m_aAreaHint[256] = ""; // TexStudio: the area / edge under the mouse, shown in the status bar this frame
private:
	void UpdateAreaResize(vec2 MouseWorld);
	bool AreaResizeBlocked(char *pReason, int ReasonSize) const;
	void ApplyAreaResize();
	void HandleZoneView(EditorProtocol::CEditorUnpacker &Unpacker);
	// TexStudio: blocks of the game group's layers (and groups moving with it) inside this box (tiles)
	bool HasBlocksIn(int X0, int Y0, int X1, int Y1) const;
	void AddZone(const SPeer &Peer);
	// TexStudio: the areas of a person (here: the list of people, away / EVERYONE_NAME: the zones of this map, in the game
	// group), sent by id when they are here, else by name
	std::vector<EditorProtocol::SEditArea> AreasOf(const std::string &Person) const;
	void SendAreasByName(const std::string &Person, const std::vector<EditorProtocol::SEditArea> &vAreas);
	void AddZoneFor(const std::string &Person);
	void ShrinkZone(const std::string &Person, int Side);
	bool CellInPublicAreas(int x, int y) const;
	// TexStudio: the camera glides after a zone that moved by Delta tiles and is now the box Now
	void FollowZone(ivec2 Delta, const EditorProtocol::SEditArea &Now);
	void UpdateCameraGlide();
	bool m_Gliding = false;
	vec2 m_GlideFrom = vec2(0.0f, 0.0f), m_GlideTo = vec2(0.0f, 0.0f);
	float m_GlideStart = 0.0f;
	// TexStudio: number boxes of the zone settings (width, height, start x, start y) and the grow amount; -/+ held down repeat
	std::array<CLineInputNumber, 5> m_aZoneInputs;
	std::array<int, 5> m_aZoneShown = {-1, -1, -1, -1, -1};
	const void *m_pHeldStep = nullptr;
	float m_HeldSince = 0.0f, m_HeldNext = 0.0f;
	// a -/+ button: true when it steps now (click, or repeating while held)
	bool StepButton(const void *pId, const char *pText, const CUIRect *pRect, const char *pTooltip);
	// the host makes the game group's layers big enough for all zones
	void MakeRoomForZones();
	bool MakesRoom() const;
	// TexStudio: delete buttons on the areas (hosts and admins), screen places from the last drawing
	struct SAreaDeleteButton
	{
		int m_Kind = 0; // 0 delete, 1 grow menu, 2 tele warning fine, 3 delete the person's teles, 4 move
		CUIRect m_Rect;
		std::string m_Person;
		EditorProtocol::SEditArea m_Area;
	};
	std::vector<SAreaDeleteButton> m_vAreaDeleteButtons;
	std::string m_DeleteAreaPerson;
	EditorProtocol::SEditArea m_DeleteArea{"", 0, 0, 0, 0};
	float m_DeleteAreaClick = -100.0f;
	// TexStudio: the grow menu opened on an area (hosts and admins), for this person
	std::string m_GrowMenuPerson;
	CUIRect m_GrowMenuRect;
	bool m_GrowMenuPress = false;
	// TexStudio: tele numbers used in each person's zone (hosts and admins: warning over ed_cocreate_tele_warn)
	std::map<std::string, int> m_TeleCounts;
	std::map<std::string, int> m_TeleOk; // "Fine" pressed at this count
	float m_LastTeleCount = -100.0f;
	void CountZoneTeles();
	void DeleteZoneTeles(const std::string &Person);
	SPopupMenuId m_PopupAreaGrowId;
	std::array<char, 6> m_aAreaGrowButtonIds;
	std::array<char, 4> m_aAreaShrinkButtonIds;
	char m_EveryoneAreaButtonId;
	static CUi::EPopupMenuFunctionResult PopupAreaGrow(void *pContext, CUIRect View, bool Active);
	// TexStudio: the camera goes to your own zone (button, and once after joining)
	void GoToOwnZone();
	void GlideToAreas(const std::vector<EditorProtocol::SEditArea> &vAreas);
	// TexStudio: Players window tabs (admins): 0 = People, 1 = Server settings
	int m_PlayersTab = 0;
	std::array<char, 2> m_aPlayersTabIds;
	char m_EveryoneLayersButtonId;
	char m_EveryoneSpawnsButtonId;
	char m_EveryoneGoButtonId;
	char m_PersonGoButtonId;
	char m_MoveContentsButtonId;
	std::array<char, 4> m_aShrinkButtonIds;
	bool m_ZoneCameraDone = false;
	bool m_HadSavedView = false; // your saved view of this server was loaded on joining
	bool ResizeGameGroup(int Width, int Height);
	// TexStudio: picking edit areas for this peer (-1 = not picking) in this group
	int m_PickAreaPeer = -1;
	int m_PickAreaGroup = -1;
	bool m_PickDragging = false;
	ivec2 m_PickStart = ivec2(0, 0);
	char m_AddAreaButtonId;
	char m_AddZoneButtonId; // TexStudio: gives the person the next free zone place (one more area)
	char m_ClearAreasButtonId;
	std::array<char, EditorProtocol::MAX_AREAS> m_aAreaButtonIds;
	char m_aServerName[EditorProtocol::NAME_LENGTH] = "";
	char m_aConnectingAddress[128] = "";
	char m_aServerMapName[IO_MAX_PATH_LENGTH] = "";
	char m_aOwnerToken[33] = "";
	bool m_ReplaceSelectedMap = false;
	std::vector<SPeer> m_vPeers;
	std::vector<std::string> m_vServerGroups;
	std::vector<std::pair<int, int>> m_vSentGameLayers; // TexStudio: game layers last told to the server
	std::vector<SBannedMapper> m_vBans;
	std::array<SRemoteCursor, EditorProtocol::MAX_EDITOR_CLIENTS> m_aCursors;
	vec2 m_LastSentCursor = vec2(0.0f, 0.0f);
	// TexStudio: away state sent with the cursor
	bool m_SentAway = false;
	float m_LastActivity = 0.0f;
	vec2 m_LastMouse = vec2(0.0f, 0.0f);
	uint64_t m_LastKeysHash = 0;

public:
	bool m_Background = false; // the editor isn't shown (playing): set around the background update

private:
	float m_LastCursorTime = 0.0f;
	bool m_ForceCursorSend = false;

	CEditorMap *m_pCollabMap = nullptr;
	std::vector<std::vector<SLayerShadow>> m_vvShadow;
	uint64_t m_ShadowFingerprint = 0;
	// TexStudio: creating a co-create server runs in the background: the editor stays usable on the open
	// map, and when the server answers, that same map becomes the co-create map in place (no reload).
	// The shadow copy (what the server has) is built from the snapshot on a background thread, so edits
	// made while the server was creating are diffed and sent once it is ready.
	CEditorMap *m_pHostAdoptMap = nullptr; // the map tab the server is created for
	char m_aHostAdoptFilename[IO_MAX_PATH_LENGTH] = "";
	uint64_t m_HostAdoptFingerprint = 0; // structural fingerprint when creation started
	int m_HostWaitPort = 0; // ports waited for in HOST_WAITING
	float m_HostWaitDeadline = 0.0f;
	std::shared_ptr<SShadowJob> m_pShadowJob;
	bool m_ShadowBuilding = false; // shadow not ready yet: local diff and incoming map frames wait
	uint32_t m_Epoch = 0;
	uint32_t m_Seq = 0;
	float m_LastDiffTime = 0.0f;
	float m_LastDiffModified = -1.0f; // TexStudio: the map's last change time at the last compare
	float m_LastFullDiff = 0.0f;
	bool m_TestDrawing = false;
	bool m_TestOpenPlayers = false; // test: ed_cocreate_grow "players" opens the Players window
	float m_LastResyncSent = -100.0f; // TexStudio: resyncs back off when they keep coming
	float m_ResyncWait = 2.0f;
	float m_TeleCountModified = -1.0f;
	size_t m_TeleCountZones = 0;
	float m_LastResyncTime = -100.0f;
	float m_LastDeniedTime = -100.0f;

	EUpload m_Upload = EUpload::NONE;
	uint32_t m_UploadEpoch = 0;
	uint32_t m_UploadSeq = 0;
	bool m_SavePending = false;
	bool m_AutosavePending = false;
	float m_LastAutosave = 0.0f;
	void UpdateAutosave();
	bool m_LoadingMap = false;
	int m_LoadsInFlight = 0;
	bool m_ServerMapChanged = false;
	CEditorMap *m_pPreviousCollabMap = nullptr;

	char m_aConnectedAddress[128] = "";
	char m_aGameServer[128] = "";
	char m_aGameRconPassword[33] = "";
	bool m_GameRconTried = false;
	char m_aLastSaved[160] = "";
	int m_GameRconTries = 0; // TexStudio: rcon logins tried on this game server (a failed one is tried again, 3 times)
	float m_GameRconTryTime = 0.0f;
	bool m_GameRconDone = false; // the "logged in" notice was shown
	bool m_GameConnectTried = false;
	// TexStudio: auto-connect to the game server ONLY for a co-create server you just
	// created yourself (LaunchServer), or when you explicitly click the plug button.
	// Joining an existing co-create server, a new session, or leaving a game server
	// never auto-connects (leaving stays disconnected).
	bool m_GameAutoConnectAllowed = false;
	bool m_WasGameOnline = false; // leaving the game server cancels any pending auto-connect
	bool m_GameConnecting = false;
	float m_GameConnectDeadline = 0.0f; // TexStudio: keep retrying the game server until this time (it may still be starting)
	float m_GameConnectNextTry = 0.0f;
	int m_GameConnectTries = 0;
	bool m_PasswordPromptGame = false;
	bool m_StoppedOwnServer = false; // TexStudio: the host left its own server, its ports free up soon
	// TexStudio: "New server for this map" leaves the old own server running; its owner token is kept (by port) to come back
	bool m_HostKeepOld = false;
	bool m_LeaveRunning = false;
	struct SOwnServer
	{
		int m_Port;
		std::string m_Token;
		std::string m_Password;
		std::string m_GameRcon;
		const CEditorMap *m_pMap; // the map tab it was started with
		std::string m_MapFile;
	};
	std::vector<SOwnServer> m_vOwnServers;
	int m_OwnServerPort = 0; // the own server we are connected to (0 = none)
	char m_BackButtonId;
	void ReturnToOwnServer(const SOwnServer &Server);
	const SOwnServer *OwnServerOfMap(const CEditorMap *pMap) const;
	char m_NewServerButtonId;
	// TexStudio: the game server changed its map (sv_map in the game): save ours, then open that one on the server
	char m_aGameMapPending[IO_MAX_PATH_LENGTH] = "";
	bool m_FollowLoad = false;
	char m_PasswordCancelId = 0;
	bool m_ReloadPending = false;
	bool m_ReloadAuthTried = false;
	float m_ReloadTime = 0.0f;

	NETSOCKET m_DiscoverySocket = nullptr;
	float m_LastDiscoveryTime = -100.0f;
	std::vector<std::unique_ptr<SServerEntry>> m_vpServers;
	// TexStudio: online room list (scripts/cocreate_list_server.py, UDP): rooms it lists
	std::vector<std::string> m_vOnlineAddresses;
	std::vector<std::string> m_vRelayAddresses; // TexStudio: the online addresses that came from a list server (relay ports)
	float m_LastListRequest = -100.0f;
	float m_LastBrowserRefresh = -1000.0f;
	// TexStudio: in the editor while playing on a co-create game server: ask to join its co-create server (port - 200)
	NETSOCKET m_OfferSocket = nullptr;
	char m_aOfferAsked[NETADDR_MAXSTRSIZE] = "";
	char m_aOfferAddress[NETADDR_MAXSTRSIZE] = "";
	int m_OfferTries = 0; // -1 = done for this game server
	float m_OfferSendTime = -100.0f;
	bool m_OfferShown = false;
	CUi::SConfirmPopupContext m_OfferConfirm;
	// TexStudio: before the first own server starts on Windows: one question to add Windows Firewall allow rules
	int m_FirewallStage = 0; // 0 check, 1 question shown, 2 adding (admin), 3 done
	void *m_pFirewallProcess = nullptr;
	float m_FirewallStart = 0.0f;
	CUi::SConfirmPopupContext m_FirewallConfirm;
	bool FirewallReady();
	// TexStudio: Launch while this TexStudio's local server runs: "close it first?" (Yes = close it and move the game
	// to the new game server, Cancel = keep it, the new game server opens in a new game window)
	int m_LocalStage = 0; // 0 nothing asked, 1 question shown, 2 answered (StartHosting goes on)
	CUi::SConfirmPopupContext m_LocalConfirm;
	bool m_GameNewSession = false; // the co-create game server opens in a new game window when it is up
	void UpdateLocalServerQuestion();
	void AnswerLocalServerQuestion(bool Close);

	CLineInputBuffered<128> m_AddressInput;
	CLineInputBuffered<EditorProtocol::PASSWORD_LENGTH> m_PasswordInput;
	CLineInputBuffered<EditorProtocol::NAME_LENGTH> m_HostNameInput;
	CLineInputBuffered<6> m_HostPortInput;
	CLineInputBuffered<128> m_HostGameInput;
	CLineInputBuffered<EditorProtocol::PASSWORD_LENGTH> m_GamePasswordInput;
	CLineInputBuffered<EditorProtocol::PASSWORD_LENGTH> m_HostPasswordInput;
	CLineInputBuffered<EditorProtocol::PASSWORD_LENGTH> m_AdminInput; // TexStudio: admin password to log in (ed_cocreate_admin_login)
	CLineInputBuffered<EditorProtocol::PASSWORD_LENGTH> m_HostAdminInput; // TexStudio: admin password of servers you launch
	uint8_t m_aSalt[EditorProtocol::SALT_SIZE] = {}; // TexStudio: the server's salt (admin login answer)
	void SendAdminLogin(const char *pPassword, bool Automatic);
	// TexStudio: tune_zone lines of people who aren't admins (OP_SETTINGS), see SZoneSettings::m_TuneMode
	std::vector<std::string> m_vShadowSettings;
	std::map<int, std::string> m_TuneOwners;
	bool SendSettingsChanges();
	void ApplySettingsOp(EditorProtocol::CEditorUnpacker &Unpacker);
	char m_TuneModeButtonId;
	// TexStudio: passwords that worked, per server address (editor/cocreate_passwords.txt, this PC only): join passwords
	// are filled in by themselves, admin passwords log in by themselves; a wrong one is forgotten
	std::map<std::string, std::string> m_SavedJoin, m_SavedAdmin;
	bool m_PasswordsLoaded = false;
	std::string m_JoinPasswordSent, m_AdminPasswordSent;
	bool m_AdminLoginPending = false;
	bool m_OwnRosterSeen = false; // a roster with us came since joining (an admin from the start isn't a login that worked)
	void LoadPasswords();
	void SavePasswords();
	std::string SavedPassword(bool Admin, const char *pAddress);
	void ForgetPassword(bool Admin, const char *pAddress);
	bool IsFavorite(const std::string &Address) const;
	void ToggleFavorite(const std::string &Address);
	CLineInputBuffered<64> m_ServerFilterInput;
	std::array<char, 128> m_aFavStarIds;
	char m_AdminLoginButtonId;
	void SendAdminLogout();
	// TexStudio: saves send only the changed data blocks of the map file; the base is the last file saved
	// by us or the last snapshot. Their hashes are cached so saving does not hash the whole base again.
	std::vector<uint8_t> m_vSaveBase, m_vSnapBase, m_vSaveSent;
	SHA256_DIGEST m_SaveBaseHash = {}, m_SnapBaseHash = {}, m_SaveSentHash = {};
	bool m_SaveSentAuto = false;
	bool BuildSaveDelta(const std::vector<uint8_t> &vNew, bool Auto, EditorProtocol::CEditorPacker &Packer) const;
	std::shared_ptr<void> m_pSavePackJob; // TexStudio: background save packing (collab.cpp)
	bool BuildSaveBlocks(const std::vector<uint8_t> &vNew, bool Auto, EditorProtocol::CEditorPacker &Packer);
	void SetSnapBase(const uint8_t *pData, size_t Size);
	char m_aHostPassword[EditorProtocol::PASSWORD_LENGTH] = "";
	int m_HostPort = EditorProtocol::DEFAULT_PORT;
	char m_aHostGame[128] = ""; // TexStudio: game server of this launch (port moved up when the set one is busy)
	bool m_InputsInitialized = false;

	CScrollRegion m_ServersScrollRegion;
	CScrollRegion m_GroupsScrollRegion;
	CScrollRegion m_PeersScrollRegion;
	char m_FreeZonesButtonId;
	float m_FreeZonesClick = -100.0f;
	int m_SelectedPeerId = -1;
	std::array<char, EditorProtocol::MAX_EDITOR_CLIENTS> m_aPeerButtonIds;
	std::array<char, EditorProtocol::MAX_GROUPS> m_aGroupButtonIds;
	char m_ServersButtonId;
	char m_PlayersButtonId;
	char m_ConnectButtonId;
	char m_CreateButtonId;
	char m_LaunchButtonId;
	char m_SaveCheckboxId;
	char m_AutoReloadCheckboxId;
	char m_AutoconnectButtonId;
	char m_AdminCheckboxId;
	char m_AreaGroupsCheckboxId;
	char m_StopButtonId;
	char m_KickButtonId;
	char m_BanButtonId;
	std::array<char, 5> m_aUnbanButtonIds;

	SPopupMenuId m_PopupServersId;
	SPopupMenuId m_PopupCreateId;
	SPopupMenuId m_PopupPlayersId;
	SPopupMenuId m_PopupPasswordId;

	static CUi::EPopupMenuFunctionResult PopupServers(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupCreate(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupPlayers(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupPassword(void *pContext, CUIRect View, bool Active);

	bool IsCollabMapOpen() const;
	const SPeer *FindPeer(int Id) const;
	void SetNotice(const char *pText);
	void InitInputs();

	void StartConnect(const char *pAddress, int Retries, bool ReplaceSelectedMap);
	void StartHosting();
	void ContinueHosting(int Port); // TexStudio: port picking + host map save (after any background port wait)
	void LaunchServer();
	void Disconnect(const char *pError = nullptr);
	void RememberServer(const char *pAddress);

	void UpdateDiscovery();
	void UpdateGameServerOffer();
	void FollowGameMap();
	void AddDiscoveredServer(const char *pAddress, const char *pName, bool Locked, int Players, int MaxPlayers, uint32_t RoomId = 0, const NETADDR *pFrom = nullptr);
	void ListServerAddresses(std::vector<NETADDR> &vOut) const;
	void HandleListAnswer(const unsigned char *pData, int Size, NETSOCKET Socket, const NETADDR &From);
	bool IsOnlineAddress(const std::string &Address) const;

	void PumpConnection();
	void QueueFrame(const EditorProtocol::CFrame &pFrame);
	void HandleFrame(int Type, const uint8_t *pPayload, size_t Size);
	void HandleChallenge(EditorProtocol::CEditorUnpacker &Unpacker);
	void HandleRoster(EditorProtocol::CEditorUnpacker &Unpacker);
	void HandleSnapshotResult(EditorProtocol::CEditorUnpacker &Unpacker);
	void SendGroupsIfNeeded();
	void SendPermissions(const SPeer &Peer, int Flags, const std::set<std::string> &Groups);
	void SendKick(const SPeer &Peer, bool Ban);
	void SendAreas(const SPeer &Peer, const std::vector<EditorProtocol::SEditArea> &vAreas);
	bool CellInOwnAreas(int Group, int x, int y) const;
	bool AreasOnly() const;
	int GameGroupIndex() const;
	std::vector<std::pair<int, int>> GameLayers() const;
	void RenderAreas();
	void CancelMapLoad();
	void RequestResync();
	// TexStudio: the map in your editor looks emptied (much less than the server sent): nothing is sent, the whole
	// map comes from the server again. pWhat = what was stopped (for the log / notice)
	bool MapLooksEmptied(const char *pWhat);
	// TexStudio: group/layer order + settings, envelopes, new/deleted plain layers sent as OP_STRUCT (others don't reload)
	uint64_t MediaFingerprint() const;
	bool SendStructureChanges();
	void ApplyStructOp(EditorProtocol::CEditorUnpacker &Unpacker);
	void ShadowInfo(SLayerShadow &Shadow, const CLayer *pLayer) const;
	std::vector<const void *> m_vShadowGroups;
	// own structure changes not back from the server yet: changes that come before them are in the old places (old -> new)
	std::deque<std::map<std::pair<int, int>, std::pair<int, int>>> m_vPendingStruct;
	bool m_AwaitingMap = false; // the whole map was asked for: changes until it comes are ignored
	uint64_t m_ShadowMediaFingerprint = 0;
	void RefetchWholeMap(const char *pWhy);
	int64_t m_InstalledContent = -1; // blocks + quads of the map as it came from the server
	int m_InstalledLayers = 0;

	bool InstallMap(const uint8_t *pData, size_t Size);
	// TexStudio: a snapshot that only changed tile data of the open map is applied to it in place
	// (unchanged layers/images/textures stay); false = the caller loads the whole map as before
	bool TryApplyChangedBlocks(const uint8_t *pData, size_t Size);
	void HandleSnapshotBytes(uint32_t Epoch, uint32_t Seq, const uint8_t *pData, size_t Size);
	// TexStudio: the server we just created sent back the map we saved for it: keep editing the open
	// map in place instead of reloading it; false = not our creation / map tab gone, load as before
	bool TryAdoptHostMap(const uint8_t *pData, size_t Size);
	void UpdateShadowJob(); // TexStudio: install the background-built shadow when it is done
	void BuildShadow();
	uint64_t Fingerprint() const;
	uint64_t FingerprintOf(const CEditorMap *pMap) const;
	std::vector<std::string> GroupKeys() const;
	bool CanEditGroup(int Group) const;
	void FlushLocalChanges();
	void DiffLayers(bool Fast = false);
	void ApplyOperation(EditorProtocol::CEditorUnpacker &Unpacker);
	void BeginUpload();
	void UpdateUpload();
	void UpdateSave();
	void SendCursor();
	void OpenPasswordPrompt(bool GameServer, float x, float y);
	void GameServerAddress(char *pAddress, int AddressSize) const;
	void ConnectGameServer(const char *pPassword);
	void UpdateGameServer();
};

#endif
