// TexStudio race generator, see texstudio_race_plan.h.

#include "texstudio_race_plan.h"

#include <base/math.h>
#include <base/str.h>

#include <engine/shared/config.h>

#include <generated/protocol.h>

#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/client/prediction/gameworld.h>
#include <game/collision.h>
#include <game/mapbugs.h>
#include <game/mapitems.h>
#include <game/tuning.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <queue>
#include <random>

namespace
{
constexpr float TS = 32.0f; // tile size
constexpr float HALF = 14.0f; // half the tee's physical size
constexpr int RELOAD = 25; // grenade fire delay in ticks (500 ms)

// one tick of planned input
struct SIn
{
	int m_Dir = 1;
	bool m_Jump = false;
	bool m_Hook = false;
	bool m_Fire = false;
	vec2 m_Aim = vec2(1, 0);
};

// the game's own physics on a grid of tiles (the client prediction world, as when playing on a DDNet server)
class CRaceSim
{
public:
	int m_W, m_H;
	std::vector<CTile> m_vGame, m_vFront;
	CCollision m_Collision;
	CTuningParams m_aTuning[TuneZone::NUM];
	CMapBugs m_Bugs{};

	CRaceSim(int W, int H) :
		m_W(W), m_H(H), m_vGame(W * H), m_vFront(W * H)
	{
		for(auto &Tile : m_vGame)
			Tile = CTile{};
		for(auto &Tile : m_vFront)
			Tile = CTile{};
	}

	void SetCells(const std::vector<uint8_t> &vCells)
	{
		for(int i = 0; i < m_W * m_H; i++)
			m_vGame[i].m_Index = vCells[i];
		m_Collision.InitTiles(m_W, m_H, m_vGame.data(), m_vFront.data());
	}

	// one cell (the collision reads the tiles directly, so no new InitTiles is needed)
	void SetCell(int i, int Index) { m_vGame[i].m_Index = Index; }

	bool m_FreezeKills = false; // gores: touching freeze ends the course like death

	bool Dead(vec2 Pos) const
	{
		const float r = HALF * 2.0f / 3.0f; // as the game: proximity radius / 3
		for(int k = 0; k < 4; k++)
		{
			const vec2 p = Pos + vec2(k & 1 ? r : -r, k & 2 ? r : -r);
			if(m_Collision.GetCollisionAt(p.x, p.y) == TILE_DEATH)
				return true;
		}
		if(m_FreezeKills)
		{
			// freeze: any tile the tee's body is in (a bit more than the game checks)
			for(int k = 0; k < 4; k++)
			{
				const vec2 p = Pos + vec2(k & 1 ? HALF : -HALF, k & 2 ? HALF : -HALF);
				const int x = std::clamp((int)std::floor(p.x / TS), 0, m_W - 1), y = std::clamp((int)std::floor(p.y / TS), 0, m_H - 1);
				const int Index = m_vGame[y * m_W + x].m_Index;
				if(Index == TILE_FREEZE || Index == TILE_DFREEZE)
					return true;
			}
		}
		return false;
	}

	// a running simulation: the world and the last input (the fire button state lives in it)
	struct SState
	{
		std::unique_ptr<CGameWorld> m_pWorld;
		CNetObj_PlayerInput m_Input = {};
	};

	// a new world with the tee standing at Spawn (with a grenade, solo, like on a DDNet server)
	void Start(vec2 Spawn, SState &S)
	{
		S.m_pWorld = std::make_unique<CGameWorld>();
		CGameWorld &World = *S.m_pWorld;
		World.m_WorldConfig = {};
		World.m_WorldConfig.m_IsDDRace = true;
		World.m_WorldConfig.m_PredictDDRace = true;
		World.m_WorldConfig.m_PredictTiles = true;
		World.m_WorldConfig.m_PredictWeapons = true;
		World.m_WorldConfig.m_PredictFreeze = 1;
		World.m_WorldConfig.m_IsSolo = true;
		World.m_WorldConfig.m_InfiniteAmmo = true;
		World.m_WorldConfig.m_BugDDRaceInput = true;
		World.m_WorldConfig.m_NoWeakHookAndBounce = false;
		World.m_WorldConfig.m_PredictEvents = false;
		World.Init(&m_Collision, m_aTuning, &m_Bugs);
		World.m_GameTick = 1;

		CNetObj_Character Char = {};
		Char.m_X = round_to_int(Spawn.x);
		Char.m_Y = round_to_int(Spawn.y);
		Char.m_HookState = HOOK_IDLE;
		Char.m_HookedPlayer = -1;
		Char.m_Weapon = WEAPON_GRENADE;
		Char.m_AmmoCount = -1;
		Char.m_Health = 10;
		Char.m_Tick = World.m_GameTick;
		CNetObj_DDNetCharacter Ext = {};
		Ext.m_Flags = CHARACTERFLAG_WEAPON_HAMMER | CHARACTERFLAG_WEAPON_GUN | CHARACTERFLAG_WEAPON_GRENADE | CHARACTERFLAG_SOLO;
		Ext.m_Jumps = 2;
		Ext.m_StrongWeakId = 0;
		Ext.m_TuneZoneOverride = TuneZone::OVERRIDE_NONE;
		CCharacter *pChar = new CCharacter(&World, 0, &Char, &Ext);
		World.InsertEntity(pChar);

		S.m_Input = {};
		S.m_Input.m_TargetX = 256;
		S.m_Input.m_WantedWeapon = WEAPON_GRENADE + 1;
		// two idle inputs first: the character only fires after its second input
		for(int i = 0; i < 2; i++)
		{
			pChar->OnDirectInput(&S.m_Input);
			pChar->OnPredictedInput(&S.m_Input);
			World.m_GameTick++;
			World.Tick();
		}
	}

	static void Copy(SState &From, SState &To)
	{
		To.m_pWorld = std::make_unique<CGameWorld>();
		To.m_pWorld->CopyWorld(From.m_pWorld.get());
		// the copy links worlds and entities to each other (for the client's prediction); saved states are freed in
		// any order, so the links would point at freed memory: cut them
		To.m_pWorld->m_pParent = nullptr;
		From.m_pWorld->m_pChild = nullptr;
		for(CGameWorld *pWorld : {From.m_pWorld.get(), To.m_pWorld.get()})
			for(int Type = 0; Type < CGameWorld::NUM_ENTTYPES; Type++)
				for(CEntity *pEnt = pWorld->FindFirst(Type); pEnt; pEnt = pEnt->TypeNext())
				{
					pEnt->m_pParent = nullptr;
					pEnt->m_pChild = nullptr;
				}
		To.m_Input = From.m_Input;
	}

	// plays the inputs on S (appending the ticks to vOut); false when the tee died
	bool Step(SState &S, const std::vector<SIn> &vIn, std::vector<SRaceTick> &vOut)
	{
		CGameWorld &World = *S.m_pWorld;
		CNetObj_PlayerInput &Input = S.m_Input;
		std::vector<std::pair<const CProjectile *, vec2>> vLastGrenades;
		for(const SIn &In : vIn)
		{
			CCharacter *pChar = World.GetCharacterById(0);
			if(!pChar)
				return false;
			Input.m_Direction = In.m_Dir;
			Input.m_Jump = In.m_Jump;
			Input.m_Hook = In.m_Hook;
			const vec2 Aim = normalize(In.m_Aim) * 256.0f;
			Input.m_TargetX = round_to_int(Aim.x);
			Input.m_TargetY = round_to_int(Aim.y);
			if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
				Input.m_TargetY = -1;
			const bool FireHeld = (Input.m_Fire & 1) != 0;
			if(In.m_Fire != FireHeld)
				Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;

			pChar->OnDirectInput(&Input);
			World.m_GameTick++;
			pChar->OnPredictedInput(&Input);
			// grenades before the tick, with one just shot (it can explode in this same tick when aimed at a floor)
			vLastGrenades.clear();
			for(CEntity *pEnt = World.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEnt; pEnt = pEnt->TypeNext())
			{
				CProjectile *pProj = static_cast<CProjectile *>(pEnt);
				vLastGrenades.emplace_back(pProj, pProj->GetPos(std::max(0, World.m_GameTick - 1 - pProj->GetStartTick()) / (float)SERVER_TICK_SPEED));
			}
			World.Tick();

			SRaceTick T;
			const CCharacterCore Core = pChar->GetCore();
			T.m_Pos = Core.m_Pos;
			T.m_Vel = Core.m_Vel;
			T.m_HookState = Core.m_HookState;
			T.m_HookPos = Core.m_HookPos;
			T.m_Fire = In.m_Fire;
			T.m_Grounded = pChar->IsGrounded();
			std::vector<const CProjectile *> vNow;
			for(CEntity *pEnt = World.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEnt; pEnt = pEnt->TypeNext())
			{
				CProjectile *pProj = static_cast<CProjectile *>(pEnt);
				vNow.push_back(pProj);
				T.m_vGrenades.push_back(pProj->GetPos((World.m_GameTick - pProj->GetStartTick()) / (float)SERVER_TICK_SPEED));
			}
			for(const auto &[pOld, Pos] : vLastGrenades)
				if(std::find(vNow.begin(), vNow.end(), pOld) == vNow.end())
					T.m_vExplosions.push_back(Pos);
			vOut.push_back(T);
			if(Dead(T.m_Pos))
				return false;
		}
		return true;
	}

	// runs the inputs from Spawn; returns the number of ticks played (less than the inputs when the tee died)
	int Run(vec2 Spawn, const std::vector<SIn> &vIn, std::vector<SRaceTick> &vOut)
	{
		vOut.clear();
		SState S;
		Start(Spawn, S);
		Step(S, vIn, vOut);
		return (int)vOut.size();
	}
};

int CellOf(float Pixels) { return (int)std::floor(Pixels / TS); }

constexpr int FAR = 1 << 20;

class CPlanner
{
public:
	int m_W, m_H;
	std::mt19937 m_Rng;
	CRaceSim m_Sim;
	std::vector<bool> m_vMask; // the selected area
	std::vector<bool> m_vInner; // the area without its outline (the outline is the wall)
	std::vector<bool> m_vStartArea, m_vEndArea; // optional: the course starts in the first, ends in the second
	bool m_Carve = true; // the walls go in by random amounts (not along the selection's straight edges)
	SRaceOptions m_Opt;
	bool m_Tunnel = false; // tunnel style: the moves add no blocks (only thick help blocks while m_Help)
	bool m_Help = false; // stuck in tunnel style: moves may add thick blocks until the course gets farther
	std::chrono::steady_clock::time_point m_Deadline = std::chrono::steady_clock::time_point::max(); // then the best course so far is kept
	std::vector<int> m_vDist; // tiles to the end along the area (FAR where it can't be reached)
	std::vector<uint8_t> m_vCells; // committed blocks (the walls first)
	std::vector<SIn> m_vIn; // committed inputs
	std::vector<SRaceTick> m_vPath; // committed path
	std::vector<SRaceMove> m_vMoves;
	vec2 m_Spawn;
	CRaceSim::SState m_Base; // the simulation at the end of the committed path
	int m_LastFire = -1000;
	int m_Reached = 0, m_WayLength = 0; // tiles of the way the course covers, of all
	std::atomic<int> *m_pProgress = nullptr; // how far the farthest course got, in percent of the way (for the editor)
	std::string m_Log;
	std::vector<uint8_t> m_vNear; // cells near the committed path (the tee, its hook or grenades could touch them)
	std::vector<int> m_vSeen; // WayOpen's visited marks (stamped, so it needs no clearing)
	int m_SeenStamp = 0;
	// weapons: the tee has a grenade from the start, or picks it up at m_GrenadeFrac tenths of the way
	bool m_HasGrenade = true;
	int m_GrenadeFrac = 0; // -1 never, 0 from the start, 1-9 a pickup at N/10 of the way
	int m_PickupTick = -1;
	int m_IntroLeft = 0; // moves after the pickup that introduce the grenade (simple single grenades)
	int m_StartDist = 0; // the way's length from the start (tiles)
	// a second way: cells of the map that are kept as they are (free cells of other courses), and cells other courses
	// touch (never changed)
	std::vector<bool> m_vKeep;
	// the simulation on the committed cells
	void SyncSim() { m_Sim.SetCells(m_vCells); }

	CPlanner(int W, int H, const std::vector<bool> &vMask, uint32_t Seed) :
		m_W(W), m_H(H), m_Rng(Seed), m_Sim(W, H), m_vMask(vMask), m_vInner(W * H, false), m_vDist(W * H, FAR), m_vCells(W * H, 0), m_vKeep(W * H, false) {}

	bool Keep(int x, int y) const { return Inside(x, y) && m_vKeep[y * m_W + x]; }
	// a cell the course may put a block on or change
	bool Free(int x, int y) const { return Inner(x, y) && !m_vKeep[y * m_W + x]; }

	float Rand(float a, float b) { return std::uniform_real_distribution<float>(a, b)(m_Rng); }
	int RandInt(int a, int b) { return std::uniform_int_distribution<int>(a, b)(m_Rng); }
	bool Chance(float p) { return Rand(0, 1) < p; }

	bool Inside(int x, int y) const { return x >= 0 && y >= 0 && x < m_W && y < m_H; }
	bool Mask(int x, int y) const { return Inside(x, y) && m_vMask[y * m_W + x]; }
	bool Inner(int x, int y) const { return Inside(x, y) && m_vInner[y * m_W + x]; }
	int DistAt(int x, int y) const { return Inside(x, y) ? m_vDist[y * m_W + x] : FAR; }
	int DistAt(vec2 Pos) const { return DistAt(CellOf(Pos.x), CellOf(Pos.y)); }
	void Put(std::vector<uint8_t> &v, int x, int y, int Index) const
	{
		if(Mask(x, y))
			v[y * m_W + x] = Index;
	}

	const SRaceTick &Now() const { return m_vPath.back(); }
	int TickNow() const { return (int)m_vPath.size(); }
	bool CanFire() const { return TickNow() - m_LastFire >= RELOAD + 1; }

	// the way to go at Pos: left or right, whichever side gets closer to the end
	int DirAt(vec2 Pos)
	{
		const int cx = CellOf(Pos.x), cy = CellOf(Pos.y);
		int aBest[2] = {FAR, FAR};
		for(int s = 0; s < 2; s++)
			for(int k = 1; k <= 5; k++)
			{
				const int x = cx + (s ? k : -k);
				if(!Inner(x, cy))
					break;
				aBest[s] = std::min(aBest[s], DistAt(x, cy));
			}
		if(aBest[0] == aBest[1])
			return Chance(0.5f) ? 1 : -1;
		return aBest[1] < aBest[0] ? 1 : -1;
	}

