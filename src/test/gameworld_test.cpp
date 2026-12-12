#include "test.h"

#include <base/logger.h>
#include <base/types.h>

#include <engine/engine.h>
#include <engine/http.h>
#include <engine/kernel.h>
#include <engine/server/databases/connection.h>
#include <engine/server/databases/connection_pool.h>
#include <engine/server/register.h>
#include <engine/server/server.h>
#include <engine/server/server_logger.h>
#include <engine/shared/assertion_logger.h>
#include <engine/shared/config.h>

#include <generated/protocol.h>

#include <game/mapitems.h>
#include <game/server/entities/character.h>
#include <game/server/entities/laser.h>
#include <game/server/gamecontext.h>
#include <game/server/gamecontroller.h>
#include <game/server/gameworld.h>
#include <game/server/player.h>
#include <game/version.h>

#include <gtest/gtest.h>

#include <limits>
#include <set>
#include <string>
#include <memory>
#include <thread>

bool IsInterrupted()
{
	return false;
}

#if defined(CONF_PLATFORM_ANDROID)
std::vector<std::string> FetchAndroidServerCommandQueue()
{
	return {};
}
#endif

class GameWorld : public ::testing::Test // NOLINT(readability-identifier-naming)
{
public:
	IGameServer *m_pGameServer = nullptr;
	CServer *m_pServer = nullptr;
	std::unique_ptr<IKernel> m_pKernel;
	CTestInfo m_TestInfo;
	std::unique_ptr<IStorage> m_pStorage;
	CConfig m_ConfigBackup;

	CGameContext *GameServer() // NOLINT(readability-make-member-function-const)
	{
		return (CGameContext *)m_pGameServer;
	}

	GameWorld(const char *pMapName = "coverage")
	{
		m_ConfigBackup = g_Config;

		CServer *pServer = CreateServer();
		m_pServer = pServer;

		m_pKernel = std::unique_ptr<IKernel>(IKernel::Create());
		m_pKernel->RegisterInterface(m_pServer);

		IEngine *pEngine = CreateTestEngine(GAME_NAME);
		m_pKernel->RegisterInterface(pEngine);

		m_TestInfo.m_DeleteTestStorageFilesOnSuccess = true;
		m_pStorage = m_TestInfo.CreateTestStorage();
		EXPECT_NE(m_pStorage, nullptr);
		m_pKernel->RegisterInterface(m_pStorage.get(), false);

		IConsole *pConsole = CreateConsole(CFGFLAG_SERVER | CFGFLAG_ECON).release();
		m_pKernel->RegisterInterface(pConsole);

		IConfigManager *pConfigManager = CreateConfigManager();
		m_pKernel->RegisterInterface(pConfigManager);

		IEngineHttp *pEngineHttp = CreateEngineHttp();
		m_pKernel->RegisterInterface(pEngineHttp); // IEngineHttp
		m_pKernel->RegisterInterface(static_cast<IHttp *>(pEngineHttp), false);

		IEngineAntibot *pEngineAntibot = CreateEngineAntibot();
		m_pKernel->RegisterInterface(pEngineAntibot);
		m_pKernel->RegisterInterface(static_cast<IAntibot *>(pEngineAntibot), false);

		m_pGameServer = CreateGameServer();
		m_pKernel->RegisterInterface(m_pGameServer);

		pEngine->Init();
		pConsole->Init();
		pConfigManager->Init();

		m_pServer->RegisterCommands();

		EXPECT_NE(m_pServer->LoadMap(pMapName), 0);

		m_pServer->m_RunServer = CServer::RUNNING;

		m_pServer->m_AuthManager.Init();

		{
			int Size = GameServer()->PersistentClientDataSize();
			for(auto &Client : m_pServer->m_aClients)
			{
				Client.m_HasPersistentData = false;
				Client.m_pPersistentData = malloc(Size);
			}
		}
		m_pServer->m_pPersistentData = malloc(GameServer()->PersistentDataSize());
		EXPECT_NE(m_pServer->LoadMap(pMapName), 0);

		EXPECT_TRUE(pEngineHttp->Init(std::chrono::seconds{2})) << "Failed to initialize the HTTP client";

		pServer->m_NetServer.SetCallbacks(
			CServer::NewClientCallback,
			CServer::NewClientNoAuthCallback,
			CServer::ClientRejoinCallback,
			CServer::DelClientCallback, pServer);

		pServer->m_Econ.Init(pServer->Config(), pServer->Console(), &pServer->m_ServerBan);

		pServer->m_Fifo.Init(pServer->Console(), pServer->Config()->m_SvInputFifo, CFGFLAG_SERVER);
		m_pServer->Antibot()->Init();
		GameServer()->OnInit(nullptr);
		pServer->ReadAnnouncementsFile();
		pServer->InitMaplist();
	}

	~GameWorld() override
	{
		m_pServer->m_Econ.Shutdown();
		m_pServer->m_Fifo.Shutdown();
		m_pGameServer->OnShutdown(nullptr);
		m_pServer->DbPool()->OnShutdown();

		g_Config = m_ConfigBackup;
	}
};

