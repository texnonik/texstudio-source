// Standalone server that lets several mappers edit one map together.
// See engine/shared/editor_protocol.h for the protocol.
#include <base/dbg.h>
#include <base/fs.h>
#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/logger.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/os.h>
#include <base/process.h>
#include <base/secure.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/shared/datafile.h>
#include <engine/shared/editor_protocol.h>
#include <engine/storage.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#endif

using namespace EditorProtocol;

static constexpr const char *const LOG_SCOPE = "editor-server";
static constexpr const char *const DEFAULT_RELAYS = "152.89.254.72:8320,94.30.141.239:8320,192.168.0.228:8320"; // TexStudio: as ed_cocreate_list
static constexpr int OWN_SERVER_PORT = 8105; // TexStudio: own servers (cocreate_server.cfg); the game server is port + 200
static constexpr int64_t PREAUTH_TIMEOUT_SECONDS = 10;
static constexpr int64_t SHUTDOWN_NO_CLIENTS_SECONDS = 60;
static constexpr int64_t SHUTDOWN_NEVER_JOINED_SECONDS = 120;
static constexpr size_t MAX_CURSOR_BACKLOG = 256 * 1024;
static constexpr int MAX_LISTED_BANS = 255;
// TexStudio: flood limits
static constexpr int MAX_FRAMES_PER_SECOND = 1000; // more from one client: dropped and its IP blocked
static constexpr size_t MAX_SEND_BACKLOG = 512 * 1024 * 1024; // a client that doesn't read: dropped
static constexpr int MAX_DISCOVERY_PER_IP = 20; // UDP answers per IP in 10 s
static constexpr int MAX_DISCOVERY_PER_SECOND = 200; // UDP answers in all per second
static constexpr int MAX_RELAY_DATA_CONNECTING = 16;

struct SConfig
{
	std::string m_Name = "Editor server";
	int m_Port = DEFAULT_PORT;
	std::string m_Password;
	std::string m_OwnerToken;
	std::string m_GameServer;
	std::string m_GameBinary;
	std::string m_GameRcon;
	std::string m_MapFile;
	std::string m_SavePath;
	std::string m_ProfilesFile;
	int m_ParentPid = 0;
	std::string m_Relay; // TexStudio: list + relay server (scripts/cocreate_list_server.py), empty = not online
	bool m_Practice = true; // TexStudio: practice commands on the game server for everybody
	bool m_StagedReload = true; // TexStudio: staged map swap on save (old map keeps running while clients preload changed blocks)
	int m_StagedTimeout = 12; // TexStudio: seconds the staged swap waits for clients before swapping anyway
	bool m_Register = false; // TexStudio: the game server registers at DDNet's master (shows in the internet list)
	// TexStudio: own servers (cocreate_server.cfg, started without TexStudio)
	std::string m_AdminPassword; // typed in TexStudio (co-create > Admin login): that person becomes an admin
	int m_MaxClients = MAX_EDITOR_CLIENTS;
	int m_GameMaxClients = 0; // 0 = the game server's default
	bool m_GameOnly = false; // only the game server, no co-create
	int m_AutoZones = -1; // -1 = as saved, 0/1 = auto zones off/on at the start
	int m_ZoneW = 0, m_ZoneH = 0;
	std::string m_SettingsFile; // TexStudio: own servers: cocreate_server.cfg (zone settings changed in TexStudio are written back)
};

// TexStudio: sets "key value" lines in an own server's settings file (keeps comments and other lines, adds missing keys)
static void WriteSettingValues(const std::string &Path, const std::vector<std::pair<std::string, std::string>> &vValues)
{
	std::string Content;
	IOHANDLE File = io_open(Path.c_str(), IOFLAG_READ);
	if(File)
	{
		void *pContent;
		unsigned Size;
		if(io_read_all(File, &pContent, &Size))
		{
			Content.assign(static_cast<char *>(pContent), Size);
			free(pContent);
		}
		io_close(File);
	}
	std::vector<bool> vDone(vValues.size(), false);
	std::string Out;
	size_t Pos = 0;
	while(Pos < Content.size())
	{
		size_t End = Content.find('\n', Pos);
		if(End == std::string::npos)
			End = Content.size();
		std::string Line = Content.substr(Pos, End - Pos);
		Pos = End + 1;
		for(size_t i = 0; i < vValues.size(); i++)
		{
			const std::string &Key = vValues[i].first;
			if(Line.compare(0, Key.size(), Key) == 0 && Line.size() > Key.size() && (Line[Key.size()] == ' ' || Line[Key.size()] == '\t'))
			{
				const size_t Comment = Line.find('#');
				std::string NewLine = Key + " " + vValues[i].second;
				if(Comment != std::string::npos)
				{
					NewLine.resize(std::max(NewLine.size() + 1, Comment), ' ');
					NewLine += Line.substr(Comment);
				}
				Line = NewLine;
				vDone[i] = true;
				break;
			}
		}
		Out += Line + "\n";
	}
	for(size_t i = 0; i < vValues.size(); i++)
		if(!vDone[i])
			Out += vValues[i].first + " " + vValues[i].second + "\n";
	// written in place: the file keeps its permissions (it holds passwords)
	if(Out == Content)
		return;
	File = io_open(Path.c_str(), IOFLAG_WRITE);
	if(!File)
		return;
	io_write(File, Out.data(), Out.size());
	io_close(File);
}

// TexStudio: connections to the relay are opened in threads (connecting blocks); the main loop takes them from here.
static constexpr const char *const RELAY_CONTROL_MAGIC = "DDEDITC1";
static constexpr const char *const RELAY_DATA_MAGIC = "DDEDITD1";
static constexpr int64_t RELAY_RETRY_SECONDS = 15;
static constexpr int64_t RELAY_INFO_SECONDS = 5;
struct SRelayQueue
{
	std::mutex m_Mutex;
	NETSOCKET m_Control = nullptr;
	bool m_ControlDone = false;
	int m_ControlTries = 0; // control connections still being tried, one per relay address
	std::string m_ControlRelay; // the relay address that answered first
	uint64_t m_Generation = 0; // a newer try ignores the answers of older ones
	std::vector<std::pair<NETSOCKET, NETADDR>> m_vData;
	int m_DataConnecting = 0; // TexStudio: data connections being opened (a flood through the relay can't start endless threads)
};

// Connects to the relay and sends the magic (plus the mapper's id for a data connection). nullptr on failure.
static NETSOCKET RelayConnect(const std::string &Relay, const char *pMagic, uint32_t Id, bool WithId)
{
	NETADDR Addr;
	if(net_addr_from_str(&Addr, Relay.c_str()) != 0)
	{
		std::string Host = Relay;
		int Port = 8320;
		const size_t Colon = Host.rfind(':');
		if(Colon != std::string::npos)
		{
			Port = str_toint(Host.c_str() + Colon + 1);
			Host.resize(Colon);
		}
		if(Host.empty() || net_host_lookup(Host.c_str(), &Addr, NETTYPE_IPV4) != 0)
			return nullptr;
		Addr.port = Port;
	}
	if(Addr.port == 0)
		Addr.port = 8320;
	NETADDR BindAddr;
	mem_zero(&BindAddr, sizeof(BindAddr));
	BindAddr.type = Addr.type & (NETTYPE_IPV4 | NETTYPE_IPV6);
	NETSOCKET Socket = net_tcp_create(BindAddr);
	if(Socket == nullptr)
		return nullptr;
	if(net_tcp_connect(Socket, &Addr) != 0)
	{
		net_tcp_close(Socket);
		return nullptr;
	}
	uint8_t aHello[12];
	mem_copy(aHello, pMagic, 8);
	for(int i = 0; i < 4; i++)
		aHello[8 + i] = (Id >> (i * 8)) & 0xff;
	const int Size = WithId ? 12 : 8;
	if(net_tcp_send(Socket, aHello, Size) != Size)
	{
		net_tcp_close(Socket);
		return nullptr;
	}
	return Socket;
}

// What somebody may do, restored when the same name connects from the same IP.
struct SProfile
{
	int m_Flags = 0;
	std::set<std::string> m_Groups;
	std::map<std::string, std::vector<SEditArea>> m_Areas; // TexStudio: edit areas by map file name
	std::string m_Device; // TexStudio: the TexStudio id it was stored from (finds it again after a name or IP change)
};

struct SBan
{
	uint32_t m_Id;
	std::string m_Ip;
	std::string m_Name;
};

// Names come from the clients, in hex they can't add lines to the file.
static std::string ToHex(const std::string &Text)
{
	static const char *const pDigits = "0123456789abcdef";
	std::string Result;
	for(const unsigned char Char : Text)
	{
		Result += pDigits[Char >> 4];
		Result += pDigits[Char & 15];
	}
	return Result;
}

static std::string FromHex(const std::string &Hex)
{
	const auto &&Digit = [](char Char) {
		return Char >= 'a' ? Char - 'a' + 10 : Char - '0';
	};
	std::string Result;
	for(size_t i = 0; i + 1 < Hex.size(); i += 2)
		Result += (char)((Digit(Hex[i]) << 4) | Digit(Hex[i + 1]));
	return str_utf8_check(Result.c_str()) ? Result : std::string();
}

static std::vector<std::string> SplitWords(const std::string &Line)
{
	std::vector<std::string> vWords;
	size_t Pos = 0;
	while(Pos <= Line.size())
	{
		const size_t End = std::min(Line.find(' ', Pos), Line.size());
		vWords.push_back(Line.substr(Pos, End - Pos));
		Pos = End + 1;
	}
	return vWords;
}

static std::string AddressIp(const NETADDR &Addr)
{
	char aIp[NETADDR_MAXSTRSIZE];
	net_addr_str(&Addr, aIp, sizeof(aIp), false);
	return aIp;
}

// Stops the server together with the game that started it, also if the game crashed.
class CParentWatch
{
#if defined(CONF_FAMILY_WINDOWS)
	HANDLE m_Process = nullptr;
#endif
	int m_Pid = 0;

public:
	void Init(int Pid)
	{
		m_Pid = Pid;
#if defined(CONF_FAMILY_WINDOWS)
		if(Pid != 0)
			m_Process = OpenProcess(SYNCHRONIZE, FALSE, Pid);
#endif
	}

	bool IsGone() const
	{
		if(m_Pid == 0)
			return false;
#if defined(CONF_FAMILY_WINDOWS)
		return m_Process == nullptr || WaitForSingleObject(m_Process, 0) == WAIT_OBJECT_0;
#else
		return kill(m_Pid, 0) != 0 && errno == ESRCH;
#endif
	}
};

struct SClient
{
	NETSOCKET m_Socket = nullptr;
	NETADDR m_Addr;
	bool m_Authed = false;
	bool m_Drop = false;
	int64_t m_ConnectTime = 0;
	uint8_t m_aSalt[SALT_SIZE];

	int m_Id = -1;
	std::string m_Name;
	std::string m_Device; // TexStudio: random id of the person's TexStudio (empty: old client)
	std::string m_Instance; // TexStudio: random id of the running window
	bool m_GameRconSent = false; // TexStudio: the game server's rcon password was sent (the person is an admin)
	std::string m_Skin;
	int m_CustomColors = 0;
	uint32_t m_ColorBody = 0;
	uint32_t m_ColorFeet = 0;
	int m_Flags = 0;
	std::set<std::string> m_Groups;
	std::vector<SEditArea> m_vAreas; // TexStudio: rectangles of groups this client may edit
	std::pair<std::string, std::string> m_ProfileKey; // TexStudio: the saved profile it took (name, IP)

	std::vector<uint8_t> m_vReceive;
	std::deque<CFrame> m_Sending;
	size_t m_SendOffset = 0;
	size_t m_SendBacklog = 0;
	int64_t m_FrameSecond = 0; // TexStudio: frames counted per second (flood limit)
	int m_FramesThisSecond = 0;
};

struct SLogEntry
{
	uint32_t m_Seq;
	int m_Author;
	std::vector<uint8_t> m_vOp;
};

class CEditorServer
{
	SConfig m_Config;
	NETSOCKET m_Listen = nullptr;
	NETSOCKET m_Udp = nullptr;
	std::vector<std::unique_ptr<SClient>> m_vpClients;
	std::vector<uint8_t> m_vMap;
	std::vector<uint8_t> m_vPrevMap; // TexStudio: the snapshot before the current one (base for changed-block resyncs)
	std::vector<uint8_t> m_vSaved; // TexStudio: the map file as saved last (the base of the saves that send only changes)
	// TexStudio: block store: hash + data block layout of the map/saved/previous files, so changed-block
	// saves and resyncs assemble the standard .map from blocks the server already has
	struct SBlockStore
	{
		SHA256_DIGEST m_Hash = {};
		SDatafileLayout m_Layout;
		bool m_Valid = false;
	};
	SBlockStore m_MapStore, m_PrevStore, m_SavedStore;
	// TexStudio: the quads of every quad layer of m_vMap by (group, layer), read when a person with areas changes quads
	std::map<std::pair<int, int>, std::vector<uint8_t>> m_MapQuads;
	bool m_MapQuadsValid = false;
	std::map<std::string, int64_t> m_ContentCache; // TexStudio: exact MapContent counts by file hash (the decompress-everything check is expensive on big maps)

	void RefreshBlockStore(SBlockStore &Store, const std::vector<uint8_t> &vBytes)
	{
		Store = SBlockStore{};
		if(vBytes.empty())
			return;
		Store.m_Hash = sha256(vBytes.data(), vBytes.size());
		Store.m_Valid = ParseDatafileLayout(vBytes.data(), vBytes.size(), Store.m_Layout);
	}
	void SetMapBytes(const uint8_t *pData, size_t Size)
	{
		if(!m_vMap.empty())
		{
			m_vPrevMap = m_vMap;
			RefreshBlockStore(m_PrevStore, m_vPrevMap);
		}
		m_vMap.assign(pData, pData + Size);
		RefreshBlockStore(m_MapStore, m_vMap);
		m_MapQuadsValid = false;
	}
	const std::vector<uint8_t> *FindBaseByHash(const uint8_t *pHash) const
	{
		const std::pair<const std::vector<uint8_t> *, const SBlockStore *> aCandidates[] = {
			{&m_vSaved, &m_SavedStore}, {&m_vMap, &m_MapStore}, {&m_vPrevMap, &m_PrevStore}};
		for(const auto &[pBytes, pStore] : aCandidates)
			if(pStore->m_Valid && mem_comp(&pStore->m_Hash, pHash, sizeof(SHA256_DIGEST)) == 0)
				return pBytes;
		return nullptr;
	}
	std::vector<SLogEntry> m_vLog;
	std::vector<std::string> m_vGroupKeys;
	std::vector<std::pair<int, int>> m_vGameLayers; // TexStudio: (group, layer) of the game layers, sent by the editors
	uint32_t m_Epoch = 1;
	uint32_t m_Seq = 0;
	bool m_Stop = false;

	PROCESS m_GameProcess = INVALID_PROCESS;
	NETSOCKET m_EconSocket = nullptr;
	int m_EconPort = 0;
	char m_aEconPassword[33] = "";
	// TexStudio: the game server is asked for its map (server info, like the server browser) every 2 s: a map change in
	// the game (sv_map / change_map) is passed to the host
	NETSOCKET m_InfoSocket = nullptr;
	int64_t m_LastInfoRequest = 0;
	std::string m_GameMapNow; // the map the game server has loaded (sv_map name)

	static std::string QuoteArgument(const std::string &Value)
	{
		std::string Result = "\"";
		for(const char Character : Value)
		{
			if(Character == '"' || Character == '\\')
				Result += '\\';
			Result += Character;
		}
		return Result + "\"";
	}

	// The name for sv_map: the path below the maps folder without the extension. Empty if it isn't in a maps folder.
	static std::string GameMapName(std::string Path)
	{
		std::replace(Path.begin(), Path.end(), '\\', '/');
		const size_t Folder = Path.rfind("/maps/");
		if(Folder == std::string::npos || !str_endswith(Path.c_str(), ".map"))
			return std::string();
		return Path.substr(Folder + 6, Path.size() - Folder - 6 - 4);
	}

	void StartGameServer()
	{
		if(m_Config.m_GameBinary.empty() || !str_isallnum(m_Config.m_GameServer.c_str()))
			return;
		const std::string MapName = GameMapName(m_Config.m_SavePath);
		if(MapName.empty())
		{
			log_error(LOG_SCOPE, "No game server, the map is not in a maps folder: '%s'", m_Config.m_SavePath.c_str());
			return;
		}
		// the game server loads the file, also when the map was never saved
		if(!fs_is_file(m_Config.m_SavePath.c_str()))
		{
			IOHANDLE File = io_open(m_Config.m_SavePath.c_str(), IOFLAG_WRITE);
			if(File)
			{
				io_write(File, m_vMap.data(), m_vMap.size());
				io_close(File);
			}
		}

		const int GamePort = str_toint(m_Config.m_GameServer.c_str());
		m_EconPort = GamePort + 1000 <= 65535 ? GamePort + 1000 : GamePort - 1000;
		secure_random_password(m_aEconPassword, sizeof(m_aEconPassword), sizeof(m_aEconPassword) - 1);

		// TexStudio: "co-create" in the name marks it in DDNet's server list, TexStudio finds the editor server at the game port - 200
		std::string GameName = m_Config.m_Name;
		if(!str_find_nocase(GameName.c_str(), "co-create"))
			GameName += " [co-create]";
		const std::vector<std::string> vArguments = {
			"sv_port " + m_Config.m_GameServer,
			"sv_name " + QuoteArgument(GameName),
			"password " + QuoteArgument(m_Config.m_Password),
			"sv_rcon_password " + QuoteArgument(m_Config.m_GameRcon),
			m_Config.m_Register ? "sv_register 1" : "sv_register 0",
			"sv_test_cmds 1",
			m_Config.m_Practice ? "sv_practice_by_default 1" : "sv_practice_by_default 0",
			m_Config.m_StagedReload ? "sv_staged_map_reload 1" : "sv_staged_map_reload 0",
			"sv_staged_map_timeout " + std::to_string(std::clamp(m_Config.m_StagedTimeout, 1, 120)),
			"ec_bindaddr 127.0.0.1",
			"ec_port " + std::to_string(m_EconPort),
			"ec_password " + QuoteArgument(m_aEconPassword),
			"sv_map " + QuoteArgument(MapName),
		};
		std::vector<std::string> vMore = vArguments;
		if(m_Config.m_GameMaxClients > 0)
			vMore.push_back("sv_max_clients " + std::to_string(std::clamp(m_Config.m_GameMaxClients, 1, 128)));
		std::vector<const char *> vpArguments;
		for(const std::string &Argument : vMore)
			vpArguments.push_back(Argument.c_str());
		m_GameProcess = process_execute(m_Config.m_GameBinary.c_str(), EShellExecuteWindowState::BACKGROUND, vpArguments.data(), vpArguments.size());
		if(m_GameProcess == INVALID_PROCESS)
			log_error(LOG_SCOPE, "Failed to start the game server '%s'", m_Config.m_GameBinary.c_str());
		else
			log_info(LOG_SCOPE, "Started the game server on port %d with map '%s'", GamePort, MapName.c_str());
		m_GameMapNow = MapName;
	}

	void StopGameServer()
	{
		if(m_EconSocket != nullptr)
			net_tcp_close(m_EconSocket);
		m_EconSocket = nullptr;
		if(m_GameProcess != INVALID_PROCESS)
			process_kill(m_GameProcess);
		m_GameProcess = INVALID_PROCESS;
	}

	// sends a command to the external console of the game server this server started
	bool GameCommand(const std::string &Command)
	{
		if(m_GameProcess == INVALID_PROCESS)
			return false;
		// TexStudio: the game server allows ONE console connection per IP; closing the old one and connecting again at
		// once was refused while the game hadn't noticed the close yet, so every second save didn't reload. The logged in
		// connection is kept and used again (PumpEcon reads its output and notices when it is gone).
		if(m_EconSocket != nullptr)
		{
			const std::string Line = Command + "\n";
			if(net_tcp_send(m_EconSocket, Line.c_str(), Line.size()) == (int)Line.size())
				return true;
			net_tcp_close(m_EconSocket);
			m_EconSocket = nullptr;
		}

		NETADDR Address;
		char aAddress[32];
		str_format(aAddress, sizeof(aAddress), "127.0.0.1:%d", m_EconPort);
		if(net_addr_from_str(&Address, aAddress) != 0)
			return false;
		NETADDR BindAddr;
		mem_zero(&BindAddr, sizeof(BindAddr));
		BindAddr.type = NETTYPE_IPV4;
		NETSOCKET Socket = net_tcp_create(BindAddr);
		if(!Socket)
			return false;
		if(net_tcp_connect(Socket, &Address) != 0)
		{
			log_error(LOG_SCOPE, "Failed to reach the game server console");
			net_tcp_close(Socket);
			return false;
		}
		const std::string Lines = std::string(m_aEconPassword) + "\n" + Command + "\n";
		net_tcp_send(Socket, Lines.c_str(), Lines.size());
		net_set_non_blocking(Socket);
		m_EconSocket = Socket;
		return true;
	}

