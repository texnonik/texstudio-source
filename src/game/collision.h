/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_COLLISION_H
#define GAME_COLLISION_H

#include <base/vmath.h>

#include <engine/shared/protocol.h>

#include <map>
#include <vector>

class CTile;
class CLayers;
class CTeleTile;
class CSpeedupTile;
class CSwitchTile;
class CTuneTile;
class CDoorTile;

enum
{
	CANTMOVE_LEFT = 1 << 0,
	CANTMOVE_RIGHT = 1 << 1,
	CANTMOVE_UP = 1 << 2,
	CANTMOVE_DOWN = 1 << 3,
};

vec2 ClampVel(int MoveRestriction, vec2 Vel);

typedef bool (*CALLBACK_SWITCHACTIVE)(int Number, void *pUser);
struct CAntibotMapData;

class CCollision
{
public:
	CCollision();
	~CCollision();
	CCollision(const CCollision &) = delete;
	CCollision &operator=(const CCollision &) = delete;
	// TexStudio: staged map swap (prebuilt collision flips into the live member, address stays stable)
	CCollision(CCollision &&Other) noexcept;
	CCollision &operator=(CCollision &&Other) noexcept;
	void SetLayers(CLayers *pLayers) { m_pLayers = pLayers; }
	// TexStudio: staged map swap. Swap exchanges everything (old collision can be destroyed
	// later, off the swap frame); RefreshPointers re-points a prebuilt collision at the live
	// map buffers after an in-place adopt, keeping its door/tele/switch/moving-quad indices.
	void Swap(CCollision &Other) noexcept;
	void RefreshPointers(CLayers *pLayers);

	void Init(CLayers *pLayers);
	// TexStudio: game (+ front) tiles from memory, without a map (race generator simulation); the arrays stay owned by the caller
	void InitTiles(int Width, int Height, CTile *pGame, CTile *pFront);
	void Unload();
	void FillAntibot(CAntibotMapData *pMapData) const;