TEST_F(GameWorld, DebugDummiesConnectAndDrop)
{
	g_Config.m_DbgDummies = 2;
	m_pServer->UpdateDebugDummies(false);

	const int FirstDummy = m_pServer->MaxClients() - 1;
	const int SecondDummy = m_pServer->MaxClients() - 2;
	EXPECT_TRUE(m_pServer->ClientIngame(FirstDummy));
	EXPECT_TRUE(m_pServer->ClientIngame(SecondDummy));

	g_Config.m_DbgDummies = 1;
	m_pServer->UpdateDebugDummies(false);

	EXPECT_TRUE(m_pServer->ClientIngame(FirstDummy));
	EXPECT_FALSE(m_pServer->ClientIngame(SecondDummy));
}

TEST_F(GameWorld, ClosestCharacter)
{
	CNetObj_PlayerInput Input = {};
	CCharacter *pChr1 = new(0) CCharacter(&GameServer()->m_World, Input);
	pChr1->m_Pos = vec2(0, 0);
	GameServer()->m_World.InsertEntity(pChr1);

	CCharacter *pChr2 = new(1) CCharacter(&GameServer()->m_World, Input);
	pChr2->m_Pos = vec2(10, 10);
	GameServer()->m_World.InsertEntity(pChr2);

	CCharacter *pClosest = GameServer()->m_World.ClosestCharacter(vec2(1, 1), 20, nullptr);
	EXPECT_EQ(pClosest, pChr1);
}

TEST_F(GameWorld, IntersectEntity)
{
	CNetObj_PlayerInput Input = {};
	CCharacter *pChrLeft = new(0) CCharacter(&GameServer()->m_World, Input);
	pChrLeft->m_Pos = vec2(15, 10);
	GameServer()->m_World.InsertEntity(pChrLeft);

	CCharacter *pChrRight = new(1) CCharacter(&GameServer()->m_World, Input);
	pChrRight->m_Pos = vec2(16, 10);
	GameServer()->m_World.InsertEntity(pChrRight);

	float Radius = 5.0f;
	vec2 IntersectAt;
	CCharacter *pIntersectedChar;

	// both tees are exactly on the line
	// if we go intersect left to right we find the left one

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(10, 10), // intersect from
		vec2(20, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		nullptr, // pNotThis
		-1, // CollideWith
		nullptr /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, pChrLeft);

	// if we intersect right to left we find the right one

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(20, 10), // intersect from
		vec2(10, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		nullptr, // pNotThis
		-1, // CollideWith
		nullptr /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, pChrRight);

	// but not if we ignore the right one

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(20, 10), // intersect from
		vec2(10, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		pChrRight, // pNotThis
		-1, // CollideWith
		nullptr /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, pChrLeft);

	// or we force find the left one

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(20, 10), // intersect from
		vec2(10, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		nullptr, // pNotThis
		-1, // CollideWith
		pChrLeft /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, pChrLeft);

	// pNotThis == pThisOnly => nullptr

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(20, 10), // intersect from
		vec2(10, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		pChrLeft, // pNotThis
		-1, // CollideWith
		pChrLeft /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, nullptr);

	// the tee closer to the start of the intersection line
	// will not be matched if it is further than Radius away
	// from the line

	vec2 CloserToFromButTooFarFromLine = vec2(11, 11 + Radius + pChrLeft->GetProximityRadius());
	pChrLeft->SetPosition(CloserToFromButTooFarFromLine);
	pChrLeft->m_Pos = CloserToFromButTooFarFromLine;

	pIntersectedChar = (CCharacter *)GameServer()->m_World.IntersectEntity(
		vec2(10, 10), // intersect from
		vec2(20, 10), // intersect to
		Radius,
		CGameWorld::ENTTYPE_CHARACTER,
		IntersectAt,
		nullptr, // pNotThis
		-1, // CollideWith
		nullptr /* pThisOnly */);
	EXPECT_EQ(pIntersectedChar, pChrRight);
}

static bool FindFreeHorizontalSegment(const CCollision *pCollision, float Length, vec2 &OutFrom)
{
	for(int y = 2; y < pCollision->GetHeight() - 2; y++)
	{
		for(int x = 2; x < pCollision->GetWidth() - 2; x++)
		{
			const vec2 From((x + 0.5f) * 32.0f, (y + 0.5f) * 32.0f);
			if(pCollision->IntersectLine(From, From + vec2(Length, 0.0f), nullptr, nullptr) != 0)
				continue;
			bool Free = true;
			for(float Offset = 0.0f; Offset <= Length && Free; Offset += 16.0f)
			{
				const int Index = pCollision->GetPureMapIndex(From + vec2(Offset, 0.0f));
				Free = pCollision->GetTileIndex(Index) == 0 && pCollision->GetFrontTileIndex(Index) == 0 &&
				       pCollision->IsTeleport(Index) == 0 && pCollision->IsTeleportWeapon(Index) == 0;
			}
			if(Free)
			{
				OutFrom = From;
				return true;
			}
		}
	}
	return false;
}