	// TexStudio: reads (and drops) what the game console sends, so its buffer never fills; a closed one is forgotten
	void PumpEcon()
	{
		if(m_EconSocket == nullptr)
			return;
		char aBuf[2048];
		for(int i = 0; i < 64; i++) // capped: a flooding console must not starve the server loop
		{
			const int Bytes = net_tcp_recv(m_EconSocket, aBuf, sizeof(aBuf));
			if(Bytes > 0)
				continue;
			if(Bytes < 0 && net_would_block())
				return;
			net_tcp_close(m_EconSocket);
			m_EconSocket = nullptr;
			return;
		}
	}

	// TexStudio: asks the own game server for its server info (no log on its side) and reads the map name from it
	void PumpGameInfo()
	{
		if(m_GameProcess == INVALID_PROCESS || !str_isallnum(m_Config.m_GameServer.c_str()))
			return;
		if(m_InfoSocket == nullptr)
		{
			NETADDR BindAddr = NETADDR_ZEROED;
			BindAddr.type = NETTYPE_IPV4;
			m_InfoSocket = net_udp_create(BindAddr);
			if(m_InfoSocket == nullptr)
				return;
		}
		if(Now() - m_LastInfoRequest >= 2)
		{
			m_LastInfoRequest = Now();
			NETADDR Addr;
			char aAddress[32];
			str_format(aAddress, sizeof(aAddress), "127.0.0.1:%s", m_Config.m_GameServer.c_str());
			// connless packet: 6 bytes header, then "\xff\xff\xff\xffgie3" and a token
			static const unsigned char s_aRequest[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 'g', 'i', 'e', '3', 0x07};
			if(net_addr_from_str(&Addr, aAddress) == 0)
				net_udp_send(m_InfoSocket, &Addr, s_aRequest, sizeof(s_aRequest));
		}
		NETADDR From;
		unsigned char *pData;
		int Size;
		while((Size = net_udp_recv(m_InfoSocket, &From, &pData)) >= 0)
		{
			// "inf3" then strings: token, version, name, map, ...
			if(Size < 14 || mem_comp(pData + 10, "inf3", 4) != 0 || From.ip[0] != 127)
				continue;
			const char *pCur = (const char *)pData + 14;
			const char *pEnd = (const char *)pData + Size;
			std::string aFields[4];
			int Field = 0;
			while(Field < 4 && pCur < pEnd)
			{
				const char *pZero = (const char *)memchr(pCur, 0, pEnd - pCur);
				if(pZero == nullptr)
					break;
				aFields[Field++] = std::string(pCur, pZero);
				pCur = pZero + 1;
			}
			if(Field < 4)
				continue;
			const std::string &MapName = aFields[3];
			if(MapName.empty() || MapName == m_GameMapNow || MapName.find("..") != std::string::npos)
				continue;
			m_GameMapNow = MapName;
			OnGameMapChanged(MapName);
		}
	}

	void OnGameMapChanged(const std::string &MapName)
	{
		std::string Path = m_Config.m_SavePath;
		std::replace(Path.begin(), Path.end(), '\\', '/');
		const size_t Folder = Path.rfind("/maps/");
		if(Folder == std::string::npos)
			return;
		Path = Path.substr(0, Folder + 6) + MapName + ".map";
		char aBuf[IO_MAX_PATH_LENGTH + 128];
		if(!fs_is_file(Path.c_str()))
		{
			str_format(aBuf, sizeof(aBuf), "The game server changed to the map %s, which isn't in the host's maps folder.", MapName.c_str());
			Notice(aBuf);
			return;
		}
		for(auto &pClient : m_vpClients)
		{
			if(pClient->m_Authed && !pClient->m_Drop && (pClient->m_Flags & FLAG_OWNER))
			{
				CEditorPacker Packer;
				Packer.AddStr(Path.c_str());
				Send(pClient.get(), MakeFrame(S_GAME_MAP, Packer));
				log_info(LOG_SCOPE, "The game server changed to the map '%s', the host saves and opens it", MapName.c_str());
				return;
			}
		}
		str_format(aBuf, sizeof(aBuf), "The game server changed to the map %s. Co-create follows when the host is here.", MapName.c_str());
		Notice(aBuf);
		m_GameMapNow.clear(); // asked again when the next map line comes
	}
	bool m_EverJoined = false;
	int64_t m_LastClientTime = 0;
	// TexStudio: online through the relay
	std::shared_ptr<SRelayQueue> m_pRelayQueue = std::make_shared<SRelayQueue>();
	NETSOCKET m_RelaySocket = nullptr;
	bool m_RelayConnecting = false;
	int64_t m_RelayRetryAt = 0;
	int64_t m_LastRelayInfo = 0;
	int m_RelayPort = 0;
	bool m_RelayNoticePending = false;
	std::vector<uint8_t> m_vRelayReceive;
	std::vector<uint8_t> m_vRelaySend;
	std::string m_ActiveRelay; // the relay the control connection goes to; data connections go there too

	// The relay setting can hold several addresses (comma separated): all are tried at once, the first that connects is used.
	void StartRelayControl()
	{
		std::vector<std::string> vRelays;
		const char *pList = m_Config.m_Relay.c_str();
		char aEntry[128];
		while((pList = str_next_token(pList, ",", aEntry, sizeof(aEntry))) != nullptr)
		{
			if(aEntry[0] != '\0')
				vRelays.emplace_back(aEntry);
		}
		if(vRelays.empty())
		{
			m_RelayRetryAt = Now() + RELAY_RETRY_SECONDS;
			return;
		}
		m_RelayConnecting = true;
		std::shared_ptr<SRelayQueue> pQueue = m_pRelayQueue;
		uint64_t Generation;
		{
			std::lock_guard<std::mutex> Lock(pQueue->m_Mutex);
			Generation = ++pQueue->m_Generation;
			pQueue->m_ControlTries = vRelays.size();
		}
		for(const std::string &Relay : vRelays)
		{
			std::thread([pQueue, Relay, Generation]() {
				NETSOCKET Socket = RelayConnect(Relay, RELAY_CONTROL_MAGIC, 0, false);
				std::lock_guard<std::mutex> Lock(pQueue->m_Mutex);
				if(Generation != pQueue->m_Generation || pQueue->m_ControlTries <= 0)
				{
					// another relay answered first (or this try is old)
					if(Socket != nullptr)
						net_tcp_close(Socket);
					return;
				}
				pQueue->m_ControlTries--;
				if(Socket != nullptr)
				{
					pQueue->m_Control = Socket;
					pQueue->m_ControlRelay = Relay;
					pQueue->m_ControlTries = 0;
					pQueue->m_ControlDone = true;
				}
				else if(pQueue->m_ControlTries == 0)
					pQueue->m_ControlDone = true; // none answered
			}).detach();
		}
	}

	// TexStudio: random number of this room, sent with the discovery answers
	uint32_t m_RoomId = 0;
	uint32_t RoomId()
	{
		while(m_RoomId == 0)
			secure_random_fill(&m_RoomId, sizeof(m_RoomId));
		return m_RoomId;
	}

	void QueueRelayInfo()
	{
		CEditorPacker Packer;
		Packer.AddU8(1);
		Packer.AddU8(m_Config.m_Password.empty() ? 0 : 1);
		Packer.AddU8(NumAuthed());
		Packer.AddU8(MaxClients());
		Packer.AddStr(m_Config.m_Name.c_str());
		Packer.AddU32(RoomId());
		const size_t Size = Packer.m_vData.size();
		m_vRelaySend.push_back(Size & 0xff);
		m_vRelaySend.push_back(Size >> 8);
		m_vRelaySend.insert(m_vRelaySend.end(), Packer.m_vData.begin(), Packer.m_vData.end());
	}

	void CloseRelay()
	{
		if(m_RelaySocket != nullptr)
			net_tcp_close(m_RelaySocket);
		m_RelaySocket = nullptr;
		m_vRelayReceive.clear();
		m_vRelaySend.clear();
		if(m_RelayPort != 0)
			log_info(LOG_SCOPE, "Lost the connection to the relay");
		m_RelayPort = 0;
		m_RelayRetryAt = Now() + RELAY_RETRY_SECONDS;
	}

	bool PumpRelay()
	{
		if(m_Config.m_Relay.empty())
			return false;
		bool Activity = false;
		std::vector<std::pair<NETSOCKET, NETADDR>> vData;
		{
			std::lock_guard<std::mutex> Lock(m_pRelayQueue->m_Mutex);
			if(m_pRelayQueue->m_ControlDone)
			{
				m_pRelayQueue->m_ControlDone = false;
				m_RelayConnecting = false;
				m_RelaySocket = m_pRelayQueue->m_Control;
				m_pRelayQueue->m_Control = nullptr;
				m_ActiveRelay = m_pRelayQueue->m_ControlRelay;
				if(m_RelaySocket == nullptr)
					m_RelayRetryAt = Now() + RELAY_RETRY_SECONDS;
				else
				{
					net_set_non_blocking(m_RelaySocket);
					net_tcp_set_nodelay(m_RelaySocket);
					m_LastRelayInfo = 0;
				}
			}
			vData.swap(m_pRelayQueue->m_vData);
		}
		// a mapper who came through the relay is a client like the others
		for(auto &[Socket, Addr] : vData)
		{
			if(AllowConnection(Addr, true))
				AddClient(Socket, Addr);
			else
				net_tcp_close(Socket);
			Activity = true;
		}
		if(m_RelaySocket == nullptr)
		{
			if(!m_RelayConnecting && Now() >= m_RelayRetryAt)
				StartRelayControl();
			return Activity;
		}
		if(Now() - m_LastRelayInfo >= RELAY_INFO_SECONDS)
		{
			m_LastRelayInfo = Now();
			QueueRelayInfo();
		}
		while(!m_vRelaySend.empty())
		{
			const int Bytes = net_tcp_send(m_RelaySocket, m_vRelaySend.data(), m_vRelaySend.size());
			if(Bytes > 0)
				m_vRelaySend.erase(m_vRelaySend.begin(), m_vRelaySend.begin() + Bytes);
			else if(Bytes < 0 && !net_would_block())
			{
				CloseRelay();
				return Activity;
			}
			else
				break;
		}
		uint8_t aBuf[1024];
		while(true)
		{
			const int Bytes = net_tcp_recv(m_RelaySocket, aBuf, sizeof(aBuf));
			if(Bytes > 0)
			{
				m_vRelayReceive.insert(m_vRelayReceive.end(), aBuf, aBuf + Bytes);
				Activity = true;
			}
			else if(Bytes == 0 || !net_would_block())
			{
				CloseRelay();
				return Activity;
			}
			else
				break;
		}
		while(m_vRelayReceive.size() >= 2)
		{
			const size_t Size = m_vRelayReceive[0] | (m_vRelayReceive[1] << 8);
			if(m_vRelayReceive.size() < 2 + Size)
				break;
			const std::vector<uint8_t> Body(m_vRelayReceive.begin() + 2, m_vRelayReceive.begin() + 2 + Size);
			m_vRelayReceive.erase(m_vRelayReceive.begin(), m_vRelayReceive.begin() + 2 + Size);
			if(Body.size() >= 3 && Body[0] == 2)
			{
				m_RelayPort = Body[1] | (Body[2] << 8);
				if(m_RelayPort == 0)
				{
					log_info(LOG_SCOPE, "The relay has no room free");
					CloseRelay();
					m_RelayRetryAt = Now() + 60;
					return Activity;
				}
				// newer relays add the IP they see this computer from (the host's internet IP)
				if(Body.size() >= 7)
				{
					char aIp[32];
					str_format(aIp, sizeof(aIp), "%d.%d.%d.%d", Body[3], Body[4], Body[5], Body[6]);
					m_HostIps.insert(aIp);
				}
				log_info(LOG_SCOPE, "Online through the relay %s on port %d", m_ActiveRelay.c_str(), m_RelayPort);
				m_RelayNoticePending = true;
			}
			else if(Body.size() >= 11 && Body[0] == 4)
			{
				const uint32_t Id = Body[1] | (Body[2] << 8) | (Body[3] << 16) | ((uint32_t)Body[4] << 24);
				NETADDR Addr;
				mem_zero(&Addr, sizeof(Addr));
				Addr.type = NETTYPE_IPV4;
				mem_copy(Addr.ip, Body.data() + 5, 4);
				Addr.port = Body[9] | (Body[10] << 8);
				std::shared_ptr<SRelayQueue> pQueue = m_pRelayQueue;
				{
					std::lock_guard<std::mutex> Lock(pQueue->m_Mutex);
					if(pQueue->m_DataConnecting >= MAX_RELAY_DATA_CONNECTING || !AllowConnection(Addr, false))
						continue;
					pQueue->m_DataConnecting++;
				}
				const std::string Relay = m_ActiveRelay;
				std::thread([pQueue, Relay, Id, Addr]() {
					NETSOCKET Socket = RelayConnect(Relay, RELAY_DATA_MAGIC, Id, true);
					std::lock_guard<std::mutex> Lock(pQueue->m_Mutex);
					pQueue->m_DataConnecting--;
					if(Socket != nullptr)
						pQueue->m_vData.emplace_back(Socket, Addr);
				}).detach();
			}
		}
		if(m_RelayNoticePending && NumAuthed() > 0)
		{
			m_RelayNoticePending = false;
			Notice("Your co-create server is online: everyone with TexStudio sees it in the co-create list.");
		}
		return Activity;
	}

	int64_t m_StartTime = 0;
	int64_t m_LastParentCheck = 0;
	CParentWatch m_ParentWatch;
	std::map<std::pair<std::string, std::string>, SProfile> m_Profiles; // by name and IP
	SZoneSettings m_Zone; // TexStudio: auto zones for new people (off by default, saved in the profiles file)
	// TexStudio: tune_zone numbers taken by people who aren't admins (map file name -> zone number -> person) and how many
	// tune_zone lines each one added (limit TUNE_LINES_PER_PERSON); saved in the profiles file
	std::map<std::string, std::map<int, std::string>> m_TuneOwners;
	std::map<std::pair<std::string, std::string>, int> m_TuneCount;
	static constexpr int TUNE_LINES_PER_PERSON = 50;
	std::vector<SBan> m_vBans;
	uint32_t m_NextBanId = 1;

	// TexStudio: too many connections or wrong passwords from one IP block it for a while
	static constexpr int MAX_CONNECTIONS_PER_IP = 2; // TexStudio: one internet IP
	static constexpr int MAX_HOST_IP_CONNECTIONS = 8; // the host's own internet IP (people in the host's home through the relay)
	static constexpr int MAX_CONNECTS_PER_MINUTE = 60;
	static constexpr int MAX_WRONG_PASSWORDS = 5;
	static constexpr int64_t WRONG_PASSWORD_WINDOW_SECONDS = 600;
	static constexpr int64_t BLOCK_SECONDS = 300;
	struct SIpGuard
	{
		int m_Connects = 0;
		int64_t m_ConnectWindow = 0;
		int m_WrongPasswords = 0;
		int64_t m_FirstWrong = 0;
		int64_t m_BlockedUntil = 0;
		int m_Discovery = 0;
		int64_t m_DiscoveryWindow = 0;
	};
	int64_t m_LastGuardPrune = 0;
	int64_t m_DiscoverySecond = 0;
	int m_DiscoveryThisSecond = 0;

	void Block(const std::string &Ip, const char *pWhy)
	{
		if(IsLoopback(Ip))
			return;
		m_IpGuards[Ip].m_BlockedUntil = Now() + BLOCK_SECONDS;
		log_info(LOG_SCOPE, "Blocked %s for %d s: %s", Ip.c_str(), (int)BLOCK_SECONDS, pWhy);
	}

	// TexStudio: too many connections from one IP: refused, and a flood blocks the IP (Count = counts as a new connect)
	bool AllowConnection(const NETADDR &Addr, bool Count)
	{
		const std::string Ip = AddressIp(Addr);
		if(IsLoopback(Ip))
			return true;
		SIpGuard &Guard = m_IpGuards[Ip];
		if(Count)
		{
			if(Now() - Guard.m_ConnectWindow >= 60)
			{
				Guard.m_ConnectWindow = Now();
				Guard.m_Connects = 0;
			}
			if(++Guard.m_Connects > MAX_CONNECTS_PER_MINUTE && Guard.m_BlockedUntil <= Now())
				Block(Ip, "too many connections");
		}
		const int Open = std::count_if(m_vpClients.begin(), m_vpClients.end(), [&](const std::unique_ptr<SClient> &pOther) {
			return !pOther->m_Drop && AddressIp(pOther->m_Addr) == Ip;
		});
		return Guard.m_BlockedUntil <= Now() && Open < (m_HostIps.count(Ip) ? MAX_HOST_IP_CONNECTIONS : MAX_CONNECTIONS_PER_IP);
	}

	void PruneGuards()
	{
		if(Now() - m_LastGuardPrune < 60)
			return;
		m_LastGuardPrune = Now();
		for(auto It = m_IpGuards.begin(); It != m_IpGuards.end();)
		{
			const SIpGuard &G = It->second;
			if(G.m_BlockedUntil <= Now() && Now() - G.m_ConnectWindow >= 60 && Now() - G.m_DiscoveryWindow >= 10 && (G.m_WrongPasswords == 0 || Now() - G.m_FirstWrong >= WRONG_PASSWORD_WINDOW_SECONDS))
				It = m_IpGuards.erase(It);
			else
				++It;
		}
	}
	std::map<std::string, SIpGuard> m_IpGuards;
	std::set<std::string> m_HostIps; // TexStudio: the host's internet IP (told by the relay, or the owner's connection)
	SIpGuard m_LoopbackGuard; // this computer (the host) is never blocked
	// this computer and the home network (192.168.x.x, 10.x.x.x, 172.16-31.x.x) are never limited
	static bool IsLoopback(const std::string &Ip)
	{
		if(Ip == "127.0.0.1" || Ip == "::1" || Ip == "::ffff:127.0.0.1")
			return true;
		const std::string V4 = str_startswith(Ip.c_str(), "::ffff:") ? Ip.substr(7) : Ip;
		if(str_startswith(V4.c_str(), "192.168.") || str_startswith(V4.c_str(), "10."))
			return true;
		int a = 0, b = 0;
		return sscanf(V4.c_str(), "%d.%d.", &a, &b) == 2 && a == 172 && b >= 16 && b <= 31;
	}

	static int64_t Now()
	{
		return std::chrono::duration_cast<std::chrono::seconds>(time_get_nanoseconds()).count();
	}

	SClient *FindClient(int Id)
	{
		for(auto &pClient : m_vpClients)
			if(pClient->m_Authed && !pClient->m_Drop && pClient->m_Id == Id)
				return pClient.get();
		return nullptr;
	}

	int MaxClients() const { return std::clamp(m_Config.m_MaxClients, 1, (int)MAX_EDITOR_CLIENTS); }

	int NumAuthed() const
	{
		return std::count_if(m_vpClients.begin(), m_vpClients.end(), [](const auto &pClient) { return pClient->m_Authed && !pClient->m_Drop; });
	}

	void Send(SClient *pClient, const CFrame &pFrame)
	{
		// TexStudio: a client that doesn't read keeps everything sent to it in memory: dropped instead
		if(pClient->m_SendBacklog + pFrame->size() > MAX_SEND_BACKLOG)
		{
			pClient->m_Drop = true;
			return;
		}
		pClient->m_Sending.push_back(pFrame);
		pClient->m_SendBacklog += pFrame->size();
	}

	void Broadcast(const CFrame &pFrame, const SClient *pExcept = nullptr)
	{
		for(auto &pClient : m_vpClients)
			if(pClient->m_Authed && !pClient->m_Drop && pClient.get() != pExcept)
				Send(pClient.get(), pFrame);
	}