	struct SCand
	{
		std::string m_Name;
		std::vector<SIn> m_vIn;
		std::vector<std::pair<ivec2, int>> m_vBlocks;
		bool m_MayLand = false; // the move ends on a floor
		bool m_StopOnLand = false; // a flight that comes down on a floor ends there (the next move starts on it)
		bool m_MustLand = false;
		bool m_NeedHook = false; // the hook must grab
		bool m_NeedBoost = false; // a grenade must push the tee
		int m_FireTicks[2] = {-1, -1}; // ticks in m_vIn with a shot
		// filled by Check
		std::vector<SRaceTick> m_vPath;
		float m_Score = 0;
	};

	// the candidate's blocks put into the committed cells (and the simulation) while it lives, taken out after; much
	// cheaper than copying all cells for every try
	struct SOverlay
	{
		CPlanner &m_P;
		std::vector<std::pair<int, uint8_t>> m_vOld;
		SOverlay(CPlanner &P, const std::vector<std::pair<ivec2, int>> &vBlocks) :
			m_P(P)
		{
			for(const auto &[Cell, Index] : vBlocks)
			{
				if(!P.Free(Cell.x, Cell.y))
					continue;
				const int i = Cell.y * P.m_W + Cell.x;
				m_vOld.emplace_back(i, P.m_vCells[i]);
				P.m_vCells[i] = Index;
				P.m_Sim.SetCell(i, Index);
			}
		}
		~SOverlay()
		{
			for(auto It = m_vOld.rbegin(); It != m_vOld.rend(); ++It)
			{
				m_P.m_vCells[It->first] = It->second;
				m_P.m_Sim.SetCell(It->first, It->second);
			}
		}
	};

	// marks the cells the tee at Pos (with its hook) or a grenade could touch
	static constexpr int NEAR_R = 14; // tiles: the hook reaches ~12
	void MarkNear(vec2 Pos)
	{
		const int cx = CellOf(Pos.x), cy = CellOf(Pos.y);
		const int x0 = std::max(cx - NEAR_R, 0), x1 = std::min(cx + NEAR_R, m_W - 1);
		if(x0 > x1)
			return;
		for(int y = std::max(cy - NEAR_R, 0); y <= std::min(cy + NEAR_R, m_H - 1); y++)
			std::fill(m_vNear.begin() + y * m_W + x0, m_vNear.begin() + y * m_W + x1 + 1, 1);
	}
	void MarkPath(size_t From)
	{
		m_vNear.resize(m_W * m_H, 0);
		ivec2 Last(-1000, -1000);
		for(size_t i = From; i < m_vPath.size(); i++)
		{
			const ivec2 c(CellOf(m_vPath[i].m_Pos.x), CellOf(m_vPath[i].m_Pos.y));
			if(c != Last)
				MarkNear(m_vPath[i].m_Pos);
			Last = c;
			for(const vec2 &g : m_vPath[i].m_vGrenades)
				if(Inside(CellOf(g.x), CellOf(g.y)) && !m_vNear[CellOf(g.y) * m_W + CellOf(g.x)])
					MarkNear(g);
		}
	}

	// simulates the committed inputs + the candidate's on the committed blocks + the candidate's; false when the
	// candidate changes the committed path, kills the tee, leaves the area, bumps into blocks or goes back
	bool Check(SCand &C)
	{
		if(m_Tunnel && !m_Help)
			C.m_vBlocks.clear(); // the move uses what the shape has
		for(const auto &[Cell, Index] : C.m_vBlocks)
			if(!Free(Cell.x, Cell.y))
				return false;
		SOverlay Overlay(*this, C.m_vBlocks);
		if(!C.m_vBlocks.empty() && !WayOpen())
			return false; // the blocks would close the way to the end
		// from the saved state at the end of the committed path: only the candidate's ticks are simulated (that
		// its blocks don't change the committed path is checked once for the chosen move, in FullCheck)
		std::vector<SRaceTick> vPath;
		if(!m_vPath.empty())
			vPath.push_back(m_vPath.back());
		CRaceSim::SState State;
		CRaceSim::Copy(m_Base, State);
		if(!m_Sim.Step(State, C.m_vIn, vPath))
			return false;
		const size_t First = m_vPath.empty() ? 0 : 1;
		bool Grabbed = false, Landed = false;
		float BoostGain = 0;
		size_t StopAt = vPath.size();
		for(size_t i = std::max<size_t>(First, 1); i < vPath.size() && i < StopAt; i++)
		{
			const SRaceTick &T = vPath[i];
			const SRaceTick &P = vPath[i - 1];
			if(!Inner(CellOf(T.m_Pos.x), CellOf(T.m_Pos.y)))
				return false;
			if(T.m_HookState == HOOK_GRABBED)
				Grabbed = true;
			// bumping into a wall stops the tee: not wanted, except where the way turns up or down (the tee hits the
			// side and goes on along the shaft)
			if(std::abs(P.m_Vel.x) > 3.0f && std::abs(T.m_Vel.x) < 0.5f * std::abs(P.m_Vel.x) && T.m_HookState != HOOK_GRABBED)
			{
				const int cx = CellOf(T.m_Pos.x), cy = CellOf(T.m_Pos.y), d = DistAt(cx, cy);
				if(!(DistAt(cx, cy + 3) < d - 2 || DistAt(cx, cy - 3) < d - 2))
					return false;
			}
			// touching a ceiling only stops the way up (fine in low corridors); landing in a move that must fly is not
			if(P.m_Vel.y > 3.0f && std::abs(T.m_Vel.y) < 0.2f && T.m_HookState != HOOK_GRABBED)
			{
				if(!(C.m_MayLand || C.m_StopOnLand))
					return false;
				if(!Landed && C.m_StopOnLand)
					StopAt = std::min(vPath.size(), i + 2);
				Landed = true;
			}
			if(T.m_Grounded && !P.m_Grounded)
			{
				if(!(C.m_MayLand || C.m_StopOnLand))
					return false;
				if(!Landed && C.m_StopOnLand)
					StopAt = std::min(vPath.size(), i + 3);
				Landed = true;
			}
			if(!T.m_vExplosions.empty())
				BoostGain = std::max(BoostGain, length(T.m_Vel) - length(P.m_Vel));
		}
		if(C.m_NeedHook && !Grabbed)
			return false;
		if(C.m_MustLand && !(Landed || vPath[StopAt - 1].m_Grounded))
			return false;
		if(C.m_NeedBoost && BoostGain < 3.0f)
			return false;
		if(StopAt < vPath.size())
		{
			if(StopAt - First < 4)
				return false;
			vPath.resize(StopAt);
			C.m_vIn.resize(StopAt - First);
		}
		C.m_vPath.assign(vPath.begin() + First, vPath.end());
		if(C.m_vPath.empty())
			return false;
		const SRaceTick &End = vPath.back();
		const vec2 StartPos = First > 0 ? vPath[First - 1].m_Pos : m_Spawn;
		const int D0 = DistAt(StartPos), D1 = DistAt(End.m_Pos);
		if(D1 > D0 + 3)
			return false; // going back
		// progress per tick, speed (the speed option), and chance (the creativity option)
		C.m_Score = 10.0f * (D0 - D1) / (float)C.m_vIn.size() + 0.03f * m_Opt.m_Speed * length(End.m_Vel) + Rand(0, 1.0f + 0.4f * m_Opt.m_Creativity);
		return true;
	}

	// the chosen move from the spawn: its blocks must not change the committed path
	bool FullCheck(const SCand &C)
	{
		// blocks far from everything the committed path touched can't change it
		bool Near = false;
		for(const auto &[Cell, Index] : C.m_vBlocks)
			Near = Near || (Inside(Cell.x, Cell.y) && m_vNear[Cell.y * m_W + Cell.x]);
		if(!Near)
			return true;
		SOverlay Overlay(*this, C.m_vBlocks);
		std::vector<SIn> vIn = m_vIn;
		vIn.insert(vIn.end(), C.m_vIn.begin(), C.m_vIn.end());
		std::vector<SRaceTick> vPath;
		if(m_Sim.Run(m_Spawn, vIn, vPath) < (int)vIn.size())
			return false;
		for(size_t i = 0; i < vPath.size(); i++)
		{
			const vec2 Want = i < m_vPath.size() ? m_vPath[i].m_Pos : C.m_vPath[i - m_vPath.size()].m_Pos;
			if(distance(vPath[i].m_Pos, Want) > 0.01f)
				return false;
		}
		return true;
	}

	// is there still a way (free cells) from the tee to the end with the blocks as they are now? Best first: always
	// goes on from the open cell nearest to the end, so in an open way it only walks along it
	bool WayOpen()
	{
		const ivec2 From(CellOf(m_vPath.empty() ? m_Spawn.x : Now().m_Pos.x), CellOf(m_vPath.empty() ? m_Spawn.y : Now().m_Pos.y));
		if(!Inner(From.x, From.y))
			return true;
		if(m_vSeen.size() != (size_t)m_W * m_H || ++m_SeenStamp == 1 << 30)
		{
			m_vSeen.assign(m_W * m_H, 0);
			m_SeenStamp = 1;
		}
		std::priority_queue<std::pair<int, int>, std::vector<std::pair<int, int>>, std::greater<>> Queue;
		const int First = From.y * m_W + From.x;
		Queue.emplace(m_vDist[First], First);
		m_vSeen[First] = m_SeenStamp;
		while(!Queue.empty())
		{
			const int c = Queue.top().second;
			Queue.pop();
			if(m_vDist[c] <= 5)
				return true;
			const int cx = c % m_W, cy = c / m_W;
			const ivec2 aN[4] = {ivec2(cx + 1, cy), ivec2(cx - 1, cy), ivec2(cx, cy + 1), ivec2(cx, cy - 1)};
			for(const ivec2 &n : aN)
			{
				if(!Inner(n.x, n.y))
					continue;
				const int i = n.y * m_W + n.x;
				if(m_vSeen[i] == m_SeenStamp || m_vCells[i] != 0)
					continue;
				m_vSeen[i] = m_SeenStamp;
				Queue.emplace(m_vDist[i], i);
			}
		}
		return false;
	}

	void Commit(SCand &C, int Kind = -1)
	{
		const int First = TickNow();
		for(const auto &[Cell, Index] : C.m_vBlocks)
			if(Mask(Cell.x, Cell.y) && !Keep(Cell.x, Cell.y))
			{
				m_vCells[Cell.y * m_W + Cell.x] = Index;
				m_Sim.SetCell(Cell.y * m_W + Cell.x, Index);
			}
		std::vector<SRaceTick> vDummy;
		m_Sim.Step(m_Base, C.m_vIn, vDummy);
		m_vIn.insert(m_vIn.end(), C.m_vIn.begin(), C.m_vIn.end());
		m_vPath.insert(m_vPath.end(), C.m_vPath.begin(), C.m_vPath.end());
		for(int k = 0; k < 2; k++)
			if(C.m_FireTicks[k] >= 0)
				m_LastFire = First + C.m_FireTicks[k];
		m_vMoves.push_back({C.m_Name, First, TickNow() - 1, Kind});
		MarkPath(First);
		if(m_IntroLeft > 0)
			m_IntroLeft--;
		// the grenade pickup: where the course gets to its tenths of the way, on a floor (a safe place to take it);
		// a bit later it may be in the air too
		if(!m_HasGrenade && m_GrenadeFrac > 0 && m_StartDist > 0)
		{
			const int Done = 10 * (m_StartDist - DistAt(Now().m_Pos));
			if(Done >= m_GrenadeFrac * m_StartDist && (Now().m_Grounded || Done >= (m_GrenadeFrac * 10 + 5) * m_StartDist / 10))
			{
				m_HasGrenade = true;
				m_PickupTick = TickNow() - 1;
				m_IntroLeft = 5;
			}
		}
	}

	// floor row under the tee standing at Pos
	int FloorRow(vec2 Pos) const { return CellOf(Pos.y + HALF + 1.0f); }

	// a floor from x0 Len tiles in Dir, only on free cells of the area (stops at the area's edge)
	void AddFloor(SCand &C, int x0, int Len, int Row, int Dir) const
	{
		for(int k = 0; k < Len; k++)
		{
			const int x = x0 + k * Dir;
			if(!Mask(x, Row))
				break;
			if(Free(x, Row) && m_vCells[Row * m_W + x] == 0)
				C.m_vBlocks.push_back({ivec2(x, Row), TILE_SOLID});
			if(m_Tunnel && Free(x, Row + 1) && m_vCells[(Row + 1) * m_W + x] == 0)
				C.m_vBlocks.push_back({ivec2(x, Row + 1), TILE_SOLID}); // thick, no thin lines
		}
	}

	// keeps only the floor tiles the tee touched (plus a margin), so floors end where the run ends
	void TrimFloor(SCand &C, int Row, int Margin)
	{
		int Min = 1 << 30, Max = -1;
		for(const SRaceTick &T : C.m_vPath)
			if(T.m_Grounded && FloorRow(T.m_Pos) == Row)
			{
				Min = std::min(Min, CellOf(T.m_Pos.x - HALF));
				Max = std::max(Max, CellOf(T.m_Pos.x + HALF));
			}
		if(Max < 0)
			return;
		std::vector<std::pair<ivec2, int>> vKeep;
		for(const auto &B : C.m_vBlocks)
			if((B.first.y != Row && (!m_Tunnel || B.first.y != Row + 1)) || (B.first.x >= Min - Margin && B.first.x <= Max + Margin))
				vKeep.push_back(B);
		C.m_vBlocks = vKeep;
	}

	std::vector<SIn> Fly(int n, int Dir) const
	{
		std::vector<SIn> v(n);
		for(auto &In : v)
		{
			In.m_Dir = Dir;
			In.m_Aim = vec2(Dir < 0 ? -1.0f : 1.0f, 0.0f);
		}
		return v;
	}

	// ---- moves (Dir: 1 right, -1 left) ----

	bool MoveRun(SCand &C, int Dir)
	{
		C.m_Name = "run";
		C.m_MayLand = true;
		C.m_StopOnLand = true;
		C.m_vIn = Fly(RandInt(12, 40), Dir);
		const int Row = FloorRow(Now().m_Pos);
		// mostly a long straight floor ahead (to take speed), sometimes none: then the tee runs off the edge and falls
		if(Chance(0.8f))
			AddFloor(C, CellOf(Now().m_Pos.x), RandInt(10, 45), Row, Dir);
		if(!Check(C))
			return false;
		TrimFloor(C, Row, 4);
		return Check(C);
	}