	bool CheckPoint(float x, float y) const { return IsSolid(round_to_int(x), round_to_int(y)); }
	bool CheckPoint(vec2 Pos) const { return CheckPoint(Pos.x, Pos.y); }
	int GetCollisionAt(float x, float y) const { return GetTile(round_to_int(x), round_to_int(y)); }
	int GetWidth() const { return m_Width; }
	int GetHeight() const { return m_Height; }
	int IntersectLine(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const;
	int IntersectLineTeleWeapon(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision, int *pTeleNr = nullptr) const;
	int IntersectLineTeleHook(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision, int *pTeleNr = nullptr) const;
	void MovePoint(vec2 *pInoutPos, vec2 *pInoutVel, float Elasticity, int *pBounces) const;
	void MoveBox(vec2 *pInoutPos, vec2 *pInoutVel, vec2 Size, vec2 Elasticity, bool *pGrounded = nullptr) const;
	bool TestBox(vec2 Pos, vec2 Size) const;
	bool IsOnGround(vec2 Pos, float Size) const;

	// DDRace
	void SetCollisionAt(float x, float y, int Index);
	void SetDoorCollisionAt(float x, float y, unsigned char Type, unsigned char Flags, int Number);
	void GetDoorTile(int Index, CDoorTile *pDoorTile) const;
	int GetFrontCollisionAt(float x, float y) const { return GetFrontTile(round_to_int(x), round_to_int(y)); }
	int IntersectNoLaser(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const;
	int IntersectNoLaserNoWalls(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const;
	int IntersectAir(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const;
	int GetIndex(int x, int y) const;
	int GetIndex(vec2 PrevPos, vec2 Pos) const;
	int GetFrontIndex(int x, int y) const;

	int GetMoveRestrictions(CALLBACK_SWITCHACTIVE pfnSwitchActive, void *pUser, vec2 Pos, float Distance = 18.0f, int OverrideCenterTileIndex = -1) const;
	int GetMoveRestrictions(vec2 Pos, float Distance = 18.0f) const
	{
		return GetMoveRestrictions(nullptr, nullptr, Pos, Distance);
	}

	int GetTile(int x, int y) const;
	int GetFrontTile(int x, int y) const;
	int Entity(int x, int y, int Layer, int SwitchLayer = 0) const;
	int GetPureMapIndex(float x, float y) const;
	int GetPureMapIndex(vec2 Pos) const { return GetPureMapIndex(Pos.x, Pos.y); }
	std::vector<int> GetMapIndices(vec2 PrevPos, vec2 Pos, unsigned MaxIndices = 0) const;
	int GetMapIndex(vec2 Pos) const;
	bool TileExists(int Index) const;
	bool TileExistsNext(int Index) const;
	vec2 GetPos(int Index) const;
	int GetTileIndex(int Index) const;
	int GetFrontTileIndex(int Index) const;
	int GetTileFlags(int Index) const;
	int GetFrontTileFlags(int Index) const;
	int IsTeleport(int Index) const;
	int IsEvilTeleport(int Index) const;
	bool IsCheckTeleport(int Index) const;
	bool IsCheckEvilTeleport(int Index) const;
	int IsTeleportWeapon(int Index) const;
	int IsTeleportHook(int Index) const;
	int IsTeleCheckpoint(int Index) const;
	bool IsSpeedup(int Index) const;
	int IsTune(int Index) const;
	void GetSpeedup(int Index, vec2 *pDir, int *pForce, int *pMaxSpeed, int *pType) const;
	// SwitchLayer 0 is the normal switch layer, 1 is the second switch layer (numbers 256-510)
	int GetSwitchType(int Index, int SwitchLayer = 0) const;
	int GetSwitchNumber(int Index, int SwitchLayer = 0) const;
	int GetSwitchDelay(int Index, int SwitchLayer = 0) const;

	int IsSolid(int x, int y) const;
	bool IsThrough(int x, int y, int OffsetX, int OffsetY, vec2 Pos0, vec2 Pos1) const;
	bool IsHookBlocker(int x, int y, vec2 Pos0, vec2 Pos1) const;
	int IsWallJump(int Index) const;
	int IsNoLaser(int x, int y) const;
	int IsFrontNoLaser(int x, int y) const;

	int IsTimeCheckpoint(int Index) const;
	int IsFrontTimeCheckpoint(int Index) const;

	int MoverSpeed(int x, int y, vec2 *pSpeed) const;
	bool HasHookTeleIns() const;

	// Moving quads (KoG style): quad layers named QFr, QHook, QUnhook or QDeath.
	// Their envelopes are evaluated at the map time (ticks since RoundStartTick),
	// solid/death quads act through GetTile(), freeze quads through GetQuadFreezeAt().
	void SetQuadTime(int64_t TimeMillis);
	bool HasMovingQuads() const { return !m_vMovingQuads.empty(); }
	bool GetQuadFreezeAt(vec2 Pos) const;
	int GetQuadTileAt(int x, int y) const;

	const CLayers *Layers() const { return m_pLayers; }
	const CTile *GameLayer() const { return m_pTiles; }
	const CTeleTile *TeleLayer() const { return m_pTele; }
	const CTeleTile *Tele2Layer() const { return m_pTele2; }
	const CSpeedupTile *SpeedupLayer() const { return m_pSpeedup; }
	const CTile *FrontLayer() const { return m_pFront; }
	const CSwitchTile *SwitchLayer() const { return m_pSwitch; }
	const CSwitchTile *Switch2Layer() const { return m_pSwitch2; }
	const CTuneTile *TuneLayer() const { return m_pTune; }

	int m_HighestSwitchNumber;

	/**
	 * Index all teleporter types (in, out and checkpoints)
	 * as one consecutive list.
	 *
	 * @param Number is the teleporter number (one less than what is shown in game)
	 * @param Offset picks the n'th occurrence of that teleporter in the map
	 *
	 * @return The coordinates of the teleporter in the map
	 *         or (-1, -1) if not found
	 */
	vec2 TeleAllGet(int Number, size_t Offset);

	/**
	 * @param Number is the teleporter number (one less than what is shown in game)
	 * @return The amount of occurrences of that teleporter across all types (in, out, checkpoint)
	 */
	size_t TeleAllSize(int Number);

	const std::vector<vec2> &TeleIns(int Number) { return m_TeleIns[Number]; }
	const std::vector<vec2> &TeleOuts(int Number) { return m_TeleOuts[Number]; }
	const std::vector<vec2> &TeleCheckOuts(int Number) { return m_TeleCheckOuts[Number]; }
	const std::vector<vec2> &TeleOthers(int Number) { return m_TeleOthers[Number]; }

private:
	CLayers *m_pLayers;

	int m_Width;
	int m_Height;

	CTile *m_pTiles;
	CTeleTile *m_pTele;
	CTeleTile *m_pTele2;
	void InitTeleTiles(const CTeleTile *pTele, int NumberOffset);
	// number of the tele tile of this type at Index, the second tele layer gives numbers 256-510
	int TeleNumber(int Index, int Type) const;
	bool HasTeleType(int Index, int Type) const;
	CSpeedupTile *m_pSpeedup;
	CTile *m_pFront;
	CSwitchTile *m_pSwitch;
	CSwitchTile *m_pSwitch2;
	CTuneTile *m_pTune;
	void InitSwitchTiles(CSwitchTile *pSwitch, int NumberOffset);
	CDoorTile *m_pDoor;

	// TILE_TELEIN
	std::map<int, std::vector<vec2>> m_TeleIns;
	// TILE_TELEOUT
	std::map<int, std::vector<vec2>> m_TeleOuts;
	// TILE_TELECHECKOUT
	std::map<int, std::vector<vec2>> m_TeleCheckOuts;
	// TILE_TELEINEVIL, TILE_TELECHECK, TILE_TELECHECKIN, TILE_TELECHECKINEVIL, TILE_TELEINHOOK
	std::map<int, std::vector<vec2>> m_TeleOthers;
	bool m_HasHookTeleIns;

	struct CMovingQuad
	{
		int m_Type; // TILE_FREEZE, TILE_SOLID, TILE_NOHOOK or TILE_DEATH
		vec2 m_aPoints[4]; // pixels, in outline order: top-left, top-right, bottom-right, bottom-left
		vec2 m_Pivot;
		int m_PosEnv;
		int m_PosEnvOffset;
		int m_ColorEnv;
		int m_ColorEnvOffset;
		// position at the current quad time
		vec2 m_aWorld[4];
		vec2 m_Min;
		vec2 m_Max;
		bool m_Active;
	};
	struct CQuadEnvelope
	{
		int m_Channels;
		int m_StartPoint;
		int m_NumPoints;
	};
	std::vector<CMovingQuad> m_vMovingQuads;
	std::vector<CQuadEnvelope> m_vQuadEnvelopes;
	const unsigned char *m_pQuadEnvPoints;
	int m_QuadEnvPointStride;
	int m_QuadEnvPointsMax;
	int64_t m_QuadTimeMillis;
	void InitMovingQuads();
	void EvalQuadEnvelope(int Env, int64_t TimeMillis, float *pResult, int Channels) const;
	static bool InsideQuad(const CMovingQuad &Quad, vec2 Pos);
};

void ThroughOffset(vec2 Pos0, vec2 Pos1, int *pOffsetX, int *pOffsetY);
#endif