	// TexStudio: how much is in a map: blocks in all tile layers (game and design) + quads; -1 = can't be read
	int64_t MapContent(const uint8_t *pData, size_t Size)
	{
		if(Size < 4 || (mem_comp(pData, "DATA", 4) != 0 && mem_comp(pData, "ATAD", 4) != 0))
			return -1;
		static IStorage *s_pStorage = nullptr;
		if(s_pStorage == nullptr)
		{
			const char *apArgs[] = {"DDNet-EditorServer"};
			s_pStorage = CreateStorage(IStorage::EInitializationType::BASIC, 1, apArgs);
			if(s_pStorage == nullptr)
				return -1;
		}
		char aCwd[IO_MAX_PATH_LENGTH];
		if(fs_getcwd(aCwd, sizeof(aCwd)) == nullptr)
			return -1;
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "%s/content_check_%d.tmp", aCwd, process_id());
		IOHANDLE File = io_open(aPath, IOFLAG_WRITE);
		if(!File)
			return -1;
		const bool Written = io_write(File, pData, Size) == Size;
		io_close(File);
		int64_t Count = -1;
		CDataFileReader Reader;
		if(Written && Reader.Open(s_pStorage, aPath, IStorage::TYPE_ABSOLUTE))
		{
			Count = 0;
			int Start, Num;
			Reader.GetType(MAPITEMTYPE_LAYER, &Start, &Num);
			for(int i = 0; i < Num; i++)
			{
				const CMapItemLayer *pLayer = static_cast<const CMapItemLayer *>(Reader.GetItem(Start + i));
				if(pLayer == nullptr)
					continue;
				if(pLayer->m_Type == LAYERTYPE_QUADS)
				{
					Count += static_cast<const CMapItemLayerQuads *>(Reader.GetItem(Start + i))->m_NumQuads;
					continue;
				}
				if(pLayer->m_Type != LAYERTYPE_TILES)
					continue;
				const CMapItemLayerTilemap_v2 *pTiles = static_cast<const CMapItemLayerTilemap_v2 *>(Reader.GetItem(Start + i));
				const CTile *pTile = static_cast<const CTile *>(Reader.GetData(pTiles->m_Data));
				const int Bytes = Reader.GetDataSize(pTiles->m_Data);
				if(pTile == nullptr)
					continue;
				const bool Skips = pTiles->m_Version >= 4;
				for(int t = 0; t < Bytes / (int)sizeof(CTile); t++)
					if(pTile[t].m_Index != 0)
						Count += 1 + (Skips ? pTile[t].m_Skip : 0);
				Reader.UnloadData(pTiles->m_Data);
			}
			Reader.Close();
		}
		fs_remove(aPath);
		return Count;
	}

	// TexStudio: cheap content proxy from the datafile layout alone (compressed tile-block bytes +
	// quads): an emptied map's tile layers compress to almost nothing, so this separates "normal
	// save" from "suspicious" without decompressing hundreds of MB on the only server thread.
	// -1 = can't be read.
	int64_t MapContentProxy(const uint8_t *pData, size_t Size)
	{
		SDatafileLayout Layout;
		if(!ParseDatafileLayout(pData, Size, Layout))
			return -1;
		const auto &&U32 = [&](size_t Offset) -> uint32_t {
			return (uint32_t)pData[Offset] | ((uint32_t)pData[Offset + 1] << 8) | ((uint32_t)pData[Offset + 2] << 16) | ((uint32_t)pData[Offset + 3] << 24);
		};
		const size_t ItemOffsets = 36 + (size_t)Layout.m_NumItemTypes * 12;
		const size_t ItemStart = Layout.m_PrefixSize - Layout.m_ItemSize;
		int64_t Proxy = 0;
		for(uint32_t i = 0; i < Layout.m_NumItems; i++)
		{
			const size_t Offset = ItemStart + U32(ItemOffsets + (size_t)i * 4);
			if(Offset + 8 > Layout.m_PrefixSize)
				return -1;
			const uint32_t TypeAndId = U32(Offset);
			const uint32_t ItemSize = U32(Offset + 4);
			if(Offset + 8 + ItemSize > Layout.m_PrefixSize)
				return -1;
			if((TypeAndId >> 16) != MAPITEMTYPE_LAYER || ItemSize < 12)
				continue;
			const int LayerType = (int)U32(Offset + 8 + 4);
			if(LayerType == LAYERTYPE_QUADS && ItemSize >= 24)
				Proxy += (int64_t)U32(Offset + 8 + 16) * 16; // m_NumQuads
			else if(LayerType == LAYERTYPE_TILES && ItemSize >= 60)
			{
				const int DataIndex = (int)U32(Offset + 8 + 56); // CMapItemLayerTilemap_v2::m_Data
				if(DataIndex >= 0 && DataIndex < (int)Layout.m_vBlocks.size())
					Proxy += (int64_t)Layout.m_vBlocks[DataIndex].second;
			}
		}
		return Proxy;
	}

	int64_t MapContentCached(const uint8_t *pData, size_t Size)
	{
		char aHash[SHA256_MAXSTRSIZE];
		sha256_str(sha256(pData, Size), aHash, sizeof(aHash));
		const auto It = m_ContentCache.find(aHash);
		if(It != m_ContentCache.end())
			return It->second;
		const int64_t Count = MapContent(pData, Size);
		if(m_ContentCache.size() > 64)
			m_ContentCache.clear();
		m_ContentCache[aHash] = Count;
		return Count;
	}

	// TexStudio: a save or a whole-map upload that would delete almost everything is refused (an editor that got an
	// empty or broken map once sent it and the server's map was gone). Returns true when refused.
	bool RefuseEmptying(SClient *pClient, const std::vector<uint8_t> &vOld, const uint8_t *pNew, size_t NewSize, const char *pWhat)
	{
		if(vOld.empty())
			return false;
		// fast path: layout proxy only, no decompression (the exact count below decompresses every
		// tile layer of both maps and blocked co-create for seconds on big maps)
		const int64_t OldProxy = MapContentProxy(vOld.data(), vOld.size());
		const int64_t NewProxy = MapContentProxy(pNew, NewSize);
		if(OldProxy >= 0 && NewProxy >= 0 && (OldProxy < 4096 || NewProxy * 10 >= OldProxy))
			return false;
		const int64_t Old = MapContentCached(vOld.data(), vOld.size());
		if(Old < 50)
			return false; // nothing much to lose (or an old map that can't be read)
		const int64_t New = MapContentCached(pNew, NewSize);
		if(New >= 0 && New * 10 >= Old)
			return false;
		char aBuf[512];
		str_format(aBuf, sizeof(aBuf), "%s refused: it would delete almost the whole map (%lld blocks and quads now, %lld after). If your editor shows the map empty, leave and join again.", pWhat, (long long)Old, (long long)(New < 0 ? 0 : New));
		log_warn(LOG_SCOPE, "%s (%s)", aBuf, pClient->m_Name.c_str());
		CEditorPacker Packer;
		Packer.AddStr(aBuf);
		Send(pClient, MakeFrame(S_NOTICE, Packer));
		return true;
	}

	void Notice(const char *pText)
	{
		log_info(LOG_SCOPE, "%s", pText);
		CEditorPacker Packer;
		Packer.AddStr(pText);
		Broadcast(MakeFrame(S_NOTICE, Packer));
	}

	void Reject(SClient *pClient, const char *pReason)
	{
		CEditorPacker Packer;
		Packer.AddStr(pReason);
		Send(pClient, MakeFrame(S_REJECT, Packer));
		pClient->m_Authed = false;
		pClient->m_Drop = true;
	}

	static void AddGroups(CEditorPacker &Packer, const std::vector<std::string> &vGroups)
	{
		Packer.AddU16(vGroups.size());
		for(const std::string &Group : vGroups)
			Packer.AddStr(Group.c_str());
	}

	static bool ReadGroups(CEditorUnpacker &Unpacker, std::vector<std::string> &vGroups)
	{
		const int Num = Unpacker.GetU16();
		if(Num > MAX_GROUPS)
			return false;
		vGroups.clear();
		for(int i = 0; i < Num; i++)
			vGroups.push_back(Unpacker.GetStr(NAME_LENGTH));
		return !Unpacker.Error();
	}

	void BroadcastRoster()
	{
		CEditorPacker Packer;
		Packer.AddU8(NumAuthed());
		for(auto &pClient : m_vpClients)
		{
			if(!pClient->m_Authed || pClient->m_Drop)
				continue;
			Packer.AddU8(pClient->m_Id);
			Packer.AddStr(pClient->m_Name.c_str());
			Packer.AddStr(pClient->m_Skin.c_str());
			Packer.AddU8(pClient->m_CustomColors);
			Packer.AddU32(pClient->m_ColorBody);
			Packer.AddU32(pClient->m_ColorFeet);
			Packer.AddU8(pClient->m_Flags);
			Packer.AddU16(pClient->m_Groups.size());
			for(const std::string &Group : pClient->m_Groups)
				Packer.AddStr(Group.c_str());
			AddAreas(Packer, pClient->m_vAreas);
		}
		AddGroups(Packer, m_vGroupKeys);
		AddZoneSettings(Packer, m_Zone);
		// all zones of this map, also of people who are not here (shown on the map, the host makes room for them)
		std::vector<SZoneRef> vZones = AllZones();
		vZones.resize(std::min<size_t>(vZones.size(), 1000));
		Packer.AddU16(vZones.size());
		for(const SZoneRef &Zone : vZones)
		{
			const SEditArea &Area = Zone.Area();
			Packer.AddStr(Zone.m_Person.c_str());
			Packer.AddU32(Area.m_X0);
			Packer.AddU32(Area.m_Y0);
			Packer.AddU32(Area.m_X1);
			Packer.AddU32(Area.m_Y1);
		}
		// TexStudio: tune_zone numbers taken by people (u16 num, {u8 number, str person})
		{
			const auto Owners = m_TuneOwners.find(CurrentMapName());
			const size_t Num = Owners == m_TuneOwners.end() ? 0 : Owners->second.size();
			Packer.AddU16(Num);
			if(Num > 0)
				for(const auto &[Number, Person] : Owners->second)
				{
					Packer.AddU8(Number);
					Packer.AddStr(Person.c_str());
				}
		}
		Broadcast(MakeFrame(S_ROSTER, Packer));
	}

	void SendMapState(SClient *pClient, const uint8_t *pBaseHash = nullptr)
	{
		CEditorPacker Packer;
		Packer.AddU32(m_Epoch);
		Packer.AddU32(m_vLog.empty() ? m_Seq : m_vLog.front().m_Seq - 1);
		// TexStudio: a resyncing client that already has an older snapshot gets only the changed data
		// blocks; anything else (join, unknown base, no saving) gets the whole snapshot as before
		bool SentBlocks = false;
		if(pBaseHash != nullptr && m_MapStore.m_Valid)
		{
			const std::vector<uint8_t> *pBase = FindBaseByHash(pBaseHash);
			if(pBase != nullptr && pBase != &m_vMap)
			{
				CEditorPacker Blocks;
				Blocks.AddU32(m_Epoch);
				Blocks.AddU32(m_vLog.empty() ? m_Seq : m_vLog.front().m_Seq - 1);
				Blocks.AddRaw(pBaseHash, sizeof(SHA256_DIGEST));
				Blocks.AddRaw(m_MapStore.m_Hash.data, sizeof(SHA256_DIGEST));
				if(AddChangedBlocks(Blocks, pBase->data(), pBase->size(), m_vMap.data(), m_vMap.size()) &&
					Blocks.m_vData.size() < m_vMap.size())
				{
					Send(pClient, MakeFrame(S_SNAPSHOT_BLOCKS, Blocks));
					SentBlocks = true;
				}
			}
		}
		if(!SentBlocks)
			Send(pClient, MakeFrame(S_SNAPSHOT, Packer.m_vData.data(), Packer.m_vData.size(), m_vMap.data(), m_vMap.size()));
		for(const SLogEntry &Entry : m_vLog)
			Send(pClient, MakeOpFrame(Entry));
	}

	CFrame MakeOpFrame(const SLogEntry &Entry) const
	{
		CEditorPacker Packer;
		Packer.AddU32(m_Epoch);
		Packer.AddU32(Entry.m_Seq);
		Packer.AddU8(Entry.m_Author);
		return MakeFrame(S_OP, Packer.m_vData.data(), Packer.m_vData.size(), Entry.m_vOp.data(), Entry.m_vOp.size());
	}

	void LoadProfiles()
	{
		if(m_Config.m_ProfilesFile.empty())
			return;
		IOHANDLE File = io_open(m_Config.m_ProfilesFile.c_str(), IOFLAG_READ);
		if(!File)
			return;
		char *pContent = io_read_all_str(File);
		io_close(File);
		if(!pContent)
			return;

		const char *pLine = pContent;
		while(pLine && *pLine)
		{
			const char *pEnd = str_find(pLine, "\n");
			const std::vector<std::string> vWords = SplitWords(pEnd ? std::string(pLine, pEnd - pLine) : std::string(pLine));
			pLine = pEnd ? pEnd + 1 : nullptr;
			if(vWords[0] == "profile" && vWords.size() >= 4)
			{
				SProfile Profile;
				Profile.m_Flags = WithAdminRights(str_toint(vWords[2].c_str()) & PERM_MASK);
				for(size_t i = 4; i < vWords.size(); i++)
					Profile.m_Groups.insert(FromHex(vWords[i]));
				m_Profiles[{FromHex(vWords[3]), vWords[1]}] = std::move(Profile);
			}
			else if(vWords[0] == "area" && vWords.size() == 9)
			{
				// TexStudio: area <ip> <name hex> <map hex> <group hex> x0 y0 x1 y1
				std::vector<SEditArea> &vAreas = m_Profiles[{FromHex(vWords[2]), vWords[1]}].m_Areas[FromHex(vWords[3])];
				if(vAreas.size() < (size_t)MAX_AREAS)
					vAreas.push_back({FromHex(vWords[4]), str_toint(vWords[5].c_str()), str_toint(vWords[6].c_str()), str_toint(vWords[7].c_str()), str_toint(vWords[8].c_str())});
			}
			else if(vWords[0] == "device" && vWords.size() == 4)
			{
				// TexStudio: device <ip> <name hex> <id hex>
				m_Profiles[{FromHex(vWords[2]), vWords[1]}].m_Device = FromHex(vWords[3]);
			}
			else if(vWords[0] == "tuneowner" && vWords.size() == 4)
			{
				// TexStudio: tuneowner <map hex> <zone number> <name hex>
				m_TuneOwners[FromHex(vWords[1])][str_toint(vWords[2].c_str())] = FromHex(vWords[3]);
			}
			else if(vWords[0] == "tunecount" && vWords.size() == 4)
			{
				// TexStudio: tunecount <map hex> <name hex> <lines>
				m_TuneCount[{FromHex(vWords[1]), FromHex(vWords[2])}] = str_toint(vWords[3].c_str());
			}
			else if(vWords[0] == "zone" && vWords.size() >= 6 && vWords.size() <= 10)
			{
				// TexStudio: zone <on> <width> <height> <x> <y> [any tele numbers] [Everyone: all layers] [Everyone: spawns] [tune mode]
				m_Zone.m_TuneMode = vWords.size() >= 10 ? std::clamp(str_toint(vWords[9].c_str()), 0, 2) : 0;
				m_Zone.m_AnyTele = vWords.size() >= 7 && str_toint(vWords[6].c_str()) != 0;
				m_Zone.m_EveryoneAll = vWords.size() >= 8 && str_toint(vWords[7].c_str()) != 0;
				m_Zone.m_EveryoneSpawns = vWords.size() >= 9 && str_toint(vWords[8].c_str()) != 0;
				m_Zone.m_On = str_toint(vWords[1].c_str()) != 0;
				m_Zone.m_W = std::clamp(str_toint(vWords[2].c_str()), 10, 10000);
				m_Zone.m_H = std::clamp(str_toint(vWords[3].c_str()), 10, 10000);
				m_Zone.m_X = std::clamp(str_toint(vWords[4].c_str()), 0, 100000);
				m_Zone.m_Y = std::clamp(str_toint(vWords[5].c_str()), 0, 100000);
			}
			else if(vWords[0] == "ban" && vWords.size() == 3)
			{
				m_vBans.push_back({m_NextBanId++, vWords[1], FromHex(vWords[2])});
			}
		}
		free(pContent);
	}

	void SaveProfiles() const
	{
		if(m_Config.m_ProfilesFile.empty())
			return;
		const std::string TmpPath = m_Config.m_ProfilesFile + ".tmp";
		IOHANDLE File = io_open(TmpPath.c_str(), IOFLAG_WRITE);
		if(!File)
		{
			log_warn(LOG_SCOPE, "Failed to write '%s'", TmpPath.c_str());
			return;
		}
		std::string Content;
		for(const auto &[Key, Profile] : m_Profiles)
		{
			Content += "profile " + Key.second + " " + std::to_string(Profile.m_Flags) + " " + ToHex(Key.first);
			for(const std::string &Group : Profile.m_Groups)
				Content += " " + ToHex(Group);
			Content += "\n";
			if(!Profile.m_Device.empty())
				Content += "device " + Key.second + " " + ToHex(Key.first) + " " + ToHex(Profile.m_Device) + "\n";
			for(const auto &[MapName, vAreas] : Profile.m_Areas)
				for(const SEditArea &Area : vAreas)
					Content += "area " + Key.second + " " + ToHex(Key.first) + " " + ToHex(MapName) + " " + ToHex(Area.m_Group) + " " + std::to_string(Area.m_X0) + " " + std::to_string(Area.m_Y0) + " " + std::to_string(Area.m_X1) + " " + std::to_string(Area.m_Y1) + "\n";
		}
		Content += "zone " + std::to_string(m_Zone.m_On ? 1 : 0) + " " + std::to_string(m_Zone.m_W) + " " + std::to_string(m_Zone.m_H) + " " + std::to_string(m_Zone.m_X) + " " + std::to_string(m_Zone.m_Y) + " " + std::to_string(m_Zone.m_AnyTele ? 1 : 0) + " " + std::to_string(m_Zone.m_EveryoneAll ? 1 : 0) + " " + std::to_string(m_Zone.m_EveryoneSpawns ? 1 : 0) + " " + std::to_string(m_Zone.m_TuneMode) + "\n";
		for(const auto &[MapName, Owners] : m_TuneOwners)
			for(const auto &[Number, Person] : Owners)
				Content += "tuneowner " + ToHex(MapName) + " " + std::to_string(Number) + " " + ToHex(Person) + "\n";
		for(const auto &[Key, Count] : m_TuneCount)
			if(Count > 0)
				Content += "tunecount " + ToHex(Key.first) + " " + ToHex(Key.second) + " " + std::to_string(Count) + "\n";
		for(const SBan &Ban : m_vBans)
			Content += "ban " + Ban.m_Ip + " " + ToHex(Ban.m_Name) + "\n";
		const bool Written = io_write(File, Content.data(), Content.size()) == Content.size();
		if(io_close(File) != 0 || !Written)
		{
			log_warn(LOG_SCOPE, "Failed to write '%s'", TmpPath.c_str());
			return;
		}
		if(fs_is_file(m_Config.m_ProfilesFile.c_str()) && fs_remove(m_Config.m_ProfilesFile.c_str()) != 0)
			log_warn(LOG_SCOPE, "Failed to replace '%s'", m_Config.m_ProfilesFile.c_str());
		if(fs_rename(TmpPath.c_str(), m_Config.m_ProfilesFile.c_str()) != 0)
			log_warn(LOG_SCOPE, "Failed to replace '%s'", m_Config.m_ProfilesFile.c_str());
	}

	void SendBans(SClient *pClient)
	{
		// the IPs stay on the server, also admins only see the names
		CEditorPacker Packer;
		if(pClient->m_Flags & PERM_ADMIN)
		{
			const int Num = std::min<int>(m_vBans.size(), MAX_LISTED_BANS);
			Packer.AddU8(Num);
			for(int i = 0; i < Num; i++)
			{
				Packer.AddU32(m_vBans[i].m_Id);
				Packer.AddStr(m_vBans[i].m_Name.c_str());
			}
		}
		else
		{
			Packer.AddU8(0);
		}
		Send(pClient, MakeFrame(S_BANS, Packer));
	}

	void BroadcastBans()
	{
		for(auto &pClient : m_vpClients)
			if(pClient->m_Authed && !pClient->m_Drop)
				SendBans(pClient.get());
	}

	// TexStudio: somebody (not the owner) with edit areas may change game layer tiles only inside them, and the
	// ticked groups everywhere (or, with PERM_AREA_GROUPS, also only inside the areas), nothing else
	bool AreasOnly(const SClient *pClient) const
	{
		return !(pClient->m_Flags & (FLAG_OWNER | PERM_ADMIN)) && !pClient->m_vAreas.empty(); // TexStudio: areas never limit the host or admins
	}

	bool IsGameLayer(int Group, int Layer) const
	{
		return std::find(m_vGameLayers.begin(), m_vGameLayers.end(), std::pair<int, int>(Group, Layer)) != m_vGameLayers.end();
	}

	bool IsGameGroup(int Group) const
	{
		return std::any_of(m_vGameLayers.begin(), m_vGameLayers.end(), [&](const std::pair<int, int> &Layer) { return Layer.first == Group; });
	}

	bool HasGroup(const SClient *pClient, int Group) const
	{
		return Group >= 0 && Group < (int)m_vGroupKeys.size() && pClient->m_Groups.count(m_vGroupKeys[Group]) != 0;
	}

	bool CanEditGroup(const SClient *pClient, int Group) const
	{
		if(AreasOnly(pClient))
			return !IsGameGroup(Group) && !(pClient->m_Flags & PERM_AREA_GROUPS) && HasGroup(pClient, Group);
		if(pClient->m_Flags & (PERM_EDIT_ALL | FLAG_OWNER))
			return true;
		return HasGroup(pClient, Group);
	}

	// TexStudio: tiles of this layer may change inside the client's areas
	bool AreaLayer(const SClient *pClient, int Group, int Layer) const
	{
		// TexStudio: inside your areas (zones) every tile layer of every group (it was only with PERM_ZONE)
		return Group >= 0; // (the group list from the editors isn't needed for areas)
	}

	void HandleHello(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const uint32_t Version = Unpacker.GetU32();
		std::string Name = Unpacker.GetStr(NAME_LENGTH);
		if(Name == EVERYONE_NAME)
			Name += " (player)"; // TexStudio: the name of the areas open to everybody
		std::string Skin = Unpacker.GetStr(NAME_LENGTH);
		const int CustomColors = Unpacker.GetU8();
		const uint32_t ColorBody = Unpacker.GetU32();
		const uint32_t ColorFeet = Unpacker.GetU32();
		const uint8_t *pPassword = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		const uint8_t *pOwner = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		std::string Device = Unpacker.Remaining() > 0 ? Unpacker.GetStr(NAME_LENGTH) : "";
		std::string Instance = Unpacker.Remaining() > 0 ? Unpacker.GetStr(NAME_LENGTH) : "";
		if(Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		if(Version != VERSION)
		{
			char aReason[256];
			str_format(aReason, sizeof(aReason), "This server uses a different version of the editor (server %d, your TexStudio %d). Update TexStudio (the server or you).", VERSION, (int)Version);
			log_info("editor-server", "refused a TexStudio with editor version %d (server %d)", (int)Version, VERSION);
			Reject(pClient, aReason);
			return;
		}
		if(!m_Config.m_Password.empty())
		{
			const std::string Ip = AddressIp(pClient->m_Addr);
			SIpGuard &Guard = IsLoopback(Ip) ? m_LoopbackGuard : m_IpGuards[Ip];
			if(!IsLoopback(Ip) && Guard.m_BlockedUntil > Now())
			{
				char aBuf[128];
				str_format(aBuf, sizeof(aBuf), "Too many wrong passwords or connections. Try again in %d min.", (int)((Guard.m_BlockedUntil - Now() + 59) / 60));
				Reject(pClient, aBuf);
				return;
			}
			const SHA256_DIGEST Expected = SecretResponse(pClient->m_aSalt, m_Config.m_Password.c_str());
			if(mem_comp(&Expected, pPassword, sizeof(Expected)) != 0)
			{
				if(Now() - Guard.m_FirstWrong > WRONG_PASSWORD_WINDOW_SECONDS)
				{
					Guard.m_WrongPasswords = 0;
					Guard.m_FirstWrong = Now();
				}
				if(++Guard.m_WrongPasswords >= MAX_WRONG_PASSWORDS && !IsLoopback(Ip))
				{
					Guard.m_WrongPasswords = 0;
					Guard.m_BlockedUntil = Now() + BLOCK_SECONDS;
					log_info(LOG_SCOPE, "Blocked %s for wrong passwords", AddressIp(pClient->m_Addr).c_str());
					Reject(pClient, "Wrong password too many times. Try again in 5 min.");
					return;
				}
				char aBuf[128];
				str_format(aBuf, sizeof(aBuf), "Wrong password (%d tries left).", std::max(1, MAX_WRONG_PASSWORDS - Guard.m_WrongPasswords));
				Reject(pClient, aBuf);
				return;
			}
			Guard.m_WrongPasswords = 0;
		}
		if(NumAuthed() >= MaxClients())
		{
			Reject(pClient, "The server is full.");
			return;
		}

		int Id = 0;
		while(FindClient(Id) != nullptr)
			Id++;

		pClient->m_Authed = true;
		pClient->m_Id = Id;
		pClient->m_Name = Name.empty() ? "nameless tee" : Name;
		pClient->m_Device = Device;
		pClient->m_Instance = Instance;
		// TexStudio: the same TexStudio window coming again (its old connection not timed out yet): the old one goes. A
		// second window of the same TexStudio (same saved id, other window id) is somebody else.
		if(!Device.empty() && !Instance.empty())
			for(auto &pOther : m_vpClients)
				if(pOther.get() != pClient && pOther->m_Authed && !pOther->m_Drop && pOther->m_Device == Device && pOther->m_Instance == Instance && pOther->m_Name == pClient->m_Name)
				{
					pOther->m_Drop = true;
					pOther->m_Authed = false;
					log_info(LOG_SCOPE, "%s came again, the old connection is closed", pClient->m_Name.c_str());
				}
		// TexStudio: coming back with a name that had a number ("name (2)" last time): the same TexStudio gets that name
		// (and so its zone) again when nobody here uses it
		if(!Device.empty())
		{
			const std::string Base = pClient->m_Name;
			const auto &&NameFree = [&](const std::string &Candidate) {
				return std::none_of(m_vpClients.begin(), m_vpClients.end(), [&](const auto &pOther) { return pOther.get() != pClient && pOther->m_Authed && !pOther->m_Drop && pOther->m_Name == Candidate; });
			};
			// the host keeps its own name when it is free (it was shown as "name (1)" from an older numbered profile)
			bool HostHello = false;
			if(!m_Config.m_OwnerToken.empty())
			{
				const SHA256_DIGEST Expected = SecretResponse(pClient->m_aSalt, m_Config.m_OwnerToken.c_str());
				HostHello = mem_comp(&Expected, pOwner, sizeof(Expected)) == 0;
			}
			if(!NameFree(Base) || (!HostHello && !m_Profiles.count({Base, AddressIp(pClient->m_Addr)})))
				for(const auto &[Key, Profile] : m_Profiles)
					if(Profile.m_Device == Device && (Key.first == Base || str_startswith(Key.first.c_str(), (Base + " (").c_str())) && NameFree(Key.first) && !ProfileInUse(Key, pClient))
					{
						pClient->m_Name = Key.first;
						break;
					}
		}
		// TexStudio: two people with the same name (e.g. two windows on one PC) would share one profile and one zone
		for(int n = 1; std::any_of(m_vpClients.begin(), m_vpClients.end(), [&](const auto &pOther) { return pOther.get() != pClient && pOther->m_Authed && !pOther->m_Drop && pOther->m_Name == pClient->m_Name; }); n++)
			pClient->m_Name = (Name.empty() ? std::string("nameless tee") : Name) + " (" + std::to_string(n) + ")";
		pClient->m_Skin = Skin;
		pClient->m_CustomColors = CustomColors;
		pClient->m_ColorBody = ColorBody;
		pClient->m_ColorFeet = ColorFeet;
		pClient->m_Flags = 0;
		if(!m_Config.m_OwnerToken.empty())
		{
			const SHA256_DIGEST Expected = SecretResponse(pClient->m_aSalt, m_Config.m_OwnerToken.c_str());
			if(mem_comp(&Expected, pOwner, sizeof(Expected)) == 0)
			{
				pClient->m_Flags = PERM_MASK | FLAG_OWNER;
				if(!IsLoopback(AddressIp(pClient->m_Addr)))
					m_HostIps.insert(AddressIp(pClient->m_Addr));
			}
		}
		if(!(pClient->m_Flags & FLAG_OWNER))
		{
			const std::string Ip = AddressIp(pClient->m_Addr);
			if(std::any_of(m_vBans.begin(), m_vBans.end(), [&](const SBan &Ban) { return Ban.m_Ip == Ip; }))
			{
				Reject(pClient, "You are banned from this server.");
				return;
			}
			auto Profile = FindProfile(pClient);
			if(Profile != m_Profiles.end())
			{
				pClient->m_ProfileKey = Profile->first;
				pClient->m_Flags = Profile->second.m_Flags;
				pClient->m_Groups = Profile->second.m_Groups;
				const auto Areas = Profile->second.m_Areas.find(CurrentMapName());
				if(Areas != Profile->second.m_Areas.end())
					pClient->m_vAreas = Areas->second;
				MergeAreas(pClient->m_vAreas);
				// found under another name / IP, or saved without the TexStudio id: kept from now on under this one
				if(Profile->first != std::make_pair(pClient->m_Name, Ip) || (!pClient->m_Device.empty() && Profile->second.m_Device != pClient->m_Device))
					StoreProfile(pClient);
			}
		}
		GiveAutoZone(pClient);
		m_EverJoined = true;

		CEditorPacker Packer;
		Packer.AddU8(Id);
		Packer.AddStr(m_Config.m_Name.c_str());
		const char *pMapName = fs_filename(m_Config.m_SavePath.c_str());
		Packer.AddStr(pMapName);
		Packer.AddStr(m_Config.m_GameServer.c_str());
		Send(pClient, MakeFrame(S_WELCOME, Packer));
		SendMapState(pClient);
		SendBans(pClient);

		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "%s joined", pClient->m_Name.c_str());
		Notice(aBuf);
		BroadcastRoster();
	}

	void HandleSnapshot(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const uint32_t BaseEpoch = Unpacker.GetU32();
		const uint32_t BaseSeq = Unpacker.GetU32();
		std::vector<std::string> vGroups;
		std::vector<std::pair<int, int>> vGameLayers;
		if(!ReadGroups(Unpacker, vGroups) || !ReadGameLayers(Unpacker, vGameLayers))
		{
			pClient->m_Drop = true;
			return;
		}

		int Result = SNAPSHOT_ACCEPTED;
		if(!(pClient->m_Flags & PERM_EDIT_ALL) || AreasOnly(pClient))
			Result = SNAPSHOT_DENIED;
		else if(BaseEpoch != m_Epoch)
			Result = SNAPSHOT_STALE;
		else if(std::any_of(m_vLog.begin(), m_vLog.end(), [&](const SLogEntry &Entry) { return Entry.m_Seq > BaseSeq && Entry.m_Author != pClient->m_Id; }))
			Result = SNAPSHOT_RETRY;
		else if(RefuseEmptying(pClient, m_vMap, Unpacker.Current(), Unpacker.Remaining(), "The map change") ||
			RefuseEmptying(pClient, m_vSaved, Unpacker.Current(), Unpacker.Remaining(), "The map change"))
			Result = SNAPSHOT_DENIED; // TexStudio: the editor gets the server's map back (checked also with waiting edits:
		// an emptied map was taken then, and everybody who joined got an empty editor)

		if(Result == SNAPSHOT_ACCEPTED)
		{
			SetMapBytes(Unpacker.Current(), Unpacker.Remaining());
			m_vLog.clear();
			m_Epoch++;
			m_Seq++;
			m_vGroupKeys = std::move(vGroups);
			m_vGameLayers = std::move(vGameLayers);

			CEditorPacker Packer;
			Packer.AddU32(m_Epoch);
			Packer.AddU32(m_Seq);
			Broadcast(MakeFrame(S_SNAPSHOT, Packer.m_vData.data(), Packer.m_vData.size(), m_vMap.data(), m_vMap.size()), pClient);
			BroadcastRoster();
		}

		CEditorPacker Packer;
		Packer.AddU8(Result);
		Packer.AddU32(m_Epoch);
		Packer.AddU32(m_Seq);
		Send(pClient, MakeFrame(S_SNAPSHOT_RESULT, Packer));
		if(Result == SNAPSHOT_DENIED)
			SendMapState(pClient);
	}

	void HandleOperation(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const uint32_t Epoch = Unpacker.GetU32();
		if(Unpacker.Remaining() < 5 || Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		// the snapshot that made this operation outdated is already on its way to the client
		if(Epoch != m_Epoch)
			return;

		const uint8_t *pOp = Unpacker.Current();
		const size_t OpSize = Unpacker.Remaining();
		const int Kind = pOp[0];
		// TexStudio: map settings lines (non-admins: only tune_zone lines, as the zone settings allow)
		if(Kind == OP_SETTINGS)
		{
			if(!SettingsOpAllowed(pClient, pOp, OpSize))
			{
				SendMapState(pClient);
				return;
			}
			SLogEntry Entry;
			Entry.m_Seq = ++m_Seq;
			Entry.m_Author = pClient->m_Id;
			Entry.m_vOp.assign(pOp, pOp + OpSize);
			Broadcast(MakeOpFrame(Entry));
			m_vLog.push_back(std::move(Entry));
			return;
		}
		// TexStudio: group/layer order + settings, envelopes (host and admins). It is relative to the structure the sender
		// had (base seq): when somebody else's structure change came in between, it can't be applied and the sender
		// gets the map again
		if(Kind == OP_STRUCT)
		{
			const bool Rights = (pClient->m_Flags & (PERM_EDIT_ALL | FLAG_OWNER)) && !AreasOnly(pClient);
			const uint32_t BaseSeq = OpSize >= 9 ? (uint32_t)pOp[5] | ((uint32_t)pOp[6] << 8) | ((uint32_t)pOp[7] << 16) | ((uint32_t)pOp[8] << 24) : 0;
			const bool Crossed = std::any_of(m_vLog.begin(), m_vLog.end(), [&](const SLogEntry &Entry) {
				return Entry.m_Seq > BaseSeq && Entry.m_Author != pClient->m_Id && !Entry.m_vOp.empty() && Entry.m_vOp[0] == OP_STRUCT;
			});
			if(!Rights || OpSize < 9 || Crossed)
			{
				SendMapState(pClient);
				return;
			}
			SLogEntry Entry;
			Entry.m_Seq = ++m_Seq;
			Entry.m_Author = pClient->m_Id;
			Entry.m_vOp.assign(pOp, pOp + OpSize);
			Broadcast(MakeOpFrame(Entry));
			m_vLog.push_back(std::move(Entry));
			return;
		}
		const int Group = pOp[1] | (pOp[2] << 8);
		const int Layer = pOp[3] | (pOp[4] << 8);
		// TexStudio: tiles inside your areas (allowed layers) and the areas for everybody (their layers) go through, cell
		// by cell (one stroke may cross both)
		const bool Refused = !CanEditGroup(pClient, Group) && !(Kind == OP_TILES && TilesAllowed(pClient, Group, Layer, pOp, OpSize)) &&
				     !(Kind == OP_QUADS && QuadsAllowed(pClient, Group, Layer, pOp, OpSize));
		// TexStudio: only the host and admins place spawns (game and front layers), and everybody in the Everyone areas
		// when that is on
		const bool Spawn = !Refused && Kind == OP_TILES && !(pClient->m_Flags & (PERM_ADMIN | FLAG_OWNER)) && IsGameLayer(Group, Layer) && PlacesSpawn(pOp, OpSize, m_Zone.m_EveryoneSpawns ? PublicAreas() : nullptr);
		if(Spawn)
		{
			CEditorPacker Packer;
			Packer.AddStr("Only the host and admins can place spawns.");
			Send(pClient, MakeFrame(S_NOTICE, Packer));
		}
		if(Refused || Spawn)
		{
			// the client believed it had the permission, bring it back in sync
			SendMapState(pClient);
			return;
		}

		SLogEntry Entry;
		Entry.m_Seq = ++m_Seq;
		Entry.m_Author = pClient->m_Id;
		Entry.m_vOp.assign(pOp, pOp + OpSize);

		// operations that replace a whole layer make the previous one of the same layer useless
		if(Kind != OP_TILES && !m_vLog.empty() && m_vLog.back().m_vOp[0] != OP_STRUCT)
		{
			const std::vector<uint8_t> &vLast = m_vLog.back().m_vOp;
			if(vLast[0] == Kind && (vLast[1] | (vLast[2] << 8)) == Group && (vLast[3] | (vLast[4] << 8)) == Layer && m_vLog.back().m_Author == pClient->m_Id)
				m_vLog.pop_back();
		}
		Broadcast(MakeOpFrame(Entry));
		m_vLog.push_back(std::move(Entry));
	}

	void HandleSetPermissions(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const int Id = Unpacker.GetU8();
		const int Flags = WithAdminRights(Unpacker.GetU8() & PERM_MASK);
		std::vector<std::string> vGroups;
		if(!ReadGroups(Unpacker, vGroups))
		{
			pClient->m_Drop = true;
			return;
		}
		SClient *pTarget = FindClient(Id);
		if(!(pClient->m_Flags & PERM_ADMIN) || pTarget == nullptr || (pTarget->m_Flags & FLAG_OWNER))
			return;
		const bool WasAdmin = (pTarget->m_Flags & PERM_ADMIN) != 0;
		pTarget->m_Flags = Flags;
		pTarget->m_Groups = std::set<std::string>(vGroups.begin(), vGroups.end());
		// TexStudio: admin taken away = auto zones give a zone (an admin keeps theirs: areas don't limit admins)
		StoreProfile(pTarget);
		if(WasAdmin && !(Flags & PERM_ADMIN))
			GiveAutoZone(pTarget);
		SendBans(pTarget);
		BroadcastRoster();
	}

	// TexStudio: admins may edit anything, nobody else (there is no separate "Edit anything" any more)
	static int WithAdminRights(int Flags)
	{
		return (Flags & PERM_ADMIN) ? (Flags | PERM_EDIT_ALL) : (Flags & ~PERM_EDIT_ALL);
	}

	// TexStudio: what a client may do is kept for its name and IP
	// TexStudio: the person's profile: same name and IP, else (name or IP changed) the one stored from the same TexStudio.
	// Other people on the same IP (one home network) never get somebody else's profile (and zone).
	std::map<std::pair<std::string, std::string>, SProfile>::iterator FindProfile(const SClient *pClient)
	{
		auto Profile = m_Profiles.find({pClient->m_Name, AddressIp(pClient->m_Addr)});
		if(Profile != m_Profiles.end() && !ProfileInUse(Profile->first, pClient))
			return Profile;
		if(!pClient->m_Device.empty())
		{
			Profile = std::find_if(m_Profiles.begin(), m_Profiles.end(), [&](const auto &Entry) { return Entry.second.m_Device == pClient->m_Device && !ProfileInUse(Entry.first, pClient); });
			if(Profile != m_Profiles.end())
				return Profile;
		}
		// a profile saved by an older server (no TexStudio id yet) with the same name, from another IP (home network vs
		// internet, a new IP from the provider): the person gets their areas back
		return std::find_if(m_Profiles.begin(), m_Profiles.end(), [&](const auto &Entry) { return Entry.first.first == pClient->m_Name && Entry.second.m_Device.empty() && !ProfileInUse(Entry.first, pClient); });
	}

	void StoreProfile(const SClient *pTarget)
	{
		const std::pair<std::string, std::string> Key = {pTarget->m_Name, AddressIp(pTarget->m_Addr)};
		// a profile found by the TexStudio id under the old name / IP moves to the new key
		if(pTarget->m_ProfileKey != Key && !pTarget->m_ProfileKey.first.empty() && m_Profiles.count(pTarget->m_ProfileKey) && (m_Profiles[pTarget->m_ProfileKey].m_Device == pTarget->m_Device || m_Profiles[pTarget->m_ProfileKey].m_Device.empty()))
		{
			SProfile Old = m_Profiles[pTarget->m_ProfileKey];
			m_Profiles.erase(pTarget->m_ProfileKey);
			if(!m_Profiles.count(Key))
				m_Profiles[Key] = std::move(Old);
		}
		SProfile &Profile = m_Profiles[Key];
		Profile.m_Flags = pTarget->m_Flags;
		if(!pTarget->m_Device.empty())
			Profile.m_Device = pTarget->m_Device;
		Profile.m_Groups = pTarget->m_Groups;
		// the areas belong to the map that is open now, other maps keep theirs
		if(pTarget->m_vAreas.empty())
			Profile.m_Areas.erase(CurrentMapName());
		else
			Profile.m_Areas[CurrentMapName()] = pTarget->m_vAreas;
		if(Profile.m_Flags == 0 && Profile.m_Groups.empty() && Profile.m_Areas.empty())
			m_Profiles.erase(Key);
		SaveProfiles();
	}

	std::string CurrentMapName() const { return fs_filename(m_Config.m_SavePath.c_str()); }

	// TexStudio: after the host opened another map everybody gets that map's areas
	void LoadAreasForMap()
	{
		for(auto &pClient : m_vpClients)
		{
			if(!pClient->m_Authed || (pClient->m_Flags & FLAG_OWNER))
				continue;
			pClient->m_vAreas.clear();
			auto Profile = FindProfile(pClient.get());
			if(Profile == m_Profiles.end())
				continue;
			const auto Areas = Profile->second.m_Areas.find(CurrentMapName());
			if(Areas != Profile->second.m_Areas.end())
				pClient->m_vAreas = Areas->second;
		}
	}

	// TexStudio: one edit area of somebody (online: the client's list, else the saved profile's list of this map)
	struct SZoneRef
	{
		std::vector<SEditArea> *m_pAreas;
		size_t m_Index;
		SClient *m_pClient; // nullptr: not here, only the profile
		std::pair<std::string, std::string> m_Key; // the profile of somebody not here
		std::string m_Person;
		SEditArea &Area() const { return (*m_pAreas)[m_Index]; }
	};

	std::vector<SZoneRef> AllZones()
	{
		std::vector<SZoneRef> vZones;
		for(auto &pClient : m_vpClients)
		{
			if(!pClient->m_Authed || pClient->m_Drop)
				continue;
			for(size_t i = 0; i < pClient->m_vAreas.size(); i++)
				vZones.push_back({&pClient->m_vAreas, i, pClient.get(), {}, pClient->m_Name});
		}
		const std::string MapName = CurrentMapName();
		for(auto &[Key, Profile] : m_Profiles)
		{
			// the profile of somebody here (same name and IP, or the same IP they took it from) is their list above
			if(ProfileInUse(Key, nullptr))
				continue;
			auto Areas = Profile.m_Areas.find(MapName);
			if(Areas == Profile.m_Areas.end())
				continue;
			for(size_t i = 0; i < Areas->second.size(); i++)
				vZones.push_back({&Areas->second, i, nullptr, Key, Key.first});
		}
		return vZones;
	}

	static bool Overlap(const SEditArea &a, int x0, int y0, int x1, int y1)
	{
		return a.m_X0 <= x1 && x0 <= a.m_X1 && a.m_Y0 <= y1 && y0 <= a.m_Y1;
	}

	// TexStudio: the profile is somebody else's who is here now (two people on one network share the IP: the second must
	// not take the first one's zone)
	bool ProfileInUse(const std::pair<std::string, std::string> &Key, const SClient *pExcept) const
	{
		for(const auto &pOther : m_vpClients)
			if(pOther.get() != pExcept && pOther->m_Authed && !pOther->m_Drop && (pOther->m_ProfileKey == Key || (pOther->m_Name == Key.first && AddressIp(pOther->m_Addr) == Key.second)))
				return true;
		return false;
	}

	std::string GameGroupKey() const
	{
		for(const auto &[Group, Layer] : m_vGameLayers)
			if(Group >= 0 && Group < (int)m_vGroupKeys.size())
				return m_vGroupKeys[Group];
		return "Game";
	}

	// TexStudio: somebody new (not an admin, no areas on this map yet) gets the first free zone place (5 across, 10 down,
	// then the next block to the right, see ZonePlace)
	void GiveAutoZone(SClient *pClient)
	{
		if(!m_Zone.m_On || (pClient->m_Flags & (FLAG_OWNER | PERM_ADMIN)) || !pClient->m_vAreas.empty())
			return;
		const std::vector<SZoneRef> vZones = AllZones();
		for(int k = 0; k < MAX_ZONE_PLACES; k++)
		{
			int x0, y0;
			ZonePlace(m_Zone, k, x0, y0);
			const int x1 = x0 + m_Zone.m_W - 1, y1 = y0 + m_Zone.m_H - 1;
			if(std::any_of(vZones.begin(), vZones.end(), [&](const SZoneRef &Zone) { return Zone.m_pClient != pClient && Overlap(Zone.Area(), x0, y0, x1, y1); }))
				continue;
			pClient->m_vAreas = {{GameGroupKey(), x0, y0, x1, y1}};
			pClient->m_Flags |= PERM_ZONE;
			StoreProfile(pClient);
			char aBuf[256];
			str_format(aBuf, sizeof(aBuf), "%s got the zone %d,%d - %d,%d", pClient->m_Name.c_str(), x0, y0, x1, y1);
			log_info(LOG_SCOPE, "%s", aBuf);
			return;
		}
	}

	void HandleZoneSettings(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		SZoneSettings Zone;
		if(!ReadZoneSettings(Unpacker, Zone))
		{
			pClient->m_Drop = true;
			return;
		}
		if(!(pClient->m_Flags & PERM_ADMIN))
			return;
		const bool TurnedOn = Zone.m_On && !m_Zone.m_On;
		m_Zone = Zone;
		SaveProfiles();
		// own servers: cocreate_server.cfg's zone lines are read at every start, so they must say the same
		if(!m_Config.m_SettingsFile.empty())
			WriteSettingValues(m_Config.m_SettingsFile, {{"auto_zones", m_Zone.m_On ? "1" : "0"}, {"zone_width", std::to_string(m_Zone.m_W)}, {"zone_height", std::to_string(m_Zone.m_H)}});
		// people already here (not admins) without areas get their zone too, else they could still edit as before
		if(TurnedOn)
			for(auto &pOther : m_vpClients)
				if(pOther->m_Authed && !pOther->m_Drop)
					GiveAutoZone(pOther.get());
		BroadcastRoster();
	}

	// TexStudio: areas side by side that make one rectangle together (same top and bottom, or same left and right)
	// become one area
	static void MergeAreas(std::vector<SEditArea> &vAreas)
	{
		bool Merged = true;
		while(Merged)
		{
			Merged = false;
			for(size_t i = 0; i < vAreas.size() && !Merged; i++)
				for(size_t j = i + 1; j < vAreas.size() && !Merged; j++)
				{
					SEditArea &a = vAreas[i];
					const SEditArea &b = vAreas[j];
					if(a.m_Group != b.m_Group)
						continue;
					const bool Row = a.m_Y0 == b.m_Y0 && a.m_Y1 == b.m_Y1 && (a.m_X1 + 1 == b.m_X0 || b.m_X1 + 1 == a.m_X0);
					const bool Column = a.m_X0 == b.m_X0 && a.m_X1 == b.m_X1 && (a.m_Y1 + 1 == b.m_Y0 || b.m_Y1 + 1 == a.m_Y0);
					if(!Row && !Column)
						continue;
					a.m_X0 = std::min(a.m_X0, b.m_X0);
					a.m_Y0 = std::min(a.m_Y0, b.m_Y0);
					a.m_X1 = std::max(a.m_X1, b.m_X1);
					a.m_Y1 = std::max(a.m_Y1, b.m_Y1);
					vAreas.erase(vAreas.begin() + j);
					Merged = true;
				}
		}
	}

	// TexStudio: an admin makes somebody's zone bigger on one side: the zone gets one more area there (its areas stay
	// apart, they are not merged into one box). When that side is taken by another zone (or past the map's left/top
	// edge), the admin's editor picked a free place (Move, X, Y): the whole zone goes there with the new area, the
	// admin's editor moves the person's blocks there (S_ZONE_MOVES) and the old place becomes free. Nobody else moves.
	void HandleGrowZone(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const int Id = Unpacker.GetU8();
		const int Side = Unpacker.GetU8();
		const int Amount = std::clamp((int)Unpacker.GetU32(), 1, 10000);
		const bool Move = Unpacker.GetU8() != 0;
		const int NewX = std::clamp((int)Unpacker.GetU32(), 0, 1000000);
		const int NewY = std::clamp((int)Unpacker.GetU32(), 0, 1000000);
		// TexStudio: id 255 = the person by name (also somebody who is away: their saved zone)
		const std::string Person = Id == 255 && Unpacker.Remaining() > 0 ? Unpacker.GetStr(NAME_LENGTH) : "";
		if(Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		if(!(pClient->m_Flags & PERM_ADMIN) || Side < 0 || Side > 3)
			return;
		SClient *pTarget = Id == 255 ? nullptr : FindClient(Id);
		if(Id == 255)
			for(auto &pOther : m_vpClients)
				if(pOther->m_Authed && !pOther->m_Drop && pOther->m_Name == Person && !pOther->m_vAreas.empty()) // TexStudio: the host too, when they have areas
					pTarget = pOther.get();
		std::vector<SEditArea> *pAreas = nullptr;
		std::pair<std::string, std::string> AwayKey;
		if(pTarget != nullptr)
		{
			pAreas = &pTarget->m_vAreas;
		}
		else if(Id == 255)
		{
			for(auto &[Key, Profile] : m_Profiles)
				if(Key.first == Person && !ProfileInUse(Key, nullptr))
				{
					auto Found = Profile.m_Areas.find(CurrentMapName());
					if(Found != Profile.m_Areas.end() && !Found->second.empty())
					{
						pAreas = &Found->second;
						AwayKey = Key;
						break;
					}
				}
		}
		const auto &&Refuse = [&](const char *pText) {
			CEditorPacker Packer;
			Packer.AddStr(pText);
			Send(pClient, MakeFrame(S_NOTICE, Packer));
		};
		if(pAreas == nullptr || pAreas->empty())
		{
			Refuse("This zone wasn't found on the server (try again after the list updates).");
			return;
		}
		std::vector<SEditArea> &vTargetAreas = *pAreas;
		if(vTargetAreas.size() >= (size_t)MAX_AREAS)
		{
			Refuse("This zone has too many areas already.");
			return;
		}
		SEditArea Box = vTargetAreas[0];
		for(const SEditArea &Area : vTargetAreas)
		{
			Box.m_X0 = std::min(Box.m_X0, Area.m_X0);
			Box.m_Y0 = std::min(Box.m_Y0, Area.m_Y0);
			Box.m_X1 = std::max(Box.m_X1, Area.m_X1);
			Box.m_Y1 = std::max(Box.m_Y1, Area.m_Y1);
		}
		// the new area: a strip along that side of the zone's box
		SEditArea Strip = Box;
		Strip.m_Group = GameGroupKey();
		if(Side == 0)
			Strip = {Strip.m_Group, Box.m_X0 - Amount, Box.m_Y0, Box.m_X0 - 1, Box.m_Y1};
		else if(Side == 1)
			Strip = {Strip.m_Group, Box.m_X1 + 1, Box.m_Y0, Box.m_X1 + Amount, Box.m_Y1};
		else if(Side == 2)
			Strip = {Strip.m_Group, Box.m_X0, Box.m_Y0 - Amount, Box.m_X1, Box.m_Y0 - 1};
		else
			Strip = {Strip.m_Group, Box.m_X0, Box.m_Y1 + 1, Box.m_X1, Box.m_Y1 + Amount};
		SEditArea Grown = {"", std::min(Box.m_X0, Strip.m_X0), std::min(Box.m_Y0, Strip.m_Y0), std::max(Box.m_X1, Strip.m_X1), std::max(Box.m_Y1, Strip.m_Y1)};
		int Dx = 0, Dy = 0;
		if(Move)
		{
			Dx = NewX - Grown.m_X0;
			Dy = NewY - Grown.m_Y0;
		}
		const SEditArea NewStrip = {Strip.m_Group, Strip.m_X0 + Dx, Strip.m_Y0 + Dy, Strip.m_X1 + Dx, Strip.m_Y1 + Dy};
		if(NewStrip.m_X0 < 0 || NewStrip.m_Y0 < 0)
		{
			Refuse("The zone can't grow past the left or top edge of the map.");
			return;
		}
		// nothing of somebody else may be covered: the new area, and with a move the whole new place
		const SEditArea Check = Move ? SEditArea{"", Grown.m_X0 + Dx, Grown.m_Y0 + Dy, Grown.m_X1 + Dx, Grown.m_Y1 + Dy} : NewStrip;
		const std::vector<SZoneRef> vZones = AllZones();
		for(const SZoneRef &Zone : vZones)
			if(Zone.m_pAreas != pAreas && Overlap(Zone.Area(), Check.m_X0, Check.m_Y0, Check.m_X1, Check.m_Y1))
			{
				Refuse("That place is taken by another zone now, try again.");
				return;
			}
		CEditorPacker Moves;
		int NumMoves = 0;
		if(Move)
			for(SEditArea &Area : vTargetAreas)
			{
				Moves.AddU32(Area.m_X0);
				Moves.AddU32(Area.m_Y0);
				Moves.AddU32(Area.m_X1);
				Moves.AddU32(Area.m_Y1);
				Moves.AddU32(Area.m_X0 + Dx);
				Moves.AddU32(Area.m_Y0 + Dy);
				NumMoves++;
				Area.m_X0 += Dx;
				Area.m_X1 += Dx;
				Area.m_Y0 += Dy;
				Area.m_Y1 += Dy;
			}
		vTargetAreas.push_back(NewStrip);
		MergeAreas(vTargetAreas);
		if(pTarget != nullptr)
			StoreProfile(pTarget);
		else
			SaveProfiles();
		const SEditArea Now = {"", Grown.m_X0 + Dx, Grown.m_Y0 + Dy, Grown.m_X1 + Dx, Grown.m_Y1 + Dy};
		CEditorPacker Packer;
		Packer.AddU16(NumMoves);
		Packer.AddRaw(Moves.m_vData.data(), Moves.m_vData.size());
		Packer.AddU32(Now.m_X0);
		Packer.AddU32(Now.m_Y0);
		Packer.AddU32(Now.m_X1);
		Packer.AddU32(Now.m_Y1);
		Send(pClient, MakeFrame(S_ZONE_MOVES, Packer));
		if(Move && pTarget != nullptr && pTarget != pClient)
		{
			CEditorPacker View;
			View.AddU32((uint32_t)Dx);
			View.AddU32((uint32_t)Dy);
			View.AddU32(Now.m_X0);
			View.AddU32(Now.m_Y0);
			View.AddU32(Now.m_X1);
			View.AddU32(Now.m_Y1);
			Send(pTarget, MakeFrame(S_ZONE_VIEW, View));
		}
		char aBuf[256];
		if(Move)
			str_format(aBuf, sizeof(aBuf), "%s's zone moved to a free place and grew: now %d,%d - %d,%d", (pTarget ? pTarget->m_Name : AwayKey.first).c_str(), Now.m_X0, Now.m_Y0, Now.m_X1, Now.m_Y1);
		else
			str_format(aBuf, sizeof(aBuf), "%s's zone grew: now %d,%d - %d,%d", (pTarget ? pTarget->m_Name : AwayKey.first).c_str(), Now.m_X0, Now.m_Y0, Now.m_X1, Now.m_Y1);
		Notice(aBuf);
		BroadcastRoster();
	}

	// TexStudio: an admin frees the zones of people who are not here (old zones from earlier days) on this map
	void HandleClearZones(SClient *pClient)
	{
		if(!(pClient->m_Flags & PERM_ADMIN))
			return;
		const std::string MapName = CurrentMapName();
		int Num = 0;
		for(auto &[Key, Profile] : m_Profiles)
		{
			// the areas for everybody aren't somebody away
			if(ProfileInUse(Key, nullptr) || Key.first == EVERYONE_NAME)
				continue;
			auto Areas = Profile.m_Areas.find(MapName);
			if(Areas == Profile.m_Areas.end())
				continue;
			Num += Areas->second.size();
			Profile.m_Areas.erase(Areas);
		}
		for(auto It = m_Profiles.begin(); It != m_Profiles.end();)
		{
			if(It->second.m_Flags == 0 && It->second.m_Groups.empty() && It->second.m_Areas.empty())
				It = m_Profiles.erase(It);
			else
				++It;
		}
		SaveProfiles();
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "%s freed %d zone area%s of people who are not here", pClient->m_Name.c_str(), Num, Num == 1 ? "" : "s");
		Notice(aBuf);
		BroadcastRoster();
	}

	// TexStudio: an admin deletes one area of somebody (here or away) on this map
	void HandleDeleteArea(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const std::string Person = Unpacker.GetStr(NAME_LENGTH);
		const int X0 = (int)Unpacker.GetU32(), Y0 = (int)Unpacker.GetU32(), X1 = (int)Unpacker.GetU32(), Y1 = (int)Unpacker.GetU32();
		if(Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		if(!(pClient->m_Flags & PERM_ADMIN))
			return;
		const auto &&Same = [&](const SEditArea &Area) { return Area.m_X0 == X0 && Area.m_Y0 == Y0 && Area.m_X1 == X1 && Area.m_Y1 == Y1; };
		bool Done = false;
		for(auto &pOther : m_vpClients)
			if(pOther->m_Authed && !pOther->m_Drop && pOther->m_Name == Person && !(pOther->m_Flags & FLAG_OWNER))
			{
				const size_t Before = pOther->m_vAreas.size();
				pOther->m_vAreas.erase(std::remove_if(pOther->m_vAreas.begin(), pOther->m_vAreas.end(), Same), pOther->m_vAreas.end());
				if(pOther->m_vAreas.size() != Before)
				{
					StoreProfile(pOther.get());
					Done = true;
				}
			}
		if(!Done)
		{
			const std::string MapName = CurrentMapName();
			for(auto &[Key, Profile] : m_Profiles)
			{
				if(Key.first != Person || ProfileInUse(Key, nullptr))
					continue;
				auto Areas = Profile.m_Areas.find(MapName);
				if(Areas == Profile.m_Areas.end())
					continue;
				const size_t Before = Areas->second.size();
				Areas->second.erase(std::remove_if(Areas->second.begin(), Areas->second.end(), Same), Areas->second.end());
				Done = Done || Areas->second.size() != Before;
				if(Areas->second.empty())
					Profile.m_Areas.erase(Areas);
			}
			if(Done)
				SaveProfiles();
		}
		if(!Done)
			return;
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "%s deleted an area of %s (%d,%d - %d,%d)", pClient->m_Name.c_str(), Person.c_str(), X0, Y0, X1, Y1);
		Notice(aBuf);
		BroadcastRoster();
	}

	void HandleSetAreas(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const int Id = Unpacker.GetU8();
		std::vector<SEditArea> vAreas;
		if(!ReadAreas(Unpacker, vAreas))
		{
			pClient->m_Drop = true;
			return;
		}
		// TexStudio: id 255 = by name (str after the areas): somebody here, else the saved areas of somebody away on this
		// map, or EVERYONE_NAME = the areas open to everybody
		const std::string Person = Id == 255 && Unpacker.Remaining() > 0 ? Unpacker.GetStr(NAME_LENGTH) : "";
		SClient *pTarget = Id == 255 ? nullptr : FindClient(Id);
		if(Id == 255 && Person != EVERYONE_NAME)
			for(auto &pOther : m_vpClients)
				if(pOther->m_Authed && !pOther->m_Drop && pOther->m_Name == Person)
					pTarget = pOther.get();
		// TexStudio: admins may give areas to anybody, also themselves and the host (areas don't limit those)
		if(!(pClient->m_Flags & PERM_ADMIN))
			return;
		for(SEditArea &Area : vAreas)
		{
			if(Area.m_X0 > Area.m_X1)
				std::swap(Area.m_X0, Area.m_X1);
			if(Area.m_Y0 > Area.m_Y1)
				std::swap(Area.m_Y0, Area.m_Y1);
		}
		if(pTarget == nullptr)
		{
			if(Id != 255 || Person.empty())
				return;
			std::pair<std::string, std::string> Key = {EVERYONE_NAME, "*"};
			if(Person != EVERYONE_NAME)
			{
				auto Found = std::find_if(m_Profiles.begin(), m_Profiles.end(), [&](const auto &Entry) { return Entry.first.first == Person && Entry.second.m_Areas.count(CurrentMapName()); });
				if(Found == m_Profiles.end())
					return;
				Key = Found->first;
			}
			if(vAreas.empty())
				m_Profiles[Key].m_Areas.erase(CurrentMapName());
			else
				m_Profiles[Key].m_Areas[CurrentMapName()] = std::move(vAreas);
			SaveProfiles();
			BroadcastRoster();
			return;
		}
		pTarget->m_vAreas = std::move(vAreas);
		StoreProfile(pTarget);
		BroadcastRoster();
	}

	// TexStudio: a tile operation that puts a spawn (192, 193, 194) somewhere
	// TexStudio: an OP_SETTINGS from this client may go through: the host and admins anything, others only tune_zone lines
	// (not zone 0, which tunes everywhere) as the tune mode allows; their numbers and line counts are kept
	bool SettingsOpAllowed(SClient *pClient, const uint8_t *pOp, size_t OpSize)
	{
		CEditorUnpacker Op(pOp + 5, OpSize - 5);
		const int Num = OpSize >= 7 ? Op.GetU16() : -1;
		std::vector<std::pair<std::string, std::string>> vPairs;
		for(int i = 0; i < Num && !Op.Error(); i++)
		{
			std::string Old = Op.GetStr(256);
			std::string New = Op.GetStr(256);
			vPairs.emplace_back(std::move(Old), std::move(New));
		}
		if(Num < 0 || Op.Error() || vPairs.empty())
			return false;
		if((pClient->m_Flags & (PERM_EDIT_ALL | FLAG_OWNER)) && !AreasOnly(pClient))
			return true;
		const auto &&Refuse = [&](const char *pText) {
			CEditorPacker Packer;
			Packer.AddStr(pText);
			Send(pClient, MakeFrame(S_NOTICE, Packer));
			return false;
		};
		if(m_Zone.m_TuneMode == 0)
			return Refuse("Only the host and admins may change the map settings here.");
		const std::string MapName = CurrentMapName();
		auto &Owners = m_TuneOwners[MapName];
		int Count = m_TuneCount[{MapName, pClient->m_Name}];
		std::vector<int> vTaken;
		for(const auto &[Old, New] : vPairs)
		{
			for(const std::string *pLine : {&Old, &New})
			{
				if(pLine->empty())
					continue;
				const int Number = TuneZoneLineNumber(pLine->c_str());
				if(Number < 0)
					return Refuse("You may only change tune_zone lines.");
				if(Number == 0)
					return Refuse("tune_zone 0 tunes the whole map: only the host and admins may change it.");
				const auto Owner = Owners.find(Number);
				if(m_Zone.m_TuneMode == 1 && Owner != Owners.end() && Owner->second != pClient->m_Name)
				{
					char aBuf[128];
					str_format(aBuf, sizeof(aBuf), "Tune zone %d belongs to %s. Use a free number.", Number, Owner->second.c_str());
					return Refuse(aBuf);
				}
				vTaken.push_back(Number);
			}
			Count += (Old.empty() ? 1 : 0) - (New.empty() ? 1 : 0);
		}
		if(Count > TUNE_LINES_PER_PERSON)
		{
			char aBuf[128];
			str_format(aBuf, sizeof(aBuf), "At most %d tune_zone lines per person.", TUNE_LINES_PER_PERSON);
			return Refuse(aBuf);
		}
		m_TuneCount[{MapName, pClient->m_Name}] = std::max(0, Count);
		for(int Number : vTaken)
			if(!Owners.count(Number))
				Owners[Number] = pClient->m_Name;
		SaveProfiles();
		BroadcastRoster();
		return true;
	}

	// TexStudio: a spawn tile in the op outside pAllowed (the Everyone areas when they allow spawns)
	static bool PlacesSpawn(const uint8_t *pOp, size_t OpSize, const std::vector<SEditArea> *pAllowed)
	{
		if(OpSize < 18)
			return false;
		const auto &&U32 = [&](size_t Pos) { return (uint32_t)pOp[Pos] | ((uint32_t)pOp[Pos + 1] << 8) | ((uint32_t)pOp[Pos + 2] << 16) | ((uint32_t)pOp[Pos + 3] << 24); };
		const size_t ExtraSize = pOp[13];
		const uint32_t Num = U32(14);
		const size_t CellSize = 4 + 4 + ExtraSize;
		if(OpSize < 18 + (size_t)Num * CellSize)
			return false;
		const uint32_t Width = U32(5);
		for(uint32_t i = 0; i < Num; i++)
		{
			const int Index = pOp[18 + i * CellSize + 4];
			if(Index < 192 || Index > 194)
				continue;
			const uint32_t Cell = U32(18 + i * CellSize);
			if(pAllowed == nullptr || Width == 0 || std::none_of(pAllowed->begin(), pAllowed->end(), [&](const SEditArea &Area) { return Area.Contains(Cell % Width, Cell / Width); }))
				return true;
		}
		return false;
	}

	// TexStudio: a tile operation of a client without the whole group must change only cells inside its areas (the
	// areas are drawn in the game group, the same cells count in the other groups)
	// TexStudio: the areas open to everybody on this map
	const std::vector<SEditArea> *PublicAreas() const
	{
		const auto Profile = m_Profiles.find({EVERYONE_NAME, "*"});
		if(Profile == m_Profiles.end())
			return nullptr;
		const auto Areas = Profile->second.m_Areas.find(CurrentMapName());
		return Areas == Profile->second.m_Areas.end() ? nullptr : &Areas->second;
	}

	// TexStudio: every cell of a tile op is inside the client's own areas (when its areas allow this layer) or inside the
	// Everyone areas (game layers, or every tile layer when that is on)
	// TexStudio: the quads of the layer now: the last whole-layer quad operation in the log, else the map's
	// TexStudio: where layer (Group, Layer) after a structure change was before it; false = a new layer (or unreadable)
	static bool StructOrigin(const std::vector<uint8_t> &vOp, int Group, int Layer, int *pOldGroup, int *pOldLayer)
	{
		CEditorUnpacker Unpacker(vOp.data() + 9, vOp.size() - 9);
		for(int i = 0; i < 4; i++)
			Unpacker.GetStr();
		const int NumSettings = Unpacker.GetU16();
		for(int i = 0; i < NumSettings && !Unpacker.Error(); i++)
			Unpacker.GetStr();
		const int NumEnvs = Unpacker.GetU16();
		for(int i = 0; i < NumEnvs && !Unpacker.Error(); i++)
		{
			Unpacker.GetStr();
			Unpacker.GetU8();
			Unpacker.GetU8();
			const size_t Num = Unpacker.GetU32();
			if(Unpacker.Error() || Num > Unpacker.Remaining() / sizeof(CEnvPoint_runtime))
				return false;
			Unpacker.GetRaw(Num * sizeof(CEnvPoint_runtime));
		}
		const int NumGroups = Unpacker.GetU16();
		for(int g = 0; g < NumGroups && !Unpacker.Error(); g++)
		{
			Unpacker.GetU16();
			Unpacker.GetStr();
			for(int i = 0; i < 9; i++)
				Unpacker.GetU32();
			Unpacker.GetU8();
			const int NumLayers = Unpacker.GetU16();
			for(int l = 0; l < NumLayers && !Unpacker.Error(); l++)
			{
				const int FromG = Unpacker.GetU16(), FromL = Unpacker.GetU16();
				const int Type = Unpacker.GetU8();
				Unpacker.GetStr();
				Unpacker.GetU32();
				if(Type == LAYERTYPE_TILES)
				{
					Unpacker.GetU32();
					Unpacker.GetU32();
					Unpacker.GetU32();
					Unpacker.GetRaw(sizeof(CColor));
					for(int i = 0; i < 5; i++)
						Unpacker.GetU32();
					Unpacker.GetU8();
				}
				else
					Unpacker.GetU32();
				if(g == Group && l == Layer)
				{
					*pOldGroup = FromG;
					*pOldLayer = FromL;
					return !Unpacker.Error() && FromG != 0xffff;
				}
			}
		}
		return false;
	}

	void CurrentQuads(int Group, int Layer, const uint8_t **ppData, size_t *pNum)
	{
		*ppData = nullptr;
		*pNum = 0;
		for(auto It = m_vLog.rbegin(); It != m_vLog.rend(); ++It)
		{
			const std::vector<uint8_t> &vOp = It->m_vOp;
			// TexStudio: before a structure change the layer had another place (or didn't exist: no quads)
			if(vOp.size() >= 9 && vOp[0] == OP_STRUCT)
			{
				int OldGroup, OldLayer;
				if(!StructOrigin(vOp, Group, Layer, &OldGroup, &OldLayer))
					return;
				Group = OldGroup;
				Layer = OldLayer;
				continue;
			}
			if(vOp.size() >= 9 && vOp[0] == OP_QUADS && (vOp[1] | (vOp[2] << 8)) == Group && (vOp[3] | (vOp[4] << 8)) == Layer)
			{
				*pNum = (vOp.size() - 9) / sizeof(CQuad);
				*ppData = vOp.data() + 9;
				return;
			}
		}
		if(!m_MapQuadsValid)
			ReadMapQuads();
		auto Found = m_MapQuads.find({Group, Layer});
		if(Found != m_MapQuads.end())
		{
			*pNum = Found->second.size() / sizeof(CQuad);
			*ppData = Found->second.data();
		}
	}

	void ReadMapQuads()
	{
		m_MapQuads.clear();
		m_MapQuadsValid = true;
		static IStorage *s_pStorage = nullptr;
		if(s_pStorage == nullptr)
		{
			const char *apArgs[] = {"DDNet-EditorServer"};
			s_pStorage = CreateStorage(IStorage::EInitializationType::BASIC, 1, apArgs);
			if(s_pStorage == nullptr)
				return;
		}
		char aCwd[IO_MAX_PATH_LENGTH];
		if(fs_getcwd(aCwd, sizeof(aCwd)) == nullptr)
			return;
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "%s/quads_check_%d.tmp", aCwd, process_id());
		IOHANDLE File = io_open(aPath, IOFLAG_WRITE);
		if(!File)
			return;
		const bool Written = io_write(File, m_vMap.data(), m_vMap.size()) == m_vMap.size();
		io_close(File);
		CDataFileReader Reader;
		if(Written && Reader.Open(s_pStorage, aPath, IStorage::TYPE_ABSOLUTE))
		{
			int GroupStart, GroupNum, LayerStart, LayerNum;
			Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &GroupNum);
			Reader.GetType(MAPITEMTYPE_LAYER, &LayerStart, &LayerNum);
			for(int g = 0; g < GroupNum; g++)
			{
				const CMapItemGroup *pGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
				if(pGroup == nullptr)
					continue;
				for(int l = 0; l < pGroup->m_NumLayers; l++)
				{
					const int Item = pGroup->m_StartLayer + l;
					if(Item < 0 || Item >= LayerNum)
						continue;
					const CMapItemLayer *pLayer = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + Item));
					if(pLayer == nullptr || pLayer->m_Type != LAYERTYPE_QUADS)
						continue;
					const CMapItemLayerQuads *pQuads = static_cast<const CMapItemLayerQuads *>(Reader.GetItem(LayerStart + Item));
					std::vector<uint8_t> &vQuads = m_MapQuads[{g, l}];
					if(pQuads->m_NumQuads > 0)
					{
						const uint8_t *pData = static_cast<const uint8_t *>(Reader.GetData(pQuads->m_Data));
						const int Size = Reader.GetDataSize(pQuads->m_Data);
						if(pData != nullptr && Size >= pQuads->m_NumQuads * (int)sizeof(CQuad))
							vQuads.assign(pData, pData + pQuads->m_NumQuads * sizeof(CQuad));
						Reader.UnloadData(pQuads->m_Data);
					}
				}
			}
			Reader.Close();
		}
		fs_remove(aPath);
	}

	// TexStudio: somebody with areas changes a quad layer: every quad added, changed or removed must lie inside their
	// areas (all 4 corners), or the Everyone areas when they allow all layers
	bool QuadsAllowed(SClient *pClient, int Group, int Layer, const uint8_t *pOp, size_t OpSize)
	{
		if(Group < 0 || OpSize < 9)
			return false;
		std::vector<const SEditArea *> vAreas;
		for(const SEditArea &Area : pClient->m_vAreas)
			vAreas.push_back(&Area);
		if(m_Zone.m_EveryoneAll)
			if(const std::vector<SEditArea> *pPublic = PublicAreas())
				for(const SEditArea &Area : *pPublic)
					vAreas.push_back(&Area);
		if(vAreas.empty())
			return false;
		const uint32_t Num = (uint32_t)pOp[5] | ((uint32_t)pOp[6] << 8) | ((uint32_t)pOp[7] << 16) | ((uint32_t)pOp[8] << 24);
		if(OpSize != 9 + (size_t)Num * sizeof(CQuad))
			return false;
		const uint8_t *pOld;
		size_t NumOld;
		CurrentQuads(Group, Layer, &pOld, &NumOld);
		const bool Allowed = QuadChangesInsideAreas(pOld, NumOld, pOp + 9, Num, sizeof(CQuad), vAreas);
		return Allowed;
	}

	bool TilesAllowed(const SClient *pClient, int Group, int Layer, const uint8_t *pOp, size_t OpSize) const
	{
		if(Group < 0)
			return false;
		std::vector<const SEditArea *> vAreas;
		if(AreaLayer(pClient, Group, Layer))
			for(const SEditArea &Area : pClient->m_vAreas)
				vAreas.push_back(&Area);
		if(m_Zone.m_EveryoneAll || IsGameLayer(Group, Layer))
			if(const std::vector<SEditArea> *pPublic = PublicAreas())
				for(const SEditArea &Area : *pPublic)
					vAreas.push_back(&Area);
		if(vAreas.empty() || OpSize < 18)
			return false;
		const auto &&U32 = [&](size_t Pos) { return (uint32_t)pOp[Pos] | ((uint32_t)pOp[Pos + 1] << 8) | ((uint32_t)pOp[Pos + 2] << 16) | ((uint32_t)pOp[Pos + 3] << 24); };
		const uint32_t Width = U32(5);
		const size_t ExtraSize = pOp[13];
		const uint32_t Num = U32(14);
		const size_t CellSize = 4 + 4 + ExtraSize; // index, CTile, extra
		if(Width == 0 || OpSize < 18 + (size_t)Num * CellSize)
			return false;
		for(uint32_t i = 0; i < Num; i++)
		{
			const uint32_t Index = U32(18 + i * CellSize);
			const int x = Index % Width, y = Index / Width;
			if(std::none_of(vAreas.begin(), vAreas.end(), [&](const SEditArea *pArea) { return pArea->Contains(x, y); }))
				return false;
		}
		return true;
	}

	void HandleKick(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const int Id = Unpacker.GetU8();
		const bool Ban = Unpacker.GetU8() != 0;
		if(Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		SClient *pTarget = FindClient(Id);
		if(!(pClient->m_Flags & PERM_ADMIN) || pTarget == nullptr || pTarget == pClient || (pTarget->m_Flags & FLAG_OWNER))
			return;

		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "%s %s %s", pClient->m_Name.c_str(), Ban ? "banned" : "kicked", pTarget->m_Name.c_str());
		const std::string TargetName = pTarget->m_Name;
		const std::string Ip = AddressIp(pTarget->m_Addr);
		if(Ban && !(pClient->m_Flags & FLAG_OWNER) && AddressIp(pClient->m_Addr) == Ip)
		{
			CEditorPacker Packer;
			Packer.AddStr("This person has your IP address, a ban would include you. Use kick instead.");
			Send(pClient, MakeFrame(S_NOTICE, Packer));
			return;
		}
		if(Ban)
		{
			m_vBans.push_back({m_NextBanId++, Ip, TargetName});
			m_Profiles.erase({TargetName, Ip});
			SaveProfiles();
			// everybody on this address is banned, except the host
			for(auto &pOther : m_vpClients)
				if(pOther->m_Authed && !pOther->m_Drop && !(pOther->m_Flags & FLAG_OWNER) && AddressIp(pOther->m_Addr) == Ip)
					Reject(pOther.get(), "You were banned from this server.");
		}
		else
		{
			Reject(pTarget, "You were kicked from this server.");
		}
		Notice(aBuf);
		if(Ban)
			BroadcastBans();
		BroadcastRoster();
	}

	void HandleUnban(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const uint32_t Id = Unpacker.GetU32();
		if(Unpacker.Error())
		{
			pClient->m_Drop = true;
			return;
		}
		if(!(pClient->m_Flags & PERM_ADMIN))
			return;
		const auto Ban = std::find_if(m_vBans.begin(), m_vBans.end(), [&](const SBan &Other) { return Other.m_Id == Id; });
		if(Ban == m_vBans.end())
			return;
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "%s unbanned %s", pClient->m_Name.c_str(), Ban->m_Name.c_str());
		m_vBans.erase(Ban);
		SaveProfiles();
		Notice(aBuf);
		BroadcastBans();
	}

	void HandleLoadMap(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const std::string SavePath = Unpacker.GetStr(IO_MAX_PATH_LENGTH);
		std::vector<std::string> vGroups;
		std::vector<std::pair<int, int>> vGameLayers;
		if(!ReadGroups(Unpacker, vGroups) || !ReadGameLayers(Unpacker, vGameLayers))
		{
			pClient->m_Drop = true;
			return;
		}
		if(!(pClient->m_Flags & FLAG_OWNER) || SavePath.empty())
			return;

		m_Config.m_SavePath = SavePath;
		SetMapBytes(Unpacker.Current(), Unpacker.Remaining());
		m_vLog.clear();
		m_Epoch++;
		m_Seq++;
		m_vGroupKeys = std::move(vGroups);
		m_vGameLayers = std::move(vGameLayers);

		const char *pMapName = fs_filename(SavePath.c_str());
		CEditorPacker NamePacker;
		NamePacker.AddStr(pMapName);
		Broadcast(MakeFrame(S_MAP_NAME, NamePacker), pClient);
		CEditorPacker Packer;
		Packer.AddU32(m_Epoch);
		Packer.AddU32(m_Seq);
		Broadcast(MakeFrame(S_SNAPSHOT, Packer.m_vData.data(), Packer.m_vData.size(), m_vMap.data(), m_vMap.size()), pClient);
		Send(pClient, MakeFrame(S_LOAD_RESULT, Packer));
		LoadAreasForMap();
		BroadcastRoster();

		char aBuf[IO_MAX_PATH_LENGTH + 32];
		str_format(aBuf, sizeof(aBuf), "The host loaded %s", pMapName);
		Notice(aBuf);

		// TexStudio: not when the game server is already on it (the host followed a sv_map in the game)
		const std::string GameMap = GameMapName(SavePath);
		if(!GameMap.empty() && GameMap != m_GameMapNow)
		{
			m_GameMapNow = GameMap;
			GameCommand("change_map " + QuoteArgument(GameMap));
		}
	}

	void NoticeTo(SClient *pClient, const char *pText)
	{
		CEditorPacker Packer;
		Packer.AddStr(pText);
		Send(pClient, MakeFrame(S_NOTICE, Packer));
	}

	// TexStudio: "admin_password" of an own server (cocreate_server.cfg): the right password makes the person an admin
	void HandleAdminLogin(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		const uint8_t *pResponse = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		if(pResponse == nullptr)
			return;
		const int Mode = Unpacker.Remaining() > 0 ? Unpacker.GetU8() : 0;
		const bool Automatic = Mode != 0;
		// TexStudio: mode 2 = log out: a normal person again (auto zones give a zone)
		if(Mode == 2)
		{
			if(!(pClient->m_Flags & PERM_ADMIN) || (pClient->m_Flags & FLAG_OWNER))
				return;
			pClient->m_Flags = WithAdminRights(pClient->m_Flags & ~(PERM_ADMIN | PERM_SAVE | PERM_AUTO_RELOAD));
			StoreProfile(pClient);
			GiveAutoZone(pClient);
			BroadcastRoster();
			char aBuf[256];
			str_format(aBuf, sizeof(aBuf), "%s is no longer an admin", pClient->m_Name.c_str());
			Notice(aBuf);
			log_info(LOG_SCOPE, "%s", aBuf);
			return;
		}
		if(m_Config.m_AdminPassword.empty())
		{
			if(!Automatic)
				NoticeTo(pClient, "This server has no admin password.");
			return;
		}
		// TexStudio: an admin keeps their zone (areas don't limit admins), they edit everywhere
		if(pClient->m_Flags & PERM_ADMIN)
		{
			if(!Automatic)
				NoticeTo(pClient, "You are already an admin.");
			return;
		}
		const std::string Ip = AddressIp(pClient->m_Addr);
		SIpGuard &Guard = IsLoopback(Ip) ? m_LoopbackGuard : m_IpGuards[Ip];
		if(!IsLoopback(Ip) && Guard.m_BlockedUntil > Now())
		{
			NoticeTo(pClient, "Too many wrong passwords. Try again later.");
			return;
		}
		const SHA256_DIGEST Expected = SecretResponse(pClient->m_aSalt, m_Config.m_AdminPassword.c_str());
		if(mem_comp(&Expected, pResponse, sizeof(Expected)) != 0)
		{
			if(Now() - Guard.m_FirstWrong > WRONG_PASSWORD_WINDOW_SECONDS)
			{
				Guard.m_WrongPasswords = 0;
				Guard.m_FirstWrong = Now();
			}
			if(++Guard.m_WrongPasswords >= MAX_WRONG_PASSWORDS && !IsLoopback(Ip))
			{
				Guard.m_WrongPasswords = 0;
				Guard.m_BlockedUntil = Now() + BLOCK_SECONDS;
				log_info(LOG_SCOPE, "Blocked %s for wrong admin passwords", Ip.c_str());
			}
			NoticeTo(pClient, "Wrong admin password.");
			return;
		}
		Guard.m_WrongPasswords = 0;
		pClient->m_Flags = WithAdminRights(pClient->m_Flags | PERM_ADMIN | PERM_SAVE | PERM_AUTO_RELOAD);
		StoreProfile(pClient);
		SendBans(pClient);
		BroadcastRoster();
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "%s logged in as admin", pClient->m_Name.c_str());
		Notice(aBuf);
		log_info(LOG_SCOPE, "%s", aBuf);
	}

	// TexStudio: a save with only the parts of the map file that changed; the rest comes from the last saved file or the
	// map snapshot (both sides have them). A base the server doesn't have: the client sends the whole map.
	void HandleSaveDelta(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		if(!(pClient->m_Flags & PERM_SAVE))
			return;
		const bool Auto = Unpacker.GetU8() != 0;
		const uint8_t *pBaseHash = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		const uint32_t NewSize = Unpacker.GetU32();
		if(Unpacker.Error() || NewSize == 0 || NewSize > 4 * MAX_FRAME_SIZE)
			return;
		const std::vector<uint8_t> *pBase = nullptr;
		for(const std::vector<uint8_t> *pCandidate : {&m_vSaved, &m_vMap})
		{
			if(pCandidate->empty())
				continue;
			const SHA256_DIGEST Hash = sha256(pCandidate->data(), pCandidate->size());
			if(mem_comp(&Hash, pBaseHash, sizeof(Hash)) == 0)
			{
				pBase = pCandidate;
				break;
			}
		}
		std::vector<uint8_t> vNew;
		bool Ok = pBase != nullptr;
		if(Ok)
		{
			vNew.reserve(NewSize);
			while(Ok && Unpacker.Remaining() > 0)
			{
				const int Kind = Unpacker.GetU8();
				if(Kind == 0)
				{
					const uint32_t Len = Unpacker.GetU32();
					const uint8_t *pBytes = Unpacker.GetRaw(Len);
					Ok = pBytes != nullptr && vNew.size() + Len <= NewSize;
					if(Ok)
						vNew.insert(vNew.end(), pBytes, pBytes + Len);
				}
				else if(Kind == 1)
				{
					const uint32_t Offset = Unpacker.GetU32();
					const uint32_t Len = Unpacker.GetU32();
					Ok = !Unpacker.Error() && (uint64_t)Offset + Len <= pBase->size() && vNew.size() + Len <= NewSize;
					if(Ok)
						vNew.insert(vNew.end(), pBase->begin() + Offset, pBase->begin() + Offset + Len);
				}
				else
					Ok = false;
			}
			Ok = Ok && !Unpacker.Error() && vNew.size() == NewSize;
		}
		if(!Ok)
		{
			Send(pClient, MakeFrame(S_SAVE_FULL));
			return;
		}
		HandleSave(pClient, vNew.data(), vNew.size(), Auto);
	}

	// TexStudio: a save that sends only the changed data blocks; the standard .map is assembled here from
	// the block store and written through the normal save path. Any mismatch asks for the whole map.
	void HandleSaveBlocks(SClient *pClient, CEditorUnpacker &Unpacker)
	{
		if(!(pClient->m_Flags & PERM_SAVE))
			return;
		const bool Auto = Unpacker.GetU8() != 0;
		const uint8_t *pBaseHash = Unpacker.GetRaw(sizeof(SHA256_DIGEST));
		const std::vector<uint8_t> *pBase = pBaseHash != nullptr ? FindBaseByHash(pBaseHash) : nullptr;
		std::vector<uint8_t> vNew;
		if(pBase == nullptr || !ReadChangedBlocks(Unpacker, pBase->data(), pBase->size(), vNew))
		{
			Send(pClient, MakeFrame(S_SAVE_FULL));
			return;
		}
		HandleSave(pClient, vNew.data(), vNew.size(), Auto);
	}

	static int CollectBackup(const char *pName, int IsDir, int DirType, void *pUser)
	{
		if(!IsDir)
			static_cast<std::vector<std::string> *>(pUser)->emplace_back(pName);
		return 0;
	}

	void KeepBackup(const std::vector<uint8_t> &vOld, const char *pWho)
	{
		const std::string &Path = m_Config.m_SavePath;
		char aDir[IO_MAX_PATH_LENGTH];
		str_copy(aDir, Path.c_str());
		if(fs_parent_dir(aDir) != 0)
			str_copy(aDir, ".");
		char aBackups[IO_MAX_PATH_LENGTH];
		str_format(aBackups, sizeof(aBackups), "%s/backups", aDir);
		if(fs_makedir(aBackups) != 0)
		{
			log_warn(LOG_SCOPE, "Could not make the folder '%s'", aBackups);
			return;
		}
		char aName[IO_MAX_PATH_LENGTH];
		fs_split_file_extension(fs_filename(Path.c_str()), aName, sizeof(aName));
		char aTime[64];
		str_timestamp_format(aTime, sizeof(aTime), "%Y-%m-%d_%H-%M-%S");
		char aFile[IO_MAX_PATH_LENGTH];
		str_format(aFile, sizeof(aFile), "%s/%s_%s.map", aBackups, aName, aTime);
		IOHANDLE File = io_open(aFile, IOFLAG_WRITE);
		if(!File)
			return;
		const bool Ok = io_write(File, vOld.data(), vOld.size()) == vOld.size();
		io_close(File);
		log_info(LOG_SCOPE, "Big change by %s: the map before it is kept as %s%s", pWho, aFile, Ok ? "" : " (write failed)");
		// only the newest 30 copies of this map (the names sort by time)
		std::vector<std::string> vFiles;
		fs_listdir(aBackups, CollectBackup, 0, &vFiles);
		const std::string Prefix = std::string(aName) + "_";
		std::vector<std::string> vOurs;
		for(const std::string &Name : vFiles)
			if(str_startswith(Name.c_str(), Prefix.c_str()) && str_endswith(Name.c_str(), ".map"))
				vOurs.push_back(Name);
		std::sort(vOurs.begin(), vOurs.end());
		for(size_t i = 0; i + 30 < vOurs.size(); i++)
		{
			char aOld[IO_MAX_PATH_LENGTH];
			str_format(aOld, sizeof(aOld), "%s/%s", aBackups, vOurs[i].c_str());
			if(fs_remove(aOld) != 0)
				log_warn(LOG_SCOPE, "Could not remove the old copy '%s'", aOld);
		}
	}

	void HandleSave(SClient *pClient, const uint8_t *pData, size_t Size, bool Auto = false)
	{
		if(!(pClient->m_Flags & PERM_SAVE))
			return;
		// datafile magic, big and little endian
		if(Size < 4 || (mem_comp(pData, "DATA", 4) != 0 && mem_comp(pData, "ATAD", 4) != 0))
			return;
		{
			std::vector<uint8_t> vOldFile;
			const std::vector<uint8_t> *pOld = &m_vSaved;
			if(m_vSaved.empty())
			{
				void *pFile;
				unsigned FileSize;
				IOHANDLE OldFile = io_open(m_Config.m_SavePath.c_str(), IOFLAG_READ);
				if(OldFile)
				{
					if(io_read_all(OldFile, &pFile, &FileSize))
					{
						vOldFile.assign((uint8_t *)pFile, (uint8_t *)pFile + FileSize);
						free(pFile);
					}
					io_close(OldFile);
				}
				pOld = vOldFile.empty() ? &m_vMap : &vOldFile;
			}
			if(RefuseEmptying(pClient, *pOld, pData, Size, Auto ? "Autosave" : "Saving"))
			{
				CEditorPacker Packer;
				Packer.AddU8(pClient->m_Id);
				Packer.AddU8(0);
				Send(pClient, MakeFrame(S_SAVED, Packer)); // the editor stops waiting (nothing was written)
				return;
			}
			// TexStudio: a save that changes a lot (a quarter more or less in the tile data/quads or the file) keeps a copy
			// of the map before it in maps/backups/ (the newest 30 of this map stay)
			const int64_t OldProxy = MapContentProxy(pOld->data(), pOld->size());
			const int64_t NewProxy = MapContentProxy(pData, Size);
			const auto &&Big = [](int64_t Old, int64_t New) { return Old > 0 && (New * 4 < Old * 3 || New * 3 > Old * 4); };
			if(!pOld->empty() && (Big(OldProxy, NewProxy) || Big((int64_t)pOld->size(), (int64_t)Size)))
				KeepBackup(*pOld, pClient->m_Name.c_str());
		}

		char aBuf[512];
		const std::string &Path = m_Config.m_SavePath;
		const std::string TmpPath = Path + ".tmp";
		IOHANDLE File = io_open(TmpPath.c_str(), IOFLAG_WRITE);
		bool Success = false;
		if(File)
		{
			Success = io_write(File, pData, Size) == Size;
			Success = io_close(File) == 0 && Success;
		}
		if(Success)
		{
			if(fs_is_file(Path.c_str()))
			{
				const std::string BackupPath = Path + ".bak";
				if(fs_is_file(BackupPath.c_str()) && fs_remove(BackupPath.c_str()) != 0)
					log_warn(LOG_SCOPE, "Failed to remove old backup '%s'", BackupPath.c_str());
				if(fs_rename(Path.c_str(), BackupPath.c_str()) != 0)
					log_warn(LOG_SCOPE, "Failed to back up '%s'", Path.c_str());
			}
			Success = fs_rename(TmpPath.c_str(), Path.c_str()) == 0;
		}
		if(Success)
		{
			// TexStudio: the areas / zones are kept with every map save too (they are also kept at every change)
			SaveProfiles();
			m_vSaved.assign(pData, pData + Size);
			RefreshBlockStore(m_SavedStore, m_vSaved);
			str_format(aBuf, sizeof(aBuf), Auto ? "The map was saved (autosave by %s)" : "%s saved the map", pClient->m_Name.c_str());
		}
		else
			str_format(aBuf, sizeof(aBuf), "Saving failed for %s", pClient->m_Name.c_str());
		Notice(aBuf);
		if(Success)
		{
			// the own game server reloads directly, a server that runs elsewhere needs a client with rcon
			// TexStudio: an admin's save reloads the game map like the host's (before only with "Autoreload after saving")
			const bool Reload = !Auto && (pClient->m_Flags & (PERM_AUTO_RELOAD | PERM_ADMIN)) != 0;
			// TexStudio: staged swap - players keep playing on the old map while
			// TexStudio clients preload only the changed blocks; the game server
			// swaps when they are ready (or after the timeout) and falls back to
			// the immediate hot_reload when staging is impossible/disabled
			const bool Reloaded = Reload && GameCommand("staged_hot_reload");
			CEditorPacker Packer;
			Packer.AddU8(pClient->m_Id);
			Packer.AddU8(Reload && !Reloaded ? 1 : 0);
			Broadcast(MakeFrame(S_SAVED, Packer));
		}
	}

	void HandleFrame(SClient *pClient, int Type, const uint8_t *pPayload, size_t Size)
	{
		CEditorUnpacker Unpacker(pPayload, Size);
		if(!pClient->m_Authed)
		{
			if(Type == C_HELLO)
				HandleHello(pClient, Unpacker);
			else
				pClient->m_Drop = true;
			return;
		}

		switch(Type)
		{
		case C_SNAPSHOT:
			HandleSnapshot(pClient, Unpacker);
			break;
		case C_OP:
			HandleOperation(pClient, Unpacker);
			break;
		case C_CURSOR:
		{
			const float X = Unpacker.GetF32();
			const float Y = Unpacker.GetF32();
			const int CursorType = Unpacker.GetU8();
			if(Unpacker.Error())
				break;
			CEditorPacker Packer;
			Packer.AddU8(pClient->m_Id);
			Packer.AddF32(X);
			Packer.AddF32(Y);
			Packer.AddU8(CursorType);
			const CFrame pFrame = MakeFrame(S_CURSOR, Packer);
			// cursors are the first thing to give up on a slow connection
			for(auto &pOther : m_vpClients)
				if(pOther->m_Authed && !pOther->m_Drop && pOther.get() != pClient && pOther->m_SendBacklog < MAX_CURSOR_BACKLOG)
					Send(pOther.get(), pFrame);
			break;
		}
		case C_SET_PERMISSIONS:
			HandleSetPermissions(pClient, Unpacker);
			break;
		case C_SAVE:
			HandleSave(pClient, Unpacker.Current(), Unpacker.Remaining());
			break;
		case C_AUTOSAVE:
			HandleSave(pClient, Unpacker.Current(), Unpacker.Remaining(), true);
			break;
		case C_SAVE_DELTA:
			HandleSaveDelta(pClient, Unpacker);
			break;
		case C_SAVE_BLOCKS:
			HandleSaveBlocks(pClient, Unpacker);
			break;
		case C_ADMIN_LOGIN:
			HandleAdminLogin(pClient, Unpacker);
			break;
		case C_GROUPS:
			if((pClient->m_Flags & PERM_EDIT_ALL) && !AreasOnly(pClient))
			{
				std::vector<std::string> vGroups;
				std::vector<std::pair<int, int>> vGameLayers;
				if(ReadGroups(Unpacker, vGroups) && ReadGameLayers(Unpacker, vGameLayers))
				{
					m_vGroupKeys = std::move(vGroups);
					m_vGameLayers = std::move(vGameLayers);
					BroadcastRoster();
				}
			}
			break;
		case C_RESYNC:
		{
			// TexStudio: the client may say which snapshot it already has (changed-block resync)
			const uint8_t *pBaseHash = Unpacker.Remaining() >= sizeof(SHA256_DIGEST) ? Unpacker.GetRaw(sizeof(SHA256_DIGEST)) : nullptr;
			SendMapState(pClient, pBaseHash);
			break;
		}
		case C_STOP:
			if(pClient->m_Flags & FLAG_OWNER)
				m_Stop = true;
			break;
		case C_LOAD_MAP:
			HandleLoadMap(pClient, Unpacker);
			break;
		case C_KICK:
			HandleKick(pClient, Unpacker);
			break;
		case C_UNBAN:
			HandleUnban(pClient, Unpacker);
			break;
		case C_SET_AREAS:
			HandleSetAreas(pClient, Unpacker);
			break;
		case C_ZONE_SETTINGS:
			HandleZoneSettings(pClient, Unpacker);
			break;
		case C_GROW_ZONE:
			HandleGrowZone(pClient, Unpacker);
			break;
		case C_CLEAR_ZONES:
			HandleClearZones(pClient);
			break;
		case C_DELETE_AREA:
			HandleDeleteArea(pClient, Unpacker);
			break;
		default:
			pClient->m_Drop = true;
			break;
		}
	}

	bool PumpReceive(SClient *pClient)
	{
		bool Activity = false;
		// TexStudio: frames that came together with the close are still handled (the host's Stop is sent right
		// before it closes; dropping them kept the server running after "Stop your server")
		bool Closed = false;
		uint8_t aBuffer[64 * 1024];
		// bounded so that one client can't starve the others
		for(int i = 0; i < 64; i++)
		{
			const int Bytes = net_tcp_recv(pClient->m_Socket, aBuffer, sizeof(aBuffer));
			if(Bytes == 0 || (Bytes < 0 && !net_would_block()))
			{
				Closed = true;
				break;
			}
			if(Bytes < 0)
				break;
			Activity = true;
			pClient->m_vReceive.insert(pClient->m_vReceive.end(), aBuffer, aBuffer + Bytes);
		}

		size_t Pos = 0;
		while(!pClient->m_Drop && pClient->m_vReceive.size() - Pos >= 5)
		{
			const uint8_t *pHeader = pClient->m_vReceive.data() + Pos;
			const uint32_t Length = (uint32_t)pHeader[0] | ((uint32_t)pHeader[1] << 8) | ((uint32_t)pHeader[2] << 16) | ((uint32_t)pHeader[3] << 24);
			const uint32_t MaxSize = !pClient->m_Authed ? MAX_FRAME_SIZE_PREAUTH : (pClient->m_Flags & (PERM_EDIT_ALL | PERM_SAVE)) ? MAX_FRAME_SIZE : MAX_FRAME_SIZE_NO_MAP;
			if(Length == 0 || Length > MaxSize)
			{
				pClient->m_Drop = true;
				break;
			}
			if(pClient->m_vReceive.size() - Pos < 4 + (size_t)Length)
				break;
			// TexStudio: a client sending frames without end is dropped and its IP blocked
			if(Now() != pClient->m_FrameSecond)
			{
				pClient->m_FrameSecond = Now();
				pClient->m_FramesThisSecond = 0;
			}
			if(++pClient->m_FramesThisSecond > MAX_FRAMES_PER_SECOND)
			{
				Block(AddressIp(pClient->m_Addr), "frame flood");
				pClient->m_Drop = true;
				break;
			}
			HandleFrame(pClient, pHeader[4], pHeader + 5, Length - 1);
			Pos += 4 + (size_t)Length;
		}
		if(Pos > 0)
			pClient->m_vReceive.erase(pClient->m_vReceive.begin(), pClient->m_vReceive.begin() + Pos);
		if(Closed)
			pClient->m_Drop = true;
		return Activity;
	}

	bool PumpSend(SClient *pClient)
	{
		bool Activity = false;
		while(!pClient->m_Sending.empty())
		{
			const std::vector<uint8_t> &vFrame = *pClient->m_Sending.front();
			const size_t Left = vFrame.size() - pClient->m_SendOffset;
			const int Bytes = net_tcp_send(pClient->m_Socket, vFrame.data() + pClient->m_SendOffset, std::min<size_t>(Left, 256 * 1024));
			if(Bytes == 0)
				break; // never spin on a zero-byte send
			if(Bytes < 0)
			{
				if(!net_would_block())
				{
					pClient->m_Sending.clear();
					pClient->m_SendBacklog = 0;
					pClient->m_Drop = true;
				}
				break;
			}
			Activity = true;
			pClient->m_SendOffset += Bytes;
			pClient->m_SendBacklog -= Bytes;
			if(pClient->m_SendOffset == vFrame.size())
			{
				pClient->m_Sending.pop_front();
				pClient->m_SendOffset = 0;
			}
		}
		return Activity;
	}

	void PumpDiscovery()
	{
		NETADDR From;
		unsigned char *pData;
		int Size;
		while((Size = net_udp_recv(m_Udp, &From, &pData)) >= 0)
		{
			if(Size < DISCOVERY_MAGIC_SIZE || mem_comp(pData, DISCOVERY_REQUEST, DISCOVERY_MAGIC_SIZE) != 0)
				continue;
			// TexStudio: answers are limited (per IP and in all), so the server can't be used to flood others
			if(Now() != m_DiscoverySecond)
			{
				m_DiscoverySecond = Now();
				m_DiscoveryThisSecond = 0;
			}
			if(++m_DiscoveryThisSecond > MAX_DISCOVERY_PER_SECOND)
				continue;
			{
				const std::string Ip = AddressIp(From);
				if(!IsLoopback(Ip))
				{
					SIpGuard &Guard = m_IpGuards[Ip];
					if(Now() - Guard.m_DiscoveryWindow >= 10)
					{
						Guard.m_DiscoveryWindow = Now();
						Guard.m_Discovery = 0;
					}
					if(++Guard.m_Discovery > MAX_DISCOVERY_PER_IP || Guard.m_BlockedUntil > Now())
						continue;
				}
			}
			CEditorPacker Packer;
			Packer.AddRaw(DISCOVERY_RESPONSE, DISCOVERY_MAGIC_SIZE);
			Packer.AddU8(m_Config.m_Password.empty() ? 0 : 1);
			Packer.AddU8(NumAuthed());
			Packer.AddU8(MaxClients());
			Packer.AddU16(m_Config.m_Port);
			Packer.AddStr(m_Config.m_Name.c_str());
			Packer.AddU32(RoomId()); // TexStudio: the same room found several ways (network, DDNet list, relay) is shown once
			net_udp_send(m_Udp, &From, Packer.m_vData.data(), Packer.m_vData.size());
		}
	}

	void AcceptClients()
	{
		NETSOCKET Socket;
		NETADDR Addr;
		while(net_tcp_accept(m_Listen, &Socket, &Addr) >= 0 && Socket != nullptr)
		{
			if(m_vpClients.size() >= (size_t)MAX_EDITOR_CLIENTS * 2)
			{
				net_tcp_close(Socket);
				continue;
			}
			// TexStudio: too many connections from one IP: closed, and a flood blocks the IP
			if(!AllowConnection(Addr, true))
			{
				net_tcp_close(Socket);
				continue;
			}
			AddClient(Socket, Addr);
		}
	}

	void AddClient(NETSOCKET Socket, const NETADDR &Addr)
	{
		if(m_vpClients.size() >= (size_t)MAX_EDITOR_CLIENTS * 2)
		{
			net_tcp_close(Socket);
			return;
		}
		net_set_non_blocking(Socket);
		net_tcp_set_nodelay(Socket);
		auto pClient = std::make_unique<SClient>();
		pClient->m_Socket = Socket;
		pClient->m_Addr = Addr;
		pClient->m_ConnectTime = Now();
		secure_random_fill(pClient->m_aSalt, sizeof(pClient->m_aSalt));

		CEditorPacker Packer;
		Packer.AddU32(VERSION);
		Packer.AddRaw(pClient->m_aSalt, sizeof(pClient->m_aSalt));
		Packer.AddU8(m_Config.m_Password.empty() ? 0 : 1);
		Send(pClient.get(), MakeFrame(S_CHALLENGE, Packer));
		m_vpClients.push_back(std::move(pClient));
	}

	// TexStudio: admins get the game server's rcon password, so their TexStudio logs in to the game's rcon like the host's;
	// taking admin away sends an empty one (their TexStudio logs out)
	void SendGameRcon()
	{
		if(m_Config.m_GameRcon.empty())
			return;
		for(auto &pClient : m_vpClients)
		{
			const bool Want = pClient->m_Authed && !pClient->m_Drop && (pClient->m_Flags & PERM_ADMIN) != 0;
			if(Want == pClient->m_GameRconSent || !pClient->m_Authed || pClient->m_Drop)
				continue;
			pClient->m_GameRconSent = Want;
			CEditorPacker Packer;
			Packer.AddStr(Want ? m_Config.m_GameRcon.c_str() : "");
			Send(pClient.get(), MakeFrame(S_GAME_RCON, Packer));
		}
	}

	void DropClients()
	{
		bool RosterChanged = false;
		for(size_t i = 0; i < m_vpClients.size();)
		{
			SClient *pClient = m_vpClients[i].get();
			if(!pClient->m_Authed && !pClient->m_Drop && Now() - pClient->m_ConnectTime > PREAUTH_TIMEOUT_SECONDS)
				pClient->m_Drop = true;
			// let the reason of a rejection reach the client
			if(!pClient->m_Drop || !pClient->m_Sending.empty())
			{
				i++;
				continue;
			}
			if(pClient->m_Authed)
			{
				char aBuf[256];
				str_format(aBuf, sizeof(aBuf), "%s left", pClient->m_Name.c_str());
				RosterChanged = true;
				net_tcp_close(pClient->m_Socket);
				m_vpClients.erase(m_vpClients.begin() + i);
				Notice(aBuf);
				continue;
			}
			net_tcp_close(pClient->m_Socket);
			m_vpClients.erase(m_vpClients.begin() + i);
		}
		if(RosterChanged)
			BroadcastRoster();
	}