	bool MoveJump(SCand &C, int Dir)
	{
		C.m_Name = "jump";
		C.m_StopOnLand = true;
		C.m_vIn = Fly(RandInt(12, 40), Dir);
		C.m_vIn[0].m_Jump = true;
		if(Chance(0.4f))
			C.m_vIn[RandInt(6, (int)C.m_vIn.size() - 2)].m_Jump = true; // air jump
		return Check(C);
	}

	// grenade at the floor behind: forward and up (or nearly straight up)
	bool MoveGroundBoost(SCand &C, int Dir)
	{
		if(!CanFire())
			return false;
		C.m_Name = "grenade boost";
		C.m_StopOnLand = true;
		C.m_NeedBoost = true;
		C.m_vIn = Fly(RandInt(15, 40), Dir);
		const float a = Rand(15.0f, 89.0f) * pi / 180.0f;
		C.m_vIn[0].m_Aim = vec2(-std::cos(a) * Dir, std::sin(a));
		C.m_vIn[0].m_Fire = true;
		C.m_FireTicks[0] = 0;
		if(Chance(0.6f))
			C.m_vIn[0].m_Jump = true;
		return Check(C);
	}

	// in the air: a pad under the tee and a grenade into it ("shoot under")
	bool MoveShootUnder(SCand &C, int Dir)
	{
		if(!CanFire() || Now().m_Grounded)
			return false;
		C.m_Name = "shoot under";
		C.m_StopOnLand = true;
		C.m_NeedBoost = true;
		const vec2 p = Now().m_Pos;
		const int Row = CellOf(p.y + HALF) + RandInt(1, 3);
		const int Cx = CellOf(p.x) - RandInt(0, 2) * Dir;
		const int Len = RandInt(2, 4);
		AddFloor(C, Cx - (Len / 2) * Dir, Len, Row, Dir);
		C.m_vIn = Fly(RandInt(15, 40), Dir);
		const float a = Rand(45.0f, 90.0f) * pi / 180.0f;
		C.m_vIn[0].m_Aim = vec2(-std::cos(a) * Dir, std::sin(a));
		C.m_vIn[0].m_Fire = true;
		C.m_FireTicks[0] = 0;
		return Check(C);
	}

	// like the demo: one grenade forward and up lands ahead on the floor, the tee runs there and shoots the floor
	// just before it lands, so both explode together (a much bigger push than one)
	bool MoveDoubleGrenade(SCand &C, int Dir)
	{
		if(!CanFire() || !Now().m_Grounded)
			return false;
		C.m_Name = "double grenade";
		C.m_NeedBoost = true;
		C.m_MayLand = true; // runs on the floor between the shots
		C.m_StopOnLand = true;
		const int Row = FloorRow(Now().m_Pos);
		AddFloor(C, CellOf(Now().m_Pos.x), 60, Row, Dir);
		// 1st shot: scan the angles for one whose grenade comes down just behind the running tee (so its push is
		// forward) at least a reload later
		std::vector<std::pair<float, int>> vGood; // angle, explosion tick
		const float Step = Rand(0.4f, 0.6f);
		for(float Deg = 20.0f + Rand(0.0f, Step); Deg <= 86.0f; Deg += Step)
		{
			const float b = Deg * pi / 180.0f;
			SCand Probe = C;
			Probe.m_vIn = Fly(110, Dir);
			Probe.m_vIn[0].m_Aim = vec2(std::cos(b) * Dir, -std::sin(b));
			Probe.m_vIn[0].m_Fire = true;
			if(!CheckLoose(Probe, &C))
				continue;
			for(size_t i = 0; i < Probe.m_vPath.size(); i++)
			{
				if(Probe.m_vPath[i].m_vExplosions.empty())
					continue;
				const vec2 E = Probe.m_vPath[i].m_vExplosions[0], P = Probe.m_vPath[i].m_Pos;
				const float Behind = (P.x - E.x) * Dir;
				if((int)i >= RELOAD + 3 && Behind > 2.0f && Behind < 90.0f && std::abs(E.y - P.y) < 50.0f)
					vGood.emplace_back(b, (int)i);
				break;
			}
		}
		if(vGood.empty())
			return false;
		const auto [b, Te] = vGood[RandInt(0, (int)vGood.size() - 1)];
		C.m_vIn = Fly(110, Dir);
		C.m_vIn[0].m_Aim = vec2(std::cos(b) * Dir, -std::sin(b));
		C.m_vIn[0].m_Fire = true;
		C.m_FireTicks[0] = 0;
		// 2nd shot: at the floor right before the 1st lands
		const int T2 = Te - RandInt(1, 3);
		const float a = Rand(25.0f, 80.0f) * pi / 180.0f;
		C.m_vIn.resize(T2 + 1 + RandInt(15, 40));
		C.m_vIn[T2].m_Aim = vec2(-std::cos(a) * Dir, std::sin(a));
		C.m_vIn[T2].m_Fire = true;
		C.m_vIn[T2].m_Jump = Chance(0.6f);
		C.m_FireTicks[1] = T2;
		if(!Check(C))
			return false;
		// both near the tee within 2 ticks
		std::vector<int> vTicks;
		for(size_t i = 0; i < C.m_vPath.size(); i++)
			for(const vec2 &E : C.m_vPath[i].m_vExplosions)
				if(distance(E, C.m_vPath[i].m_Pos) < 135.0f)
					vTicks.push_back((int)i);
		if(vTicks.size() < 2 || vTicks.back() - vTicks.front() > 2)
			return false;
		TrimFloor(C, Row, 2);
		return Check(C);
	}

	// in the air: hook a block up and forward (a new one, or the wall/ceiling when it is in reach), let go
	bool MoveHookSwing(SCand &C, int Dir)
	{
		if(Now().m_Grounded)
			return false;
		C.m_Name = "hook swing";
		C.m_StopOnLand = true;
		C.m_NeedHook = true;
		const vec2 p = Now().m_Pos;
		const float th = Rand(25.0f, 105.0f) * pi / 180.0f; // up to straight up and a bit back (shafts)
		const float d = Rand(4.0f, 11.0f) * TS;
		const vec2 Target = p + vec2(std::cos(th) * Dir, -std::sin(th)) * d;
		const int Tx = CellOf(Target.x), Ty = CellOf(Target.y);
		if(!Mask(Tx, Ty))
			return false;
		const int Len = m_Tunnel ? RandInt(2, 4) : RandInt(1, 3);
		for(int Row = Ty; Row >= Ty - (m_Tunnel ? 1 : 0); Row--)
			for(int k = 0; k < Len; k++)
				if(Free(Tx - Len / 2 + k, Row) && m_vCells[Row * m_W + Tx - Len / 2 + k] == 0)
					C.m_vBlocks.push_back({ivec2(Tx - Len / 2 + k, Row), TILE_SOLID});
		const int Hold = RandInt(6, 35);
		C.m_vIn = Fly(Hold + RandInt(5, 30), Dir);
		for(int i = 0; i < Hold; i++)
		{
			C.m_vIn[i].m_Hook = true;
			C.m_vIn[i].m_Aim = vec2(Tx * TS + TS / 2, Ty * TS + TS / 2) - p;
		}
		return Check(C);
	}

	// in the air: a grenade at a wall, the ceiling or the floor nearby (in a tunnel: floor and ceiling in turn keep
	// the speed, a wall shot turns into a shaft)
	bool MoveAirGrenade(SCand &C, int Dir)
	{
		if(!CanFire() || Now().m_Grounded)
			return false;
		C.m_Name = "air grenade";
		C.m_StopOnLand = true;
		C.m_NeedBoost = true;
		C.m_vIn = Fly(RandInt(10, 35), Dir);
		// mostly behind the tee (the push goes forward), up or down
		const float a = Rand(100.0f, 260.0f) * pi / 180.0f;
		C.m_vIn[0].m_Aim = vec2(std::cos(a) * Dir, std::sin(a));
		C.m_vIn[0].m_Fire = true;
		C.m_FireTicks[0] = 0;
		return Check(C);
	}

	// in the air: just fly on (drops into shafts, comes down on what is there)
	bool MoveFall(SCand &C, int Dir)
	{
		if(Now().m_Grounded)
			return false;
		C.m_Name = "fall";
		C.m_StopOnLand = true;
		C.m_vIn = Fly(RandInt(6, 40), Chance(0.2f) ? 0 : Dir);
		return Check(C);
	}

	// in the air: a floor where the tee comes down
	bool MoveLand(SCand &C, int Dir)
	{
		if(Now().m_Grounded)
			return false;
		C.m_Name = "land";
		C.m_MayLand = true;
		C.m_MustLand = true;
		C.m_StopOnLand = true;
		// fly freely and pick a falling point
		SCand Free;
		Free.m_vIn = Fly(60, Dir);
		if(!CheckLoose(Free))
			return false;
		std::vector<int> vFalling;
		for(size_t i = 2; i < Free.m_vPath.size(); i++)
			if(Free.m_vPath[i].m_Vel.y > 2.0f && !Free.m_vPath[i].m_Grounded)
				vFalling.push_back((int)i);
		if(vFalling.empty())
			return false;
		const int t = vFalling[RandInt(0, std::min((int)vFalling.size() - 1, 25))];
		const vec2 q = Free.m_vPath[t].m_Pos;
		const int Row = CellOf(q.y + HALF) + 1;
		AddFloor(C, CellOf(q.x) - 2 * Dir, 32, Row, Dir);
		C.m_vIn = Fly(t + 1 + RandInt(3, 12), Dir);
		if(!Check(C))
			return false;
		TrimFloor(C, Row, RandInt(1, 6));
		return Check(C);
	}

	// like Check, but only the path, cut where the tee leaves the free part of the area
	bool CheckLoose(SCand &C, const SCand *pBlocks = nullptr)
	{
		SOverlay Overlay(*this, pBlocks ? pBlocks->m_vBlocks : std::vector<std::pair<ivec2, int>>());
		std::vector<SRaceTick> vPath;
		CRaceSim::SState State;
		CRaceSim::Copy(m_Base, State);
		m_Sim.Step(State, C.m_vIn, vPath);
		C.m_vPath.clear();
		for(size_t i = 0; i < vPath.size(); i++)
		{
			if(!Inner(CellOf(vPath[i].m_Pos.x), CellOf(vPath[i].m_Pos.y)))
				break;
			C.m_vPath.push_back(vPath[i]);
		}
		return !C.m_vPath.empty();
	}

	// the area: its outline becomes the wall, the distances to the far end guide the way
	// the walls not on the selection's edges: they go in by a random amount (0 to 4 tiles) per block, less where the
	// selection is narrow (at least ~5 tiles stay free in the middle), so the inside has steps with straight floors
	void Carve()
	{
		// tiles to the nearest unselected cell (8 neighbours)
		std::vector<int> vOut(m_W * m_H, FAR);
		std::vector<ivec2> vQueue;
		for(int y = 0; y < m_H; y++)
			for(int x = 0; x < m_W; x++)
				if(!Mask(x, y))
				{
					vOut[y * m_W + x] = 0;
					vQueue.emplace_back(x, y);
				}
		for(int x = -1; x <= m_W; x++)
		{
			vQueue.emplace_back(x, -1);
			vQueue.emplace_back(x, m_H);
		}
		for(int y = 0; y < m_H; y++)
		{
			vQueue.emplace_back(-1, y);
			vQueue.emplace_back(m_W, y);
		}
		for(size_t q = 0; q < vQueue.size(); q++)
		{
			const ivec2 c = vQueue[q];
			const int Dc = Inside(c.x, c.y) ? vOut[c.y * m_W + c.x] : 0;
			for(int dy = -1; dy <= 1; dy++)
				for(int dx = -1; dx <= 1; dx++)
				{
					const int x = c.x + dx, y = c.y + dy;
					if(Inside(x, y) && vOut[y * m_W + x] > Dc + 1)
					{
						vOut[y * m_W + x] = Dc + 1;
						vQueue.emplace_back(x, y);
					}
				}
		}
		// blocks of the same value: long (10-18 tiles) and 4-8 high, so the walls go in by steps with straight
		// floors between them (to run on), not by bumps
		for(int Try = 0; Try < 6; Try++)
		{
			const int BlockW = RandInt(10, 18), BlockH = RandInt(4, 8);
			const int Bw = m_W / BlockW + 2;
			std::vector<float> vBlocks(Bw * (m_H / BlockH + 2));
			for(float &f : vBlocks)
				f = Rand(0.0f, 1.0f);
			std::vector<bool> vNew(m_W * m_H, false);
			for(int y = 0; y < m_H; y++)
				for(int x = 0; x < m_W; x++)
				{
					const int i = y * m_W + x;
					if(!m_vMask[i])
						continue;
					int Half = 0; // about half the selection's width here
					for(int dy = -4; dy <= 4; dy++)
						for(int dx = -4; dx <= 4; dx++)
							if(Inside(x + dx, y + dy))
								Half = std::max(Half, vOut[(y + dy) * m_W + x + dx]);
					const int MaxIn = Try == 5 ? 0 : std::clamp(Half - 4, 0, 4);
					const int In = (int)std::floor(vBlocks[(y / BlockH) * Bw + x / BlockW] * (MaxIn + 0.99f));
					vNew[i] = vOut[i] > In;
				}
			// the biggest connected piece stays
			std::vector<int> vComp(m_W * m_H, -1);
			int BestComp = -1, BestSize = 0, Comps = 0;
			for(int i = 0; i < m_W * m_H; i++)
			{
				if(!vNew[i] || vComp[i] >= 0)
					continue;
				std::vector<int> vStack = {i};
				vComp[i] = Comps;
				int Size = 0;
				while(!vStack.empty())
				{
					const int c = vStack.back();
					vStack.pop_back();
					Size++;
					const int cx = c % m_W, cy = c / m_W;
					const ivec2 aN[4] = {ivec2(cx + 1, cy), ivec2(cx - 1, cy), ivec2(cx, cy + 1), ivec2(cx, cy - 1)};
					for(const ivec2 &n : aN)
						if(Inside(n.x, n.y) && vNew[n.y * m_W + n.x] && vComp[n.y * m_W + n.x] < 0)
						{
							vComp[n.y * m_W + n.x] = Comps;
							vStack.push_back(n.y * m_W + n.x);
						}
				}
				if(Size > BestSize)
				{
					BestSize = Size;
					BestComp = Comps;
				}
				Comps++;
			}
			// steps must not cut the shape in two (only the biggest piece would be kept): then other steps, at last none
			int NewCount = 0;
			for(int i = 0; i < m_W * m_H; i++)
				NewCount += vNew[i] ? 1 : 0;
			if(BestSize < 0.97f * NewCount && Try < 5)
				continue;
			for(int i = 0; i < m_W * m_H; i++)
				m_vMask[i] = vNew[i] && vComp[i] == BestComp;
			return;
		}
	}

