#include "collab.h"

#include "editor.h"

#include <base/time.h>
#include <base/fs.h>
#include <base/io.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/secure.h>
#include <base/str.h>

#include <engine/font_icons.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <engine/textrender.h>

#include <game/client/animstate.h>
#include <game/client/gameclient.h>
#include <game/editor/mapitems/image.h>
#include <game/editor/mapitems/layer_quads.h>
#include <game/editor/mapitems/layer_sounds.h>
#include <game/editor/mapitems/layer_speedup.h>
#include <game/editor/mapitems/layer_switch.h>
#include <game/editor/mapitems/layer_tele.h>
#include <game/editor/mapitems/layer_tune.h>
#include <game/editor/mapitems/sound.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <cstdlib>
#include <thread>

#include <zlib.h> // TexStudio: decompressing changed tile blocks of a snapshot

#include "texstudio_firewall.h"

#include <cstdarg>
#include <cstdio>

// TexStudio: co-create log, cocreate_log.txt next to texstudio.exe (joins, leaves, maps that came, saves, game server)
static void CollabLog(const char *pFormat, ...)
{
	char aText[768];
	va_list Args;
	va_start(Args, pFormat);
	std::vsnprintf(aText, sizeof(aText), pFormat, Args);
	va_end(Args);
	log_info("collab", "%s", aText);
	TexStudioExeLog("cocreate_log.txt", aText);
}

// TexStudio: blocks in all tile layers + quads of a map (to see an emptied map)
static int64_t CountMapContent(const CEditorMap *pMap, int *pNumLayers = nullptr)
{
	int64_t Count = 0;
	int Layers = 0;
	if(pMap != nullptr)
		for(const auto &pGroup : pMap->m_vpGroups)
			for(const auto &pLayer : pGroup->m_vpLayers)
			{
				Layers++;
				if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer.get()))
				{
					const int Num = pTiles->m_Width * pTiles->m_Height;
					for(int i = 0; i < Num; i++)
						if(pTiles->m_pTiles[i].m_Index != 0)
							Count++;
				}
				else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(pLayer.get()))
					Count += (int64_t)pQuads->m_vQuads.size();
			}
	if(pNumLayers != nullptr)
		*pNumLayers = Layers;
	return Count;
}

using namespace EditorProtocol;

static constexpr const char *const COLLAB_FOLDER = "editor_collab";
static constexpr const char *const COLLAB_PROFILES = "editor_collab/profiles.cfg";
#if defined(CONF_FAMILY_WINDOWS)
static constexpr const char *const EDITOR_SERVER_BINARY = "DDNet-EditorServer.exe";
static constexpr const char *const GAME_SERVER_BINARY = "DDNet-Server.exe";
#else
static constexpr const char *const EDITOR_SERVER_BINARY = "DDNet-EditorServer";
static constexpr const char *const GAME_SERVER_BINARY = "DDNet-Server";
#endif

static constexpr float DIFF_INTERVAL = 0.1f;
static constexpr float CURSOR_INTERVAL = 0.05f;
static constexpr int CURSOR_AWAY_FLAG = 0x80; // TexStudio: in the cursor type byte: the person is away (zzz)
static constexpr float DISCOVERY_INTERVAL = 3.0f;
static constexpr float DISCOVERY_TIMEOUT = 10.0f;
static constexpr float RESYNC_INTERVAL = 2.0f;
static constexpr float NOTICE_DURATION = 4.0f;
static constexpr size_t MAX_CELLS_PER_OPERATION = 200000;
static constexpr int CONNECT_RETRIES_HOST = 20;

static const ColorRGBA CURSOR_COLORS[] = {
	ColorRGBA(1.0f, 0.45f, 0.45f, 1.0f),
	ColorRGBA(0.45f, 0.75f, 1.0f, 1.0f),
	ColorRGBA(0.5f, 1.0f, 0.5f, 1.0f),
	ColorRGBA(1.0f, 0.85f, 0.35f, 1.0f),
	ColorRGBA(0.9f, 0.55f, 1.0f, 1.0f),
	ColorRGBA(0.4f, 1.0f, 0.9f, 1.0f),
	ColorRGBA(1.0f, 0.65f, 0.3f, 1.0f),
	ColorRGBA(1.0f, 0.6f, 0.85f, 1.0f),
};

struct CEditorCollab::SConnectJob
{
	std::string m_Address;
	int m_Retries = 0;
	std::atomic<bool> m_Done = false;
	std::atomic<bool> m_Cancelled = false;
	NETSOCKET m_Socket = nullptr;
	std::string m_Error;
};

static bool ParseAddress(const char *pAddress, NETADDR *pOut)
{
	if(net_addr_from_str(pOut, pAddress) == 0)
	{
		if(pOut->port == 0)
			pOut->port = DEFAULT_PORT;
		return true;
	}

	std::string Host = pAddress;
	int Port = DEFAULT_PORT;
	const size_t Colon = Host.rfind(':');
	if(Colon != std::string::npos)
	{
		Port = str_toint(Host.c_str() + Colon + 1);
		Host.resize(Colon);
	}
	if(Host.empty() || Port <= 0 || Port > 65535 || net_host_lookup(Host.c_str(), pOut, NETTYPE_IPV4 | NETTYPE_IPV6) != 0)
		return false;
	pOut->port = Port;
	return true;
}

// TexStudio: online room list (scripts/cocreate_list_server.py)
static constexpr const char *const LIST_MAGIC_OUT = "DDEDITL1";
static constexpr const char *const LIST_MAGIC_IN = "DDEDITL2";
static constexpr int LIST_REQUEST = 3;
static constexpr int LIST_RESULT = 4;
static constexpr int LIST_REQUEST_SIZE = 256; // padded, so the list server's answers are never bigger
static constexpr float LIST_REQUEST_INTERVAL = 10.0f;
static constexpr float BROWSER_REFRESH_INTERVAL = 120.0f; // TexStudio: DDNet's internet list is fetched again at most this often
static constexpr int GAME_PORT_OFFSET = 200; // TexStudio: a co-create server's game server is always on its port + 200

// Asks the list server for one page of rooms.
static void SendListPacket(NETSOCKET Socket, const NETADDR &Addr, int Kind, int Page)
{
	unsigned char aData[LIST_REQUEST_SIZE] = {};
	mem_copy(aData, LIST_MAGIC_OUT, DISCOVERY_MAGIC_SIZE);
	aData[DISCOVERY_MAGIC_SIZE] = Kind;
	aData[DISCOVERY_MAGIC_SIZE + 1] = Page;
	net_udp_send(Socket, &Addr, aData, LIST_REQUEST_SIZE);
}

// Name resolution and connecting block, they must not freeze the editor.
template<typename TJob>
static void RunConnectJob(const std::shared_ptr<TJob> &pJob)
{
	NETADDR Addr;
	if(!ParseAddress(pJob->m_Address.c_str(), &Addr))
	{
		pJob->m_Error = "Could not find this address.";
		pJob->m_Done = true;
		return;
	}

	NETSOCKET Socket = nullptr;
	for(int Try = 0; Try <= pJob->m_Retries && !pJob->m_Cancelled; Try++)
	{
		if(Try > 0)
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
		NETADDR BindAddr;
		mem_zero(&BindAddr, sizeof(BindAddr));
		BindAddr.type = Addr.type & (NETTYPE_IPV4 | NETTYPE_IPV6);
		Socket = net_tcp_create(BindAddr);
		if(Socket == nullptr)
			continue;
		if(net_tcp_connect(Socket, &Addr) == 0)
			break;
		net_tcp_close(Socket);
		Socket = nullptr;
	}

	if(Socket != nullptr && pJob->m_Cancelled)
	{
		net_tcp_close(Socket);
		Socket = nullptr;
	}
	if(Socket == nullptr)
		pJob->m_Error = "Could not connect to this server.";
	pJob->m_Socket = Socket;
	pJob->m_Done = true;
}

// TexStudio: creating a co-create server in the background. The open map stays the editor map; this job
// builds the shadow copy (what the server has) from the snapshot bytes on background threads, so the
// editor never freezes on a reload and edits made while the server was creating can be diffed and sent.
struct CEditorCollab::SShadowJob
{
	struct SLayerInfo
	{
		int m_Type = -1; // LAYERTYPE_*
		int m_Width = 0, m_Height = 0; // tile layers
		size_t m_ExtraSize = 0; // tele/speedup/switch/tune cell size, 0 = none
		int m_ExtraKind = 0; // 0 none, 1 tele, 2 speedup, 3 switch, 4 tune, 5 front
		int m_NumItems = 0; // quads / sound sources
	};
	std::vector<uint8_t> m_vSnapshot;
	std::vector<std::vector<SLayerInfo>> m_vvStructure; // the open map's structure at adopt time
	std::vector<std::vector<SLayerShadow>> m_vvShadow;
	std::vector<std::string> m_vSettings;
	std::atomic<bool> m_Done = false;
	bool m_Ok = false;
	bool m_Mismatch = false; // snapshot structure != open map (structural edits while creating)
};

static void RunShadowJob(const std::shared_ptr<CEditorCollab::SShadowJob> &pJob)
{
	using SLayerInfo = CEditorCollab::SShadowJob::SLayerInfo;
	const std::vector<uint8_t> &vData = pJob->m_vSnapshot;
	SDatafileLayout Layout;
	if(!ParseDatafileLayout(vData.data(), vData.size(), Layout))
	{
		pJob->m_Done = true;
		return;
	}
	const auto &&U32 = [&](size_t Offset) {
		return (uint32_t)vData[Offset] | ((uint32_t)vData[Offset + 1] << 8) | ((uint32_t)vData[Offset + 2] << 16) | ((uint32_t)vData[Offset + 3] << 24);
	};
	const size_t ItemsStart = Layout.m_PrefixSize - Layout.m_ItemSize;
	const auto &&ItemAt = [&](uint32_t TypeWanted, uint32_t Index, const uint8_t **ppItem, uint32_t *pItemSize) {
		for(uint32_t t = 0; t < Layout.m_NumItemTypes; t++)
		{
			const size_t TypeOffset = 36 + (size_t)t * 12;
			if(U32(TypeOffset) != TypeWanted)
				continue;
			const uint32_t Start = U32(TypeOffset + 4);
			const uint32_t Num = U32(TypeOffset + 8);
			if(Index >= Num)
				return false;
			const size_t ItemOffset = ItemsStart + U32(36 + (size_t)Layout.m_NumItemTypes * 12 + (size_t)(Start + Index) * 4);
			if(ItemOffset + 8 > Layout.m_PrefixSize)
				return false;
			*pItemSize = U32(ItemOffset + 4);
			if(ItemOffset + 8 + *pItemSize > Layout.m_PrefixSize)
				return false;
			*ppItem = vData.data() + ItemOffset + 8;
			return true;
		}
		return false;
	};
	const auto &&NumItemsOfType = [&](uint32_t TypeWanted) {
		for(uint32_t t = 0; t < Layout.m_NumItemTypes; t++)
			if(U32(36 + (size_t)t * 12) == TypeWanted)
				return U32(36 + (size_t)t * 12 + 8);
		return 0u;
	};
	// one data block, decompressed to exactly Expected bytes (empty block = zeros, like an empty layer)
	const auto &&ReadBlock = [&](int DataIndex, size_t Expected, std::vector<uint8_t> &vOut) {
		vOut.assign(Expected, 0);
		if(DataIndex < 0)
			return true;
		if(DataIndex >= (int)Layout.m_vBlocks.size())
			return false;
		const auto &[Offset, Len] = Layout.m_vBlocks[DataIndex];
		const size_t Uncompressed = Layout.m_Version == 4 ? Layout.m_vUncompressedSizes[DataIndex] : Len;
		if(Uncompressed == 0)
			return true;
		if(Uncompressed != Expected)
			return false;
		if(Layout.m_Version == 4)
		{
			unsigned long DestLen = Expected;
			return uncompress(vOut.data(), &DestLen, vData.data() + Offset, Len) == Z_OK && DestLen == Expected;
		}
		if(Len < Expected)
			return false;
		mem_copy(vOut.data(), vData.data() + Offset, Expected);
		return true;
	};

	// settings from the info item
	{
		const uint8_t *pItem = nullptr;
		uint32_t ItemSize = 0;
		if(ItemAt(MAPITEMTYPE_INFO, 0, &pItem, &ItemSize) && ItemSize >= sizeof(CMapItemInfoSettings))
		{
			CMapItemInfoSettings Info;
			mem_copy(&Info, pItem, sizeof(Info));
			if(Info.m_Settings >= 0 && Info.m_Settings < (int)Layout.m_vBlocks.size())
			{
				const size_t Size = Layout.m_Version == 4 ? Layout.m_vUncompressedSizes[Info.m_Settings] : Layout.m_vBlocks[Info.m_Settings].second;
				std::vector<uint8_t> vSettings;
				if(Size > 0 && ReadBlock(Info.m_Settings, Size, vSettings))
				{
					size_t At = 0;
					while(At < vSettings.size() && vSettings[At] != 0)
					{
						const char *pStr = reinterpret_cast<const char *>(vSettings.data() + At);
						const size_t Len = str_length(pStr);
						if(At + Len >= vSettings.size())
							break;
						pJob->m_vSettings.emplace_back(pStr, Len);
						At += Len + 1;
					}
				}
			}
		}
	}

	// layer items in save order = group/layer traversal order of the open map
	std::vector<std::pair<int, int>> vLayerOrder;
	for(size_t g = 0; g < pJob->m_vvStructure.size(); g++)
		for(size_t l = 0; l < pJob->m_vvStructure[g].size(); l++)
			vLayerOrder.emplace_back((int)g, (int)l);
	if(NumItemsOfType(MAPITEMTYPE_LAYER) != vLayerOrder.size())
	{
		pJob->m_Mismatch = true;
		pJob->m_Done = true;
		return;
	}
	pJob->m_vvShadow.resize(pJob->m_vvStructure.size());
	for(size_t g = 0; g < pJob->m_vvStructure.size(); g++)
		pJob->m_vvShadow[g].resize(pJob->m_vvStructure[g].size());

	std::atomic<bool> Failed = false;
	std::atomic<size_t> NextLayer = 0;
	const auto &&WorkLayer = [&](size_t LayerItem) {
		const auto &[Group, Layer] = vLayerOrder[LayerItem];
		const SLayerInfo &Info = pJob->m_vvStructure[Group][Layer];
		CEditorCollab::SLayerShadow &Shadow = pJob->m_vvShadow[Group][Layer];
		const uint8_t *pItem = nullptr;
		uint32_t ItemSize = 0;
		if(!ItemAt(MAPITEMTYPE_LAYER, LayerItem, &pItem, &ItemSize) || ItemSize < sizeof(CMapItemLayer))
			return false;
		CMapItemLayer Head;
		mem_copy(&Head, pItem, sizeof(Head));
		if(Head.m_Type != Info.m_Type)
		{
			pJob->m_Mismatch = true;
			return false;
		}
		if(Head.m_Type == LAYERTYPE_TILES)
		{
			if(ItemSize < sizeof(CMapItemLayerTilemap))
				return false;
			CMapItemLayerTilemap TileItem;
			mem_copy(&TileItem, pItem, sizeof(TileItem));
			if(TileItem.m_Width != Info.m_Width || TileItem.m_Height != Info.m_Height)
			{
				pJob->m_Mismatch = true;
				return false;
			}
			const size_t NumCells = (size_t)Info.m_Width * Info.m_Height;
			const int ExtraIndex = Info.m_ExtraKind == 1 ? TileItem.m_Tele : Info.m_ExtraKind == 2 ? TileItem.m_Speedup : Info.m_ExtraKind == 3 ? TileItem.m_Switch : Info.m_ExtraKind == 4 ? TileItem.m_Tune : Info.m_ExtraKind == 5 ? TileItem.m_Front : -1;
			if(Info.m_ExtraKind == 0)
				return ReadBlock(TileItem.m_Data, NumCells * sizeof(CTile), Shadow.m_vData);
			if(Info.m_ExtraKind == 5) // front: the tiles themselves are in the front block
				return ReadBlock(ExtraIndex, NumCells * sizeof(CTile), Shadow.m_vData);
			if(!ReadBlock(ExtraIndex, NumCells * Info.m_ExtraSize, Shadow.m_vExtra))
				return false;
			// the tile array of a tele/speedup/switch/tune layer is derived from the extra tiles on load
			Shadow.m_vData.assign(NumCells * sizeof(CTile), 0);
			CTile *pTiles = reinterpret_cast<CTile *>(Shadow.m_vData.data());
			for(size_t i = 0; i < NumCells; i++)
			{
				if(Info.m_ExtraKind == 1)
				{
					const CTeleTile &Tele = reinterpret_cast<const CTeleTile *>(Shadow.m_vExtra.data())[i];
					pTiles[i].m_Index = IsValidTeleTile(Tele.m_Type) ? Tele.m_Type : 0;
				}
				else if(Info.m_ExtraKind == 2)
				{
					const CSpeedupTile &Speedup = reinterpret_cast<const CSpeedupTile *>(Shadow.m_vExtra.data())[i];
					pTiles[i].m_Index = IsValidSpeedupTile(Speedup.m_Type) && Speedup.m_Force > 0 ? Speedup.m_Type : 0;
				}
				else if(Info.m_ExtraKind == 3)
				{
					const CSwitchTile &Switch = reinterpret_cast<const CSwitchTile *>(Shadow.m_vExtra.data())[i];
					if((Switch.m_Type > (ENTITY_CRAZY_SHOTGUN + ENTITY_OFFSET) && Switch.m_Type < (ENTITY_DRAGGER_WEAK + ENTITY_OFFSET)) || Switch.m_Type == (ENTITY_LASER_O_FAST + 1 + ENTITY_OFFSET))
						continue;
					if((Switch.m_Type >= (ENTITY_ARMOR_1 + ENTITY_OFFSET) && Switch.m_Type <= (ENTITY_DOOR + ENTITY_OFFSET)) || IsValidSwitchTile(Switch.m_Type))
					{
						pTiles[i].m_Index = Switch.m_Type;
						pTiles[i].m_Flags = Switch.m_Flags;
					}
				}
				else if(Info.m_ExtraKind == 4)
				{
					const CTuneTile &Tune = reinterpret_cast<const CTuneTile *>(Shadow.m_vExtra.data())[i];
					pTiles[i].m_Index = IsValidTuneTile(Tune.m_Type) ? Tune.m_Type : 0;
				}
			}
			return true;
		}
		if(Head.m_Type == LAYERTYPE_QUADS)
		{
			if(ItemSize < sizeof(CMapItemLayerQuads))
				return false;
			CMapItemLayerQuads QuadsItem;
			mem_copy(&QuadsItem, pItem, sizeof(QuadsItem));
			if(QuadsItem.m_NumQuads != Info.m_NumItems)
			{
				pJob->m_Mismatch = true;
				return false;
			}
			return ReadBlock(QuadsItem.m_Data, (size_t)Info.m_NumItems * sizeof(CQuad), Shadow.m_vData);
		}
		if(Head.m_Type == LAYERTYPE_SOUNDS)
		{
			if(ItemSize < sizeof(CMapItemLayerSounds))
				return false;
			CMapItemLayerSounds SoundsItem;
			mem_copy(&SoundsItem, pItem, sizeof(SoundsItem));
			if(SoundsItem.m_NumSources != Info.m_NumItems)
			{
				pJob->m_Mismatch = true;
				return false;
			}
			return ReadBlock(SoundsItem.m_Data, (size_t)Info.m_NumItems * sizeof(CSoundSource), Shadow.m_vData);
		}
		return true; // other layer kinds have no shadow data
	};
	const unsigned NumThreads = std::min<unsigned>(4, std::max(1u, std::thread::hardware_concurrency() / 2));
	std::vector<std::thread> vThreads;
	for(unsigned t = 0; t < NumThreads; t++)
		vThreads.emplace_back([&]() {
			for(size_t LayerItem = NextLayer++; LayerItem < vLayerOrder.size() && !Failed; LayerItem = NextLayer++)
				if(!WorkLayer(LayerItem))
					Failed = true;
		});
	for(std::thread &Thread : vThreads)
		Thread.join();
	pJob->m_Ok = !Failed;
	pJob->m_Done = true;
}

static void *LayerExtraData(CLayerTiles *pLayer, size_t *pCellSize)
{
	if(CLayerTele *pTele = dynamic_cast<CLayerTele *>(pLayer))
	{
		*pCellSize = sizeof(CTeleTile);
		return pTele->m_pTeleTile;
	}
	if(CLayerSpeedup *pSpeedup = dynamic_cast<CLayerSpeedup *>(pLayer))
	{
		*pCellSize = sizeof(CSpeedupTile);
		return pSpeedup->m_pSpeedupTile;
	}
	if(CLayerSwitch *pSwitch = dynamic_cast<CLayerSwitch *>(pLayer))
	{
		*pCellSize = sizeof(CSwitchTile);
		return pSwitch->m_pSwitchTile;
	}
	if(CLayerTune *pTune = dynamic_cast<CLayerTune *>(pLayer))
	{
		*pCellSize = sizeof(CTuneTile);
		return pTune->m_pTuneTile;
	}
	*pCellSize = 0;
	return nullptr;
}

class CFingerprint
{
public:
	uint64_t m_Hash = 0xcbf29ce484222325ull;

	void Add(const void *pData, size_t Size)
	{
		const uint8_t *pBytes = static_cast<const uint8_t *>(pData);
		for(size_t i = 0; i < Size; i++)
		{
			m_Hash ^= pBytes[i];
			m_Hash *= 0x100000001b3ull;
		}
	}
	void AddInt(int64_t Value) { Add(&Value, sizeof(Value)); }
	void AddStr(const char *pStr) { Add(pStr, str_length(pStr) + 1); }
};

CEditorCollab::~CEditorCollab()
{
	if(m_pConnectJob)
		m_pConnectJob->m_Cancelled = true;
	if(m_Socket != nullptr)
		net_tcp_close(m_Socket);
	if(m_DiscoverySocket != nullptr)
		net_udp_close(m_DiscoverySocket);
	if(m_OfferSocket != nullptr)
		net_udp_close(m_OfferSocket);
}

bool CEditorCollab::IsCollabMapOpen() const
{
	if(m_pCollabMap == nullptr)
		return false;
	const auto &vpMaps = Editor()->m_vpMaps;
	return std::any_of(vpMaps.begin(), vpMaps.end(), [&](const std::unique_ptr<CEditorMap> &pMap) { return pMap.get() == m_pCollabMap; });
}

const CEditorCollab::SPeer *CEditorCollab::FindPeer(int Id) const
{
	for(const SPeer &Peer : m_vPeers)
		if(Peer.m_Id == Id)
			return &Peer;
	return nullptr;
}

void CEditorCollab::SetNotice(const char *pText)
{
	str_copy(m_aNotice, pText);
	m_NoticeTime = Client()->GlobalTime();
}

void CEditorCollab::InitInputs()
{
	if(m_InputsInitialized)
		return;
	m_InputsInitialized = true;
	m_PasswordInput.SetHidden(true);
	m_HostPasswordInput.SetHidden(true);
	m_AdminInput.SetHidden(true);
	m_HostAdminInput.SetHidden(true);
	m_AdminInput.Set(g_Config.m_EdCocreateAdminLogin);
	m_HostAdminInput.Set(g_Config.m_EdCocreateHostAdmin);
	m_GamePasswordInput.SetHidden(true);
	m_HostGameInput.Set(g_Config.m_EdHostGameServer);
	m_HostNameInput.Set(g_Config.m_EdHostName);
	m_HostPasswordInput.Set(g_Config.m_EdHostPassword);
	char aPort[16];
	str_format(aPort, sizeof(aPort), "%d", g_Config.m_EdHostPort);
	m_HostPortInput.Set(aPort);
}

void CEditorCollab::StartConnect(const char *pAddress, int Retries, bool ReplaceSelectedMap)
{
	Disconnect();
	CollabLog("[%d] joining %s%s", m_Index, pAddress, ReplaceSelectedMap ? " (into the shown tab)" : "");
	m_aError[0] = '\0';
	m_ReplaceSelectedMap = ReplaceSelectedMap;
	m_State = EState::CONNECTING;
	m_pConnectJob = std::make_shared<SConnectJob>();
	m_pConnectJob->m_Address = pAddress;
	m_pConnectJob->m_Retries = Retries;
	str_copy(m_aConnectingAddress, pAddress); // TexStudio: the address joined (not always the one in the address box)
	m_ZoneCameraDone = false;
	m_HadSavedView = false;
	m_OwnRosterSeen = false;
	m_AdminLoginPending = false;
	std::shared_ptr<SConnectJob> pJob = m_pConnectJob;
	std::thread([pJob]() { RunConnectJob(pJob); }).detach();
}

static bool HostPortFree(int CheckPort, bool Udp)
{
	NETADDR Addr = NETADDR_ZEROED;
	Addr.type = NETTYPE_IPV4;
	Addr.port = CheckPort;
	NETSOCKET Socket = Udp ? net_udp_create(Addr) : net_tcp_create(Addr);
	if(!Socket)
		return false;
	if(Udp)
		net_udp_close(Socket);
	else
		net_tcp_close(Socket);
	return true;
}

void CEditorCollab::StartHosting()
{
	// TexStudio: this TexStudio's local server runs (F5 / Test map locally / start menu): ask first
	{
		CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
		if(m_LocalStage == 1)
			return;
		if(m_LocalStage == 0 && pGameClient->m_LocalServer.IsServerRunning())
		{
			m_LocalConfirm.Reset();
			str_copy(m_LocalConfirm.m_aPositiveButtonLabel, "Yes, close it");
			str_copy(m_LocalConfirm.m_aNegativeButtonLabel, "Cancel");
			str_copy(m_LocalConfirm.m_aMessage, "Your local server is running. Close it first? Yes: it closes and your game moves to the new co-create game server. Cancel: it keeps running and the co-create game opens in a new game window.");
			Ui()->ShowPopupConfirm(Ui()->Screen()->w / 2.0f - CUi::SConfirmPopupContext::POPUP_MAX_WIDTH / 2.0f, Ui()->Screen()->h / 3.0f, &m_LocalConfirm);
			m_LocalStage = 1;
			return;
		}
		if(m_LocalStage == 0)
		{
			// no local server: like before, but a game on another server gets the co-create game in a new window
			m_GameNewSession = Client()->State() != IClient::STATE_OFFLINE;
		}
		m_LocalStage = 0;
	}
	if(m_State != EState::OFFLINE)
	{
		// TexStudio: "New server for this map" leaves the old own server running for the others
		m_LeaveRunning = m_HostKeepOld;
		Disconnect();
		m_LeaveRunning = false;
	}
	m_HostKeepOld = false;
	m_aError[0] = '\0';

	int Port = str_toint(m_HostPortInput.GetString());
	if(Port <= 0 || Port > 65535)
	{
		str_copy(m_aError, "The port must be between 1 and 65535.");
		return;
	}
	// another co-create server already runs (from another map): move both ports up until they are free.
	// TexStudio: only for this launch, the port boxes keep the ports you set (next time they are tried first again)
	const int SavedPort = Port;
	// TexStudio: the game server is always on the editor port + 200 (not changeable): TexStudio finds co-create servers in DDNet's list by it
	if(Port + GAME_PORT_OFFSET > 65535)
	{
		str_copy(m_aError, "The port must be at most 65335 (the game server uses the port + 200).");
		return;
	}
	str_format(m_aHostGame, sizeof(m_aHostGame), "%d", Port + GAME_PORT_OFFSET);
	str_copy(m_aHostPassword, m_HostPasswordInput.GetString());
	str_copy(g_Config.m_EdHostName, m_HostNameInput.GetString());
	g_Config.m_EdHostPort = SavedPort;
	str_copy(g_Config.m_EdHostPassword, m_aHostPassword);
	// TexStudio: creation runs in the background from here: you stay in the normal editor on this map
	// and keep editing; when the server is ready this same map becomes the co-create map in place,
	// and the changes made meanwhile are sent then. Nothing here blocks the editor.
	m_pHostAdoptMap = Map();
	str_copy(m_aHostAdoptFilename, Map()->m_aFilename);
	m_HostAdoptFingerprint = FingerprintOf(Map());
	// TexStudio: your own server that was just stopped frees its ports in a moment, so the same ports
	// are used again — waited for in the background (PumpConnection), not with a frozen screen
	if(m_StoppedOwnServer)
	{
		m_StoppedOwnServer = false;
		const int GamePort = Port + GAME_PORT_OFFSET;
		if(!HostPortFree(Port, false) || !HostPortFree(Port, true) || !HostPortFree(GamePort, true))
		{
			m_HostWaitPort = Port;
			m_HostWaitDeadline = Client()->GlobalTime() + 4.0f;
			m_State = EState::HOST_WAITING;
			SetNotice("Creating co-create server in the background — you can keep editing.");
			return;
		}
	}
	ContinueHosting(Port);
}

void CEditorCollab::ContinueHosting(int Port)
{
	// the map tab the server is created for was closed while waiting: stay offline, edits are kept
	const bool AdoptOpen = m_pHostAdoptMap != nullptr &&
			       std::any_of(Editor()->m_vpMaps.begin(), Editor()->m_vpMaps.end(), [&](const std::unique_ptr<CEditorMap> &pMap) { return pMap.get() == m_pHostAdoptMap; });
	if(!AdoptOpen)
	{
		m_pHostAdoptMap = nullptr;
		m_State = EState::OFFLINE;
		str_copy(m_aError, "Server creation cancelled: the map was closed.");
		SetNotice(m_aError);
		return;
	}
	{
		const int GamePort = Port + GAME_PORT_OFFSET;
		int Offset = 0;
		while(Offset < 50 && Port + Offset <= 65535 &&
			(!HostPortFree(Port + Offset, false) || !HostPortFree(Port + Offset, true) ||
				(GamePort + Offset <= 65535 && !HostPortFree(GamePort + Offset, true))))
			Offset++;
		if(Offset > 0 && Offset < 50)
		{
			Port += Offset;
			str_format(m_aHostGame, sizeof(m_aHostGame), "%d", GamePort + Offset);
		}
	}
	m_HostPort = Port;
	Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		str_copy(m_aError, pErrorMessage);
	};
	if(Editor()->IsSaving(m_aHostMap) || !m_pHostAdoptMap->Save(m_aHostMap, ErrorHandler))
	{
		if(m_aError[0] == '\0')
			str_copy(m_aError, "Could not save a copy of the map for the server.");
		m_pHostAdoptMap = nullptr;
		m_State = EState::OFFLINE;
		return;
	}
	m_State = EState::HOST_SAVING;
	m_FirewallStage = 0;
	SetNotice("Creating co-create server in the background — you can keep editing.");
}

// TexStudio: Windows asks "Allow access?" for every program that opens a port and has no firewall rule. Before
// the first own server starts, TexStudio asks once in the editor; Yes adds allow rules for all TexStudio programs in
// its folder (Windows asks for administrator rights that one time), then Windows never asks again, also after
// updates (rules go by the file's place). The answer is kept in editor/firewall_asked.txt.
static constexpr const char *const FIREWALL_ASKED_FILE = "editor/firewall_asked.txt";

// TexStudio: the answer to "close the local server first?"
void CEditorCollab::AnswerLocalServerQuestion(bool Close)
{
	CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
	const NETADDR &Connected = Client()->ServerAddress();
	const bool OnLocal = Client()->State() != IClient::STATE_OFFLINE && net_addr_is_local(&Connected);
	if(Close)
	{
		pGameClient->m_LocalServer.KillServer();
		m_StoppedOwnServer = true; // its game port frees in a moment: wait for it (else the game server can't open it)
		if(OnLocal)
			Client()->Disconnect(); // the game then joins the new game server by itself (autoconnect)
		m_GameNewSession = !OnLocal && Client()->State() != IClient::STATE_OFFLINE;
	}
	else
		m_GameNewSession = Client()->State() != IClient::STATE_OFFLINE;
	m_LocalStage = 2;
	StartHosting();
}

void CEditorCollab::UpdateLocalServerQuestion()
{
	if(m_LocalStage != 1)
		return;
	if(m_LocalConfirm.m_Result == CUi::SConfirmPopupContext::UNSET && Ui()->IsPopupOpen(&m_LocalConfirm))
		return;
	const bool Close = m_LocalConfirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED;
	m_LocalConfirm.Reset();
	AnswerLocalServerQuestion(Close);
}

bool CEditorCollab::FirewallReady()
{
#if defined(CONF_FAMILY_WINDOWS)
	if(m_FirewallStage == 0)
	{
		if(Storage()->FileExists(FIREWALL_ASKED_FILE, IStorage::TYPE_SAVE) || TexStudioFirewallRulesPresent())
		{
			m_FirewallStage = 3;
			return true;
		}
		m_FirewallConfirm.Reset();
		m_FirewallConfirm.YesNoButtons();
		str_copy(m_FirewallConfirm.m_aMessage, "Let TexStudio servers through Windows Firewall? Then Windows stops asking \"Allow access\" when a server starts. Windows asks for administrator rights this one time.");
		Ui()->ShowPopupConfirm(Ui()->Screen()->w / 2.0f - CUi::SConfirmPopupContext::POPUP_MAX_WIDTH / 2.0f, Ui()->Screen()->h / 3.0f, &m_FirewallConfirm);
		m_FirewallStage = 1;
		return false;
	}
	if(m_FirewallStage == 1)
	{
		const bool Open = Ui()->IsPopupOpen(&m_FirewallConfirm);
		if(m_FirewallConfirm.m_Result == CUi::SConfirmPopupContext::UNSET && Open)
			return false;
		const bool Yes = m_FirewallConfirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED;
		m_FirewallConfirm.Reset();
		if(IOHANDLE File = Storage()->OpenFile(FIREWALL_ASKED_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
		{
			io_write(File, Yes ? "yes" : "no", Yes ? 3 : 2);
			io_close(File);
		}
		if(!Yes)
		{
			m_FirewallStage = 3;
			return true;
		}
		char aFolder[IO_MAX_PATH_LENGTH];
		Storage()->GetBinaryPathAbsolute(EDITOR_SERVER_BINARY, aFolder, sizeof(aFolder));
		(void)fs_parent_dir(aFolder);
		for(char *p = aFolder; *p; p++)
			if(*p == '/')
				*p = '\\';
		m_pFirewallProcess = TexStudioFirewallAddRules(aFolder);
		m_FirewallStart = Client()->GlobalTime();
		m_FirewallStage = m_pFirewallProcess != nullptr ? 2 : 3;
		return m_FirewallStage == 3;
	}
	if(m_FirewallStage == 2)
	{
		// the servers start when the rules are in (or after 60 s at most)
		if(!TexStudioFirewallDone(m_pFirewallProcess) && Client()->GlobalTime() - m_FirewallStart < 60.0f)
			return false;
		m_pFirewallProcess = nullptr;
		m_FirewallStage = 3;
	}
#endif
	return true;
}

void CEditorCollab::LaunchServer()
{
	char aMapPath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, m_aHostMap, aMapPath, sizeof(aMapPath));

	// TexStudio: the map the server is created for (you may have switched tabs while it was creating)
	CEditorMap *pHostMap = m_pHostAdoptMap != nullptr ? m_pHostAdoptMap : Map();
	char aSaveRelative[IO_MAX_PATH_LENGTH];
	if(pHostMap->m_aFilename[0] != '\0' && pHostMap->m_ValidSaveFilename)
	{
		str_copy(aSaveRelative, pHostMap->m_aFilename);
		// TexStudio: the server saves a standard map (and its game server can only load .map files):
		// a .texmap map is saved as the .map of the same name next to it
		if(str_endswith_nocase(aSaveRelative, ".texmap"))
		{
			aSaveRelative[str_length(aSaveRelative) - str_length(".texmap")] = '\0';
			str_append(aSaveRelative, ".map");
		}
	}
	else
	{
		char aSafeName[EditorProtocol::NAME_LENGTH];
		str_copy(aSafeName, m_HostNameInput.GetString());
		str_sanitize_filename(aSafeName);
		str_format(aSaveRelative, sizeof(aSaveRelative), "maps/%s.map", aSafeName);
		Storage()->CreateFolder("maps", IStorage::TYPE_SAVE);
	}
	char aSavePath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, aSaveRelative, aSavePath, sizeof(aSavePath));

	secure_random_password(m_aOwnerToken, sizeof(m_aOwnerToken), sizeof(m_aOwnerToken) - 1);

	IOHANDLE File = Storage()->OpenFile(m_aHostConfig, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		Disconnect("Could not write the server configuration.");
		return;
	}
	char aLine[IO_MAX_PATH_LENGTH + 64];
	const auto &&WriteLine = [&](const char *pKey, const char *pValue) {
		str_format(aLine, sizeof(aLine), "%s %s\n", pKey, pValue);
		io_write(File, aLine, str_length(aLine));
	};
	char aPort[16];
	str_format(aPort, sizeof(aPort), "%d", m_HostPort);
	char aGameRcon[sizeof(m_aGameRconPassword)] = "";
	WriteLine("name", m_HostNameInput.GetString());
	WriteLine("port", aPort);
	if(m_aHostPassword[0] != '\0')
		WriteLine("password", m_aHostPassword);
	WriteLine("owner_token", m_aOwnerToken);
	if(m_aHostGame[0] != '\0')
	{
		WriteLine("game_server", m_aHostGame);
		char aGameBinary[IO_MAX_PATH_LENGTH];
		Storage()->GetBinaryPathAbsolute(GAME_SERVER_BINARY, aGameBinary, sizeof(aGameBinary));
		WriteLine("game_binary", aGameBinary);
		// TexStudio: one game rcon password kept for all launches (editor_collab/game_rcon.txt): admins get it from the
		// co-create server and log in by themselves
		static constexpr const char *const GAME_RCON_FILE = "editor_collab/game_rcon.txt";
		if(char *pSaved = Storage()->ReadFileStr(GAME_RCON_FILE, IStorage::TYPE_SAVE))
		{
			str_copy(aGameRcon, pSaved);
			str_clean_whitespaces(aGameRcon);
			free(pSaved);
		}
		if(str_length(aGameRcon) < 16)
		{
			secure_random_password(aGameRcon, sizeof(aGameRcon), sizeof(aGameRcon) - 1);
			if(IOHANDLE RconFile = Storage()->OpenFile(GAME_RCON_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
			{
				io_write(RconFile, aGameRcon, str_length(aGameRcon));
				io_close(RconFile);
			}
		}
		WriteLine("game_rcon", aGameRcon);
	}
	WriteLine("map", aMapPath);
	WriteLine("save", aSavePath);
	char aProfilesPath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, COLLAB_PROFILES, aProfilesPath, sizeof(aProfilesPath));
	WriteLine("profiles", aProfilesPath);
	char aParentPid[16];
	str_format(aParentPid, sizeof(aParentPid), "%d", process_id());
	WriteLine("parent_pid", aParentPid);
	// TexStudio: the server goes online through the relay by itself, so everyone sees it and can join without port forwarding
	if(g_Config.m_EdCocreateOnline && g_Config.m_EdCocreateList[0] != '\0')
		WriteLine("relay", g_Config.m_EdCocreateList);
	// TexStudio: and its game server registers in DDNet's internet list (works when the ports are forwarded)
	if(g_Config.m_EdCocreateOnline)
		WriteLine("register", "1");
	WriteLine("practice", g_Config.m_EdCocreatePractice ? "1" : "0");
	if(g_Config.m_EdCocreateHostAdmin[0] != '\0')
		WriteLine("admin_password", g_Config.m_EdCocreateHostAdmin);
	io_close(File);

	char aConfigPath[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, m_aHostConfig, aConfigPath, sizeof(aConfigPath));
	char aBinaryPath[IO_MAX_PATH_LENGTH];
	Storage()->GetBinaryPathAbsolute(EDITOR_SERVER_BINARY, aBinaryPath, sizeof(aBinaryPath));
	const char *apArguments[] = {"--config", aConfigPath};
	const PROCESS Process = process_execute(aBinaryPath, EShellExecuteWindowState::BACKGROUND, apArguments, std::size(apArguments));
	if(Process == INVALID_PROCESS)
	{
		if(Storage()->FileExists(m_aHostConfig, IStorage::TYPE_SAVE))
			Storage()->RemoveFile(m_aHostConfig, IStorage::TYPE_SAVE);
		Disconnect("Could not start DDNet-EditorServer.");
		return;
	}

	char aAddress[64];
	str_format(aAddress, sizeof(aAddress), "127.0.0.1:%d", m_HostPort);
	m_PasswordInput.Set(m_aHostPassword);
	m_AddressInput.Set(aAddress);

	// StartConnect resets the state, so the token has to survive it
	char aToken[sizeof(m_aOwnerToken)];
	str_copy(aToken, m_aOwnerToken);
	StartConnect(aAddress, CONNECT_RETRIES_HOST, true);
	// TexStudio: you ran/created this new co-create server yourself, so the client
	// connects to its game server by itself (retrying while it opens). This is the
	// only automatic case; joining an existing server never does this.
	m_GameAutoConnectAllowed = true;
	m_GameConnectTried = false;
	str_copy(m_aOwnerToken, aToken);
	// only when this server was started with a port, a full address is somebody else's server
	if(m_aHostGame[0] != '\0' && str_isallnum(m_aHostGame))
		str_copy(m_aGameRconPassword, aGameRcon);

	// TexStudio: kept for this port, so going back to this server later (after starting another one) makes you its owner again
	m_vOwnServers.erase(std::remove_if(m_vOwnServers.begin(), m_vOwnServers.end(), [&](const SOwnServer &Server) { return Server.m_Port == m_HostPort; }), m_vOwnServers.end());
	m_vOwnServers.push_back({m_HostPort, m_aOwnerToken, m_aHostPassword, m_aGameRconPassword, pHostMap, pHostMap->m_aFilename});
	m_OwnServerPort = m_HostPort;
}

const CEditorCollab::SOwnServer *CEditorCollab::OwnServerOfMap(const CEditorMap *pMap) const
{
	for(const SOwnServer &Server : m_vOwnServers)
		if(Server.m_pMap == pMap && Server.m_MapFile == pMap->m_aFilename)
			return &Server;
	return nullptr;
}

// TexStudio: back to an own server that was left running (its map tab is selected): you are its owner again, it keeps running
void CEditorCollab::ReturnToOwnServer(const SOwnServer &Server)
{
	const SOwnServer Copy = Server; // Disconnect may change the list
	if(m_State != EState::OFFLINE)
	{
		m_LeaveRunning = true;
		Disconnect();
		m_LeaveRunning = false;
	}
	char aAddress[64];
	str_format(aAddress, sizeof(aAddress), "127.0.0.1:%d", Copy.m_Port);
	m_PasswordInput.Set(Copy.m_Password.c_str());
	m_AddressInput.Set(aAddress);
	StartConnect(aAddress, 0, true);
	str_copy(m_aOwnerToken, Copy.m_Token.c_str());
	str_copy(m_aGameRconPassword, Copy.m_GameRcon.c_str());
	m_OwnServerPort = Copy.m_Port;
}

void CEditorCollab::Disconnect(const char *pError)
{
	if(m_State != EState::OFFLINE)
		CollabLog("[%d %s] left%s%s", m_Index, m_aServerName, pError != nullptr && pError[0] != '\0' ? ": " : "", pError != nullptr ? pError : "");
	if(m_State == EState::ONLINE && Map() == m_pCollabMap)
		Editor()->SaveMapView(); // TexStudio: your view of this server's map
	m_aGameServer[0] = '\0';
	m_aGameRconPassword[0] = '\0';
	m_GameRconTried = false;
	m_aLastSaved[0] = '\0';
	m_vPendingStruct.clear();
	m_AwaitingMap = false;
	m_vSaveBase.clear();
	m_vSnapBase.clear();
	m_vSaveSent.clear();
	m_SaveBaseHash = {};
	m_SnapBaseHash = {};
	m_SaveSentHash = {};
	m_GameConnectTried = false;
	m_GameConnecting = false;
	m_GameAutoConnectAllowed = false; // TexStudio: only creating a new server (or the plug button) allows it again
	m_GameConnectDeadline = 0.0f;
	m_JoinPasswordSent.clear(); // TexStudio: the co-create password is kept only while connected to it
	m_AdminPasswordSent.clear();
	m_ReloadPending = false;
	if(pError != nullptr)
	{
		str_copy(m_aError, pError);
		SetNotice(pError);
	}
	if(m_pConnectJob)
	{
		m_pConnectJob->m_Cancelled = true;
		m_pConnectJob = nullptr;
	}
	if(m_Socket != nullptr)
	{
		// TexStudio: the host leaving stops its server (with what is still waiting to be sent before)
		if(m_State == EState::ONLINE && (m_OwnFlags & FLAG_OWNER) && !m_LeaveRunning)
		{
			QueueFrame(MakeFrame(C_STOP));
			for(int Tries = 0; Tries < 100 && m_SendOffset < m_vSend.size(); Tries++)
			{
				const int Bytes = net_tcp_send(m_Socket, m_vSend.data() + m_SendOffset, m_vSend.size() - m_SendOffset);
				if(Bytes > 0)
					m_SendOffset += Bytes;
				else if(Bytes < 0 && !net_would_block())
					break;
				else
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			// TexStudio: closing with unread data resets the connection, and the server then loses the Stop.
			// Read until the server closes (it stops), at most 2 s.
			unsigned char aDrain[16384];
			for(int Tries = 0; Tries < 200; Tries++)
			{
				const int Bytes = net_tcp_recv(m_Socket, aDrain, sizeof(aDrain));
				if(Bytes == 0 || (Bytes < 0 && !net_would_block()))
					break;
				if(Bytes < 0)
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			m_StoppedOwnServer = true;
			// TexStudio: that server is gone now
			m_vOwnServers.erase(std::remove_if(m_vOwnServers.begin(), m_vOwnServers.end(), [&](const SOwnServer &Server) { return Server.m_Port == m_OwnServerPort; }), m_vOwnServers.end());
		}
		net_tcp_close(m_Socket);
		m_Socket = nullptr;
	}
	m_State = EState::OFFLINE;
	m_vReceive.clear();
	m_vSend.clear();
	m_SendOffset = 0;
	m_OwnId = -1;
	m_OwnFlags = 0;
	m_OwnGroups.clear();
	m_vOwnAreas.clear();
	m_PickAreaPeer = -1;
	m_PickDragging = false;
	m_aOwnerToken[0] = '\0';
	m_aGameMapPending[0] = '\0';
	m_OwnServerPort = 0;
	m_vPeers.clear();
	m_vServerGroups.clear();
	m_vSentGameLayers.clear();
	m_aCursors = {};
	m_pCollabMap = nullptr;
	m_pHostAdoptMap = nullptr; // TexStudio: background creation cancelled/failed: stay in the offline editor, edits kept
	m_pShadowJob = nullptr;
	m_ShadowBuilding = false;
	m_vvShadow.clear();
	m_Upload = EUpload::NONE;
	m_SavePending = false;
	m_AutosavePending = false;
	m_pSavePackJob = nullptr; // a stale pack job must not send the old map after reconnect
	m_LoadingMap = false;
	m_LoadsInFlight = 0;
	m_ServerMapChanged = false;
	m_pPreviousCollabMap = nullptr;
	m_vBans.clear();
	m_SelectedPeerId = -1;
}

void CEditorCollab::RememberServer(const char *pAddress)
{
	std::vector<std::string> vServers;
	const char *pList = g_Config.m_EdServers;
	char aEntry[128];
	while((pList = str_next_token(pList, ",", aEntry, sizeof(aEntry))) != nullptr)
		if(str_comp(aEntry, pAddress) != 0)
			vServers.emplace_back(aEntry);
	vServers.insert(vServers.begin(), pAddress);

	char aResult[sizeof(g_Config.m_EdServers)] = "";
	for(const std::string &Server : vServers)
	{
		if(str_length(aResult) + Server.size() + 2 >= sizeof(aResult))
			break;
		if(aResult[0] != '\0')
			str_append(aResult, ",");
		str_append(aResult, Server.c_str());
	}
	str_copy(g_Config.m_EdServers, aResult);
}

// TexStudio: saved passwords, "join|admin <address> <password>" lines (the password is the rest of the line)
static constexpr const char *COLLAB_PASSWORDS_FILE = "editor/cocreate_passwords.txt";

void CEditorCollab::LoadPasswords()
{
	if(m_PasswordsLoaded)
		return;
	m_PasswordsLoaded = true;
	char *pFile = Storage()->ReadFileStr(COLLAB_PASSWORDS_FILE, IStorage::TYPE_SAVE);
	if(pFile == nullptr)
		return;
	const char *pLine = pFile;
	while(*pLine)
	{
		const char *pEnd = pLine;
		while(*pEnd && *pEnd != '\n')
			pEnd++;
		std::string Line(pLine, pEnd - pLine);
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		const size_t Space1 = Line.find(' ');
		const size_t Space2 = Space1 == std::string::npos ? std::string::npos : Line.find(' ', Space1 + 1);
		if(Space2 != std::string::npos)
		{
			const std::string Kind = Line.substr(0, Space1), Address = Line.substr(Space1 + 1, Space2 - Space1 - 1), Password = Line.substr(Space2 + 1);
			if(Kind == "join")
				m_SavedJoin[Address] = Password;
			else if(Kind == "admin")
				m_SavedAdmin[Address] = Password;
		}
		pLine = *pEnd ? pEnd + 1 : pEnd;
	}
	free(pFile);
}

void CEditorCollab::SavePasswords()
{
	std::string Content = "# TexStudio co-create passwords that worked, per server (only on this PC)\n";
	for(const auto &[Address, Password] : m_SavedJoin)
		Content += "join " + Address + " " + Password + "\n";
	for(const auto &[Address, Password] : m_SavedAdmin)
		Content += "admin " + Address + " " + Password + "\n";
	if(IOHANDLE File = Storage()->OpenFile(COLLAB_PASSWORDS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		io_write(File, Content.data(), Content.size());
		io_close(File);
	}
}

std::string CEditorCollab::SavedPassword(bool Admin, const char *pAddress)
{
	LoadPasswords();
	const auto &Map = Admin ? m_SavedAdmin : m_SavedJoin;
	const auto It = Map.find(pAddress);
	return It == Map.end() ? std::string() : It->second;
}

void CEditorCollab::ForgetPassword(bool Admin, const char *pAddress)
{
	LoadPasswords();
	if((Admin ? m_SavedAdmin : m_SavedJoin).erase(pAddress) > 0)
		SavePasswords();
}

bool CEditorCollab::IsFavorite(const std::string &Address) const
{
	const char *pList = g_Config.m_EdCocreateFavorites;
	char aEntry[128];
	while((pList = str_next_token(pList, " ", aEntry, sizeof(aEntry))) != nullptr)
		if(Address == aEntry)
			return true;
	return false;
}

// TexStudio: the favorites are the space separated ed_cocreate_favorites
void CEditorCollab::ToggleFavorite(const std::string &Address)
{
	if(Address.empty() || Address.find(' ') != std::string::npos)
		return;
	const bool Remove = IsFavorite(Address);
	std::string Joined;
	const char *pList = g_Config.m_EdCocreateFavorites;
	char aEntry[128];
	while((pList = str_next_token(pList, " ", aEntry, sizeof(aEntry))) != nullptr)
		if(Address != aEntry && aEntry[0] != '\0')
			Joined += (Joined.empty() ? "" : " ") + std::string(aEntry);
	if(!Remove && Joined.size() + Address.size() + 2 < sizeof(g_Config.m_EdCocreateFavorites))
		Joined += (Joined.empty() ? "" : " ") + Address;
	str_copy(g_Config.m_EdCocreateFavorites, Joined.c_str());
}

void CEditorCollab::AddDiscoveredServer(const char *pAddress, const char *pName, bool Locked, int Players, int MaxPlayers, uint32_t RoomId, const NETADDR *pFrom)
{
	const bool Loopback = str_startswith(pAddress, "127.") != nullptr;
	const char *pPort = str_rchr(pAddress, ':');
	SServerEntry *pEntry = nullptr;
	// TexStudio: one room found several ways (DDNet's list, home network, a list server's relay) is one entry; the user wants
	// the host's own internet address (game port - 200) first, then home network, this computer, and the relay last
	int Rank = 4; // internet, directly
	if(std::find(m_vRelayAddresses.begin(), m_vRelayAddresses.end(), pAddress) != m_vRelayAddresses.end())
		Rank = 1;
	else if(Loopback)
		Rank = 2;
	else if(pFrom != nullptr && pFrom->type == NETTYPE_IPV4 && (pFrom->ip[0] == 10 || (pFrom->ip[0] == 172 && (pFrom->ip[1] & 0xf0) == 16) || (pFrom->ip[0] == 192 && pFrom->ip[1] == 168)))
		Rank = 3;
	if(RoomId != 0)
	{
		const float Time = Client()->GlobalTime();
		for(auto &pExisting : m_vpServers)
		{
			if(pExisting->m_RoomId != RoomId)
				continue;
			pEntry = pExisting.get();
			// a better address, or the old one stopped answering
			if(pExisting->m_Address == pAddress || Rank > pExisting->m_Rank || Time - pExisting->m_AddressSeen > DISCOVERY_INTERVAL * 2.0f)
			{
				pExisting->m_Address = pAddress;
				pExisting->m_Rank = Rank;
				pExisting->m_AddressSeen = Time;
			}
			break;
		}
		// the same address answered before as an entry of its own
		if(pEntry != nullptr)
			m_vpServers.erase(std::remove_if(m_vpServers.begin(), m_vpServers.end(), [&](const std::unique_ptr<SServerEntry> &p) { return p.get() != pEntry && p->m_Address == pAddress; }), m_vpServers.end());
	}
	for(auto &pExisting : m_vpServers)
	{
		if(pEntry != nullptr)
			break;
		if(pExisting->m_Address == pAddress)
		{
			pEntry = pExisting.get();
			break;
		}
		// a server on this computer answers on the loopback and on the network address
		const char *pExistingPort = str_rchr(pExisting->m_Address.c_str(), ':');
		const bool ExistingLoopback = str_startswith(pExisting->m_Address.c_str(), "127.") != nullptr;
		if(Loopback != ExistingLoopback && pExisting->m_Name == pName && pPort && pExistingPort && str_comp(pPort, pExistingPort) == 0)
		{
			pEntry = pExisting.get();
			if(ExistingLoopback)
				pExisting->m_Address = pAddress;
			break;
		}
	}
	if(pEntry == nullptr)
	{
		m_vpServers.push_back(std::make_unique<SServerEntry>());
		pEntry = m_vpServers.back().get();
		pEntry->m_Address = pAddress;
		pEntry->m_Rank = Rank;
		pEntry->m_AddressSeen = Client()->GlobalTime();
	}
	if(RoomId != 0)
		pEntry->m_RoomId = RoomId;
	pEntry->m_Name = pName;
	pEntry->m_Locked = Locked;
	pEntry->m_Players = Players;
	pEntry->m_MaxPlayers = MaxPlayers;
	pEntry->m_LastSeen = Client()->GlobalTime();
}

// TexStudio: ed_cocreate_list can hold several list servers (comma separated); the rooms of all of them are shown.
void CEditorCollab::ListServerAddresses(std::vector<NETADDR> &vOut) const
{
	// names are looked up only once, the lookup blocks
	static char s_aLast[sizeof(g_Config.m_EdCocreateList)] = "";
	static std::vector<NETADDR> s_vAddrs;
	if(str_comp(s_aLast, g_Config.m_EdCocreateList) != 0)
	{
		str_copy(s_aLast, g_Config.m_EdCocreateList);
		s_vAddrs.clear();
		const char *pList = g_Config.m_EdCocreateList;
		char aEntry[128];
		while((pList = str_next_token(pList, ",", aEntry, sizeof(aEntry))) != nullptr)
		{
			if(aEntry[0] == '\0')
				continue;
			NETADDR Addr;
			bool Valid = net_addr_from_str(&Addr, aEntry) == 0;
			if(!Valid)
			{
				std::string Host = aEntry;
				const size_t Colon = Host.rfind(':');
				const int Port = Colon == std::string::npos ? 8320 : str_toint(Host.c_str() + Colon + 1);
				if(Colon != std::string::npos)
					Host.resize(Colon);
				Valid = !Host.empty() && Port > 0 && Port <= 65535 && net_host_lookup(Host.c_str(), &Addr, NETTYPE_IPV4) == 0;
				Addr.port = Port;
			}
			if(!Valid)
				continue;
			if(Addr.port == 0)
				Addr.port = 8320;
			s_vAddrs.push_back(Addr);
		}
	}
	vOut = s_vAddrs;
}

bool CEditorCollab::IsOnlineAddress(const std::string &Address) const
{
	return std::find(m_vOnlineAddresses.begin(), m_vOnlineAddresses.end(), Address) != m_vOnlineAddresses.end();
}

void CEditorCollab::HandleListAnswer(const unsigned char *pData, int Size, NETSOCKET Socket, const NETADDR &From)
{
	if(Size < DISCOVERY_MAGIC_SIZE + 2 || mem_comp(pData, LIST_MAGIC_IN, DISCOVERY_MAGIC_SIZE) != 0)
		return;
	const int Kind = pData[DISCOVERY_MAGIC_SIZE];
	if(Kind != LIST_RESULT || Size < DISCOVERY_MAGIC_SIZE + 3)
		return;
	const int Page = pData[DISCOVERY_MAGIC_SIZE + 1];
	const int Pages = pData[DISCOVERY_MAGIC_SIZE + 2];
	// not cleared on page 0: several list servers answer; rooms that closed stop answering and leave the list by themselves
	for(int Offset = DISCOVERY_MAGIC_SIZE + 3; Offset + 6 <= Size; Offset += 6)
	{
		NETADDR Addr;
		mem_zero(&Addr, sizeof(Addr));
		Addr.type = NETTYPE_IPV4;
		mem_copy(Addr.ip, pData + Offset, 4);
		Addr.port = pData[Offset + 4] | (pData[Offset + 5] << 8);
		char aAddress[NETADDR_MAXSTRSIZE];
		net_addr_str(&Addr, aAddress, sizeof(aAddress), true);
		if(std::find(m_vRelayAddresses.begin(), m_vRelayAddresses.end(), aAddress) == m_vRelayAddresses.end() && m_vRelayAddresses.size() < 1000)
			m_vRelayAddresses.emplace_back(aAddress);
		if(!IsOnlineAddress(aAddress) && m_vOnlineAddresses.size() < 1000)
		{
			m_vOnlineAddresses.emplace_back(aAddress);
			// ask the room itself at once for its name and players
			net_udp_send(Socket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
		}
	}
	if(Page + 1 < Pages)
		SendListPacket(Socket, From, LIST_REQUEST, Page + 1);
}

void CEditorCollab::UpdateDiscovery()
{
	const float Time = Client()->GlobalTime();
	if(!Ui()->IsPopupOpen(&m_PopupServersId))
		return;

	if(m_DiscoverySocket == nullptr)
	{
		NETADDR BindAddr;
		mem_zero(&BindAddr, sizeof(BindAddr));
		BindAddr.type = NETTYPE_IPV4;
		m_DiscoverySocket = net_udp_create(BindAddr);
		if(m_DiscoverySocket == nullptr)
			return;
	}

	if(Time - m_LastDiscoveryTime > DISCOVERY_INTERVAL)
	{
		m_LastDiscoveryTime = Time;
		for(int i = 0; i < DISCOVERY_PORTS; i++)
		{
			NETADDR Addr;
			mem_zero(&Addr, sizeof(Addr));
			Addr.type = NETTYPE_IPV4 | NETTYPE_LINK_BROADCAST;
			Addr.port = DEFAULT_PORT + i;
			net_udp_send(m_DiscoverySocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);

			char aLoopback[32];
			str_format(aLoopback, sizeof(aLoopback), "127.0.0.1:%d", DEFAULT_PORT + i);
			if(net_addr_from_str(&Addr, aLoopback) == 0)
				net_udp_send(m_DiscoverySocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
		}

		const char *pList = g_Config.m_EdServers;
		char aEntry[128];
		while((pList = str_next_token(pList, ",", aEntry, sizeof(aEntry))) != nullptr)
		{
			NETADDR Addr;
			if(net_addr_from_str(&Addr, aEntry) != 0)
				continue;
			if(Addr.port == 0)
				Addr.port = DEFAULT_PORT;
			net_udp_send(m_DiscoverySocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
		}

		// TexStudio: the rooms of the online list answer like the others
		for(const std::string &Online : m_vOnlineAddresses)
		{
			NETADDR Addr;
			if(net_addr_from_str(&Addr, Online.c_str()) == 0)
				net_udp_send(m_DiscoverySocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
		}
	}
	if(Time - m_LastListRequest > LIST_REQUEST_INTERVAL)
	{
		m_LastListRequest = Time;
		// TexStudio: DDNet servers with "co-create" in the name are co-create servers too, their editor server is on the game port - 200
		IServerBrowser *pBrowser = Editor()->Kernel()->RequestInterface<IServerBrowser>();
		if(pBrowser != nullptr)
		{
			if((pBrowser->GetCurrentType() != IServerBrowser::TYPE_INTERNET || pBrowser->NumServers() == 0) && !pBrowser->IsRefreshing() && Time - m_LastBrowserRefresh > BROWSER_REFRESH_INTERVAL)
			{
				m_LastBrowserRefresh = Time;
				pBrowser->Refresh(IServerBrowser::TYPE_INTERNET);
			}
			if(pBrowser->GetCurrentType() == IServerBrowser::TYPE_INTERNET)
			{
				for(int i = 0; i < pBrowser->NumServers(); i++)
				{
					const CServerInfo *pInfo = pBrowser->Get(i);
					if(pInfo == nullptr || !str_find_nocase(pInfo->m_aName, "co-create"))
						continue;
					for(int a = 0; a < pInfo->m_NumAddresses; a++)
					{
						NETADDR Addr = pInfo->m_aAddresses[a];
						if((Addr.type & NETTYPE_IPV4) == 0 || Addr.port <= GAME_PORT_OFFSET)
							continue;
						Addr.type = NETTYPE_IPV4;
						Addr.port -= GAME_PORT_OFFSET;
						char aAddress[NETADDR_MAXSTRSIZE];
						net_addr_str(&Addr, aAddress, sizeof(aAddress), true);
						if(!IsOnlineAddress(aAddress) && m_vOnlineAddresses.size() < 1000)
							m_vOnlineAddresses.emplace_back(aAddress);
						net_udp_send(m_DiscoverySocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
					}
				}
			}
		}
		std::vector<NETADDR> vLists;
		ListServerAddresses(vLists);
		for(const NETADDR &ListAddr : vLists)
			SendListPacket(m_DiscoverySocket, ListAddr, LIST_REQUEST, 0);
	}

	NETADDR From;
	unsigned char *pData;
	int Size;
	while((Size = net_udp_recv(m_DiscoverySocket, &From, &pData)) >= 0)
	{
		if(Size >= DISCOVERY_MAGIC_SIZE && mem_comp(pData, LIST_MAGIC_IN, DISCOVERY_MAGIC_SIZE) == 0)
		{
			HandleListAnswer(pData, Size, m_DiscoverySocket, From);
			continue;
		}
		if(Size < DISCOVERY_MAGIC_SIZE || mem_comp(pData, DISCOVERY_RESPONSE, DISCOVERY_MAGIC_SIZE) != 0)
			continue;
		CEditorUnpacker Unpacker(pData + DISCOVERY_MAGIC_SIZE, Size - DISCOVERY_MAGIC_SIZE);
		const bool Locked = Unpacker.GetU8() != 0;
		const int Players = Unpacker.GetU8();
		const int MaxPlayers = Unpacker.GetU8();
		const int Port = Unpacker.GetU16();
		const std::string Name = Unpacker.GetStr(NAME_LENGTH);
		if(Unpacker.Error())
			continue;
		const uint32_t RoomId = Unpacker.Remaining() >= 4 ? Unpacker.GetU32() : 0; // TexStudio: newer servers send their room id
		From.port = Port;
		char aAddress[NETADDR_MAXSTRSIZE];
		net_addr_str(&From, aAddress, sizeof(aAddress), true);
		AddDiscoveredServer(aAddress, Name.c_str(), Locked, Players, MaxPlayers, Unpacker.Error() ? 0 : RoomId, &From);
	}

	m_vpServers.erase(std::remove_if(m_vpServers.begin(), m_vpServers.end(), [&](const std::unique_ptr<SServerEntry> &pEntry) { return Time - pEntry->m_LastSeen > DISCOVERY_TIMEOUT; }), m_vpServers.end());
}

// TexStudio: playing on a game server with "co-create" in its name and opening the editor asks once whether to join
// its co-create server (always on the game port - 200), if that answers
void CEditorCollab::UpdateGameServerOffer()
{
	if(m_OfferShown)
	{
		if(m_OfferConfirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED && m_State == EState::OFFLINE)
		{
			// TexStudio: the co-create server has the same password as its game server: the one typed for the game
			m_PasswordInput.Set(g_Config.m_Password);
			StartConnect(m_aOfferAddress, 0, false);
		}
		if(m_OfferConfirm.m_Result != CUi::SConfirmPopupContext::UNSET || !Ui()->IsPopupOpen(&m_OfferConfirm))
		{
			m_OfferConfirm.Reset();
			m_OfferShown = false;
		}
		return;
	}
	if(m_State != EState::OFFLINE || Client()->State() != IClient::STATE_ONLINE || !str_find_nocase(Client()->ServerInfo().m_aName, "co-create"))
		return;
	NETADDR Addr = Client()->ServerAddress();
	if((Addr.type & NETTYPE_IPV4) == 0 || Addr.port <= GAME_PORT_OFFSET)
		return;
	Addr.type = NETTYPE_IPV4;
	Addr.port -= GAME_PORT_OFFSET;
	char aAddress[NETADDR_MAXSTRSIZE];
	net_addr_str(&Addr, aAddress, sizeof(aAddress), true);
	if(str_comp(aAddress, m_aOfferAsked) != 0)
	{
		str_copy(m_aOfferAsked, aAddress);
		m_OfferTries = 0;
		m_OfferSendTime = -100.0f;
	}
	if(m_OfferTries < 0)
		return;
	if(m_OfferSocket == nullptr)
	{
		NETADDR BindAddr;
		mem_zero(&BindAddr, sizeof(BindAddr));
		BindAddr.type = NETTYPE_IPV4;
		m_OfferSocket = net_udp_create(BindAddr);
		if(m_OfferSocket == nullptr)
			return;
	}
	const float Time = Client()->GlobalTime();
	if(Time - m_OfferSendTime > 1.0f)
	{
		if(m_OfferTries >= 5)
		{
			// no co-create server is running there
			m_OfferTries = -1;
			net_udp_close(m_OfferSocket);
			m_OfferSocket = nullptr;
			return;
		}
		m_OfferSendTime = Time;
		m_OfferTries++;
		net_udp_send(m_OfferSocket, &Addr, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE);
	}
	NETADDR From;
	unsigned char *pData;
	int Size;
	while((Size = net_udp_recv(m_OfferSocket, &From, &pData)) >= 0)
	{
		if(Size < DISCOVERY_MAGIC_SIZE || mem_comp(pData, DISCOVERY_RESPONSE, DISCOVERY_MAGIC_SIZE) != 0)
			continue;
		CEditorUnpacker Unpacker(pData + DISCOVERY_MAGIC_SIZE, Size - DISCOVERY_MAGIC_SIZE);
		const bool Locked = Unpacker.GetU8() != 0;
		const int Players = Unpacker.GetU8();
		const int MaxPlayers = Unpacker.GetU8();
		Unpacker.GetU16(); // the editor port, the same as Addr's
		const std::string Name = Unpacker.GetStr(NAME_LENGTH);
		if(Unpacker.Error())
			continue;
		str_copy(m_aOfferAddress, aAddress);
		m_OfferTries = -1;
		net_udp_close(m_OfferSocket);
		m_OfferSocket = nullptr;
		// TexStudio: no agree popup by default — join the co-create server right away
		if(g_Config.m_EdCocreateJoinWithoutAsking)
		{
			m_PasswordInput.Set(g_Config.m_Password);
			StartConnect(m_aOfferAddress, CONNECT_RETRIES_HOST, false);
			return;
		}
		m_OfferConfirm.Reset();
		m_OfferConfirm.YesNoButtons();
		str_format(m_OfferConfirm.m_aMessage, sizeof(m_OfferConfirm.m_aMessage), "This game server has a co-create server: \"%s\" (%d/%d mappers%s). Join it to edit the map together?",
			Name.c_str(), Players, MaxPlayers, Locked ? ", password" : "");
		Ui()->ShowPopupConfirm(Ui()->Screen()->w / 2.0f - CUi::SConfirmPopupContext::POPUP_MAX_WIDTH / 2.0f, Ui()->Screen()->h / 3.0f, &m_OfferConfirm);
		m_OfferShown = true;
		return;
	}
}

void CEditorCollab::QueueFrame(const CFrame &pFrame)
{
	m_vSend.insert(m_vSend.end(), pFrame->begin(), pFrame->end());
}

void CEditorCollab::PumpConnection()
{
	// TexStudio: background server creation — waiting for the stopped server's ports, editor stays usable
	if(m_State == EState::HOST_WAITING)
	{
		const int GamePort = m_HostWaitPort + GAME_PORT_OFFSET;
		if((HostPortFree(m_HostWaitPort, false) && HostPortFree(m_HostWaitPort, true) && HostPortFree(GamePort, true)) ||
			Client()->GlobalTime() >= m_HostWaitDeadline)
			ContinueHosting(m_HostWaitPort);
		return;
	}
	if(m_State == EState::HOST_SAVING)
	{
		if(!Editor()->IsSaving(m_aHostMap) && FirewallReady())
			LaunchServer();
		return;
	}
	UpdateShadowJob();

	if(m_State == EState::CONNECTING && m_pConnectJob && m_pConnectJob->m_Done)
	{
		const std::shared_ptr<SConnectJob> pJob = m_pConnectJob;
		m_pConnectJob = nullptr;
		if(pJob->m_Socket == nullptr)
		{
			Disconnect(pJob->m_Error.c_str());
			return;
		}
		m_Socket = pJob->m_Socket;
		net_set_non_blocking(m_Socket);
		net_tcp_set_nodelay(m_Socket);
		m_State = EState::AUTHENTICATING;
	}

	if(m_Socket == nullptr)
		return;

	bool ConnectionClosed = false;
	uint8_t aBuffer[64 * 1024];
	for(int i = 0; i < 256; i++)
	{
		const int Bytes = net_tcp_recv(m_Socket, aBuffer, sizeof(aBuffer));
		if(Bytes == 0 || (Bytes < 0 && !net_would_block()))
		{
			// what the server said before closing, like the reason for a rejection, comes first
			ConnectionClosed = true;
			break;
		}
		if(Bytes < 0)
			break;
		m_vReceive.insert(m_vReceive.end(), aBuffer, aBuffer + Bytes);
	}

	// TexStudio: only frames that change the map need the local changes out first (cursors come many times a second
	// from every person, and a full compare of a big map each time made drawing lag)
	bool ChangesIncoming = false;
	for(size_t At = 0; At + 5 <= m_vReceive.size() && !ChangesIncoming;)
	{
		const uint32_t Len = (uint32_t)m_vReceive[At] | ((uint32_t)m_vReceive[At + 1] << 8) | ((uint32_t)m_vReceive[At + 2] << 16) | ((uint32_t)m_vReceive[At + 3] << 24);
		if(m_vReceive[At + 4] != S_CURSOR)
			ChangesIncoming = true;
		if(Len == 0)
			break;
		At += 4 + (size_t)Len;
	}
	if(ChangesIncoming && m_State == EState::ONLINE)
	{
		// local changes must go out first, or the incoming operations would overwrite them
		FlushLocalChanges();
		m_LastDiffTime = Client()->GlobalTime();
	}

	size_t Pos = 0;
	while(m_Socket != nullptr && m_vReceive.size() - Pos >= 5)
	{
		const uint8_t *pHeader = m_vReceive.data() + Pos;
		const uint32_t Length = (uint32_t)pHeader[0] | ((uint32_t)pHeader[1] << 8) | ((uint32_t)pHeader[2] << 16) | ((uint32_t)pHeader[3] << 24);
		if(Length == 0 || Length > MAX_FRAME_SIZE)
		{
			Disconnect("The co-create server sent invalid data.");
			return;
		}
		if(m_vReceive.size() - Pos < 4 + (size_t)Length)
			break;
		const int Type = pHeader[4];
		// TexStudio: while the shadow copy is still building in the background, map-changing frames
		// wait in the buffer (they are applied right after, in order); the editor stays usable
		if(m_ShadowBuilding && (Type == S_OP || Type == S_SNAPSHOT || Type == S_SNAPSHOT_BLOCKS))
			break;
		// handlers may disconnect, which clears the buffer
		const std::vector<uint8_t> vFrame(pHeader + 5, pHeader + 4 + Length);
		Pos += 4 + (size_t)Length;
		HandleFrame(Type, vFrame.data(), vFrame.size());
	}
	if(m_Socket == nullptr)
		return;
	if(ConnectionClosed)
	{
		Disconnect("The connection to the co-create server was lost.");
		return;
	}
	if(Pos > 0)
		m_vReceive.erase(m_vReceive.begin(), m_vReceive.begin() + Pos);

	while(m_SendOffset < m_vSend.size())
	{
		const int Bytes = net_tcp_send(m_Socket, m_vSend.data() + m_SendOffset, std::min<size_t>(m_vSend.size() - m_SendOffset, 256 * 1024));
		if(Bytes == 0)
			break; // never spin on a zero-byte send
		if(Bytes < 0)
		{
			if(!net_would_block())
				Disconnect("The connection to the co-create server was lost.");
			break;
		}
		m_SendOffset += Bytes;
	}
	if(m_SendOffset > 0 && m_SendOffset == m_vSend.size())
	{
		m_vSend.clear();
		m_SendOffset = 0;
	}
}

void CEditorCollab::HandleChallenge(CEditorUnpacker &Unpacker)
{
	const uint32_t Version = Unpacker.GetU32();
	const uint8_t *pSalt = Unpacker.GetRaw(SALT_SIZE);
	Unpacker.GetU8();
	if(Unpacker.Error())
	{
		Disconnect("The co-create server sent invalid data.");
		return;
	}
	if(Version != VERSION)
	{
		char aReason[256];
		str_format(aReason, sizeof(aReason), "This server uses a different version of the editor (server %d, your TexStudio %d). %s", (int)Version, VERSION, (int)Version > VERSION ? "Update TexStudio." : "The server needs an update.");
		Disconnect(aReason);
		return;
	}

	mem_copy(m_aSalt, pSalt, SALT_SIZE);
	// TexStudio: an empty password box uses the password that worked last time on this server
	m_JoinPasswordSent = m_PasswordInput.GetString();
	if(m_JoinPasswordSent.empty())
		m_JoinPasswordSent = SavedPassword(false, m_aConnectingAddress);
	const SHA256_DIGEST PasswordResponse = SecretResponse(pSalt, m_JoinPasswordSent.c_str());
	// TexStudio: coming back to an own server that was left running: its token is found by the port
	if(m_aOwnerToken[0] == '\0')
	{
		NETADDR Addr;
		if(net_addr_from_str(&Addr, m_aConnectingAddress) == 0)
			for(const SOwnServer &Server : m_vOwnServers)
				if(Server.m_Port == Addr.port)
				{
					str_copy(m_aOwnerToken, Server.m_Token.c_str());
					str_copy(m_aGameRconPassword, Server.m_GameRcon.c_str());
				}
	}
	const SHA256_DIGEST OwnerResponse = SecretResponse(pSalt, m_aOwnerToken);
	CEditorPacker Packer;
	Packer.AddU32(VERSION);
	Packer.AddStr(Client()->PlayerName());
	Packer.AddStr(g_Config.m_ClPlayerSkin);
	Packer.AddU8(g_Config.m_ClPlayerUseCustomColor);
	Packer.AddU32(g_Config.m_ClPlayerColorBody);
	Packer.AddU32(g_Config.m_ClPlayerColorFeet);
	Packer.AddRaw(&PasswordResponse, sizeof(PasswordResponse));
	Packer.AddRaw(&OwnerResponse, sizeof(OwnerResponse));
	// TexStudio: a random id kept in the settings, so the server knows you again (same zone, a reconnect replaces the old
	// connection instead of joining as "name (2)")
	if(g_Config.m_EdCocreateDevice[0] == '\0')
	{
		unsigned char aRandom[16];
		secure_random_fill(aRandom, sizeof(aRandom));
		str_hex(g_Config.m_EdCocreateDevice, sizeof(g_Config.m_EdCocreateDevice), aRandom, sizeof(aRandom));
		// str_hex puts spaces between the bytes
		char aId[33];
		int n = 0;
		for(const char *p = g_Config.m_EdCocreateDevice; *p && n < 32; p++)
			if(*p != ' ')
				aId[n++] = *p;
		aId[n] = '\0';
		str_copy(g_Config.m_EdCocreateDevice, aId);
	}
	Packer.AddStr(g_Config.m_EdCocreateDevice);
	// TexStudio: and an id of this running window: two windows of one TexStudio share the saved id, only a reconnect of
	// the same window replaces its old connection
	static char s_aInstance[17] = "";
	if(s_aInstance[0] == '\0')
	{
		unsigned char aRandom[8];
		secure_random_fill(aRandom, sizeof(aRandom));
		for(int i = 0; i < 8; i++)
			str_format(s_aInstance + i * 2, 3, "%02x", aRandom[i]);
	}
	Packer.AddStr(s_aInstance);
	QueueFrame(MakeFrame(C_HELLO, Packer));
}

void CEditorCollab::HandleRoster(CEditorUnpacker &Unpacker)
{
	std::vector<SPeer> vPeers;
	const int NumPeers = Unpacker.GetU8();
	for(int i = 0; i < NumPeers; i++)
	{
		SPeer Peer;
		Peer.m_Id = Unpacker.GetU8();
		Peer.m_Name = Unpacker.GetStr(NAME_LENGTH);
		Peer.m_Skin = Unpacker.GetStr(NAME_LENGTH);
		Peer.m_CustomColors = Unpacker.GetU8() != 0;
		Peer.m_ColorBody = Unpacker.GetU32();
		Peer.m_ColorFeet = Unpacker.GetU32();
		Peer.m_Flags = Unpacker.GetU8();
		const int NumGroups = Unpacker.GetU16();
		for(int Group = 0; Group < NumGroups && !Unpacker.Error(); Group++)
			Peer.m_Groups.insert(Unpacker.GetStr(NAME_LENGTH));
		if(!ReadAreas(Unpacker, Peer.m_vAreas))
			return;
		if(Peer.m_Id >= MAX_EDITOR_CLIENTS)
			continue;
		vPeers.push_back(std::move(Peer));
	}
	std::vector<std::string> vServerGroups;
	const int NumServerGroups = Unpacker.GetU16();
	for(int i = 0; i < NumServerGroups && !Unpacker.Error(); i++)
		vServerGroups.push_back(Unpacker.GetStr(NAME_LENGTH));
	// TexStudio: auto zone settings and all zones of this map
	SZoneSettings Zone;
	std::vector<SEditArea> vAllZones;
	if(ReadZoneSettings(Unpacker, Zone))
	{
		const int NumZones = Unpacker.GetU16();
		for(int i = 0; i < NumZones && !Unpacker.Error(); i++)
		{
			SEditArea Area;
			Area.m_Group = Unpacker.GetStr(NAME_LENGTH);
			Area.m_X0 = (int)Unpacker.GetU32();
			Area.m_Y0 = (int)Unpacker.GetU32();
			Area.m_X1 = (int)Unpacker.GetU32();
			Area.m_Y1 = (int)Unpacker.GetU32();
			vAllZones.push_back(Area);
		}
	}
	// TexStudio: tune_zone numbers taken by people
	std::map<int, std::string> TuneOwners;
	{
		const int NumOwners = Unpacker.Remaining() >= 2 ? Unpacker.GetU16() : 0;
		for(int i = 0; i < NumOwners && !Unpacker.Error(); i++)
		{
			const int Number = Unpacker.GetU8();
			TuneOwners[Number] = Unpacker.GetStr(NAME_LENGTH);
		}
	}
	if(Unpacker.Error())
		return;
	m_Zone = Zone;
	m_vAllZones = std::move(vAllZones);
	m_TuneOwners = std::move(TuneOwners);

	for(int Id = 0; Id < MAX_EDITOR_CLIENTS; Id++)
	{
		const bool Present = std::any_of(vPeers.begin(), vPeers.end(), [&](const SPeer &Peer) { return Peer.m_Id == Id; });
		if(!Present)
			m_aCursors[Id] = SRemoteCursor();
	}
	// somebody new doesn't know where our cursor is until it is sent again
	if(vPeers.size() > m_vPeers.size())
		m_ForceCursorSend = true;
	// TexStudio: areas we sent a moment ago win over an older list still on its way back
	for(SPeer &Peer : vPeers)
		for(const SPeer &Old : m_vPeers)
			if(Old.m_Id == Peer.m_Id && Old.m_AreasSentTime > 0.0f && Client()->GlobalTime() - Old.m_AreasSentTime < 2.0f)
			{
				Peer.m_vAreas = Old.m_vAreas;
				Peer.m_AreasSentTime = Old.m_AreasSentTime;
			}
	m_vPeers = std::move(vPeers);
	m_vServerGroups = std::move(vServerGroups);
	if(const SPeer *pOwn = FindPeer(m_OwnId))
	{
		// TexStudio: the admin password worked: kept for this server
		if(m_AdminLoginPending && m_OwnRosterSeen && (pOwn->m_Flags & PERM_ADMIN) && !(m_OwnFlags & PERM_ADMIN))
		{
			m_AdminLoginPending = false;
			if(SavedPassword(true, m_aConnectedAddress) != m_AdminPasswordSent)
			{
				m_SavedAdmin[m_aConnectedAddress] = m_AdminPasswordSent;
				SavePasswords();
			}
		}
		m_OwnFlags = pOwn->m_Flags;
		m_OwnRosterSeen = true;
		m_OwnGroups = pOwn->m_Groups;
		m_vOwnAreas = pOwn->m_vAreas;
		// TexStudio: just joined: the camera goes to your zone (Right click on the house button switches it off)
		if(!m_ZoneCameraDone && !m_vOwnAreas.empty())
		{
			m_ZoneCameraDone = true;
			if(g_Config.m_EdCocreateStartInZone && !m_HadSavedView) // not when you come back to your own saved view
				GoToOwnZone();
		}
	}
	if(m_PickAreaPeer >= 0 && FindPeer(m_PickAreaPeer) == nullptr)
	{
		m_PickAreaPeer = -1;
		SetNotice("The person you were choosing areas for has left.");
	}
	SendGroupsIfNeeded();
}

void CEditorCollab::SendGroupsIfNeeded()
{
	if(!(m_OwnFlags & PERM_EDIT_ALL) || AreasOnly() || m_pCollabMap == nullptr || m_Upload != EUpload::NONE)
		return;
	std::vector<std::string> vKeys = GroupKeys();
	std::vector<std::pair<int, int>> vGameLayers = GameLayers();
	if(vKeys == m_vServerGroups && vGameLayers == m_vSentGameLayers)
		return;
	CEditorPacker Packer;
	Packer.AddU16(vKeys.size());
	for(const std::string &Key : vKeys)
		Packer.AddStr(Key.c_str());
	AddGameLayers(Packer, vGameLayers);
	QueueFrame(MakeFrame(C_GROUPS, Packer));
	m_vServerGroups = std::move(vKeys);
	m_vSentGameLayers = std::move(vGameLayers);
}

void CEditorCollab::SendAreas(const SPeer &Peer, const std::vector<SEditArea> &vAreas)
{
	CEditorPacker Packer;
	Packer.AddU8(Peer.m_Id);
	AddAreas(Packer, vAreas);
	QueueFrame(MakeFrame(C_SET_AREAS, Packer));
	// TexStudio: keep the new list here at once, so an area added before the server's answer doesn't drop this one
	for(SPeer &Other : m_vPeers)
		if(Other.m_Id == Peer.m_Id)
		{
			Other.m_vAreas = vAreas;
			Other.m_AreasSentTime = Client()->GlobalTime();
		}
}

void CEditorCollab::SendZoneSettings(const SZoneSettings &Zone)
{
	CEditorPacker Packer;
	AddZoneSettings(Packer, Zone);
	QueueFrame(MakeFrame(C_ZONE_SETTINGS, Packer));
	m_Zone = Zone; // shown at once, the roster confirms it
}

// TexStudio: the zone gets one more area on that side when nothing is there (no other zone, no blocks outside zones,
// not past the left/top edge); else the whole zone moves to the first free zone place (ZonePlace order) where it fits
// with the new area, and the server tells this editor to move the person's blocks there
void CEditorCollab::SendGrowZone(const std::string &Person, int Side)
{
	// the person's areas: from the list of people here, else (away) the saved zones of this map
	std::vector<SEditArea> vAreas;
	for(const SPeer &Peer : m_vPeers)
		if(Peer.m_Name == Person)
			vAreas = Peer.m_vAreas;
	if(vAreas.empty())
		for(const SEditArea &Zone : m_vAllZones)
			if(Zone.m_Group == Person)
				vAreas.push_back(Zone);
	if(vAreas.empty() || Side < 0 || Side > 3)
		return;
	const int Amount = std::clamp(m_GrowAmount, 1, 5000);
	SEditArea Box = vAreas[0];
	for(const SEditArea &Area : vAreas)
	{
		Box.m_X0 = std::min(Box.m_X0, Area.m_X0);
		Box.m_Y0 = std::min(Box.m_Y0, Area.m_Y0);
		Box.m_X1 = std::max(Box.m_X1, Area.m_X1);
		Box.m_Y1 = std::max(Box.m_Y1, Area.m_Y1);
	}
	SEditArea Strip = Box;
	if(Side == 0)
		Strip = {"", Box.m_X0 - Amount, Box.m_Y0, Box.m_X0 - 1, Box.m_Y1};
	else if(Side == 1)
		Strip = {"", Box.m_X1 + 1, Box.m_Y0, Box.m_X1 + Amount, Box.m_Y1};
	else if(Side == 2)
		Strip = {"", Box.m_X0, Box.m_Y0 - Amount, Box.m_X1, Box.m_Y0 - 1};
	else
		Strip = {"", Box.m_X0, Box.m_Y1 + 1, Box.m_X1, Box.m_Y1 + Amount};
	const SEditArea Grown = {"", std::min(Box.m_X0, Strip.m_X0), std::min(Box.m_Y0, Strip.m_Y0), std::max(Box.m_X1, Strip.m_X1), std::max(Box.m_Y1, Strip.m_Y1)};
	const auto &&Overlap = [](const SEditArea &a, int x0, int y0, int x1, int y1) { return a.m_X0 <= x1 && x0 <= a.m_X1 && a.m_Y0 <= y1 && y0 <= a.m_Y1; };
	const auto &&Own = [&](const SEditArea &Zone) {
		return std::any_of(vAreas.begin(), vAreas.end(), [&](const SEditArea &Area) { return Area.m_X0 == Zone.m_X0 && Area.m_Y0 == Zone.m_Y0 && Area.m_X1 == Zone.m_X1 && Area.m_Y1 == Zone.m_Y1; });
	};
	const auto &&OthersIn = [&](int x0, int y0, int x1, int y1) {
		return std::any_of(m_vAllZones.begin(), m_vAllZones.end(), [&](const SEditArea &Zone) { return !Own(Zone) && Overlap(Zone, x0, y0, x1, y1); });
	};
	bool Move = Strip.m_X0 < 0 || Strip.m_Y0 < 0 || OthersIn(Strip.m_X0, Strip.m_Y0, Strip.m_X1, Strip.m_Y1) || HasBlocksIn(Strip.m_X0, Strip.m_Y0, Strip.m_X1, Strip.m_Y1);
	int NewX = 0, NewY = 0;
	if(Move)
	{
		const int W = Grown.m_X1 - Grown.m_X0, H = Grown.m_Y1 - Grown.m_Y0;
		bool Found = false;
		for(int k = 0; k < MAX_ZONE_PLACES && !Found; k++)
		{
			int x0, y0;
			ZonePlace(m_Zone, k, x0, y0);
			if(OthersIn(x0, y0, x0 + W, y0 + H))
				continue;
			// the old place must not overlap the new one (it is cleared after the copy)
			if(std::any_of(vAreas.begin(), vAreas.end(), [&](const SEditArea &Area) { return Overlap(Area, x0, y0, x0 + W, y0 + H); }))
				continue;
			if(HasBlocksIn(x0, y0, x0 + W, y0 + H))
				continue;
			NewX = x0;
			NewY = y0;
			Found = true;
		}
		if(!Found)
		{
			SetNotice("No free place for the bigger zone.");
			return;
		}
	}
	CEditorPacker Packer;
	Packer.AddU8(255); // by name
	Packer.AddU8(Side);
	Packer.AddU32(Amount);
	Packer.AddU8(Move ? 1 : 0);
	Packer.AddU32(NewX);
	Packer.AddU32(NewY);
	Packer.AddStr(Person.c_str());
	QueueFrame(MakeFrame(C_GROW_ZONE, Packer));
}

// TexStudio: the person gets one more zone: the first free zone place (no zone of anybody, no blocks outside zones), as one
// more area next to the ones they have; with it they may change all tile layers there (PERM_ZONE)
void CEditorCollab::AddZone(const SPeer &Peer)
{
	AddZoneFor(Peer.m_Name);
}

std::vector<SEditArea> CEditorCollab::AreasOf(const std::string &Person) const
{
	if(Person != EVERYONE_NAME)
		for(const SPeer &Peer : m_vPeers)
			if(Peer.m_Name == Person)
				return Peer.m_vAreas;
	std::vector<SEditArea> vAreas;
	const int Game = GameGroupIndex();
	const std::string GroupKey = Game >= 0 && Game < (int)m_vServerGroups.size() ? m_vServerGroups[Game] : "";
	for(const SEditArea &Zone : m_vAllZones)
		if(Zone.m_Group == Person)
			vAreas.push_back({GroupKey, Zone.m_X0, Zone.m_Y0, Zone.m_X1, Zone.m_Y1});
	return vAreas;
}

void CEditorCollab::SendAreasByName(const std::string &Person, const std::vector<SEditArea> &vAreas)
{
	if(Person != EVERYONE_NAME)
		for(const SPeer &Peer : m_vPeers)
			if(Peer.m_Name == Person)
			{
				const SPeer Copy = Peer;
				SendAreas(Copy, vAreas);
				goto Shown;
			}
	{
		CEditorPacker Packer;
		Packer.AddU8(255);
		AddAreas(Packer, vAreas);
		Packer.AddStr(Person.c_str());
		QueueFrame(MakeFrame(C_SET_AREAS, Packer));
	}
Shown:
	// shown at once, the roster confirms it
	m_vAllZones.erase(std::remove_if(m_vAllZones.begin(), m_vAllZones.end(), [&](const SEditArea &Zone) { return Zone.m_Group == Person; }), m_vAllZones.end());
	for(const SEditArea &Area : vAreas)
		m_vAllZones.push_back({Person, Area.m_X0, Area.m_Y0, Area.m_X1, Area.m_Y1});
}

// TexStudio: one more zone for the person (or EVERYONE_NAME): the first free zone place (no zone of anybody, none of
// their areas, no blocks), as one more area; with it they may change all tile layers there (PERM_ZONE)
void CEditorCollab::AddZoneFor(const std::string &Person)
{
	const int Game = GameGroupIndex();
	if(Game < 0 || Game >= (int)m_vServerGroups.size())
		return;
	std::vector<SEditArea> vAreas = AreasOf(Person);
	if((int)vAreas.size() >= MAX_AREAS)
	{
		SetNotice("Too many areas.");
		return;
	}
	const auto &&Overlap = [](const SEditArea &A, int x0, int y0, int x1, int y1) { return A.m_X0 <= x1 && x0 <= A.m_X1 && A.m_Y0 <= y1 && y0 <= A.m_Y1; };
	for(int k = 0; k < MAX_ZONE_PLACES; k++)
	{
		int x0, y0;
		ZonePlace(m_Zone, k, x0, y0);
		const int x1 = x0 + m_Zone.m_W - 1, y1 = y0 + m_Zone.m_H - 1;
		if(std::any_of(m_vAllZones.begin(), m_vAllZones.end(), [&](const SEditArea &Zone) { return Overlap(Zone, x0, y0, x1, y1); }))
			continue;
		if(std::any_of(vAreas.begin(), vAreas.end(), [&](const SEditArea &Area) { return Overlap(Area, x0, y0, x1, y1); }))
			continue;
		if(HasBlocksIn(x0, y0, x1, y1))
			continue;
		vAreas.push_back({m_vServerGroups[Game], x0, y0, x1, y1});
		SendAreasByName(Person, vAreas);
		for(const SPeer &Peer : m_vPeers)
			if(Peer.m_Name == Person && Person != EVERYONE_NAME && !(Peer.m_Flags & (PERM_ZONE | PERM_ADMIN | FLAG_OWNER)))
				SendPermissions(Peer, Peer.m_Flags | PERM_ZONE, Peer.m_Groups);
		char aBuf[256];
		if(Person != EVERYONE_NAME)
			str_format(aBuf, sizeof(aBuf), "%s got a zone at %d,%d - %d,%d.", Person.c_str(), x0, y0, x1, y1);
		else
			str_format(aBuf, sizeof(aBuf), "Area for everyone at %d,%d - %d,%d: anybody may build there (any tile layer).", x0, y0, x1, y1);
		SetNotice(aBuf);
		return;
	}
	SetNotice("No free zone place.");
}

// TexStudio: the zone gets smaller: the given number of tiles is cut off that side of the box of all its areas (areas
// that get empty go); blocks stay
void CEditorCollab::ShrinkZone(const std::string &Person, int Side)
{
	std::vector<SEditArea> vAreas = AreasOf(Person);
	if(vAreas.empty() || Side < 0 || Side > 3)
		return;
	const int Amount = std::clamp(m_GrowAmount, 1, 5000);
	SEditArea Box = vAreas[0];
	for(const SEditArea &Area : vAreas)
	{
		Box.m_X0 = std::min(Box.m_X0, Area.m_X0);
		Box.m_Y0 = std::min(Box.m_Y0, Area.m_Y0);
		Box.m_X1 = std::max(Box.m_X1, Area.m_X1);
		Box.m_Y1 = std::max(Box.m_Y1, Area.m_Y1);
	}
	std::vector<SEditArea> vNew;
	for(SEditArea Area : vAreas)
	{
		if(Side == 0)
			Area.m_X0 = std::max(Area.m_X0, Box.m_X0 + Amount);
		else if(Side == 1)
			Area.m_X1 = std::min(Area.m_X1, Box.m_X1 - Amount);
		else if(Side == 2)
			Area.m_Y0 = std::max(Area.m_Y0, Box.m_Y0 + Amount);
		else
			Area.m_Y1 = std::min(Area.m_Y1, Box.m_Y1 - Amount);
		if(Area.m_X0 <= Area.m_X1 && Area.m_Y0 <= Area.m_Y1)
			vNew.push_back(Area);
	}
	if(vNew.empty())
	{
		SetNotice("That would remove the whole zone. Use the x button to delete it.");
		return;
	}
	SendAreasByName(Person, vNew);
}

bool CEditorCollab::CellInPublicAreas(int x, int y) const
{
	return std::any_of(m_vAllZones.begin(), m_vAllZones.end(), [&](const SEditArea &Zone) { return Zone.m_Group == EVERYONE_NAME && Zone.Contains(x, y); });
}

bool CEditorCollab::HasBlocksIn(int X0, int Y0, int X1, int Y1) const
{
	if(m_pCollabMap == nullptr)
		return false;
	for(const auto &pGroup : m_pCollabMap->m_vpGroups)
	{
		if(pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100)
			continue;
		const int OffX = (int)std::round(pGroup->m_OffsetX / 32.0f), OffY = (int)std::round(pGroup->m_OffsetY / 32.0f);
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer.get()))
			{
				const int x0 = std::max(0, X0 + OffX), y0 = std::max(0, Y0 + OffY);
				const int x1 = std::min(pTiles->m_Width - 1, X1 + OffX), y1 = std::min(pTiles->m_Height - 1, Y1 + OffY);
				for(int y = y0; y <= y1; y++)
					for(int x = x0; x <= x1; x++)
						if(pTiles->m_pTiles[y * pTiles->m_Width + x].m_Index != 0)
							return true;
			}
			else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(pLayer.get()))
			{
				for(const CQuad &Quad : pQuads->m_vQuads)
				{
					const int x = (int)std::floor((fx2f(Quad.m_aPoints[4].x) - pGroup->m_OffsetX) / 32.0f);
					const int y = (int)std::floor((fx2f(Quad.m_aPoints[4].y) - pGroup->m_OffsetY) / 32.0f);
					if(x >= X0 && x <= X1 && y >= Y0 && y <= Y1)
						return true;
				}
			}
		}
	}
	return false;
}

// TexStudio: a camera inside the old place keeps looking at the same blocks at the new place; else it goes to the
// zone's middle. It glides there in about a second.
void CEditorCollab::FollowZone(ivec2 Delta, const SEditArea &Now)
{
	if(!IsCollabMapOpen())
		return;
	const vec2 Cur = m_pCollabMap->m_MapViewState.m_WorldOffset;
	const float OldX0 = (Now.m_X0 - Delta.x) * 32.0f, OldY0 = (Now.m_Y0 - Delta.y) * 32.0f;
	const float OldX1 = (Now.m_X1 + 1 - Delta.x) * 32.0f, OldY1 = (Now.m_Y1 + 1 - Delta.y) * 32.0f;
	vec2 Target;
	if(Cur.x >= OldX0 && Cur.x <= OldX1 && Cur.y >= OldY0 && Cur.y <= OldY1)
		Target = Cur + vec2(Delta.x, Delta.y) * 32.0f;
	else
		Target = vec2((Now.m_X0 + Now.m_X1 + 1) * 16.0f, (Now.m_Y0 + Now.m_Y1 + 1) * 16.0f);
	m_GlideFrom = Cur;
	m_GlideTo = Target;
	m_GlideStart = Client()->GlobalTime();
	m_Gliding = true;
}

void CEditorCollab::UpdateCameraGlide()
{
	if(!m_Gliding)
		return;
	if(!IsCollabMapOpen())
	{
		m_Gliding = false;
		return;
	}
	constexpr float GLIDE_TIME = 1.2f;
	const float t = std::clamp((Client()->GlobalTime() - m_GlideStart) / GLIDE_TIME, 0.0f, 1.0f);
	const float Ease = t * t * (3.0f - 2.0f * t);
	const vec2 Pos = m_GlideFrom + (m_GlideTo - m_GlideFrom) * Ease;
	m_pCollabMap->m_MapViewState.m_WorldOffset = Pos;
	m_pCollabMap->m_MapViewState.m_WorldOffsetTarget = Pos;
	if(t >= 1.0f)
		m_Gliding = false;
}

void CEditorCollab::HandleZoneView(CEditorUnpacker &Unpacker)
{
	const int Dx = (int)Unpacker.GetU32(), Dy = (int)Unpacker.GetU32();
	SEditArea Now{"", (int)Unpacker.GetU32(), (int)Unpacker.GetU32(), (int)Unpacker.GetU32(), (int)Unpacker.GetU32()};
	if(Unpacker.Error())
		return;
	SetNotice("Your zone moved to a bigger place, with everything you built.");
	FollowZone(ivec2(Dx, Dy), Now);
}

bool CEditorCollab::StepButton(const void *pId, const char *pText, const CUIRect *pRect, const char *pTooltip)
{
	const float Time = Client()->GlobalTime();
	const bool Clicked = Editor()->DoButton_Editor(pId, pText, 0, pRect, BUTTONFLAG_LEFT, pTooltip);
	if(Ui()->CheckActiveItem(pId) && Ui()->MouseButton(0))
	{
		if(m_pHeldStep != pId)
		{
			// a step at once when pressed
			m_pHeldStep = pId;
			m_HeldSince = Time;
			m_HeldNext = Time + 0.4f;
			return true;
		}
		if(Time < m_HeldNext)
			return false;
		// held: faster the longer (up to 50 steps a second), with Shift slow (4 a second)
		const float Interval = Input()->ShiftIsPressed() ? 0.25f : std::max(0.02f, 0.15f - (Time - m_HeldSince) * 0.05f);
		m_HeldNext = Time + Interval;
		return true;
	}
	if(m_pHeldStep == pId)
	{
		m_pHeldStep = nullptr; // released: the press already made its step
		return false;
	}
	return Clicked;
}

// TexStudio: the game group's tile layers (game, front, tele, ... and design layers in it) and the tile layers of every
// group that moves with it (parallax 100) get this size at least (zone people draw in all of them)
bool CEditorCollab::ResizeGameGroup(int Width, int Height)
{
	if(m_pCollabMap == nullptr || m_pCollabMap->m_pGameLayer == nullptr || m_pCollabMap->m_pGameGroup == nullptr)
		return false;
	constexpr int MAX_SIDE = 20000;
	Width = std::min(Width, MAX_SIDE);
	Height = std::min(Height, MAX_SIDE);
	bool Changed = false;
	const int NewW = std::max(Width, m_pCollabMap->m_pGameLayer->m_Width);
	const int NewH = std::max(Height, m_pCollabMap->m_pGameLayer->m_Height);
	if(NewW != m_pCollabMap->m_pGameLayer->m_Width || NewH != m_pCollabMap->m_pGameLayer->m_Height)
	{
		m_pCollabMap->m_pGameLayer->Resize(NewW, NewH); // also the front, tele, speedup, switch and tune layers
		Changed = true;
	}
	for(const auto &pGroup : m_pCollabMap->m_vpGroups)
	{
		if(pGroup != m_pCollabMap->m_pGameGroup && (pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100))
			continue;
		const int OffX = (int)std::round(pGroup->m_OffsetX / 32.0f), OffY = (int)std::round(pGroup->m_OffsetY / 32.0f);
		const int W = std::clamp(Width + OffX, 1, MAX_SIDE), H = std::clamp(Height + OffY, 1, MAX_SIDE);
		for(const auto &pLayer : pGroup->m_vpLayers)
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get()))
				if(pTiles->m_Width < W || pTiles->m_Height < H)
				{
					pTiles->Resize(std::max(W, pTiles->m_Width), std::max(H, pTiles->m_Height));
					Changed = true;
				}
	}
	if(Changed)
		m_pCollabMap->OnModify();
	return Changed;
}

// TexStudio: who makes the map big enough for all zones: the host, or (host not here) the first admin with full rights
bool CEditorCollab::MakesRoom() const
{
	if(m_OwnFlags & FLAG_OWNER)
		return true;
	if(!(m_OwnFlags & PERM_EDIT_ALL) || AreasOnly())
		return false;
	for(const SPeer &Peer : m_vPeers)
	{
		if(Peer.m_Flags & FLAG_OWNER)
			return false;
		if((Peer.m_Flags & PERM_EDIT_ALL) && (Peer.m_vAreas.empty() || (Peer.m_Flags & PERM_ADMIN)))
			return Peer.m_Id == m_OwnId; // the first admin in the list
	}
	return false;
}

void CEditorCollab::MakeRoomForZones()
{
	// not while a map or snapshot is on its way
	if(m_vAllZones.empty() || m_Upload != EUpload::NONE || m_LoadingMap || !IsCollabMapOpen())
		return;
	if(!MakesRoom())
	{
		// a zone person whose zone is (partly) outside the map: say why drawing doesn't work there yet
		if((m_OwnFlags & PERM_ZONE) && m_pCollabMap->m_pGameLayer != nullptr && Client()->GlobalTime() - m_LastDeniedTime > NOTICE_DURATION)
			for(const SEditArea &Area : m_vOwnAreas)
				if(Area.m_X1 >= m_pCollabMap->m_pGameLayer->m_Width || Area.m_Y1 >= m_pCollabMap->m_pGameLayer->m_Height)
				{
					m_LastDeniedTime = Client()->GlobalTime();
					SetNotice("Part of your zone is outside the map yet: the host (or an admin) makes the map bigger when they are online.");
					break;
				}
		return;
	}
	int Width = 0, Height = 0;
	for(const SEditArea &Area : m_vAllZones)
	{
		Width = std::max(Width, Area.m_X1 + 2);
		Height = std::max(Height, Area.m_Y1 + 2);
	}
	if(ResizeGameGroup(Width, Height))
	{
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "The map was made bigger for the edit zones: %d x %d", m_pCollabMap->m_pGameLayer->m_Width, m_pCollabMap->m_pGameLayer->m_Height);
		SetNotice(aBuf);
	}
}

// TexStudio: the server moved zones out of the way of a grown zone: their blocks (tiles of all layers, quads and sounds
// of the groups that move with the game layer) go to the new places
void CEditorCollab::MoveBlocks(const std::vector<SBlockMove> &vMoves)
{
	for(const auto &pGroup : m_pCollabMap->m_vpGroups)
	{
		// only groups that move together with the game layer
		if(pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100)
			continue;
		const int OffX = (int)std::round(pGroup->m_OffsetX / 32.0f), OffY = (int)std::round(pGroup->m_OffsetY / 32.0f);
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get()))
			{
				size_t ExtraSize;
				uint8_t *pExtra = static_cast<uint8_t *>(LayerExtraData(pTiles, &ExtraSize));
				const size_t CellSize = sizeof(CTile) + ExtraSize;
				const auto &&InLayer = [&](int x, int y) { return x >= 0 && y >= 0 && x < pTiles->m_Width && y < pTiles->m_Height; };
				// all moved blocks are read first, then their old places cleared, then written (places may overlap)
				std::vector<std::vector<uint8_t>> vBuffers(vMoves.size());
				for(size_t m = 0; m < vMoves.size(); m++)
				{
					const SBlockMove &Move = vMoves[m];
					const int W = Move.m_X1 - Move.m_X0 + 1, H = Move.m_Y1 - Move.m_Y0 + 1;
					vBuffers[m].assign((size_t)W * H * CellSize, 0);
					for(int y = 0; y < H; y++)
						for(int x = 0; x < W; x++)
						{
							const int lx = Move.m_X0 + x + OffX, ly = Move.m_Y0 + y + OffY;
							if(!InLayer(lx, ly))
								continue;
							const size_t Cell = (size_t)ly * pTiles->m_Width + lx;
							uint8_t *pOut = &vBuffers[m][((size_t)y * W + x) * CellSize];
							mem_copy(pOut, &pTiles->m_pTiles[Cell], sizeof(CTile));
							if(pExtra)
								mem_copy(pOut + sizeof(CTile), pExtra + Cell * ExtraSize, ExtraSize);
						}
				}
				for(const SBlockMove &Move : vMoves)
					for(int y = Move.m_Y0; y <= Move.m_Y1; y++)
						for(int x = Move.m_X0; x <= Move.m_X1; x++)
						{
							const int lx = x + OffX, ly = y + OffY;
							if(!InLayer(lx, ly))
								continue;
							const size_t Cell = (size_t)ly * pTiles->m_Width + lx;
							mem_zero(&pTiles->m_pTiles[Cell], sizeof(CTile));
							if(pExtra)
								mem_zero(pExtra + Cell * ExtraSize, ExtraSize);
						}
				for(size_t m = 0; m < vMoves.size(); m++)
				{
					const SBlockMove &Move = vMoves[m];
					const int W = Move.m_X1 - Move.m_X0 + 1, H = Move.m_Y1 - Move.m_Y0 + 1;
					for(int y = 0; y < H; y++)
						for(int x = 0; x < W; x++)
						{
							const int lx = Move.m_NewX + x + OffX, ly = Move.m_NewY + y + OffY;
							if(!InLayer(lx, ly))
								continue;
							const size_t Cell = (size_t)ly * pTiles->m_Width + lx;
							const uint8_t *pIn = &vBuffers[m][((size_t)y * W + x) * CellSize];
							mem_copy(&pTiles->m_pTiles[Cell], pIn, sizeof(CTile));
							if(pExtra)
								mem_copy(pExtra + Cell * ExtraSize, pIn + sizeof(CTile), ExtraSize);
						}
				}
				pTiles->FlagModified(0, 0, pTiles->m_Width, pTiles->m_Height);
			}
			else
			{
				// a quad or sound moves when its middle is inside a moved block
				const auto &&MoveFor = [&](const CPoint &Point) -> const SBlockMove * {
					const int x = (int)std::floor((fx2f(Point.x) - pGroup->m_OffsetX) / 32.0f);
					const int y = (int)std::floor((fx2f(Point.y) - pGroup->m_OffsetY) / 32.0f);
					for(const SBlockMove &Move : vMoves)
						if(x >= Move.m_X0 && x <= Move.m_X1 && y >= Move.m_Y0 && y <= Move.m_Y1)
							return &Move;
					return nullptr;
				};
				if(CLayerQuads *pQuads = dynamic_cast<CLayerQuads *>(pLayer.get()))
				{
					for(CQuad &Quad : pQuads->m_vQuads)
						if(const SBlockMove *pMove = MoveFor(Quad.m_aPoints[4]))
							for(CPoint &Point : Quad.m_aPoints)
							{
								Point.x += i2fx((pMove->m_NewX - pMove->m_X0) * 32);
								Point.y += i2fx((pMove->m_NewY - pMove->m_Y0) * 32);
							}
				}
				else if(CLayerSounds *pSounds = dynamic_cast<CLayerSounds *>(pLayer.get()))
				{
					for(CSoundSource &Source : pSounds->m_vSources)
						if(const SBlockMove *pMove = MoveFor(Source.m_Position))
						{
							Source.m_Position.x += i2fx((pMove->m_NewX - pMove->m_X0) * 32);
							Source.m_Position.y += i2fx((pMove->m_NewY - pMove->m_Y0) * 32);
						}
				}
			}
		}
	}
}

// TexStudio: Shift while moving an area: its left/top edge goes to the nearest edge that makes it touch or line up with
// another area, or to a zone place column/row
ivec2 CEditorCollab::SnapAreaMove(ivec2 Delta) const
{
	const int W = m_MoveArea.m_X1 - m_MoveArea.m_X0 + 1, H = m_MoveArea.m_Y1 - m_MoveArea.m_Y0 + 1;
	const int X = m_MoveArea.m_X0 + Delta.x, Y = m_MoveArea.m_Y0 + Delta.y;
	std::vector<int> vX, vY;
	const int Zw = std::max(1, m_Zone.m_W), Zh = std::max(1, m_Zone.m_H);
	for(int k = -1; k <= 1; k++)
	{
		vX.push_back(m_Zone.m_X + ((X - m_Zone.m_X) / Zw + k) * Zw);
		vY.push_back(m_Zone.m_Y + ((Y - m_Zone.m_Y) / Zh + k) * Zh);
	}
	for(const SEditArea &Area : m_vAllZones)
	{
		if(Area.m_Group == m_MoveAreaPerson && Area.m_X0 == m_MoveArea.m_X0 && Area.m_Y0 == m_MoveArea.m_Y0 && Area.m_X1 == m_MoveArea.m_X1 && Area.m_Y1 == m_MoveArea.m_Y1)
			continue;
		for(int v : {Area.m_X1 + 1, Area.m_X0 - W, Area.m_X0, Area.m_X1 - W + 1})
			vX.push_back(v);
		for(int v : {Area.m_Y1 + 1, Area.m_Y0 - H, Area.m_Y0, Area.m_Y1 - H + 1})
			vY.push_back(v);
	}
	// TexStudio: only edges up to 10 tiles away pull the area (else it follows the mouse)
	const auto &&Nearest = [](int Value, const std::vector<int> &vValues) {
		int Best = Value, BestDist = 11;
		for(int v : vValues)
			if(v >= 0 && std::abs(v - Value) < BestDist)
			{
				BestDist = std::abs(v - Value);
				Best = v;
			}
		return Best;
	};
	return ivec2(Nearest(X, vX) - m_MoveArea.m_X0, Nearest(Y, vY) - m_MoveArea.m_Y0);
}

// TexStudio: the place an area is dragged to can't take it (past the left/top edge, or over somebody else's zone,
// whose blocks would be overwritten); the outline is red then
bool CEditorCollab::AreaMoveBlocked(char *pReason, int ReasonSize) const
{
	const SEditArea New{m_MoveArea.m_Group, m_MoveArea.m_X0 + m_MoveDelta.x, m_MoveArea.m_Y0 + m_MoveDelta.y, m_MoveArea.m_X1 + m_MoveDelta.x, m_MoveArea.m_Y1 + m_MoveDelta.y};
	if(New.m_X0 < 0 || New.m_Y0 < 0)
	{
		str_copy(pReason, "An area can't go past the left or top edge of the map.", ReasonSize);
		return true;
	}
	for(const SEditArea &Zone : m_vAllZones)
		if(Zone.m_Group != m_MoveAreaPerson && Zone.m_X0 <= New.m_X1 && New.m_X0 <= Zone.m_X1 && Zone.m_Y0 <= New.m_Y1 && New.m_Y0 <= Zone.m_Y1)
		{
			str_format(pReason, ReasonSize, "That place is in the zone of %s. Pick a free place.", Zone.m_Group.c_str());
			return true;
		}
	return false;
}

// TexStudio: the edges being dragged go to the tile border under the mouse (Shift: to other areas' edges within 10 tiles)
void CEditorCollab::UpdateAreaResize(vec2 MouseWorld)
{
	if(m_pCollabMap == nullptr || m_pCollabMap->m_pGameGroup == nullptr)
		return;
	const float OffX = m_pCollabMap->m_pGameGroup->m_OffsetX, OffY = m_pCollabMap->m_pGameGroup->m_OffsetY;
	const int Bx = (int)std::round((MouseWorld.x - OffX) / 32.0f), By = (int)std::round((MouseWorld.y - OffY) / 32.0f);
	const auto &&Snap = [&](int Value, bool Vertical) {
		if(!Input()->ShiftIsPressed())
			return Value;
		int Best = Value, BestDist = 11;
		for(const SEditArea &Zone : m_vAllZones)
		{
			if(Zone.m_Group == m_ResizePerson && Zone.m_X0 == m_ResizeArea.m_X0 && Zone.m_Y0 == m_ResizeArea.m_Y0 && Zone.m_X1 == m_ResizeArea.m_X1 && Zone.m_Y1 == m_ResizeArea.m_Y1)
				continue;
			const int a = Vertical ? Zone.m_X0 : Zone.m_Y0, b = (Vertical ? Zone.m_X1 : Zone.m_Y1) + 1;
			for(int v : {a, b})
				if(std::abs(v - Value) < BestDist)
				{
					BestDist = std::abs(v - Value);
					Best = v;
				}
		}
		return Best;
	};
	SEditArea New = m_ResizeArea;
	if(m_ResizeEdges & 1)
		New.m_X0 = std::min(Snap(Bx, true), New.m_X1);
	if(m_ResizeEdges & 2)
		New.m_X1 = std::max(Snap(Bx, true) - 1, New.m_X0);
	if(m_ResizeEdges & 4)
		New.m_Y0 = std::min(Snap(By, false), New.m_Y1);
	if(m_ResizeEdges & 8)
		New.m_Y1 = std::max(Snap(By, false) - 1, New.m_Y0);
	m_ResizeNew = New;
}

bool CEditorCollab::AreaResizeBlocked(char *pReason, int ReasonSize) const
{
	const SEditArea &New = m_ResizeNew;
	if(New.m_X0 < 0 || New.m_Y0 < 0)
	{
		str_copy(pReason, "An area can't go past the left or top edge of the map.", ReasonSize);
		return true;
	}
	for(const SEditArea &Zone : m_vAllZones)
		if(Zone.m_Group != m_ResizePerson && Zone.m_X0 <= New.m_X1 && New.m_X0 <= Zone.m_X1 && Zone.m_Y0 <= New.m_Y1 && New.m_Y0 <= Zone.m_Y1)
		{
			str_format(pReason, ReasonSize, "That would cover the zone of %s.", Zone.m_Group.c_str());
			return true;
		}
	return false;
}

void CEditorCollab::ApplyAreaResize()
{
	char aReason[160];
	if(AreaResizeBlocked(aReason, sizeof(aReason)))
	{
		SetNotice(aReason);
		return;
	}
	const SEditArea Old = m_ResizeArea, New = m_ResizeNew;
	if(Old.m_X0 == New.m_X0 && Old.m_Y0 == New.m_Y0 && Old.m_X1 == New.m_X1 && Old.m_Y1 == New.m_Y1)
		return;
	std::vector<SEditArea> vAreas = AreasOf(m_ResizePerson);
	auto It = std::find_if(vAreas.begin(), vAreas.end(), [&](const SEditArea &Area) { return Area.m_X0 == Old.m_X0 && Area.m_Y0 == Old.m_Y0 && Area.m_X1 == Old.m_X1 && Area.m_Y1 == Old.m_Y1; });
	if(It == vAreas.end())
		return;
	It->m_X0 = New.m_X0;
	It->m_Y0 = New.m_Y0;
	It->m_X1 = New.m_X1;
	It->m_Y1 = New.m_Y1;
	SendAreasByName(m_ResizePerson, vAreas);
	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "The area of %s is now %d x %d.", m_ResizePerson.c_str(), New.m_X1 - New.m_X0 + 1, New.m_Y1 - New.m_Y0 + 1);
	SetNotice(aBuf);
}

// TexStudio: the area goes to its new place (the person must be here); with ed_cocreate_move_contents everything inside
// (tiles of all parallax-100 tile layers, quads, sounds) moves with it once, now
void CEditorCollab::ApplyAreaMove()
{
	if(m_MoveDelta == ivec2(0, 0) || !IsCollabMapOpen() || !(m_OwnFlags & PERM_ADMIN))
		return;
	const SEditArea Old = m_MoveArea;
	const SEditArea New{Old.m_Group, Old.m_X0 + m_MoveDelta.x, Old.m_Y0 + m_MoveDelta.y, Old.m_X1 + m_MoveDelta.x, Old.m_Y1 + m_MoveDelta.y};
	char aReason[160];
	if(AreaMoveBlocked(aReason, sizeof(aReason)))
	{
		SetNotice(aReason);
		return;
	}
	const auto &&Same = [](const SEditArea &A, const SEditArea &B) { return A.m_X0 == B.m_X0 && A.m_Y0 == B.m_Y0 && A.m_X1 == B.m_X1 && A.m_Y1 == B.m_Y1; };
	std::vector<SEditArea> vAreas = AreasOf(m_MoveAreaPerson);
	auto It = std::find_if(vAreas.begin(), vAreas.end(), [&](const SEditArea &Area) { return Same(Area, Old); });
	if(It == vAreas.end())
		return;
	It->m_X0 = New.m_X0;
	It->m_Y0 = New.m_Y0;
	It->m_X1 = New.m_X1;
	It->m_Y1 = New.m_Y1;
	SendAreasByName(m_MoveAreaPerson, vAreas);
	if(g_Config.m_EdCocreateMoveContents && (m_OwnFlags & PERM_EDIT_ALL))
	{
		ResizeGameGroup(New.m_X1 + 2, New.m_Y1 + 2);
		MoveBlocks({{Old.m_X0, Old.m_Y0, Old.m_X1, Old.m_Y1, New.m_X0, New.m_Y0}});
		m_pCollabMap->OnModify();
		SetNotice("The area moved with everything inside.");
	}
	else
		SetNotice("The area moved (its blocks stayed).");
}

void CEditorCollab::HandleZoneMoves(CEditorUnpacker &Unpacker)
{
	std::vector<SBlockMove> vMoves;
	const int Num = Unpacker.GetU16();
	for(int i = 0; i < Num && i < 1000 && !Unpacker.Error(); i++)
	{
		SBlockMove Move;
		Move.m_X0 = (int)Unpacker.GetU32();
		Move.m_Y0 = (int)Unpacker.GetU32();
		Move.m_X1 = (int)Unpacker.GetU32();
		Move.m_Y1 = (int)Unpacker.GetU32();
		Move.m_NewX = (int)Unpacker.GetU32();
		Move.m_NewY = (int)Unpacker.GetU32();
		vMoves.push_back(Move);
	}
	SEditArea Grown{"", (int)Unpacker.GetU32(), (int)Unpacker.GetU32(), (int)Unpacker.GetU32(), (int)Unpacker.GetU32()};
	if(Unpacker.Error() || !IsCollabMapOpen() || !(m_OwnFlags & PERM_EDIT_ALL))
		return;
	int Width = Grown.m_X1 + 2, Height = Grown.m_Y1 + 2;
	for(const SBlockMove &Move : vMoves)
	{
		Width = std::max(Width, Move.m_NewX + (Move.m_X1 - Move.m_X0) + 2);
		Height = std::max(Height, Move.m_NewY + (Move.m_Y1 - Move.m_Y0) + 2);
	}
	ResizeGameGroup(Width, Height);
	if(vMoves.empty())
		return;

	MoveBlocks(vMoves);
	m_pCollabMap->OnModify();
	SetNotice("The zone moved to a free place with its blocks and grew there; its old place is free.");
	FollowZone(ivec2(vMoves[0].m_NewX - vMoves[0].m_X0, vMoves[0].m_NewY - vMoves[0].m_Y0), Grown);
}

void CEditorCollab::SendPermissions(const SPeer &Peer, int Flags, const std::set<std::string> &Groups)
{
	CEditorPacker Packer;
	Packer.AddU8(Peer.m_Id);
	Packer.AddU8(Flags & PERM_MASK);
	Packer.AddU16(Groups.size());
	for(const std::string &Group : Groups)
		Packer.AddStr(Group.c_str());
	QueueFrame(MakeFrame(C_SET_PERMISSIONS, Packer));
}

void CEditorCollab::SendKick(const SPeer &Peer, bool Ban)
{
	CEditorPacker Packer;
	Packer.AddU8(Peer.m_Id);
	Packer.AddU8(Ban ? 1 : 0);
	QueueFrame(MakeFrame(C_KICK, Packer));
}

void CEditorCollab::RefetchWholeMap(const char *pWhy)
{
	CollabLog("[%d %s] getting the whole map again: %s", m_Index, m_aServerName, pWhy);
	// without our snapshot hash the server sends the whole map, and it is loaded again (not applied as changed blocks)
	m_vSnapBase.clear();
	m_SnapBaseHash = {};
	m_vSaveBase.clear();
	m_SaveBaseHash = {};
	m_InstalledContent = -1;
	m_AwaitingMap = true;
	m_vPendingStruct.clear();
	m_LastResyncTime = Client()->GlobalTime();
	m_LastResyncSent = m_LastResyncTime;
	QueueFrame(MakeFrame(C_RESYNC));
}

bool CEditorCollab::MapLooksEmptied(const char *pWhat)
{
	if(m_pCollabMap == nullptr || m_InstalledContent < 50)
		return false;
	int Layers = 0;
	const int64_t Now = CountMapContent(m_pCollabMap, &Layers);
	if(Now * 10 >= m_InstalledContent && Layers * 2 >= m_InstalledLayers)
		return false;
	char aBuf[256];
	str_format(aBuf, sizeof(aBuf), "%s stopped: the map in your editor has %lld blocks and quads (%d layers), the server sent %lld (%d layers)",
		pWhat, (long long)Now, Layers, (long long)m_InstalledContent, m_InstalledLayers);
	RefetchWholeMap(aBuf);
	SetNotice("Your editor's co-create map looked empty, so it was not sent. Getting the map from the server again.");
	return true;
}

void CEditorCollab::RequestResync()
{
	// TexStudio: each resync loads the whole map again; when they keep coming (an operation that never fits) the wait
	// doubles up to 30 s, so a big map can't be reloaded many times a second
	const float Time = Client()->GlobalTime();
	if(Time - m_LastResyncSent > 30.0f)
		m_ResyncWait = RESYNC_INTERVAL;
	if(Time - m_LastResyncTime < RESYNC_INTERVAL || Time - m_LastResyncSent < m_ResyncWait)
		return;
	if(Time - m_LastResyncSent < m_ResyncWait + 5.0f)
		m_ResyncWait = std::min(30.0f, m_ResyncWait * 2.0f);
	m_LastResyncTime = Time;
	m_LastResyncSent = Time;
	// TexStudio: tell the server which snapshot we already have, so it can send only the changed blocks
	if(!m_vSnapBase.empty())
		QueueFrame(MakeFrame(C_RESYNC, m_SnapBaseHash.data, sizeof(m_SnapBaseHash.data)));
	else
		QueueFrame(MakeFrame(C_RESYNC));
}

void CEditorCollab::HandleSnapshotResult(CEditorUnpacker &Unpacker)
{
	const int Result = Unpacker.GetU8();
	const uint32_t Epoch = Unpacker.GetU32();
	const uint32_t Seq = Unpacker.GetU32();
	if(Unpacker.Error() || m_Upload != EUpload::WAITING)
		return;

	m_Upload = EUpload::NONE;
	if(Result == SNAPSHOT_ACCEPTED)
	{
		m_Epoch = Epoch;
		m_Seq = Seq;
	}
	else if(Result == SNAPSHOT_RETRY)
	{
		BeginUpload();
	}
}

void CEditorCollab::HandleFrame(int Type, const uint8_t *pPayload, size_t Size)
{
	CEditorUnpacker Unpacker(pPayload, Size);
	switch(Type)
	{
	case S_CHALLENGE:
		HandleChallenge(Unpacker);
		break;
	case S_REJECT:
	{
		const std::string Reason = Unpacker.GetStr();
		// TexStudio: a wrong password (changed on the server) is forgotten and asked for again
		const bool WrongPassword = str_startswith(Reason.c_str(), "Wrong password (") != nullptr;
		char aAddress[sizeof(m_aConnectingAddress)];
		str_copy(aAddress, m_aConnectingAddress);
		if(WrongPassword)
			ForgetPassword(false, aAddress);
		Disconnect(Reason.c_str());
		if(WrongPassword)
		{
			m_AddressInput.Set(aAddress);
			OpenPasswordPrompt(false, Ui()->Screen()->w / 2.0f - 110.0f, Ui()->Screen()->h / 3.0f);
		}
		break;
	}
	case S_WELCOME:
	{
		m_OwnId = Unpacker.GetU8();
		const std::string ServerName = Unpacker.GetStr(NAME_LENGTH);
		const std::string MapName = Unpacker.GetStr(IO_MAX_PATH_LENGTH);
		str_copy(m_aServerName, ServerName.c_str());
		str_copy(m_aServerMapName, fs_filename(MapName.c_str()));
		str_copy(m_aGameServer, Unpacker.GetStr(sizeof(m_aGameServer)).c_str());
		str_copy(m_aConnectedAddress, m_aConnectingAddress);
		m_State = EState::ONLINE;
		RememberServer(m_aConnectingAddress);
		CollabLog("[%d %s] joined %s as id %d, map '%s', game server '%s'", m_Index, m_aServerName, m_aConnectingAddress, m_OwnId, m_aServerMapName, m_aGameServer);
		// TexStudio: the same server joined twice by another address (127.0.0.1 / home / internet): the two connections of
		// this window replaced each other on the server again and again; the newer one leaves, its tab stays the old one
		{
			CEditorCollab *pSame = nullptr;
			Editor()->ForEachCollab([&](CEditorCollab &Other) {
				if(&Other != this && Other.m_State == EState::ONLINE && str_comp(Other.m_aServerName, m_aServerName) == 0 &&
					str_comp(Other.m_aServerMapName, m_aServerMapName) == 0 && str_comp(Other.m_aGameServer, m_aGameServer) == 0)
					pSame = &Other;
			});
			if(pSame != nullptr)
			{
				CollabLog("[%d %s] already joined in connection %d (%s): this one leaves", m_Index, m_aServerName, pSame->m_Index, pSame->m_aConnectedAddress);
				Disconnect();
				for(size_t i = 0; i < Editor()->m_vpMaps.size(); i++)
					if(Editor()->m_vpMaps[i].get() == pSame->m_pCollabMap)
						Editor()->SelectMap(i);
				return;
			}
		}
		// TexStudio: joining a co-create server connects your game to its game server too (when you aren't in a game);
		// leaving the game server later still doesn't pull you back
		if(g_Config.m_EdCocreateAutoconnect && !m_GameAutoConnectAllowed && Client()->State() == IClient::STATE_OFFLINE)
		{
			m_GameAutoConnectAllowed = true;
			m_GameConnectTried = false;
		}
		// TexStudio: the correct co-create password is also the game server's password
		// (not rcon/admin), so connecting to the game server doesn't ask for it again.
		// g_Config.m_Password is the game password box buffer (not saved to config).
		if(!m_JoinPasswordSent.empty())
			str_copy(g_Config.m_Password, m_JoinPasswordSent.c_str());
		// TexStudio: the join password worked: kept for this server
		if(!m_JoinPasswordSent.empty() && SavedPassword(false, m_aConnectingAddress) != m_JoinPasswordSent)
		{
			m_SavedJoin[m_aConnectingAddress] = m_JoinPasswordSent;
			SavePasswords();
		}
		// TexStudio: the admin password saved for this server logs in by itself (no notice when the server has none);
		// the old single admin password (ed_cocreate_admin_login) is tried where none is saved yet
		{
			std::string Admin = SavedPassword(true, m_aConnectingAddress);
			if(Admin.empty())
				Admin = g_Config.m_EdCocreateAdminLogin;
			m_AdminInput.Set(Admin.c_str());
			if(!Admin.empty() && g_Config.m_EdCocreateAdminOn)
				SendAdminLogin(Admin.c_str(), true);
		}
		break;
	}
	case S_ROSTER:
		HandleRoster(Unpacker);
		break;
	case S_SAVED:
	{
		const int Author = Unpacker.GetU8();
		const bool Reload = Unpacker.GetU8() != 0;
		if(!Unpacker.Error())
		{
			// TexStudio: who saved last, shown in the top bar of the editor
			const SPeer *pAuthor = FindPeer(Author);
			char aTime[16];
			str_timestamp_format(aTime, sizeof(aTime), "%H:%M");
			str_format(m_aLastSaved, sizeof(m_aLastSaved), "Map saved by %s at %s", pAuthor != nullptr ? pAuthor->m_Name.c_str() : "?", aTime);
			// the server now has this file: the next save sends only what changed since
			if(Author == m_OwnId && !m_vSaveSent.empty())
			{
				m_vSaveBase = m_vSaveSent;
				m_SaveBaseHash = m_SaveSentHash;
			}
			else if(Author != m_OwnId)
			{
				m_vSaveBase.clear();
				m_SaveBaseHash = {};
			}
		}
		// the host may be the one with the rcon login, so it reloads as well
		if(!Unpacker.Error() && Reload && (Author == m_OwnId || (m_OwnFlags & FLAG_OWNER)))
		{
			m_ReloadPending = true;
			m_ReloadAuthTried = false;
			m_ReloadTime = Client()->GlobalTime();
		}
		break;
	}
	case S_SNAPSHOT:
	{
		const uint32_t Epoch = Unpacker.GetU32();
		const uint32_t Seq = Unpacker.GetU32();
		// anything older than the map the host just opened must not replace it
		if(Unpacker.Error() || m_LoadingMap)
			break;
		HandleSnapshotBytes(Epoch, Seq, Unpacker.Current(), Unpacker.Remaining());
		break;
	}
	case S_SNAPSHOT_BLOCKS:
	{
		// TexStudio: only the changed data blocks of the snapshot; assembled from the snapshot we have
		const uint32_t Epoch = Unpacker.GetU32();
		const uint32_t Seq = Unpacker.GetU32();
		const uint8_t *pBaseHash = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		const uint8_t *pNewHash = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		std::vector<uint8_t> vNew;
		if(Unpacker.Error() || m_LoadingMap || pBaseHash == nullptr || pNewHash == nullptr ||
			m_vSnapBase.empty() || mem_comp(&m_SnapBaseHash, pBaseHash, sizeof(SHA256_DIGEST)) != 0 ||
			!ReadChangedBlocks(Unpacker, m_vSnapBase.data(), m_vSnapBase.size(), vNew) ||
			sha256(vNew.data(), vNew.size()) != *reinterpret_cast<const SHA256_DIGEST *>(pNewHash))
		{
			// the base doesn't fit: ask again without one, the server then sends the whole snapshot
			m_vSnapBase.clear();
			m_SnapBaseHash = {};
			m_LastResyncTime = -100.0f;
			RequestResync();
			break;
		}
		HandleSnapshotBytes(Epoch, Seq, vNew.data(), vNew.size());
		break;
	}
	case S_SNAPSHOT_RESULT:
		if(!m_LoadingMap)
			HandleSnapshotResult(Unpacker);
		break;
	case S_ZONE_MOVES:
		HandleZoneMoves(Unpacker);
		break;
	case S_ZONE_VIEW:
		HandleZoneView(Unpacker);
		break;
	case S_SAVE_FULL:
		// the server doesn't have our base (somebody else saved, the server restarted): the whole map
		if(!m_vSaveSent.empty())
		{
			log_info("collab", "save: the server wants the whole map (%d bytes)", (int)m_vSaveSent.size());
			QueueFrame(MakeFrame(m_SaveSentAuto ? C_AUTOSAVE : C_SAVE, m_vSaveSent.data(), m_vSaveSent.size()));
		}
		break;
	case S_GAME_RCON:
	{
		// TexStudio: an admin gets the game server's rcon password and logs in by itself (UpdateGameRcon), like the host
		const std::string Password = Unpacker.GetStr(sizeof(m_aGameRconPassword));
		if(Unpacker.Error() || (m_OwnFlags & FLAG_OWNER))
			break;
		if(Password.empty())
		{
			if(m_aGameRconPassword[0] != '\0' && Client()->RconAuthed())
				Client()->Rcon("logout");
			m_aGameRconPassword[0] = '\0';
		}
		else
			str_copy(m_aGameRconPassword, Password.c_str());
		m_GameRconTried = false;
		m_GameRconTries = 0;
		m_GameRconDone = false;
		break;
	}
	case S_GAME_MAP:
	{
		// TexStudio: somebody changed the game server's map (sv_map): save ours on the server, then open that map
		const std::string Path = Unpacker.GetStr(IO_MAX_PATH_LENGTH);
		if(Unpacker.Error() || Path.empty() || !(m_OwnFlags & FLAG_OWNER) || m_pCollabMap == nullptr)
			break;
		str_copy(m_aGameMapPending, Path.c_str());
		const auto &&ErrorHandler = [this](const char *pErrorMessage) {
			SetNotice(pErrorMessage);
		};
		Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
		if(MapLooksEmptied("Saving before the map change"))
			m_aGameMapPending[0] = '\0';
		else if(!m_SavePending && !Editor()->IsSaving(m_aSaveMap) && m_pCollabMap->Save(m_aSaveMap, ErrorHandler))
		{
			m_SavePending = true;
			m_pCollabMap->m_Modified = false;
		}
		else if(!m_SavePending)
			FollowGameMap();
		break;
	}
	case S_MAP_NAME:
	{
		const std::string MapName = Unpacker.GetStr(IO_MAX_PATH_LENGTH);
		if(Unpacker.Error())
			break;
		str_copy(m_aServerMapName, fs_filename(MapName.c_str()));
		m_ServerMapChanged = true;
		break;
	}
	case S_LOAD_RESULT:
	{
		const uint32_t Epoch = Unpacker.GetU32();
		const uint32_t Seq = Unpacker.GetU32();
		if(Unpacker.Error() || m_LoadsInFlight == 0)
			break;
		m_LoadsInFlight--;
		// the host may have opened yet another map in the meantime
		if(m_LoadsInFlight == 0 && m_Upload == EUpload::WAITING)
		{
			m_Upload = EUpload::NONE;
			m_LoadingMap = false;
			m_Epoch = Epoch;
			m_Seq = Seq;
		}
		break;
	}
	case S_BANS:
	{
		std::vector<SBannedMapper> vBans;
		const int NumBans = Unpacker.GetU8();
		for(int i = 0; i < NumBans; i++)
		{
			SBannedMapper Ban;
			Ban.m_Id = Unpacker.GetU32();
			Ban.m_Name = Unpacker.GetStr(NAME_LENGTH);
			vBans.push_back(std::move(Ban));
		}
		if(!Unpacker.Error())
			m_vBans = std::move(vBans);
		break;
	}
	case S_OP:
	{
		const uint32_t Epoch = Unpacker.GetU32();
		const uint32_t Seq = Unpacker.GetU32();
		Unpacker.GetU8();
		if(Unpacker.Error() || m_LoadingMap || Epoch != m_Epoch || !IsCollabMapOpen())
			break;
		m_Seq = Seq;
		// TexStudio: structure changes (OP_STRUCT): our own one comes back (already done here); others' changes sent
		// before it are in the old places; somebody else's structure change in between makes the server refuse ours
		if(m_AwaitingMap)
			break;
		{
			const int Author = pPayload[8];
			const int Kind = Size > 9 ? pPayload[9] : -1;
			if(Kind == OP_STRUCT && !m_vPendingStruct.empty())
			{
				if(Author == m_OwnId)
					m_vPendingStruct.pop_front();
				else
					RefetchWholeMap("two structure changes at the same time");
				break;
			}
		}
		ApplyOperation(Unpacker);
		break;
	}
	case S_CURSOR:
	{
		const int Id = Unpacker.GetU8();
		const float X = Unpacker.GetF32();
		const float Y = Unpacker.GetF32();
		const int Raw = Unpacker.GetU8();
		const int CursorType = Raw & ~CURSOR_AWAY_FLAG;
		if(Unpacker.Error() || Id >= MAX_EDITOR_CLIENTS || CursorType >= CEditor::NUM_CURSORS)
			break;
		SRemoteCursor &Cursor = m_aCursors[Id];
		Cursor.m_Away = (Raw & CURSOR_AWAY_FLAG) != 0;
		Cursor.m_Target = vec2(X, Y);
		if(!Cursor.m_Active)
			Cursor.m_Position = Cursor.m_Target;
		Cursor.m_Active = true;
		Cursor.m_Type = CursorType;
		break;
	}
	case S_NOTICE:
	{
		const std::string Text = Unpacker.GetStr();
		if(!Unpacker.Error())
			SetNotice(Text.c_str());
		// TexStudio: a wrong admin password (changed on the server) is forgotten
		if(!Unpacker.Error() && Text == "Wrong admin password." && m_AdminLoginPending)
		{
			m_AdminLoginPending = false;
			ForgetPassword(true, m_aConnectedAddress);
			if(m_AdminPasswordSent == g_Config.m_EdCocreateAdminLogin)
				g_Config.m_EdCocreateAdminLogin[0] = '\0';
			m_AdminInput.Clear();
		}
		break;
	}
	default:
		break;
	}
}

// TexStudio: remember the snapshot bytes and their hash (the base of changed-block saves/resyncs)
void CEditorCollab::SetSnapBase(const uint8_t *pData, size_t Size)
{
	m_vSnapBase.assign(pData, pData + Size);
	m_SnapBaseHash = Size > 0 ? sha256(pData, Size) : SHA256_DIGEST{};
}

// TexStudio: the server we created in the background sent back the map we saved for it. Instead of
// reloading that map (the freeze) and losing what was edited meanwhile, the open map becomes the
// co-create map in place. The shadow copy is built from the snapshot in the background; once ready,
// the normal diff sends every edit made while the server was creating.
bool CEditorCollab::TryAdoptHostMap(const uint8_t *pData, size_t Size)
{
	if(m_pHostAdoptMap == nullptr || m_ServerMapChanged)
		return false;
	CEditorMap *pAdopt = m_pHostAdoptMap;
	m_pHostAdoptMap = nullptr;
	const bool Open = std::any_of(Editor()->m_vpMaps.begin(), Editor()->m_vpMaps.end(),
		[&](const std::unique_ptr<CEditorMap> &pMap) { return pMap.get() == pAdopt; });
	if(!Open || str_comp(pAdopt->m_aFilename, m_aHostAdoptFilename) != 0)
		return false; // map tab closed meanwhile: load the snapshot as before
	m_pCollabMap = pAdopt;
	m_ReplaceSelectedMap = false;
	// capture the open map's structure for the background shadow builder
	auto pJob = std::make_shared<SShadowJob>();
	pJob->m_vSnapshot.assign(pData, pData + Size);
	pJob->m_vvStructure.resize(pAdopt->m_vpGroups.size());
	for(size_t g = 0; g < pAdopt->m_vpGroups.size(); g++)
	{
		const auto &vpLayers = pAdopt->m_vpGroups[g]->m_vpLayers;
		pJob->m_vvStructure[g].resize(vpLayers.size());
		for(size_t l = 0; l < vpLayers.size(); l++)
		{
			SShadowJob::SLayerInfo &Info = pJob->m_vvStructure[g][l];
			CLayer *pLayer = vpLayers[l].get();
			Info.m_Type = pLayer->m_Type;
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer))
			{
				Info.m_Width = pTiles->m_Width;
				Info.m_Height = pTiles->m_Height;
				size_t ExtraSize = 0;
				LayerExtraData(pTiles, &ExtraSize);
				Info.m_ExtraSize = ExtraSize;
				Info.m_ExtraKind = pTiles->m_HasTele ? 1 : pTiles->m_HasSpeedup ? 2 : pTiles->m_HasSwitch ? 3 : pTiles->m_HasTune ? 4 : pTiles->m_HasFront ? 5 : 0;
			}
			else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(pLayer))
				Info.m_NumItems = (int)pQuads->m_vQuads.size();
			else if(const CLayerSounds *pSounds = dynamic_cast<const CLayerSounds *>(pLayer))
				Info.m_NumItems = (int)pSounds->m_vSources.size();
		}
	}
	m_pShadowJob = pJob;
	m_ShadowBuilding = true;
	std::thread([pJob]() { RunShadowJob(pJob); }).detach();
	SetNotice("Co-create server is online — changes you made while it was creating are being sent.");
	log_info("collab", "host map adopted in place, shadow building in background (%d snapshot bytes)", (int)Size);
	m_InstalledContent = CountMapContent(m_pCollabMap, &m_InstalledLayers);
	CollabLog("[%d %s] your open map became the server's map: %d layers, %lld blocks and quads", m_Index, m_aServerName, m_InstalledLayers, (long long)m_InstalledContent);
	return true;
}

void CEditorCollab::UpdateShadowJob()
{
	if(!m_ShadowBuilding || m_pShadowJob == nullptr || !m_pShadowJob->m_Done)
		return;
	const std::shared_ptr<SShadowJob> pJob = m_pShadowJob;
	m_pShadowJob = nullptr;
	m_ShadowBuilding = false;
	if(m_State != EState::ONLINE || !IsCollabMapOpen())
		return;
	if(pJob->m_Ok && !pJob->m_Mismatch)
	{
		m_vvShadow = std::move(pJob->m_vvShadow);
		m_vShadowSettings = std::move(pJob->m_vSettings);
		// structural changes made while creating differ from this and go as a whole-map upload;
		// tile edits diff against the shadow above
		m_ShadowFingerprint = m_HostAdoptFingerprint;
		m_ShadowMediaFingerprint = 0; // TexStudio: layers not known by pointer here: a structure change uploads the whole map
		m_vShadowGroups.clear();
		m_LastDiffModified = -1.0f; // compare right away, even if nothing was marked since
		log_info("collab", "shadow ready: edits made while creating are sent now");
	}
	else
	{
		// structure changed while creating (or snapshot unreadable): send the whole current map,
		// which keeps every edit; the server replaces its copy with it
		log_info("collab", "shadow not usable (mismatch=%d), uploading current map instead", pJob->m_Mismatch ? 1 : 0);
		BeginUpload();
	}
}

void CEditorCollab::HandleSnapshotBytes(uint32_t Epoch, uint32_t Seq, const uint8_t *pData, size_t Size)
{
	m_vPendingStruct.clear(); // TexStudio: the whole map: nothing of ours is waiting any more
	m_AwaitingMap = false;
	if(TryAdoptHostMap(pData, Size))
	{
		SetSnapBase(pData, Size);
		m_Epoch = Epoch;
		m_Seq = Seq;
		m_LastResyncTime = -100.0f;
		m_vSentGameLayers.clear();
		SendGroupsIfNeeded();
		return;
	}
	if(!InstallMap(pData, Size))
	{
		Disconnect("Could not load the map of the co-create server.");
		return;
	}
	SetSnapBase(pData, Size);
	m_Epoch = Epoch;
	m_Seq = Seq;
	m_LastResyncTime = -100.0f;
	m_vSentGameLayers.clear();
	SendGroupsIfNeeded();
}

// TexStudio: a co-create save that sends only the changed data blocks; the server assembles the standard
// .map from its block store. False = the caller falls back to the byte-range delta or the whole map.
bool CEditorCollab::BuildSaveBlocks(const std::vector<uint8_t> &vNew, bool Auto, CEditorPacker &Packer)
{
	const bool UseSaveBase = !m_vSaveBase.empty();
	const std::vector<uint8_t> &vBase = UseSaveBase ? m_vSaveBase : m_vSnapBase;
	if(vBase.empty())
		return false;
	m_SaveSentHash = sha256(vNew.data(), vNew.size());
	Packer.AddU8(Auto ? 1 : 0);
	const SHA256_DIGEST &BaseHash = UseSaveBase ? m_SaveBaseHash : m_SnapBaseHash;
	Packer.AddRaw(BaseHash.data, sizeof(BaseHash.data));
	size_t Literal = 0;
	if(!AddChangedBlocks(Packer, vBase.data(), vBase.size(), vNew.data(), vNew.size(), &Literal))
		return false;
	log_info("collab", "save: sending %d changed block bytes of %d (the server has the rest)", (int)Literal, (int)vNew.size());
	return true;
}

// TexStudio: apply a snapshot to the open co-create map when only tile data changed: the changed tile
// blocks are decompressed into the existing layers, everything else (images, textures, quads, envelopes,
// view, selection) stays as it is. Any structural difference returns false and the caller loads the whole
// map like before. The shadow copy is updated for the changed layers, so local edits keep diffing right.
bool CEditorCollab::TryApplyChangedBlocks(const uint8_t *pData, size_t Size)
{
	if(!IsCollabMapOpen() || m_ServerMapChanged || m_vSnapBase.empty())
		return false;
	SDatafileLayout OldLayout, NewLayout;
	if(!ParseDatafileLayout(m_vSnapBase.data(), m_vSnapBase.size(), OldLayout) ||
		!ParseDatafileLayout(pData, Size, NewLayout))
		return false;
	// same structure: header counts, item types, item offsets and the items themselves identical
	// (only data offsets/sizes and the data blocks may differ)
	if(OldLayout.m_Version != NewLayout.m_Version || OldLayout.m_NumItemTypes != NewLayout.m_NumItemTypes ||
		OldLayout.m_NumItems != NewLayout.m_NumItems || OldLayout.m_NumData != NewLayout.m_NumData ||
		OldLayout.m_ItemSize != NewLayout.m_ItemSize)
		return false;
	const size_t TypesAndOffsets = 36 + (size_t)NewLayout.m_NumItemTypes * 12 + (size_t)NewLayout.m_NumItems * 4;
	if(mem_comp(m_vSnapBase.data() + 36, pData + 36, TypesAndOffsets - 36) != 0)
		return false;
	const size_t ItemsStart = NewLayout.m_PrefixSize - NewLayout.m_ItemSize;
	const size_t OldItemsStart = OldLayout.m_PrefixSize - OldLayout.m_ItemSize;
	if(mem_comp(m_vSnapBase.data() + OldItemsStart, pData + ItemsStart, NewLayout.m_ItemSize) != 0)
		return false;

	// which data block belongs to which tile layer (layer items in save order = group/layer traversal order)
	struct SBlockTarget
	{
		int m_Group = -1, m_Layer = -1;
		int m_Kind = -1; // 0 tiles, 1 extra (tele/speedup/switch/tune)
	};
	std::vector<SBlockTarget> vTargets(NewLayout.m_NumData);
	{
		// find the layer items in the items region
		const auto &&U32 = [&](const uint8_t *pBytes, size_t Offset) {
			return (uint32_t)pBytes[Offset] | ((uint32_t)pBytes[Offset + 1] << 8) | ((uint32_t)pBytes[Offset + 2] << 16) | ((uint32_t)pBytes[Offset + 3] << 24);
		};
		std::vector<std::pair<int, int>> vLayerOrder; // (group, layer) in traversal order
		for(size_t g = 0; g < m_pCollabMap->m_vpGroups.size(); g++)
			for(size_t l = 0; l < m_pCollabMap->m_vpGroups[g]->m_vpLayers.size(); l++)
				vLayerOrder.emplace_back((int)g, (int)l);
		size_t LayerItem = 0;
		for(uint32_t t = 0; t < NewLayout.m_NumItemTypes; t++)
		{
			const size_t TypeOffset = 36 + (size_t)t * 12;
			const uint32_t Type = U32(pData, TypeOffset);
			const uint32_t Start = U32(pData, TypeOffset + 4);
			const uint32_t Num = U32(pData, TypeOffset + 8);
			if(Type != MAPITEMTYPE_LAYER)
				continue;
			if(Num != vLayerOrder.size())
				return false;
			for(uint32_t i = 0; i < Num; i++, LayerItem++)
			{
				const size_t ItemOffset = ItemsStart + U32(pData, 36 + (size_t)NewLayout.m_NumItemTypes * 12 + (size_t)(Start + i) * 4);
				if(ItemOffset + 8 > NewLayout.m_PrefixSize)
					return false;
				const uint32_t ItemSize = U32(pData, ItemOffset + 4);
				const uint8_t *pItem = pData + ItemOffset + 8;
				if(ItemOffset + 8 + ItemSize > NewLayout.m_PrefixSize || ItemSize < sizeof(CMapItemLayer))
					return false;
				CMapItemLayer LayerHead;
				mem_copy(&LayerHead, pItem, sizeof(LayerHead));
				const auto &[Group, Layer] = vLayerOrder[LayerItem];
				CLayer *pExisting = m_pCollabMap->m_vpGroups[Group]->m_vpLayers[Layer].get();
				if(LayerHead.m_Type != pExisting->m_Type)
					return false;
				if(LayerHead.m_Type != LAYERTYPE_TILES)
					continue;
				if(ItemSize < sizeof(CMapItemLayerTilemap))
					return false;
				CMapItemLayerTilemap TileItem;
				mem_copy(&TileItem, pItem, sizeof(TileItem));
				CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pExisting);
				if(pTiles == nullptr || TileItem.m_Width != pTiles->m_Width || TileItem.m_Height != pTiles->m_Height)
					return false;
				const auto &&Mark = [&](int DataIndex, int Kind) {
					if(DataIndex < 0)
						return true;
					if(DataIndex >= (int)vTargets.size() || vTargets[DataIndex].m_Kind != -1)
						return false;
					vTargets[DataIndex] = SBlockTarget{Group, Layer, Kind};
					return true;
				};
				// the m_Data of a tele/front/... layer is an empty placeholder block, not its tiles
				const bool HasExtra = TileItem.m_Tele >= 0 || TileItem.m_Speedup >= 0 || TileItem.m_Front >= 0 || TileItem.m_Switch >= 0 || TileItem.m_Tune >= 0;
				if(!(HasExtra || Mark(TileItem.m_Data, 0)) || !Mark(TileItem.m_Front, 0) ||
					!Mark(TileItem.m_Tele, 1) || !Mark(TileItem.m_Speedup, 1) ||
					!Mark(TileItem.m_Switch, 1) || !Mark(TileItem.m_Tune, 1))
					return false;
			}
		}
		if(LayerItem != vLayerOrder.size())
			return false;
	}

	// decompress every changed block first: nothing is applied unless all of them check out
	struct SChange
	{
		int m_Group, m_Layer, m_Kind;
		std::vector<uint8_t> vData;
	};
	std::vector<SChange> vChanges;
	for(size_t i = 0; i < NewLayout.m_vBlocks.size(); i++)
	{
		const auto &[NewOffset, NewLen] = NewLayout.m_vBlocks[i];
		const auto &[OldOffset, OldLen] = OldLayout.m_vBlocks[i];
		if(NewLen == OldLen && mem_comp(m_vSnapBase.data() + OldOffset, pData + NewOffset, NewLen) == 0)
			continue;
		const SBlockTarget &Target = vTargets[i];
		if(Target.m_Kind < 0)
			return false; // an image/quad/envelope/... block changed: load the whole map
		CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(m_pCollabMap->m_vpGroups[Target.m_Group]->m_vpLayers[Target.m_Layer].get());
		if(pTiles == nullptr)
			return false;
		size_t CellSize = sizeof(CTile);
		if(Target.m_Kind == 1)
		{
			LayerExtraData(pTiles, &CellSize);
			if(CellSize == 0)
				return false;
		}
		const size_t Expected = (size_t)pTiles->m_Width * pTiles->m_Height * CellSize;
		const size_t Uncompressed = NewLayout.m_Version == 4 ? NewLayout.m_vUncompressedSizes[i] : NewLen;
		if(Uncompressed != Expected)
			return false;
		SChange Change{Target.m_Group, Target.m_Layer, Target.m_Kind, std::vector<uint8_t>(Expected)};
		if(NewLayout.m_Version == 4)
		{
			unsigned long DestLen = Expected;
			if(uncompress(Change.vData.data(), &DestLen, pData + NewOffset, NewLen) != Z_OK || DestLen != Expected)
				return false;
		}
		else
			mem_copy(Change.vData.data(), pData + NewOffset, Expected);
		vChanges.push_back(std::move(Change));
	}

	for(const SChange &Change : vChanges)
	{
		CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(m_pCollabMap->m_vpGroups[Change.m_Group]->m_vpLayers[Change.m_Layer].get());
		if(Change.m_Kind == 0)
			mem_copy(pTiles->m_pTiles, Change.vData.data(), Change.vData.size());
		else
		{
			size_t CellSize;
			void *pExtra = LayerExtraData(pTiles, &CellSize);
			mem_copy(pExtra, Change.vData.data(), Change.vData.size());
		}
		pTiles->m_FarDirty = true;
		// the shadow copy follows, so the next local diff does not resend these tiles as our edit
		if(Change.m_Group < (int)m_vvShadow.size() && Change.m_Layer < (int)m_vvShadow[Change.m_Group].size())
		{
			SLayerShadow &Shadow = m_vvShadow[Change.m_Group][Change.m_Layer];
			if(Change.m_Kind == 0)
				Shadow.m_vData = Change.vData;
			else
				Shadow.m_vExtra = Change.vData;
		}
	}
	log_info("collab", "snapshot: applied %d changed tile blocks to the open map, no reload", (int)vChanges.size());
	if(!vChanges.empty())
		m_InstalledContent = CountMapContent(m_pCollabMap, &m_InstalledLayers);
	return true;
}

bool CEditorCollab::InstallMap(const uint8_t *pData, size_t Size)
{
	// TexStudio: a snapshot that only changed tile data goes into the open map directly
	if(TryApplyChangedBlocks(pData, Size))
	{
		m_Upload = EUpload::NONE;
		return true;
	}
	Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(m_aReceivedMap, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	const bool Written = io_write(File, pData, Size) == Size;
	if(io_close(File) != 0 || !Written)
		return false;

	std::unique_ptr<CEditorMap> pNewMap = std::make_unique<CEditorMap>(Editor());
	const auto &&ErrorHandler = [](const char *pErrorMessage) {
		log_error("editor/collab", "%s", pErrorMessage);
	};
	Editor()->m_pTextureDonor = IsCollabMapOpen() ? m_pCollabMap : nullptr; // TexStudio: unchanged images keep their textures
	const bool Loaded = pNewMap->Load(m_aReceivedMap, IStorage::TYPE_SAVE, ErrorHandler);
	Editor()->m_pTextureDonor = nullptr;
	if(!Loaded)
		return false;

	auto &vpMaps = Editor()->m_vpMaps;
	size_t Index = vpMaps.size();
	bool NewTab = false;
	bool KeptView = false; // your hidden groups / layers of the map before
	const bool OtherMap = m_ServerMapChanged;
	if(IsCollabMapOpen())
	{
		for(size_t i = 0; i < vpMaps.size(); i++)
			if(vpMaps[i].get() == m_pCollabMap)
				Index = i;
	}
	else if(m_ReplaceSelectedMap)
	{
		Index = Editor()->m_SelectedMap;
	}
	m_ReplaceSelectedMap = false;

	if(Index < vpMaps.size())
	{
		CEditorMap *pOld = vpMaps[Index].get();
		if(m_ServerMapChanged)
		{
			str_format(pNewMap->m_aFilename, sizeof(pNewMap->m_aFilename), "maps/%s", m_aServerMapName);
			pNewMap->m_ValidSaveFilename = false;
		}
		else
		{
			str_copy(pNewMap->m_aFilename, pOld->m_aFilename);
			pNewMap->m_ValidSaveFilename = pOld->m_ValidSaveFilename;
			pNewMap->m_MapViewState = pOld->m_MapViewState;
		}
		// TexStudio: the view buttons stay as they were when the map comes again (a resync / save of somebody else turned Zoom off)
		pNewMap->m_PreviewZoom = pOld->m_PreviewZoom;
		pNewMap->m_ShowDetail = pOld->m_ShowDetail;
		// TexStudio: and your hidden groups / layers (the map of somebody else carries their visibility)
		KeptView = !m_ServerMapChanged && pOld->m_vpGroups.size() == pNewMap->m_vpGroups.size();
		if(KeptView)
			for(size_t g = 0; g < pNewMap->m_vpGroups.size(); g++)
			{
				pNewMap->m_vpGroups[g]->m_Visible = pOld->m_vpGroups[g]->m_Visible;
				if(pOld->m_vpGroups[g]->m_vpLayers.size() == pNewMap->m_vpGroups[g]->m_vpLayers.size())
					for(size_t l = 0; l < pNewMap->m_vpGroups[g]->m_vpLayers.size(); l++)
						pNewMap->m_vpGroups[g]->m_vpLayers[l]->m_Visible = pOld->m_vpGroups[g]->m_vpLayers[l]->m_Visible;
			}
		if(!m_ServerMapChanged && pOld->m_SelectedGroup >= 0 && pOld->m_SelectedGroup < (int)pNewMap->m_vpGroups.size())
		{
			const int NumLayers = pNewMap->m_vpGroups[pOld->m_SelectedGroup]->m_vpLayers.size();
			std::vector<int> vLayers;
			for(int Layer : pOld->m_vSelectedLayers)
				if(Layer >= 0 && Layer < NumLayers)
					vLayers.push_back(Layer);
			if(!vLayers.empty())
			{
				pNewMap->m_SelectedGroup = pOld->m_SelectedGroup;
				pNewMap->m_vSelectedLayers = std::move(vLayers);
			}
		}
		if(Index == Editor()->m_SelectedMap)
			Editor()->Reset();
		vpMaps[Index] = std::move(pNewMap);
	}
	else
	{
		str_format(pNewMap->m_aFilename, sizeof(pNewMap->m_aFilename), "maps/%s", m_aServerMapName[0] != '\0' ? m_aServerMapName : "editor_server.map");
		pNewMap->m_ValidSaveFilename = false;
		if(!m_Background)
			Editor()->Reset();
		vpMaps.push_back(std::move(pNewMap));
		Index = vpMaps.size() - 1;
		// TexStudio: a save/snapshot arriving while you play (editor in background)
		// must not switch your current session/tab; only an explicit join in the
		// foreground selects the new tab.
		if(!m_Background)
		{
			Editor()->m_SelectedMap = Index;
			Editor()->m_MapTabsRevealSelected = true;
		}
		NewTab = true;
	}

	// TexStudio: not your view from before: everything shown (never what somebody else had hidden), then your own
	// saved view of this server (editor/view/cocreate_<server>.txt in your settings folder) when it comes new
	if(!KeptView)
		for(auto &pGroup : vpMaps[Index]->m_vpGroups)
		{
			pGroup->m_Visible = true;
			for(auto &pLayer : pGroup->m_vpLayers)
				pLayer->m_Visible = true;
		}

	Editor()->UpdateMapDisplayNames();
	if(Index == Editor()->m_SelectedMap)
	{
		for(CEditorComponent &Component : Editor()->m_vComponents)
			Component.OnMapLoad();
	}

	m_ServerMapChanged = false;
	m_pCollabMap = vpMaps[Index].get();
	if((NewTab || OtherMap) && Index == Editor()->m_SelectedMap && Editor()->LoadMapView())
	{
		// TexStudio: your view of this server's map from last time; the camera stays where you left it
		m_HadSavedView = true;
		m_ZoneCameraDone = true;
		m_Gliding = false;
	}
	m_Upload = EUpload::NONE;
	BuildShadow();
	m_ShadowFingerprint = Fingerprint();
	m_InstalledContent = CountMapContent(m_pCollabMap, &m_InstalledLayers);
	CollabLog("[%d %s] map loaded: %d bytes, %d layers, %lld blocks and quads, tab %d of %d%s%s, shown tab %d%s", m_Index, m_aServerName, (int)Size,
		m_InstalledLayers, (long long)m_InstalledContent, (int)Index, (int)vpMaps.size(), NewTab ? " (new tab)" : "", OtherMap ? " (other map)" : "",
		Editor()->m_SelectedMap, m_Background ? " (in the game)" : "");
	return true;
}

void CEditorCollab::BuildShadow()
{
	// TexStudio: the map settings as they are on the server (tune_zone lines of non-admins go as OP_SETTINGS)
	m_vShadowSettings.clear();
	for(const CEditorMapSetting &Setting : m_pCollabMap->m_vSettings)
		m_vShadowSettings.emplace_back(Setting.m_aCommand);
	m_vvShadow.clear();
	m_vvShadow.resize(m_pCollabMap->m_vpGroups.size());
	m_vShadowGroups.clear();
	m_ShadowMediaFingerprint = MediaFingerprint();
	for(size_t Group = 0; Group < m_pCollabMap->m_vpGroups.size(); Group++)
	{
		const auto &vpLayers = m_pCollabMap->m_vpGroups[Group]->m_vpLayers;
		m_vShadowGroups.push_back(m_pCollabMap->m_vpGroups[Group].get());
		m_vvShadow[Group].resize(vpLayers.size());
		for(size_t Layer = 0; Layer < vpLayers.size(); Layer++)
		{
			SLayerShadow &Shadow = m_vvShadow[Group][Layer];
			ShadowInfo(Shadow, vpLayers[Layer].get());
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(vpLayers[Layer].get()))
			{
				const size_t NumCells = (size_t)pTiles->m_Width * pTiles->m_Height;
				const uint8_t *pData = reinterpret_cast<const uint8_t *>(pTiles->m_pTiles);
				Shadow.m_vData.assign(pData, pData + NumCells * sizeof(CTile));
				size_t ExtraSize;
				const uint8_t *pExtra = static_cast<const uint8_t *>(LayerExtraData(pTiles, &ExtraSize));
				if(pExtra != nullptr)
					Shadow.m_vExtra.assign(pExtra, pExtra + NumCells * ExtraSize);
			}
			else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(vpLayers[Layer].get()))
			{
				const uint8_t *pData = reinterpret_cast<const uint8_t *>(pQuads->m_vQuads.data());
				Shadow.m_vData.assign(pData, pData + pQuads->m_vQuads.size() * sizeof(CQuad));
			}
			else if(const CLayerSounds *pSounds = dynamic_cast<const CLayerSounds *>(vpLayers[Layer].get()))
			{
				const uint8_t *pData = reinterpret_cast<const uint8_t *>(pSounds->m_vSources.data());
				Shadow.m_vData.assign(pData, pData + pSounds->m_vSources.size() * sizeof(CSoundSource));
			}
		}
	}
}

uint64_t CEditorCollab::Fingerprint() const
{
	return FingerprintOf(m_pCollabMap);
}

uint64_t CEditorCollab::FingerprintOf(const CEditorMap *pMap) const
{
	CFingerprint Hash;
	Hash.AddStr(pMap->m_MapInfo.m_aAuthor);
	Hash.AddStr(pMap->m_MapInfo.m_aVersion);
	Hash.AddStr(pMap->m_MapInfo.m_aCredits);
	Hash.AddStr(pMap->m_MapInfo.m_aLicense);
	Hash.AddInt(pMap->m_vSettings.size());
	for(const CEditorMapSetting &Setting : pMap->m_vSettings)
		Hash.AddStr(Setting.m_aCommand);
	Hash.AddInt(pMap->m_vpImages.size());
	for(const auto &pImage : pMap->m_vpImages)
	{
		Hash.AddStr(pImage->m_aName);
		Hash.AddInt(pImage->m_External);
		Hash.AddInt(pImage->m_Width);
		Hash.AddInt(pImage->m_Height);
	}
	Hash.AddInt(pMap->m_vpSounds.size());
	for(const auto &pSound : pMap->m_vpSounds)
	{
		Hash.AddStr(pSound->m_aName);
		Hash.AddInt(pSound->m_DataSize);
	}
	Hash.AddInt(pMap->m_vpEnvelopes.size());
	for(const auto &pEnvelope : pMap->m_vpEnvelopes)
	{
		Hash.AddStr(pEnvelope->m_aName);
		Hash.AddInt(pEnvelope->m_Synchronized);
		Hash.AddInt(pEnvelope->GetChannels());
		Hash.Add(pEnvelope->m_vPoints.data(), pEnvelope->m_vPoints.size() * sizeof(CEnvPoint_runtime));
		Hash.AddInt(pEnvelope->m_vPoints.size());
	}
	Hash.AddInt(pMap->m_vpGroups.size());
	for(const auto &pGroup : pMap->m_vpGroups)
	{
		Hash.AddStr(pGroup->m_aName);
		Hash.AddInt(pGroup->m_OffsetX);
		Hash.AddInt(pGroup->m_OffsetY);
		Hash.AddInt(pGroup->m_ParallaxX);
		Hash.AddInt(pGroup->m_ParallaxY);
		Hash.AddInt(pGroup->m_UseClipping);
		Hash.AddInt(pGroup->m_ClipX);
		Hash.AddInt(pGroup->m_ClipY);
		Hash.AddInt(pGroup->m_ClipW);
		Hash.AddInt(pGroup->m_ClipH);
		Hash.AddInt(pGroup->m_GameGroup);
		Hash.AddInt(pGroup->m_vpLayers.size());
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			Hash.AddStr(pLayer->m_aName);
			Hash.AddInt(pLayer->m_Type);
			Hash.AddInt(pLayer->m_Flags);
			if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer.get()))
			{
				Hash.AddInt(pTiles->m_Width);
				Hash.AddInt(pTiles->m_Height);
				Hash.AddInt(pTiles->m_Image);
				Hash.Add(&pTiles->m_Color, sizeof(pTiles->m_Color));
				Hash.AddInt(pTiles->m_ColorEnv);
				Hash.AddInt(pTiles->m_ColorEnvOffset);
				Hash.AddInt(pTiles->m_AutomapperConfig);
				Hash.AddInt(pTiles->m_AutomapperReference);
				Hash.AddInt(pTiles->m_Seed);
				Hash.AddInt(pTiles->m_AutoAutomapper);
			}
			else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(pLayer.get()))
			{
				Hash.AddInt(pQuads->m_Image);
			}
			else if(const CLayerSounds *pSounds = dynamic_cast<const CLayerSounds *>(pLayer.get()))
			{
				Hash.AddInt(pSounds->m_Sound);
			}
		}
	}
	return Hash.m_Hash;
}

std::vector<std::string> CEditorCollab::GroupKeys() const
{
	std::vector<std::string> vKeys;
	for(size_t Group = 0; Group < m_pCollabMap->m_vpGroups.size() && Group < MAX_GROUPS; Group++)
	{
		const char *pName = m_pCollabMap->m_vpGroups[Group]->m_aName;
		if(pName[0] != '\0')
		{
			vKeys.emplace_back(pName);
		}
		else
		{
			char aKey[16];
			str_format(aKey, sizeof(aKey), "#%d", (int)Group);
			vKeys.emplace_back(aKey);
		}
	}
	return vKeys;
}

bool CEditorCollab::CellInOwnAreas(int Group, int x, int y) const
{
	// areas are drawn in the game group, the same cells count in the other groups
	if(Group < 0)
		return false;
	return std::any_of(m_vOwnAreas.begin(), m_vOwnAreas.end(), [&](const SEditArea &Area) { return Area.Contains(x, y); });
}

// TexStudio: with edit areas (and not the owner) game layer tiles may change only inside them, ticked groups
// everywhere (or with PERM_AREA_GROUPS also only inside them), nothing else
bool CEditorCollab::AreasOnly() const
{
	return !(m_OwnFlags & (FLAG_OWNER | PERM_ADMIN)) && !m_vOwnAreas.empty(); // TexStudio: areas never limit the host or admins
}

int CEditorCollab::GameGroupIndex() const
{
	if(m_pCollabMap == nullptr)
		return -1;
	for(size_t Group = 0; Group < m_pCollabMap->m_vpGroups.size(); Group++)
		if(m_pCollabMap->m_vpGroups[Group] == m_pCollabMap->m_pGameGroup)
			return Group;
	return -1;
}

// TexStudio: game, front, tele, speedup, switch and tune layers as (group, layer)
std::vector<std::pair<int, int>> CEditorCollab::GameLayers() const
{
	std::vector<std::pair<int, int>> vLayers;
	if(m_pCollabMap == nullptr)
		return vLayers;
	for(size_t Group = 0; Group < m_pCollabMap->m_vpGroups.size(); Group++)
	{
		const auto &vpLayers = m_pCollabMap->m_vpGroups[Group]->m_vpLayers;
		for(size_t Layer = 0; Layer < vpLayers.size() && (int)vLayers.size() < MAX_GAME_LAYERS; Layer++)
		{
			const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(vpLayers[Layer].get());
			if(pTiles && (pTiles->m_HasGame || pTiles->m_HasFront || pTiles->m_HasTele || pTiles->m_HasSpeedup || pTiles->m_HasSwitch || pTiles->m_HasTune))
				vLayers.emplace_back(Group, Layer);
		}
	}
	return vLayers;
}

bool CEditorCollab::CanEditGroup(int Group) const
{
	const bool HasGroup = Group < (int)m_vServerGroups.size() && m_OwnGroups.count(m_vServerGroups[Group]) != 0;
	if(AreasOnly())
		return Group != GameGroupIndex() && !(m_OwnFlags & PERM_AREA_GROUPS) && HasGroup;
	if(m_OwnFlags & PERM_EDIT_ALL)
		return true;
	return HasGroup;
}

void CEditorCollab::FlushLocalChanges()
{
	if(!IsCollabMapOpen())
		return;
	if(m_Upload != EUpload::NONE || m_LoadingMap || m_ShadowBuilding)
		return; // TexStudio: shadow still building after background creation; diff follows when ready
	// TexStudio: comparing a big map costs time, so only when something can have changed: the map was marked as
	// changed, or every 2 s while keys / the mouse are used in the editor (changes that weren't marked).
	// While playing in the game nobody edits here, so only a marked change counts.
	// TexStudio: while the mouse button is held (drawing) only the boxes the layers marked are compared, so drawing
	// stays as smooth as offline; the full compare follows when the button is let go
	const bool Drawing = !m_Background && (Input()->KeyIsPressed(KEY_MOUSE_1) || m_TestDrawing);
	if(!Drawing)
	{
		const float Time = Client()->GlobalTime();
		const bool Marked = m_pCollabMap->m_LastModifiedTime != m_LastDiffModified;
		const bool Safety = !m_Background && Time - m_LastActivity < 5.0f && Time - m_LastFullDiff >= 2.0f;
		if(!Marked && !Safety)
			return;
		m_LastDiffModified = m_pCollabMap->m_LastModifiedTime;
		m_LastFullDiff = Time;
	}

	if(Fingerprint() != m_ShadowFingerprint)
	{
		// TexStudio: people who may not send the whole map: changed tune_zone lines go as an OP_SETTINGS (when allowed)
		// TexStudio: only map settings changed: everybody (also the host and admins) sends just those lines; before, a
		// full-rights change uploaded the whole map and everybody else had to reload it (a frozen screen on big maps)
		if(SendSettingsChanges())
			return;
		// TexStudio: groups/layers moved, their settings, envelopes, plain layers added/deleted: only that structure goes
		// (OP_STRUCT); before, the whole map went and everybody else reloaded it
		if(SendStructureChanges())
			return;
		if(!(m_OwnFlags & PERM_EDIT_ALL) || AreasOnly())
		{
			const float Time = Client()->GlobalTime();
			if(Time - m_LastDeniedTime > NOTICE_DURATION)
			{
				m_LastDeniedTime = Time;
				SetNotice("You don't have the permission to change this. The change was undone.");
			}
			RequestResync();
			return;
		}
		// wait until the user has finished this change, for example dragging a slider
		if(Ui()->ActiveItem() == nullptr && !Input()->KeyIsPressed(KEY_MOUSE_1))
			BeginUpload();
		return;
	}
	DiffLayers(Drawing);
}

// TexStudio: the tele numbers / types of the layer differ from the shadow somewhere
static bool ExtraDifferentAny(const CLayerTele *pTele, const std::vector<uint8_t> &vShadowExtra, size_t NumCells)
{
	return vShadowExtra.size() >= NumCells * sizeof(CTeleTile) && mem_comp(pTele->m_pTeleTile, vShadowExtra.data(), NumCells * sizeof(CTeleTile)) != 0;
}

void CEditorCollab::DiffLayers(bool Fast)
{
	bool Denied = false;
	bool DeniedLayer = false; // TexStudio: with edit areas, a change in a layer they don't allow
	bool DeniedQuadArea = false; // TexStudio: a quad change (partly) outside your areas
	bool DeniedSpawn = false;
	int DeniedTele = 0;
	for(size_t Group = 0; Group < m_pCollabMap->m_vpGroups.size(); Group++)
	{
		const bool CanEdit = CanEditGroup(Group);
		// TexStudio: without the whole group, tiles inside your edit areas still go through: game layers of the game
		// group, and with PERM_AREA_GROUPS all tile layers of the ticked groups
		const bool IsGameGroup = (int)Group == GameGroupIndex();
		// TexStudio: inside your areas every tile layer of every group, and quads that lie inside them
		const bool HasAreas = !CanEdit && !m_vOwnAreas.empty(); // (the server's group list isn't needed for areas)
		// TexStudio: areas for everybody: any tile layer of any group
		const bool HasPublic = !CanEdit && Group < m_vServerGroups.size() && std::any_of(m_vAllZones.begin(), m_vAllZones.end(), [](const SEditArea &Zone) { return Zone.m_Group == EVERYONE_NAME; });
		const auto &vpLayers = m_pCollabMap->m_vpGroups[Group]->m_vpLayers;
		for(size_t Layer = 0; Layer < vpLayers.size(); Layer++)
		{
			SLayerShadow &Shadow = m_vvShadow[Group][Layer];
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(vpLayers[Layer].get()))
			{
				// TexStudio: areas allow only the game layers (game, front, tele, speedup, switch, tune)
				const bool LayerOwnAreas = HasAreas;
				// TexStudio: the Everyone areas: game layers, or every tile layer when the host/admins allow it
				const bool IsGameKind = pTiles->m_HasGame || pTiles->m_HasFront || pTiles->m_HasTele || pTiles->m_HasSpeedup || pTiles->m_HasSwitch || pTiles->m_HasTune;
				const bool LayerPublic = HasPublic && (m_Zone.m_EveryoneAll || IsGameKind);
				const bool LayerAreas = LayerOwnAreas || LayerPublic;
				size_t ExtraSize;
				uint8_t *pExtra = static_cast<uint8_t *>(LayerExtraData(pTiles, &ExtraSize));
				const size_t NumCells = (size_t)pTiles->m_Width * pTiles->m_Height;
				// TexStudio: Fast (while drawing): only the box the layer marked as changed, no full compare of a big map
				const int RectX0 = Fast ? std::max(0, pTiles->m_DirtyX0) : 0, RectY0 = Fast ? std::max(0, pTiles->m_DirtyY0) : 0;
				const int RectX1 = Fast ? std::min(pTiles->m_Width - 1, pTiles->m_DirtyX1) : pTiles->m_Width - 1;
				const int RectY1 = Fast ? std::min(pTiles->m_Height - 1, pTiles->m_DirtyY1) : pTiles->m_Height - 1;
				pTiles->m_DirtyX0 = pTiles->m_DirtyY0 = 1 << 30;
				pTiles->m_DirtyX1 = pTiles->m_DirtyY1 = -1;
				if(Shadow.m_vData.size() != NumCells * sizeof(CTile) || (pExtra != nullptr && Shadow.m_vExtra.size() != NumCells * ExtraSize))
					continue;
				if(RectX0 > RectX1 || RectY0 > RectY1)
					continue;
				const bool TilesChanged = NumCells > 0 && (Fast || mem_comp(pTiles->m_pTiles, Shadow.m_vData.data(), NumCells * sizeof(CTile)) != 0);
				const bool ExtraChanged = NumCells > 0 && pExtra != nullptr && (Fast || mem_comp(pExtra, Shadow.m_vExtra.data(), NumCells * ExtraSize) != 0);
				if(!TilesChanged && !ExtraChanged)
					continue;
				if(!CanEdit && !LayerAreas)
				{
					Denied = true;
					DeniedLayer = DeniedLayer || AreasOnly() || !m_vOwnAreas.empty();
					mem_copy(pTiles->m_pTiles, Shadow.m_vData.data(), NumCells * sizeof(CTile));
					if(pExtra != nullptr)
						mem_copy(pExtra, Shadow.m_vExtra.data(), NumCells * ExtraSize);
					continue;
				}

				const size_t CellSize = sizeof(CTile) + ExtraSize;
				const uint8_t *pTileBytes = reinterpret_cast<const uint8_t *>(pTiles->m_pTiles);
				CEditorPacker Cells;
				size_t NumDiffs = 0;
				const auto &&SendCells = [&]() {
					if(NumDiffs == 0)
						return;
					CEditorPacker Packer;
					Packer.AddU32(m_Epoch);
					Packer.AddU8(OP_TILES);
					Packer.AddU16(Group);
					Packer.AddU16(Layer);
					Packer.AddU32(pTiles->m_Width);
					Packer.AddU32(pTiles->m_Height);
					Packer.AddU8(ExtraSize);
					Packer.AddU32(NumDiffs);
					Packer.AddRaw(Cells.m_vData.data(), Cells.m_vData.size());
					QueueFrame(MakeFrame(C_OP, Packer));
					Cells.m_vData.clear();
					NumDiffs = 0;
				};
				Cells.m_vData.reserve(CellSize * 64);
				// TexStudio: people without admin rights: no spawns in the game layers, and a tele number belongs to the
				// zone that has it first (tele numbers used outside your areas can't be used by you)
				const bool Restricted = !(m_OwnFlags & (PERM_ADMIN | FLAG_OWNER));
				const bool GameKind = pTiles->m_HasGame || pTiles->m_HasFront;
				CLayerTele *pTele = Restricted ? dynamic_cast<CLayerTele *>(pTiles) : nullptr;
				std::set<int> ForeignTele;
				if(pTele != nullptr && ExtraDifferentAny(pTele, Shadow.m_vExtra, NumCells))
				{
					std::set<int> Wanted;
					for(size_t Cell = 0; Cell < NumCells; Cell++)
					{
						const CTeleTile &Now = pTele->m_pTeleTile[Cell];
						const CTeleTile *pOld = reinterpret_cast<const CTeleTile *>(Shadow.m_vExtra.data()) + Cell;
						if(Now.m_Type != 0 && Now.m_Number != 0 && (Now.m_Number != pOld->m_Number || Now.m_Type != pOld->m_Type))
							Wanted.insert(Now.m_Number);
					}
					if(!Wanted.empty())
						for(size_t Cell = 0; Cell < NumCells; Cell++)
						{
							const CTeleTile &Tele = pTele->m_pTeleTile[Cell];
							// TexStudio: teles in the Everyone areas belong to everybody
							if(Tele.m_Type != 0 && Wanted.count(Tele.m_Number) && !CellInOwnAreas(Group, Cell % pTiles->m_Width, Cell / pTiles->m_Width) && !CellInPublicAreas(Cell % pTiles->m_Width, Cell / pTiles->m_Width))
								ForeignTele.insert(Tele.m_Number);
						}
				}
				// TexStudio: compared in blocks first, cells only inside blocks that changed (big co-create maps)
				constexpr size_t BLOCK = 1024;
				for(int RowY = RectY0; RowY <= RectY1; RowY++)
				for(size_t Cell = (size_t)RowY * pTiles->m_Width + RectX0, RowEnd = (size_t)RowY * pTiles->m_Width + RectX1 + 1; Cell < RowEnd; Cell++)
				{
					if(!Fast && Cell % BLOCK == 0)
					{
						const size_t Num = std::min(BLOCK, RowEnd - Cell);
						if(mem_comp(pTileBytes + Cell * sizeof(CTile), Shadow.m_vData.data() + Cell * sizeof(CTile), Num * sizeof(CTile)) == 0 &&
							(pExtra == nullptr || mem_comp(pExtra + Cell * ExtraSize, Shadow.m_vExtra.data() + Cell * ExtraSize, Num * ExtraSize) == 0))
						{
							Cell += Num - 1;
							continue;
						}
					}
					uint8_t *pShadowTile = Shadow.m_vData.data() + Cell * sizeof(CTile);
					const uint8_t *pTile = pTileBytes + Cell * sizeof(CTile);
					const bool TileDifferent = mem_comp(pTile, pShadowTile, sizeof(CTile)) != 0;
					const bool ExtraDifferent = pExtra != nullptr && mem_comp(pExtra + Cell * ExtraSize, Shadow.m_vExtra.data() + Cell * ExtraSize, ExtraSize) != 0;
					if(!TileDifferent && !ExtraDifferent)
						continue;
					// TexStudio: in the Everyone areas any tele number, and spawns when the host/admins allow them there
					const bool InPublic = LayerPublic && CellInPublicAreas(Cell % pTiles->m_Width, Cell / pTiles->m_Width);
					const bool SpawnHere = Restricted && GameKind && pTile[0] >= 192 && pTile[0] <= 194 && !(InPublic && m_Zone.m_EveryoneSpawns);
					const bool TeleTaken = !m_Zone.m_AnyTele && !InPublic && pTele != nullptr && pTele->m_pTeleTile[Cell].m_Type != 0 && ForeignTele.count(pTele->m_pTeleTile[Cell].m_Number);
					if(SpawnHere || TeleTaken)
					{
						// TexStudio: undone with its own notice
						if(SpawnHere)
							DeniedSpawn = true;
						else
							DeniedTele = pTele->m_pTeleTile[Cell].m_Number;
						mem_copy(reinterpret_cast<uint8_t *>(pTiles->m_pTiles) + Cell * sizeof(CTile), pShadowTile, sizeof(CTile));
						if(pExtra != nullptr)
							mem_copy(pExtra + Cell * ExtraSize, Shadow.m_vExtra.data() + Cell * ExtraSize, ExtraSize);
						continue;
					}
					if(!CanEdit && !(LayerOwnAreas && CellInOwnAreas(Group, Cell % pTiles->m_Width, Cell / pTiles->m_Width)) && !InPublic)
					{
						// outside your areas: undone
						Denied = true;
						mem_copy(reinterpret_cast<uint8_t *>(pTiles->m_pTiles) + Cell * sizeof(CTile), pShadowTile, sizeof(CTile));
						if(pExtra != nullptr)
							mem_copy(pExtra + Cell * ExtraSize, Shadow.m_vExtra.data() + Cell * ExtraSize, ExtraSize);
						continue;
					}
					Cells.AddU32(Cell);
					Cells.AddRaw(pTile, sizeof(CTile));
					mem_copy(pShadowTile, pTile, sizeof(CTile));
					if(pExtra != nullptr)
					{
						Cells.AddRaw(pExtra + Cell * ExtraSize, ExtraSize);
						mem_copy(Shadow.m_vExtra.data() + Cell * ExtraSize, pExtra + Cell * ExtraSize, ExtraSize);
					}
					NumDiffs++;
					if(NumDiffs >= MAX_CELLS_PER_OPERATION)
						SendCells();
				}
				SendCells();
			}
			else
			{
				CLayerQuads *pQuads = dynamic_cast<CLayerQuads *>(vpLayers[Layer].get());
				CLayerSounds *pSounds = dynamic_cast<CLayerSounds *>(vpLayers[Layer].get());
				if(pQuads == nullptr && pSounds == nullptr)
					continue;
				const uint8_t *pData = pQuads ? reinterpret_cast<const uint8_t *>(pQuads->m_vQuads.data()) : reinterpret_cast<const uint8_t *>(pSounds->m_vSources.data());
				const size_t ElementSize = pQuads ? sizeof(CQuad) : sizeof(CSoundSource);
				const size_t Count = pQuads ? pQuads->m_vQuads.size() : pSounds->m_vSources.size();
				if(Shadow.m_vData.size() == Count * ElementSize && (Count == 0 || mem_comp(pData, Shadow.m_vData.data(), Count * ElementSize) == 0))
					continue;
				// TexStudio: quads added, changed or removed only inside your areas (all 4 corners) go through
				bool QuadsInAreas = false;
				if(!CanEdit && pQuads != nullptr && (HasAreas || (HasPublic && m_Zone.m_EveryoneAll)))
				{
					std::vector<const SEditArea *> vAreas;
					if(HasAreas)
						for(const SEditArea &Area : m_vOwnAreas)
							vAreas.push_back(&Area);
					if(HasPublic && m_Zone.m_EveryoneAll)
						for(const SEditArea &Zone : m_vAllZones)
							if(Zone.m_Group == EVERYONE_NAME)
								vAreas.push_back(&Zone);
					QuadsInAreas = QuadChangesInsideAreas(Shadow.m_vData.data(), Shadow.m_vData.size() / sizeof(CQuad), pData, Count, sizeof(CQuad), vAreas);
					for(const SEditArea *pArea : vAreas)
					DeniedQuadArea = DeniedQuadArea || !QuadsInAreas;
				}
				if(!CanEdit && !QuadsInAreas)
				{
					Denied = true;
					const size_t OldCount = Shadow.m_vData.size() / ElementSize;
					if(pQuads)
					{
						pQuads->m_vQuads.resize(OldCount);
						if(OldCount > 0)
							mem_copy(pQuads->m_vQuads.data(), Shadow.m_vData.data(), Shadow.m_vData.size());
					}
					else
					{
						pSounds->m_vSources.resize(OldCount);
						if(OldCount > 0)
							mem_copy(pSounds->m_vSources.data(), Shadow.m_vData.data(), Shadow.m_vData.size());
					}
					continue;
				}
				CEditorPacker Packer;
				Packer.AddU32(m_Epoch);
				Packer.AddU8(pQuads ? OP_QUADS : OP_SOUNDS);
				Packer.AddU16(Group);
				Packer.AddU16(Layer);
				Packer.AddU32(Count);
				Packer.AddRaw(pData, Count * ElementSize);
				QueueFrame(MakeFrame(C_OP, Packer));
				Shadow.m_vData.assign(pData, pData + Count * ElementSize);
			}
		}
	}

	if(DeniedSpawn || DeniedTele)
	{
		const float Time = Client()->GlobalTime();
		if(Time - m_LastDeniedTime > NOTICE_DURATION)
		{
			m_LastDeniedTime = Time;
			char aBuf[160];
			if(DeniedSpawn)
				str_copy(aBuf, "Only the host and admins can place spawns. The spawn was undone.");
			else
				str_format(aBuf, sizeof(aBuf), "Tele number %d is already used by somebody else (or the host): take another number. Undone.", DeniedTele);
			SetNotice(aBuf);
		}
	}
	if(Denied)
	{
		const float Time = Client()->GlobalTime();
		if(Time - m_LastDeniedTime > NOTICE_DURATION)
		{
			m_LastDeniedTime = Time;
			if(DeniedQuadArea)
				SetNotice("Quads can only be added, moved or deleted completely inside your area (all 4 corners). The change was undone.");
			else if(DeniedLayer)
				SetNotice("With edit areas you can change tiles and quads only inside your areas. Adding layers, images or groups is for the host and admins. The change was undone.");
			else if(!m_vOwnAreas.empty())
				SetNotice("You can only draw inside your edit areas (shown on the map). The tiles outside were undone.");
			else
				SetNotice("You don't have the permission to edit this. The change was undone.");
		}
	}
}

// TexStudio: only the map settings changed (and only tune_zone lines the tune mode allows): sent as OP_SETTINGS; false
// when something else changed or it isn't allowed (then the change is undone like before)
bool CEditorCollab::SendSettingsChanges()
{
	std::vector<std::string> vNow;
	for(const CEditorMapSetting &Setting : m_pCollabMap->m_vSettings)
		vNow.emplace_back(Setting.m_aCommand);
	if(vNow == m_vShadowSettings)
		return false;
	// the rest of the map must be unchanged
	{
		std::vector<CEditorMapSetting> vKeep = m_pCollabMap->m_vSettings;
		m_pCollabMap->m_vSettings.clear();
		for(const std::string &Line : m_vShadowSettings)
			m_pCollabMap->m_vSettings.emplace_back(Line.c_str());
		const bool OnlySettings = Fingerprint() == m_ShadowFingerprint;
		m_pCollabMap->m_vSettings = std::move(vKeep);
		if(!OnlySettings)
			return false;
	}
	// lines gone and lines new (a changed line is one of each)
	std::vector<std::string> vGone = m_vShadowSettings, vNew;
	for(const std::string &Line : vNow)
	{
		auto It = std::find(vGone.begin(), vGone.end(), Line);
		if(It != vGone.end())
			vGone.erase(It);
		else
			vNew.push_back(Line);
	}
	const SPeer *pOwn = FindPeer(m_OwnId);
	const std::string OwnName = pOwn != nullptr ? pOwn->m_Name : "";
	const char *pRefused = nullptr;
	char aRefused[160];
	const bool FullRights = (m_OwnFlags & (PERM_EDIT_ALL | FLAG_OWNER)) && !AreasOnly();
	if(FullRights)
		; // the host and admins may change any line
	else if(m_Zone.m_TuneMode == 0)
		pRefused = "Only the host and admins may change the map settings here.";
	const auto &&Check = [&](const std::string &Line) {
		if(pRefused != nullptr || FullRights)
			return;
		const int Number = TuneZoneLineNumber(Line.c_str());
		if(Number < 0)
			pRefused = "You may only add or change tune_zone lines.";
		else if(Number == 0)
			pRefused = "tune_zone 0 tunes the whole map: only the host and admins may change it.";
		else if(m_Zone.m_TuneMode == 1)
		{
			// a number is yours when you took it; a free one has no owner and no line of the map yet
			const auto Owner = m_TuneOwners.find(Number);
			const bool Mine = Owner != m_TuneOwners.end() && Owner->second == OwnName;
			const bool UsedInMap = std::any_of(m_vShadowSettings.begin(), m_vShadowSettings.end(), [&](const std::string &Old) { return TuneZoneLineNumber(Old.c_str()) == Number; });
			if(!Mine && (Owner != m_TuneOwners.end() || UsedInMap))
			{
				str_format(aRefused, sizeof(aRefused), "Tune zone %d is already used by %s. Use a free number.", Number, Owner != m_TuneOwners.end() ? Owner->second.c_str() : "the map");
				pRefused = aRefused;
			}
		}
	};
	for(const std::string &Line : vGone)
		Check(Line);
	for(const std::string &Line : vNew)
		Check(Line);
	if(pRefused != nullptr)
	{
		SetNotice(pRefused);
		m_pCollabMap->m_vSettings.clear();
		for(const std::string &Line : m_vShadowSettings)
			m_pCollabMap->m_vSettings.emplace_back(Line.c_str());
		return true;
	}
	// pairs: a gone line with a new line of the same zone number and tuning is a change, the rest are removes / adds
	std::vector<std::pair<std::string, std::string>> vPairs;
	for(std::string &Old : vGone)
	{
		char aOld[256], aNewKey[256];
		str_copy(aOld, Old.c_str());
		const char *pOldEnd = str_rchr(aOld, ' ');
		const std::string OldKey = pOldEnd ? std::string(aOld, pOldEnd - aOld) : Old;
		auto It = std::find_if(vNew.begin(), vNew.end(), [&](const std::string &New) {
			str_copy(aNewKey, New.c_str());
			const char *pEnd = str_rchr(aNewKey, ' ');
			return (pEnd ? std::string(aNewKey, pEnd - aNewKey) : New) == OldKey;
		});
		if(It != vNew.end())
		{
			vPairs.emplace_back(Old, *It);
			vNew.erase(It);
		}
		else
			vPairs.emplace_back(Old, "");
	}
	for(const std::string &New : vNew)
		vPairs.emplace_back("", New);
	// TexStudio: only the order changed (lines moved up/down): every line is taken out and added again in the new order
	if(vPairs.empty())
	{
		if(!FullRights)
			return false;
		for(const std::string &Line : m_vShadowSettings)
			vPairs.emplace_back(Line, "");
		for(const std::string &Line : vNow)
			vPairs.emplace_back("", Line);
	}
	CEditorPacker Packer;
	Packer.AddU32(m_Epoch);
	Packer.AddU8(OP_SETTINGS);
	Packer.AddU16(0);
	Packer.AddU16(0);
	Packer.AddU16(vPairs.size());
	for(const auto &[Old, New] : vPairs)
	{
		Packer.AddStr(Old.c_str());
		Packer.AddStr(New.c_str());
	}
	QueueFrame(MakeFrame(C_OP, Packer));
	m_vShadowSettings = vNow;
	m_ShadowFingerprint = Fingerprint();
	return true;
}

// TexStudio: ---- structure changes (OP_STRUCT) ----

static bool SpecialLayer(const CLayer *pLayer)
{
	const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer);
	return pTiles != nullptr && (pTiles->m_HasGame || pTiles->m_HasFront || pTiles->m_HasTele || pTiles->m_HasSpeedup || pTiles->m_HasSwitch || pTiles->m_HasTune);
}

void CEditorCollab::ShadowInfo(SLayerShadow &Shadow, const CLayer *pLayer) const
{
	Shadow.m_pLayer = pLayer;
	Shadow.m_Type = pLayer->m_Type;
	Shadow.m_Special = SpecialLayer(pLayer);
	if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer))
	{
		Shadow.m_Width = pTiles->m_Width;
		Shadow.m_Height = pTiles->m_Height;
	}
}

// images and sounds: these still go with the whole map (their data is big anyway)
uint64_t CEditorCollab::MediaFingerprint() const
{
	CFingerprint Hash;
	Hash.AddInt(m_pCollabMap->m_vpImages.size());
	for(const auto &pImage : m_pCollabMap->m_vpImages)
	{
		Hash.AddStr(pImage->m_aName);
		Hash.AddInt(pImage->m_External);
		Hash.AddInt(pImage->m_Width);
		Hash.AddInt(pImage->m_Height);
	}
	Hash.AddInt(m_pCollabMap->m_vpSounds.size());
	for(const auto &pSound : m_pCollabMap->m_vpSounds)
	{
		Hash.AddStr(pSound->m_aName);
		Hash.AddInt(pSound->m_DataSize);
	}
	return Hash.m_Hash | 1; // never 0 (0 = not known)
}

// a layer's tile copy made to fit a new size like CLayerTiles::Resize (top left kept, new cells empty)
static void ResizeShadowData(std::vector<uint8_t> &vData, int OldW, int OldH, int NewW, int NewH, size_t CellSize)
{
	if(vData.size() != (size_t)OldW * OldH * CellSize)
	{
		vData.assign((size_t)NewW * NewH * CellSize, 0);
		return;
	}
	std::vector<uint8_t> vNew((size_t)NewW * NewH * CellSize, 0);
	for(int y = 0; y < std::min(OldH, NewH); y++)
		mem_copy(vNew.data() + (size_t)y * NewW * CellSize, vData.data() + (size_t)y * OldW * CellSize, (size_t)std::min(OldW, NewW) * CellSize);
	vData = std::move(vNew);
}

static constexpr uint16_t STRUCT_NEW = 0xffff;

bool CEditorCollab::SendStructureChanges()
{
	if(!(m_OwnFlags & (PERM_EDIT_ALL | FLAG_OWNER)) || AreasOnly() || m_pCollabMap == nullptr)
		return false;
	if(m_ShadowMediaFingerprint == 0 || MediaFingerprint() != m_ShadowMediaFingerprint)
		return false;
	// where each group / layer was before (by object), new ones are STRUCT_NEW
	std::map<const void *, int> GroupBefore;
	std::map<const void *, std::pair<int, int>> LayerBefore;
	for(size_t g = 0; g < m_vShadowGroups.size(); g++)
		GroupBefore[m_vShadowGroups[g]] = g;
	for(size_t g = 0; g < m_vvShadow.size(); g++)
		for(size_t l = 0; l < m_vvShadow[g].size(); l++)
			if(m_vvShadow[g][l].m_pLayer != nullptr)
				LayerBefore[m_vvShadow[g][l].m_pLayer] = {(int)g, (int)l};
	if(GroupBefore.size() != m_vvShadow.size() || m_vShadowGroups.size() != m_vvShadow.size())
		return false;
	const auto &vpGroups = m_pCollabMap->m_vpGroups;
	std::set<std::pair<int, int>> Kept;
	std::vector<std::vector<std::pair<int, int>>> vvFrom(vpGroups.size());
	std::vector<int> vGroupFrom(vpGroups.size(), STRUCT_NEW);
	for(size_t g = 0; g < vpGroups.size(); g++)
	{
		const auto It = GroupBefore.find(vpGroups[g].get());
		if(It != GroupBefore.end())
			vGroupFrom[g] = It->second;
		for(const auto &pLayer : vpGroups[g]->m_vpLayers)
		{
			const auto LIt = LayerBefore.find(pLayer.get());
			const bool Special = SpecialLayer(pLayer.get());
			if(LIt != LayerBefore.end() && m_vvShadow[LIt->second.first][LIt->second.second].m_Type == pLayer->m_Type &&
				m_vvShadow[LIt->second.first][LIt->second.second].m_Special == Special && Kept.insert(LIt->second).second)
				vvFrom[g].push_back(LIt->second);
			else if(Special || (pLayer->m_Type != LAYERTYPE_TILES && pLayer->m_Type != LAYERTYPE_QUADS && pLayer->m_Type != LAYERTYPE_SOUNDS))
				return false; // a new game/front/tele/... layer: the whole map
			else
				vvFrom[g].emplace_back(STRUCT_NEW, STRUCT_NEW);
		}
	}
	// a deleted game/front/tele/... layer: the whole map
	for(size_t g = 0; g < m_vvShadow.size(); g++)
		for(size_t l = 0; l < m_vvShadow[g].size(); l++)
			if(!Kept.count({(int)g, (int)l}) && m_vvShadow[g][l].m_Special)
				return false;
	// wait until the change is finished (a slider being dragged)
	if(Ui()->ActiveItem() != nullptr || Input()->KeyIsPressed(KEY_MOUSE_1))
		return true;

	CEditorPacker Packer;
	Packer.AddU32(m_Epoch);
	Packer.AddU8(OP_STRUCT);
	Packer.AddU16(0);
	Packer.AddU16(0);
	Packer.AddU32(m_Seq); // the structure this is relative to (the server refuses it when another one came in between)
	const CEditorMap::CMapInfo &Info = m_pCollabMap->m_MapInfo;
	Packer.AddStr(Info.m_aAuthor);
	Packer.AddStr(Info.m_aVersion);
	Packer.AddStr(Info.m_aCredits);
	Packer.AddStr(Info.m_aLicense);
	Packer.AddU16(m_pCollabMap->m_vSettings.size());
	for(const CEditorMapSetting &Setting : m_pCollabMap->m_vSettings)
		Packer.AddStr(Setting.m_aCommand);
	Packer.AddU16(m_pCollabMap->m_vpEnvelopes.size());
	for(const auto &pEnv : m_pCollabMap->m_vpEnvelopes)
	{
		Packer.AddStr(pEnv->m_aName);
		Packer.AddU8(pEnv->m_Synchronized ? 1 : 0);
		Packer.AddU8(pEnv->GetChannels());
		Packer.AddU32(pEnv->m_vPoints.size());
		Packer.AddRaw(pEnv->m_vPoints.data(), pEnv->m_vPoints.size() * sizeof(CEnvPoint_runtime));
	}
	Packer.AddU16(vpGroups.size());
	for(size_t g = 0; g < vpGroups.size(); g++)
	{
		const CLayerGroup &Group = *vpGroups[g];
		Packer.AddU16(vGroupFrom[g]);
		Packer.AddStr(Group.m_aName);
		Packer.AddU32(Group.m_OffsetX);
		Packer.AddU32(Group.m_OffsetY);
		Packer.AddU32(Group.m_ParallaxX);
		Packer.AddU32(Group.m_ParallaxY);
		Packer.AddU32(Group.m_UseClipping);
		Packer.AddU32(Group.m_ClipX);
		Packer.AddU32(Group.m_ClipY);
		Packer.AddU32(Group.m_ClipW);
		Packer.AddU32(Group.m_ClipH);
		Packer.AddU8(Group.m_GameGroup ? 1 : 0);
		Packer.AddU16(Group.m_vpLayers.size());
		for(size_t l = 0; l < Group.m_vpLayers.size(); l++)
		{
			const CLayer *pLayer = Group.m_vpLayers[l].get();
			Packer.AddU16(vvFrom[g][l].first);
			Packer.AddU16(vvFrom[g][l].second);
			Packer.AddU8(pLayer->m_Type);
			Packer.AddStr(pLayer->m_aName);
			Packer.AddU32(pLayer->m_Flags);
			if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer))
			{
				Packer.AddU32(pTiles->m_Width);
				Packer.AddU32(pTiles->m_Height);
				Packer.AddU32(pTiles->m_Image);
				Packer.AddRaw(&pTiles->m_Color, sizeof(pTiles->m_Color));
				Packer.AddU32(pTiles->m_ColorEnv);
				Packer.AddU32(pTiles->m_ColorEnvOffset);
				Packer.AddU32(pTiles->m_AutomapperConfig);
				Packer.AddU32(pTiles->m_AutomapperReference);
				Packer.AddU32(pTiles->m_Seed);
				Packer.AddU8(pTiles->m_AutoAutomapper ? 1 : 0);
			}
			else if(const CLayerQuads *pQuads = dynamic_cast<const CLayerQuads *>(pLayer))
				Packer.AddU32(pQuads->m_Image);
			else if(const CLayerSounds *pSounds = dynamic_cast<const CLayerSounds *>(pLayer))
				Packer.AddU32(pSounds->m_Sound);
		}
	}
	QueueFrame(MakeFrame(C_OP, Packer));
	{
		std::map<std::pair<int, int>, std::pair<int, int>> Moves;
		for(size_t g = 0; g < vvFrom.size(); g++)
			for(size_t l = 0; l < vvFrom[g].size(); l++)
				if(vvFrom[g][l].first != STRUCT_NEW)
					Moves[vvFrom[g][l]] = {(int)g, (int)l};
		m_vPendingStruct.push_back(std::move(Moves));
	}

	// our copy follows the same way; new layers start empty (their tiles / quads go as the usual changes right after)
	std::vector<std::vector<SLayerShadow>> vvNew(vpGroups.size());
	for(size_t g = 0; g < vpGroups.size(); g++)
		for(size_t l = 0; l < vpGroups[g]->m_vpLayers.size(); l++)
		{
			const CLayer *pLayer = vpGroups[g]->m_vpLayers[l].get();
			SLayerShadow Shadow;
			if(vvFrom[g][l].first != STRUCT_NEW)
				Shadow = std::move(m_vvShadow[vvFrom[g][l].first][vvFrom[g][l].second]);
			if(const CLayerTiles *pTiles = dynamic_cast<const CLayerTiles *>(pLayer))
			{
				size_t ExtraSize = 0;
				LayerExtraData(const_cast<CLayerTiles *>(pTiles), &ExtraSize);
				if(vvFrom[g][l].first == STRUCT_NEW)
					Shadow.m_vData.assign((size_t)pTiles->m_Width * pTiles->m_Height * sizeof(CTile), 0);
				else if(Shadow.m_Width != pTiles->m_Width || Shadow.m_Height != pTiles->m_Height)
				{
					ResizeShadowData(Shadow.m_vData, Shadow.m_Width, Shadow.m_Height, pTiles->m_Width, pTiles->m_Height, sizeof(CTile));
					if(ExtraSize > 0)
						ResizeShadowData(Shadow.m_vExtra, Shadow.m_Width, Shadow.m_Height, pTiles->m_Width, pTiles->m_Height, ExtraSize);
				}
			}
			ShadowInfo(Shadow, pLayer);
			vvNew[g].push_back(std::move(Shadow));
		}
	m_vvShadow = std::move(vvNew);
	m_vShadowGroups.clear();
	for(const auto &pGroup : vpGroups)
		m_vShadowGroups.push_back(pGroup.get());
	m_vShadowSettings.clear();
	for(const CEditorMapSetting &Setting : m_pCollabMap->m_vSettings)
		m_vShadowSettings.emplace_back(Setting.m_aCommand);
	m_ShadowFingerprint = Fingerprint();
	log_info("collab", "structure change sent (%d bytes, no whole map)", (int)Packer.m_vData.size());
	// tiles / quads of new or changed layers, and the server's group list
	DiffLayers(false);
	SendGroupsIfNeeded();
	return true;
}

void CEditorCollab::ApplyStructOp(CEditorUnpacker &Unpacker)
{
	CEditorMap *pMap = m_pCollabMap;
	const auto &&Invalid = [&](const char *pWhy) {
		log_warn("collab", "structure change doesn't fit the map (%s): getting the map again", pWhy);
		RefetchWholeMap(pWhy);
	};
	const bool Synced = Fingerprint() == m_ShadowFingerprint;
	Unpacker.GetU32(); // base seq (for the server)

	// 1) read everything; nothing changes before the whole frame was read and checked
	CEditorMap::CMapInfo Info;
	str_copy(Info.m_aAuthor, Unpacker.GetStr(sizeof(Info.m_aAuthor)).c_str());
	str_copy(Info.m_aVersion, Unpacker.GetStr(sizeof(Info.m_aVersion)).c_str());
	str_copy(Info.m_aCredits, Unpacker.GetStr(sizeof(Info.m_aCredits)).c_str());
	str_copy(Info.m_aLicense, Unpacker.GetStr(sizeof(Info.m_aLicense)).c_str());
	std::vector<std::string> vSettings(Unpacker.GetU16());
	for(std::string &Line : vSettings)
		Line = Unpacker.GetStr(256);
	struct SEnv
	{
		std::string m_Name;
		bool m_Sync = true;
		int m_Channels = 0;
		std::vector<CEnvPoint_runtime> m_vPoints;
	};
	std::vector<SEnv> vEnvs(Unpacker.GetU16());
	for(SEnv &Env : vEnvs)
	{
		Env.m_Name = Unpacker.GetStr(32);
		Env.m_Sync = Unpacker.GetU8() != 0;
		Env.m_Channels = Unpacker.GetU8();
		const size_t Num = Unpacker.GetU32();
		if(Unpacker.Error() || Num > Unpacker.Remaining() / sizeof(CEnvPoint_runtime) || (Env.m_Channels != 1 && Env.m_Channels != 3 && Env.m_Channels != 4))
			return Invalid("envelopes");
		Env.m_vPoints.resize(Num);
		if(Num > 0)
			mem_copy(Env.m_vPoints.data(), Unpacker.GetRaw(Num * sizeof(CEnvPoint_runtime)), Num * sizeof(CEnvPoint_runtime));
	}
	struct SLayerIn
	{
		int m_FromG, m_FromL, m_Type, m_Flags;
		std::string m_Name;
		int m_W = 0, m_H = 0, m_Image = -1, m_ColorEnv = -1, m_ColorEnvOffset = 0, m_Config = -1, m_Reference = 0, m_Seed = 0;
		bool m_Auto = false;
		CColor m_Color{};
	};
	struct SGroupIn
	{
		int m_From;
		std::string m_Name;
		int m_OffsetX, m_OffsetY, m_ParallaxX, m_ParallaxY, m_UseClipping, m_ClipX, m_ClipY, m_ClipW, m_ClipH;
		bool m_Game;
		std::vector<SLayerIn> m_vLayers;
	};
	const int NumGroups = Unpacker.GetU16();
	if(Unpacker.Error() || NumGroups > 4096)
		return Invalid("groups");
	std::vector<SGroupIn> vGroups(NumGroups);
	for(SGroupIn &G : vGroups)
	{
		G.m_From = Unpacker.GetU16();
		G.m_Name = Unpacker.GetStr(12);
		G.m_OffsetX = (int)Unpacker.GetU32();
		G.m_OffsetY = (int)Unpacker.GetU32();
		G.m_ParallaxX = (int)Unpacker.GetU32();
		G.m_ParallaxY = (int)Unpacker.GetU32();
		G.m_UseClipping = (int)Unpacker.GetU32();
		G.m_ClipX = (int)Unpacker.GetU32();
		G.m_ClipY = (int)Unpacker.GetU32();
		G.m_ClipW = (int)Unpacker.GetU32();
		G.m_ClipH = (int)Unpacker.GetU32();
		G.m_Game = Unpacker.GetU8() != 0;
		const int NumLayers = Unpacker.GetU16();
		if(Unpacker.Error() || NumLayers > 4096)
			return Invalid("group");
		G.m_vLayers.resize(NumLayers);
		for(SLayerIn &L : G.m_vLayers)
		{
			L.m_FromG = Unpacker.GetU16();
			L.m_FromL = Unpacker.GetU16();
			L.m_Type = Unpacker.GetU8();
			L.m_Name = Unpacker.GetStr(12);
			L.m_Flags = (int)Unpacker.GetU32();
			if(L.m_Type == LAYERTYPE_TILES)
			{
				L.m_W = (int)Unpacker.GetU32();
				L.m_H = (int)Unpacker.GetU32();
				L.m_Image = (int)Unpacker.GetU32();
				const uint8_t *pColor = Unpacker.GetRaw(sizeof(CColor));
				if(pColor != nullptr)
					mem_copy(&L.m_Color, pColor, sizeof(CColor));
				L.m_ColorEnv = (int)Unpacker.GetU32();
				L.m_ColorEnvOffset = (int)Unpacker.GetU32();
				L.m_Config = (int)Unpacker.GetU32();
				L.m_Reference = (int)Unpacker.GetU32();
				L.m_Seed = (int)Unpacker.GetU32();
				L.m_Auto = Unpacker.GetU8() != 0;
				if(L.m_W < 1 || L.m_H < 1 || (int64_t)L.m_W * L.m_H > 200000000)
					return Invalid("layer size");
			}
			else
				L.m_Image = (int)Unpacker.GetU32();
			if(Unpacker.Error())
				return Invalid("layer");
		}
	}

	// 2) check the places it refers to: every old layer used once, same type; game/front/tele/... layers never new
	// and never gone (those changes come as the whole map)
	std::set<int> UsedGroups;
	std::set<std::pair<int, int>> UsedLayers;
	for(const SGroupIn &G : vGroups)
	{
		if(G.m_From != STRUCT_NEW && (G.m_From >= (int)pMap->m_vpGroups.size() || !UsedGroups.insert(G.m_From).second))
			return Invalid("group index");
		if(G.m_Game != (G.m_From != STRUCT_NEW && pMap->m_vpGroups[G.m_From] == pMap->m_pGameGroup))
			return Invalid("game group");
		for(const SLayerIn &L : G.m_vLayers)
		{
			if(L.m_FromG == STRUCT_NEW)
			{
				if(L.m_Type != LAYERTYPE_TILES && L.m_Type != LAYERTYPE_QUADS && L.m_Type != LAYERTYPE_SOUNDS)
					return Invalid("new layer type");
				continue;
			}
			if(L.m_FromG >= (int)pMap->m_vpGroups.size() || L.m_FromG >= (int)m_vvShadow.size() ||
				L.m_FromL >= (int)pMap->m_vpGroups[L.m_FromG]->m_vpLayers.size() || L.m_FromL >= (int)m_vvShadow[L.m_FromG].size() ||
				!UsedLayers.insert({L.m_FromG, L.m_FromL}).second || pMap->m_vpGroups[L.m_FromG]->m_vpLayers[L.m_FromL]->m_Type != L.m_Type)
				return Invalid("layer index");
		}
	}
	for(size_t g = 0; g < pMap->m_vpGroups.size(); g++)
		for(size_t l = 0; l < pMap->m_vpGroups[g]->m_vpLayers.size(); l++)
			if(!UsedLayers.count({(int)g, (int)l}) && SpecialLayer(pMap->m_vpGroups[g]->m_vpLayers[l].get()))
				return Invalid("game layer gone");
	if(!pMap->m_pGameGroup || std::none_of(vGroups.begin(), vGroups.end(), [](const SGroupIn &G) { return G.m_Game; }))
		return Invalid("no game group");

	// 3) change the map: the same layer objects (their tiles stay) in the new order with the new settings
	const std::shared_ptr<CLayerGroup> pSelGroup = pMap->m_SelectedGroup >= 0 && pMap->m_SelectedGroup < (int)pMap->m_vpGroups.size() ? pMap->m_vpGroups[pMap->m_SelectedGroup] : nullptr;
	std::vector<const CLayer *> vpSelLayers;
	if(pSelGroup)
		for(int Layer : pMap->m_vSelectedLayers)
			if(Layer >= 0 && Layer < (int)pSelGroup->m_vpLayers.size())
				vpSelLayers.push_back(pSelGroup->m_vpLayers[Layer].get());

	std::vector<std::shared_ptr<CLayerGroup>> vpNewGroups;
	std::vector<std::vector<SLayerShadow>> vvNew;
	std::vector<std::vector<std::shared_ptr<CLayer>>> vvpLayers;
	for(const SGroupIn &G : vGroups)
	{
		std::vector<std::shared_ptr<CLayer>> vpLayers;
		std::vector<SLayerShadow> vShadow;
		for(const SLayerIn &L : G.m_vLayers)
		{
			std::shared_ptr<CLayer> pLayer;
			SLayerShadow Shadow;
			if(L.m_FromG != STRUCT_NEW)
			{
				pLayer = pMap->m_vpGroups[L.m_FromG]->m_vpLayers[L.m_FromL];
				Shadow = std::move(m_vvShadow[L.m_FromG][L.m_FromL]);
			}
			else if(L.m_Type == LAYERTYPE_TILES)
			{
				pLayer = std::make_shared<CLayerTiles>(pMap, L.m_W, L.m_H);
				Shadow.m_vData.assign((size_t)L.m_W * L.m_H * sizeof(CTile), 0);
				Shadow.m_Width = L.m_W;
				Shadow.m_Height = L.m_H;
			}
			else if(L.m_Type == LAYERTYPE_QUADS)
				pLayer = std::make_shared<CLayerQuads>(pMap);
			else
				pLayer = std::make_shared<CLayerSounds>(pMap);
			str_copy(pLayer->m_aName, L.m_Name.c_str());
			pLayer->m_Flags = L.m_Flags;
			if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get()))
			{
				size_t ExtraSize = 0;
				LayerExtraData(pTiles, &ExtraSize);
				if(pTiles->m_Width != L.m_W || pTiles->m_Height != L.m_H)
					pTiles->Resize(L.m_W, L.m_H); // (the game layer resizes front/tele/... too; they then already fit)
				if(Shadow.m_Width != L.m_W || Shadow.m_Height != L.m_H)
				{
					ResizeShadowData(Shadow.m_vData, Shadow.m_Width, Shadow.m_Height, L.m_W, L.m_H, sizeof(CTile));
					if(ExtraSize > 0)
						ResizeShadowData(Shadow.m_vExtra, Shadow.m_Width, Shadow.m_Height, L.m_W, L.m_H, ExtraSize);
				}
				pTiles->m_Image = L.m_Image;
				pTiles->m_Color = L.m_Color;
				pTiles->m_ColorEnv = L.m_ColorEnv;
				pTiles->m_ColorEnvOffset = L.m_ColorEnvOffset;
				pTiles->m_AutomapperConfig = L.m_Config;
				pTiles->m_AutomapperReference = L.m_Reference;
				pTiles->m_Seed = L.m_Seed;
				pTiles->m_AutoAutomapper = L.m_Auto;
				pTiles->m_FarDirty = true;
			}
			else if(CLayerQuads *pQuads = dynamic_cast<CLayerQuads *>(pLayer.get()))
				pQuads->m_Image = L.m_Image;
			else if(CLayerSounds *pSounds = dynamic_cast<CLayerSounds *>(pLayer.get()))
				pSounds->m_Sound = L.m_Image;
			ShadowInfo(Shadow, pLayer.get());
			vpLayers.push_back(pLayer);
			vShadow.push_back(std::move(Shadow));
		}
		std::shared_ptr<CLayerGroup> pGroup = G.m_From != STRUCT_NEW ? pMap->m_vpGroups[G.m_From] : std::make_shared<CLayerGroup>(pMap);
		str_copy(pGroup->m_aName, G.m_Name.c_str());
		pGroup->m_OffsetX = G.m_OffsetX;
		pGroup->m_OffsetY = G.m_OffsetY;
		pGroup->m_ParallaxX = G.m_ParallaxX;
		pGroup->m_ParallaxY = G.m_ParallaxY;
		pGroup->m_UseClipping = G.m_UseClipping;
		pGroup->m_ClipX = G.m_ClipX;
		pGroup->m_ClipY = G.m_ClipY;
		pGroup->m_ClipW = G.m_ClipW;
		pGroup->m_ClipH = G.m_ClipH;
		vpNewGroups.push_back(pGroup);
		vvpLayers.push_back(std::move(vpLayers));
		vvNew.push_back(std::move(vShadow));
	}
	for(size_t g = 0; g < vpNewGroups.size(); g++)
		vpNewGroups[g]->m_vpLayers = std::move(vvpLayers[g]);
	pMap->m_vpGroups = std::move(vpNewGroups);
	m_vvShadow = std::move(vvNew);
	m_vShadowGroups.clear();
	for(const auto &pGroup : pMap->m_vpGroups)
		m_vShadowGroups.push_back(pGroup.get());

	// envelopes: the same objects stay where the kind is the same (the editor keeps pointers to the selected one)
	pMap->m_vpEnvelopes.resize(std::min(pMap->m_vpEnvelopes.size(), vEnvs.size()));
	for(size_t i = 0; i < vEnvs.size(); i++)
	{
		if(i >= pMap->m_vpEnvelopes.size())
			pMap->m_vpEnvelopes.push_back(std::make_shared<CEnvelope>(vEnvs[i].m_Channels));
		else if(pMap->m_vpEnvelopes[i]->GetChannels() != vEnvs[i].m_Channels)
			pMap->m_vpEnvelopes[i] = std::make_shared<CEnvelope>(vEnvs[i].m_Channels);
		CEnvelope &Env = *pMap->m_vpEnvelopes[i];
		str_copy(Env.m_aName, vEnvs[i].m_Name.c_str());
		Env.m_Synchronized = vEnvs[i].m_Sync;
		Env.m_vPoints = std::move(vEnvs[i].m_vPoints);
	}
	if(pMap->m_SelectedEnvelope >= (int)pMap->m_vpEnvelopes.size())
		pMap->m_SelectedEnvelope = pMap->m_vpEnvelopes.empty() ? 0 : (int)pMap->m_vpEnvelopes.size() - 1;

	// undo steps point at group/layer places that moved (a whole map from the server cleared them as well)
	pMap->m_EditorHistory.Clear();
	pMap->m_ServerSettingsHistory.Clear();
	pMap->m_EnvelopeEditorHistory.Clear();
	pMap->m_MapInfo = Info;
	pMap->m_vSettings.clear();
	for(const std::string &Line : vSettings)
		pMap->m_vSettings.emplace_back(Line.c_str());
	m_vShadowSettings = vSettings;

	// your selection stays on the same group / layers where they still are
	pMap->m_SelectedGroup = 0;
	pMap->m_vSelectedLayers.clear();
	pMap->m_vpExtraSelectedLayers.clear();
	for(size_t g = 0; g < pMap->m_vpGroups.size(); g++)
		if(pMap->m_vpGroups[g] == pSelGroup)
		{
			pMap->m_SelectedGroup = g;
			for(size_t l = 0; l < pSelGroup->m_vpLayers.size(); l++)
				if(std::find(vpSelLayers.begin(), vpSelLayers.end(), pSelGroup->m_vpLayers[l].get()) != vpSelLayers.end())
					pMap->m_vSelectedLayers.push_back(l);
		}
	if(pMap->m_vSelectedLayers.empty() && !pMap->m_vpGroups.empty() && !pMap->m_vpGroups[pMap->m_SelectedGroup]->m_vpLayers.empty())
		pMap->m_vSelectedLayers.push_back(0);

	const bool WasCompared = pMap->m_LastModifiedTime == m_LastDiffModified;
	pMap->OnModify();
	if(WasCompared)
		m_LastDiffModified = pMap->m_LastModifiedTime;
	if(Synced)
		m_ShadowFingerprint = Fingerprint();
	log_info("collab", "structure change applied: %d groups, %d envelopes", (int)pMap->m_vpGroups.size(), (int)pMap->m_vpEnvelopes.size());
}

// TexStudio: map settings lines from the server: each old line is replaced by its new one (or removed), new lines are
// added when not there yet (so applying our own change again changes nothing)
void CEditorCollab::ApplySettingsOp(CEditorUnpacker &Unpacker)
{
	const int Num = Unpacker.GetU16();
	const bool Synced = Fingerprint() == m_ShadowFingerprint;
	for(int i = 0; i < Num && !Unpacker.Error(); i++)
	{
		const std::string Old = Unpacker.GetStr(256), New = Unpacker.GetStr(256);
		if(Unpacker.Error())
			break;
		{
			auto It = Old.empty() ? m_vShadowSettings.end() : std::find(m_vShadowSettings.begin(), m_vShadowSettings.end(), Old);
			if(It != m_vShadowSettings.end())
			{
				if(New.empty())
					m_vShadowSettings.erase(It);
				else
					*It = New;
			}
			else if(!New.empty() && std::find(m_vShadowSettings.begin(), m_vShadowSettings.end(), New) == m_vShadowSettings.end())
				m_vShadowSettings.push_back(New);
		}
		auto &vSettings = m_pCollabMap->m_vSettings;
		auto It = Old.empty() ? vSettings.end() : std::find_if(vSettings.begin(), vSettings.end(), [&](const CEditorMapSetting &Setting) { return Old == Setting.m_aCommand; });
		if(It != vSettings.end())
		{
			if(New.empty())
				vSettings.erase(It);
			else
				str_copy(It->m_aCommand, New.c_str());
		}
		else if(!New.empty() && std::none_of(vSettings.begin(), vSettings.end(), [&](const CEditorMapSetting &Setting) { return New == Setting.m_aCommand; }))
			vSettings.emplace_back(New.c_str());
	}
	if(Synced)
		m_ShadowFingerprint = Fingerprint();
}

void CEditorCollab::ApplyOperation(CEditorUnpacker &Unpacker)
{
	const int Kind = Unpacker.GetU8();
	size_t Group = Unpacker.GetU16();
	size_t Layer = Unpacker.GetU16();
	if(Kind == OP_SETTINGS)
	{
		ApplySettingsOp(Unpacker);
		return;
	}
	if(Kind == OP_STRUCT)
	{
		ApplyStructOp(Unpacker);
		return;
	}
	const auto &&Invalid = [&]() {
		// the operation doesn't fit our map, so one of the maps is not what it should be
		RequestResync();
	};
	// TexStudio: sent before our own structure change that the server hasn't sent back yet: in the old places
	for(const auto &Moves : m_vPendingStruct)
	{
		const auto It = Moves.find({(int)Group, (int)Layer});
		if(It == Moves.end())
			return; // that layer is gone here
		Group = It->second.first;
		Layer = It->second.second;
	}
	if(Unpacker.Error() || Group >= m_pCollabMap->m_vpGroups.size() || Group >= m_vvShadow.size() ||
		Layer >= m_pCollabMap->m_vpGroups[Group]->m_vpLayers.size() || Layer >= m_vvShadow[Group].size())
	{
		Invalid();
		return;
	}
	const std::shared_ptr<CLayer> &pLayer = m_pCollabMap->m_vpGroups[Group]->m_vpLayers[Layer];
	SLayerShadow &Shadow = m_vvShadow[Group][Layer];

	if(Kind == OP_TILES)
	{
		CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get());
		const int Width = Unpacker.GetU32();
		const int Height = Unpacker.GetU32();
		const size_t ExtraSize = Unpacker.GetU8();
		const size_t NumDiffs = Unpacker.GetU32();
		if(pTiles == nullptr || Unpacker.Error() || Width != pTiles->m_Width || Height != pTiles->m_Height)
		{
			Invalid();
			return;
		}
		size_t LocalExtraSize;
		uint8_t *pExtra = static_cast<uint8_t *>(LayerExtraData(pTiles, &LocalExtraSize));
		const size_t NumCells = (size_t)Width * Height;
		if(LocalExtraSize != ExtraSize || Shadow.m_vData.size() != NumCells * sizeof(CTile) || (pExtra != nullptr && Shadow.m_vExtra.size() != NumCells * ExtraSize))
		{
			Invalid();
			return;
		}
		uint8_t *pTileBytes = reinterpret_cast<uint8_t *>(pTiles->m_pTiles);
		for(size_t i = 0; i < NumDiffs; i++)
		{
			const size_t Cell = Unpacker.GetU32();
			const uint8_t *pTile = Unpacker.GetRaw(sizeof(CTile));
			const uint8_t *pCellExtra = ExtraSize > 0 ? Unpacker.GetRaw(ExtraSize) : nullptr;
			if(Unpacker.Error() || Cell >= NumCells)
			{
				Invalid();
				return;
			}
			mem_copy(pTileBytes + Cell * sizeof(CTile), pTile, sizeof(CTile));
			mem_copy(Shadow.m_vData.data() + Cell * sizeof(CTile), pTile, sizeof(CTile));
			if(pExtra != nullptr)
			{
				mem_copy(pExtra + Cell * ExtraSize, pCellExtra, ExtraSize);
				mem_copy(Shadow.m_vExtra.data() + Cell * ExtraSize, pCellExtra, ExtraSize);
			}
		}
	}
	else if(Kind == OP_QUADS || Kind == OP_SOUNDS)
	{
		CLayerQuads *pQuads = Kind == OP_QUADS ? dynamic_cast<CLayerQuads *>(pLayer.get()) : nullptr;
		CLayerSounds *pSounds = Kind == OP_SOUNDS ? dynamic_cast<CLayerSounds *>(pLayer.get()) : nullptr;
		const size_t ElementSize = Kind == OP_QUADS ? sizeof(CQuad) : sizeof(CSoundSource);
		const size_t Count = Unpacker.GetU32();
		if((pQuads == nullptr && pSounds == nullptr) || Unpacker.Error() || Count > Unpacker.Remaining() / ElementSize)
		{
			Invalid();
			return;
		}
		const uint8_t *pData = Unpacker.GetRaw(Count * ElementSize);
		if(pQuads != nullptr)
		{
			pQuads->m_vQuads.resize(Count);
			if(Count > 0)
				mem_copy(pQuads->m_vQuads.data(), pData, Count * ElementSize);
		}
		else
		{
			pSounds->m_vSources.resize(Count);
			if(Count > 0)
				mem_copy(pSounds->m_vSources.data(), pData, Count * ElementSize);
		}
		Shadow.m_vData.assign(pData, pData + Count * ElementSize);

		// selected objects may be gone now
		if(pQuads != nullptr)
		{
			auto &vSelected = m_pCollabMap->m_vSelectedQuads;
			vSelected.erase(std::remove_if(vSelected.begin(), vSelected.end(), [&](int Quad) { return Quad >= (int)Count; }), vSelected.end());
		}
		else if(m_pCollabMap->m_SelectedSoundSource >= (int)Count)
		{
			m_pCollabMap->m_SelectedSoundSource = -1;
		}
	}
	else
	{
		return;
	}
	// TexStudio: a change from somebody else is already in the copy: it needs no compare (only a local one waiting does)
	const bool WasCompared = m_pCollabMap->m_LastModifiedTime == m_LastDiffModified;
	m_pCollabMap->OnModify();
	if(WasCompared)
		m_LastDiffModified = m_pCollabMap->m_LastModifiedTime;
}

void CEditorCollab::BeginUpload()
{
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		SetNotice(pErrorMessage);
	};
	Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
	if(Editor()->IsSaving(m_aUploadMap))
		return;
	if(!m_LoadingMap && MapLooksEmptied("Sending the whole map"))
		return;
	BuildShadow();
	m_ShadowFingerprint = Fingerprint();
	if(!m_pCollabMap->Save(m_aUploadMap, ErrorHandler))
		return;
	m_UploadEpoch = m_Epoch;
	m_UploadSeq = m_Seq;
	m_Upload = EUpload::SAVING;
}

void CEditorCollab::UpdateUpload()
{
	if(m_Upload != EUpload::SAVING || Editor()->IsSaving(m_aUploadMap))
		return;

	void *pData;
	unsigned Size;
	if(!Storage()->ReadFile(m_aUploadMap, IStorage::TYPE_SAVE, &pData, &Size))
	{
		m_Upload = EUpload::NONE;
		SetNotice("Could not read the map to send it to the server.");
		if(m_LoadingMap)
			CancelMapLoad();
		return;
	}
	if(Size + (size_t)MAX_GROUPS * NAME_LENGTH + IO_MAX_PATH_LENGTH >= MAX_FRAME_SIZE)
	{
		free(pData);
		m_Upload = EUpload::NONE;
		SetNotice("The map is too big to send it to the server.");
		if(m_LoadingMap)
			CancelMapLoad();
		return;
	}
	const std::vector<std::string> vKeys = GroupKeys();
	CEditorPacker Packer;
	if(m_LoadingMap)
	{
		char aSaveRelative[IO_MAX_PATH_LENGTH];
		if(m_pCollabMap->m_ValidSaveFilename)
		{
			str_copy(aSaveRelative, m_pCollabMap->m_aFilename);
		}
		else
		{
			str_format(aSaveRelative, sizeof(aSaveRelative), "maps/%s", fs_filename(m_pCollabMap->m_aFilename));
			Storage()->CreateFolder("maps", IStorage::TYPE_SAVE);
		}
		char aSavePath[IO_MAX_PATH_LENGTH];
		Storage()->GetCompletePath(IStorage::TYPE_SAVE, aSaveRelative, aSavePath, sizeof(aSavePath));
		Packer.AddStr(aSavePath);
	}
	else
	{
		Packer.AddU32(m_UploadEpoch);
		Packer.AddU32(m_UploadSeq);
	}
	Packer.AddU16(vKeys.size());
	for(const std::string &Key : vKeys)
		Packer.AddStr(Key.c_str());
	const std::vector<std::pair<int, int>> vGameLayers = GameLayers();
	AddGameLayers(Packer, vGameLayers);
	QueueFrame(MakeFrame(m_LoadingMap ? C_LOAD_MAP : C_SNAPSHOT, Packer.m_vData.data(), Packer.m_vData.size(), pData, Size));
	SetSnapBase(static_cast<uint8_t *>(pData), Size);
	free(pData);
	if(m_LoadingMap)
		m_LoadsInFlight++;
	m_vServerGroups = vKeys;
	m_vSentGameLayers = vGameLayers;
	m_Upload = EUpload::WAITING;
}

void CEditorCollab::OnMapLoaded()
{
	// TexStudio: opening a map no longer changes the server's map (it stays on the previous one); only a map change
	// in the game (sv_map, see FollowGameMap) does
	if(m_State != EState::ONLINE || !(m_OwnFlags & FLAG_OWNER) || !m_FollowLoad)
		return;
	m_pPreviousCollabMap = m_pCollabMap;
	m_pCollabMap = Map();
	m_LoadingMap = true;
	m_Upload = EUpload::NONE;
}

void CEditorCollab::CancelMapLoad()
{
	m_LoadingMap = false;
	const auto &vpMaps = Editor()->m_vpMaps;
	const bool PreviousOpen = std::any_of(vpMaps.begin(), vpMaps.end(), [&](const std::unique_ptr<CEditorMap> &pMap) { return pMap.get() == m_pPreviousCollabMap; });
	if(!PreviousOpen)
	{
		Disconnect("The map could not be sent to the server.");
		return;
	}
	m_pCollabMap = m_pPreviousCollabMap;
	BuildShadow();
	m_ShadowFingerprint = Fingerprint();
	m_LastResyncTime = -100.0f;
	RequestResync();
}

void CEditorCollab::FollowGameMap()
{
	char aPath[IO_MAX_PATH_LENGTH];
	str_copy(aPath, m_aGameMapPending);
	m_aGameMapPending[0] = '\0';
	// the server sends the full path; below the save folder it is opened as "maps/..." so saving keeps working
	char aRelative[IO_MAX_PATH_LENGTH] = "";
	{
		std::string Path = aPath;
		std::replace(Path.begin(), Path.end(), '\\', '/');
		const size_t Folder = Path.rfind("/maps/");
		if(Folder != std::string::npos)
			str_copy(aRelative, Path.c_str() + Folder + 1);
	}
	m_FollowLoad = true;
	const bool Loaded = aRelative[0] != '\0' && Storage()->FileExists(aRelative, IStorage::TYPE_SAVE) ?
				    Editor()->Load(aRelative, IStorage::TYPE_SAVE) :
				    Editor()->Load(aPath, IStorage::TYPE_ALL_OR_ABSOLUTE);
	m_FollowLoad = false;
	char aBuf[IO_MAX_PATH_LENGTH + 64];
	str_format(aBuf, sizeof(aBuf), Loaded ? "The game server changed the map: co-create is on %s now." : "The game server changed to %s, but it could not be opened.", fs_filename(aPath));
	SetNotice(aBuf);
}


// TexStudio: packing a co-create save (read the saved file, hash it, diff its blocks
// against the base) runs on a background thread: for a Celeste-scale map that was a
// 20-60 ms main-thread hitch on every save, in the same process as the game client.
namespace
{
struct SSavePackJob
{
	IStorage *m_pStorage = nullptr;
	std::string m_Path;
	bool m_Auto = false;
	std::vector<uint8_t> m_vBase;
	SHA256_DIGEST m_BaseHash = {};
	std::atomic<bool> m_Done{false};
	// results
	bool m_Ok = false;
	bool m_TooBig = false;
	int m_FrameType = 0; // 0 blocks, 1 delta, 2 whole map
	std::vector<uint8_t> m_vSent;
	SHA256_DIGEST m_SentHash = {};
	CEditorPacker m_Packer;
	int64_t m_PackMs = 0;

	void Run()
	{
		const int64_t Start = time_get();
		void *pData = nullptr;
		unsigned Size = 0;
		if(!m_pStorage->ReadFile(m_Path.c_str(), IStorage::TYPE_SAVE, &pData, &Size) || pData == nullptr)
		{
			m_Done = true;
			return;
		}
		if(Size >= MAX_FRAME_SIZE)
		{
			m_TooBig = true;
			free(pData);
			m_Done = true;
			return;
		}
		m_vSent.assign(static_cast<uint8_t *>(pData), static_cast<uint8_t *>(pData) + Size);
		free(pData);
		m_SentHash = sha256(m_vSent.data(), m_vSent.size());
		bool HaveBlocks = false;
		if(!m_vBase.empty())
		{
			m_Packer.AddU8(m_Auto ? 1 : 0);
			m_Packer.AddRaw(m_BaseHash.data, sizeof(m_BaseHash.data));
			size_t Literal = 0;
			HaveBlocks = AddChangedBlocks(m_Packer, m_vBase.data(), m_vBase.size(), m_vSent.data(), m_vSent.size(), &Literal);
			if(HaveBlocks)
				log_info("collab", "save: sending %d changed block bytes of %d (the server has the rest)", (int)Literal, (int)m_vSent.size());
			else
				m_Packer = CEditorPacker();
		}
		m_FrameType = HaveBlocks ? 0 : 2; // delta fallback is built by the caller path below if needed
		m_Ok = true;
		m_PackMs = (time_get() - Start) * 1000 / time_freq();
		m_Done = true;
	}
};
} // namespace

void CEditorCollab::UpdateSave()
{
	// TexStudio: a background save-pack job is running: poll it, queue the frame when done
	if(m_pSavePackJob)
	{
		// keep a local owner: the detached thread may already have released its
		// capture, so clearing the member first would free the job under us
		const std::shared_ptr<void> pJobOwner = m_pSavePackJob;
		auto *pJob = static_cast<SSavePackJob *>(pJobOwner.get());
		if(!pJob->m_Done)
			return;
		m_pSavePackJob = nullptr;
		m_SavePending = false;
		const bool Auto = pJob->m_Auto;
		m_AutosavePending = false;
		if(pJob->m_TooBig)
		{
			SetNotice("The map is too big to send it to the server.");
			return;
		}
		if(!pJob->m_Ok)
		{
			SetNotice("Could not read the map to send it to the server.");
			return;
		}
		m_vSaveSent = std::move(pJob->m_vSent);
		m_SaveSentHash = pJob->m_SentHash;
		m_SaveSentAuto = Auto;
		log_info("collab", "save: packing the changes took %lld ms in the background", (long long)pJob->m_PackMs);
		if(pJob->m_FrameType == 0)
			QueueFrame(MakeFrame(C_SAVE_BLOCKS, pJob->m_Packer));
		else
		{
			// changed-blocks packing was not possible: old byte-range delta, then whole map
			CEditorPacker Delta;
			if(BuildSaveDelta(m_vSaveSent, Auto, Delta))
				QueueFrame(MakeFrame(C_SAVE_DELTA, Delta));
			else
				QueueFrame(MakeFrame(Auto ? C_AUTOSAVE : C_SAVE, m_vSaveSent.data(), m_vSaveSent.size()));
		}
		return;
	}
	if(!m_SavePending && m_aGameMapPending[0] != '\0' && !Editor()->IsSaving(m_aSaveMap))
	{
		FollowGameMap();
		return;
	}
	if(!m_SavePending || Editor()->IsSaving(m_aSaveMap))
		return;
	// hand the saved file to the background pack job; m_SavePending stays true until
	// the frame is queued, so no second save overwrites the file while it is read
	auto pJob = std::make_shared<SSavePackJob>();
	pJob->m_pStorage = Storage();
	pJob->m_Path = m_aSaveMap;
	pJob->m_Auto = m_AutosavePending;
	const bool UseSaveBase = !m_vSaveBase.empty();
	pJob->m_vBase = UseSaveBase ? m_vSaveBase : m_vSnapBase;
	pJob->m_BaseHash = UseSaveBase ? m_SaveBaseHash : m_SnapBaseHash;
	m_pSavePackJob = pJob;
	std::thread([pJob]() { pJob->Run(); }).detach();
}
bool CEditorCollab::BuildSaveDelta(const std::vector<uint8_t> &vNew, bool Auto, CEditorPacker &Packer) const
{
	const std::vector<uint8_t> &vBase = !m_vSaveBase.empty() ? m_vSaveBase : m_vSnapBase;
	if(vBase.empty())
		return false;
	const std::vector<std::pair<size_t, size_t>> vBaseBlocks = DatafileBlocks(vBase.data(), vBase.size());
	const std::vector<std::pair<size_t, size_t>> vNewBlocks = DatafileBlocks(vNew.data(), vNew.size());
	if(vBaseBlocks.empty() || vNewBlocks.empty())
		return false;
	std::map<std::pair<size_t, std::string>, size_t> BaseByContent;
	for(const auto &[Offset, Len] : vBaseBlocks)
	{
		if(Len < 64)
			continue;
		const SHA256_DIGEST Hash = sha256(vBase.data() + Offset, Len);
		BaseByContent.emplace(std::make_pair(Len, std::string((const char *)Hash.data, sizeof(Hash.data))), Offset);
	}
	Packer.AddU8(Auto ? 1 : 0);
	const SHA256_DIGEST BaseHash = sha256(vBase.data(), vBase.size());
	Packer.AddRaw(BaseHash.data, sizeof(BaseHash.data));
	Packer.AddU32(vNew.size());
	size_t Literal = 0, Reused = 0;
	const auto &&AddLiteral = [&](size_t From, size_t To) {
		if(To <= From)
			return;
		Packer.AddU8(0);
		Packer.AddU32(To - From);
		Packer.AddRaw(vNew.data() + From, To - From);
		Literal += To - From;
	};
	size_t LiteralStart = 0;
	for(const auto &[Offset, Len] : vNewBlocks)
	{
		if(Len < 64)
			continue;
		const SHA256_DIGEST Hash = sha256(vNew.data() + Offset, Len);
		const auto Found = BaseByContent.find(std::make_pair(Len, std::string((const char *)Hash.data, sizeof(Hash.data))));
		if(Found == BaseByContent.end())
			continue;
		AddLiteral(LiteralStart, Offset);
		Packer.AddU8(1);
		Packer.AddU32(Found->second);
		Packer.AddU32(Len);
		Reused += Len;
		LiteralStart = Offset + Len;
	}
	AddLiteral(LiteralStart, vNew.size());
	log_info("collab", "save: sending %d of %d bytes (%d bytes the server has already)", (int)Literal, (int)vNew.size(), (int)Reused);
	return true;
}

void CEditorCollab::SendAdminLogin(const char *pPassword, bool Automatic)
{
	if(m_State != EState::ONLINE || pPassword[0] == '\0')
		return;
	// TexStudio: kept for this server when the roster makes us an admin (HandleRoster)
	m_AdminPasswordSent = pPassword;
	m_AdminLoginPending = true;
	const SHA256_DIGEST Response = SecretResponse(m_aSalt, pPassword);
	CEditorPacker Packer;
	Packer.AddRaw(Response.data, sizeof(Response.data));
	Packer.AddU8(Automatic ? 1 : 0);
	QueueFrame(MakeFrame(C_ADMIN_LOGIN, Packer));
}

// TexStudio: stop being an admin on this server (mode 2; the digest is not checked)
void CEditorCollab::SendAdminLogout()
{
	if(m_State != EState::ONLINE)
		return;
	CEditorPacker Packer;
	SHA256_DIGEST Empty = {};
	Packer.AddRaw(Empty.data, sizeof(Empty.data));
	Packer.AddU8(2);
	QueueFrame(MakeFrame(C_ADMIN_LOGIN, Packer));
}

// TexStudio: the host (or, the host away, the first admin) saves the map on the server every few minutes when it changed
// (ed_cocreate_autosave minutes, 0 = off); the game server is not reloaded for it
void CEditorCollab::UpdateAutosave()
{
	const float Time = Client()->GlobalTime();
	if(m_LastAutosave <= 0.0f)
		m_LastAutosave = Time;
	if(g_Config.m_EdCocreateAutosave <= 0 || !(m_OwnFlags & PERM_SAVE) || !MakesRoom() || m_SavePending || Editor()->IsSaving(m_aSaveMap))
		return;
	if(Time - m_LastAutosave < g_Config.m_EdCocreateAutosave * 60.0f)
		return;
	m_LastAutosave = Time;
	if(!m_pCollabMap->m_Modified)
		return;
	if(MapLooksEmptied("Autosave"))
		return;
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		SetNotice(pErrorMessage);
	};
	Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
	if(m_pCollabMap->Save(m_aSaveMap, ErrorHandler))
	{
		m_SavePending = true;
		m_AutosavePending = true;
		m_pCollabMap->m_Modified = false;
	}
}

bool CEditorCollab::OnSaveRequest()
{
	if(m_State != EState::ONLINE || Map() != m_pCollabMap)
		return false;
	if(!(m_OwnFlags & PERM_SAVE))
	{
		SetNotice("You don't have the permission to save this map on the server.");
		return true;
	}
	Editor()->SaveMapView(true); // TexStudio: Ctrl+S keeps your camera (x, y, zoom) and view at once
	if(m_SavePending || Editor()->IsSaving(m_aSaveMap))
	{
		// TexStudio: never silently swallow Ctrl+S; say why nothing happened
		SetNotice("The previous save is still being sent to the server...");
		log_warn("collab", "save request ignored: previous save still pending (packing=%d, writing=%d)",
			m_pSavePackJob ? 1 : 0, Editor()->IsSaving(m_aSaveMap) ? 1 : 0);
		return true;
	}
	if(MapLooksEmptied("Saving"))
		return true;
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		SetNotice(pErrorMessage);
	};
	Storage()->CreateFolder(COLLAB_FOLDER, IStorage::TYPE_SAVE);
	if(m_pCollabMap->Save(m_aSaveMap, ErrorHandler))
	{
		m_SavePending = true;
		m_pCollabMap->m_Modified = false;
	}
	return true;
}

void CEditorCollab::SendCursor()
{
	if(Map() != m_pCollabMap)
		return;
	const float Time = Client()->GlobalTime();
	if(Time - m_LastCursorTime < CURSOR_INTERVAL)
		return;
	// TexStudio: away (zzz over your tee for the others): playing in the game, another window in front (alt+tab), or no
	// mouse / key for a minute
	const bool Focused = static_cast<IEngineGraphics *>(Graphics())->WindowActive() != 0;
	const vec2 MouseNow(Ui()->MouseX(), Ui()->MouseY());
	// a key going down or up, or the mouse moving (a key that only stays down is no activity)
	uint64_t KeysHash = 1469598103934665603ULL;
	for(int Key = KEY_FIRST + 1; Key < KEY_LAST; Key++)
		if(Input()->KeyIsPressed(Key))
			KeysHash = (KeysHash ^ (uint64_t)Key) * 1099511628211ULL;
	const bool Active = distance(MouseNow, m_LastMouse) > 0.5f || KeysHash != m_LastKeysHash;
	m_LastKeysHash = KeysHash;
	if(!m_Background && Focused && Active)
		m_LastActivity = Time;
	m_LastMouse = MouseNow;
	const bool Away = m_Background || !Focused || Time - m_LastActivity >= 60.0f;
	const vec2 Position = Away ? m_LastSentCursor : Editor()->MapView()->MouseWorldNoParaPos();
	if(Position == m_LastSentCursor && !m_ForceCursorSend && Away == m_SentAway)
		return;
	m_SentAway = Away;
	m_ForceCursorSend = false;
	m_LastCursorTime = Time;
	m_LastSentCursor = Position;
	CEditorPacker Packer;
	Packer.AddF32(Position.x);
	Packer.AddF32(Position.y);
	Packer.AddU8((int)Editor()->m_CursorType | (Away ? CURSOR_AWAY_FLAG : 0));
	QueueFrame(MakeFrame(C_CURSOR, Packer));
}

void CEditorCollab::OpenPasswordPrompt(bool GameServer, float x, float y)
{
	m_PasswordPromptGame = GameServer;
	CLineInput *pInput = GameServer ? static_cast<CLineInput *>(&m_GamePasswordInput) : static_cast<CLineInput *>(&m_PasswordInput);
	pInput->Clear();
	Ui()->DoPopupMenu(&m_PopupPasswordId, x, y, 220.0f, 60.0f, this, PopupPassword);
	Ui()->SetActiveItem(pInput);
}

void CEditorCollab::GameServerAddress(char *pAddress, int AddressSize) const
{
	// a port or a local address means the computer of the co-create server, seen from here
	char aHost[128];
	str_copy(aHost, m_aConnectedAddress);
	char *pPort = const_cast<char *>(str_rchr(aHost, ':'));
	if(pPort != nullptr)
		*pPort = '\0';

	const char *pPortOfGame = str_rchr(m_aGameServer, ':');
	if(str_isallnum(m_aGameServer))
		str_format(pAddress, AddressSize, "%s:%s", aHost, m_aGameServer);
	else if((str_startswith(m_aGameServer, "127.") || str_startswith(m_aGameServer, "localhost")) && pPortOfGame != nullptr)
		str_format(pAddress, AddressSize, "%s%s", aHost, pPortOfGame);
	else
		str_copy(pAddress, m_aGameServer, AddressSize);
}

bool CEditorCollab::GamePasswordFor(const char *pAddress, char *pPassword, int PasswordSize) const
{
	if(m_State != EState::ONLINE || m_aGameServer[0] == '\0' || pAddress == nullptr)
		return false;
	char aGame[256];
	GameServerAddress(aGame, sizeof(aGame));
	if(str_comp(aGame, pAddress) != 0)
		return false;
	// the co-create join password (typed or saved, already proven correct) is the
	// game server password too; never the admin/rcon password, never logged
	str_copy(pPassword, m_JoinPasswordSent.c_str(), PasswordSize);
	return true;
}

void CEditorCollab::ConnectGameServer(const char *pPassword)
{
	char aAddress[256];
	GameServerAddress(aAddress, sizeof(aAddress));
	m_GameConnecting = true;
	CollabLog("[%d %s] game server: connecting to %s", m_Index, m_aServerName, aAddress);
	Client()->Connect(aAddress, pPassword);
}

void CEditorCollab::UpdateGameServer()
{
	if(m_State != EState::ONLINE)
		return;

	const int GameState = Client()->State();
	const float Now = Client()->GlobalTime();
	// TexStudio: you created this server while playing on another server: its game opens in a new game window as
	// soon as the game server is up (your game stays where it is)
	if(m_GameNewSession && m_GameAutoConnectAllowed && m_aGameServer[0] != '\0')
	{
		char aAddress[256];
		GameServerAddress(aAddress, sizeof(aAddress));
		const char *pPort = str_rchr(aAddress, ':');
		if(!g_Config.m_ClMultipleGames || GameState == IClient::STATE_OFFLINE || pPort == nullptr)
			m_GameNewSession = false; // the normal autoconnect below joins it
		else if(!HostPortFree(str_toint(pPort + 1), true))
		{
			m_GameNewSession = false;
			m_GameAutoConnectAllowed = false;
			char aCommand[512];
			str_format(aCommand, sizeof(aCommand), "game_new \"%s\" 1 %s", aAddress, m_JoinPasswordSent.c_str());
			Editor()->Console()->ExecuteLine(aCommand, IConsole::CLIENT_ID_UNSPECIFIED);
			SetNotice("The co-create game opens in a new game window.");
			return;
		}
		else
			return; // the game server isn't open yet
	}
	// TexStudio: leaving a game server stays disconnected. Once you were in the
	// game and are offline again (and not in our own connect attempt), any pending
	// auto-connect/retry is cancelled - it must not pull you back to the
	// co-create game server. Only creating a new co-create server yourself (or
	// explicitly clicking the plug button) connects again.
	if(GameState == IClient::STATE_ONLINE)
		m_WasGameOnline = true;
	else if(GameState == IClient::STATE_OFFLINE && m_WasGameOnline && !m_GameConnecting)
	{
		m_WasGameOnline = false;
		m_GameAutoConnectAllowed = false;
		m_GameConnectDeadline = 0.0f;
		m_GameConnectTried = true;
	}
	if(m_GameConnecting)
	{
		if(GameState == IClient::STATE_ONLINE)
		{
			m_GameConnecting = false;
			m_GameConnectDeadline = 0.0f;
			m_GameConnectTries = 0;
			CollabLog("[%d %s] game server: connected", m_Index, m_aServerName);
		}
		else if(GameState == IClient::STATE_OFFLINE)
		{
			m_GameConnecting = false;
			CollabLog("[%d %s] game server: not connected: %s", m_Index, m_aServerName, Client()->ErrorString());
			// TexStudio: the game server may not be open yet (it starts after the co-create server):
			// keep connecting by itself until it answers, no Esc / manual retry needed
			if(str_find_nocase(Client()->ErrorString(), "password"))
			{
				m_GameConnectDeadline = 0.0f;
				m_GameAutoConnectAllowed = false; // rejected/different: ask via the normal password popup, don't retry
				SetNotice("The game server didn't accept the co-create password, so you weren't connected to it.");
			}
			else if(Now < m_GameConnectDeadline)
			{
				m_GameConnectNextTry = Now + 2.0f;
				SetNotice("Waiting for the game server to open — connecting by itself...");
			}
			else
			{
				char aBuf[256];
				str_format(aBuf, sizeof(aBuf), "Could not connect to the game server: %s", Client()->ErrorString());
				SetNotice(aBuf);
			}
		}
	}
	// TexStudio: auto-connect ONLY when you just created this co-create server
	// yourself (m_GameAutoConnectAllowed, set in LaunchServer) or explicitly
	// clicked the plug button. Joining an existing co-create server, opening a
	// new session, and leaving a game server never connect by themselves.
	else if(m_GameAutoConnectAllowed && g_Config.m_EdCocreateAutoconnect && m_aGameServer[0] != '\0' && GameState == IClient::STATE_OFFLINE &&
		(!m_GameConnectTried || (Now < m_GameConnectDeadline && Now >= m_GameConnectNextTry)))
	{
		if(!m_GameConnectTried)
		{
			m_GameConnectTried = true;
			m_GameConnectDeadline = Now + 90.0f; // the game server gets 90 s to open
			m_GameConnectTries = 0;
		}
		m_GameConnectTries++;
		// TexStudio: the password that joined co-create (typed or saved) is also the game server's
		ConnectGameServer(m_JoinPasswordSent.c_str());
	}

	UpdateGameRcon();

	if(m_ReloadPending)
	{
		if(GameState != IClient::STATE_ONLINE)
		{
			m_ReloadPending = false;
			SetNotice("Autoreload: you aren't connected to the game server.");
		}
		else if(!OnOurGameServer())
		{
			// TexStudio: never reload another server you play on (e.g. the local play test server: it reloaded
			// its own map at every co-create save)
			m_ReloadPending = false;
			SetNotice("Autoreload: you aren't on this co-create's game server.");
		}
		else if(Client()->RconAuthed())
		{
			m_ReloadPending = false;
			Client()->Rcon("hot_reload");
			SetNotice("Reloading the map on the game server.");
		}
		else if(!m_ReloadAuthTried && !m_JoinPasswordSent.empty())
		{
			m_ReloadAuthTried = true;
			Client()->RconAuth("", m_JoinPasswordSent.c_str(), g_Config.m_ClDummy);
		}
		else if(Client()->GlobalTime() - m_ReloadTime > 5.0f)
		{
			m_ReloadPending = false;
			SetNotice("Autoreload: log in to rcon on the game server to reload the map.");
		}
	}
}

// TexStudio: the host logs in to the rcon of the game server it started, without the console, however it joined it
// (127.0.0.1, home network or internet address): the game port must match and the address be local or the name ours
bool CEditorCollab::OnOurGameServer() const
{
	if(m_State != EState::ONLINE || Client()->State() != IClient::STATE_ONLINE)
		return false;
	char aAddress[256];
	GameServerAddress(aAddress, sizeof(aAddress));
	const char *pPort = str_rchr(aAddress, ':');
	const NETADDR &Connected = Client()->ServerAddress();
	const bool SamePort = pPort != nullptr && Connected.port == str_toint(pPort + 1);
	const bool SameAddress = str_comp(Client()->ConnectAddressString(), aAddress) == 0;
	const bool Local = (Connected.type & NETTYPE_IPV4) && net_addr_is_local(&Connected);
	// an admin who came through the relay or another address has another game port than the one computed from the
	// co-create address; the game server's name (ours + " [co-create]") still tells it is ours
	const bool OurName = m_aServerName[0] != '\0' && str_find(Client()->ServerInfo().m_aName, m_aServerName) != nullptr;
	return OurName || (SamePort && (SameAddress || Local));
}

void CEditorCollab::UpdateGameRcon()
{
	if(m_State != EState::ONLINE || Client()->State() != IClient::STATE_ONLINE)
	{
		m_GameRconTried = false;
		m_GameRconTries = 0;
		m_GameRconDone = false;
		return;
	}
	if(Client()->RconAuthed())
	{
		if(m_GameRconTries > 0 && !m_GameRconDone && !(m_OwnFlags & FLAG_OWNER))
			SetNotice("You are an admin: logged in to the game server's rcon.");
		m_GameRconDone = true;
		return;
	}
	if(m_aGameRconPassword[0] == '\0')
		return;
	// a login that didn't work (sent too early, lost) is tried again after 3 s, at most 3 times
	if(m_GameRconTried)
	{
		if(m_GameRconTries >= 3 || Client()->GlobalTime() - m_GameRconTryTime < 3.0f)
		{
			if(m_GameRconTries >= 3 && !m_GameRconDone && Client()->GlobalTime() - m_GameRconTryTime >= 3.0f)
			{
				m_GameRconDone = true;
				SetNotice("Could not log in to the game server's rcon (the host may have to start the server again).");
			}
			return;
		}
		m_GameRconTried = false;
	}
	if(!OnOurGameServer())
		return;
	m_GameRconTried = true;
	m_GameRconTries++;
	m_GameRconTryTime = Client()->GlobalTime();
	Client()->RconAuth("", m_aGameRconPassword, g_Config.m_ClDummy);
}

void CEditorCollab::OnUpdate()
{
	InitInputs();
	UpdateLocalServerQuestion();
	// TexStudio test: join a co-create server from the console
	if(m_Index == 0 && g_Config.m_EdCocreateConnect[0] != '\0')
	{
		char aAddress[128];
		str_copy(aAddress, g_Config.m_EdCocreateConnect);
		g_Config.m_EdCocreateConnect[0] = '\0';
		JoinNew(aAddress);
	}
	if(g_Config.m_EdCocreateGrow[0] != '\0' && Editor()->Collab() == this)
	{
		int Id = -1, Side = 0, Amount = 0;
		char aPerson[64];
		int X0, Y0, X1, Y1;
		int TestDrawing;
		if(str_comp(g_Config.m_EdCocreateGrow, "players") == 0)
			m_TestOpenPlayers = true;
		else if(str_comp(g_Config.m_EdCocreateGrow, "host") == 0)
			StartHosting(); // test: like the Launch server button
		else if(str_comp(g_Config.m_EdCocreateGrow, "host yes") == 0 || str_comp(g_Config.m_EdCocreateGrow, "host cancel") == 0)
		{
			// test: the answer to the local server question
			Ui()->ClosePopupMenu(&m_LocalConfirm);
			m_LocalConfirm.Reset();
			AnswerLocalServerQuestion(str_comp(g_Config.m_EdCocreateGrow, "host yes") == 0);
		}
		else if(str_comp(g_Config.m_EdCocreateGrow, "save") == 0)
			OnSaveRequest(); // test: like Ctrl+S on the co-create map
		else if(sscanf(g_Config.m_EdCocreateGrow, "drawtest %d", &TestDrawing) == 1)
			m_TestDrawing = TestDrawing != 0; // test: as if the mouse button were held (fast compare only)
		else if(int Dx = 0, Dy = 0; sscanf(g_Config.m_EdCocreateGrow, "move %63s %d %d %d %d %d %d", aPerson, &X0, &Y0, &X1, &Y1, &Dx, &Dy) == 7)
		{
			// test: like dragging the area's move button by Dx, Dy tiles and letting go
			m_MoveAreaPerson = aPerson;
			m_MoveArea = {"", X0, Y0, X1, Y1};
			for(const SEditArea &Zone : m_vAllZones)
				if(Zone.m_Group == m_MoveAreaPerson && Zone.m_X0 == X0 && Zone.m_Y0 == Y0)
					m_MoveArea.m_Group = Zone.m_Group;
			for(const SPeer &Peer : m_vPeers)
				for(const SEditArea &Area : Peer.m_vAreas)
					if(Peer.m_Name == m_MoveAreaPerson && Area.m_X0 == X0 && Area.m_Y0 == Y0)
						m_MoveArea.m_Group = Area.m_Group;
			m_MoveDelta = ivec2(Dx, Dy);
			ApplyAreaMove();
		}
		else if(sscanf(g_Config.m_EdCocreateGrow, "addzone %63s", aPerson) == 1)
		{
			// test: like the Players window's "Add zone" button (person here, without spaces)
			for(const SPeer &Peer : m_vPeers)
				if(Peer.m_Name == aPerson)
				{
					AddZone(Peer);
					break;
				}
		}
		else if(sscanf(g_Config.m_EdCocreateGrow, "deltele %63s", aPerson) == 1)
			DeleteZoneTeles(aPerson);
		else if(sscanf(g_Config.m_EdCocreateGrow, "del %63s %d %d %d %d", aPerson, &X0, &Y0, &X1, &Y1) == 5)
		{
			// test: delete an area like its button (person without spaces)
			CEditorPacker Packer;
			Packer.AddStr(aPerson);
			Packer.AddU32(X0);
			Packer.AddU32(Y0);
			Packer.AddU32(X1);
			Packer.AddU32(Y1);
			QueueFrame(MakeFrame(C_DELETE_AREA, Packer));
		}
		else if(sscanf(g_Config.m_EdCocreateGrow, "%d %d %d", &Id, &Side, &Amount) == 3 && Amount > 0)
		{
			m_GrowAmount = Amount;
			if(const SPeer *pPeer = FindPeer(Id))
				SendGrowZone(pPeer->m_Name, Side);
		}
		g_Config.m_EdCocreateGrow[0] = '\0';
	}
	// TexStudio: with several co-create servers, the server list and the game's co-create question run in the one the
	// open tab shows, the camera glide only on this connection's own map
	if(Editor()->Collab() == this)
		UpdateDiscovery();
	UpdateGameServer();
	if(m_Index == 0)
		UpdateGameServerOffer();
	if(m_pCollabMap == nullptr || m_pCollabMap == Editor()->Map())
		UpdateCameraGlide();
	if(m_State == EState::OFFLINE)
		return;

	if(m_State == EState::ONLINE && m_pCollabMap != nullptr && !IsCollabMapOpen())
	{
		Disconnect("You closed the map, so you left the co-create server.");
		return;
	}

	if(m_State == EState::ONLINE && IsCollabMapOpen())
	{
		if(m_LoadingMap && m_Upload == EUpload::NONE && !Editor()->IsSaving(m_aUploadMap))
		{
			BeginUpload();
			if(m_Upload == EUpload::NONE)
			{
				CancelMapLoad();
				return;
			}
		}
		UpdateUpload();
		UpdateAutosave();
		UpdateSave();
		const float Time = Client()->GlobalTime();
		if(Time - m_LastRoomCheck >= 1.0f)
		{
			m_LastRoomCheck = Time;
			MakeRoomForZones();
		}
		if(Time - m_LastDiffTime >= DIFF_INTERVAL)
		{
			m_LastDiffTime = Time;
			FlushLocalChanges();
		}
		SendCursor();
	}
	PumpConnection();
}

// TexStudio: drag a rectangle on the map = one more edit area for the chosen person
void CEditorCollab::DoAreaPickInput(vec2 MouseWorld)
{
	const SPeer *pPeer = FindPeer(m_PickAreaPeer);
	if(m_State != EState::ONLINE || Map() != m_pCollabMap || pPeer == nullptr || m_PickAreaGroup < 0 ||
		m_PickAreaGroup >= (int)m_vServerGroups.size() || m_PickAreaGroup >= (int)m_pCollabMap->m_vpGroups.size())
	{
		m_PickAreaPeer = -1;
		return;
	}
	const std::shared_ptr<CLayerGroup> &pGroup = m_pCollabMap->m_vpGroups[m_PickAreaGroup];
	str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Edit areas for %s in %s: drag a rectangle to add, Shift+drag to take out, right click or Esc when done.", pPeer->m_Name.c_str(), m_vServerGroups[m_PickAreaGroup].c_str());
	const ivec2 Tile((int)std::floor((MouseWorld.x - pGroup->m_OffsetX) / 32.0f), (int)std::floor((MouseWorld.y - pGroup->m_OffsetY) / 32.0f));

	// Ctrl + drag and the middle button move the map, they make no area
	if(m_PickDragging && Input()->ModifierIsPressed())
	{
		m_PickDragging = false;
		Ui()->SetActiveItem(nullptr);
	}
	if(!m_PickDragging && Ui()->MouseButtonClicked(0) && !Input()->ModifierIsPressed() && !Ui()->MouseButton(2) && !Ui()->IsPopupHovered())
	{
		m_PickDragging = true;
		m_PickStart = Tile;
		Ui()->SetActiveItem(Editor()->MapView());
	}
	else if(m_PickDragging && !Ui()->MouseButton(0))
	{
		m_PickDragging = false;
		Ui()->SetActiveItem(nullptr);
		std::vector<SEditArea> vAreas = pPeer->m_vAreas;
		if(Input()->ShiftIsPressed())
		{
			// Shift: the box is taken out of this group's areas (what is left of an area stays, in up to 4 parts)
			const SEditArea Cut{m_vServerGroups[m_PickAreaGroup], std::min(m_PickStart.x, Tile.x), std::min(m_PickStart.y, Tile.y), std::max(m_PickStart.x, Tile.x), std::max(m_PickStart.y, Tile.y)};
			std::vector<SEditArea> vLeft;
			for(const SEditArea &Area : vAreas)
			{
				if(Area.m_Group != Cut.m_Group || Area.m_X1 < Cut.m_X0 || Area.m_X0 > Cut.m_X1 || Area.m_Y1 < Cut.m_Y0 || Area.m_Y0 > Cut.m_Y1)
				{
					vLeft.push_back(Area);
					continue;
				}
				if(Area.m_Y0 < Cut.m_Y0)
					vLeft.push_back({Area.m_Group, Area.m_X0, Area.m_Y0, Area.m_X1, Cut.m_Y0 - 1});
				if(Area.m_Y1 > Cut.m_Y1)
					vLeft.push_back({Area.m_Group, Area.m_X0, Cut.m_Y1 + 1, Area.m_X1, Area.m_Y1});
				const int MidY0 = std::max(Area.m_Y0, Cut.m_Y0), MidY1 = std::min(Area.m_Y1, Cut.m_Y1);
				if(Area.m_X0 < Cut.m_X0)
					vLeft.push_back({Area.m_Group, Area.m_X0, MidY0, Cut.m_X0 - 1, MidY1});
				if(Area.m_X1 > Cut.m_X1)
					vLeft.push_back({Area.m_Group, Cut.m_X1 + 1, MidY0, Area.m_X1, MidY1});
			}
			if(vLeft.size() > (size_t)MAX_AREAS)
				SetNotice("Too many areas would be left.");
			else
				SendAreas(*pPeer, vLeft);
			return;
		}
		// areas of the same group that overlap or touch the new one become one area with it
		SEditArea New{m_vServerGroups[m_PickAreaGroup], std::min(m_PickStart.x, Tile.x), std::min(m_PickStart.y, Tile.y), std::max(m_PickStart.x, Tile.x), std::max(m_PickStart.y, Tile.y)};
		for(bool Merged = true; Merged;)
		{
			Merged = false;
			for(auto It = vAreas.begin(); It != vAreas.end(); ++It)
				if(It->m_Group == New.m_Group && It->m_X0 <= New.m_X1 + 1 && New.m_X0 <= It->m_X1 + 1 && It->m_Y0 <= New.m_Y1 + 1 && New.m_Y0 <= It->m_Y1 + 1)
				{
					New = {New.m_Group, std::min(New.m_X0, It->m_X0), std::min(New.m_Y0, It->m_Y0), std::max(New.m_X1, It->m_X1), std::max(New.m_Y1, It->m_Y1)};
					vAreas.erase(It);
					Merged = true;
					break;
				}
		}
		if(vAreas.size() >= (size_t)MAX_AREAS)
			SetNotice("This person has the most areas already.");
		else
		{
			vAreas.push_back(New);
			SendAreas(*pPeer, vAreas);
		}
	}
	if(m_PickDragging && m_pCollabMap->m_pGameGroup)
	{
		CUIRect Rect;
		Rect.x = std::min(m_PickStart.x, Tile.x) * 32.0f + pGroup->m_OffsetX;
		Rect.y = std::min(m_PickStart.y, Tile.y) * 32.0f + pGroup->m_OffsetY;
		Rect.w = (std::abs(Tile.x - m_PickStart.x) + 1) * 32.0f;
		Rect.h = (std::abs(Tile.y - m_PickStart.y) + 1) * 32.0f;
		m_pCollabMap->m_pGameGroup->MapScreen();
		Rect.Draw(Input()->ShiftIsPressed() ? ColorRGBA(1.0f, 0.2f, 0.2f, 0.35f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.35f), IGraphics::CORNER_NONE, 0.0f);
		Ui()->MapScreen();
	}
	if(Ui()->MouseButtonClicked(1) || Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE))
	{
		m_PickAreaPeer = -1;
		m_PickDragging = false;
		SetNotice("Done choosing edit areas.");
	}
}

// TexStudio: edit areas on the map: admins see everybody's, others their own
// TexStudio: everybody sees every zone / edit area of this map (also of people not here) as an outline with the
// person's name; inside nothing is drawn. The eye button next to Players hides them (while choosing areas they show).
void CEditorCollab::RenderAreas()
{
	if(!g_Config.m_EdCocreateShowAreas && m_PickAreaPeer < 0)
		return;
	const int GameGroup = GameGroupIndex();
	if(GameGroup < 0 || m_pCollabMap->m_pGameGroup == nullptr)
		return;
	const SPeer *pPick = m_PickAreaPeer >= 0 ? FindPeer(m_PickAreaPeer) : nullptr;
	if(m_vAllZones.empty() && pPick == nullptr)
		return;
	const SPeer *pOwn = FindPeer(m_OwnId);
	const bool CanDelete = (m_OwnFlags & PERM_ADMIN) != 0 && pPick == nullptr;
	if(CanDelete)
		CountZoneTeles();
	m_vAreaDeleteButtons.clear();
	m_pCollabMap->m_pGameGroup->MapScreen();
	const CScreenRect Screen = Graphics()->GetScreen();
	const float ScreenX0 = Screen.m_TopLeft.x, ScreenY0 = Screen.m_TopLeft.y, ScreenX1 = Screen.m_BottomRight.x, ScreenY1 = Screen.m_BottomRight.y;
	const float Pixel = (ScreenX1 - ScreenX0) / std::max(1, Graphics()->ScreenWidth());
	m_AreaPixel = Pixel;
	const CLayerGroup *pGroup = m_pCollabMap->m_pGameGroup.get();
	struct SAreaLabel
	{
		CUIRect m_Rect;
		std::string m_Name;
		ColorRGBA m_Color;
	};
	std::vector<SAreaLabel> vLabels;
	const auto &&DrawArea = [&](const SEditArea &Area, const char *pName, bool Own) {
		CUIRect Rect;
		Rect.x = Area.m_X0 * 32.0f + pGroup->m_OffsetX;
		Rect.y = Area.m_Y0 * 32.0f + pGroup->m_OffsetY;
		Rect.w = (Area.m_X1 - Area.m_X0 + 1) * 32.0f;
		Rect.h = (Area.m_Y1 - Area.m_Y0 + 1) * 32.0f;
		if(Rect.x > ScreenX1 || Rect.y > ScreenY1 || Rect.x + Rect.w < ScreenX0 || Rect.y + Rect.h < ScreenY0)
			return;
		const unsigned Hash = str_quickhash(pName);
		// TexStudio: own zone green, the Everyone area light blue, others by name
		const bool Everyone = str_comp(pName, EVERYONE_NAME) == 0;
		const ColorRGBA Color = Own ? ColorRGBA(0.3f, 1.0f, 0.4f, 1.0f) : Everyone ? ColorRGBA(0.35f, 0.8f, 1.0f, 1.0f) : CURSOR_COLORS[Hash % std::size(CURSOR_COLORS)];
		const float Line = std::min(Pixel * (Own ? 3.0f : 2.0f), std::min(Rect.w, Rect.h) / 4.0f);
		const ColorRGBA Edge = Color.WithAlpha(Own ? 0.95f : 0.75f);
		CUIRect{Rect.x, Rect.y, Rect.w, Line}.Draw(Edge, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{Rect.x, Rect.y + Rect.h - Line, Rect.w, Line}.Draw(Edge, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{Rect.x, Rect.y, Line, Rect.h}.Draw(Edge, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{Rect.x + Rect.w - Line, Rect.y, Line, Rect.h}.Draw(Edge, IGraphics::CORNER_NONE, 0.0f);
		// TexStudio: hosts and admins get a delete button in the top right corner (on the screen, drawn below)
		if(CanDelete && Rect.w > Pixel * 40.0f && Rect.h > Pixel * 20.0f)
		{
			const CUIRect *pUi = Ui()->Screen();
			const float Sx = pUi->w / (ScreenX1 - ScreenX0), Sy = pUi->h / (ScreenY1 - ScreenY0);
			const float Right = (Rect.x + Rect.w - ScreenX0) * Sx, Top = (Rect.y - ScreenY0) * Sy;
			SAreaDeleteButton Button;
			// TexStudio: a bit bigger (they were hard to hit)
			Button.m_Rect = {Right - 19.0f, Top + 3.0f, 16.0f, 16.0f};
			Button.m_Person = pName;
			Button.m_Area = Area;
			m_vAreaDeleteButtons.push_back(Button);
			Button.m_Kind = 1;
			Button.m_Rect.x -= 18.0f;
			m_vAreaDeleteButtons.push_back(Button);
			Button.m_Kind = 4;
			Button.m_Rect.x -= 18.0f;
			m_vAreaDeleteButtons.push_back(Button);
			// too many tele numbers in this person's zone: a warning with "Fine" and "Delete teles"
			const auto Count = m_TeleCounts.find(pName);
			const auto Ok = m_TeleOk.find(pName);
			if(Count != m_TeleCounts.end() && Count->second > g_Config.m_EdCocreateTeleWarn && (Ok == m_TeleOk.end() || Count->second > Ok->second) && Rect.w > Pixel * 200.0f)
			{
				const float Left = (Rect.x - ScreenX0) * Sx;
				Button.m_Kind = 2;
				Button.m_Rect = {Left + 4.0f, Top + 18.0f, 150.0f, 14.0f};
				m_vAreaDeleteButtons.push_back(Button);
				Button.m_Kind = 3;
				Button.m_Rect = {Left + 4.0f, Top + 34.0f, 150.0f, 14.0f};
				m_vAreaDeleteButtons.push_back(Button);
			}
		}
		// the name in the top left corner: drawn later in screen pixels (in map units the text size jumped while zooming)
		{
			const CUIRect *pUi = Ui()->Screen();
			const float Sx = pUi->w / (ScreenX1 - ScreenX0), Sy = pUi->h / (ScreenY1 - ScreenY0);
			SAreaLabel Label;
			// the buttons in the top right corner (hosts and admins) keep their room
			Label.m_Rect = {(Rect.x - ScreenX0) * Sx + 4.0f, (Rect.y - ScreenY0) * Sy + 3.0f, Rect.w * Sx - 8.0f - (CanDelete ? 62.0f : 0.0f), 12.0f};
			Label.m_Name = Everyone ? "Everyone (all may build here)" : pName;
			Label.m_Color = Color;
			if(Label.m_Rect.w > 30.0f && Rect.h * Sy > 20.0f)
				vLabels.push_back(Label);
		}
	};
	for(const SEditArea &Zone : m_vAllZones)
	{
		// the person being given areas shows below from the newest list
		if(pPick != nullptr && Zone.m_Group == pPick->m_Name)
			continue;
		DrawArea(Zone, Zone.m_Group.c_str(), pOwn != nullptr && Zone.m_Group == pOwn->m_Name);
	}
	if(pPick != nullptr)
		for(const SEditArea &Area : pPick->m_vAreas)
			DrawArea(Area, pPick->m_Name.c_str(), true);
	// TexStudio: an area being resized: its new size as an outline (red where it can't be)
	if(m_ResizingArea)
	{
		const SEditArea &N = m_ResizeNew;
		const float X = N.m_X0 * 32.0f + pGroup->m_OffsetX, Y = N.m_Y0 * 32.0f + pGroup->m_OffsetY;
		const float W = (N.m_X1 - N.m_X0 + 1) * 32.0f, H = (N.m_Y1 - N.m_Y0 + 1) * 32.0f;
		const float Line = Pixel * 3.0f;
		char aReason[160];
		const bool Blocked = AreaResizeBlocked(aReason, sizeof(aReason));
		const ColorRGBA Col = Blocked ? ColorRGBA(1.0f, 0.2f, 0.15f, 0.95f) : ColorRGBA(1.0f, 0.85f, 0.1f, 0.95f);
		CUIRect{X, Y, W, H}.Draw(Col.WithAlpha(0.12f), IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y, W, Line}.Draw(Col, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y + H - Line, W, Line}.Draw(Col, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y, Line, H}.Draw(Col, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X + W - Line, Y, Line, H}.Draw(Col, IGraphics::CORNER_NONE, 0.0f);
	}
	// TexStudio: an area being moved: a yellow outline at the new place (nothing moves before the button is let go)
	if(m_MovingArea)
	{
		const float X = (m_MoveArea.m_X0 + m_MoveDelta.x) * 32.0f + pGroup->m_OffsetX, Y = (m_MoveArea.m_Y0 + m_MoveDelta.y) * 32.0f + pGroup->m_OffsetY;
		const float W = (m_MoveArea.m_X1 - m_MoveArea.m_X0 + 1) * 32.0f, H = (m_MoveArea.m_Y1 - m_MoveArea.m_Y0 + 1) * 32.0f;
		const float Line = Pixel * 3.0f;
		// TexStudio: red where it can't go
		char aReason[160];
		const bool Blocked = AreaMoveBlocked(aReason, sizeof(aReason));
		const ColorRGBA Yellow = Blocked ? ColorRGBA(1.0f, 0.2f, 0.15f, 0.95f) : ColorRGBA(1.0f, 0.85f, 0.1f, 0.95f);
		CUIRect{X, Y, W, H}.Draw(Blocked ? ColorRGBA(1.0f, 0.2f, 0.15f, 0.15f) : ColorRGBA(1.0f, 0.85f, 0.1f, 0.12f), IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y, W, Line}.Draw(Yellow, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y + H - Line, W, Line}.Draw(Yellow, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X, Y, Line, H}.Draw(Yellow, IGraphics::CORNER_NONE, 0.0f);
		CUIRect{X + W - Line, Y, Line, H}.Draw(Yellow, IGraphics::CORNER_NONE, 0.0f);
	}
	Ui()->MapScreen();
	for(const SAreaLabel &Label : vLabels)
	{
		// a dark box behind the name, else it is hard to read on light tiles
		CUIRect Back = Label.m_Rect;
		Back.w = std::min(Label.m_Rect.w + 6.0f, TextRender()->TextWidth(10.0f, Ui()->TranslateText(Label.m_Name.c_str())) + 6.0f);
		Back.x -= 3.0f;
		Back.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.55f), IGraphics::CORNER_ALL, 3.0f);
		TextRender()->TextColor(Label.m_Color);
		SLabelProperties Props;
		Props.m_MaxWidth = Label.m_Rect.w;
		Props.m_EllipsisAtEnd = true;
		Ui()->DoLabel(&Label.m_Rect, Label.m_Name.c_str(), 10.0f, TEXTALIGN_ML, Props);
	}
	TextRender()->TextColor(TextRender()->DefaultTextColor());
	const bool Confirming = Client()->GlobalTime() - m_DeleteAreaClick < 3.0f;
	for(SAreaDeleteButton &Button : m_vAreaDeleteButtons)
	{
		if(Button.m_Kind == 2 || Button.m_Kind == 3)
		{
			const bool HotTele = Ui()->MouseInside(&Button.m_Rect) && !Ui()->IsPopupHovered();
			char aText[64];
			if(Button.m_Kind == 2)
				str_format(aText, sizeof(aText), "%d tele numbers! Fine", m_TeleCounts[Button.m_Person]);
			else
				str_copy(aText, "Delete all his teles");
			Button.m_Rect.Draw(Button.m_Kind == 2 ? ColorRGBA(0.85f, 0.5f, 0.0f, HotTele ? 0.95f : 0.8f) : ColorRGBA(0.6f, 0.1f, 0.1f, HotTele ? 0.95f : 0.8f), IGraphics::CORNER_ALL, 3.0f);
			Ui()->DoLabel(&Button.m_Rect, aText, 9.0f, TEXTALIGN_MC);
			continue;
		}
		if(Button.m_Kind == 4)
		{
			const bool HotMove = Ui()->MouseInside(&Button.m_Rect) && !Ui()->IsPopupHovered();
			Button.m_Rect.Draw(g_Config.m_EdCocreateMoveContents ? ColorRGBA(0.2f, 0.3f, 0.6f, HotMove ? 0.95f : 0.7f) : ColorRGBA(0.4f, 0.4f, 0.4f, HotMove ? 0.95f : 0.7f), IGraphics::CORNER_ALL, 3.0f);
			TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
			Ui()->DoLabel(&Button.m_Rect, "\uF0B2", 8.0f, TEXTALIGN_MC);
			TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
			continue;
		}
		if(Button.m_Kind == 1)
		{
			const bool HotGrow = Ui()->MouseInside(&Button.m_Rect) && !Ui()->IsPopupHovered();
			Button.m_Rect.Draw(ColorRGBA(0.15f, 0.45f, 0.2f, HotGrow ? 0.95f : 0.7f), IGraphics::CORNER_ALL, 3.0f);
			Ui()->DoLabel(&Button.m_Rect, "+", 11.0f, TEXTALIGN_MC);
			continue;
		}
		const bool Armed = Confirming && Button.m_Person == m_DeleteAreaPerson && Button.m_Area.m_X0 == m_DeleteArea.m_X0 && Button.m_Area.m_Y0 == m_DeleteArea.m_Y0 && Button.m_Area.m_X1 == m_DeleteArea.m_X1 && Button.m_Area.m_Y1 == m_DeleteArea.m_Y1;
		if(Armed)
		{
			// asks once more: a wider button
			Button.m_Rect.x -= 70.0f;
			Button.m_Rect.w += 70.0f;
		}
		const bool Hot = Ui()->MouseInside(&Button.m_Rect) && !Ui()->IsPopupHovered();
		Button.m_Rect.Draw(Armed ? ColorRGBA(0.9f, 0.15f, 0.1f, 0.95f) : ColorRGBA(0.6f, 0.1f, 0.1f, Hot ? 0.95f : 0.7f), IGraphics::CORNER_ALL, 3.0f);
		Ui()->DoLabel(&Button.m_Rect, Armed ? "Delete? click" : "x", Armed ? 9.0f : 11.0f, TEXTALIGN_MC);
	}
}

bool CEditorCollab::IsOnCollabMap()
{
	return m_State == EState::ONLINE && m_pCollabMap != nullptr && Editor()->Map() == m_pCollabMap;
}

bool CEditorCollab::IsCollabMap(const CEditorMap *pMap) const
{
	return m_State != EState::OFFLINE && pMap != nullptr && pMap == m_pCollabMap;
}

// TexStudio: how many tele numbers each person's zone uses (every 3 s); a new warning tells the host once
void CEditorCollab::CountZoneTeles()
{
	const float Time = Client()->GlobalTime();
	if(Time - m_LastTeleCount < 3.0f || m_pCollabMap == nullptr || m_pCollabMap->m_pTeleLayer == nullptr)
		return;
	// counted again only after the map changed (the zones list counts as a change too)
	if(m_pCollabMap->m_LastModifiedTime == m_TeleCountModified && m_vAllZones.size() == m_TeleCountZones && m_LastTeleCount >= 0.0f)
		return;
	m_TeleCountModified = m_pCollabMap->m_LastModifiedTime;
	m_TeleCountZones = m_vAllZones.size();
	m_LastTeleCount = Time;
	const CLayerTele *pTele = m_pCollabMap->m_pTeleLayer.get();
	std::map<std::string, std::set<int>> Numbers;
	for(const SEditArea &Zone : m_vAllZones)
	{
		std::set<int> &Set = Numbers[Zone.m_Group];
		for(int y = std::max(0, Zone.m_Y0); y <= std::min(Zone.m_Y1, pTele->m_Height - 1); y++)
			for(int x = std::max(0, Zone.m_X0); x <= std::min(Zone.m_X1, pTele->m_Width - 1); x++)
			{
				const CTeleTile &Tile = pTele->m_pTeleTile[y * pTele->m_Width + x];
				if(Tile.m_Type != 0 && Tile.m_Number != 0)
					Set.insert(Tile.m_Number);
			}
	}
	for(const auto &[Person, Set] : Numbers)
	{
		const int Count = Set.size();
		const int Before = m_TeleCounts.count(Person) ? m_TeleCounts[Person] : 0;
		if(Count > g_Config.m_EdCocreateTeleWarn && Before <= g_Config.m_EdCocreateTeleWarn)
		{
			char aBuf[160];
			str_format(aBuf, sizeof(aBuf), "%s uses %d tele numbers in their zone (look at their zone: Fine or Delete).", Person.c_str(), Count);
			SetNotice(aBuf);
		}
		m_TeleCounts[Person] = Count;
	}
}

// TexStudio: every tele tile inside the person's zone is removed (the change goes to everybody like any edit)
void CEditorCollab::DeleteZoneTeles(const std::string &Person)
{
	if(m_pCollabMap == nullptr || m_pCollabMap->m_pTeleLayer == nullptr)
		return;
	CLayerTele *pTele = m_pCollabMap->m_pTeleLayer.get();
	int Removed = 0;
	for(const SEditArea &Zone : m_vAllZones)
	{
		if(Zone.m_Group != Person)
			continue;
		for(int y = std::max(0, Zone.m_Y0); y <= std::min(Zone.m_Y1, pTele->m_Height - 1); y++)
			for(int x = std::max(0, Zone.m_X0); x <= std::min(Zone.m_X1, pTele->m_Width - 1); x++)
			{
				const int i = y * pTele->m_Width + x;
				if(pTele->m_pTeleTile[i].m_Type == 0 && pTele->m_pTiles[i].m_Index == 0)
					continue;
				pTele->m_pTeleTile[i] = CTeleTile{};
				pTele->m_pTiles[i] = CTile{};
				Removed++;
			}
	}
	pTele->FlagModified(0, 0, pTele->m_Width, pTele->m_Height);
	m_pCollabMap->OnModify();
	m_TeleCounts[Person] = 0;
	m_LastTeleCount = -100.0f;
	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "Deleted %d tele tiles in the zone of %s.", Removed, Person.c_str());
	SetNotice(aBuf);
}

// TexStudio: the grow menu of one person's zone, opened with the "+" on their area
CUi::EPopupMenuFunctionResult CEditorCollab::PopupAreaGrow(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CEditor *pEditor = pThis->Editor();
	if(pThis->m_State != EState::ONLINE || !(pThis->m_OwnFlags & PERM_ADMIN))
		return CUi::POPUP_CLOSE_CURRENT;
	const bool HasZone = std::any_of(pThis->m_vAllZones.begin(), pThis->m_vAllZones.end(), [&](const SEditArea &Zone) { return Zone.m_Group == pThis->m_GrowMenuPerson; }) ||
			     std::any_of(pThis->m_vPeers.begin(), pThis->m_vPeers.end(), [&](const SPeer &Peer) { return Peer.m_Name == pThis->m_GrowMenuPerson && !Peer.m_vAreas.empty(); });
	CUIRect Row, Button;
	View.HSplitTop(14.0f, &Row, &View);
	char aTitle[128];
	str_format(aTitle, sizeof(aTitle), "Grow / shrink the zone of %s", pThis->m_GrowMenuPerson.c_str());
	pThis->Ui()->DoLabel(&Row, aTitle, 10.0f, TEXTALIGN_ML);
	View.HSplitTop(4.0f, nullptr, &View);
	if(!HasZone)
		return CUi::POPUP_CLOSE_CURRENT;
	// tiles: box, -/+ (100, Shift 10, hold to repeat), shared with the Players window
	View.HSplitTop(14.0f, &Row, &View);
	Row.VSplitLeft(36.0f, &Button, &Row);
	pThis->Ui()->DoLabel(&Button, "Tiles", 10.0f, TEXTALIGN_ML);
	Row.VSplitLeft(50.0f, &Button, &Row);
	CLineInputNumber &Input = pThis->m_aZoneInputs[4];
	if(pThis->m_aZoneShown[4] != pThis->m_GrowAmount && !Input.IsActive())
	{
		Input.SetInteger(pThis->m_GrowAmount);
		pThis->m_aZoneShown[4] = pThis->m_GrowAmount;
	}
	if(pEditor->DoEditBox(&Input, &Button, 10.0f, IGraphics::CORNER_ALL, "How many tiles the zone grows by."))
	{
		pThis->m_GrowAmount = std::clamp(Input.GetInteger(), 1, 5000);
		pThis->m_aZoneShown[4] = pThis->m_GrowAmount;
	}
	const int Step = pThis->Input()->ShiftIsPressed() ? 10 : 100;
	Row.VSplitLeft(3.0f, nullptr, &Row);
	Row.VSplitLeft(18.0f, &Button, &Row);
	if(pThis->StepButton(&pThis->m_aAreaGrowButtonIds[4], "-", &Button, "Fewer tiles (100, Shift: 10). Hold to keep going."))
		pThis->m_GrowAmount = std::max(1, pThis->m_GrowAmount - Step);
	Row.VSplitLeft(2.0f, nullptr, &Row);
	Row.VSplitLeft(18.0f, &Button, &Row);
	if(pThis->StepButton(&pThis->m_aAreaGrowButtonIds[5], "+", &Button, "More tiles (100, Shift: 10). Hold to keep going."))
		pThis->m_GrowAmount = std::min(5000, pThis->m_GrowAmount + Step);
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static const char *const s_apSides[4] = {"Left", "Right", "Up", "Down"};
	const float ButtonW = (Row.w - 3 * 2.0f) / 4.0f;
	for(int Side = 0; Side < 4; Side++)
	{
		Row.VSplitLeft(ButtonW, &Button, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Editor(&pThis->m_aAreaGrowButtonIds[Side], s_apSides[Side], 0, &Button, BUTTONFLAG_LEFT, "Grow the zone on this side. When another zone is there, the whole zone moves to a free place with its blocks."))
			pThis->SendGrowZone(pThis->m_GrowMenuPerson, Side);
	}
	// TexStudio: shrink: that many tiles come off this side (blocks stay)
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	pThis->Ui()->DoLabel(&Row, "Shrink:", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(2.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	for(int Side = 0; Side < 4; Side++)
	{
		Row.VSplitLeft(ButtonW, &Button, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Editor(&pThis->m_aAreaShrinkButtonIds[Side], s_apSides[Side], 0, &Button, BUTTONFLAG_LEFT, "Make the zone smaller: the number of tiles above comes off this side. The blocks there stay."))
			pThis->ShrinkZone(pThis->m_GrowMenuPerson, Side);
	}
	return CUi::POPUP_KEEP_OPEN;
}

// TexStudio: only one zone is drawn (tile layers of the groups that move with the game layer): your own zone, or for
// hosts and admins without one the zone the camera is in. Drawing every tile of a big co-create map made it lag.
bool CEditorCollab::DrawLimit(const CEditorMap *pMap, const CLayer *pLayer, int &X0, int &Y0, int &X1, int &Y1) const
{
	if(!g_Config.m_EdCocreateDrawOneZone || m_State != EState::ONLINE || pMap != m_pCollabMap || m_pCollabMap->m_pGameGroup == nullptr)
		return false;
	const CLayerGroup *pGroup = nullptr;
	for(const auto &pCheck : pMap->m_vpGroups)
		for(const auto &pCheckLayer : pCheck->m_vpLayers)
			if(pCheckLayer.get() == pLayer)
				pGroup = pCheck.get();
	if(pGroup == nullptr || (pGroup != m_pCollabMap->m_pGameGroup.get() && (pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100)))
		return false;
	const CLayerGroup *pGame = m_pCollabMap->m_pGameGroup.get();
	bool Found = false;
	const auto &&AddBox = [&](const SEditArea &Area) {
		if(!Found)
		{
			X0 = Area.m_X0;
			Y0 = Area.m_Y0;
			X1 = Area.m_X1;
			Y1 = Area.m_Y1;
			Found = true;
			return;
		}
		X0 = std::min(X0, Area.m_X0);
		Y0 = std::min(Y0, Area.m_Y0);
		X1 = std::max(X1, Area.m_X1);
		Y1 = std::max(Y1, Area.m_Y1);
	};
	if(!m_vOwnAreas.empty())
	{
		for(const SEditArea &Area : m_vOwnAreas)
			AddBox(Area);
	}
	else if(m_OwnFlags & PERM_ADMIN)
	{
		const vec2 Camera = m_pCollabMap->m_MapViewState.m_WorldOffset;
		const int Cx = (int)std::floor((Camera.x - pGame->m_OffsetX) / 32.0f), Cy = (int)std::floor((Camera.y - pGame->m_OffsetY) / 32.0f);
		std::string Person;
		for(const SEditArea &Zone : m_vAllZones)
			if(Cx >= Zone.m_X0 && Cx <= Zone.m_X1 && Cy >= Zone.m_Y0 && Cy <= Zone.m_Y1)
				Person = Zone.m_Group;
		if(Person.empty())
			return false;
		for(const SEditArea &Zone : m_vAllZones)
			if(Zone.m_Group == Person)
				AddBox(Zone);
	}
	if(!Found)
		return false;
	// the same place in this group's tiles
	const int Dx = (int)std::round((pGroup->m_OffsetX - pGame->m_OffsetX) / 32.0f), Dy = (int)std::round((pGroup->m_OffsetY - pGame->m_OffsetY) / 32.0f);
	X0 += Dx;
	X1 += Dx;
	Y0 += Dy;
	Y1 += Dy;
	return true;
}

// TexStudio: the camera glides to the middle of your zone
void CEditorCollab::GoToOwnZone()
{
	if(m_vOwnAreas.empty())
	{
		SetNotice("You have no zone on this server.");
		return;
	}
	GlideToAreas(m_vOwnAreas);
}

// TexStudio: the camera glides to the middle of these areas (their box)
void CEditorCollab::GlideToAreas(const std::vector<SEditArea> &vAreas)
{
	if(vAreas.empty())
		return;
	SEditArea Box = vAreas[0];
	for(const SEditArea &Area : vAreas)
	{
		Box.m_X0 = std::min(Box.m_X0, Area.m_X0);
		Box.m_Y0 = std::min(Box.m_Y0, Area.m_Y0);
		Box.m_X1 = std::max(Box.m_X1, Area.m_X1);
		Box.m_Y1 = std::max(Box.m_Y1, Area.m_Y1);
	}
	if(!IsCollabMapOpen())
		return;
	m_GlideFrom = m_pCollabMap->m_MapViewState.m_WorldOffset;
	m_GlideTo = vec2((Box.m_X0 + Box.m_X1 + 1) * 16.0f, (Box.m_Y0 + Box.m_Y1 + 1) * 16.0f);
	m_GlideStart = Client()->GlobalTime();
	m_Gliding = true;
}

// TexStudio: a click on an area's delete button (hosts and admins): the first click asks, the second deletes the area
// TexStudio: your own game tee in the editor: hold the left mouse button on it, drag and let go = /tpxy there (practice)
bool CEditorCollab::DoGhostDragInput(vec2 MouseWorld)
{
	CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
	const int Own = pGameClient->m_Snap.m_LocalClientId;
	m_GhostHovered = false;
	if(!OnOurGameServer() || Own < 0 || Own >= MAX_CLIENTS || !m_aGhostKnown[Own])
	{
		m_DraggingGhost = false;
		return false;
	}
	if(m_DraggingGhost)
	{
		m_GhostDragPos = MouseWorld;
		str_copy(Editor()->m_aTooltip, "Let go: your tee in the game teleports here (practice). Right click: cancel.");
		if(Ui()->MouseButton(1) || Input()->KeyPress(KEY_ESCAPE))
		{
			m_DraggingGhost = false;
			return true;
		}
		if(!Ui()->MouseButton(0))
		{
			m_DraggingGhost = false;
			char aCommand[64];
			str_format(aCommand, sizeof(aCommand), "/tpxy %.2f %.2f", m_GhostDragPos.x / 32.0f, m_GhostDragPos.y / 32.0f);
			pGameClient->m_Chat.SendChat(0, aCommand);
			m_aGhostPos[Own] = m_GhostDragPos; // stays where you let go (the game moves it when the tee stands)
		}
		return true;
	}
	if(Ui()->IsPopupHovered() || distance(MouseWorld, m_aGhostPos[Own]) > 32.0f)
		return false;
	m_GhostHovered = true;
	str_copy(Editor()->m_aTooltip, "Your tee in the game: drag it and let go to teleport there (practice commands must be on).");
	if(Input()->KeyPress(KEY_MOUSE_1))
	{
		m_DraggingGhost = true;
		m_GhostDragPos = MouseWorld;
		return true;
	}
	return false;
}

bool CEditorCollab::DoAreaDeleteInput(vec2 MouseWorld)
{
	if(DoTeleSpotInput(MouseWorld))
		return true;
	if(DoGhostDragInput(MouseWorld))
		return true;
	// TexStudio: dragging an area: the outline follows the mouse in whole tiles (Shift snaps), let go = move
	if(m_MovingArea)
	{
		const ivec2 Delta((int)std::round((MouseWorld.x - m_MoveStartWorld.x) / 32.0f), (int)std::round((MouseWorld.y - m_MoveStartWorld.y) / 32.0f));
		m_MoveDelta = Input()->ShiftIsPressed() ? SnapAreaMove(Delta) : Delta;
		char aReason[160];
		if(AreaMoveBlocked(aReason, sizeof(aReason)))
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "%s Right click: cancel.", aReason);
		else
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Moving %s by %d, %d to %d,%d%s. Shift: snap. Edge: scroll. Right click: cancel.", m_MoveAreaPerson.c_str(), m_MoveDelta.x, m_MoveDelta.y, m_MoveArea.m_X0 + m_MoveDelta.x, m_MoveArea.m_Y0 + m_MoveDelta.y, g_Config.m_EdCocreateMoveContents ? " with blocks" : " (blocks stay)");
		if(Ui()->MouseButton(1) || Input()->KeyPress(KEY_ESCAPE))
		{
			m_MovingArea = false; // cancelled
			return true;
		}
		if(!Ui()->MouseButton(0))
		{
			m_MovingArea = false;
			ApplyAreaMove();
		}
		return true;
	}
	// TexStudio: dragging an area's edge or corner: the outline follows in whole tiles (Shift snaps to near edges)
	if(m_ResizingArea)
	{
		UpdateAreaResize(MouseWorld);
		char aReason[160];
		if(AreaResizeBlocked(aReason, sizeof(aReason)))
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "%s Right click: cancel.", aReason);
		else
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Resizing %s to %d x %d. Shift: snap. Let go to set it, right click: cancel. Blocks stay where they are.", m_ResizePerson.c_str(), m_ResizeNew.m_X1 - m_ResizeNew.m_X0 + 1, m_ResizeNew.m_Y1 - m_ResizeNew.m_Y0 + 1);
		if(Ui()->MouseButton(1) || Input()->KeyPress(KEY_ESCAPE))
		{
			m_ResizingArea = false;
			return true;
		}
		if(!Ui()->MouseButton(0))
		{
			m_ResizingArea = false;
			ApplyAreaResize();
		}
		return true;
	}
	if(m_GrowMenuPress && !Ui()->MouseButton(0))
	{
		m_GrowMenuPress = false;
		Ui()->DoPopupMenu(&m_PopupAreaGrowId, m_GrowMenuRect.x, m_GrowMenuRect.y + m_GrowMenuRect.h + 2.0f, 200.0f, 98.0f, this, PopupAreaGrow);
		return true;
	}
	if(m_GrowMenuPress)
		return true;
	if(m_State != EState::ONLINE || Ui()->IsPopupHovered() || !IsCollabMapOpen() || m_pCollabMap->m_pGameGroup == nullptr)
		return false;
	// TexStudio: the area under the mouse (the smallest): whose it is, its size and what may be done there (shown in
	// the status bar instead of the tool's hint, see CEditor::RenderTooltip)
	m_aAreaHint[0] = '\0';
	const float OffX = m_pCollabMap->m_pGameGroup->m_OffsetX, OffY = m_pCollabMap->m_pGameGroup->m_OffsetY;
	if(g_Config.m_EdCocreateShowAreas)
	{
		const int Tx = (int)std::floor((MouseWorld.x - OffX) / 32.0f), Ty = (int)std::floor((MouseWorld.y - OffY) / 32.0f);
		const SEditArea *pHover = nullptr;
		for(const SEditArea &Zone : m_vAllZones)
			if(Zone.Contains(Tx, Ty) && (pHover == nullptr || (long long)(Zone.m_X1 - Zone.m_X0 + 1) * (Zone.m_Y1 - Zone.m_Y0 + 1) < (long long)(pHover->m_X1 - pHover->m_X0 + 1) * (pHover->m_Y1 - pHover->m_Y0 + 1)))
				pHover = &Zone;
		if(pHover != nullptr)
		{
			const SPeer *pOwn = FindPeer(m_OwnId);
			const int W = pHover->m_X1 - pHover->m_X0 + 1, H = pHover->m_Y1 - pHover->m_Y0 + 1;
			char aWhat[128];
			if(pHover->m_Group == EVERYONE_NAME)
				str_format(aWhat, sizeof(aWhat), "Area for everyone: everybody may build here (%s)", m_Zone.m_EveryoneAll ? "all tile layers" : "game layers");
			else if(pOwn != nullptr && pHover->m_Group == pOwn->m_Name)
				str_copy(aWhat, "Your zone: you may build here");
			else
			{
				const bool Here = std::any_of(m_vPeers.begin(), m_vPeers.end(), [&](const SPeer &Peer) { return Peer.m_Name == pHover->m_Group; });
				str_format(aWhat, sizeof(aWhat), "Zone of %s%s: only they (and the host / admins) may build here", pHover->m_Group.c_str(), Here ? "" : " (away)");
			}
			str_format(m_aAreaHint, sizeof(m_aAreaHint), "%s. %d x %d tiles at %d,%d.%s", aWhat, W, H, pHover->m_X0, pHover->m_Y0, (m_OwnFlags & PERM_ADMIN) ? " Drag an edge or corner to resize it." : "");
		}
	}
	if(!(m_OwnFlags & PERM_ADMIN))
		return false;
	for(const SAreaDeleteButton &Button : m_vAreaDeleteButtons)
	{
		if(!Ui()->MouseInside(&Button.m_Rect))
			continue;
		if(Button.m_Kind == 2 || Button.m_Kind == 3)
		{
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), Button.m_Kind == 2 ? "%s uses many tele numbers. Fine: no warning until they use more." : "Delete every tele tile in the zone of %s (click twice).", Button.m_Person.c_str());
			if(Ui()->MouseButtonClicked(0))
			{
				if(Button.m_Kind == 2)
					m_TeleOk[Button.m_Person] = m_TeleCounts[Button.m_Person];
				else if(Button.m_Person == m_DeleteAreaPerson && m_DeleteArea.m_X0 == -1 && Client()->GlobalTime() - m_DeleteAreaClick < 3.0f)
				{
					DeleteZoneTeles(Button.m_Person);
					m_DeleteAreaClick = -100.0f;
				}
				else
				{
					m_DeleteAreaPerson = Button.m_Person;
					m_DeleteArea = {"", -1, -1, -1, -1};
					m_DeleteAreaClick = Client()->GlobalTime();
					SetNotice("Click again to delete all his teles.");
				}
			}
			return true;
		}
		if(Button.m_Kind == 4)
		{
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Move %s: hold and drag. Blocks inside move too: %s (right click).", Button.m_Person.c_str(), g_Config.m_EdCocreateMoveContents ? "ON" : "OFF");
			if(Ui()->MouseButtonClicked(1))
			{
				g_Config.m_EdCocreateMoveContents ^= 1;
				SetNotice(g_Config.m_EdCocreateMoveContents ? "Moving an area moves everything inside too (tiles of all layers, quads, sounds)." : "Moving an area moves only the area, the blocks stay.");
			}
			else if(Ui()->MouseButtonClicked(0))
			{
				m_MovingArea = true;
				m_MoveAreaPerson = Button.m_Person;
				m_MoveArea = Button.m_Area;
				m_MoveStartWorld = MouseWorld;
				m_MoveDelta = ivec2(0, 0);
			}
			return true;
		}
		if(Button.m_Kind == 1)
		{
			str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Grow or shrink the zone of %s (left, right, up, down, by a number of tiles).", Button.m_Person.c_str());
			// opens when the button is let go (opened on the press, the release closed it again)
			if(Ui()->MouseButtonClicked(0))
			{
				m_GrowMenuPerson = Button.m_Person;
				m_GrowMenuRect = Button.m_Rect;
				m_GrowMenuPress = true;
			}
			return true;
		}
		str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Delete this area of %s (%d,%d - %d,%d). Click twice. Their blocks stay.", Button.m_Person.c_str(), Button.m_Area.m_X0, Button.m_Area.m_Y0, Button.m_Area.m_X1, Button.m_Area.m_Y1);
		if(Ui()->MouseButtonClicked(0))
		{
			const bool Same = Button.m_Person == m_DeleteAreaPerson && Button.m_Area.m_X0 == m_DeleteArea.m_X0 && Button.m_Area.m_Y0 == m_DeleteArea.m_Y0 && Button.m_Area.m_X1 == m_DeleteArea.m_X1 && Button.m_Area.m_Y1 == m_DeleteArea.m_Y1;
			if(Same && Client()->GlobalTime() - m_DeleteAreaClick < 3.0f)
			{
				CEditorPacker Packer;
				Packer.AddStr(Button.m_Person.c_str());
				Packer.AddU32(Button.m_Area.m_X0);
				Packer.AddU32(Button.m_Area.m_Y0);
				Packer.AddU32(Button.m_Area.m_X1);
				Packer.AddU32(Button.m_Area.m_Y1);
				QueueFrame(MakeFrame(C_DELETE_AREA, Packer));
				m_DeleteAreaClick = -100.0f;
			}
			else
			{
				m_DeleteAreaPerson = Button.m_Person;
				m_DeleteArea = Button.m_Area;
				m_DeleteAreaClick = Client()->GlobalTime();
			}
		}
		return true;
	}
	// TexStudio: an edge or corner of an area under the mouse (hosts and admins): pressing starts resizing it
	if(g_Config.m_EdCocreateShowAreas && m_AreaPixel > 0.0f)
	{
		const float Tol = 7.0f * m_AreaPixel;
		for(const SEditArea &Zone : m_vAllZones)
		{
			const float X0 = Zone.m_X0 * 32.0f + OffX, Y0 = Zone.m_Y0 * 32.0f + OffY;
			const float X1 = (Zone.m_X1 + 1) * 32.0f + OffX, Y1 = (Zone.m_Y1 + 1) * 32.0f + OffY;
			if(MouseWorld.x < X0 - Tol || MouseWorld.x > X1 + Tol || MouseWorld.y < Y0 - Tol || MouseWorld.y > Y1 + Tol)
				continue;
			int Edges = 0;
			if(std::abs(MouseWorld.x - X0) < Tol)
				Edges |= 1;
			else if(std::abs(MouseWorld.x - X1) < Tol)
				Edges |= 2;
			if(std::abs(MouseWorld.y - Y0) < Tol)
				Edges |= 4;
			else if(std::abs(MouseWorld.y - Y1) < Tol)
				Edges |= 8;
			if(Edges == 0)
				continue;
			static const char *const s_apSide[16] = {"", "left edge", "right edge", "", "top edge", "top left corner", "top right corner", "", "bottom edge", "bottom left corner", "bottom right corner", "", "", "", "", ""};
			str_format(m_aAreaHint, sizeof(m_aAreaHint), "Drag the %s to resize the area of %s (Shift snaps). Blocks stay where they are.", s_apSide[Edges], Zone.m_Group.c_str());
			if(Ui()->MouseButtonClicked(0) && !Input()->ModifierIsPressed())
			{
				m_ResizingArea = true;
				m_ResizeEdges = Edges;
				m_ResizePerson = Zone.m_Group;
				m_ResizeArea = Zone;
				m_ResizeNew = Zone;
				return true;
			}
			return false;
		}
	}
	return false;
}

void CEditorCollab::RenderCursors()
{
	const bool SpaceHeld = CLineInput::GetActiveInput() == nullptr && !Editor()->FontTyper()->IsActive() && Input()->KeyIsPressed(KEY_SPACE);
	if(Editor()->m_ShowPicker || SpaceHeld)
		return;
	Ui()->MapScreen();

	if(m_State == EState::ONLINE && Map() == m_pCollabMap && m_pCollabMap->m_pGameGroup)
	{
		RenderAreas();
		const CScreenRect GroupRect = m_pCollabMap->m_pGameGroup->Mapping();
		const float WorldWidth = GroupRect.Width();
		const float WorldHeight = GroupRect.Height();
		CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
		const float Blend = std::min(Client()->RenderFrameTime() * 20.0f, 1.0f);
		RenderGameGhosts(pGameClient, GroupRect);
		RenderTeleSpots(GroupRect);

		for(const SPeer &Peer : m_vPeers)
		{
			if(Peer.m_Id == m_OwnId || !m_aCursors[Peer.m_Id].m_Active)
				continue;
			SRemoteCursor &Cursor = m_aCursors[Peer.m_Id];
			Cursor.m_Position += (Cursor.m_Target - Cursor.m_Position) * Blend;
			const vec2 Pos = vec2(
				(Cursor.m_Position.x - GroupRect.m_TopLeft.x) / WorldWidth * Ui()->Screen()->w,
				(Cursor.m_Position.y - GroupRect.m_TopLeft.y) / WorldHeight * Ui()->Screen()->h);
			if(Pos.x < -60.0f || Pos.y < -60.0f || Pos.x > Ui()->Screen()->w + 60.0f || Pos.y > Ui()->Screen()->h + 60.0f)
				continue;

			constexpr float CursorSize = 16.0f;
			const ColorRGBA Color = CURSOR_COLORS[Peer.m_Id % std::size(CURSOR_COLORS)];
			const bool Resize = Cursor.m_Type == CEditor::CURSOR_RESIZE_H || Cursor.m_Type == CEditor::CURSOR_RESIZE_V;
			const float CursorOffset = Resize ? -CursorSize / 2.0f : 0.0f;
			Graphics()->WrapClamp();
			Graphics()->TextureSet(Editor()->m_aCursorTextures[Cursor.m_Type]);
			Graphics()->QuadsBegin();
			if(Cursor.m_Type == CEditor::CURSOR_RESIZE_V)
				Graphics()->QuadsSetRotation(pi / 2.0f);
			Graphics()->SetColor(Color);
			IGraphics::CQuadItem QuadItem(Pos.x + CursorOffset, Pos.y + CursorOffset, CursorSize, CursorSize);
			Graphics()->QuadsDrawTL(&QuadItem, 1);
			Graphics()->QuadsEnd();
			Graphics()->WrapNormal();

			CTeeRenderInfo TeeInfo;
			TeeInfo.Apply(pGameClient->m_Skins.Find(Peer.m_Skin.c_str()));
			TeeInfo.ApplyColors(Peer.m_CustomColors, Peer.m_ColorBody, Peer.m_ColorFeet);
			TeeInfo.m_Size = 20.0f;
			const vec2 TeePos = Pos + vec2(22.0f, 20.0f);
			pGameClient->RenderTools()->RenderTee(CAnimState::GetIdle(), &TeeInfo, Cursor.m_Away ? EMOTE_BLINK : EMOTE_NORMAL, vec2(1.0f, 0.0f), TeePos);
			if(Cursor.m_Away)
			{
				// TexStudio: away (playing, other window, or idle for a minute): zzz like over afk players in the game
				Graphics()->TextureSet(pGameClient->m_EmoticonsSkin.m_aSpriteEmoticons[EMOTICON_ZZZ]);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
				IGraphics::CQuadItem Zzz(TeePos.x + 2.0f, TeePos.y - 30.0f, 20.0f, 20.0f);
				Graphics()->QuadsDrawTL(&Zzz, 1);
				Graphics()->QuadsEnd();
			}

			constexpr float FontSize = 9.0f;
			CUIRect NameRect;
			NameRect.x = TeePos.x + 11.0f;
			NameRect.y = TeePos.y - 7.0f;
			NameRect.w = TextRender()->TextWidth(FontSize, Peer.m_Name.c_str()) + 6.0f;
			NameRect.h = 13.0f;
			NameRect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.6f), IGraphics::CORNER_ALL, 3.0f);
			TextRender()->TextColor(Color);
			Ui()->DoLabel(&NameRect, Peer.m_Name.c_str(), FontSize, TEXTALIGN_MC);
			TextRender()->TextColor(TextRender()->DefaultTextColor());
		}
	}
}

// TexStudio: the players of the game server as see-through tees on the editor map, so you see where they stand. A spot
// changes only when the tee stands on the floor (no jumping around while they fly); gone when the tee is gone.
void CEditorCollab::RenderGameGhosts(CGameClient *pGameClient, const CScreenRect &GroupRect)
{
	vec2 *s_aGhostPos = m_aGhostPos;
	bool *s_aGhostKnown = m_aGhostKnown;
	if(!OnOurGameServer())
	{
		std::fill(std::begin(m_aGhostKnown), std::end(m_aGhostKnown), false);
		return;
	}
	const int Own = pGameClient->m_Snap.m_LocalClientId;
	const float Scale = Ui()->Screen()->w / GroupRect.Width();
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const auto &Character = pGameClient->m_Snap.m_aCharacters[i];
		if(!Character.m_Active || !pGameClient->m_aClients[i].m_Active)
		{
			s_aGhostKnown[i] = false;
			continue;
		}
		const vec2 Now(Character.m_Cur.m_X, Character.m_Cur.m_Y);
		const bool Grounded = pGameClient->Collision()->CheckPoint(Now.x + 14.0f, Now.y + 19.0f) || pGameClient->Collision()->CheckPoint(Now.x - 14.0f, Now.y + 19.0f);
		if((Grounded || !s_aGhostKnown[i]) && !(i == Own && m_DraggingGhost))
		{
			s_aGhostPos[i] = Now;
			s_aGhostKnown[i] = true;
		}
		const vec2 World = i == Own && m_DraggingGhost ? m_GhostDragPos : s_aGhostPos[i];
		const vec2 Pos((World.x - GroupRect.m_TopLeft.x) * Scale, (World.y - GroupRect.m_TopLeft.y) * Scale);
		const float Size = std::max(64.0f * Scale, 12.0f);
		if(Pos.x < -Size || Pos.y < -Size || Pos.x > Ui()->Screen()->w + Size || Pos.y > Ui()->Screen()->h + Size)
			continue;
		CTeeRenderInfo TeeInfo = pGameClient->m_aClients[i].m_RenderInfo;
		TeeInfo.m_Size = Size;
		// your own tee: a ring while the mouse is on it or it is being dragged
		if(i == Own && (m_GhostHovered || m_DraggingGhost))
		{
			Graphics()->TextureClear();
			Graphics()->QuadsBegin();
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, m_DraggingGhost ? 0.5f : 0.3f);
			Graphics()->DrawCircle(Pos.x, Pos.y, Size * 0.62f, 24);
			Graphics()->QuadsEnd();
		}
		pGameClient->RenderTools()->RenderTee(CAnimState::GetIdle(), &TeeInfo, EMOTE_NORMAL, vec2(1.0f, 0.0f), Pos, m_DraggingGhost && i == Own ? 0.8f : 0.5f);
		constexpr float FontSize = 9.0f;
		const char *pName = pGameClient->m_aClients[i].m_aName;
		CUIRect NameRect;
		NameRect.w = TextRender()->TextWidth(FontSize, pName) + 6.0f;
		NameRect.h = 12.0f;
		NameRect.x = Pos.x - NameRect.w / 2.0f;
		NameRect.y = Pos.y - Size * 0.5f - 14.0f;
		NameRect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.4f), IGraphics::CORNER_ALL, 3.0f);
		Ui()->DoLabel(&NameRect, pName, FontSize, TEXTALIGN_MC);
	}
}

void CEditorCollab::RenderOverlay()
{
	const float Time = Client()->GlobalTime();
	Ui()->MapScreen();

	if(Time - m_NoticeTime < NOTICE_DURATION)
	{
		constexpr float FontSize = 10.0f;
		const float Width = TextRender()->TextWidth(FontSize, m_aNotice) + 16.0f;
		CUIRect Rect;
		Rect.w = Width;
		Rect.h = 18.0f;
		Rect.x = (Ui()->Screen()->w - Width) / 2.0f;
		Rect.y = 56.0f;
		Rect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.75f), IGraphics::CORNER_ALL, 4.0f);
		Ui()->DoLabel(&Rect, m_aNotice, FontSize, TEXTALIGN_MC);
	}
}

// TexStudio: what Ctrl+right click finds on the map (ed_layer_pick), chosen with the button left of Co-create
static const char *const s_apLayerPickNames[] = {"Tile layers", "Quads", "Tile layers and quads", "Tile layers, front first", "Quads, front first"};
static const char *const s_apLayerPickTips[] = {
	"Ctrl+right click selects the tile layer with a tile under the mouse (again: the next one).",
	"Ctrl+right click selects the quad under the mouse and its layer (again: the next one).",
	"Ctrl+right click selects tile layers and quads under the mouse (again: the next one).",
	"Ctrl+right click selects the tile layer drawn on top under the mouse, again the one under it, and so on.",
	"Ctrl+right click selects the quad drawn on top under the mouse, again the one under it, and so on."};

static CUi::EPopupMenuFunctionResult PopupLayerPick(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUIRect Row;
	View.HSplitTop(14.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Ctrl+right click finds", 10.0f, TEXTALIGN_MC);
	static int s_aIds[std::size(s_apLayerPickNames)] = {};
	for(int i = 0; i < (int)std::size(s_apLayerPickNames); i++)
	{
		View.HSplitTop(2.0f, nullptr, &View);
		View.HSplitTop(16.0f, &Row, &View);
		if(pEditor->DoButton_Editor(&s_aIds[i], s_apLayerPickNames[i], g_Config.m_EdLayerPick == i, &Row, BUTTONFLAG_LEFT, s_apLayerPickTips[i]))
		{
			g_Config.m_EdLayerPick = i;
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

// TexStudio: teleport spots. Each person keeps their own spot per zone in editor/tele_spots.txt (this PC only):
// "server<TAB>zone<TAB>x y" (world units). A zone without one uses a free place standing on a block.
static const char *TELE_SPOTS_FILE = "editor/tele_spots.txt";

std::string CEditorCollab::TeleSpotKey(const std::string &Zone) const
{
	return std::string(m_aServerName) + "\t" + Zone;
}

void CEditorCollab::LoadTeleSpots()
{
	if(m_TeleSpotsLoaded)
		return;
	m_TeleSpotsLoaded = true;
	char *pText = Storage()->ReadFileStr(TELE_SPOTS_FILE, IStorage::TYPE_SAVE);
	if(!pText)
		return;
	const char *pLine = pText;
	while(*pLine)
	{
		const char *pEnd = str_find(pLine, "\n");
		std::string Line = pEnd ? std::string(pLine, pEnd - pLine) : std::string(pLine);
		pLine = pEnd ? pEnd + 1 : pLine + str_length(pLine);
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		const size_t Tab1 = Line.find('\t');
		const size_t Tab2 = Tab1 == std::string::npos ? std::string::npos : Line.find('\t', Tab1 + 1);
		if(Tab2 == std::string::npos)
			continue;
		float X, Y;
		if(sscanf(Line.c_str() + Tab2 + 1, "%f %f", &X, &Y) == 2)
			m_TeleSpots[Line.substr(0, Tab2)] = vec2(X, Y);
	}
	free(pText);
}

void CEditorCollab::SaveTeleSpots()
{
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(TELE_SPOTS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	for(const auto &[Key, Pos] : m_TeleSpots)
	{
		char aLine[64];
		str_format(aLine, sizeof(aLine), "\t%.2f %.2f\n", Pos.x, Pos.y);
		io_write(File, Key.c_str(), Key.size());
		io_write(File, aLine, str_length(aLine));
	}
	io_close(File);
}

// the box of all areas of this zone (person) on the map
bool CEditorCollab::ZoneBox(const std::string &Zone, SEditArea &Box) const
{
	bool Found = false;
	for(const SEditArea &Area : m_vAllZones)
	{
		if(Area.m_Group != Zone)
			continue;
		if(!Found)
			Box = Area;
		Box.m_X0 = std::min(Box.m_X0, Area.m_X0);
		Box.m_Y0 = std::min(Box.m_Y0, Area.m_Y0);
		Box.m_X1 = std::max(Box.m_X1, Area.m_X1);
		Box.m_Y1 = std::max(Box.m_Y1, Area.m_Y1);
		Found = true;
	}
	return Found;
}

// your own spot of the zone, else the free place standing on a block (hook, unhook or hookthrough) nearest the
// zone's middle (2 empty tiles: the tee's tile and the one above), else the middle
vec2 CEditorCollab::ZoneTeleSpot(const std::string &Zone, bool *pOwn)
{
	LoadTeleSpots();
	auto It = m_TeleSpots.find(TeleSpotKey(Zone));
	if(pOwn)
		*pOwn = It != m_TeleSpots.end();
	if(It != m_TeleSpots.end())
		return It->second;
	SEditArea Box;
	if(!ZoneBox(Zone, Box))
		return vec2(0.0f, 0.0f);
	const vec2 Middle((Box.m_X0 + Box.m_X1 + 1) * 16.0f, (Box.m_Y0 + Box.m_Y1 + 1) * 16.0f);
	if(!IsCollabMapOpen() || !m_pCollabMap->m_pGameLayer)
		return Middle;
	const CLayerTiles *pGame = m_pCollabMap->m_pGameLayer.get();
	const CLayerTiles *pFront = m_pCollabMap->m_pFrontLayer.get();
	const auto &&Index = [](const CLayerTiles *pLayer, int x, int y) -> int {
		if(!pLayer || x < 0 || y < 0 || x >= pLayer->m_Width || y >= pLayer->m_Height)
			return -1;
		return pLayer->m_pTiles[y * pLayer->m_Width + x].m_Index;
	};
	const auto &&Solid = [&](int x, int y) {
		const int G = Index(pGame, x, y);
		return G == TILE_SOLID || G == TILE_NOHOOK || Index(pFront, x, y) == TILE_THROUGH_ALL;
	};
	const auto &&Free = [&](int x, int y) {
		return Index(pGame, x, y) == 0 && Index(pFront, x, y) <= 0;
	};
	const int X0 = std::max(Box.m_X0, 0), Y0 = std::max(Box.m_Y0, 1);
	const int X1 = std::min(Box.m_X1, pGame->m_Width - 1), Y1 = std::min(Box.m_Y1, pGame->m_Height - 2);
	float Best = -1.0f;
	vec2 Spot = Middle;
	for(int y = Y0; y <= Y1; y++)
		for(int x = X0; x <= X1; x++)
		{
			if(!Solid(x, y + 1) || !Free(x, y) || !Free(x, y - 1))
				continue;
			const vec2 Pos((x + 0.5f) * 32.0f, (y + 0.5f) * 32.0f);
			const float Dist = distance(Pos, Middle);
			if(Best < 0.0f || Dist < Best)
			{
				Best = Dist;
				Spot = Pos;
			}
		}
	return Spot;
}

void CEditorCollab::GlideToWorld(vec2 World)
{
	if(!IsCollabMapOpen())
		return;
	m_GlideFrom = m_pCollabMap->m_MapViewState.m_WorldOffset;
	m_GlideTo = World;
	m_GlideStart = Client()->GlobalTime();
	m_Gliding = true;
}

// moves your tee (/tpxy, or /tp NAME next to a player) and/or the editor view, as the Teleport switch says
void CEditorCollab::TeleportTo(vec2 World, const char *pPlayerName)
{
	const int Mode = g_Config.m_EdTeleportMode;
	if(Mode != 1)
		GlideToWorld(World);
	if(Mode == 2)
		return;
	if(!OnOurGameServer())
	{
		SetNotice(Mode == 1 ? "Your tee isn't on this co-create's game server." : "Only the view moved: your tee isn't on this co-create's game server.");
		return;
	}
	CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
	char aCommand[128];
	if(pPlayerName)
		str_format(aCommand, sizeof(aCommand), "/tp %s", pPlayerName);
	else
		str_format(aCommand, sizeof(aCommand), "/tpxy %.2f %.2f", World.x / 32.0f, World.y / 32.0f);
	pGameClient->m_Chat.SendChat(0, aCommand);
}

// after a right click on a zone in the Teleport list: the next left click on the map is your spot for that zone
bool CEditorCollab::DoTeleSpotInput(vec2 MouseWorld)
{
	if(m_SettingSpotFor.empty())
		return false;
	if(!IsCollabMapOpen() || m_State != EState::ONLINE)
	{
		m_SettingSpotFor.clear();
		return false;
	}
	str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Left click: your teleport spot for zone \"%s\" (%.1f, %.1f). Right click / Esc: cancel.", m_SettingSpotFor.c_str(), MouseWorld.x / 32.0f, MouseWorld.y / 32.0f);
	if(Input()->KeyPress(KEY_MOUSE_2) || Input()->KeyPress(KEY_ESCAPE))
	{
		m_SettingSpotFor.clear();
		return true;
	}
	if(Input()->KeyPress(KEY_MOUSE_1) && !Ui()->IsPopupHovered())
	{
		LoadTeleSpots();
		m_TeleSpots[TeleSpotKey(m_SettingSpotFor)] = MouseWorld;
		SaveTeleSpots();
		char aText[160];
		str_format(aText, sizeof(aText), "Your teleport spot for \"%s\" is set.", m_SettingSpotFor.c_str());
		SetNotice(aText);
		m_SettingSpotFor.clear();
	}
	return true;
}

// your own spots of this server's zones as small flags (and the mouse while setting one)
void CEditorCollab::RenderTeleSpots(const CScreenRect &GroupRect)
{
	LoadTeleSpots();
	const float Scale = Ui()->Screen()->w / GroupRect.Width();
	const std::string Prefix = std::string(m_aServerName) + "\t";
	const auto &&Draw = [&](vec2 World, const char *pName, float Alpha) {
		const vec2 Pos((World.x - GroupRect.m_TopLeft.x) * Scale, (World.y - GroupRect.m_TopLeft.y) * Scale);
		if(Pos.x < -100.0f || Pos.y < -100.0f || Pos.x > Ui()->Screen()->w + 100.0f || Pos.y > Ui()->Screen()->h + 100.0f)
			return;
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		Graphics()->SetColor(0.3f, 0.9f, 1.0f, Alpha);
		Graphics()->DrawCircle(Pos.x, Pos.y, 4.0f, 12);
		IGraphics::CQuadItem Pole(Pos.x - 0.5f, Pos.y - 16.0f, 1.0f, 16.0f);
		Graphics()->QuadsDrawTL(&Pole, 1);
		IGraphics::CQuadItem Flag(Pos.x + 0.5f, Pos.y - 16.0f, 8.0f, 5.0f);
		Graphics()->QuadsDrawTL(&Flag, 1);
		Graphics()->QuadsEnd();
		CUIRect Label;
		Label.x = Pos.x + 10.0f;
		Label.y = Pos.y - 18.0f;
		Label.w = TextRender()->TextWidth(8.0f, pName) + 4.0f;
		Label.h = 10.0f;
		Label.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.4f * Alpha), IGraphics::CORNER_ALL, 2.0f);
		Ui()->DoLabel(&Label, pName, 8.0f, TEXTALIGN_MC);
	};
	for(const auto &[Key, World] : m_TeleSpots)
		if(str_startswith(Key.c_str(), Prefix.c_str()))
			Draw(World, Key.c_str() + Prefix.size(), 0.9f);
}

// TexStudio: the teleport list: a switch for what moves (tee + view / tee / view), players on the game server
// (/tp name) and the zones (your own spot, else a place standing on a block). Right click a zone = set your spot.
CUi::EPopupMenuFunctionResult CEditorCollab::PopupTeleport(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CGameClient *pGameClient = (CGameClient *)pThis->Editor()->Kernel()->RequestInterface<IGameClient>();
	const bool InGame = pThis->OnOurGameServer();
	CUIRect Row;
	const auto &&Label = [&](const char *pText) {
		View.HSplitTop(14.0f, &Row, &View);
		pThis->Ui()->DoLabel(&Row, pText, 9.0f, TEXTALIGN_ML);
	};
	static const char *s_apModes[] = {"Moves: your tee + editor view", "Moves: only your tee", "Moves: only the editor view"};
	static int s_ModeButton = 0;
	View.HSplitTop(16.0f, &Row, &View);
	View.HSplitTop(4.0f, nullptr, &View);
	const int ModeClick = pThis->Editor()->DoButton_Editor(&s_ModeButton, s_apModes[std::clamp(g_Config.m_EdTeleportMode, 0, 2)], 0, &Row, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "What a teleport moves. Click: next choice (right click: back). Moving the tee needs practice commands on.");
	if(ModeClick == 1)
		g_Config.m_EdTeleportMode = (g_Config.m_EdTeleportMode + 1) % 3;
	else if(ModeClick == 2)
		g_Config.m_EdTeleportMode = (g_Config.m_EdTeleportMode + 2) % 3;

	static int s_aPlayerIds[MAX_CLIENTS] = {};
	Label("Teleport next to a player:");
	int Shown = 0;
	for(int i = 0; InGame && i < MAX_CLIENTS; i++)
	{
		if(!pGameClient->m_aClients[i].m_Active || i == pGameClient->m_Snap.m_LocalClientId || !pGameClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		View.HSplitTop(15.0f, &Row, &View);
		View.HSplitTop(1.0f, nullptr, &View);
		if(pThis->Editor()->DoButton_Editor(&s_aPlayerIds[i], pGameClient->m_aClients[i].m_aName, 0, &Row, BUTTONFLAG_LEFT, "Teleport next to this player."))
		{
			const auto &Character = pGameClient->m_Snap.m_aCharacters[i];
			pThis->TeleportTo(vec2(Character.m_Cur.m_X, Character.m_Cur.m_Y), pGameClient->m_aClients[i].m_aName);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Shown++;
	}
	if(!InGame)
		Label("  (play on this co-create's game server)");
	else if(Shown == 0)
		Label("  (nobody else is playing)");
	View.HSplitTop(4.0f, nullptr, &View);
	Label("Teleport into a zone (right click: set your spot):");
	static std::vector<int> s_vZoneIds(256), s_vResetIds(256);
	std::vector<std::string> vNames;
	for(const SEditArea &Zone : pThis->m_vAllZones)
		if(std::find(vNames.begin(), vNames.end(), Zone.m_Group) == vNames.end())
			vNames.push_back(Zone.m_Group);
	for(size_t z = 0; z < vNames.size() && z < s_vZoneIds.size(); z++)
	{
		View.HSplitTop(15.0f, &Row, &View);
		View.HSplitTop(1.0f, nullptr, &View);
		bool Own = false;
		const vec2 Spot = pThis->ZoneTeleSpot(vNames[z], &Own);
		CUIRect Reset;
		if(Own)
		{
			Row.VSplitRight(15.0f, &Row, &Reset);
			Row.VSplitRight(1.0f, &Row, nullptr);
			if(pThis->Editor()->DoButton_Editor(&s_vResetIds[z], "x", 0, &Reset, BUTTONFLAG_LEFT, "Forget your spot: this zone teleports to its default place again."))
			{
				pThis->m_TeleSpots.erase(pThis->TeleSpotKey(vNames[z]));
				pThis->SaveTeleSpots();
			}
		}
		char aText[128];
		str_format(aText, sizeof(aText), "%s%s", vNames[z].c_str(), Own ? " (your spot)" : "");
		const int Click = pThis->Editor()->DoButton_Editor(&s_vZoneIds[z], aText, 0, &Row, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, Own ? "Click: teleport to your spot in this zone. Right click: set a new spot on the map." : "Click: teleport into this zone (a place standing on a block). Right click: set your own spot on the map.");
		if(Click == 1)
		{
			pThis->TeleportTo(Spot, nullptr);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(Click == 2)
		{
			pThis->m_SettingSpotFor = vNames[z];
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	if(vNames.empty())
		Label("  (no zones on this map)");
	View.HSplitTop(4.0f, nullptr, &View);
	Label("To a spot: drag your own tee in the editor.");
	return CUi::POPUP_KEEP_OPEN;
}

void CEditorCollab::DoToolbarButtons(CUIRect Rect)
{
	CUIRect PickButton;
	Rect.VSplitLeft(19.0f, &PickButton, &Rect);
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	static int s_PickButton = 0;
	static SPopupMenuId s_PopupPickId;
	char aPickTip[160];
	str_format(aPickTip, sizeof(aPickTip), "What Ctrl+right click finds on the map: %s. Click to choose.", s_apLayerPickNames[std::clamp(g_Config.m_EdLayerPick, 0, 4)]);
	if(Editor()->DoButton_FontIcon(&s_PickButton, FontIcon::EYE_DROPPER, g_Config.m_EdLayerPick != 0, &PickButton, BUTTONFLAG_LEFT, aPickTip, IGraphics::CORNER_ALL))
		Ui()->DoPopupMenu(&s_PopupPickId, PickButton.x, PickButton.y + PickButton.h + 2.0f, 170.0f, 14.0f + std::size(s_apLayerPickNames) * 18.0f + 6.0f, Editor(), PopupLayerPick);

	CUIRect ServersButton, PlayersButton, AutoconnectButton;
	Rect.VSplitLeft(40.0f, &ServersButton, &Rect); // TexStudio: small "Create" button (was wide "Co-create")
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	Rect.VSplitLeft(44.0f, &PlayersButton, &Rect); // TexStudio: small "Players" button
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	CUIRect AreasButton, ZoneButton, OneZoneButton;
	Rect.VSplitLeft(19.0f, &AreasButton, &Rect);
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	Rect.VSplitLeft(19.0f, &ZoneButton, &Rect);
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	Rect.VSplitLeft(19.0f, &OneZoneButton, &Rect);
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	CUIRect TeleportButton;
	Rect.VSplitLeft(19.0f, &TeleportButton, &Rect);
	Rect.VSplitLeft(2.0f, nullptr, &Rect);
	Rect.VSplitLeft(19.0f, &AutoconnectButton, &Rect);

	// TexStudio: the small button text is always only "Create" (never the server
	// name, and no line in the button). Online it is red, while connecting or
	// creating it pulses grey; the server name, address, map and who saved
	// last are in the tooltip only.
	const char *pLabel = "Create";
	char aTip[384];
	if(m_State == EState::ONLINE)
	{
		str_format(aTip, sizeof(aTip), "Co-create: %s (%s) - %s, %d player(s)%s%s. Click for co-create servers.",
			m_aServerName[0] != '\0' ? m_aServerName : "server", m_aConnectedAddress,
			m_aServerMapName[0] != '\0' ? m_aServerMapName : "map", (int)m_vPeers.size(),
			m_aLastSaved[0] != '\0' ? "  |  " : "", m_aLastSaved);
	}
	else if(m_State == EState::OFFLINE)
	{
		str_copy(aTip, "Co-create: edit a map together with other mappers: join a co-create server or create your own.");
	}
	else if(m_pHostAdoptMap != nullptr)
	{
		str_copy(aTip, "Creating your co-create server in the background - you can keep editing.");
	}
	else
	{
		str_format(aTip, sizeof(aTip), "Co-create: connecting to %s...", m_aConnectingAddress[0] != '\0' ? m_aConnectingAddress : "server");
	}
	// TexStudio: video help on: the button lights up and opens the co-create video
	if(Editor()->VideoHelpHasLink("cocreate"))
	{
		if(Editor()->DoButton_Editor(&m_ServersButtonId, pLabel, 1, &ServersButton, BUTTONFLAG_LEFT, "Click to see the video about co-create."))
			Editor()->OpenVideoHelp("cocreate");
		const float Pulse = 0.3f + 0.15f * std::sin((float)Client()->GlobalTime() * 4.0f);
		ServersButton.Draw(ColorRGBA(1.0f, 0.85f, 0.2f, Pulse), IGraphics::CORNER_ALL, 3.0f);
	}
	else if(Editor()->DoButton_Editor(&m_ServersButtonId, pLabel, m_State == EState::ONLINE ? 1 : 0, &ServersButton, BUTTONFLAG_LEFT, aTip))
	{
		m_LastDiscoveryTime = -100.0f;
		Ui()->DoPopupMenu(&m_PopupServersId, ServersButton.x, ServersButton.y + ServersButton.h + 2.0f, 360.0f, 430.0f, this, PopupServers);
	}
	if(m_State != EState::OFFLINE && m_State != EState::ONLINE)
	{
		// connecting/creating: the whole small button pulses grey (no line);
		// online it is simply red (Checked above), offline plain
		const float Alpha = 0.18f + 0.14f * std::sin((float)Client()->GlobalTime() * 4.0f);
		ServersButton.Draw(ColorRGBA(0.75f, 0.75f, 0.75f, Alpha), IGraphics::CORNER_ALL, 3.0f);
	}

	if((Editor()->DoButton_Editor(&m_PlayersButtonId, "Players", m_State == EState::ONLINE ? 0 : -1, &PlayersButton, BUTTONFLAG_LEFT, "Show who is connected to the co-create server and what they are allowed to do.") | std::exchange(m_TestOpenPlayers, false)) && m_State == EState::ONLINE)
	{
		if(m_SelectedPeerId < 0 || FindPeer(m_SelectedPeerId) == nullptr)
			m_SelectedPeerId = m_OwnId;
		Ui()->DoPopupMenu(&m_PopupPlayersId, PlayersButton.x, PlayersButton.y + PlayersButton.h + 2.0f, 540.0f, 520.0f, this, PopupPlayers);
	}

	// TexStudio: a short text under a top bar button while the mouse is on it
	const auto &&HoverText = [&](const void *pId, const CUIRect &Button, const char *pText) {
		if(Editor()->Ui()->HotItem() != pId)
			return;
		const float Width = Editor()->TextRender()->TextWidth(9.0f, pText) + 8.0f;
		CUIRect Box = {Button.x + Button.w / 2.0f - Width / 2.0f, Button.y + Button.h + 2.0f, Width, 13.0f};
		Box.x = std::clamp(Box.x, 2.0f, Editor()->Ui()->Screen()->w - 2.0f - Box.w);
		Box.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.8f), IGraphics::CORNER_ALL, 3.0f);
		Editor()->Ui()->DoLabel(&Box, pText, 9.0f, TEXTALIGN_MC);
	};

	// TexStudio: show or hide the co-create edit areas on the map
	static int s_AreasButton = 0;
	// TexStudio: the eye and autoconnect buttons do something only on a co-create server, else they are greyed out
	const bool Online = m_State == EState::ONLINE;
	if(Editor()->DoButton_FontIcon(&s_AreasButton, g_Config.m_EdCocreateShowAreas ? FontIcon::EYE : FontIcon::EYE_SLASH, !Online ? -1 : g_Config.m_EdCocreateShowAreas ? 1 : 0, &AreasButton, BUTTONFLAG_LEFT, g_Config.m_EdCocreateShowAreas ? "Zones / edit areas are shown on the map (everybody's, as outlines with names). Click to hide them." : "Zones / edit areas are hidden. Click to show them on the map.", IGraphics::CORNER_ALL))
		if(Online)
			g_Config.m_EdCocreateShowAreas ^= 1;
	// TexStudio: go to your zone; right click: start there when joining on/off
	static int s_ZoneButton = 0;
	const int ZoneClick = Editor()->DoButton_FontIcon(&s_ZoneButton, FontIcon::HOUSE, !Online || m_vOwnAreas.empty() ? -1 : 0, &ZoneButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Left click: go to your zone. Right click: start in your zone when you join (on/off).", IGraphics::CORNER_ALL);
	if(ZoneClick == 1 && Online)
		GoToOwnZone();
	else if(ZoneClick == 2)
		g_Config.m_EdCocreateStartInZone ^= 1;
	HoverText(&s_ZoneButton, ZoneButton, g_Config.m_EdCocreateStartInZone ? "Go to my zone (right click: start there when joining: on)" : "Go to my zone (right click: start there when joining: off)");
	// TexStudio: draw only one zone's tiles (smooth on big maps) or everything
	static int s_OneZoneButton = 0;
	if(Editor()->DoButton_FontIcon(&s_OneZoneButton, FontIcon::BORDER_ALL, !Online ? -1 : g_Config.m_EdCocreateDrawOneZone ? 1 : 0, &OneZoneButton, BUTTONFLAG_LEFT, "Lit: only the tiles of your zone are drawn (hosts and admins: the zone the camera is in), so big maps stay smooth. Click to draw the whole map.", IGraphics::CORNER_ALL) && Online)
		g_Config.m_EdCocreateDrawOneZone ^= 1;
	HoverText(&s_OneZoneButton, OneZoneButton, !Online ? "Draw one zone (only on a co-create server)" : g_Config.m_EdCocreateDrawOneZone ? "Drawing one zone only (smooth) - click to draw everything" : "Drawing the whole map - click to draw one zone only (smooth)");
	// TexStudio: teleport your tee in the game: next to a player or into a zone (practice commands must be on)
	static int s_TeleportButton = 0;
	static SPopupMenuId s_PopupTeleportId;
	const bool CanTeleport = Online && IsCollabMapOpen();
	if(Editor()->DoButton_FontIcon(&s_TeleportButton, FontIcon::MAP, CanTeleport ? (m_SettingSpotFor.empty() ? 0 : 1) : -1, &TeleportButton, BUTTONFLAG_LEFT, "Teleport your tee in the game and/or the editor view: next to a player or into a zone. Right click a zone in the list: set your own spot. Moving the tee needs practice commands on.", IGraphics::CORNER_ALL) && CanTeleport)
	{
		std::set<std::string> Names;
		for(const SEditArea &Zone : m_vAllZones)
			Names.insert(Zone.m_Group);
		CGameClient *pGameClient = (CGameClient *)Editor()->Kernel()->RequestInterface<IGameClient>();
		int Players = 1;
		for(int i = 0; OnOurGameServer() && i < MAX_CLIENTS; i++)
			Players += pGameClient->m_aClients[i].m_Active && pGameClient->m_Snap.m_aCharacters[i].m_Active ? 1 : 0;
		const float Height = std::min(20.0f + 14.0f * 4.0f + 8.0f + 16.0f * (Players + std::max<size_t>(Names.size(), 1)) + 10.0f, 600.0f);
		Ui()->DoPopupMenu(&s_PopupTeleportId, TeleportButton.x, TeleportButton.y + TeleportButton.h + 2.0f, 230.0f, Height, this, PopupTeleport);
	}
	HoverText(&s_TeleportButton, TeleportButton, CanTeleport ? "Teleport: to a player or a zone" : "Teleport (only on a co-create server)");
	HoverText(&s_AreasButton, AreasButton, !Online ? "Zones on the map (only on a co-create server)" : g_Config.m_EdCocreateShowAreas ? "Zones shown - click to hide" : "Zones hidden - click to show");

	// TexStudio: the plug is the explicit "connect to the game server" action.
	// Automatic connecting happens only for a co-create server you just created
	// yourself (ed_cocreate_autoconnect); joining an existing server or leaving
	// a game server never connects by itself. Clicking here while offline in the
	// game connects now (with the co-create password, same as the game's).
	if(Editor()->DoButton_FontIcon(&m_AutoconnectButtonId, FontIcon::PLUG, !Online ? -1 : (m_GameAutoConnectAllowed && g_Config.m_EdCocreateAutoconnect) ? EditorButtonChecked::DANGEROUS_ACTION : 0, &AutoconnectButton, BUTTONFLAG_LEFT, "Connect to this co-create server's game server now (the co-create password is used, you don't type it again). By itself the client only connects when you create a new co-create server yourself; joining an existing one or leaving a server never auto-connects. Click again while connected/pending to turn that off (ed_cocreate_autoconnect).", IGraphics::CORNER_ALL) && Online)
	{
		if(!m_GameAutoConnectAllowed || !g_Config.m_EdCocreateAutoconnect)
		{
			g_Config.m_EdCocreateAutoconnect = 1;
			m_GameAutoConnectAllowed = true; // explicit user action
			m_GameConnectTried = false;
			m_GameConnectDeadline = 0.0f;
		}
		else
		{
			g_Config.m_EdCocreateAutoconnect = 0;
			m_GameAutoConnectAllowed = false;
			m_GameConnectDeadline = 0.0f;
		}
	}
	HoverText(&m_AutoconnectButtonId, AutoconnectButton, !Online ? "Game server (only on a co-create server)" : (m_GameAutoConnectAllowed && g_Config.m_EdCocreateAutoconnect) ? "Game server: connecting by itself is on (only for servers you create) - click to turn off" : "Click: connect to the game server now");

	CUIRect DonateButton;
	Rect.VSplitLeft(3.0f, nullptr, &Rect);
	Rect.VSplitLeft(20.0f, &DonateButton, &Rect);
	static int s_DonateButton = 0;
	if(Editor()->DoButton_FontIcon(&s_DonateButton, FontIcon::HEART, 0, &DonateButton, BUTTONFLAG_LEFT, "Support TexStudio: opens the TexStudio Discord and the PayPal donation page.", IGraphics::CORNER_ALL))
	{
		Editor()->Client()->ViewLink("https://discord.gg/NWdZJPN9");
		Editor()->Client()->ViewLink("https://www.paypal.com/paypalme/texnonik");
	}
	HoverText(&s_DonateButton, DonateButton, "Support TexStudio (Discord, donation)");

	CUIRect UpdateButton;
	Rect.VSplitLeft(3.0f, nullptr, &Rect);
	Rect.VSplitLeft(20.0f, &UpdateButton, &Rect);
	static int s_UpdateButton = 0;
	// the tip names the version; while the mouse is on the button the version also shows next to it
	extern const char *TexStudioVersionText(IStorage *pStorage);
	char aUpdateTip[256];
	str_format(aUpdateTip, sizeof(aUpdateTip), "Check for TexStudio updates (also repairs changed or missing program files). This is %s.", TexStudioVersionText(Editor()->Storage()));
	if(Editor()->DoButton_FontIcon(&s_UpdateButton, FontIcon::ARROWS_ROTATE, 0, &UpdateButton, BUTTONFLAG_LEFT, aUpdateTip, IGraphics::CORNER_ALL))
		Editor()->CheckTexStudioUpdate(true);
	if(Editor()->Ui()->HotItem() == &s_UpdateButton)
	{
		const char *pVersion = TexStudioVersionText(Editor()->Storage());
		const float Width = Editor()->TextRender()->TextWidth(9.0f, pVersion) + 8.0f;
		CUIRect Box = {UpdateButton.x + UpdateButton.w / 2.0f - Width / 2.0f, UpdateButton.y + UpdateButton.h + 2.0f, Width, 13.0f};
		if(Box.x + Box.w > Editor()->Ui()->Screen()->w - 2.0f)
			Box.x = Editor()->Ui()->Screen()->w - 2.0f - Box.w;
		Box.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.8f), IGraphics::CORNER_ALL, 3.0f);
		Editor()->Ui()->DoLabel(&Box, pVersion, 9.0f, TEXTALIGN_MC);
	}
	// (the Saved map history button was removed at the user's request: the history is always saved, outside the map)
}

CUi::EPopupMenuFunctionResult CEditorCollab::PopupServers(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CEditor *pEditor = pThis->Editor();
	CUIRect Row, Label;
	constexpr float RowHeight = 14.0f;
	constexpr float Spacing = 3.0f;
	constexpr float LabelWidth = 55.0f;

	View.HSplitTop(RowHeight, &Row, &View);
	{
		// TexStudio: Refresh asks the network, the favorites and the online list again now
		CUIRect RefreshButton;
		Row.VSplitRight(RowHeight + 4.0f, &Row, &RefreshButton);
		static int s_RefreshButton = 0;
		if(pEditor->DoButton_FontIcon(&s_RefreshButton, FontIcon::ARROW_ROTATE_RIGHT, 0, &RefreshButton, BUTTONFLAG_LEFT, "Refresh the list of co-create servers.", IGraphics::CORNER_ALL))
		{
			pThis->m_vpServers.clear();
			pThis->m_vOnlineAddresses.clear();
			pThis->m_vRelayAddresses.clear();
			pThis->m_LastDiscoveryTime = -100.0f;
			pThis->m_LastListRequest = -100.0f;
		}
		Row.VSplitLeft(RowHeight + 4.0f, nullptr, &Row);
	}
	pThis->Ui()->DoLabel(&Row, "Co-create", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(Spacing, nullptr, &View);

	// TexStudio: from the top: search, the list (favorites, then the servers found), "Join by address" (address,
	// password, connect), status, create / stop your server
	CUIRect SearchRow, CreateRow, StatusRow, ConnectRow, PasswordRow, AddressRow, JoinTitle;
	View.HSplitTop(RowHeight, &SearchRow, &View);
	View.HSplitTop(Spacing, nullptr, &View);
	View.HSplitBottom(RowHeight + 2.0f, &View, &CreateRow);
	View.HSplitBottom(Spacing + 2.0f, &View, nullptr);
	View.HSplitBottom(RowHeight, &View, &StatusRow);
	View.HSplitBottom(Spacing, &View, nullptr);
	View.HSplitBottom(RowHeight, &View, &ConnectRow);
	View.HSplitBottom(Spacing, &View, nullptr);
	View.HSplitBottom(RowHeight, &View, &PasswordRow);
	View.HSplitBottom(Spacing, &View, nullptr);
	View.HSplitBottom(RowHeight, &View, &AddressRow);
	View.HSplitBottom(Spacing, &View, nullptr);
	View.HSplitBottom(RowHeight, &View, &JoinTitle);
	View.HSplitBottom(Spacing + 2.0f, &View, nullptr);

	SearchRow.VSplitLeft(LabelWidth, &Label, &SearchRow);
	pThis->Ui()->DoLabel(&Label, "Search", 10.0f, TEXTALIGN_ML);
	pEditor->DoEditBox(&pThis->m_ServerFilterInput, &SearchRow, 10.0f, IGraphics::CORNER_ALL, "Show only servers whose name or address has this text.");
	const char *pFilter = pThis->m_ServerFilterInput.GetString();
	const auto &&Matches = [&](const std::string &Name, const std::string &Address) {
		return pFilter[0] == '\0' || str_utf8_find_nocase(Name.c_str(), pFilter) != nullptr || str_find_nocase(Address.c_str(), pFilter) != nullptr;
	};

	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollbarThickness = 6.0f;
	ScrollParams.m_ScrollbarMargin = 2.0f;
	ScrollParams.m_ScrollUnit = 40.0f;
	View.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.25f), IGraphics::CORNER_ALL, 3.0f);
	CUIRect List = View;
	pThis->m_ServersScrollRegion.Begin(&List, &ScrollParams);
	pThis->LoadPasswords();
	const auto &&SectionRow = [&](const char *pTitle) {
		List.HSplitTop(RowHeight + 2.0f, &Row, &List);
		if(!pThis->m_ServersScrollRegion.AddRect(Row))
			return;
		Row.VSplitLeft(4.0f, nullptr, &Row);
		pThis->TextRender()->TextColor(ColorRGBA(1.0f, 0.85f, 0.4f, 1.0f));
		pThis->Ui()->DoLabel(&Row, pTitle, 10.0f, TEXTALIGN_ML);
		pThis->TextRender()->TextColor(pThis->TextRender()->DefaultTextColor());
	};
	const auto &&RowIcon = [&](CUIRect *pRow, const char *pIcon, const char *pTip) {
		CUIRect Icon;
		pRow->VSplitRight(14.0f, pRow, &Icon);
		pThis->TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		pThis->Ui()->DoLabel(&Icon, pIcon, 9.0f, TEXTALIGN_MC);
		pThis->TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		if(pThis->Ui()->MouseInside(&Icon))
			str_copy(pEditor->m_aTooltip, pTip);
	};
	int StarIndex = 0;
	// one server: click selects it, double click (or Enter) joins; the star at the right adds / removes the favorite
	const auto &&ServerRow = [&](const void *pId, const char *pLabel, const std::string &Address, bool Locked, bool Favorite, bool Online = false) {
		List.HSplitTop(RowHeight, &Row, &List);
		List.HSplitTop(1.0f, nullptr, &List);
		const int MyStar = StarIndex++;
		if(!pThis->m_ServersScrollRegion.AddRect(Row))
			return;
		CUIRect Star;
		Row.VSplitRight(16.0f, &Row, &Star);
		if(MyStar < (int)pThis->m_aFavStarIds.size() && pEditor->DoButton_FontIcon(&pThis->m_aFavStarIds[MyStar], FontIcon::STAR, Favorite ? 1 : 0, &Star, BUTTONFLAG_LEFT, Favorite ? "Remove this server from your favorites." : "Add this server to your favorites (shown at the top).", IGraphics::CORNER_ALL))
			pThis->ToggleFavorite(Address);
		Row.VSplitRight(2.0f, &Row, nullptr);
		const bool Saved = !pThis->SavedPassword(false, Address.c_str()).empty();
		const bool Selected = Address == pThis->m_AddressInput.GetString();
		CUIRect Button = Row;
		if(pEditor->DoButton_MenuItem(pId, pLabel, Selected ? 1 : 0, &Button, BUTTONFLAG_LEFT, "Click to select this server, double click or press Enter to join."))
		{
			pThis->m_AddressInput.Set(Address.c_str());
			pThis->m_PasswordInput.Clear();
			if(pThis->Ui()->DoDoubleClickLogic(pId))
			{
				if(Locked && !Saved)
					pThis->OpenPasswordPrompt(false, Row.x + 20.0f, Row.y + Row.h);
				else
					pThis->JoinNew(Address.c_str());
			}
		}
		if(Locked)
			RowIcon(&Row, Saved ? FontIcon::KEY : FontIcon::LOCK, Saved ? "Password saved: you join without typing it." : "This server has a password.");
		if(Online)
			RowIcon(&Row, FontIcon::EARTH_AMERICAS, "Online (through the TexStudio list).");
	};
	std::vector<std::string> vFavorites;
	{
		const char *pList = g_Config.m_EdCocreateFavorites;
		char aEntry[128];
		while((pList = str_next_token(pList, " ", aEntry, sizeof(aEntry))) != nullptr)
			if(aEntry[0] != '\0')
				vFavorites.emplace_back(aEntry);
	}
	static char s_aFavoriteIds[64];
	SectionRow(vFavorites.empty() ? "Favorites: none yet (click a star)" : "Favorites");
	for(size_t f = 0; f < vFavorites.size() && f < std::size(s_aFavoriteIds); f++)
	{
		const SServerEntry *pFound = nullptr;
		for(const auto &pServer : pThis->m_vpServers)
			if(pServer->m_Address == vFavorites[f])
				pFound = pServer.get();
		if(!Matches(pFound ? pFound->m_Name : std::string(), vFavorites[f]))
			continue;
		char aLabel[128];
		if(pFound)
		{
			str_format(aLabel, sizeof(aLabel), "%s (%d/%d)", pFound->m_Name.c_str(), pFound->m_Players, pFound->m_MaxPlayers);
			ServerRow(&pFound->m_ButtonId, aLabel, pFound->m_Address, pFound->m_Locked, true, pThis->IsOnlineAddress(pFound->m_Address));
		}
		else
		{
			str_format(aLabel, sizeof(aLabel), "%s (not found now)", vFavorites[f].c_str());
			ServerRow(&s_aFavoriteIds[f], aLabel, vFavorites[f], !pThis->SavedPassword(false, vFavorites[f].c_str()).empty(), true);
		}
	}
	SectionRow("Servers found");
	int NumShown = 0;
	for(const auto &pServer : pThis->m_vpServers)
	{
		if(std::find(vFavorites.begin(), vFavorites.end(), pServer->m_Address) != vFavorites.end() || !Matches(pServer->m_Name, pServer->m_Address))
			continue;
		char aLabel[128];
		str_format(aLabel, sizeof(aLabel), "%s (%d/%d)", pServer->m_Name.c_str(), pServer->m_Players, pServer->m_MaxPlayers);
		ServerRow(&pServer->m_ButtonId, aLabel, pServer->m_Address, pServer->m_Locked, false, pThis->IsOnlineAddress(pServer->m_Address));
		NumShown++;
	}
	if(NumShown == 0)
	{
		List.HSplitTop(RowHeight * 1.5f, &Row, &List);
		if(pThis->m_ServersScrollRegion.AddRect(Row))
			pThis->Ui()->DoLabel(&Row, pThis->m_vpServers.empty() ? "Looking for co-create servers..." : "No server matches the search.", 10.0f, TEXTALIGN_MC);
	}
	pThis->m_ServersScrollRegion.End();

	JoinTitle.VSplitLeft(4.0f, nullptr, &JoinTitle);
	pThis->TextRender()->TextColor(ColorRGBA(1.0f, 0.85f, 0.4f, 1.0f));
	pThis->Ui()->DoLabel(&JoinTitle, "Join by address", 10.0f, TEXTALIGN_ML);
	pThis->TextRender()->TextColor(pThis->TextRender()->DefaultTextColor());

	AddressRow.VSplitLeft(LabelWidth, &Label, &AddressRow);
	pThis->Ui()->DoLabel(&Label, "IP:port", 10.0f, TEXTALIGN_ML);
	{
		CUIRect StarButton;
		AddressRow.VSplitRight(20.0f, &AddressRow, &StarButton);
		AddressRow.VSplitRight(3.0f, &AddressRow, nullptr);
		const std::string Address = pThis->m_AddressInput.GetString();
		const bool Favorite = !Address.empty() && pThis->IsFavorite(Address);
		static int s_FavoriteButton = 0;
		if(pEditor->DoButton_FontIcon(&s_FavoriteButton, FontIcon::STAR, Favorite ? 1 : 0, &StarButton, BUTTONFLAG_LEFT, Favorite ? "Remove this server from your favorites." : "Add this address to your favorites (shown at the top).", IGraphics::CORNER_ALL))
			pThis->ToggleFavorite(Address);
	}
	pEditor->DoEditBox(&pThis->m_AddressInput, &AddressRow, 10.0f, IGraphics::CORNER_ALL, "Address of the co-create server, like 192.169.0.100:8103. The port is 8103 if you leave it out.");

	PasswordRow.VSplitLeft(LabelWidth, &Label, &PasswordRow);
	pThis->Ui()->DoLabel(&Label, "Password", 10.0f, TEXTALIGN_ML);
	{
		const bool Saved = !pThis->SavedPassword(false, pThis->m_AddressInput.GetString()).empty();
		if(Saved && pThis->m_PasswordInput.IsEmpty())
		{
			CUIRect Forget;
			PasswordRow.VSplitRight(50.0f, &PasswordRow, &Forget);
			PasswordRow.VSplitRight(3.0f, &PasswordRow, nullptr);
			static int s_ForgetButton = 0;
			if(pEditor->DoButton_Editor(&s_ForgetButton, "Forget", 0, &Forget, BUTTONFLAG_LEFT, "Delete the saved password of this server."))
				pThis->ForgetPassword(false, pThis->m_AddressInput.GetString());
		}
		pEditor->DoEditBox(&pThis->m_PasswordInput, &PasswordRow, 10.0f, IGraphics::CORNER_ALL, Saved ? "Saved - leave empty to use it" : "Leave this empty if the server has no password.");
	}

	const bool Offline = pThis->m_State == EState::OFFLINE;
	const bool EnterPressed = Active && Offline && !pThis->m_AddressInput.IsEmpty() && pThis->Ui()->ConsumeHotkey(CUi::HOTKEY_ENTER);
	if(pEditor->DoButton_Editor(&pThis->m_ConnectButtonId, Offline ? "Connect" : "Disconnect", 0, &ConnectRow, BUTTONFLAG_LEFT, Offline ? "[Enter] Connect to this co-create server. The map of the server opens in a new tab." : "Leave the co-create server. The map stays open.") || EnterPressed)
	{
		if(Offline)
		{
			if(pThis->m_AddressInput.IsEmpty())
				str_copy(pThis->m_aError, "Enter an address or click a server in the list.");
			else
				pThis->JoinNew(pThis->m_AddressInput.GetString());
		}
		else
		{
			pThis->m_aError[0] = '\0';
			pThis->Disconnect();
		}
	}

	char aStatus[256];
	if(pThis->m_State == EState::ONLINE)
		str_format(aStatus, sizeof(aStatus), "Connected to %s", pThis->m_aServerName);
	else if(pThis->m_pHostAdoptMap != nullptr)
		str_copy(aStatus, "Creating server in the background — you can keep editing.");
	else if(pThis->m_State != EState::OFFLINE)
		str_copy(aStatus, "Connecting...");
	else
		str_copy(aStatus, pThis->m_aError);
	SLabelProperties StatusProps;
	StatusProps.m_MaxWidth = StatusRow.w;
	StatusProps.m_EllipsisAtEnd = true;
	pThis->Ui()->DoLabel(&StatusRow, aStatus, 9.0f, TEXTALIGN_MC, StatusProps);

	// TexStudio: while your own server runs, this button stops it (editor server and game server)
	const bool OwnServer = pThis->m_State == EState::ONLINE && (pThis->m_OwnFlags & FLAG_OWNER);
	// TexStudio: the selected map tab has an own server that was left running: go back to it
	const SOwnServer *pMapServer = pThis->OwnServerOfMap(pEditor->Map());
	if(pMapServer != nullptr && !(OwnServer && pThis->m_OwnServerPort == pMapServer->m_Port))
	{
		char aBack[64];
		str_format(aBack, sizeof(aBack), "Back to your server (port %d)", pMapServer->m_Port);
		if(pEditor->DoButton_Editor(&pThis->m_BackButtonId, aBack, 0, &CreateRow, BUTTONFLAG_LEFT, "Your server for this map is still running: join it again as its owner. The server you are on now keeps running."))
			pThis->ReturnToOwnServer(*pMapServer);
	}
	else if(OwnServer)
	{
		// TexStudio: another map tab is open: it can get its own server (next free ports), the old one keeps running
		CUIRect StopButton = CreateRow, NewButton;
		const bool OtherMap = pEditor->Map() != pThis->m_pCollabMap;
		if(OtherMap)
		{
			CreateRow.VSplitMid(&StopButton, &NewButton, 4.0f);
			if(pEditor->DoButton_Editor(&pThis->m_NewServerButtonId, "New server for this map", 0, &NewButton, BUTTONFLAG_LEFT, "Start another co-create server with the map you have open now, on the next free port (for example 8104, game server 8304). Your first server keeps running for the others; join it again from the list to be its owner."))
			{
				pThis->m_HostKeepOld = true;
				pThis->Ui()->DoPopupMenu(&pThis->m_PopupCreateId, NewButton.x, NewButton.y + NewButton.h + 4.0f, 260.0f, 155.0f, pThis, PopupCreate);
			}
		}
		if(pEditor->DoButton_Editor(&pThis->m_CreateButtonId, "Stop your server", 0, &StopButton, BUTTONFLAG_LEFT, "Stop your co-create server and its game server for everybody. The map stays open here; save it first."))
		{
			pThis->m_aError[0] = '\0';
			pThis->Disconnect();
		}
	}
	else if(pEditor->DoButton_Editor(&pThis->m_CreateButtonId, "Create your own server", 0, &CreateRow, BUTTONFLAG_LEFT, "Start a co-create server with the map you have open."))
	{
		pThis->m_HostKeepOld = false;
		pThis->Ui()->DoPopupMenu(&pThis->m_PopupCreateId, CreateRow.x, CreateRow.y + CreateRow.h + 4.0f, 260.0f, 155.0f, pThis, PopupCreate);
	}

	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditorCollab::PopupPassword(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CUIRect Row;
	View.HSplitTop(14.0f, &Row, &View);
	pThis->Ui()->DoLabel(&Row, pThis->m_PasswordPromptGame ? "Password of the game server" : "Password", 10.0f, TEXTALIGN_MC);
	View.HSplitTop(3.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	CLineInput *pInput = pThis->m_PasswordPromptGame ? static_cast<CLineInput *>(&pThis->m_GamePasswordInput) : static_cast<CLineInput *>(&pThis->m_PasswordInput);
	pThis->Editor()->DoEditBox(pInput, &Row, 10.0f, IGraphics::CORNER_ALL, "[Enter] Connect.");

	// TexStudio: cancel entering
	View.HSplitTop(3.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	if(pThis->Editor()->DoButton_Editor(&pThis->m_PasswordCancelId, "Cancel", 0, &Row, BUTTONFLAG_LEFT, "[Esc] Don't connect."))
		return CUi::POPUP_CLOSE_CURRENT;

	if(Active && pThis->Ui()->ConsumeHotkey(CUi::HOTKEY_ENTER))
	{
		if(pThis->m_PasswordPromptGame)
		{
			if(pThis->m_State == EState::ONLINE && pThis->m_aGameServer[0] != '\0')
				pThis->ConnectGameServer(pThis->m_GamePasswordInput.GetString());
		}
		else if(pThis->m_State == EState::OFFLINE && !pThis->m_AddressInput.IsEmpty())
		{
			pThis->JoinNew(pThis->m_AddressInput.GetString());
		}
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditorCollab::PopupCreate(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CEditor *pEditor = pThis->Editor();
	CUIRect Row, Label;
	constexpr float RowHeight = 14.0f;
	constexpr float Spacing = 3.0f;
	constexpr float LabelWidth = 55.0f;

	View.HSplitTop(RowHeight, &Row, &View);
	pThis->Ui()->DoLabel(&Row, "Create a co-create server", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(Spacing, nullptr, &View);

	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(LabelWidth, &Label, &Row);
	pThis->Ui()->DoLabel(&Label, "Name", 10.0f, TEXTALIGN_ML);
	pEditor->DoEditBox(&pThis->m_HostNameInput, &Row, 10.0f, IGraphics::CORNER_ALL, "Name of the server in the server list.");
	View.HSplitTop(Spacing, nullptr, &View);

	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(LabelWidth, &Label, &Row);
	pThis->Ui()->DoLabel(&Label, "Port", 10.0f, TEXTALIGN_ML);
	pEditor->DoEditBox(&pThis->m_HostPortInput, &Row, 10.0f, IGraphics::CORNER_ALL, "Network port of the server. Other people outside of your network need this port forwarded to your computer.");
	View.HSplitTop(Spacing, nullptr, &View);

	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(LabelWidth, &Label, &Row);
	pThis->Ui()->DoLabel(&Label, "Password", 10.0f, TEXTALIGN_ML);
	pEditor->DoEditBox(&pThis->m_HostPasswordInput, &Row, 10.0f, IGraphics::CORNER_ALL, "Leave this empty for a server without password.");
	View.HSplitTop(Spacing, nullptr, &View);

	// TexStudio: people who type this (co-create > Admin) become admins
	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(LabelWidth, &Label, &Row);
	pThis->Ui()->DoLabel(&Label, "Admin pass", 10.0f, TEXTALIGN_ML);
	if(pEditor->DoEditBox(&pThis->m_HostAdminInput, &Row, 10.0f, IGraphics::CORNER_ALL, "Admin password (optional): people who type it in co-create > Admin become admins (they get the game server's rcon too). Empty = only you give admin."))
		str_copy(g_Config.m_EdCocreateHostAdmin, pThis->m_HostAdminInput.GetString());
	View.HSplitTop(Spacing, nullptr, &View);

	View.HSplitTop(RowHeight, &Row, &View);
	Row.VSplitLeft(LabelWidth, &Label, &Row);
	pThis->Ui()->DoLabel(&Label, "Game server", 10.0f, TEXTALIGN_ML);
	{
		// TexStudio: always the port + 200, not changeable
		char aGame[64];
		const int HostPort = str_toint(pThis->m_HostPortInput.GetString());
		if(HostPort > 0 && HostPort + GAME_PORT_OFFSET <= 65535)
			str_format(aGame, sizeof(aGame), "port %d (port + 200)", HostPort + GAME_PORT_OFFSET);
		else
			str_copy(aGame, "port + 200");
		pThis->Ui()->DoLabel(&Row, aGame, 10.0f, TEXTALIGN_ML);
	}
	View.HSplitTop(Spacing, nullptr, &View);

	// TexStudio: practice commands on the game server (DDNet's sv_practice_by_default with sv_test_cmds)
	View.HSplitTop(RowHeight, &Row, &View);
	static int s_PracticeButton = 0;
	if(pEditor->DoButton_Editor(&s_PracticeButton, g_Config.m_EdCocreatePractice ? "Practice commands: ON" : "Practice commands: OFF", g_Config.m_EdCocreatePractice, &Row, BUTTONFLAG_LEFT, "ON: everybody on the game server can use the practice commands without typing /practice: /tele, /totele N, /totelecp N, /tp, /shotgun, /grenade, /laser, /weapons ... (times don't count as records)."))
		g_Config.m_EdCocreatePractice ^= 1;
	View.HSplitTop(Spacing + 2.0f, nullptr, &View);

	View.HSplitTop(RowHeight + 2.0f, &Row, &View);
	if(pEditor->DoButton_Editor(&pThis->m_LaunchButtonId, "Launch server", 0, &Row, BUTTONFLAG_LEFT, "Start the co-create server with the map you have open and connect to it."))
	{
		pThis->StartHosting();
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditorCollab::PopupPlayers(void *pContext, CUIRect View, bool Active)
{
	CEditorCollab *pThis = static_cast<CEditorCollab *>(pContext);
	CEditor *pEditor = pThis->Editor();
	if(pThis->m_State != EState::ONLINE)
		return CUi::POPUP_CLOSE_CURRENT;

	CUIRect Row;
	constexpr float RowHeight = 14.0f;
	constexpr float Spacing = 2.0f;
	const bool Admin = (pThis->m_OwnFlags & PERM_ADMIN) != 0;

	View.HSplitTop(RowHeight, &Row, &View);
	pThis->Ui()->DoLabel(&Row, pThis->m_aServerName, 12.0f, TEXTALIGN_MC);
	View.HSplitTop(Spacing + 2.0f, nullptr, &View);

	// TexStudio: hosts and admins: "People" (each person: rights, zone and areas, groups) and "Server settings" (zones,
	// teles, the Everyone area, saving); others see only the people
	if(!Admin)
		pThis->m_PlayersTab = 0;
	else
	{
		CUIRect TabPeople, TabSettings;
		View.HSplitTop(RowHeight + 2.0f, &Row, &View);
		View.HSplitTop(Spacing + 2.0f, nullptr, &View);
		Row.VSplitMid(&TabPeople, &TabSettings, 4.0f);
		if(pEditor->DoButton_Editor(&pThis->m_aPlayersTabIds[0], "People", pThis->m_PlayersTab == 0 ? 1 : 0, &TabPeople, BUTTONFLAG_LEFT, "Everybody here: pick a person to change their rights, zone, areas and groups, or kick / ban them."))
			pThis->m_PlayersTab = 0;
		if(pEditor->DoButton_Editor(&pThis->m_aPlayersTabIds[1], "Server settings", pThis->m_PlayersTab == 1 ? 1 : 0, &TabSettings, BUTTONFLAG_LEFT, "Settings for everybody on this server: auto zones, tele numbers, the area for everyone, saving."))
			pThis->m_PlayersTab = 1;
	}

	// a section title with a thin line under it
	const auto &&Section = [&](CUIRect &Box, const char *pTitle) {
		Box.HSplitTop(4.0f, nullptr, &Box);
		Box.HSplitTop(RowHeight, &Row, &Box);
		pThis->Ui()->DoLabel(&Row, pTitle, 11.0f, TEXTALIGN_ML);
		CUIRect Line;
		Box.HSplitTop(1.0f, &Line, &Box);
		Line.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_NONE, 0.0f);
		Box.HSplitTop(Spacing + 1.0f, nullptr, &Box);
	};
	const auto &&NextRow = [&](CUIRect &Box) {
		Box.HSplitTop(RowHeight, &Row, &Box);
		Box.HSplitTop(Spacing, nullptr, &Box);
		return Row;
	};
	// a row of N equal buttons
	const auto &&SplitN = [](CUIRect Line, int Num, CUIRect *pOut) {
		const float W = (Line.w - (Num - 1) * 2.0f) / Num;
		for(int i = 0; i < Num; i++)
		{
			Line.VSplitLeft(W, &pOut[i], &Line);
			Line.VSplitLeft(2.0f, nullptr, &Line);
		}
	};
	// "-" and "+" (hold repeats) at the right end of a row
	const auto &&MinusPlus = [&](CUIRect &Line, void *pMinusId, void *pPlusId, int &Value, int Min, int Max, int Step, const char *pMinusTip, const char *pPlusTip) {
		CUIRect Minus, Plus;
		Line.VSplitRight(20.0f, &Line, &Plus);
		Line.VSplitRight(2.0f, &Line, nullptr);
		Line.VSplitRight(20.0f, &Line, &Minus);
		Line.VSplitRight(2.0f, &Line, nullptr);
		bool Changed = false;
		if(pThis->StepButton(pMinusId, "-", &Minus, pMinusTip))
		{
			Value = std::max(Min, Value - Step);
			Changed = true;
		}
		if(pThis->StepButton(pPlusId, "+", &Plus, pPlusTip))
		{
			Value = std::min(Max, Value + Step);
			Changed = true;
		}
		return Changed;
	};

	if(pThis->m_PlayersTab == 1)
	{
		SZoneSettings Settings = pThis->m_Zone;
		bool Changed = false;
		CUIRect Left, Right;
		if(pThis->m_OwnFlags & FLAG_OWNER)
		{
			CUIRect StopRow;
			View.HSplitBottom(RowHeight, &View, &StopRow);
			View.HSplitBottom(Spacing + 2.0f, &View, nullptr);
			if(pEditor->DoButton_Editor(&pThis->m_StopButtonId, "Stop server", 0, &StopRow, BUTTONFLAG_LEFT, "Stop the co-create server for everybody. Save the map first."))
			{
				pThis->QueueFrame(MakeFrame(C_STOP));
				const int StoppedPort = pThis->m_OwnServerPort;
				pThis->m_vOwnServers.erase(std::remove_if(pThis->m_vOwnServers.begin(), pThis->m_vOwnServers.end(), [&](const SOwnServer &Server) { return Server.m_Port == StoppedPort; }), pThis->m_vOwnServers.end());
				return CUi::POPUP_CLOSE_CURRENT;
			}
		}
		View.VSplitMid(&Left, &Right, 10.0f);

		// --- Zones
		Section(Left, "Zones (new people)");
		Row = NextRow(Left);
		if(pEditor->DoButton_Editor(&pThis->m_ZoneOnButtonId, Settings.m_On ? "Auto zones: ON" : "Auto zones: OFF", Settings.m_On ? 1 : 0, &Row, BUTTONFLAG_LEFT, "ON: everybody who isn't an admin and has no zone gets their own zone when they join. In it they may edit all tile layers, outside it nothing (except the Everyone area). Zones go 5 to the right from Start, then the next row under them; after 10 rows the next 5 x 10 block starts right of the first. The map grows to fit them."))
		{
			Settings.m_On = !Settings.m_On;
			Changed = true;
		}
		// rows "name [number box] [-] [+]": type a number, -/+ step 100 (Shift: 10), hold to repeat
		const auto &&ValueRow = [&](int Index, const char *pName, int &Value, int Min, int Max, const char *pTooltip) {
			Row = NextRow(Left);
			CUIRect Label, Box;
			const int Step = pThis->Input()->ShiftIsPressed() ? 10 : 100;
			if(MinusPlus(Row, &pThis->m_aZoneButtonIds[Index * 2], &pThis->m_aZoneButtonIds[Index * 2 + 1], Value, Min, Max, Step, "Less (100, Shift: 10). Hold to keep going.", "More (100, Shift: 10). Hold to keep going."))
				Changed = true;
			Row.VSplitRight(60.0f, &Label, &Box);
			pThis->Ui()->DoLabel(&Label, pName, 10.0f, TEXTALIGN_ML);
			CLineInputNumber &Input = pThis->m_aZoneInputs[Index];
			if(pThis->m_aZoneShown[Index] != Value && !Input.IsActive())
			{
				Input.SetInteger(Value);
				pThis->m_aZoneShown[Index] = Value;
			}
			if(pEditor->DoEditBox(&Input, &Box, 10.0f, IGraphics::CORNER_ALL, pTooltip))
			{
				const int Typed = std::clamp(Input.GetInteger(), Min, Max);
				if(Typed != Value)
				{
					Value = Typed;
					pThis->m_aZoneShown[Index] = Value;
					Changed = true;
				}
			}
		};
		ValueRow(0, "Zone width", Settings.m_W, 10, 10000, "Width of a new zone in tiles. People who already have a zone keep theirs (grow or shrink them on the map).");
		ValueRow(1, "Zone height", Settings.m_H, 10, 10000, "Height of a new zone in tiles. People who already have a zone keep theirs.");
		ValueRow(2, "Start x", Settings.m_X, 0, 100000, "Where the zones start (left), in tiles. Put it where the map has no blocks yet.");
		ValueRow(3, "Start y", Settings.m_Y, 0, 100000, "Where the zones start (top), in tiles.");
		Row = NextRow(Left);
		char aCount[64];
		str_format(aCount, sizeof(aCount), "Zones on this map: %d", (int)pThis->m_vAllZones.size());
		pThis->Ui()->DoLabel(&Row, aCount, 9.0f, TEXTALIGN_ML);
		// old zones of people who are not here keep their places (also from earlier days); this frees them, second click
		Row = NextRow(Left);
		int NumAway = 0;
		for(const SEditArea &Area : pThis->m_vAllZones)
			NumAway += Area.m_Group != EVERYONE_NAME && std::none_of(pThis->m_vPeers.begin(), pThis->m_vPeers.end(), [&](const SPeer &Peer) { return Peer.m_Name == Area.m_Group; });
		const bool Confirm = pThis->Client()->GlobalTime() - pThis->m_FreeZonesClick < 3.0f;
		char aFree[64];
		if(Confirm)
			str_format(aFree, sizeof(aFree), "Click again: free %d", NumAway);
		else
			str_format(aFree, sizeof(aFree), "Free zones of people away (%d)", NumAway);
		if(pEditor->DoButton_Editor(&pThis->m_FreeZonesButtonId, aFree, NumAway > 0 ? (Confirm ? 1 : 0) : -1, &Row, BUTTONFLAG_LEFT, "Zones of people who are not here stay where they are (they get them back when they come again). This removes them on this map, so their places are free for new people. Their blocks stay. Click twice.") && NumAway > 0)
		{
			if(Confirm)
			{
				pThis->QueueFrame(MakeFrame(C_CLEAR_ZONES));
				pThis->m_FreeZonesClick = -100.0f;
			}
			else
				pThis->m_FreeZonesClick = pThis->Client()->GlobalTime();
		}

		// --- Teles
		Section(Left, "Tele numbers");
		Row = NextRow(Left);
		if(pEditor->DoButton_Editor(&pThis->m_AnyTeleButtonId, Settings.m_AnyTele ? "In zones: same numbers OK" : "In zones: only free numbers", Settings.m_AnyTele ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Same numbers OK: everybody may put tele numbers that others (or the host) already use. Only free numbers: people who aren't admins can't use a number already used outside their own zone (it is undone). In the Everyone area any number is always OK."))
		{
			Settings.m_AnyTele = !Settings.m_AnyTele;
			Changed = true;
		}

		// --- Tune zones: who may add tune_zone lines in the server settings
		Section(Left, "Tune zones (map settings)");
		Row = NextRow(Left);
		{
			static const char *const s_apTune[3] = {"Tune zones: admins only", "Tune zones: free numbers", "Tune zones: any number"};
			if(pEditor->DoButton_Editor(&pThis->m_TuneModeButtonId, s_apTune[std::clamp(Settings.m_TuneMode, 0, 2)], Settings.m_TuneMode > 0 ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Who may add tune_zone lines in the server settings (Server settings button, bottom right). Admins only: like before. Free numbers: everybody may add lines for tune zone numbers nobody else uses; the numbers they use become theirs. Any number: everybody may change any tune_zone line. Never tune_zone 0 (it tunes the whole map). At most 50 lines per person. Click to change."))
			{
				Settings.m_TuneMode = (Settings.m_TuneMode + 1) % 3;
				Changed = true;
			}
		}

		// --- Everyone area
		Section(Right, "Area for everyone");
		Row = NextRow(Right);
		{
			CUIRect aButtons[2];
			SplitN(Row, 2, aButtons);
			if(pEditor->DoButton_Editor(&pThis->m_EveryoneAreaButtonId, "+ Add area", 0, &aButtons[0], BUTTONFLAG_LEFT, "Add an area (zone size) where everybody may build. It shows as \"Everyone\" on the map: move, grow, shrink or delete it there with its buttons. Each click adds one more."))
				pThis->AddZoneFor(EVERYONE_NAME);
			const std::vector<SEditArea> vEveryone = pThis->AreasOf(EVERYONE_NAME);
			if(pEditor->DoButton_Editor(&pThis->m_EveryoneGoButtonId, "Go to it", vEveryone.empty() ? -1 : 0, &aButtons[1], BUTTONFLAG_LEFT, "The camera goes to the Everyone area.") && !vEveryone.empty())
				pThis->GlideToAreas(vEveryone);
		}
		Row = NextRow(Right);
		if(pEditor->DoButton_Editor(&pThis->m_EveryoneLayersButtonId, Settings.m_EveryoneAll ? "Layers: all tile layers" : "Layers: game layers only", Settings.m_EveryoneAll ? 1 : 0, &Row, BUTTONFLAG_LEFT, "What everybody may change inside the Everyone area. Game layers only: game, front, tele, speedup, switch, tune. All tile layers: also the design tile layers of every group. Quads never (a quad change replaces the whole layer)."))
		{
			Settings.m_EveryoneAll = !Settings.m_EveryoneAll;
			Changed = true;
		}
		Row = NextRow(Right);
		if(pEditor->DoButton_Editor(&pThis->m_EveryoneSpawnsButtonId, Settings.m_EveryoneSpawns ? "Spawns: everybody" : "Spawns: host and admins", Settings.m_EveryoneSpawns ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Who may place spawns inside the Everyone area. Everywhere else only the host and admins."))
		{
			Settings.m_EveryoneSpawns = !Settings.m_EveryoneSpawns;
			Changed = true;
		}
		Row = NextRow(Right);
		pThis->Ui()->DoLabel(&Row, "Tele numbers: any number there.", 9.0f, TEXTALIGN_ML);

		// --- Saving
		Section(Right, "Saving");
		{
			static int s_AutosaveButton, s_AutosaveMinus, s_AutosavePlus;
			static int s_LastMinutes = 5;
			if(g_Config.m_EdCocreateAutosave > 0)
				s_LastMinutes = g_Config.m_EdCocreateAutosave;
			Row = NextRow(Right);
			int Shown = g_Config.m_EdCocreateAutosave > 0 ? g_Config.m_EdCocreateAutosave : s_LastMinutes;
			if(MinusPlus(Row, &s_AutosaveMinus, &s_AutosavePlus, Shown, 1, 60, 1, "Autosave more often (1 minute less). Hold to keep going.", "Autosave less often (1 minute more). Hold to keep going."))
				g_Config.m_EdCocreateAutosave = Shown;
			char aAuto[64];
			if(g_Config.m_EdCocreateAutosave > 0)
				str_format(aAuto, sizeof(aAuto), "Autosave: ON, every %d min", g_Config.m_EdCocreateAutosave);
			else
				str_copy(aAuto, "Autosave: OFF");
			if(pEditor->DoButton_Editor(&s_AutosaveButton, aAuto, g_Config.m_EdCocreateAutosave > 0 ? 1 : 0, &Row, BUTTONFLAG_LEFT, "ON: the map is saved on the server every few minutes when it changed (by the host, or the first admin when the host is away). The game server does not reload for it. Click to turn it on or off."))
				g_Config.m_EdCocreateAutosave = g_Config.m_EdCocreateAutosave > 0 ? 0 : s_LastMinutes;
		}

		// --- Moving areas
		Section(Right, "Moving areas on the map");
		Row = NextRow(Right);
		if(pEditor->DoButton_Editor(&pThis->m_MoveContentsButtonId, g_Config.m_EdCocreateMoveContents ? "Blocks inside move too: ON" : "Blocks inside move too: OFF", g_Config.m_EdCocreateMoveContents ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Each area on the map has a blue move button: hold and drag (Shift snaps to near edges, the view scrolls at the edges, red = can't go there). ON: everything inside (tiles of all layers, quads, sounds) moves with it. OFF: only the area moves."))
			g_Config.m_EdCocreateMoveContents ^= 1;
		Row = NextRow(Right);
		pThis->Ui()->DoLabel(&Row, "Buttons on each area: move, + grow/shrink, x delete.", 9.0f, TEXTALIGN_ML);

		if(Changed)
			pThis->SendZoneSettings(Settings);
		return CUi::POPUP_KEEP_OPEN;
	}

	// ===== People
	// TexStudio: admin login (everybody): the admin password of this server; the right one is saved for this server and
	// logs in by itself next time (Admin ON), a wrong one is forgotten
	{
		CUIRect AdminRow, Label, Box, LoginButton, OnButton;
		View.HSplitTop(RowHeight + 2.0f, &AdminRow, &View);
		View.HSplitTop(Spacing + 3.0f, nullptr, &View);
		AdminRow.VSplitLeft(95.0f, &Label, &AdminRow);
		pThis->Ui()->DoLabel(&Label, "Admin password", 10.0f, TEXTALIGN_ML);
		AdminRow.VSplitRight(70.0f, &AdminRow, &OnButton);
		AdminRow.VSplitRight(3.0f, &AdminRow, nullptr);
		AdminRow.VSplitRight(55.0f, &Box, &LoginButton);
		Box.VSplitRight(3.0f, &Box, nullptr);
		pEditor->DoEditBox(&pThis->m_AdminInput, &Box, 10.0f, IGraphics::CORNER_ALL, "The server's admin password");
		const bool LoginEnter = Active && pThis->m_AdminInput.IsActive() && pThis->Ui()->ConsumeHotkey(CUi::HOTKEY_ENTER);
		if((pEditor->DoButton_Editor(&pThis->m_AdminLoginButtonId, Admin ? "Logged in" : "Login", Admin ? -1 : 0, &LoginButton, BUTTONFLAG_LEFT, "Log in as admin with this password. The right one is saved for this server: next time you are logged in by yourself.") || LoginEnter) && !Admin)
		{
			if(pThis->m_AdminInput.IsEmpty())
				pThis->SetNotice("Type the admin password first.");
			else
			{
				g_Config.m_EdCocreateAdminOn = 1;
				pThis->SendAdminLogin(pThis->m_AdminInput.GetString(), false);
			}
		}
		// ON = admin (logs in now and on every join), OFF = a normal person (logs out now; auto zones give a zone)
		static int s_AdminOnButton = 0;
		const bool On = g_Config.m_EdCocreateAdminOn != 0;
		if(pEditor->DoButton_Editor(&s_AdminOnButton, On ? "Admin: ON" : "Admin: OFF", On ? 1 : 0, &OnButton, BUTTONFLAG_LEFT, "ON: log in as admin with the saved password every time you join. OFF: be a normal person on the server (logs out now)."))
		{
			g_Config.m_EdCocreateAdminOn = On ? 0 : 1;
			if(On && Admin && !(pThis->m_OwnFlags & FLAG_OWNER))
				pThis->SendAdminLogout();
			else if(!On && !Admin && !pThis->m_AdminInput.IsEmpty())
				pThis->SendAdminLogin(pThis->m_AdminInput.GetString(), false);
		}
	}
	CUIRect Left, Right;
	View.VSplitLeft(170.0f, &Left, &Right);
	Right.VSplitLeft(8.0f, nullptr, &Right);

	if(Admin && !pThis->m_vBans.empty())
	{
		// the newest ones
		const size_t NumShown = std::min(pThis->m_vBans.size(), pThis->m_aUnbanButtonIds.size());
		CUIRect Bans;
		Left.HSplitBottom(RowHeight + NumShown * (RowHeight + Spacing), &Left, &Bans);
		Left.HSplitBottom(Spacing, &Left, nullptr);
		Bans.HSplitTop(RowHeight, &Row, &Bans);
		pThis->Ui()->DoLabel(&Row, "Banned (click to unban)", 10.0f, TEXTALIGN_ML);
		for(size_t i = 0; i < NumShown; i++)
		{
			const SBannedMapper &Ban = pThis->m_vBans[pThis->m_vBans.size() - 1 - i];
			Bans.HSplitTop(RowHeight, &Row, &Bans);
			Bans.HSplitTop(Spacing, nullptr, &Bans);
			if(pEditor->DoButton_MenuItem(&pThis->m_aUnbanButtonIds[i], Ban.m_Name.c_str(), 0, &Row, BUTTONFLAG_LEFT, "Click to remove this ban."))
			{
				CEditorPacker Packer;
				Packer.AddU32(Ban.m_Id);
				pThis->QueueFrame(MakeFrame(C_UNBAN, Packer));
			}
		}
	}

	{
		char aCount[64];
		str_format(aCount, sizeof(aCount), "People here: %d", (int)pThis->m_vPeers.size());
		Left.HSplitTop(RowHeight, &Row, &Left);
		Left.HSplitTop(Spacing, nullptr, &Left);
		pThis->Ui()->DoLabel(&Row, aCount, 10.0f, TEXTALIGN_ML);
	}
	// TexStudio: up to 128 people: the list scrolls
	CScrollRegionParams PeerScrollParams;
	PeerScrollParams.m_ScrollbarThickness = 6.0f;
	PeerScrollParams.m_ScrollbarMargin = 2.0f;
	PeerScrollParams.m_ScrollUnit = 40.0f;
	pThis->m_PeersScrollRegion.Begin(&Left, &PeerScrollParams);
	for(const SPeer &Peer : pThis->m_vPeers)
	{
		Left.HSplitTop(RowHeight, &Row, &Left);
		Left.HSplitTop(Spacing, nullptr, &Left);
		if(!pThis->m_PeersScrollRegion.AddRect(Row))
			continue;
		char aLabel[128];
		const char *pRole = (Peer.m_Flags & FLAG_OWNER) ? " (host)" : (Peer.m_Flags & PERM_ADMIN) ? " (admin)" : !Peer.m_vAreas.empty() ? " (zone)" : "";
		str_format(aLabel, sizeof(aLabel), "%s%s%s", Peer.m_Name.c_str(), pRole, Peer.m_Id == pThis->m_OwnId ? " - you" : "");
		if(pEditor->DoButton_MenuItem(&pThis->m_aPeerButtonIds[Peer.m_Id], aLabel, Peer.m_Id == pThis->m_SelectedPeerId ? 1 : 0, &Row, BUTTONFLAG_LEFT, "Show this person's rights, zone and groups."))
			pThis->m_SelectedPeerId = Peer.m_Id;
	}
	pThis->m_PeersScrollRegion.End();

	// TexStudio: the selected person left: show yourself instead of an empty side (the window kept changing)
	if(pThis->FindPeer(pThis->m_SelectedPeerId) == nullptr)
		pThis->m_SelectedPeerId = pThis->m_OwnId;
	const SPeer *pSelected = pThis->FindPeer(pThis->m_SelectedPeerId);
	if(pSelected == nullptr)
		return CUi::POPUP_KEEP_OPEN;
	// copies, because the roster can't change while we use them but the requests must not alias it
	const SPeer Peer = *pSelected;
	const bool CanModify = Admin && !(Peer.m_Flags & FLAG_OWNER) && Peer.m_Id != pThis->m_OwnId;
	// TexStudio: areas / zones also for yourself and the host (admins and the host aren't limited by them)
	const bool CanAreas = Admin;
	const int Disabled = CanModify ? 0 : -1;
	const auto &&Checked = [&](bool Value) { return Value ? 1 : Disabled; };

	{
		char aTitle[128];
		const char *pRole = (Peer.m_Flags & FLAG_OWNER) ? " (host)" : (Peer.m_Flags & PERM_ADMIN) ? " (admin)" : "";
		str_format(aTitle, sizeof(aTitle), "%s%s", Peer.m_Name.c_str(), pRole);
		Right.HSplitTop(RowHeight + 2.0f, &Row, &Right);
		pThis->Ui()->DoLabel(&Row, aTitle, 13.0f, TEXTALIGN_ML);
	}

	if(CanModify)
	{
		CUIRect aButtons[2];
		Right.HSplitBottom(RowHeight, &Right, &Row);
		Right.HSplitBottom(Spacing + 2.0f, &Right, nullptr);
		SplitN(Row, 2, aButtons);
		if(pEditor->DoButton_Editor(&pThis->m_KickButtonId, "Kick", 0, &aButtons[0], BUTTONFLAG_LEFT, "Remove this person from the server. They can connect again."))
			pThis->SendKick(Peer, false);
		if(pEditor->DoButton_Editor(&pThis->m_BanButtonId, "Ban", 0, &aButtons[1], BUTTONFLAG_LEFT, "Remove this person and block their IP address. The list on the left removes bans again."))
			pThis->SendKick(Peer, true);
	}

	// --- Rights
	Section(Right, CanModify ? "Rights (click to change)" : "Rights");
	{
		CUIRect aButtons[3];
		Row = NextRow(Right);
		SplitN(Row, 3, aButtons);
		// TexStudio: Admin includes editing anything (the separate "Edit anything" button was removed)
		if(pEditor->DoButton_Editor(&pThis->m_AdminCheckboxId, "Admin", Checked(Peer.m_Flags & PERM_ADMIN), &aButtons[0], BUTTONFLAG_LEFT, "May edit anything everywhere (all groups, images, envelopes...), change other people's rights and these settings. A zone doesn't limit an admin.") && CanModify)
			pThis->SendPermissions(Peer, Peer.m_Flags ^ PERM_ADMIN, Peer.m_Groups);
		if(pEditor->DoButton_Editor(&pThis->m_SaveCheckboxId, "Save the map", Checked(Peer.m_Flags & PERM_SAVE), &aButtons[1], BUTTONFLAG_LEFT, "May save the map file on the server.") && CanModify)
			pThis->SendPermissions(Peer, Peer.m_Flags ^ PERM_SAVE, Peer.m_Groups);
		if(pEditor->DoButton_Editor(&pThis->m_AutoReloadCheckboxId, "Reload game", Checked(Peer.m_Flags & PERM_AUTO_RELOAD), &aButtons[2], BUTTONFLAG_LEFT, "After this person saves, the game server reloads the map (hot_reload). Always on for the host and admins.") && CanModify)
			pThis->SendPermissions(Peer, Peer.m_Flags ^ PERM_AUTO_RELOAD, Peer.m_Groups);
	}

	// --- Zone and areas: rectangles this person may edit (saved for their name, per map)
	Section(Right, Peer.m_vAreas.empty() ? "Zone / areas: none" : "Zone / areas (click one to remove it)");
	{
		constexpr size_t MAX_SHOWN = 3;
		const size_t NumShown = std::min(Peer.m_vAreas.size(), MAX_SHOWN);
		for(size_t i = 0; i < NumShown; i++)
		{
			const SEditArea &Area = Peer.m_vAreas[i];
			Row = NextRow(Right);
			char aLabel[160];
			str_format(aLabel, sizeof(aLabel), "%d,%d - %d,%d  (%d x %d)", Area.m_X0, Area.m_Y0, Area.m_X1, Area.m_Y1, Area.m_X1 - Area.m_X0 + 1, Area.m_Y1 - Area.m_Y0 + 1);
			if(pEditor->DoButton_MenuItem(&pThis->m_aAreaButtonIds[i], aLabel, 0, &Row, BUTTONFLAG_LEFT, CanAreas ? "Click to remove this area (the blocks in it stay)." : "This person may edit only inside these rectangles.") && CanAreas)
			{
				std::vector<SEditArea> vAreas = Peer.m_vAreas;
				vAreas.erase(vAreas.begin() + i);
				pThis->SendAreas(Peer, vAreas);
			}
		}
		if(Peer.m_vAreas.size() > MAX_SHOWN)
		{
			Row = NextRow(Right);
			char aMore[64];
			str_format(aMore, sizeof(aMore), "and %d more (shown on the map)", (int)(Peer.m_vAreas.size() - MAX_SHOWN));
			pThis->Ui()->DoLabel(&Row, aMore, 9.0f, TEXTALIGN_ML);
		}
		CUIRect aButtons[4];
		Row = NextRow(Right);
		SplitN(Row, 4, aButtons);
		// TexStudio: one more zone (the next free zone place), also when the person has none (area deleted) or has some
		if(pEditor->DoButton_Editor(&pThis->m_AddZoneButtonId, "Add zone", CanAreas ? 0 : -1, &aButtons[0], BUTTONFLAG_LEFT, "Give this person one more zone (size from Server settings) at the next free place. In it they may edit all tile layers and quads. Each click adds another.") && CanAreas)
			pThis->AddZone(Peer);
		// TexStudio: areas are always in the game group
		const int SelectedGroup = pThis->GameGroupIndex();
		const bool GroupOk = SelectedGroup >= 0 && SelectedGroup < (int)pThis->m_vServerGroups.size();
		if(pEditor->DoButton_Editor(&pThis->m_AddAreaButtonId, "Draw areas", CanAreas && GroupOk ? 0 : -1, &aButtons[1], BUTTONFLAG_LEFT, "Drag rectangles on the map, Shift+drag takes out. Right click or Esc when done. Inside them this person may change every tile layer and the quads that lie completely inside.") && CanAreas && GroupOk)
		{
			pThis->m_PickAreaPeer = Peer.m_Id;
			pThis->m_PickAreaGroup = SelectedGroup;
			pThis->m_PickDragging = false;
			char aBuf[256];
			str_format(aBuf, sizeof(aBuf), "Drag areas on the map for %s. Right click or Esc when done.", Peer.m_Name.c_str());
			pThis->SetNotice(aBuf);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Editor(&pThis->m_ClearAreasButtonId, "Clear all", CanAreas && !Peer.m_vAreas.empty() ? 0 : -1, &aButtons[2], BUTTONFLAG_LEFT, "Remove all areas of this person (the blocks stay). With Auto zones ON they get a new zone when they join again.") && CanAreas && !Peer.m_vAreas.empty())
			pThis->SendAreas(Peer, {});
		if(pEditor->DoButton_Editor(&pThis->m_PersonGoButtonId, "Go to", Peer.m_vAreas.empty() ? -1 : 0, &aButtons[3], BUTTONFLAG_LEFT, "The camera goes to this person's zone.") && !Peer.m_vAreas.empty())
			pThis->GlideToAreas(Peer.m_vAreas);

		// grow / shrink by the tiles in the box
		const bool CanGrow = CanAreas && !Peer.m_vAreas.empty();
		Row = NextRow(Right);
		{
			CUIRect Label, Box;
			const int Step = pThis->Input()->ShiftIsPressed() ? 10 : 100;
			MinusPlus(Row, &pThis->m_aGrowButtonIds[4], &pThis->m_aGrowButtonIds[5], pThis->m_GrowAmount, 1, 5000, Step, "Fewer tiles (100, Shift: 10). Hold to keep going.", "More tiles (100, Shift: 10). Hold to keep going.");
			Row.VSplitRight(50.0f, &Label, &Box);
			pThis->Ui()->DoLabel(&Label, "Grow / shrink by tiles:", 10.0f, TEXTALIGN_ML);
			CLineInputNumber &Input = pThis->m_aZoneInputs[4];
			if(pThis->m_aZoneShown[4] != pThis->m_GrowAmount && !Input.IsActive())
			{
				Input.SetInteger(pThis->m_GrowAmount);
				pThis->m_aZoneShown[4] = pThis->m_GrowAmount;
			}
			if(pEditor->DoEditBox(&Input, &Box, 10.0f, IGraphics::CORNER_ALL, "How many tiles the zone grows or shrinks by."))
			{
				pThis->m_GrowAmount = std::clamp(Input.GetInteger(), 1, 5000);
				pThis->m_aZoneShown[4] = pThis->m_GrowAmount;
			}
		}
		static const char *const s_apSides[4] = {"Left", "Right", "Up", "Down"};
		for(int Shrink = 0; Shrink < 2; Shrink++)
		{
			Row = NextRow(Right);
			CUIRect Label;
			Row.VSplitLeft(42.0f, &Label, &Row);
			pThis->Ui()->DoLabel(&Label, Shrink ? "Shrink" : "Grow", 10.0f, TEXTALIGN_ML);
			CUIRect aSides[4];
			SplitN(Row, 4, aSides);
			for(int Side = 0; Side < 4; Side++)
			{
				if(Shrink)
				{
					if(pEditor->DoButton_Editor(&pThis->m_aShrinkButtonIds[Side], s_apSides[Side], CanGrow ? 0 : -1, &aSides[Side], BUTTONFLAG_LEFT, "Make this person's zone smaller: cut that many tiles off this side (the blocks there stay).") && CanGrow)
						pThis->ShrinkZone(Peer.m_Name, Side);
				}
				else if(pEditor->DoButton_Editor(&pThis->m_aGrowButtonIds[Side], s_apSides[Side], CanGrow ? 0 : -1, &aSides[Side], BUTTONFLAG_LEFT, "Make this person's zone bigger on this side. Other zones are never covered: when that side is taken, the whole zone moves to the next free place with everything built in it, grows there, and the old place is cleared. Their camera (and yours) follows.") && CanGrow)
					pThis->SendGrowZone(Peer.m_Name, Side);
			}
		}
		// TexStudio: inside areas everybody may change every tile layer and the quads that lie inside (the old
		// "Zone: all layers" switch is always on now)
		CUIRect aFlags[2];
		Row = NextRow(Right);
		SplitN(Row, 2, aFlags);
		if(pEditor->DoButton_Editor(&pThis->m_AreaGroupsCheckboxId, "Groups only in areas", Checked(Peer.m_Flags & PERM_AREA_GROUPS), &aFlags[0], BUTTONFLAG_LEFT, "With areas: OFF = the ticked groups below can be edited everywhere, ON = only inside the areas.") && CanModify)
			pThis->SendPermissions(Peer, Peer.m_Flags ^ PERM_AREA_GROUPS, Peer.m_Groups);
	}

	// --- Groups this person may edit (tiles, quads, sounds)
	Section(Right, "Groups this person may edit");
	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollbarThickness = 6.0f;
	ScrollParams.m_ScrollbarMargin = 2.0f;
	ScrollParams.m_ScrollUnit = 40.0f;
	pThis->m_GroupsScrollRegion.Begin(&Right, &ScrollParams);
	for(size_t Group = 0; Group < pThis->m_vServerGroups.size() && Group < pThis->m_aGroupButtonIds.size(); Group++)
	{
		Right.HSplitTop(RowHeight, &Row, &Right);
		Right.HSplitTop(Spacing, nullptr, &Right);
		if(!pThis->m_GroupsScrollRegion.AddRect(Row))
			continue;
		const std::string &Key = pThis->m_vServerGroups[Group];
		const bool HasGroup = Peer.m_Groups.count(Key) != 0;
		if(pEditor->DoButton_Editor(&pThis->m_aGroupButtonIds[Group], Key.c_str(), Checked(HasGroup), &Row, BUTTONFLAG_LEFT, "May edit the tiles, quads and sounds in this group.") && CanModify)
		{
			std::set<std::string> Groups = Peer.m_Groups;
			if(HasGroup)
				Groups.erase(Key);
			else
				Groups.insert(Key);
			pThis->SendPermissions(Peer, Peer.m_Flags, Groups);
		}
	}
	pThis->m_GroupsScrollRegion.End();

	return CUi::POPUP_KEEP_OPEN;
}

void CEditorCollab::SetIndex(int Index)
{
	m_Index = Index;
	if(Index == 0)
		return;
	str_format(m_aHostMap, sizeof(m_aHostMap), "editor_collab/host_%d.map", Index);
	str_format(m_aHostConfig, sizeof(m_aHostConfig), "editor_collab/host_%d.cfg", Index);
	str_format(m_aReceivedMap, sizeof(m_aReceivedMap), "editor_collab/received_%d.map", Index);
	str_format(m_aUploadMap, sizeof(m_aUploadMap), "editor_collab/upload_%d.map", Index);
	str_format(m_aSaveMap, sizeof(m_aSaveMap), "editor_collab/save_%d.map", Index);
}

void CEditorCollab::JoinNew(const char *pAddress)
{
	// already on this server: go to its tab (a second connection would only replace the first one)
	CEditorCollab *pOn = nullptr;
	Editor()->ForEachCollab([&](CEditorCollab &Collab) {
		if(!Collab.IsIdle() && str_comp(Collab.m_aConnectingAddress, pAddress) == 0)
			pOn = &Collab;
	});
	if(pOn != nullptr)
	{
		for(size_t i = 0; i < Editor()->m_vpMaps.size(); i++)
			if(Editor()->m_vpMaps[i].get() == pOn->m_pCollabMap)
				Editor()->SelectMap(i);
		return;
	}
	if(m_State == EState::OFFLINE)
	{
		StartConnect(pAddress, 0, false);
		return;
	}
	CEditorCollab *pFree = Editor()->FreeCollab(this);
	pFree->InitInputs();
	pFree->m_PasswordInput.Set(m_PasswordInput.GetString());
	pFree->StartConnect(pAddress, 0, false);
	m_PasswordInput.Clear();
}