public:
	bool Init(SConfig Config)
	{
		m_Config = std::move(Config);
		m_StartTime = m_LastClientTime = Now();
		m_ParentWatch.Init(m_Config.m_ParentPid);
		LoadProfiles();

		void *pMapData;
		unsigned MapSize;
		IOHANDLE MapFile = io_open(m_Config.m_MapFile.c_str(), IOFLAG_READ);
		if(!MapFile || !io_read_all(MapFile, &pMapData, &MapSize))
		{
			if(MapFile)
				io_close(MapFile);
			log_error(LOG_SCOPE, "Failed to read map file '%s'", m_Config.m_MapFile.c_str());
			return false;
		}
		io_close(MapFile);
		m_vMap.assign(static_cast<uint8_t *>(pMapData), static_cast<uint8_t *>(pMapData) + MapSize);
		m_MapQuadsValid = false;
		free(pMapData);
		RefreshBlockStore(m_MapStore, m_vMap);
		// TexStudio: the saved file is the base of saves that send only the changed parts
		if(IOHANDLE SavedFile = io_open(m_Config.m_SavePath.c_str(), IOFLAG_READ))
		{
			void *pSaved;
			unsigned SavedSize;
			if(io_read_all(SavedFile, &pSaved, &SavedSize))
			{
				m_vSaved.assign(static_cast<uint8_t *>(pSaved), static_cast<uint8_t *>(pSaved) + SavedSize);
				free(pSaved);
				RefreshBlockStore(m_SavedStore, m_vSaved);
			}
			io_close(SavedFile);
		}
		if(m_Config.m_AutoZones >= 0)
			m_Zone.m_On = m_Config.m_AutoZones != 0;
		if(m_Config.m_ZoneW > 0)
			m_Zone.m_W = m_Config.m_ZoneW;
		if(m_Config.m_ZoneH > 0)
			m_Zone.m_H = m_Config.m_ZoneH;
		if(m_Config.m_GameOnly)
		{
			StartGameServer();
			return m_GameProcess != INVALID_PROCESS;
		}

		NETADDR BindAddr;
		mem_zero(&BindAddr, sizeof(BindAddr));
		BindAddr.type = NETTYPE_IPV4 | NETTYPE_IPV6;
		BindAddr.port = m_Config.m_Port;
		m_Listen = net_tcp_create(BindAddr);
		if(!m_Listen || net_tcp_listen(m_Listen, 16) != 0 || net_set_non_blocking(m_Listen) != 0)
		{
			log_error(LOG_SCOPE, "Failed to listen on TCP port %d. Is it already in use?", m_Config.m_Port);
			return false;
		}
		m_Udp = net_udp_create(BindAddr);
		if(!m_Udp)
		{
			log_error(LOG_SCOPE, "Failed to open UDP port %d. Is it already in use?", m_Config.m_Port);
			return false;
		}
		log_info(LOG_SCOPE, "'%s' is running on port %d", m_Config.m_Name.c_str(), m_Config.m_Port);
		StartGameServer();
		return true;
	}

	void Run()
	{
		// TexStudio: only the game server: wait until it closes
		if(m_Config.m_GameOnly)
		{
			while(m_GameProcess != INVALID_PROCESS && process_is_alive(m_GameProcess))
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
			log_info(LOG_SCOPE, "The game server closed");
			return;
		}
		while(!m_Stop)
		{
			AcceptClients();
			PumpDiscovery();
			PumpGameInfo();
			PumpEcon();
			bool Activity = PumpRelay();
			for(auto &pClient : m_vpClients)
			{
				if(!pClient->m_Drop)
					Activity |= PumpReceive(pClient.get());
				Activity |= PumpSend(pClient.get());
				// a rejected client whose message can't be delivered anymore
				if(pClient->m_Drop && !pClient->m_Sending.empty() && Now() - pClient->m_ConnectTime > PREAUTH_TIMEOUT_SECONDS)
				{
					pClient->m_Sending.clear();
					pClient->m_SendBacklog = 0;
				}
			}
			DropClients();
			SendGameRcon();
			PruneGuards();

			if(NumAuthed() > 0)
				m_LastClientTime = Now();
			// TexStudio: stays on when everybody has gone; it stops with the host leaving, Stop server, or the game closing
			if(Now() != m_LastParentCheck)
			{
				m_LastParentCheck = Now();
				if(m_ParentWatch.IsGone())
				{
					log_info(LOG_SCOPE, "The game that started this server was closed, shutting down");
					m_Stop = true;
				}
			}
			if(!Activity)
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		for(auto &pClient : m_vpClients)
			net_tcp_close(pClient->m_Socket);
		m_vpClients.clear();
		if(m_RelaySocket != nullptr)
			net_tcp_close(m_RelaySocket);
		if(m_InfoSocket != nullptr)
			net_udp_close(m_InfoSocket);
		StopGameServer();
	}
};