	bool SetupArea(ivec2 &Start)
	{
		if(!SetupShape(Start))
			return false;
		// parts the course can't get to (cut off by walls) are solid, not closed air pockets
		for(int i = 0; i < m_W * m_H; i++)
			if(m_vInner[i] && m_vDist[i] == FAR)
			{
				m_vInner[i] = false;
				if(!m_vKeep[i])
					m_vCells[i] = TILE_SOLID;
			}
		if(m_Tunnel && m_Opt.m_Platforms > 0)
			AddPlatforms(Start);
		return true;
	}

	// tunnel style: thick floating platforms (2-3 high, 8-20 long) where they fit with room around them (6 tiles
	// over and under, 4 at the ends), away from the start and the end; they never close the way
	void AddPlatforms(ivec2 Start)
	{
		int End = -1;
		for(int i = 0; i < m_W * m_H && End < 0; i++)
			if(m_vDist[i] == 0)
				End = i;
		if(End < 0)
			return;
		const ivec2 EndCell(End % m_W, End / m_W);
		const auto &&FreeBox = [&](int x0, int y0, int x1, int y1) {
			for(int y = y0; y <= y1; y++)
				for(int x = x0; x <= x1; x++)
					if(!Free(x, y) || m_vCells[y * m_W + x] != 0)
						return false;
			return true;
		};
		int Placed = 0;
		const int Tries = m_W * m_H / 30;
		for(int t = 0; t < Tries; t++)
		{
			const int L = RandInt(8, 20), T = RandInt(2, 3);
			const int x = RandInt(0, m_W - 1), y = RandInt(0, m_H - 1);
			if(!FreeBox(x - 4, y - 6, x + L + 3, y + T + 5))
				continue;
			if(std::max(std::abs(x + L / 2 - Start.x), std::abs(y - Start.y)) < 14 || std::max(std::abs(x + L / 2 - EndCell.x), std::abs(y - EndCell.y)) < 14)
				continue;
			if(!Chance(m_Opt.m_Platforms / 100.0f))
				continue;
			for(int yy = y; yy < y + T; yy++)
				for(int xx = x; xx < x + L; xx++)
				{
					m_vCells[yy * m_W + xx] = TILE_SOLID;
					m_vInner[yy * m_W + xx] = false;
				}
			Placed++;
		}
		if(Placed == 0)
			return;
		// the distances go around the platforms now
		m_vDist.assign(m_W * m_H, FAR);
		std::vector<ivec2> vQueue = {EndCell};
		m_vDist[End] = 0;
		for(size_t q = 0; q < vQueue.size(); q++)
		{
			const ivec2 c = vQueue[q];
			const ivec2 aN[4] = {ivec2(c.x + 1, c.y), ivec2(c.x - 1, c.y), ivec2(c.x, c.y + 1), ivec2(c.x, c.y - 1)};
			for(const ivec2 &n : aN)
				if(Inner(n.x, n.y) && m_vDist[n.y * m_W + n.x] == FAR)
				{
					m_vDist[n.y * m_W + n.x] = m_vDist[c.y * m_W + c.x] + 1;
					vQueue.push_back(n);
				}
		}
	}

	bool SetupShape(ivec2 &Start)
	{
		if(m_Carve)
			Carve();
		const bool Fixed = m_Opt.m_vFixed.size() == (size_t)m_W * m_H;
		const bool Protect = m_Opt.m_vProtect.size() == (size_t)m_W * m_H;
		for(int y = 0; y < m_H; y++)
			for(int x = 0; x < m_W; x++)
			{
				const int i = y * m_W + x;
				// a second way: the map's tiles around are physics too; its free cells (other courses) are kept
				const int Old = Fixed ? m_Opt.m_vFixed[i] : -1;
				const bool OldWall = Old == TILE_SOLID || Old == TILE_NOHOOK;
				if(!Mask(x, y))
				{
					if(Old == TILE_SOLID || Old == TILE_NOHOOK || Old == TILE_DEATH)
						m_vCells[i] = Old;
					continue;
				}
				if(Fixed && !OldWall && Old != -2)
				{
					m_vKeep[i] = true;
					// air, lines, pickups: the tee may be there; freeze and other game tiles: it stays out
					const bool Passable = Old == TILE_AIR || Old == TILE_START || Old == TILE_FINISH || (Old >= TILE_TIME_CHECKPOINT_FIRST && Old <= TILE_TIME_CHECKPOINT_LAST) || Old >= ENTITY_OFFSET;
					m_vCells[i] = Old == TILE_DEATH ? TILE_DEATH : 0;
					m_vInner[i] = Passable;
					continue;
				}
				bool Edge = m_Opt.m_vWall.size() == (size_t)m_W * m_H && m_Opt.m_vWall[i];
				Edge = Edge || (Protect && m_Opt.m_vProtect[i]); // walls another course touches stay
				for(int dy = -1; dy <= 1 && !Edge; dy++)
					for(int dx = -1; dx <= 1 && !Edge; dx++)
						Edge = !Mask(x + dx, y + dy) && !(Fixed && Inside(x + dx, y + dy) && (m_Opt.m_vFixed[(y + dy) * m_W + x + dx] == TILE_SOLID || m_Opt.m_vFixed[(y + dy) * m_W + x + dx] == TILE_NOHOOK));
				if(Edge)
					m_vCells[i] = Fixed && Old == TILE_NOHOOK ? TILE_NOHOOK : TILE_SOLID;
				else
					m_vInner[i] = true;
			}
		const auto &&BfsFrom = [&](const std::vector<ivec2> &vFrom, std::vector<int> &vD) {
			vD.assign(m_W * m_H, FAR);
			std::vector<ivec2> vQueue = vFrom;
			for(const ivec2 &f : vFrom)
				vD[f.y * m_W + f.x] = 0;
			for(size_t q = 0; q < vQueue.size(); q++)
			{
				const ivec2 c = vQueue[q];
				const ivec2 aN[4] = {ivec2(c.x + 1, c.y), ivec2(c.x - 1, c.y), ivec2(c.x, c.y + 1), ivec2(c.x, c.y - 1)};
				for(const ivec2 &n : aN)
					if(Inner(n.x, n.y) && vD[n.y * m_W + n.x] == FAR)
					{
						vD[n.y * m_W + n.x] = vD[c.y * m_W + c.x] + 1;
						vQueue.push_back(n);
					}
			}
			return vQueue.back(); // the farthest cell
		};
		const auto &&Bfs = [&](ivec2 From, std::vector<int> &vD) { return BfsFrom({From}, vD); };
		// the user's first and last areas: start in the first, end in the last, each at its spot farthest from the other
		const auto &&Cells = [&](const std::vector<bool> &vArea) {
			std::vector<ivec2> v;
			if(vArea.size() == (size_t)m_W * m_H)
				for(int i = 0; i < m_W * m_H; i++)
					if(vArea[i] && m_vInner[i])
						v.emplace_back(i % m_W, i / m_W);
			return v;
		};
		const std::vector<ivec2> vStartCells = Cells(m_vStartArea), vEndCells = Cells(m_vEndArea);
		if(!vStartCells.empty() && !vEndCells.empty())
		{
			std::vector<int> vFromStart;
			BfsFrom(vStartCells, vFromStart);
			ivec2 To(-1, -1);
			for(const ivec2 &c : vEndCells)
				if(vFromStart[c.y * m_W + c.x] < FAR && (To.x < 0 || vFromStart[c.y * m_W + c.x] > vFromStart[To.y * m_W + To.x]))
					To = c;
			if(To.x >= 0)
			{
				Bfs(To, m_vDist);
				ivec2 From(-1, -1);
				for(const ivec2 &c : vStartCells)
					if(m_vDist[c.y * m_W + c.x] < FAR && (From.x < 0 || m_vDist[c.y * m_W + c.x] > m_vDist[From.y * m_W + From.x]))
						From = c;
				if(From.x >= 0 && DistAt(From.x, From.y) >= 20)
				{
					Start = From;
					return true;
				}
			}
		}
		// the two ends: the farthest pair (from any inner cell, its farthest cell A, then A's farthest cell B)
		ivec2 Any(-1, -1);
		for(int i = 0; i < m_W * m_H && Any.x < 0; i++)
			if(m_vInner[i])
				Any = ivec2(i % m_W, i / m_W);
		if(Any.x < 0)
			return false;
		std::vector<int> vTmp;
		const ivec2 A = Bfs(Any, vTmp);
		const ivec2 B = Bfs(A, vTmp);
		ivec2 From = A, To = B;
		if(Chance(0.5f))
			std::swap(From, To);
		Bfs(To, m_vDist);
		if(DistAt(From.x, From.y) < 20)
			return false;
		Start = From;
		return true;
	}

	// a course that stopped before the end of the shape: the rest of the shape gets no walls, a wall closes it
	// behind the end (kept only when the replay is unchanged)
	void CutAfterEnd()
	{
		const std::vector<bool> vMaskBefore = m_vMask, vInnerBefore = m_vInner;
		const std::vector<uint8_t> vCellsBefore = m_vCells;
		const int End = DistAt(Now().m_Pos) - 4;
		int MinDist = FAR;
		for(const SRaceTick &T : m_vPath)
			MinDist = std::min(MinDist, DistAt(T.m_Pos));
		const int Cut = std::min(End, MinDist - 3);
		if(Cut <= 0)
			return;
		for(int i = 0; i < m_W * m_H; i++)
			if(m_vMask[i] && m_vDist[i] < Cut && !m_vKeep[i])
			{
				m_vMask[i] = false;
				m_vInner[i] = false;
				m_vCells[i] = 0;
			}
		for(int y = 0; y < m_H; y++)
			for(int x = 0; x < m_W; x++)
			{
				if(!m_vInner[y * m_W + x])
					continue;
				bool Edge = false;
				for(int dy = -1; dy <= 1 && !Edge; dy++)
					for(int dx = -1; dx <= 1 && !Edge; dx++)
						Edge = Inside(x + dx, y + dy) && vMaskBefore[(y + dy) * m_W + x + dx] && !m_vMask[(y + dy) * m_W + x + dx];
				if(Edge && m_vCells[y * m_W + x] == 0 && !m_vKeep[y * m_W + x])
				{
					m_vCells[y * m_W + x] = TILE_SOLID;
					m_vInner[y * m_W + x] = false;
				}
			}
		SyncSim();
		std::vector<SRaceTick> vPath;
		bool Same = m_Sim.Run(m_Spawn, m_vIn, vPath) == (int)m_vIn.size();
		for(size_t i = 0; Same && i < vPath.size(); i++)
			Same = distance(vPath[i].m_Pos, m_vPath[i].m_Pos) <= 0.01f;
		if(!Same)
		{
			m_vMask = vMaskBefore;
			m_vInner = vInnerBefore;
			m_vCells = vCellsBefore;
		}
	}

	// the cells of a straight line through Cell (a column when Vertical, else a row) on free cells of the area, at
	// most Reach tiles each way
	std::vector<ivec2> LineCells(ivec2 Cell, bool Vertical, int Reach) const
	{
		std::vector<ivec2> v;
		for(int s = -1; s <= 1; s += 2)
			for(int k = s < 0 ? 0 : 1; k <= Reach; k++)
			{
				const int x = Cell.x + (Vertical ? 0 : s * k), y = Cell.y + (Vertical ? s * k : 0);
				if(!Free(x, y) || m_vCells[y * m_W + x] != 0)
					break;
				v.emplace_back(x, y);
			}
		return v;
	}

	// the ticks in which the tee touches one of the cells
	std::vector<int> TouchTicks(const std::vector<ivec2> &vLine) const
	{
		std::vector<int> v;
		for(size_t i = 0; i < m_vPath.size(); i++)
		{
			const vec2 p = m_vPath[i].m_Pos;
			for(const ivec2 &c : vLine)
				if(p.x + HALF > c.x * TS && p.x - HALF < (c.x + 1) * TS && p.y + HALF > c.y * TS && p.y - HALF < (c.y + 1) * TS)
				{
					v.push_back((int)i);
					break;
				}
		}
		return v;
	}

	ivec2 m_StartLineCell = ivec2(-1, -1), m_FinishCell = ivec2(-1, -1);
	bool m_Lines = true; // start and finish lines (off: only parts, second ways)
	// a start or finish line across the tee's way at one of the ticks (from wall to wall when it can be), touched only around that tick (a start
	// touched later would restart the time, a finish touched earlier would end the race early)
	bool PlaceLine(int First, int Last, int Step, int Index)
	{
		// across the whole way when it can be, else a short line
		return PlaceLine(First, Last, Step, Index, 60) || PlaceLine(First, Last, Step, Index, 4);
	}
	bool PlaceLine(int First, int Last, int Step, int Index, int Reach)
	{
		for(int t = First; Step > 0 ? t < Last : t > Last; t += Step)
		{
			if(t < 0 || t >= TickNow())
				break;
			const SRaceTick &T = m_vPath[t];
			const std::vector<ivec2> vLine = LineCells(ivec2(CellOf(T.m_Pos.x), CellOf(T.m_Pos.y)), std::abs(T.m_Vel.x) >= std::abs(T.m_Vel.y), Reach);
			if(vLine.size() < 3)
				continue;
			const std::vector<int> vTouch = TouchTicks(vLine);
			if(vTouch.empty() || vTouch.front() < t - 6 || vTouch.back() > t + 6)
				continue;
			for(const ivec2 &c : vLine)
				m_vCells[c.y * m_W + c.x] = Index;
			(Index == TILE_START ? m_StartLineCell : m_FinishCell) = vLine[0];
			return true;
		}
		return false;
	}

	// the whole committed state, to go back to (backtracking) or to keep the farthest course
	struct SSnap
	{
		std::vector<uint8_t> m_vCells;
		std::vector<SIn> m_vIn;
		std::vector<SRaceTick> m_vPath;
		std::vector<SRaceMove> m_vMoves;
		int m_LastFire;
		bool m_HasGrenade;
		int m_PickupTick, m_IntroLeft;
		CRaceSim::SState m_Base;
	};
	void Save(SSnap &S)
	{
		S.m_vCells = m_vCells;
		S.m_vIn = m_vIn;
		S.m_vPath = m_vPath;
		S.m_vMoves = m_vMoves;
		S.m_LastFire = m_LastFire;
		S.m_HasGrenade = m_HasGrenade;
		S.m_PickupTick = m_PickupTick;
		S.m_IntroLeft = m_IntroLeft;
		CRaceSim::Copy(m_Base, S.m_Base);
	}
	void Load(SSnap &S)
	{
		m_vCells = S.m_vCells;
		m_vIn = S.m_vIn;
		m_vPath = S.m_vPath;
		m_vMoves = S.m_vMoves;
		m_LastFire = S.m_LastFire;
		m_HasGrenade = S.m_HasGrenade;
		m_PickupTick = S.m_PickupTick;
		m_IntroLeft = S.m_IntroLeft;
		CRaceSim::Copy(S.m_Base, m_Base);
		SyncSim();
		m_vNear.assign(m_W * m_H, 0);
		MarkPath(0);
	}