TEST_F(GameWorld, LaserOfPlayerWithoutCharacterHitsOthers)
{
	vec2 From;
	ASSERT_TRUE(FindFreeHorizontalSegment(GameServer()->Collision(), 200.0f, From));
	g_Config.m_SvHit = 1;

	g_Config.m_DbgDummies = 1;
	m_pServer->UpdateDebugDummies(false);
	GameServer()->OnTick();
	CCharacter *pTarget = GameServer()->GetPlayerChar(m_pServer->MaxClients() - 1);
	ASSERT_NE(pTarget, nullptr);
	pTarget->m_Pos = From + vec2(150.0f, 0.0f);
	pTarget->Freeze(10);
	ASSERT_NE(pTarget->m_FreezeTime, 0);

	g_Config.m_DbgDummies = 2;
	m_pServer->UpdateDebugDummies(false);
	const int OwnerId = m_pServer->MaxClients() - 2;
	ASSERT_EQ(GameServer()->GetPlayerChar(OwnerId), nullptr);

	new CLaser(&GameServer()->m_World, From, vec2(1.0f, 0.0f), 800.0f, OwnerId, WEAPON_LASER);

	EXPECT_EQ(pTarget->m_FreezeTime, 0); // NOLINT(clang-analyzer-unix.Malloc)
}

TEST_F(GameWorld, BasicTick)
{
	int ClientId = 0;
	bool Afk = true;
	int LastWhisperTo = -1;
	const int StartTeam = GameServer()->m_pController->GetAutoTeam(ClientId);
	GameServer()->CreatePlayer(ClientId, StartTeam, Afk, LastWhisperTo);

	GameServer()->OnTick();
}

TEST_F(GameWorld, CharacterEmote)
{
	int ClientId = 0;
	bool Afk = true;
	int LastWhisperTo = -1;
	GameServer()->CreatePlayer(ClientId, TEAM_GAME, Afk, LastWhisperTo);
	CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
	pPlayer->ForceSpawn(vec2(0, 0));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);

	// afk
	pPlayer->SetAfk(true);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_BLINK);

	// not afk
	pPlayer->SetAfk(false);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_NORMAL);

	// frozen
	pChr->Freeze(10);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_BLINK);

	// frozen and paused
	pPlayer->Pause(CPlayer::PAUSE_PAUSED, true);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_NORMAL);

	// ninja jetpack
	pPlayer->Pause(CPlayer::PAUSE_NONE, true);
	pChr->Unfreeze();
	pPlayer->m_NinjaJetpack = true;
	pChr->m_NinjaJetpack = true;
	pChr->SetJetpack(true);
	pChr->SetActiveWeapon(WEAPON_GUN);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_HAPPY);

	// /emote angry 3 chat command
	pChr->SetEmote(EMOTE_ANGRY, GameServer()->Server()->Tick() + GameServer()->Server()->TickSpeed() * 3);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_ANGRY);

	// /emote angry 3 chat command and frozen
	pChr->Freeze(10);
	ASSERT_EQ(pChr->DetermineEyeEmote(), EMOTE_ANGRY);
}

// switch2test.map: tile (3, 3) deactivates switch 1 on switch layer 1 and switch 256 on switch layer 2,
// tile (4, 3) is a freeze of switch 257 and tile (5, 3) deactivates switch 257, both on switch layer 2
class Switch2World : public GameWorld // NOLINT(readability-identifier-naming)
{
public:
	Switch2World() :
		GameWorld("switch2test") {}
};

TEST_F(Switch2World, BothSwitchLayersWork)
{
	ASSERT_NE(GameServer()->Collision()->Switch2Layer(), nullptr);
	EXPECT_EQ(GameServer()->Collision()->m_HighestSwitchNumber, 2 + SWITCH2_NUMBER_OFFSET);

	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	pPlayer->ForceSpawn(TileCenter(3, 3));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);
	const int Team = pChr->Team();
	auto &vSwitchers = GameServer()->Switchers();
	ASSERT_GE((int)vSwitchers.size(), 258);
	EXPECT_TRUE(vSwitchers[1].m_aStatus[Team]);
	EXPECT_TRUE(vSwitchers[256].m_aStatus[Team]);
	EXPECT_TRUE(vSwitchers[257].m_aStatus[Team]);

	const auto &&MoveTo = [&](int x, int y) {
		pChr->SetPosition(TileCenter(x, y));
		pChr->m_Pos = TileCenter(x, y);
		GameServer()->OnTick();
	};

	// both layers on the same tile
	MoveTo(3, 3);
	EXPECT_FALSE(vSwitchers[1].m_aStatus[Team]);
	EXPECT_FALSE(vSwitchers[256].m_aStatus[Team]);
	EXPECT_TRUE(vSwitchers[257].m_aStatus[Team]);

	// freeze of switch 257 is active
	MoveTo(4, 3);
	EXPECT_NE(pChr->m_FreezeTime, 0);
	pChr->Unfreeze();

	// deactivate 257, then its freeze does nothing
	MoveTo(5, 3);
	EXPECT_FALSE(vSwitchers[257].m_aStatus[Team]);
	pChr->Unfreeze(); // the move from (4, 3) passed the freeze while 257 was still active
	MoveTo(4, 3);
	EXPECT_EQ(pChr->m_FreezeTime, 0);
}