static bool ReadConfig(const char *pPath, SConfig &Config)
{
	IOHANDLE File = io_open(pPath, IOFLAG_READ);
	if(!File)
		return false;
	char *pContent = io_read_all_str(File);
	io_close(File);
	if(!pContent)
		return false;

	const char *pLine = pContent;
	while(pLine && *pLine)
	{
		const char *pEnd = str_find(pLine, "\n");
		std::string Line = pEnd ? std::string(pLine, pEnd - pLine) : std::string(pLine);
		pLine = pEnd ? pEnd + 1 : nullptr;
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		// TexStudio: "# ..." comments (whole line, or after a space)
		if(!Line.empty() && Line[0] == '#')
			continue;
		const size_t Comment = Line.find(" #");
		if(Comment != std::string::npos)
			Line.erase(Comment);
		while(!Line.empty() && (Line.back() == ' ' || Line.back() == '\t'))
			Line.pop_back();
		const size_t Space = Line.find(' ');
		if(Space == std::string::npos)
			continue;
		const std::string Key = Line.substr(0, Space);
		const std::string Value = Line.substr(Space + 1);
		if(Key == "name")
			Config.m_Name = Value;
		else if(Key == "port" || Key == "cocreate_port")
			Config.m_Port = str_toint(Value.c_str());
		else if(Key == "password")
			Config.m_Password = Value;
		else if(Key == "owner_token")
			Config.m_OwnerToken = Value;
		else if(Key == "game_server")
			Config.m_GameServer = Value;
		else if(Key == "game_binary")
			Config.m_GameBinary = Value;
		else if(Key == "game_rcon")
			Config.m_GameRcon = Value;
		else if(Key == "map")
			Config.m_MapFile = Value;
		else if(Key == "save")
			Config.m_SavePath = Value;
		else if(Key == "profiles")
			Config.m_ProfilesFile = Value;
		else if(Key == "parent_pid")
			Config.m_ParentPid = str_toint(Value.c_str());
		else if(Key == "relay")
			Config.m_Relay = Value;
		else if(Key == "register")
			Config.m_Register = str_toint(Value.c_str()) != 0;
		else if(Key == "practice")
			Config.m_Practice = str_toint(Value.c_str()) != 0;
		else if(Key == "staged_reload")
			Config.m_StagedReload = str_toint(Value.c_str()) != 0;
		else if(Key == "staged_timeout")
			Config.m_StagedTimeout = str_toint(Value.c_str());
		else if(Key == "admin_password")
			Config.m_AdminPassword = Value;
		else if(Key == "rcon_password")
			Config.m_GameRcon = Value;
		else if(Key == "max_players")
			Config.m_MaxClients = str_toint(Value.c_str());
		else if(Key == "game_max_players")
			Config.m_GameMaxClients = str_toint(Value.c_str());
		else if(Key == "auto_zones")
			Config.m_AutoZones = str_toint(Value.c_str()) != 0 ? 1 : 0;
		else if(Key == "zone_width")
			Config.m_ZoneW = str_toint(Value.c_str());
		else if(Key == "zone_height")
			Config.m_ZoneH = str_toint(Value.c_str());
		else if(Key == "online")
			Config.m_Relay = str_toint(Value.c_str()) != 0 ? DEFAULT_RELAYS : "";
		else if(Key == "relays")
			Config.m_Relay = Value;
	}
	free(pContent);
	return true;
}