	// the next move's kind (0 run, 1 jump, 2 grenade boost, 3 double grenade, 4 hook swing, 5 shoot under, 6 land,
	// 7 fall, 8 air grenade), weighted by the options: difficulty (easy moves or hard ones), how much hook / grenade /
	// double grenade, creativity (unusual moves), variety (the same kind again soon is less likely), and the weapons
	// the tee has now (no grenade moves before the pickup, single grenades first after it)
	int PickKind()
	{
		std::vector<std::pair<int, float>> vKinds; // move kind, weight
		if(Now().m_Grounded)
			vKinds = {{0, 1.6f}, {1, 1.0f}, {2, 2.0f}, {3, 1.2f}};
		else if(m_Tunnel)
			vKinds = {{4, 1.6f}, {5, 1.0f}, {6, 1.2f}, {7, 1.0f}, {8, 2.0f}};
		else
			vKinds = {{4, 1.6f}, {5, 1.4f}, {6, 1.5f}, {7, 0.8f}};
		const int d = std::clamp(m_Opt.m_Difficulty, 1, 5);
		const float Easy = (7 - d) / 4.0f, Hard = (d + 1) / 4.0f;
		const float Unusual = 0.5f + m_Opt.m_Creativity / 10.0f;
		for(auto &K : vKinds)
		{
			const int k = K.first;
			const bool Gren = k == 2 || k == 3 || k == 5 || k == 8;
			if(k == 0 || k == 1 || k == 6 || k == 7)
				K.second *= Easy;
			if(k == 3 || k == 5 || k == 8)
				K.second *= Hard;
			if(k == 5 || k == 7)
				K.second *= Unusual;
			if(k == 4)
				K.second *= m_Opt.m_HookUse / 5.0f;
			if(Gren)
				K.second *= m_HasGrenade ? m_Opt.m_GrenadeUse / 5.0f : 0.0f;
			if(k == 3)
				K.second *= m_IntroLeft > 0 ? 0.0f : m_Opt.m_DoubleUse / 5.0f;
			if(Gren && k != 3 && m_IntroLeft > 0)
				K.second *= 2.0f; // the grenade was just picked up: simple grenade jumps first
			// variety: the same kind in the last 4 moves
			int Same = 0;
			for(size_t i = m_vMoves.size() > 4 ? m_vMoves.size() - 4 : 0; i < m_vMoves.size(); i++)
				Same += m_vMoves[i].m_Kind == k ? 1 : 0;
			K.second /= 1.0f + Same * m_Opt.m_Variety / 4.0f;
		}
		float Sum = 0;
		for(auto &K : vKinds)
			Sum += K.second;
		if(Sum <= 0.0f)
		{
			// everything switched off: run / fall (always possible)
			return Now().m_Grounded ? 0 : 7;
		}
		float r = Rand(0, Sum);
		int Kind = vKinds.back().first;
		for(auto &K : vKinds)
			if(K.second > 0.0f)
				Kind = K.first; // (rounding fallback: the last one switched on)
		for(auto &K : vKinds)
		{
			if(K.second > 0.0f && r < K.second)
				return K.first;
			r -= K.second;
		}
		return Kind;
	}

	bool Plan()
	{
		ivec2 A;
		if(!SetupArea(A))
		{
			m_Log = "the area is too small or too short (needs a way of 20 tiles)";
			return false;
		}
		// start: the nearest spot to the start end with a floor under it, else a small floor under that end
		std::vector<int> vFromA(m_W * m_H, FAR);
		{
			std::vector<ivec2> vQueue = {A};
			vFromA[A.y * m_W + A.x] = 0;
			ivec2 Spot(-1, -1);
			for(size_t q = 0; q < vQueue.size() && Spot.x < 0; q++)
			{
				const ivec2 c = vQueue[q];
				if(vFromA[c.y * m_W + c.x] > 10)
					break;
				if(Inner(c.x, c.y - 1) && Inside(c.x, c.y + 1) && (m_vCells[(c.y + 1) * m_W + c.x] == TILE_SOLID || m_vCells[(c.y + 1) * m_W + c.x] == TILE_NOHOOK))
					Spot = c;
				const ivec2 aN[4] = {ivec2(c.x + 1, c.y), ivec2(c.x - 1, c.y), ivec2(c.x, c.y + 1), ivec2(c.x, c.y - 1)};
				for(const ivec2 &n : aN)
					if(Inner(n.x, n.y) && vFromA[n.y * m_W + n.x] == FAR)
					{
						vFromA[n.y * m_W + n.x] = vFromA[c.y * m_W + c.x] + 1;
						vQueue.push_back(n);
					}
			}
			if(Spot.x < 0)
			{
				Spot = A;
				for(int x = A.x - 2; x <= A.x + 2; x++)
					if(Free(x, A.y + 1))
						m_vCells[(A.y + 1) * m_W + x] = TILE_SOLID;
			}
			m_Spawn = vec2((Spot.x + 0.5f) * TS, (Spot.y + 0.5f) * TS); // tile center, as the game spawns
		}
		m_Sim.m_FreezeKills = m_Opt.m_Gores != 0;
		SyncSim();
		m_Sim.Start(m_Spawn, m_Base);
		{
			SCand C;
			C.m_Name = "start";
			C.m_MayLand = true;
			C.m_vIn = Fly(6, 0);
			if(!Check(C))
			{
				m_Log = "start failed";
				return false;
			}
			Commit(C);
		}

		const int FinishDist = 5;
		const int StartDist = DistAt(Now().m_Pos);
		m_StartDist = StartDist;
		// a course that doesn't reach the far end is kept when it went far enough: the finish goes where it stopped
		const auto &&FarEnough = [&]() {
			const int Done = StartDist - DistAt(Now().m_Pos);
			return Done >= 40 || Done >= StartDist / 3;
		};
		int Fails = 0;
		// stuck: go back a few moves and try others (the way back is the light state before each move); the farthest
		// course ever reached is kept for the end
		std::vector<std::unique_ptr<SSnap>> vBack;
		SSnap Best;
		Save(Best);
		int BestDist = DistAt(Now().m_Pos);
		int Backtracks = 0, Rounds = 0, MovesSinceBest = 0, BacktracksAtBest = 0;
		while(DistAt(Now().m_Pos) > FinishDist)
		{
			if(TickNow() > 50 * 300 || ++Rounds > 8000 + 30 * StartDist || std::chrono::steady_clock::now() > m_Deadline)
				break;
			if(Backtracks - BacktracksAtBest > 40)
				break; // no way on from here: a new attempt starts with other first moves
			if(m_Tunnel && Backtracks - BacktracksAtBest > 12)
				m_Help = true; // the shape alone doesn't get on here: thick help blocks
			const int Dir = DirAt(Now().m_Pos);
			const int Kind = PickKind();
			std::vector<SCand> vFound;
			const int Tries = Kind == 3 ? 3 : 25; // the double grenade scans its angles itself
			for(int Try = 0; Try < Tries; Try++)
			{
				SCand C;
				// mostly the way to the end, sometimes the other way (to get around)
				const int D = Try % (m_Opt.m_Creativity >= 7 ? 3 : 5) == (m_Opt.m_Creativity >= 7 ? 2 : 4) ? -Dir : Dir;
				bool Ok = false;
				switch(Kind)
				{
				case 0: Ok = MoveRun(C, D); break;
				case 1: Ok = MoveJump(C, D); break;
				case 2: Ok = MoveGroundBoost(C, D); break;
				case 3: Ok = MoveDoubleGrenade(C, D); break;
				case 4: Ok = MoveHookSwing(C, D); break;
				case 5: Ok = MoveShootUnder(C, D); break;
				case 6: Ok = MoveLand(C, D); break;
				case 7: Ok = MoveFall(C, D); break;
				case 8: Ok = MoveAirGrenade(C, D); break;
				}
				if(Ok)
					vFound.push_back(std::move(C));
			}
			std::sort(vFound.begin(), vFound.end(), [](const SCand &a, const SCand &b) { return a.m_Score > b.m_Score; });
			bool Found = false;
			for(size_t k = 0; k < vFound.size() && k < 4 && !Found; k++)
				if(FullCheck(vFound[k]))
				{
					vBack.push_back(std::make_unique<SSnap>());
					Save(*vBack.back());
					if(vBack.size() > 12)
						vBack.erase(vBack.begin());
					Commit(vFound[k], Kind);
					Found = true;
				}
			if(!Found)
			{
				if(++Fails > 12)
				{
					if(vBack.empty())
					{
						// nothing left to go back to: from the farthest point again
						Load(Best);
						Backtracks++;
						Fails = 0;
						continue;
					}
					const int Steps = std::min((int)vBack.size(), RandInt(1, 4));
					for(int k = 1; k < Steps; k++)
						vBack.pop_back();
					Load(*vBack.back());
					vBack.pop_back();
					Backtracks++;
					Fails = 0;
				}
				continue;
			}
			Fails = 0;
			if(DistAt(Now().m_Pos) < BestDist)
			{
				BestDist = DistAt(Now().m_Pos);
				Save(Best);
				m_Help = false;
				MovesSinceBest = 0;
				BacktracksAtBest = Backtracks;
				if(m_pProgress && StartDist > 0)
				{
					const int Percent = 100 * (StartDist - BestDist) / StartDist;
					if(Percent > m_pProgress->load())
						m_pProgress->store(Percent);
				}
			}
			else if(++MovesSinceBest > 10)
			{
				// going around without getting closer: back to the farthest point, other moves from there
				Load(Best);
				vBack.clear();
				Backtracks++;
				MovesSinceBest = 0;
			}
		}
		if(DistAt(Now().m_Pos) > BestDist)
			Load(Best);
		if(DistAt(Now().m_Pos) > FinishDist && !FarEnough())
		{
			m_Log = "stuck " + std::to_string(DistAt(Now().m_Pos)) + " tiles before the end";
			return false;
		}

		// start line where the tee is StartRun tiles away from the spawn (the start area before it), finish line a few
		// ticks before the end; both straight across the area's free part, across the way the tee moves there. Only
		// parts and second ways: no lines (the course is a piece of a bigger map)
		int StartTick = -1;
		const float StartRun = std::clamp(m_Opt.m_StartRun, 1, 60) * TS;
		for(size_t i = 0; i < m_vPath.size() && StartTick < 0; i++)
			if(distance(m_vPath[i].m_Pos, m_Spawn) > StartRun)
				StartTick = (int)i;
		if(StartTick < 0)
			StartTick = std::min(TickNow() / 3, 30);
		m_Reached = StartDist - DistAt(Now().m_Pos);
		m_WayLength = StartDist;
		if(m_Reached + 6 < m_WayLength)
			CutAfterEnd();
		if(m_Lines)
		{
			if(!PlaceLine(StartTick, StartTick + 60, 1, TILE_START))
			{
				m_Log = "no place for the start line";
				return false;
			}
			if(!PlaceLine(TickNow() - 2, StartTick + 60, -1, TILE_FINISH))
			{
				m_Log = "no place for the finish line";
				return false;
			}
		}
		if(!Replay())
			return false;
		if(m_Tunnel && (m_Opt.m_Death > 0 || m_Opt.m_Unhook > 0))
			AddHazards();
		if(m_Opt.m_Gores && m_Opt.m_Freeze > 0)
			AddFreeze();
		if(m_Opt.m_OnlyParts && m_Opt.m_OpenEnds && !m_Opt.m_Alt)
			OpenEnds();
		return true;
	}

	// only parts: the end caps of the drawn way are left as the map has them (open to the next part), when the course
	// is the same with air there (else they stay closed)
	bool m_OpenStart = false, m_OpenEnd = false;
	std::vector<bool> m_vOpenNow; // the cap cells that are open
	void OpenEnds()
	{
		if(m_Opt.m_vOpen.size() != (size_t)m_W * m_H)
			return;
		const vec2 End = Now().m_Pos;
		for(int Side = 0; Side < 2; Side++)
		{
			// the cap near the spawn (side 0) or near the end (side 1)
			std::vector<std::pair<int, uint8_t>> vOld;
			for(int i = 0; i < m_W * m_H; i++)
			{
				if(!m_Opt.m_vOpen[i] || m_vKeep[i])
					continue;
				const vec2 c((i % m_W + 0.5f) * TS, (i / m_W + 0.5f) * TS);
				if((distance(c, m_Spawn) < distance(c, End)) != (Side == 0))
					continue;
				vOld.emplace_back(i, m_vCells[i]);
				m_vCells[i] = 0;
			}
			if(vOld.empty())
				continue;
			if(SamePath())
			{
				(Side == 0 ? m_OpenStart : m_OpenEnd) = true;
				m_vOpenNow.resize(m_W * m_H, false);
				for(const auto &[i, Old] : vOld)
					m_vOpenNow[i] = true;
			}
			else
				for(const auto &[i, Old] : vOld)
					m_vCells[i] = Old;
		}
		SyncSim();
	}

	// the course's quality, 0-100: how far it goes, how fast (tiles per second), how many kinds of moves
	int Quality() const
	{
		if(m_vPath.size() < 2 || m_WayLength <= 0)
			return 0;
		float Way = 0;
		for(size_t i = 1; i < m_vPath.size(); i++)
			Way += distance(m_vPath[i].m_Pos, m_vPath[i - 1].m_Pos);
		const float Speed = Way / m_vPath.size() * (float)SERVER_TICK_SPEED / TS;
		std::vector<int> vKinds;
		for(const SRaceMove &M : m_vMoves)
			if(M.m_Kind >= 0 && std::find(vKinds.begin(), vKinds.end(), M.m_Kind) == vKinds.end())
				vKinds.push_back(M.m_Kind);
		const float Variety = vKinds.size() / (float)std::max<size_t>(1, std::min<size_t>(7, m_vMoves.size()));
		const float Reach = std::min(1.0f, m_Reached / (float)m_WayLength);
		return (int)std::round(40.0f * Reach + 35.0f * std::min(1.0f, Speed / 40.0f) + 25.0f * std::min(1.0f, Variety));
	}

	// the recorded inputs on the blocks as they are now give exactly the committed path (and the tee lives)
	bool SamePath()
	{
		SyncSim();
		std::vector<SRaceTick> vPath;
		if(m_Sim.Run(m_Spawn, m_vIn, vPath) < (int)m_vIn.size())
			return false;
		for(size_t i = 0; i < vPath.size(); i++)
			if(distance(vPath[i].m_Pos, m_vPath[i].m_Pos) > 0.01f)
				return false;
		return true;
	}