// switch2doors.map is a copy of the user's Claude_test.map: on/off tiles and a door for switch 1 and 2 on
// switch layer 1 and for 256 and 257 (raw 1 and 2) on switch layer 2
class Switch2Doors : public GameWorld // NOLINT(readability-identifier-naming)
{
public:
	Switch2Doors() :
		GameWorld("switch2doors") {}
};

TEST_F(Switch2Doors, DoorsDoNotInterfere)
{
	struct SPair
	{
		int m_Number;
		ivec2 m_On;
		ivec2 m_Off;
		ivec2 m_Door;
	};
	const SPair aPairs[] = {
		{1, {23, 23}, {25, 23}, {23, 27}},
		{256, {29, 23}, {31, 23}, {29, 27}},
		{2, {36, 23}, {34, 23}, {34, 27}},
		{257, {40, 23}, {42, 23}, {40, 27}},
	};

	CCollision *pCollision = GameServer()->Collision();
	for(const SPair &Pair : aPairs)
	{
		// the door must be registered with its full switch number
		CDoorTile DoorTile;
		pCollision->GetDoorTile(Pair.m_Door.y * pCollision->GetWidth() + Pair.m_Door.x + 1, &DoorTile);
		EXPECT_EQ(DoorTile.m_Number, Pair.m_Number) << "door of switch " << Pair.m_Number;
	}

	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	const auto &&TileCenter = [](ivec2 Tile) { return vec2(Tile.x * 32.0f + 16.0f, Tile.y * 32.0f + 16.0f); };
	pPlayer->ForceSpawn(TileCenter(aPairs[0].m_On));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);
	const int Team = pChr->Team();
	auto &vSwitchers = GameServer()->Switchers();
	ASSERT_GE((int)vSwitchers.size(), 258);

	const auto &&MoveTo = [&](ivec2 Tile) {
		// teleport without passing other tiles
		pChr->SetPosition(TileCenter(Tile));
		pChr->m_Pos = TileCenter(Tile);
		pChr->m_PrevPos = TileCenter(Tile);
		GameServer()->OnTick();
	};
	const auto &&ExpectStates = [&](const bool *pExpected, const char *pWhat) {
		for(int i = 0; i < (int)std::size(aPairs); i++)
			EXPECT_EQ(vSwitchers[aPairs[i].m_Number].m_aStatus[Team], pExpected[i]) << pWhat << ", switch " << aPairs[i].m_Number;
	};

	bool aExpected[] = {true, true, true, true};
	ExpectStates(aExpected, "initial");
	for(int i = 0; i < (int)std::size(aPairs); i++)
	{
		char aWhat[64];
		MoveTo(aPairs[i].m_Off);
		aExpected[i] = false;
		str_format(aWhat, sizeof(aWhat), "after off of %d", aPairs[i].m_Number);
		ExpectStates(aExpected, aWhat);
	}
	for(int i = 0; i < (int)std::size(aPairs); i++)
	{
		char aWhat[64];
		MoveTo(aPairs[i].m_On);
		aExpected[i] = true;
		str_format(aWhat, sizeof(aWhat), "after on of %d", aPairs[i].m_Number);
		ExpectStates(aExpected, aWhat);
	}
}

// tele2test.map: row 30 is on tele layer 1 with number 2, row 33 on tele layer 2 with number 1 (= 256),
// tele layer 1 also has a decoy "to 1" at (3, 3); per row: red from (28), to (29), checkpoint (31),
// red cp from (32), blue cp from (33), cp to (35)
class Tele2World : public GameWorld // NOLINT(readability-identifier-naming)
{
public:
	Tele2World() :
		GameWorld("tele2test") {}
};