// TexStudio: an own server's settings file, written with these lines when it doesn't exist yet
static bool WriteExampleSettings(const char *pPath)
{
	char aAdmin[17], aRcon[17];
	secure_random_password(aAdmin, sizeof(aAdmin), 16);
	secure_random_password(aRcon, sizeof(aRcon), 16);
	char aText[4096];
	str_format(aText, sizeof(aText),
		"# TexStudio co-create server settings. Lines \"name value\", # starts a comment.\n"
		"# Start TexStudio-CoCreate-Server.exe (co-create only), TexStudio-Game-Server.exe (game only)\n"
		"# or TexStudio-Both-Servers.exe (both). Change a line, then start the server again.\n"
		"\n"
		"name My co-create server   # \" [co-create]\" is added to the game server's name\n"
		"cocreate_port %d         # co-create port (TCP + UDP); the game server uses this port + 200 (%d)\n"
		"max_players 64             # co-create people at once (max 128)\n"
		"game_max_players 64        # game server players (max 128)\n"
		"password                   # password for co-create AND the game server (empty = no password)\n"
		"admin_password %s   # typed in TexStudio (co-create > Admin login): that person becomes an admin\n"
		"rcon_password %s    # the game server's rcon; co-create admins get it by themselves\n"
		"map maps/cocreate.map      # the map (made empty when missing); co-create saves go there too\n"
		"online 1                   # 1 = in TexStudio's co-create list, joinable without port forwarding\n"
		"register 1                 # 1 = the game server shows in DDNet's server list (needs the game port open)\n"
		"practice 1                 # 1 = /tele, /tp, weapons... for everybody on the game server\n"
		"staged_reload 1            # 1 = on save, players keep playing on the old map while TexStudio clients preload the changed blocks, then the map swaps (0 = immediate hot_reload)\n"
		"staged_timeout 12          # seconds the staged swap waits for clients to preload before swapping anyway\n"
		"auto_zones 1               # 1 = every new person gets their own zone to build in\n"
		"zone_width 2000            # size of each person's zone in tiles\n"
		"zone_height 2000\n",
		OWN_SERVER_PORT, OWN_SERVER_PORT + 200, aAdmin, aRcon);
	IOHANDLE File = io_open(pPath, IOFLAG_WRITE);
	if(!File)
		return false;
	io_write(File, aText, str_length(aText));
	io_close(File);
	return true;
}