	// tunnel style: unhook pieces on the walls and death strips on floors near the course, each kept only when the
	// replay is still the same (the course never hooks the unhook or touches the death)
	void AddHazards()
	{
		MarkPath(0);
		// the tee's cells and some around (precision 0: 3 tiles, 10: 1 tile), and nothing near the start and the end
		// (entrance and exit stay clean)
		std::vector<uint8_t> vTouched(m_W * m_H, 0);
		const int R = 1 + (int)std::round(2.0f * (10 - std::clamp(m_Opt.m_Precision, 0, 10)) / 10.0f);
		for(const SRaceTick &T : m_vPath)
			for(int dy = -R; dy <= R; dy++)
				for(int dx = -R; dx <= R; dx++)
				{
					const int x = CellOf(T.m_Pos.x) + dx, y = CellOf(T.m_Pos.y) + dy;
					if(Inside(x, y))
						vTouched[y * m_W + x] = 1;
				}
		for(const vec2 &Spot : {m_Spawn, Now().m_Pos})
			for(int dy = -8; dy <= 8; dy++)
				for(int dx = -8; dx <= 8; dx++)
				{
					const int x = CellOf(Spot.x) + dx, y = CellOf(Spot.y) + dy;
					if(Inside(x, y))
						vTouched[y * m_W + x] = 2;
				}
		// wall cells facing the free part, near the course
		std::vector<ivec2> vWall, vFloor;
		for(int y = 1; y < m_H - 1; y++)
			for(int x = 1; x < m_W - 1; x++)
			{
				const int i = y * m_W + x;
				if(!m_vNear[i])
					continue;
				if(m_vKeep[i] || vTouched[i] == 2 || (m_Opt.m_vProtect.size() == (size_t)m_W * m_H && m_Opt.m_vProtect[i]))
					continue;
				if(m_vCells[i] == TILE_SOLID && m_vMask[i] && (Inner(x + 1, y) || Inner(x - 1, y) || Inner(x, y + 1) || Inner(x, y - 1)))
					vWall.emplace_back(x, y);
				if(Inner(x, y) && m_vCells[i] == 0 && !vTouched[i] && m_vCells[i + m_W] == TILE_SOLID)
					vFloor.emplace_back(x, y);
			}
		// more with a higher difficulty (0.4x very easy .. 1.6x expert)
		const float More = 0.4f + 0.3f * (std::clamp(m_Opt.m_Difficulty, 1, 5) - 1);
		const int DeathTries = (int)(m_Reached * m_Opt.m_Death / 500 * More), UnhookTries = (int)(m_Reached * m_Opt.m_Unhook / 500 * More);
		for(int t = 0; t < DeathTries + UnhookTries; t++)
		{
			const bool Death = t < DeathTries;
			const std::vector<ivec2> &vFrom = Death ? vFloor : vWall;
			if(vFrom.empty())
				continue;
			const ivec2 c = vFrom[RandInt(0, (int)vFrom.size() - 1)];
			// a run of 3-7 cells along the wall / floor from there
			std::vector<std::pair<int, uint8_t>> vOld;
			const int Len = RandInt(3, 7);
			const bool Along = Death || Inner(c.x, c.y + 1) || Inner(c.x, c.y - 1); // a floor or ceiling: along x
			for(int k = 0; k < Len; k++)
			{
				const int x = c.x + (Along ? k : 0), y = c.y + (Along ? 0 : k);
				if(!Inside(x, y))
					break;
				const int i = y * m_W + x;
				if(m_vKeep[i] || vTouched[i] == 2 || (m_Opt.m_vProtect.size() == (size_t)m_W * m_H && m_Opt.m_vProtect[i]))
					break;
				const bool Ok = Death ? (Inner(x, y) && m_vCells[i] == 0 && !vTouched[i] && m_vCells[i + m_W] == TILE_SOLID) :
							(m_vCells[i] == TILE_SOLID && m_vMask[i] && (Inner(x + 1, y) || Inner(x - 1, y) || Inner(x, y + 1) || Inner(x, y - 1)));
				if(!Ok)
					break;
				vOld.emplace_back(i, m_vCells[i]);
				m_vCells[i] = Death ? TILE_DEATH : TILE_NOHOOK;
			}
			if(vOld.size() >= 2 && SamePath())
				continue;
			for(const auto &[i, Old] : vOld)
				m_vCells[i] = Old;
		}
		SyncSim();
	}

	// gores: freeze along the walls (air cells next to hook or unhook, 1-3 thick), in patches (Freeze % of them), never
	// where the tee's body passes (plus a margin from the precision) nor near the start and the end. All patches go in
	// at once; when the replay changes, each patch is tried alone and kept only when the replay stays the same
	void AddFreeze()
	{
		std::vector<uint8_t> vTouched(m_W * m_H, 0);
		const float Margin = 4.0f + 3.0f * (10 - std::clamp(m_Opt.m_Precision, 0, 10)); // pixels around the body
		for(const SRaceTick &T : m_vPath)
		{
			const int X0 = CellOf(T.m_Pos.x - HALF - Margin), X1 = CellOf(T.m_Pos.x + HALF + Margin);
			const int Y0 = CellOf(T.m_Pos.y - HALF - Margin), Y1 = CellOf(T.m_Pos.y + HALF + Margin);
			for(int y = Y0; y <= Y1; y++)
				for(int x = X0; x <= X1; x++)
					if(Inside(x, y))
						vTouched[y * m_W + x] = 1;
		}
		for(const vec2 &Spot : {m_Spawn, Now().m_Pos})
			for(int dy = -6; dy <= 6; dy++)
				for(int dx = -6; dx <= 6; dx++)
				{
					const int x = CellOf(Spot.x) + dx, y = CellOf(Spot.y) + dy;
					if(Inside(x, y))
						vTouched[y * m_W + x] = 1;
				}
		// distance from the walls through the free part (1 = next to a wall)
		const auto &&Wall = [&](int i) { return m_vCells[i] == TILE_SOLID || m_vCells[i] == TILE_NOHOOK; };
		std::vector<int> vDist(m_W * m_H, FAR);
		std::vector<int> vQueue;
		for(int i = 0; i < m_W * m_H; i++)
			if(Wall(i))
			{
				vDist[i] = 0;
				vQueue.push_back(i);
			}
		const int MaxT = std::clamp(std::max(m_Opt.m_FreezeMin, m_Opt.m_FreezeMax), 1, 6), MinT = std::clamp(m_Opt.m_FreezeMin, 1, MaxT);
		for(size_t q = 0; q < vQueue.size(); q++)
		{
			const int c = vQueue[q];
			if(vDist[c] >= MaxT)
				continue;
			const int cx = c % m_W, cy = c / m_W;
			const int aN[4][2] = {{cx + 1, cy}, {cx - 1, cy}, {cx, cy + 1}, {cx, cy - 1}};
			for(const auto &n : aN)
			{
				if(!Inside(n[0], n[1]))
					continue;
				const int i = n[1] * m_W + n[0];
				if(vDist[i] != FAR || m_vCells[i] != 0)
					continue;
				vDist[i] = vDist[c] + 1;
				vQueue.push_back(i);
			}
		}
		// patches of 12x12 tiles, each with its own thickness
		constexpr int P = 12;
		const int PW = (m_W + P - 1) / P, PH = (m_H + P - 1) / P;
		std::vector<std::vector<int>> vPatches(PW * PH);
		std::vector<int> vThick(PW * PH);
		std::vector<bool> vOn(PW * PH);
		for(int p = 0; p < PW * PH; p++)
		{
			vThick[p] = RandInt(MinT, MaxT);
			vOn[p] = RandInt(0, 99) < m_Opt.m_Freeze;
		}
		for(int i = 0; i < m_W * m_H; i++)
		{
			const int x = i % m_W, y = i / m_W, p = (y / P) * PW + x / P;
			if(!vOn[p] || vDist[i] == FAR || vDist[i] == 0 || vDist[i] > vThick[p] || vTouched[i] || !Inner(x, y) || m_vKeep[i] ||
				(m_Opt.m_vProtect.size() == (size_t)m_W * m_H && m_Opt.m_vProtect[i]))
				continue;
			vPatches[p].push_back(i);
		}
		const auto &&Set = [&](const std::vector<int> &v, int Index) {
			for(const int i : v)
				m_vCells[i] = Index;
		};
		for(const auto &v : vPatches)
			Set(v, TILE_FREEZE);
		if(!SamePath())
		{
			for(const auto &v : vPatches)
				Set(v, 0);
			for(const auto &v : vPatches)
			{
				if(v.empty())
					continue;
				Set(v, TILE_FREEZE);
				if(!SamePath())
					Set(v, 0);
			}
		}
		SyncSim();
	}

	// the proof: the recorded inputs on the final blocks give the same path, the tee never dies and passes the finish
	bool Replay()
	{
		SyncSim();
		std::vector<SRaceTick> vPath;
		if(m_Sim.Run(m_Spawn, m_vIn, vPath) < (int)m_vIn.size())
		{
			m_Log = "replay: the tee died";
			return false;
		}
		for(size_t i = 0; i < vPath.size(); i++)
			if(distance(vPath[i].m_Pos, m_vPath[i].m_Pos) > 0.01f)
			{
				m_Log = "replay: path differs at tick " + std::to_string(i);
				return false;
			}
		m_vPath = vPath;
		return true;
	}
};
} // namespace

bool PlanRacePart(int Width, int Height, const std::vector<bool> &vMask, uint32_t Seed, SRacePlanResult &Result,
	const std::vector<bool> &vStart, const std::vector<bool> &vEnd, bool Carve, std::atomic<int> *pProgress, const SRaceOptions &Options)
{
	Result = SRacePlanResult();
	Result.m_Width = Width;
	Result.m_Height = Height;
	std::vector<bool> vArea = vMask;
	if(vArea.size() != (size_t)Width * Height)
		vArea.assign((size_t)Width * Height, true);
	// a second way is harder than the first
	SRaceOptions Opt = Options;
	if(Opt.m_Alt)
	{
		Opt.m_Difficulty = std::min(5, Opt.m_Difficulty + (Opt.m_AltHarder + 2) / 4);
		Opt.m_Precision = std::min(10, Opt.m_Precision + Opt.m_AltHarder / 2);
	}
	Opt.m_Difficulty = std::clamp(Opt.m_Difficulty, 1, 5);
	if(Opt.m_Gores)
	{
		// gores: hook, jumps and falls only
		Opt.m_GrenadeAt = -1;
		Opt.m_GrenadeUse = 0;
		Opt.m_DoubleUse = 0;
		Opt.m_EnterGrenade = 0;
	}
	// weapons at the start: entering with one (only parts, second ways) or the pickup option
	const int GrenadeAt = std::clamp(Opt.m_GrenadeAt, -1, 9);
	const bool Piece = Opt.m_OnlyParts || Opt.m_Alt;
	bool StartGrenade = GrenadeAt == 0;
	if(Opt.m_EnterGrenade >= 0)
		StartGrenade = Opt.m_EnterGrenade != 0;
	// a course that stops before the end gets more tries until the time is up; the one that goes farthest is kept.
	// The quality option: that many more full courses are made (while there is time) and the best is kept
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(Opt.m_Seconds, 2, 600));
	const int Wanted = 1 + std::clamp(Opt.m_Quality, 0, 10);
	int Full = 0;
	int BestQuality = -1;
	for(int Attempt = 0; Attempt < 60 && (Attempt == 0 || std::chrono::steady_clock::now() < Deadline); Attempt++)
	{
		CPlanner Planner(Width, Height, vArea, Seed * 7919u + Attempt);
		Planner.m_vStartArea = vStart;
		Planner.m_vEndArea = vEnd;
		Planner.m_Carve = Carve && !Opt.m_Alt;
		Planner.m_Opt = Opt;
		Planner.m_Tunnel = Opt.m_Style == 0;
		Planner.m_Deadline = Deadline;
		Planner.m_pProgress = pProgress;
		Planner.m_HasGrenade = StartGrenade;
		Planner.m_GrenadeFrac = StartGrenade ? 0 : (Opt.m_Alt ? -1 : GrenadeAt);
		Planner.m_Lines = !Piece;
		if(!Planner.Plan())
		{
			Result.m_Log += Planner.m_Log + "; ";
			if(Planner.m_Log.rfind("the area", 0) == 0)
				break;
			continue;
		}
		const bool Whole = Planner.m_Reached + 6 >= Planner.m_WayLength;
		const int Quality = Planner.Quality();
		Result.m_Log += "attempt " + std::to_string(Attempt + 1) + ": way " + std::to_string(Planner.m_Reached) + " of " + std::to_string(Planner.m_WayLength) + " tiles, quality " + std::to_string(Quality) + " (end " + std::to_string((int)(Planner.Now().m_Pos.x / TS)) + " " + std::to_string((int)(Planner.Now().m_Pos.y / TS)) + "); ";
		// a whole course beats one that stops early; among whole ones the better quality
		const bool ResultWhole = Result.m_Ok && Result.m_Reached + 6 >= Result.m_WayLength;
		const bool Better = !Result.m_Ok || (Whole && !ResultWhole) || (Whole == ResultWhole && (Whole ? Quality > BestQuality : Planner.m_Reached > Result.m_Reached));
		if(Better)
		{
			BestQuality = Quality;
			Result.m_Ok = true;
			Result.m_vTiles.assign(Planner.m_vCells.begin(), Planner.m_vCells.end());
			// selected cells the course doesn't use (walls moved in, cut off after an early end) are solid, so the
			// walls are thick (not a thin line with air behind it); kept cells and open ends are not written
			for(size_t i = 0; i < Result.m_vTiles.size(); i++)
			{
				if(vArea[i] && !Planner.m_vMask[i])
					Result.m_vTiles[i] = TILE_SOLID;
				if(Planner.m_vKeep[i] || (i < Planner.m_vOpenNow.size() && Planner.m_vOpenNow[i]))
					Result.m_vTiles[i] = -1;
			}
			Result.m_vPath = Planner.m_vPath;
			Result.m_SpawnX = (int)(Planner.m_Spawn.x / TS);
			Result.m_SpawnY = (int)(Planner.m_Spawn.y / TS);
			Result.m_vMoves = Planner.m_vMoves;
			Result.m_Reached = Planner.m_Reached;
			Result.m_WayLength = Planner.m_WayLength;
			Result.m_StartGrenade = StartGrenade;
			Result.m_PickupX = Result.m_PickupY = -1;
			Result.m_PickupTick = StartGrenade ? 0 : -1;
			if(!StartGrenade && Planner.m_PickupTick >= 0 && Planner.m_PickupTick < (int)Planner.m_vPath.size())
			{
				const vec2 p = Planner.m_vPath[Planner.m_PickupTick].m_Pos;
				const int i = CellOf(p.y) * Width + CellOf(p.x);
				if(Result.m_vTiles[i] == TILE_AIR)
				{
					Result.m_PickupX = CellOf(p.x);
					Result.m_PickupY = CellOf(p.y);
					Result.m_PickupTick = Planner.m_PickupTick;
				}
			}
			Result.m_Lines = Planner.m_Lines;
			Result.m_StartLineX = Planner.m_StartLineCell.x;
			Result.m_StartLineY = Planner.m_StartLineCell.y;
			Result.m_FinishX = Planner.m_FinishCell.x;
			Result.m_FinishY = Planner.m_FinishCell.y;
			Result.m_EndX = CellOf(Planner.Now().m_Pos.x);
			Result.m_EndY = CellOf(Planner.Now().m_Pos.y);
			Result.m_Quality = Quality;
			Result.m_Difficulty = Opt.m_Difficulty;
			Result.m_OpenStart = Planner.m_OpenStart;
			Result.m_OpenEnd = Planner.m_OpenEnd;
		}
		if(Whole && ++Full >= Wanted)
			break;
	}
	Result.m_Courses = Full;
	return Result.m_Ok;
}