TEST_F(Tele2World, BothTeleLayersWork)
{
	CCollision *pCollision = GameServer()->Collision();
	ASSERT_NE(pCollision->Tele2Layer(), nullptr);
	const auto &&Index = [pCollision](int x, int y) { return y * pCollision->GetWidth() + x; };
	EXPECT_EQ(pCollision->IsEvilTeleport(Index(28, 30)), 2);
	EXPECT_EQ(pCollision->IsEvilTeleport(Index(28, 33)), 256);
	EXPECT_EQ(pCollision->IsTeleCheckpoint(Index(31, 33)), 256);
	EXPECT_TRUE(pCollision->IsCheckEvilTeleport(Index(32, 33)));
	EXPECT_TRUE(pCollision->IsCheckTeleport(Index(33, 33)));
	ASSERT_EQ(pCollision->TeleOuts(256 - 1).size(), 1u);
	ASSERT_EQ(pCollision->TeleOuts(1 - 1).size(), 1u);

	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	pPlayer->ForceSpawn(TileCenter(20, 20));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);

	const auto &&MoveTo = [&](int x, int y) {
		pChr->SetPosition(TileCenter(x, y));
		pChr->m_Pos = TileCenter(x, y);
		pChr->m_PrevPos = TileCenter(x, y);
		GameServer()->OnTick();
	};
	const auto &&ExpectTile = [&](int x, int y, const char *pWhat) {
		EXPECT_EQ(round_to_int(pChr->Core()->m_Pos.x) / 32, x) << pWhat;
		EXPECT_EQ(round_to_int(pChr->Core()->m_Pos.y) / 32, y) << pWhat;
	};

	for(const int Row : {30, 33})
	{
		const int Number = Row == 30 ? 2 : 256;
		char aWhat[64];

		MoveTo(28, Row);
		str_format(aWhat, sizeof(aWhat), "red tele %d", Number);
		ExpectTile(29, Row, aWhat);

		MoveTo(31, Row);
		EXPECT_EQ(pChr->m_TeleCheckpoint, Number) << "checkpoint row " << Row;

		MoveTo(32, Row);
		str_format(aWhat, sizeof(aWhat), "red cp tele %d", Number);
		ExpectTile(35, Row, aWhat);

		MoveTo(33, Row);
		str_format(aWhat, sizeof(aWhat), "blue cp tele %d", Number);
		ExpectTile(35, Row, aWhat);
	}
}

// map made by G:\ddnet_build\tools\make_quads_test.py from lost_rocket_falling (falling_blocks\tools\scenes.py):
// the falling block (QHook + QFr, hangs at x 207-216, y 280-292, lands 13 tiles lower), the breaking QUnhook wall
// at x 485-486, y 355-360 and a static QFr quad at 478-479, 370-371.
// Scenes: env_time 10 both whole, 100000 block falls, 200000 wall breaks, 300000 both down, 400000 both down
class MovingQuadsWorld : public GameWorld
{
public:
	MovingQuadsWorld() :
		GameWorld("movingquadstest") {}
};

TEST_F(MovingQuadsWorld, ScenesWithEnvTime)
{
	CCollision *pCollision = GameServer()->Collision();
	ASSERT_TRUE(pCollision->HasMovingQuads());
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	const vec2 Wall = TileCenter(485, 357);
	const vec2 Block = TileCenter(210, 284); // hook part of the hanging block
	const vec2 Landed = TileCenter(210, 297); // the same tile after the fall
	vec2 Hit;
	const auto &&SetTime = [&](const char *pLine) {
		GameServer()->Console()->ExecuteLine(pLine, -1);
		GameServer()->OnTick();
	};
	const auto &&WallBroken = [&]() {
		if(pCollision->CheckPoint(Wall) || pCollision->CheckPoint(TileCenter(486, 359)))
			return false;
		int PiecesOnFloor = 0;
		for(int x = 473; x <= 484; x++)
			PiecesOnFloor += pCollision->GetCollisionAt(TileCenter(x, 388).x, TileCenter(x, 388).y) == TILE_NOHOOK;
		return PiecesOnFloor == 6; // 4 single tiles + the 2x2 chunk
	};
	const auto &&BlockHangs = [&]() {
		return pCollision->GetCollisionAt(Block.x, Block.y) == TILE_SOLID && pCollision->GetQuadFreezeAt(TileCenter(207, 285)) &&
		       !pCollision->CheckPoint(Landed) && !pCollision->GetQuadFreezeAt(TileCenter(212, 284));
	};
	const auto &&BlockLanded = [&]() {
		// the hook part lies on the ground and the freeze column reaches down to it
		return !pCollision->CheckPoint(Block) && pCollision->GetCollisionAt(Landed.x, Landed.y) == TILE_SOLID &&
		       pCollision->GetQuadFreezeAt(Block) && pCollision->GetQuadFreezeAt(TileCenter(212, 291));
	};

	GameServer()->OnTick();
	EXPECT_EQ(pCollision->GetCollisionAt(Wall.x, Wall.y), TILE_NOHOOK);
	EXPECT_TRUE(pCollision->TestBox(Wall, vec2(28.0f, 28.0f)));
	EXPECT_EQ(pCollision->IntersectLine(TileCenter(490, 357), TileCenter(480, 357), &Hit, nullptr), TILE_NOHOOK);
	EXPECT_TRUE(BlockHangs());

	SetTime("env_time 100010"); // block falls
	EXPECT_TRUE(BlockLanded());
	EXPECT_TRUE(pCollision->CheckPoint(Wall));

	SetTime("env_time 200010"); // wall breaks, block still hangs
	EXPECT_TRUE(BlockHangs());
	EXPECT_TRUE(WallBroken());
	EXPECT_EQ(pCollision->IntersectLine(TileCenter(490, 357), TileCenter(474, 357), &Hit, nullptr), 0);

	SetTime("env_time 300010"); // wall breaks after the block fell
	EXPECT_TRUE(BlockLanded());
	EXPECT_TRUE(WallBroken());

	SetTime("env_time 400010"); // block falls after the wall broke
	EXPECT_TRUE(BlockLanded());
	EXPECT_TRUE(WallBroken());

	// back to the start, the tees are not touched
	SetTime("env_time 10");
	EXPECT_TRUE(pCollision->CheckPoint(Wall));
	EXPECT_TRUE(BlockHangs());
}