// TexStudio: a new empty map (one game layer with a small floor and a spawn) when an own server's map is missing
static bool WriteEmptyMap(IStorage *pStorage, const char *pPath)
{
	if(fs_makedir_rec_for(pPath) != 0)
		return false;
	CDataFileWriter Writer;
	if(!Writer.Open(pStorage, pPath, IStorage::TYPE_ABSOLUTE))
		return false;
	CMapItemVersion Version;
	Version.m_Version = 1;
	Writer.AddItem(MAPITEMTYPE_VERSION, 0, sizeof(Version), &Version);

	CMapItemGroup Group = {};
	Group.m_Version = 3;
	Group.m_ParallaxX = Group.m_ParallaxY = 100;
	Group.m_StartLayer = 0;
	Group.m_NumLayers = 1;
	StrToInts(Group.m_aName, std::size(Group.m_aName), "Game");
	Writer.AddItem(MAPITEMTYPE_GROUP, 0, sizeof(Group), &Group);

	const int Width = 200, Height = 100;
	std::vector<CTile> vTiles(Width * Height);
	for(CTile &Tile : vTiles)
		Tile = CTile{0, 0, 0, 0};
	for(int x = 90; x <= 110; x++)
		vTiles[60 * Width + x].m_Index = TILE_SOLID;
	vTiles[59 * Width + 100].m_Index = ENTITY_OFFSET + ENTITY_SPAWN;

	CMapItemLayerTilemap Layer = {};
	Layer.m_Layer.m_Version = 0;
	Layer.m_Layer.m_Type = LAYERTYPE_TILES;
	Layer.m_Version = 3;
	Layer.m_Width = Width;
	Layer.m_Height = Height;
	Layer.m_Flags = TILESLAYERFLAG_GAME;
	Layer.m_Color = CColor{255, 255, 255, 255};
	Layer.m_ColorEnv = -1;
	Layer.m_Image = -1;
	Layer.m_Data = Writer.AddData(vTiles.size() * sizeof(CTile), vTiles.data());
	StrToInts(Layer.m_aName, std::size(Layer.m_aName), "Game");
	Layer.m_Tele = Layer.m_Speedup = Layer.m_Front = Layer.m_Switch = Layer.m_Tune = -1;
	Writer.AddItem(MAPITEMTYPE_LAYER, 0, sizeof(Layer), &Layer);
	Writer.Finish();
	return true;
}