void RaceWayShape(const std::vector<ivec2> &vPoints, uint32_t Seed, int &X0, int &Y0, int &W, int &H,
	std::vector<bool> &vMask, std::vector<bool> &vStart, std::vector<bool> &vEnd, const SRaceOptions &Opt, std::vector<bool> *pWall, std::vector<bool> *pOpen)
{
	std::mt19937 Rng(Seed);
	const auto &&RandInt = [&](int a, int b) { return std::uniform_int_distribution<int>(std::min(a, b), std::max(a, b))(Rng); };
	const bool Tunnel = Opt.m_Style == 0;
	const int MinH = std::clamp(Opt.m_MinHeight, 4, 40), MaxH = std::clamp(std::max(Opt.m_MaxHeight, Opt.m_MinHeight), 4, 40);
	// the hand-drawn way as a few straight pieces (it wobbles), mostly flat ones: pieces that are nearly level
	// become level and nearly upright ones upright (and the others 45 degrees in tunnel style), so the floors are
	// long and straight to run on
	std::vector<vec2> vSimple;
	{
		std::vector<vec2> vIn;
		for(const ivec2 &p : vPoints)
			vIn.emplace_back(p.x, p.y);
		std::vector<bool> vKeep(vIn.size(), false);
		vKeep.front() = vKeep.back() = true;
		// Douglas-Peucker: keep the point farthest from the line while it is more than 3 tiles off
		std::vector<std::pair<size_t, size_t>> vStack = {{0, vIn.size() - 1}};
		while(!vStack.empty())
		{
			const auto [a, b] = vStack.back();
			vStack.pop_back();
			float Worst = 3.0f;
			size_t At = 0;
			for(size_t i = a + 1; i < b; i++)
			{
				const vec2 d = vIn[b] - vIn[a];
				const float Len = length(d);
				const float Off = Len < 0.01f ? distance(vIn[i], vIn[a]) : std::abs(d.x * (vIn[i].y - vIn[a].y) - d.y * (vIn[i].x - vIn[a].x)) / Len;
				if(Off > Worst)
				{
					Worst = Off;
					At = i;
				}
			}
			if(At)
			{
				vKeep[At] = true;
				vStack.push_back({a, At});
				vStack.push_back({At, b});
			}
		}
		std::vector<vec2> vOrig;
		for(size_t i = 0; i < vIn.size(); i++)
			if(vKeep[i])
				vOrig.push_back(vIn[i]);
		vSimple.push_back(vOrig[0]);
		for(size_t i = 1; i < vOrig.size(); i++)
		{
			// each piece goes from the snapped end before towards the drawn point (not by the drawn piece's own
			// length: small errors would add up and the tunnel would drift far from the drawn way)
			const vec2 Prev = vSimple.back();
			const vec2 d = vOrig[i] - Prev;
			if(std::abs(d.x) < 1.0f && std::abs(d.y) < 1.0f)
				continue;
			// built style: like before (nearly level / upright snapped, others kept); tunnel: level, upright or 45
			const float Snap = !Tunnel ? 0.5f : Opt.m_Diagonals ? 0.41f : 1.0f;
			if(std::abs(d.y) < Snap * std::abs(d.x))
				vSimple.emplace_back(Prev.x + d.x, Prev.y);
			else if(std::abs(d.x) < Snap * std::abs(d.y))
				vSimple.emplace_back(Prev.x, Prev.y + d.y);
			else if(!Tunnel)
				vSimple.push_back(Prev + d);
			else
			{
				// 45 degrees, ending near the drawn point (the next piece aims at its drawn point again)
				const float k = std::round((std::abs(d.x) + std::abs(d.y)) / 2.0f);
				vSimple.emplace_back(Prev.x + (d.x < 0 ? -k : k), Prev.y + (d.y < 0 ? -k : k));
			}
		}
	}
	// the corridor as boxes around the way: level pieces as high as the tunnel (a new height every 20-40 tiles: steps
	// in floor and ceiling, not bumps), upright pieces (shafts) about MinHeight wide, 45 degree pieces as stairs of
	// about the same height; some corners of a tunnel become rooms
	struct SBox
	{
		int m_X0, m_Y0, m_X1, m_Y1;
		size_t m_Way; // index along the way (for the start / end pieces)
		bool m_Room = false;
	};
	std::vector<SBox> vBoxes;
	size_t WayIndex = 0;
	const int StepMin = std::clamp(Opt.m_StepMin, 3, 200), StepMax = std::clamp(std::max(Opt.m_StepMax, Opt.m_StepMin), 3, 200);
	int Height = RandInt(MinH, MaxH), Left = RandInt(StepMin, StepMax);
	const int Shaft = RandInt(std::clamp(Opt.m_MinShaft, 4, 40), std::clamp(std::max(Opt.m_MaxShaft, Opt.m_MinShaft), 4, 40));
	for(size_t i = 1; i < vSimple.size(); i++)
	{
		const vec2 a = vSimple[i - 1], b = vSimple[i];
		const int n = std::max(1, (int)std::ceil(std::max(std::abs(b.x - a.x), std::abs(b.y - a.y))));
		const bool Level = std::abs(b.y - a.y) < 0.5f, Upright = std::abs(b.x - a.x) < 0.5f;
		if(!Tunnel)
			Height = RandInt(9, 17);
		for(int k = 0; k <= n; k++)
		{
			if(Tunnel && --Left <= 0)
			{
				Height = RandInt(MinH, MaxH);
				Left = RandInt(StepMin, StepMax);
			}
			const vec2 p = mix(a, b, k / (float)n);
			int Rx, Ry; // half sizes of the box (the box is 2R+1)
			if(!Tunnel)
				Rx = Ry = Height / 2;
			else if(Level)
				Rx = Ry = Height / 2;
			else if(Upright)
				Rx = Ry = std::max(2, Shaft / 2);
			else
				Rx = Ry = std::max(3, (int)std::round((1.41f * Height + 3.0f) / 4.0f)); // 45 degrees: the box moves 1 across per 1 down, the tunnel is ~4R high, ~Height wide inside across the slope
			const int Px = (int)std::round(p.x), Py = (int)std::round(p.y);
			vBoxes.push_back({Px - Rx, Py - Ry, Px + Rx, Py + Ry, WayIndex++});
		}
		// a room at this corner (not at the first or last point, only where both pieces are long: a wobbly drawn way has
		// many small corners)
		const auto &&PieceLen = [&](size_t k) { return std::max(std::abs(vSimple[k].x - vSimple[k - 1].x), std::abs(vSimple[k].y - vSimple[k - 1].y)); };
		if(Tunnel && i + 1 < vSimple.size() && i > 1 && PieceLen(i) >= 12.0f && PieceLen(i + 1) >= 12.0f && RandInt(0, 99) < Opt.m_Rooms)
		{
			const int Rw = RandInt(std::clamp(Opt.m_MinRoomW, 8, 200), std::clamp(Opt.m_MaxRoomW, 8, 200));
			const int Rh = RandInt(std::clamp(Opt.m_MinRoomH, 8, 200), std::clamp(Opt.m_MaxRoomH, 8, 200));
			const int Ox = RandInt(Rw / 5, Rw - Rw / 5), Oy = RandInt(Rh / 5, Rh - Rh / 5);
			const int Px = (int)std::round(b.x), Py = (int)std::round(b.y);
			vBoxes.push_back({Px - Ox, Py - Oy, Px - Ox + Rw - 1, Py - Oy + Rh - 1, WayIndex - 1, true});
		}
	}
	int MinX = 1 << 30, MinY = 1 << 30, MaxX = -(1 << 30), MaxY = -(1 << 30);
	const int Band = std::clamp(Opt.m_Wall, 1, 20); // the outline is the first tile of the wall
	for(const SBox &Box : vBoxes)
	{
		MinX = std::min(MinX, Box.m_X0 - Band);
		MinY = std::min(MinY, Box.m_Y0 - Band);
		MaxX = std::max(MaxX, Box.m_X1 + Band);
		MaxY = std::max(MaxY, Box.m_Y1 + Band);
	}
	X0 = MinX;
	Y0 = MinY;
	W = MaxX - MinX + 1;
	H = MaxY - MinY + 1;
	vMask.assign((size_t)W * H, false);
	vStart.assign((size_t)W * H, false);
	vEnd.assign((size_t)W * H, false);
	const size_t Ends = std::min<size_t>(WayIndex / 2, 4);
	const int Apart = 2 * std::max(MaxH, Shaft) + 10;
	// each cell of the box gets the index of its nearest point of the way and how far that is
	std::vector<int> vIndex((size_t)W * H, -1), vDist((size_t)W * H, -1);
	{
		std::vector<int> vQueue;
		for(const SBox &Box : vBoxes)
		{
			if(Box.m_Room)
				continue;
			const int x = (Box.m_X0 + Box.m_X1) / 2 - X0, y = (Box.m_Y0 + Box.m_Y1) / 2 - Y0;
			const size_t c = (size_t)y * W + x;
			if(vIndex[c] >= 0)
				continue;
			vIndex[c] = (int)Box.m_Way;
			vDist[c] = 0;
			vQueue.push_back((int)c);
		}
		for(size_t q = 0; q < vQueue.size(); q++)
		{
			const int c = vQueue[q], cx = c % W, cy = c / W;
			for(int dy = -1; dy <= 1; dy++)
				for(int dx = -1; dx <= 1; dx++)
				{
					const int nx = cx + dx, ny = cy + dy;
					if(nx < 0 || ny < 0 || nx >= W || ny >= H)
						continue;
					const size_t i = (size_t)ny * W + nx;
					if(vIndex[i] >= 0)
						continue;
					vIndex[i] = vIndex[c];
					vDist[i] = vDist[c] + 1;
					vQueue.push_back((int)i);
				}
		}
	}
	// a box only takes cells whose nearest way point is near its own place along the way: where the drawn way comes
	// back close to itself, each part keeps its own tunnel (they don't merge into one big space, rooms don't reach
	// into other parts)
	for(const SBox &Box : vBoxes)
	{
		const int Reach = Box.m_Room ? Apart + std::max(Box.m_X1 - Box.m_X0, Box.m_Y1 - Box.m_Y0) : Apart;
		for(int y = Box.m_Y0; y <= Box.m_Y1; y++)
			for(int x = Box.m_X0; x <= Box.m_X1; x++)
			{
				const size_t c = (size_t)(y - Y0) * W + x - X0;
				if(std::abs(vIndex[c] - (int)Box.m_Way) > Reach)
					continue;
				vMask[c] = true;
				if(Box.m_Way <= Ends)
					vStart[c] = true;
				if(Box.m_Way + Ends >= WayIndex - 1)
					vEnd[c] = true;
			}
	}
	std::vector<bool> vWall((size_t)W * H, false);
	// parts of the way far apart along it never join: where cells nearest to such parts meet, both are wall (else the
	// course could go through where the way comes back near itself or a room reaches another part). Inside corners
	// and rooms the nearest points also differ, but by less than ~2x the distance to the way, so that doesn't count.
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			const size_t c = (size_t)y * W + x;
			if(!vMask[c] || vIndex[c] < 0)
				continue;
			for(int dy = -1; dy <= 1; dy++)
				for(int dx = -1; dx <= 1; dx++)
				{
					const int nx = x + dx, ny = y + dy;
					if(nx < 0 || ny < 0 || nx >= W || ny >= H)
						continue;
					const size_t n = (size_t)ny * W + nx;
					if(!vMask[n] || vIndex[n] < 0)
						continue;
					if(std::abs(vIndex[n] - vIndex[c]) > Apart + 3 * std::max(vDist[n], vDist[c]))
						vWall[c] = true;
				}
		}
	// those walls must never cut the way itself (a drawn way that crosses itself): when the end can't be reached from
	// the start through the tunnel any more, they are dropped (a shortcut is better than a closed way)
	{
		std::vector<bool> vSeen((size_t)W * H, false);
		std::vector<int> vStack;
		for(size_t i = 0; i < vStart.size(); i++)
			if(vStart[i] && vMask[i] && !vWall[i])
			{
				vSeen[i] = true;
				vStack.push_back((int)i);
			}
		bool Reached = false;
		while(!vStack.empty() && !Reached)
		{
			const int c = vStack.back();
			vStack.pop_back();
			Reached = vEnd[c];
			const int cx = c % W, cy = c / W;
			const int aN[4][2] = {{cx + 1, cy}, {cx - 1, cy}, {cx, cy + 1}, {cx, cy - 1}};
			for(const auto &n : aN)
			{
				if(n[0] < 0 || n[1] < 0 || n[0] >= W || n[1] >= H)
					continue;
				const size_t i = (size_t)n[1] * W + n[0];
				if(vSeen[i] || !vMask[i] || vWall[i])
					continue;
				vSeen[i] = true;
				vStack.push_back((int)i);
			}
		}
		if(!Reached)
			std::fill(vWall.begin(), vWall.end(), false);
	}
	// the wall band: cells outside the tunnel near it (Band - 1 tiles beyond the outline)
	if(Band > 1)
	{
		const std::vector<bool> vTunnel = vMask;
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				if(vTunnel[(size_t)y * W + x])
					continue;
				bool Near = false;
				for(int dy = -(Band - 1); dy <= Band - 1 && !Near; dy++)
					for(int dx = -(Band - 1); dx <= Band - 1 && !Near; dx++)
					{
						const int nx = x + dx, ny = y + dy;
						Near = nx >= 0 && ny >= 0 && nx < W && ny < H && vTunnel[(size_t)ny * W + nx];
					}
				if(Near)
				{
					vMask[(size_t)y * W + x] = true;
					vWall[(size_t)y * W + x] = true;
				}
			}
	}
	// closed pockets: cells outside the tunnel that can't reach the box's edge (air nobody can play in) are wall
	{
		std::vector<bool> vOut((size_t)W * H, false);
		std::vector<int> vStack;
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
				if((x == 0 || y == 0 || x == W - 1 || y == H - 1) && !vMask[(size_t)y * W + x])
				{
					vOut[(size_t)y * W + x] = true;
					vStack.push_back(y * W + x);
				}
		while(!vStack.empty())
		{
			const int c = vStack.back();
			vStack.pop_back();
			const int cx = c % W, cy = c / W;
			const int aN[4][2] = {{cx + 1, cy}, {cx - 1, cy}, {cx, cy + 1}, {cx, cy - 1}};
			for(const auto &n : aN)
			{
				if(n[0] < 0 || n[1] < 0 || n[0] >= W || n[1] >= H)
					continue;
				const size_t i = (size_t)n[1] * W + n[0];
				if(vMask[i] || vOut[i])
					continue;
				vOut[i] = true;
				vStack.push_back((int)i);
			}
		}
		for(size_t i = 0; i < vMask.size(); i++)
			if(!vMask[i] && !vOut[i])
			{
				vMask[i] = true;
				vWall[i] = true;
			}
	}
	if(pWall)
		*pWall = vWall;
	// the end caps: the wall straight behind the first point and beyond the last one (across the tunnel, not its corners)
	if(pOpen)
	{
		pOpen->assign((size_t)W * H, false);
		if(vSimple.size() >= 2 && !vBoxes.empty())
			for(int Side = 0; Side < 2; Side++)
			{
				const vec2 p = Side == 0 ? vSimple.front() : vSimple.back();
				const vec2 q = Side == 0 ? vSimple[1] : vSimple[vSimple.size() - 2];
				if(distance(p, q) < 0.5f)
					continue;
				const vec2 Out = normalize(p - q); // pointing out of the tunnel
				// the box at this end (rooms are never at the ends)
				const SBox *pBox = nullptr;
				for(const SBox &Box : vBoxes)
					if(!Box.m_Room && (Side == 0 ? Box.m_Way == 0 : (!pBox || Box.m_Way > pBox->m_Way)))
						pBox = &Box;
				if(!pBox)
					continue;
				const float R = (pBox->m_X1 - pBox->m_X0) / 2.0f;
				for(int y = 0; y < H; y++)
					for(int x = 0; x < W; x++)
					{
						const vec2 c(x + X0 - std::round(p.x), y + Y0 - std::round(p.y));
						const float Along = dot(c, Out), Across = std::abs(c.x * Out.y - c.y * Out.x);
						if(vMask[(size_t)y * W + x] && Along > R - 0.5f && Along <= R + Band && Across <= R - 1.0f)
							(*pOpen)[(size_t)y * W + x] = true;
					}
			}
	}
}