TEST_F(MovingQuadsWorld, BlockFallsOntoNothingInBetween)
{
	// while it falls, the block is neither at the top nor at the bottom
	CCollision *pCollision = GameServer()->Collision();
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	GameServer()->Console()->ExecuteLine("env_time 100003.0", -1); // shaking
	GameServer()->OnTick();
	EXPECT_TRUE(pCollision->CheckPoint(TileCenter(210, 284)));
	GameServer()->Console()->ExecuteLine("env_time 100004.4", -1); // half way down
	GameServer()->OnTick();
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(210, 284)));
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(210, 297)));
}

TEST_F(MovingQuadsWorld, BlastThroughTheShaft)
{
	// third scene (falling_blocks\tools\blast.py): the 3x3 boulder is shot left across the shaft, the small tiles above and below collapse after it
	CCollision *pCollision = GameServer()->Collision();
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	const auto &&SetTime = [&](const char *pLine) {
		GameServer()->Console()->ExecuteLine(pLine, -1);
		GameServer()->OnTick();
	};
	vec2 Hit;
	SetTime("env_time 400030"); // block and wall down, the piece is still part of the wall
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(485, 336).x, TileCenter(485, 336).y), TILE_NOHOOK);
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(487, 336).x, TileCenter(487, 336).y), TILE_NOHOOK);
	SetTime("env_time 500000.65"); // boulder flying through the middle of the shaft, small tiles still hang
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(485, 336)));
	EXPECT_TRUE(pCollision->CheckPoint(TileCenter(485, 333)));
	SetTime("env_time 500000.75"); // against the left wall
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(473, 336).x, TileCenter(473, 336).y), TILE_NOHOOK);
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(475, 336).x, TileCenter(475, 336).y), TILE_NOHOOK);
	SetTime("env_time 500010"); // on the floor, the way into the upper corridor is open
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(473, 336)));
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(473, 387).x, TileCenter(473, 387).y), TILE_NOHOOK); // boulder on the pile
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(477, 386).x, TileCenter(477, 386).y), TILE_NOHOOK); // small tile on the 2x2 chunk
	EXPECT_EQ(pCollision->IntersectLine(TileCenter(490, 334), TileCenter(476, 334), &Hit, nullptr), 0);
	SetTime("env_time 10"); // and back
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(485, 336).x, TileCenter(485, 336).y), TILE_NOHOOK);
}

TEST_F(MovingQuadsWorld, BlastIntoTheCave)
{
	// fourth scene (falling_blocks\tools\cave_blast.py): x 471-472, y 313-318 is blasted left into the freeze cave
	CCollision *pCollision = GameServer()->Collision();
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	const auto &&Unhook = [&](int x, int y) { return pCollision->GetCollisionAt(TileCenter(x, y).x, TileCenter(x, y).y) == TILE_NOHOOK; };
	const auto &&SetTime = [&](const char *pLine) {
		GameServer()->Console()->ExecuteLine(pLine, -1);
		GameServer()->OnTick();
	};
	SetTime("env_time 500010"); // after the boulder blast the cave wall is still whole
	EXPECT_TRUE(Unhook(472, 313));
	EXPECT_TRUE(Unhook(471, 315));
	EXPECT_FALSE(pCollision->GetQuadFreezeAt(TileCenter(472, 315)));
	SetTime("env_time 600010"); // blasted: the hole is freeze, the pieces lie in the cave
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(472, 313)));
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(471, 315)));
	EXPECT_TRUE(pCollision->GetQuadFreezeAt(TileCenter(472, 315)));
	EXPECT_TRUE(Unhook(457, 318) && Unhook(458, 319)); // the 2x2 chunk, on the singles
	EXPECT_TRUE(Unhook(457, 320) && Unhook(457, 321));
	EXPECT_TRUE(Unhook(459, 322));
	EXPECT_TRUE(Unhook(465, 319));
	SetTime("env_time 10");
	EXPECT_TRUE(Unhook(472, 313));
	EXPECT_FALSE(pCollision->GetQuadFreezeAt(TileCenter(472, 315)));
}
TEST_F(MovingQuadsWorld, LedgeToStandOn)
{
	// fifth scene (falling_blocks\tools\ledge.py): the wall at x 485-489, y 304-312 breaks out left and jams
	CCollision *pCollision = GameServer()->Collision();
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	const auto &&Unhook = [&](int x, int y) { return pCollision->GetCollisionAt(TileCenter(x, y).x, TileCenter(x, y).y) == TILE_NOHOOK; };
	const auto &&SetTime = [&](const char *pLine) {
		GameServer()->Console()->ExecuteLine(pLine, -1);
		GameServer()->OnTick();
	};
	SetTime("env_time 600010"); // still the wall
	EXPECT_TRUE(Unhook(485, 305) && Unhook(487, 307) && Unhook(488, 310) && Unhook(489, 312));
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(483, 310)));
	SetTime("env_time 700010"); // the ledge
	for(int x = 482; x <= 486; x++)
		EXPECT_TRUE(Unhook(x, 309)) << "bridge " << x; // the toppled pillar, its foot slid back into the hole
	EXPECT_TRUE(Unhook(485, 310) && Unhook(487, 312) && Unhook(488, 311) && Unhook(486, 307)); // the holding blocks stay
	EXPECT_TRUE(Unhook(488, 309)); // the tile that rolled onto the 1x1
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(485, 305)) || pCollision->CheckPoint(TileCenter(485, 304)));
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(481, 309))); // the broken off top is gone
	EXPECT_TRUE(Unhook(480, 388)); // and lies down at the bottom of the shaft

	// a tee dropped onto the free end of the bridge stands on it
	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	pPlayer->ForceSpawn(TileCenter(482, 305));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);
	for(int i = 0; i < 100; i++)
		GameServer()->OnTick();
	EXPECT_NEAR(pChr->m_Pos.y, 309 * 32.0f - 14.0f, 2.0f);
	EXPECT_NEAR(pChr->m_Pos.x, TileCenter(482, 305).x, 2.0f);
}