static std::string AbsolutePath(const std::string &Path)
{
	if(fs_is_relative_path(Path.c_str()) == 0)
		return Path;
	char aCwd[IO_MAX_PATH_LENGTH];
	if(!fs_getcwd(aCwd, sizeof(aCwd)))
		return Path;
	std::string Result = std::string(aCwd) + "/" + Path;
	std::replace(Result.begin(), Result.end(), '\\', '/');
	return Result;
}

// TexStudio: an own server, started without TexStudio: "--mode cocreate|game|both" [--settings <file>]
static int RunOwnServer(int argc, const char **argv)
{
	std::string Mode = "both";
	std::string SettingsFile = "cocreate_server.cfg";
	for(int i = 1; i + 1 < argc; i += 2)
	{
		if(str_comp(argv[i], "--mode") == 0)
			Mode = argv[i + 1];
		else if(str_comp(argv[i], "--settings") == 0)
			SettingsFile = argv[i + 1];
	}
	if(Mode != "cocreate" && Mode != "game" && Mode != "both")
	{
		log_error(LOG_SCOPE, "Unknown mode '%s' (cocreate, game or both)", Mode.c_str());
		return EXIT_FAILURE;
	}
	if(!fs_is_file(SettingsFile.c_str()))
	{
		if(!WriteExampleSettings(SettingsFile.c_str()))
		{
			log_error(LOG_SCOPE, "Could not write the settings file '%s'", SettingsFile.c_str());
			return EXIT_FAILURE;
		}
		log_info(LOG_SCOPE, "Wrote the settings file '%s' (passwords are in it)", AbsolutePath(SettingsFile).c_str());
	}
	SConfig Config;
	Config.m_Port = OWN_SERVER_PORT;
	Config.m_MapFile = "maps/cocreate.map";
	Config.m_Relay = DEFAULT_RELAYS;
	Config.m_Register = true;
	if(!ReadConfig(SettingsFile.c_str(), Config))
	{
		log_error(LOG_SCOPE, "Failed to read the settings file '%s'", SettingsFile.c_str());
		return EXIT_FAILURE;
	}
	Config.m_OwnerToken.clear(); // nobody is the host; admins log in with admin_password
	Config.m_ParentPid = 0;
	Config.m_MapFile = AbsolutePath(Config.m_MapFile);
	Config.m_SavePath = Config.m_MapFile;
	if(Config.m_ProfilesFile.empty())
		Config.m_ProfilesFile = AbsolutePath("cocreate_profiles.cfg");
	if(Config.m_Port <= 0 || Config.m_Port + 200 > 65535)
	{
		log_error(LOG_SCOPE, "Bad port %d", Config.m_Port);
		return EXIT_FAILURE;
	}
	Config.m_SettingsFile = AbsolutePath(SettingsFile);
	Config.m_GameOnly = Mode == "game";
	if(Mode != "cocreate")
	{
		Config.m_GameServer = std::to_string(Config.m_Port + 200);
#if defined(CONF_FAMILY_WINDOWS)
		Config.m_GameBinary = AbsolutePath("DDNet-Server.exe");
#else
		Config.m_GameBinary = AbsolutePath("DDNet-Server");
#endif
		if(Config.m_GameRcon.empty())
		{
			char aRcon[17];
			secure_random_password(aRcon, sizeof(aRcon), 16);
			Config.m_GameRcon = aRcon;
			log_info(LOG_SCOPE, "No rcon_password in the settings: this time it is %s", aRcon);
		}
	}
	if(!fs_is_file(Config.m_MapFile.c_str()))
	{
		IStorage *pStorage = CreateStorage(IStorage::EInitializationType::BASIC, argc, argv);
		const bool Made = pStorage != nullptr && WriteEmptyMap(pStorage, Config.m_MapFile.c_str());
		delete pStorage;
		if(!Made)
		{
			log_error(LOG_SCOPE, "Could not make the map '%s'", Config.m_MapFile.c_str());
			return EXIT_FAILURE;
		}
		log_info(LOG_SCOPE, "Made a new empty map '%s'", Config.m_MapFile.c_str());
	}
	if(Mode != "game")
		log_info(LOG_SCOPE, "Co-create port %d%s", Config.m_Port, Config.m_Relay.empty() ? "" : " (online in the co-create list)");
	if(Mode != "cocreate")
		log_info(LOG_SCOPE, "Game server port %d", Config.m_Port + 200);

	net_init();
	CEditorServer Server;
	if(!Server.Init(std::move(Config)))
		return EXIT_FAILURE;
	Server.Run();
	return EXIT_SUCCESS;
}

int main(int argc, const char **argv)
{
	CCmdlineFix CmdlineFix(&argc, &argv);
	log_set_global_logger_default();

	if(argc == 1 || (argc >= 3 && (str_comp(argv[1], "--mode") == 0 || str_comp(argv[1], "--settings") == 0)))
		return RunOwnServer(argc, argv);
	if(argc != 3 || str_comp(argv[1], "--config") != 0)
	{
		log_error(LOG_SCOPE, "Usage: %s --config <file> (started by TexStudio)", argv[0]);
		log_error(LOG_SCOPE, "   or: %s [--mode cocreate|game|both] [--settings <file>] (own server, settings in cocreate_server.cfg)", argv[0]);
		return EXIT_FAILURE;
	}

	SConfig Config;
	if(!ReadConfig(argv[2], Config))
	{
		log_error(LOG_SCOPE, "Failed to read config file '%s'", argv[2]);
		return EXIT_FAILURE;
	}
	// the config contains the password, so it only has to exist until now if it was written by the editor
	if(!Config.m_OwnerToken.empty() && fs_remove(argv[2]) != 0)
		log_warn(LOG_SCOPE, "Failed to remove config file '%s'", argv[2]);
	if(Config.m_MapFile.empty() || Config.m_SavePath.empty() || Config.m_Port <= 0 || Config.m_Port > 65535)
	{
		log_error(LOG_SCOPE, "The config file needs a map, a save path and a valid port");
		return EXIT_FAILURE;
	}

	net_init();


	CEditorServer Server;
	if(!Server.Init(std::move(Config)))
		return EXIT_FAILURE;
	Server.Run();
	return EXIT_SUCCESS;
}