// ---- rules from a map ----

namespace
{
// the value at fraction f of the sorted values (0 = smallest)
int Percentile(std::vector<int> v, float f)
{
	if(v.empty())
		return 0;
	std::sort(v.begin(), v.end());
	return v[std::clamp((int)(f * (v.size() - 1) + 0.5f), 0, (int)v.size() - 1)];
}
} // namespace

bool MeasureMapRules(const std::vector<int> &vGame, int W, int H, SRaceOptions &Opt, std::string *pReport)
{
	if(W < 8 || H < 8 || vGame.size() != (size_t)W * H)
		return false;
	const auto &&At = [&](int x, int y) { return vGame[(size_t)y * W + x]; };
	const auto &&Solid = [&](int x, int y) { return x < 0 || y < 0 || x >= W || y >= H || At(x, y) == TILE_SOLID || At(x, y) == TILE_NOHOOK; };
	const auto &&Freeze = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H && (At(x, y) == TILE_FREEZE || At(x, y) == TILE_DFREEZE); };
	const auto &&Inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H; };

	// free runs between two walls: up-down (tunnel heights, room heights) and left-right (shaft widths, room widths);
	// runs that reach the map's border are open space around the map, not counted
	std::vector<int> vHeights, vWidths;
	std::vector<int> vRunV((size_t)W * H, 0), vRunH((size_t)W * H, 0); // each free cell's bounded run length (0 = open)
	for(int x = 0; x < W; x++)
		for(int y = 0; y < H;)
		{
			if(Solid(x, y))
			{
				y++;
				continue;
			}
			int End = y;
			while(End < H && !Solid(x, End))
				End++;
			const int Len = End - y;
			if(y > 0 && End < H)
			{
				if(Len >= 3 && Len <= 40)
					vHeights.push_back(Len);
				for(int k = y; k < End; k++)
					vRunV[(size_t)k * W + x] = Len;
			}
			y = End;
		}
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W;)
		{
			if(Solid(x, y))
			{
				x++;
				continue;
			}
			int End = x;
			while(End < W && !Solid(End, y))
				End++;
			const int Len = End - x;
			if(x > 0 && End < W)
			{
				if(Len >= 3 && Len <= 40)
					vWidths.push_back(Len);
				for(int k = x; k < End; k++)
					vRunH[(size_t)y * W + k] = Len;
			}
			x = End;
		}

	// floors: flat pieces between steps (how often the floor steps) and 1-tile pieces between 1-tile steps (45 degree stairs)
	std::vector<int> vFlat;
	int Stairs = 0, Pieces = 0;
	const auto &&FloorCell = [&](int x, int y) { return Inside(x, y) && !Solid(x, y) && Solid(x, y + 1) && y + 1 < H && vRunV[(size_t)y * W + x] > 0; };
	for(int y = 0; y < H - 1; y++)
		for(int x = 0; x < W;)
		{
			if(!FloorCell(x, y))
			{
				x++;
				continue;
			}
			int End = x;
			while(End < W && FloorCell(End, y))
				End++;
			const auto &&StepAt = [&](int sx, int &Size) {
				for(int d = 1; d <= 4; d++)
					for(int s : {-1, 1})
						if(FloorCell(sx, y + s * d))
						{
							Size = d;
							return true;
						}
				return false;
			};
			int SizeL = 0, SizeR = 0;
			const bool L = StepAt(x - 1, SizeL), R = StepAt(End, SizeR);
			if(L || R)
			{
				Pieces++;
				if(End - x == 1 && L && R && SizeL == 1 && SizeR == 1)
					Stairs++;
				else if(End - x >= 2)
					vFlat.push_back(End - x);
			}
			x = End;
		}

	// walls and what is on them
	int FreeSurface = 0, FreezeSurface = 0, WallSurface = 0, UnhookSurface = 0, FloorSurface = 0, DeathFloor = 0, Grenades = 0;
	std::vector<int> vThick;
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			const int Index = At(x, y);
			if(Index == ENTITY_OFFSET + ENTITY_WEAPON_GRENADE)
				Grenades++;
			const bool S = Solid(x, y);
			bool NextFree = false, NextSolid = false;
			for(const auto &d : {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)})
			{
				if(!Inside(x + d.x, y + d.y))
					continue;
				(Solid(x + d.x, y + d.y) ? NextSolid : NextFree) = true;
			}
			if(S && NextFree)
			{
				WallSurface++;
				UnhookSurface += Index == TILE_NOHOOK;
			}
			if(!S && NextSolid && (vRunV[(size_t)y * W + x] > 0 || vRunH[(size_t)y * W + x] > 0))
			{
				FreeSurface++;
				if(Freeze(x, y))
				{
					FreezeSurface++;
					// thickness: freeze cells going away from the wall
					for(const auto &d : {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)})
						if(Inside(x - d.x, y - d.y) && Solid(x - d.x, y - d.y))
						{
							int t = 0;
							while(t < 8 && Freeze(x + d.x * t, y + d.y * t))
								t++;
							vThick.push_back(t);
							break;
						}
				}
				if(Solid(x, y + 1))
				{
					FloorSurface++;
					DeathFloor += Index == TILE_DEATH;
				}
			}
		}
	if(FreeSurface < 40 || vHeights.size() + vWidths.size() < 20)
		return false;

	// rooms: free cells with a lot of room both ways; platforms: small solid pieces floating in free space
	std::vector<int> vRoomW, vRoomH;
	int RoomCells = 0, Enclosed = 0;
	for(int i = 0; i < W * H; i++)
	{
		if(vRunV[i] == 0 || vRunH[i] == 0)
			continue;
		Enclosed++;
		if(vRunV[i] >= 12 && vRunH[i] >= 16)
		{
			RoomCells++;
			if(i % 7 == 0)
			{
				vRoomW.push_back(vRunH[i]);
				vRoomH.push_back(vRunV[i]);
			}
		}
	}
	int Platforms = 0;
	{
		std::vector<bool> vSeen((size_t)W * H, false);
		std::vector<int> vStack;
		for(int i = 0; i < W * H; i++)
		{
			if(vSeen[i] || !Solid(i % W, i / W))
				continue;
			int Size = 0, X0 = W, Y0 = H, X1 = 0, Y1 = 0;
			bool Edge = false;
			vSeen[i] = true;
			vStack.push_back(i);
			while(!vStack.empty() && Size <= 400)
			{
				const int c = vStack.back();
				vStack.pop_back();
				const int cx = c % W, cy = c / W;
				Size++;
				X0 = std::min(X0, cx);
				X1 = std::max(X1, cx);
				Y0 = std::min(Y0, cy);
				Y1 = std::max(Y1, cy);
				Edge |= cx == 0 || cy == 0 || cx == W - 1 || cy == H - 1;
				for(const auto &d : {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)})
				{
					const int nx = cx + d.x, ny = cy + d.y;
					if(!Inside(nx, ny) || vSeen[(size_t)ny * W + nx] || !Solid(nx, ny))
						continue;
					vSeen[(size_t)ny * W + nx] = true;
					vStack.push_back(ny * W + nx);
				}
			}
			vStack.clear();
			if(!Edge && Size >= 4 && Size <= 300 && X1 - X0 < 30 && Y1 - Y0 < 10)
				Platforms++;
		}
	}

	// into the options
	const float FreezeShare = FreezeSurface / (float)std::max(1, FreeSurface);
	const float UnhookShare = UnhookSurface / (float)std::max(1, WallSurface);
	const float DeathShare = DeathFloor / (float)std::max(1, FloorSurface);
	const float RoomShare = RoomCells / (float)std::max(1, Enclosed);
	if(!vHeights.empty())
	{
		Opt.m_MinHeight = std::clamp(Percentile(vHeights, 0.25f), 4, 40);
		Opt.m_MaxHeight = std::clamp(Percentile(vHeights, 0.75f), Opt.m_MinHeight, 40);
	}
	if(!vWidths.empty())
	{
		Opt.m_MinShaft = std::clamp(Percentile(vWidths, 0.25f), 4, 40);
		Opt.m_MaxShaft = std::clamp(Percentile(vWidths, 0.75f), Opt.m_MinShaft, 40);
	}
	if(vFlat.size() >= 4)
	{
		Opt.m_StepMin = std::clamp(Percentile(vFlat, 0.25f), 3, 200);
		Opt.m_StepMax = std::clamp(Percentile(vFlat, 0.75f), Opt.m_StepMin, 200);
	}
	Opt.m_Diagonals = Pieces > 0 && Stairs / (float)Pieces > 0.12f;
	Opt.m_Rooms = std::clamp((int)std::round(RoomShare * 120.0f), 0, 100); // open maps have about half their space in rooms
	if(vRoomW.size() >= 4)
	{
		Opt.m_MinRoomW = std::clamp(Percentile(vRoomW, 0.25f), 8, 200);
		Opt.m_MaxRoomW = std::clamp(Percentile(vRoomW, 0.75f), Opt.m_MinRoomW, 200);
		Opt.m_MinRoomH = std::clamp(Percentile(vRoomH, 0.25f), 8, 200);
		Opt.m_MaxRoomH = std::clamp(Percentile(vRoomH, 0.75f), Opt.m_MinRoomH, 200);
	}
	Opt.m_Platforms = RoomCells > 0 ? std::clamp((int)std::round(Platforms * 400.0f / RoomCells * 25.0f), 0, 100) : 0;
	Opt.m_Freeze = std::clamp((int)std::round(FreezeShare * 110.0f), 0, 100);
	if(!vThick.empty())
	{
		Opt.m_FreezeMin = std::clamp(Percentile(vThick, 0.25f), 1, 6);
		Opt.m_FreezeMax = std::clamp(Percentile(vThick, 0.75f), Opt.m_FreezeMin, 6);
	}
	Opt.m_Unhook = std::clamp((int)std::round(UnhookShare * 150.0f), 0, 100);
	Opt.m_Death = std::clamp((int)std::round(DeathShare * 300.0f), 0, 100);
	if(!Opt.m_Gores)
	{
		if(Grenades > 0 && Opt.m_GrenadeUse == 0)
			Opt.m_GrenadeUse = 5;
		if(Grenades > 0 && Opt.m_GrenadeAt < 0)
			Opt.m_GrenadeAt = 0;
	}

	if(pReport)
	{
		char aThick[32] = "";
		if(FreezeSurface > 0)
			str_format(aThick, sizeof(aThick), " (%d-%d thick)", Opt.m_FreezeMin, Opt.m_FreezeMax);
		char aBuf[1024];
		str_format(aBuf, sizeof(aBuf),
			"heights %d-%d, shafts %d-%d, floor steps every %d-%d, 45 degree slopes %s (%d of %d floor pieces), rooms %d%% (%d-%dx%d-%d), platforms %d (%d%%), "
			"freeze %d%% of the walls%s, unhook %d%% of the walls, death %d%% of the floors, grenade pickups %d",
			Opt.m_MinHeight, Opt.m_MaxHeight, Opt.m_MinShaft, Opt.m_MaxShaft, Opt.m_StepMin, Opt.m_StepMax, Opt.m_Diagonals ? "on" : "off", Stairs, Pieces,
			Opt.m_Rooms, Opt.m_MinRoomW, Opt.m_MaxRoomW, Opt.m_MinRoomH, Opt.m_MaxRoomH, Platforms, Opt.m_Platforms,
			(int)std::round(FreezeShare * 100.0f), aThick, (int)std::round(UnhookShare * 100.0f), (int)std::round(DeathShare * 100.0f), Grenades);
		*pReport = aBuf;
	}
	return true;
}