TEST_F(MovingQuadsWorld, HookTearsOutTheBlock)
{
	// hookfall.py + hook_trigger: hooking the 2x2 at x 484-485, y 276-277 jumps to env time 800000
	CCollision *pCollision = GameServer()->Collision();
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	GameServer()->Console()->ExecuteLine("hook_trigger 484 276 2 2 800000", -1);
	GameServer()->Console()->ExecuteLine("env_time 700010", -1);
	GameServer()->OnTick();
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(484, 276).x, TileCenter(484, 276).y), TILE_SOLID); // hookable

	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	pPlayer->ForceSpawn(TileCenter(479, 276));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);
	CNetObj_PlayerInput Input = {};
	Input.m_TargetX = 200; // hook straight right at the block
	Input.m_TargetY = 0;
	Input.m_Hook = 1;
	for(int i = 0; i < 6; i++)
	{
		pChr->OnPredictedInput(&Input);
		pChr->OnDirectInput(&Input);
		GameServer()->OnTick();
	}
	EXPECT_NE(pChr->Core()->m_HookState, HOOK_GRABBED); // the hook lost its grip
	// the hook jumped the envelope clock to the start of the fall (the test server clock does not run)
	EXPECT_EQ(GameServer()->Server()->Tick() - GameServer()->m_pController->RoundStartTick(), 800000 * GameServer()->Server()->TickSpeed());
	GameServer()->Console()->ExecuteLine("env_time 800001", -1); // a second later it is torn out
	GameServer()->OnTick();
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(484, 276)));
	EXPECT_FALSE(pCollision->CheckPoint(TileCenter(485, 277)));
	GameServer()->Console()->ExecuteLine("env_time 800010", -1);
	GameServer()->OnTick();
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(482, 307).x, TileCenter(482, 307).y), TILE_SOLID); // lying on the bridge
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(483, 308).x, TileCenter(483, 308).y), TILE_SOLID);
	GameServer()->Console()->ExecuteLine("env_time 10", -1); // back: whole again
	GameServer()->OnTick();
	EXPECT_EQ(pCollision->GetCollisionAt(TileCenter(485, 277).x, TileCenter(485, 277).y), TILE_SOLID);
}
TEST_F(MovingQuadsWorld, BotComesAndGoes)
{
	// rcon "bot": a def3 tee appears next to you and takes your grenade launcher, again: gone and you get it back
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	// "me" is a server-side client too, so the server can send it the messages about the bot
	const int Me = GameServer()->Server()->AddBotClient("me");
	ASSERT_GE(Me, 0);
	CCharacter *pChr = GameServer()->m_apPlayers[Me]->ForceSpawn(TileCenter(478, 300));
	ASSERT_NE(pChr, nullptr);
	pChr->GiveWeapon(WEAPON_GRENADE);
	pChr->SetActiveWeapon(WEAPON_GRENADE);

	GameServer()->Console()->ExecuteLine((std::string("bot def3 ") + std::to_string(Me)).c_str(), -1);
	const int Bot = GameServer()->BotClientId();
	ASSERT_GE(Bot, 0);
	ASSERT_NE(Bot, Me);
	ASSERT_NE(GameServer()->m_apPlayers[Bot], nullptr);
	EXPECT_STREQ(GameServer()->m_apPlayers[Bot]->TeeInfos().m_aSkinName, "def3");
	CCharacter *pBotChr = GameServer()->GetPlayerChar(Bot);
	ASSERT_NE(pBotChr, nullptr);
	EXPECT_NEAR(pBotChr->m_Pos.x, pChr->m_Pos.x + 64.0f, 0.1f);
	EXPECT_NEAR(pBotChr->m_Pos.y, pChr->m_Pos.y, 0.1f);
	EXPECT_FALSE(pChr->GetWeaponGot(WEAPON_GRENADE));
	EXPECT_NE(pChr->GetActiveWeapon(), WEAPON_GRENADE);
	for(int i = 0; i < 20; i++) // the bot stands there with physics (falls, does not walk)
		GameServer()->OnTick();
	EXPECT_NEAR(pBotChr->m_Pos.x, TileCenter(478, 300).x + 64.0f, 1.0f);

	GameServer()->Console()->ExecuteLine((std::string("bot def3 ") + std::to_string(Me)).c_str(), -1);
	EXPECT_EQ(GameServer()->BotClientId(), -1);
	EXPECT_EQ(GameServer()->m_apPlayers[Bot], nullptr);
	EXPECT_TRUE(pChr->GetWeaponGot(WEAPON_GRENADE));
}
TEST_F(MovingQuadsWorld, HundredBotsComeAndGo)
{
	// Z: bots_add 100, X: bots_remove 100 (newest first)
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	const int Me = GameServer()->Server()->AddBotClient("me");
	ASSERT_GE(Me, 0);
	ASSERT_NE(GameServer()->m_apPlayers[Me]->ForceSpawn(TileCenter(478, 330)), nullptr);
	const std::string Owner = std::to_string(Me);

	GameServer()->Console()->ExecuteLine(("bots_add 100 def3 " + Owner).c_str(), -1);
	const std::vector<int> vFirst = GameServer()->Bots();
	ASSERT_EQ(vFirst.size(), 100u);
	std::set<std::pair<int, int>> Spots;
	for(int Bot : vFirst)
	{
		ASSERT_NE(GameServer()->m_apPlayers[Bot], nullptr);
		EXPECT_STREQ(GameServer()->m_apPlayers[Bot]->TeeInfos().m_aSkinName, "def3");
		const CCharacter *pChr = GameServer()->GetPlayerChar(Bot);
		ASSERT_NE(pChr, nullptr);
		EXPECT_FALSE(GameServer()->Collision()->TestBox(pChr->m_Pos, vec2(28.0f, 28.0f))) << "bot in a wall";
		Spots.insert({(int)(pChr->m_Pos.x / 32), (int)(pChr->m_Pos.y / 32)});
	}
	EXPECT_EQ(Spots.size(), 100u); // every bot on its own spot
	for(int i = 0; i < 10; i++)
		GameServer()->OnTick();

	GameServer()->Console()->ExecuteLine("bots_remove 30", -1);
	ASSERT_EQ(GameServer()->Bots().size(), 70u);
	EXPECT_TRUE(std::equal(vFirst.begin(), vFirst.begin() + 70, GameServer()->Bots().begin())); // the newest went first
	EXPECT_EQ(GameServer()->m_apPlayers[vFirst.back()], nullptr);
	GameServer()->Console()->ExecuteLine("bots_remove 100", -1);
	EXPECT_TRUE(GameServer()->Bots().empty());
	for(int Bot : vFirst)
		EXPECT_EQ(GameServer()->m_apPlayers[Bot], nullptr);
	EXPECT_NE(GameServer()->m_apPlayers[Me], nullptr);
}
TEST_F(MovingQuadsWorld, FreezeQuadFreezes)
{
	GameServer()->CreatePlayer(0, TEAM_GAME, false, -1);
	CPlayer *pPlayer = GameServer()->m_apPlayers[0];
	const auto &&TileCenter = [](int x, int y) { return vec2(x * 32.0f + 16.0f, y * 32.0f + 16.0f); };
	pPlayer->ForceSpawn(TileCenter(476, 375));
	CCharacter *pChr = pPlayer->GetCharacter();
	ASSERT_NE(pChr, nullptr);
	const auto &&MoveTo = [&](vec2 Pos) {
		pChr->SetPosition(Pos);
		pChr->m_Pos = Pos;
		GameServer()->OnTick();
	};

	MoveTo(TileCenter(476, 375));
	EXPECT_EQ(pChr->m_FreezeTime, 0);
	MoveTo(vec2(479 * 32.0f, 371 * 32.0f));
	EXPECT_NE(pChr->m_FreezeTime, 0);
}

TEST(Tunings, OutOfRangeBecomesIntMin)
{
	const float IntMin = std::numeric_limits<int>::min() / 100.0f;
	CTuneParam Param;
	EXPECT_EQ((float)(Param = 555555555555555.0f), IntMin);
	EXPECT_EQ((float)(Param = -555555555555555.0f), IntMin);
	EXPECT_EQ((float)(Param = std::numeric_limits<float>::quiet_NaN()), IntMin);
	EXPECT_EQ((float)(Param = 0.5f), 0.5f);
}
