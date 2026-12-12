/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include <antibot/antibot_data.h>

#include <base/dbg.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/vmath.h>

#include <engine/map.h>
#include <engine/shared/config.h>

#include <game/collision.h>
#include <game/gamecore.h>
#include <game/layers.h>
#include <game/mapitems.h>

#include <cmath>

vec2 ClampVel(int MoveRestriction, vec2 Vel)
{
	if(Vel.x > 0 && (MoveRestriction & CANTMOVE_RIGHT))
	{
		Vel.x = 0;
	}
	if(Vel.x < 0 && (MoveRestriction & CANTMOVE_LEFT))
	{
		Vel.x = 0;
	}
	if(Vel.y > 0 && (MoveRestriction & CANTMOVE_DOWN))
	{
		Vel.y = 0;
	}
	if(Vel.y < 0 && (MoveRestriction & CANTMOVE_UP))
	{
		Vel.y = 0;
	}
	return Vel;
}

CCollision::CCollision()
{
	m_pDoor = nullptr;
	Unload();
}

CCollision::~CCollision()
{
	Unload();
}

CCollision::CCollision(CCollision &&Other) noexcept :
	CCollision()
{
	Swap(Other);
}

CCollision &CCollision::operator=(CCollision &&Other) noexcept
{
	if(this != &Other)
	{
		Unload();
		m_pLayers = Other.m_pLayers;
		m_Width = Other.m_Width;
		m_Height = Other.m_Height;
		m_pTiles = Other.m_pTiles;
		m_pTele = Other.m_pTele;
		m_pTele2 = Other.m_pTele2;
		m_pSpeedup = Other.m_pSpeedup;
		m_pFront = Other.m_pFront;
		m_pSwitch = Other.m_pSwitch;
		m_pSwitch2 = Other.m_pSwitch2;
		m_pTune = Other.m_pTune;
		m_pDoor = Other.m_pDoor;
		Other.m_pDoor = nullptr;
		m_TeleIns = std::move(Other.m_TeleIns);
		m_TeleOuts = std::move(Other.m_TeleOuts);
		m_TeleCheckOuts = std::move(Other.m_TeleCheckOuts);
		m_TeleOthers = std::move(Other.m_TeleOthers);
		m_HasHookTeleIns = Other.m_HasHookTeleIns;
		m_HighestSwitchNumber = Other.m_HighestSwitchNumber;
		m_vMovingQuads = std::move(Other.m_vMovingQuads);
		m_vQuadEnvelopes = std::move(Other.m_vQuadEnvelopes);
		m_pQuadEnvPoints = Other.m_pQuadEnvPoints;
		m_QuadEnvPointStride = Other.m_QuadEnvPointStride;
		m_QuadEnvPointsMax = Other.m_QuadEnvPointsMax;
		m_QuadTimeMillis = Other.m_QuadTimeMillis;
		Other.Unload();
	}
	return *this;
}

void CCollision::Swap(CCollision &Other) noexcept
{
	if(this == &Other)
		return;
	std::swap(m_pLayers, Other.m_pLayers);
	std::swap(m_Width, Other.m_Width);
	std::swap(m_Height, Other.m_Height);
	std::swap(m_pTiles, Other.m_pTiles);
	std::swap(m_pTele, Other.m_pTele);
	std::swap(m_pTele2, Other.m_pTele2);
	std::swap(m_pSpeedup, Other.m_pSpeedup);
	std::swap(m_pFront, Other.m_pFront);
	std::swap(m_pSwitch, Other.m_pSwitch);
	std::swap(m_pSwitch2, Other.m_pSwitch2);
	std::swap(m_pTune, Other.m_pTune);
	std::swap(m_pDoor, Other.m_pDoor);
	std::swap(m_TeleIns, Other.m_TeleIns);
	std::swap(m_TeleOuts, Other.m_TeleOuts);
	std::swap(m_TeleCheckOuts, Other.m_TeleCheckOuts);
	std::swap(m_TeleOthers, Other.m_TeleOthers);
	std::swap(m_HasHookTeleIns, Other.m_HasHookTeleIns);
	std::swap(m_HighestSwitchNumber, Other.m_HighestSwitchNumber);
	std::swap(m_vMovingQuads, Other.m_vMovingQuads);
	std::swap(m_vQuadEnvelopes, Other.m_vQuadEnvelopes);
	std::swap(m_pQuadEnvPoints, Other.m_pQuadEnvPoints);
	std::swap(m_QuadEnvPointStride, Other.m_QuadEnvPointStride);
	std::swap(m_QuadEnvPointsMax, Other.m_QuadEnvPointsMax);
	std::swap(m_QuadTimeMillis, Other.m_QuadTimeMillis);
}

void CCollision::RefreshPointers(CLayers *pLayers)
{
	m_pLayers = pLayers;
	if(pLayers == nullptr || pLayers->GameLayer() == nullptr)
		return;
	m_Width = pLayers->GameLayer()->m_Width;
	m_Height = pLayers->GameLayer()->m_Height;
	IMap *pMap = pLayers->Map();
	m_pTiles = static_cast<CTile *>(pMap->GetData(pLayers->GameLayer()->m_Data));
	m_pTele = pLayers->TeleLayer() ? static_cast<CTeleTile *>(pMap->GetData(pLayers->TeleLayer()->m_Tele)) : nullptr;
	m_pTele2 = pLayers->Tele2Layer() ? static_cast<CTeleTile *>(pMap->GetData(pLayers->Tele2Layer()->m_Tele)) : nullptr;
	m_pSpeedup = pLayers->SpeedupLayer() ? static_cast<CSpeedupTile *>(pMap->GetData(pLayers->SpeedupLayer()->m_Speedup)) : nullptr;
	m_pSwitch = pLayers->SwitchLayer() ? static_cast<CSwitchTile *>(pMap->GetData(pLayers->SwitchLayer()->m_Switch)) : nullptr;
	m_pSwitch2 = pLayers->Switch2Layer() ? static_cast<CSwitchTile *>(pMap->GetData(pLayers->Switch2Layer()->m_Switch)) : nullptr;
	m_pTune = pLayers->TuneLayer() ? static_cast<CTuneTile *>(pMap->GetData(pLayers->TuneLayer()->m_Tune)) : nullptr;
	m_pFront = pLayers->FrontLayer() ? static_cast<CTile *>(pMap->GetData(pLayers->FrontLayer()->m_Front)) : nullptr;
	if(!m_vMovingQuads.empty())
	{
		int PointStart, PointNum;
		pMap->GetType(MAPITEMTYPE_ENVPOINTS, &PointStart, &PointNum);
		if(PointNum > 0)
		{
			m_pQuadEnvPoints = static_cast<const unsigned char *>(pMap->GetItem(PointStart));
			m_QuadEnvPointsMax = m_QuadEnvPointStride > 0 ? pMap->GetItemSize(PointStart) / m_QuadEnvPointStride : 0;
		}
		else
		{
			m_pQuadEnvPoints = nullptr;
			m_QuadEnvPointsMax = 0;
		}
		m_QuadTimeMillis = -1; // force re-evaluation at the next SetQuadTime
	}
}

void CCollision::Init(class CLayers *pLayers)
{
	Unload();

	m_pLayers = pLayers;
	m_Width = m_pLayers->GameLayer()->m_Width;
	m_Height = m_pLayers->GameLayer()->m_Height;
	m_pTiles = static_cast<CTile *>(m_pLayers->Map()->GetData(m_pLayers->GameLayer()->m_Data));
	m_HasHookTeleIns = false;

	if(m_pLayers->TeleLayer())
	{
		m_pTele = static_cast<CTeleTile *>(m_pLayers->Map()->GetData(m_pLayers->TeleLayer()->m_Tele));
	}

	if(m_pLayers->Tele2Layer())
	{
		m_pTele2 = static_cast<CTeleTile *>(m_pLayers->Map()->GetData(m_pLayers->Tele2Layer()->m_Tele));
	}

	if(m_pLayers->SpeedupLayer())
	{
		m_pSpeedup = static_cast<CSpeedupTile *>(m_pLayers->Map()->GetData(m_pLayers->SpeedupLayer()->m_Speedup));
	}

	if(m_pLayers->SwitchLayer())
	{
		m_pSwitch = static_cast<CSwitchTile *>(m_pLayers->Map()->GetData(m_pLayers->SwitchLayer()->m_Switch));
	}

	if(m_pLayers->Switch2Layer())
	{
		m_pSwitch2 = static_cast<CSwitchTile *>(m_pLayers->Map()->GetData(m_pLayers->Switch2Layer()->m_Switch));
	}

	if(m_pSwitch || m_pSwitch2)
	{
		m_pDoor = new CDoorTile[m_Width * m_Height];
		mem_zero(m_pDoor, (size_t)m_Width * m_Height * sizeof(CDoorTile));
	}

	if(m_pLayers->TuneLayer())
	{
		m_pTune = static_cast<CTuneTile *>(m_pLayers->Map()->GetData(m_pLayers->TuneLayer()->m_Tune));
	}

	if(m_pLayers->FrontLayer())
	{
		m_pFront = static_cast<CTile *>(m_pLayers->Map()->GetData(m_pLayers->FrontLayer()->m_Front));
	}

	if(m_pSwitch)
	{
		InitSwitchTiles(m_pSwitch, 0);
	}

	if(m_pSwitch2)
	{
		InitSwitchTiles(m_pSwitch2, SWITCH2_NUMBER_OFFSET);
	}

	if(m_pTele)
	{
		InitTeleTiles(m_pTele, 0);
	}

	if(m_pTele2)
	{
		InitTeleTiles(m_pTele2, TELE2_NUMBER_OFFSET);
	}

	InitMovingQuads();
}

void CCollision::InitTiles(int Width, int Height, CTile *pGame, CTile *pFront)
{
	Unload();
	m_Width = Width;
	m_Height = Height;
	m_pTiles = pGame;
	m_pFront = pFront;
	m_HasHookTeleIns = false;
}

static int MovingQuadType(const char *pLayerName)
{
	if(str_startswith_nocase(pLayerName, "QUnhook"))
		return TILE_NOHOOK;
	if(str_startswith_nocase(pLayerName, "QHook"))
		return TILE_SOLID;
	if(str_startswith_nocase(pLayerName, "QDeath"))
		return TILE_DEATH;
	if(str_startswith_nocase(pLayerName, "QFr"))
		return TILE_FREEZE;
	return TILE_AIR;
}

void CCollision::InitMovingQuads()
{
	IMap *pMap = m_pLayers->Map();
	for(int g = 0; g < m_pLayers->NumGroups(); g++)
	{
		const CMapItemGroup *pGroup = m_pLayers->GetGroup(g);
		const vec2 GroupOffset = pGroup->m_Version >= 2 ? vec2(pGroup->m_OffsetX, pGroup->m_OffsetY) : vec2(0, 0);
		for(int l = 0; l < pGroup->m_NumLayers; l++)
		{
			const CMapItemLayer *pLayer = m_pLayers->GetLayer(pGroup->m_StartLayer + l);
			if(pLayer->m_Type != LAYERTYPE_QUADS)
				continue;
			const CMapItemLayerQuads *pQuadsLayer = reinterpret_cast<const CMapItemLayerQuads *>(pLayer);
			char aName[12] = "";
			if(pQuadsLayer->m_Version >= 2)
				IntsToStr(pQuadsLayer->m_aName, std::size(pQuadsLayer->m_aName), aName, sizeof(aName));
			const int Type = MovingQuadType(aName);
			if(Type == TILE_AIR || pQuadsLayer->m_NumQuads <= 0)
				continue;
			const CQuad *pQuads = static_cast<const CQuad *>(pMap->GetDataSwapped(pQuadsLayer->m_Data));
			if(!pQuads)
				continue;
			for(int q = 0; q < pQuadsLayer->m_NumQuads; q++)
			{
				const CQuad &Quad = pQuads[q];
				CMovingQuad Moving;
				Moving.m_Type = Type;
				// map order is TL, TR, BL, BR; keep the outline in order for the inside test
				const int aOrder[4] = {0, 1, 3, 2};
				for(int p = 0; p < 4; p++)
					Moving.m_aPoints[p] = vec2(fx2f(Quad.m_aPoints[aOrder[p]].x), fx2f(Quad.m_aPoints[aOrder[p]].y)) + GroupOffset;
				Moving.m_Pivot = vec2(fx2f(Quad.m_aPoints[4].x), fx2f(Quad.m_aPoints[4].y)) + GroupOffset;
				Moving.m_PosEnv = Quad.m_PosEnv;
				Moving.m_PosEnvOffset = Quad.m_PosEnvOffset;
				Moving.m_ColorEnv = Quad.m_ColorEnv;
				Moving.m_ColorEnvOffset = Quad.m_ColorEnvOffset;
				m_vMovingQuads.push_back(Moving);
			}
		}
	}
	if(m_vMovingQuads.empty())
		return;

	// envelopes, read like the client does (CMapBasedEnvelopePointAccess)
	int EnvStart, EnvNum;
	pMap->GetType(MAPITEMTYPE_ENVELOPE, &EnvStart, &EnvNum);
	bool UpstreamBezier = false;
	for(int e = 0; e < EnvNum; e++)
	{
		const CMapItemEnvelope *pEnv = static_cast<const CMapItemEnvelope *>(pMap->GetItem(EnvStart + e));
		m_vQuadEnvelopes.push_back({pEnv->m_Channels, pEnv->m_StartPoint, pEnv->m_NumPoints});
		if(pEnv->m_Version >= CMapItemEnvelope::VERSION_TEEWORLDS_BEZIER)
			UpstreamBezier = true;
	}
	int PointStart, PointNum;
	pMap->GetType(MAPITEMTYPE_ENVPOINTS, &PointStart, &PointNum);
	if(PointNum > 0)
	{
		m_QuadEnvPointStride = UpstreamBezier ? sizeof(CEnvPointBezier_upstream) : sizeof(CEnvPoint);
		m_pQuadEnvPoints = static_cast<const unsigned char *>(pMap->GetItem(PointStart));
		m_QuadEnvPointsMax = pMap->GetItemSize(PointStart) / m_QuadEnvPointStride;
	}
	SetQuadTime(0);
}

void CCollision::EvalQuadEnvelope(int Env, int64_t TimeMillis, float *pResult, int Channels) const
{
	for(int c = 0; c < Channels; c++)
		pResult[c] = 0.0f;
	if(Env < 0 || Env >= (int)m_vQuadEnvelopes.size() || !m_pQuadEnvPoints)
		return;
	const CQuadEnvelope &Envelope = m_vQuadEnvelopes[Env];
	const int Start = std::clamp(Envelope.m_StartPoint, 0, m_QuadEnvPointsMax);
	const int Num = std::clamp(Envelope.m_NumPoints, 0, m_QuadEnvPointsMax - Start);
	if(Num == 0)
		return;
	auto Point = [&](int i) { return reinterpret_cast<const CEnvPoint *>(m_pQuadEnvPoints + (size_t)(Start + i) * m_QuadEnvPointStride); };
	Channels = std::min(Channels, (int)CEnvPoint::MAX_CHANNELS);

	// same as CRenderMap::RenderEvalEnvelope (bezier curves are treated as linear)
	const CEnvPoint *pLast = Point(Num - 1);
	if(Num == 1)
	{
		for(int c = 0; c < Channels; c++)
			pResult[c] = fx2f(pLast->m_aValues[c]);
		return;
	}
	const int64_t MaxTime = pLast->m_Time.GetInternal();
	TimeMillis = MaxTime > 0 ? ((TimeMillis % MaxTime) + MaxTime) % MaxTime : 0;
	for(int i = 0; i < Num - 1; i++)
	{
		const CEnvPoint *pCur = Point(i);
		const CEnvPoint *pNext = Point(i + 1);
		if(TimeMillis < pCur->m_Time.GetInternal() || TimeMillis >= pNext->m_Time.GetInternal())
			continue;
		const int Delta = pNext->m_Time.GetInternal() - pCur->m_Time.GetInternal();
		float a = Delta > 0 ? (float)(TimeMillis - pCur->m_Time.GetInternal()) / Delta : 0.0f;
		switch(pCur->m_Curvetype)
		{
		case CURVETYPE_STEP: a = 0.0f; break;
		case CURVETYPE_SLOW: a = a * a * a; break;
		case CURVETYPE_FAST:
			a = 1.0f - a;
			a = 1.0f - a * a * a;
			break;
		case CURVETYPE_SMOOTH: a = -2.0f * a * a * a + 3.0f * a * a; break;
		default: break;
		}
		for(int c = 0; c < Channels; c++)
			pResult[c] = fx2f(pCur->m_aValues[c]) + (fx2f(pNext->m_aValues[c]) - fx2f(pCur->m_aValues[c])) * a;
		return;
	}
	for(int c = 0; c < Channels; c++)
		pResult[c] = fx2f(pLast->m_aValues[c]);
}

void CCollision::SetQuadTime(int64_t TimeMillis)
{
	if(m_vMovingQuads.empty() || TimeMillis == m_QuadTimeMillis)
		return;
	m_QuadTimeMillis = TimeMillis;
	for(CMovingQuad &Quad : m_vMovingQuads)
	{
		float aPos[3];
		EvalQuadEnvelope(Quad.m_PosEnv, TimeMillis + Quad.m_PosEnvOffset, aPos, 3);
		const float Rotation = aPos[2] / 180.0f * pi;
		const float Cos = std::cos(Rotation), Sin = std::sin(Rotation);
		for(int p = 0; p < 4; p++)
		{
			const vec2 Rel = Quad.m_aPoints[p] - Quad.m_Pivot;
			Quad.m_aWorld[p] = Quad.m_Pivot + vec2(Rel.x * Cos - Rel.y * Sin, Rel.x * Sin + Rel.y * Cos) + vec2(aPos[0], aPos[1]);
		}
		Quad.m_Min = Quad.m_Max = Quad.m_aWorld[0];
		for(int p = 1; p < 4; p++)
		{
			Quad.m_Min = vec2(std::min(Quad.m_Min.x, Quad.m_aWorld[p].x), std::min(Quad.m_Min.y, Quad.m_aWorld[p].y));
			Quad.m_Max = vec2(std::max(Quad.m_Max.x, Quad.m_aWorld[p].x), std::max(Quad.m_Max.y, Quad.m_aWorld[p].y));
		}
		// a fully transparent quad (colour envelope alpha 0) has no collision
		Quad.m_Active = true;
		if(Quad.m_ColorEnv >= 0)
		{
			float aColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
			EvalQuadEnvelope(Quad.m_ColorEnv, TimeMillis + Quad.m_ColorEnvOffset, aColor, 4);
			Quad.m_Active = aColor[3] > 0.01f;
		}
	}
}

bool CCollision::InsideQuad(const CMovingQuad &Quad, vec2 Pos)
{
	if(!Quad.m_Active || Pos.x < Quad.m_Min.x || Pos.x > Quad.m_Max.x || Pos.y < Quad.m_Min.y || Pos.y > Quad.m_Max.y)
		return false;
	// convex outline: the point is inside when it is on the same side of all four edges
	int Sign = 0;
	for(int p = 0; p < 4; p++)
	{
		const vec2 A = Quad.m_aWorld[p];
		const vec2 B = Quad.m_aWorld[(p + 1) % 4];
		const float Cross = (B.x - A.x) * (Pos.y - A.y) - (B.y - A.y) * (Pos.x - A.x);
		if(Cross == 0.0f)
			continue;
		const int Side = Cross > 0.0f ? 1 : -1;
		if(Sign == 0)
			Sign = Side;
		else if(Side != Sign)
			return false;
	}
	return true;
}

int CCollision::GetQuadTileAt(int x, int y) const
{
	int Result = TILE_AIR;
	const vec2 Pos(x, y);
	for(const CMovingQuad &Quad : m_vMovingQuads)
	{
		if(Quad.m_Type == TILE_FREEZE || !InsideQuad(Quad, Pos))
			continue;
		// unhookable wins over hookable, both win over death
		if(Quad.m_Type == TILE_NOHOOK)
			return TILE_NOHOOK;
		if(Quad.m_Type == TILE_SOLID || Result == TILE_AIR)
			Result = Quad.m_Type;
	}
	return Result;
}

bool CCollision::GetQuadFreezeAt(vec2 Pos) const
{
	for(const CMovingQuad &Quad : m_vMovingQuads)
		if(Quad.m_Type == TILE_FREEZE && InsideQuad(Quad, Pos))
			return true;
	return false;
}

void CCollision::InitTeleTiles(const CTeleTile *pTele, int NumberOffset)
{
	for(int i = 0; i < m_Width * m_Height; i++)
	{
		const unsigned char Type = pTele[i].m_Type;
		if(pTele[i].m_Number && Type)
		{
			const int Number = pTele[i].m_Number + NumberOffset;
			const vec2 TelePos = vec2(i % m_Width * 32.0f + 16.0f, i / m_Width * 32.0f + 16.0f);
			if(Type == TILE_TELEIN)
			{
				m_TeleIns[Number - 1].push_back(TelePos);
			}
			else if(Type == TILE_TELEOUT)
			{
				m_TeleOuts[Number - 1].push_back(TelePos);
			}
			else if(Type == TILE_TELECHECKOUT)
			{
				m_TeleCheckOuts[Number - 1].push_back(TelePos);
			}
			else
			{
				m_TeleOthers[Number - 1].push_back(TelePos);
				if(Type == TILE_TELEINHOOK)
					m_HasHookTeleIns = true;
			}
		}
	}
}

int CCollision::TeleNumber(int Index, int Type) const
{
	if(Index < 0)
		return 0;
	if(m_pTele && m_pTele[Index].m_Type == Type && m_pTele[Index].m_Number)
		return m_pTele[Index].m_Number;
	if(m_pTele2 && m_pTele2[Index].m_Type == Type && m_pTele2[Index].m_Number)
		return m_pTele2[Index].m_Number + TELE2_NUMBER_OFFSET;
	return 0;
}

bool CCollision::HasTeleType(int Index, int Type) const
{
	if(Index < 0)
		return false;
	return (m_pTele && m_pTele[Index].m_Type == Type) || (m_pTele2 && m_pTele2[Index].m_Type == Type);
}

void CCollision::InitSwitchTiles(CSwitchTile *pSwitch, int NumberOffset)
{
	for(int i = 0; i < m_Width * m_Height; i++)
	{
		const int Number = pSwitch[i].m_Number ? pSwitch[i].m_Number + NumberOffset : 0;
		if(Number > m_HighestSwitchNumber)
		{
			m_HighestSwitchNumber = Number;
		}

		if(Number)
		{
			m_pDoor[i].m_Number = Number;
		}

		const unsigned char Index = pSwitch[i].m_Type;
		if(Index <= TILE_NPH_ENABLE)
		{
			if((Index >= TILE_JUMP && Index <= TILE_SUBTRACT_TIME) ||
				Index == TILE_ALLOW_TELE_GUN ||
				Index == TILE_ALLOW_BLUE_TELE_GUN)
			{
				pSwitch[i].m_Type = Index;
			}
			else
			{
				pSwitch[i].m_Type = 0;
			}
		}
	}
}

void CCollision::Unload()
{
	m_pTiles = nullptr;
	m_Width = 0;
	m_Height = 0;
	m_pLayers = nullptr;

	m_HighestSwitchNumber = 0;

	m_TeleIns.clear();
	m_TeleOuts.clear();
	m_TeleCheckOuts.clear();
	m_TeleOthers.clear();

	m_pTele = nullptr;
	m_pTele2 = nullptr;
	m_pSpeedup = nullptr;
	m_pFront = nullptr;
	m_pSwitch = nullptr;
	m_pSwitch2 = nullptr;
	m_pTune = nullptr;
	delete[] m_pDoor;
	m_pDoor = nullptr;

	m_vMovingQuads.clear();
	m_vQuadEnvelopes.clear();
	m_pQuadEnvPoints = nullptr;
	m_QuadEnvPointStride = 0;
	m_QuadEnvPointsMax = 0;
	m_QuadTimeMillis = -1;
}

void CCollision::FillAntibot(CAntibotMapData *pMapData) const
{
	pMapData->m_Width = m_Width;
	pMapData->m_Height = m_Height;
	pMapData->m_pTiles = (unsigned char *)malloc((size_t)m_Width * m_Height);
	for(int i = 0; i < m_Width * m_Height; i++)
	{
		pMapData->m_pTiles[i] = 0;
		if(m_pTiles[i].m_Index >= TILE_SOLID && m_pTiles[i].m_Index <= TILE_NOLASER)
		{
			pMapData->m_pTiles[i] = m_pTiles[i].m_Index;
		}
	}
}

enum
{
	MR_DIR_HERE = 0,
	MR_DIR_RIGHT,
	MR_DIR_DOWN,
	MR_DIR_LEFT,
	MR_DIR_UP,
	NUM_MR_DIRS
};

static int GetMoveRestrictionsRaw(int Direction, int Tile, int Flags)
{
	Flags = Flags & (TILEFLAG_XFLIP | TILEFLAG_YFLIP | TILEFLAG_ROTATE);
	switch(Tile)
	{
	case TILE_STOP:
		switch(Flags)
		{
		case ROTATION_0: return CANTMOVE_DOWN;
		case ROTATION_90: return CANTMOVE_LEFT;
		case ROTATION_180: return CANTMOVE_UP;
		case ROTATION_270: return CANTMOVE_RIGHT;

		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_0): return CANTMOVE_UP;
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_90): return CANTMOVE_RIGHT;
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_180): return CANTMOVE_DOWN;
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_270): return CANTMOVE_LEFT;
		}
		break;
	case TILE_STOPS:
		switch(Flags)
		{
		case ROTATION_0:
		case ROTATION_180:
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_0):
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_180):
			return CANTMOVE_DOWN | CANTMOVE_UP;
		case ROTATION_90:
		case ROTATION_270:
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_90):
		case static_cast<int>(TILEFLAG_YFLIP) ^ static_cast<int>(ROTATION_270):
			return CANTMOVE_LEFT | CANTMOVE_RIGHT;
		}
		break;
	case TILE_STOPA:
		return CANTMOVE_LEFT | CANTMOVE_RIGHT | CANTMOVE_UP | CANTMOVE_DOWN;
	}
	return 0;
}

static int GetMoveRestrictionsMask(int Direction)
{
	switch(Direction)
	{
	case MR_DIR_HERE: return 0;
	case MR_DIR_RIGHT: return CANTMOVE_RIGHT;
	case MR_DIR_DOWN: return CANTMOVE_DOWN;
	case MR_DIR_LEFT: return CANTMOVE_LEFT;
	case MR_DIR_UP: return CANTMOVE_UP;
	default: dbg_assert_failed("Invalid Direction: %d", Direction);
	}
}

static int GetMoveRestrictions(int Direction, int Tile, int Flags)
{
	int Result = GetMoveRestrictionsRaw(Direction, Tile, Flags);
	// Generally, stoppers only have an effect if they block us from moving
	// *onto* them. The one exception is one-way blockers, they can also
	// block us from moving if we're on top of them.
	if(Direction == MR_DIR_HERE && Tile == TILE_STOP)
	{
		return Result;
	}
	return Result & GetMoveRestrictionsMask(Direction);
}

int CCollision::GetMoveRestrictions(CALLBACK_SWITCHACTIVE pfnSwitchActive, void *pUser, vec2 Pos, float Distance, int OverrideCenterTileIndex) const
{
	static const vec2 DIRECTIONS[NUM_MR_DIRS] =
		{
			vec2(0, 0),
			vec2(1, 0),
			vec2(0, 1),
			vec2(-1, 0),
			vec2(0, -1)};
	dbg_assert(0.0f <= Distance && Distance <= 32.0f, "Invalid Distance: %f", Distance);
	int Restrictions = 0;
	for(int d = 0; d < NUM_MR_DIRS; d++)
	{
		vec2 ModPos = Pos + DIRECTIONS[d] * Distance;
		int ModMapIndex = GetPureMapIndex(ModPos);
		if(d == MR_DIR_HERE && OverrideCenterTileIndex >= 0)
		{
			ModMapIndex = OverrideCenterTileIndex;
		}
		for(int Front = 0; Front < 2; Front++)
		{
			int Tile;
			int Flags;
			if(!Front)
			{
				Tile = GetTileIndex(ModMapIndex);
				Flags = GetTileFlags(ModMapIndex);
			}
			else
			{
				Tile = GetFrontTileIndex(ModMapIndex);
				Flags = GetFrontTileFlags(ModMapIndex);
			}
			Restrictions |= ::GetMoveRestrictions(d, Tile, Flags);
		}
		if(pfnSwitchActive)
		{
			CDoorTile DoorTile;
			GetDoorTile(ModMapIndex, &DoorTile);
			if((int)DoorTile.m_Number <= m_HighestSwitchNumber &&
				pfnSwitchActive(DoorTile.m_Number, pUser))
			{
				Restrictions |= ::GetMoveRestrictions(d, DoorTile.m_Index, DoorTile.m_Flags);
			}
		}
	}
	return Restrictions;
}

int CCollision::GetTile(int x, int y) const
{
	if(!m_pTiles)
		return 0;

	int Nx = std::clamp(x / 32, 0, m_Width - 1);
	int Ny = std::clamp(y / 32, 0, m_Height - 1);
	const int Index = Ny * m_Width + Nx;

	if(m_pTiles[Index].m_Index >= TILE_SOLID && m_pTiles[Index].m_Index <= TILE_NOLASER)
		return m_pTiles[Index].m_Index;
	if(!m_vMovingQuads.empty())
		return GetQuadTileAt(x, y);
	return 0;
}

// TODO: rewrite this smarter!
int CCollision::IntersectLine(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const
{
	float Distance = distance(Pos0, Pos1);
	int End(Distance + 1);
	vec2 Last = Pos0;
	for(int i = 0; i <= End; i++)
	{
		float a = i / (float)End;
		vec2 Pos = mix(Pos0, Pos1, a);
		// Temporary position for checking collision
		int ix = round_to_int(Pos.x);
		int iy = round_to_int(Pos.y);

		if(CheckPoint(ix, iy))
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			return GetCollisionAt(ix, iy);
		}

		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

int CCollision::IntersectLineTeleHook(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision, int *pTeleNr) const
{
	float Distance = distance(Pos0, Pos1);
	int End(Distance + 1);
	vec2 Last = Pos0;
	int dx = 0, dy = 0; // Offset for checking the "through" tile
	ThroughOffset(Pos0, Pos1, &dx, &dy);
	for(int i = 0; i <= End; i++)
	{
		float a = i / (float)End;
		vec2 Pos = mix(Pos0, Pos1, a);
		// Temporary position for checking collision
		int ix = round_to_int(Pos.x);
		int iy = round_to_int(Pos.y);

		int Index = GetPureMapIndex(Pos);
		if(pTeleNr)
		{
			if(g_Config.m_SvOldTeleportHook)
				*pTeleNr = IsTeleport(Index);
			else
				*pTeleNr = IsTeleportHook(Index);
		}
		if(pTeleNr && *pTeleNr)
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			return TILE_TELEINHOOK;
		}

		int Hit = 0;
		if(CheckPoint(ix, iy))
		{
			if(!IsThrough(ix, iy, dx, dy, Pos0, Pos1))
				Hit = GetCollisionAt(ix, iy);
		}
		else if(IsHookBlocker(ix, iy, Pos0, Pos1))
		{
			Hit = TILE_NOHOOK;
		}
		if(Hit)
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			return Hit;
		}

		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

int CCollision::IntersectLineTeleWeapon(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision, int *pTeleNr) const
{
	float Distance = distance(Pos0, Pos1);
	int End(Distance + 1);
	vec2 Last = Pos0;
	for(int i = 0; i <= End; i++)
	{
		float a = i / (float)End;
		vec2 Pos = mix(Pos0, Pos1, a);
		// Temporary position for checking collision
		int ix = round_to_int(Pos.x);
		int iy = round_to_int(Pos.y);

		int Index = GetPureMapIndex(Pos);
		if(pTeleNr)
		{
			if(g_Config.m_SvOldTeleportWeapons)
				*pTeleNr = IsTeleport(Index);
			else
				*pTeleNr = IsTeleportWeapon(Index);
		}
		if(pTeleNr && *pTeleNr)
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			return TILE_TELEINWEAPON;
		}

		if(CheckPoint(ix, iy))
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			return GetCollisionAt(ix, iy);
		}

		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

// TODO: OPT: rewrite this smarter!
void CCollision::MovePoint(vec2 *pInoutPos, vec2 *pInoutVel, float Elasticity, int *pBounces) const
{
	if(pBounces)
		*pBounces = 0;

	vec2 Pos = *pInoutPos;
	vec2 Vel = *pInoutVel;
	if(CheckPoint(Pos + Vel))
	{
		int Affected = 0;
		if(CheckPoint(Pos.x + Vel.x, Pos.y))
		{
			pInoutVel->x *= -Elasticity;
			if(pBounces)
				(*pBounces)++;
			Affected++;
		}

		if(CheckPoint(Pos.x, Pos.y + Vel.y))
		{
			pInoutVel->y *= -Elasticity;
			if(pBounces)
				(*pBounces)++;
			Affected++;
		}

		if(Affected == 0)
		{
			pInoutVel->x *= -Elasticity;
			pInoutVel->y *= -Elasticity;
		}
	}
	else
	{
		*pInoutPos = Pos + Vel;
	}
}

bool CCollision::TestBox(vec2 Pos, vec2 Size) const
{
	Size *= 0.5f;
	if(CheckPoint(Pos.x - Size.x, Pos.y - Size.y))
		return true;
	if(CheckPoint(Pos.x + Size.x, Pos.y - Size.y))
		return true;
	if(CheckPoint(Pos.x - Size.x, Pos.y + Size.y))
		return true;
	if(CheckPoint(Pos.x + Size.x, Pos.y + Size.y))
		return true;
	return false;
}

bool CCollision::IsOnGround(vec2 Pos, float Size) const
{
	if(CheckPoint(Pos.x + Size / 2, Pos.y + Size / 2 + 5))
		return true;
	if(CheckPoint(Pos.x - Size / 2, Pos.y + Size / 2 + 5))
		return true;

	return false;
}

void CCollision::MoveBox(vec2 *pInoutPos, vec2 *pInoutVel, vec2 Size, vec2 Elasticity, bool *pGrounded) const
{
	// do the move
	vec2 Pos = *pInoutPos;
	vec2 Vel = *pInoutVel;

	float Distance = length(Vel);
	int Max = (int)Distance;

	if(Distance > 0.00001f)
	{
		float Fraction = 1.0f / (float)(Max + 1);
		float ElasticityX = std::clamp(Elasticity.x, -1.0f, 1.0f);
		float ElasticityY = std::clamp(Elasticity.y, -1.0f, 1.0f);

		for(int i = 0; i <= Max; i++)
		{
			// Early break as optimization to stop checking for collisions for
			// large distances after the obstacles we have already hit reduced
			// our speed to exactly 0.
			if(Vel == vec2(0, 0))
			{
				break;
			}

			vec2 NewPos = Pos + Vel * Fraction; // TODO: this row is not nice

			// Fraction can be very small and thus the calculation has no effect, no
			// reason to continue calculating.
			if(NewPos == Pos)
			{
				break;
			}

			if(TestBox(vec2(NewPos.x, NewPos.y), Size))
			{
				int Hits = 0;

				if(TestBox(vec2(Pos.x, NewPos.y), Size))
				{
					if(pGrounded && ElasticityY > 0 && Vel.y > 0)
						*pGrounded = true;
					NewPos.y = Pos.y;
					Vel.y *= -ElasticityY;
					Hits++;
				}

				if(TestBox(vec2(NewPos.x, Pos.y), Size))
				{
					NewPos.x = Pos.x;
					Vel.x *= -ElasticityX;
					Hits++;
				}

				// neither of the tests got a collision.
				// this is a real _corner case_!
				if(Hits == 0)
				{
					if(pGrounded && ElasticityY > 0 && Vel.y > 0)
						*pGrounded = true;
					NewPos.y = Pos.y;
					Vel.y *= -ElasticityY;
					NewPos.x = Pos.x;
					Vel.x *= -ElasticityX;
				}
			}

			Pos = NewPos;
		}
	}

	*pInoutPos = Pos;
	*pInoutVel = Vel;
}

// DDRace

int CCollision::IsSolid(int x, int y) const
{
	const int Index = GetTile(x, y);
	return Index == TILE_SOLID || Index == TILE_NOHOOK;
}

bool CCollision::IsThrough(int x, int y, int OffsetX, int OffsetY, vec2 Pos0, vec2 Pos1) const
{
	const int Index = GetPureMapIndex(x, y);
	if(m_pFront && (m_pFront[Index].m_Index == TILE_THROUGH_ALL || m_pFront[Index].m_Index == TILE_THROUGH_CUT))
		return true;
	if(m_pFront && m_pFront[Index].m_Index == TILE_THROUGH_DIR && ((m_pFront[Index].m_Flags == ROTATION_0 && Pos0.y > Pos1.y) || (m_pFront[Index].m_Flags == ROTATION_90 && Pos0.x < Pos1.x) || (m_pFront[Index].m_Flags == ROTATION_180 && Pos0.y < Pos1.y) || (m_pFront[Index].m_Flags == ROTATION_270 && Pos0.x > Pos1.x)))
		return true;
	const int OffsetIndex = GetPureMapIndex(x + OffsetX, y + OffsetY);
	return m_pTiles[OffsetIndex].m_Index == TILE_THROUGH || (m_pFront && m_pFront[OffsetIndex].m_Index == TILE_THROUGH);
}

bool CCollision::IsHookBlocker(int x, int y, vec2 Pos0, vec2 Pos1) const
{
	const int Index = GetPureMapIndex(x, y);
	if(m_pTiles[Index].m_Index == TILE_THROUGH_ALL || (m_pFront && m_pFront[Index].m_Index == TILE_THROUGH_ALL))
		return true;
	if(m_pTiles[Index].m_Index == TILE_THROUGH_DIR && ((m_pTiles[Index].m_Flags == ROTATION_0 && Pos0.y < Pos1.y) ||
								  (m_pTiles[Index].m_Flags == ROTATION_90 && Pos0.x > Pos1.x) ||
								  (m_pTiles[Index].m_Flags == ROTATION_180 && Pos0.y > Pos1.y) ||
								  (m_pTiles[Index].m_Flags == ROTATION_270 && Pos0.x < Pos1.x)))
		return true;
	if(m_pFront && m_pFront[Index].m_Index == TILE_THROUGH_DIR && ((m_pFront[Index].m_Flags == ROTATION_0 && Pos0.y < Pos1.y) || (m_pFront[Index].m_Flags == ROTATION_90 && Pos0.x > Pos1.x) || (m_pFront[Index].m_Flags == ROTATION_180 && Pos0.y > Pos1.y) || (m_pFront[Index].m_Flags == ROTATION_270 && Pos0.x < Pos1.x)))
		return true;
	return false;
}

int CCollision::IsWallJump(int Index) const
{
	if(Index < 0)
		return 0;

	return m_pTiles[Index].m_Index == TILE_WALLJUMP;
}

int CCollision::IsNoLaser(int x, int y) const
{
	return (CCollision::GetTile(x, y) == TILE_NOLASER);
}

int CCollision::IsFrontNoLaser(int x, int y) const
{
	return (CCollision::GetFrontTile(x, y) == TILE_NOLASER);
}

int CCollision::IsTeleport(int Index) const
{
	return TeleNumber(Index, TILE_TELEIN);
}

int CCollision::IsEvilTeleport(int Index) const
{
	return TeleNumber(Index, TILE_TELEINEVIL);
}

bool CCollision::IsCheckTeleport(int Index) const
{
	return HasTeleType(Index, TILE_TELECHECKIN);
}

bool CCollision::IsCheckEvilTeleport(int Index) const
{
	return HasTeleType(Index, TILE_TELECHECKINEVIL);
}

int CCollision::IsTeleCheckpoint(int Index) const
{
	return TeleNumber(Index, TILE_TELECHECK);
}

int CCollision::IsTeleportWeapon(int Index) const
{
	return TeleNumber(Index, TILE_TELEINWEAPON);
}

int CCollision::IsTeleportHook(int Index) const
{
	return TeleNumber(Index, TILE_TELEINHOOK);
}

bool CCollision::IsSpeedup(int Index) const
{
	dbg_assert(Index >= 0, "Invalid speedup index %d", Index);
	return m_pSpeedup && m_pSpeedup[Index].m_Force > 0;
}

int CCollision::IsTune(int Index) const
{
	if(Index < 0 || !m_pTune)
		return 0;

	if(m_pTune[Index].m_Type)
		return m_pTune[Index].m_Number;

	return 0;
}

void CCollision::GetSpeedup(int Index, vec2 *pDir, int *pForce, int *pMaxSpeed, int *pType) const
{
	if(Index < 0 || !m_pSpeedup)
		return;
	float Angle = m_pSpeedup[Index].m_Angle * (pi / 180.0f);
	*pForce = m_pSpeedup[Index].m_Force;
	*pType = m_pSpeedup[Index].m_Type;
	*pDir = direction(Angle);
	if(pMaxSpeed)
		*pMaxSpeed = m_pSpeedup[Index].m_MaxSpeed;
}

int CCollision::GetSwitchType(int Index, int SwitchLayer) const
{
	const CSwitchTile *pSwitch = SwitchLayer ? m_pSwitch2 : m_pSwitch;
	if(Index < 0 || !pSwitch)
		return 0;

	if(pSwitch[Index].m_Type > 0)
		return pSwitch[Index].m_Type;

	return 0;
}

int CCollision::GetSwitchNumber(int Index, int SwitchLayer) const
{
	const CSwitchTile *pSwitch = SwitchLayer ? m_pSwitch2 : m_pSwitch;
	if(Index < 0 || !pSwitch)
		return 0;

	const int Number = pSwitch[Index].m_Number + (SwitchLayer ? SWITCH2_NUMBER_OFFSET : 0);
	if(pSwitch[Index].m_Type > 0 && pSwitch[Index].m_Number > 0 && Number <= m_HighestSwitchNumber)
		return Number;

	return 0;
}

int CCollision::GetSwitchDelay(int Index, int SwitchLayer) const
{
	const CSwitchTile *pSwitch = SwitchLayer ? m_pSwitch2 : m_pSwitch;
	if(Index < 0 || !pSwitch)
		return 0;

	if(pSwitch[Index].m_Type > 0)
		return pSwitch[Index].m_Delay;

	return 0;
}

int CCollision::MoverSpeed(int x, int y, vec2 *pSpeed) const
{
	int Nx = std::clamp(x / 32, 0, m_Width - 1);
	int Ny = std::clamp(y / 32, 0, m_Height - 1);
	int Index = m_pTiles[Ny * m_Width + Nx].m_Index;

	if(Index != TILE_CP && Index != TILE_CP_F)
	{
		return 0;
	}

	vec2 Target;
	switch(m_pTiles[Ny * m_Width + Nx].m_Flags)
	{
	case ROTATION_0:
		Target.x = 0.0f;
		Target.y = -4.0f;
		break;
	case ROTATION_90:
		Target.x = 4.0f;
		Target.y = 0.0f;
		break;
	case ROTATION_180:
		Target.x = 0.0f;
		Target.y = 4.0f;
		break;
	case ROTATION_270:
		Target.x = -4.0f;
		Target.y = 0.0f;
		break;
	default:
		Target = vec2(0.0f, 0.0f);
		break;
	}
	if(Index == TILE_CP_F)
	{
		Target *= 4.0f;
	}
	*pSpeed = Target;
	return Index;
}

bool CCollision::HasHookTeleIns() const
{
	return m_HasHookTeleIns || (g_Config.m_SvOldTeleportHook && !m_TeleIns.empty());
}

int CCollision::GetPureMapIndex(float x, float y) const
{
	int Nx = std::clamp(round_to_int(x) / 32, 0, m_Width - 1);
	int Ny = std::clamp(round_to_int(y) / 32, 0, m_Height - 1);
	return Ny * m_Width + Nx;
}

bool CCollision::TileExists(int Index) const
{
	if(Index < 0)
		return false;

	if((m_pTiles[Index].m_Index >= TILE_FREEZE && m_pTiles[Index].m_Index <= TILE_TELE_LASER_DISABLE) || (m_pTiles[Index].m_Index >= TILE_LFREEZE && m_pTiles[Index].m_Index <= TILE_LUNFREEZE))
		return true;
	if(m_pFront && ((m_pFront[Index].m_Index >= TILE_FREEZE && m_pFront[Index].m_Index <= TILE_TELE_LASER_DISABLE) || (m_pFront[Index].m_Index >= TILE_LFREEZE && m_pFront[Index].m_Index <= TILE_LUNFREEZE)))
		return true;
	for(const CTeleTile *pTele : {m_pTele, m_pTele2})
		if(pTele && (pTele[Index].m_Type == TILE_TELEIN || pTele[Index].m_Type == TILE_TELEINEVIL || pTele[Index].m_Type == TILE_TELECHECKINEVIL || pTele[Index].m_Type == TILE_TELECHECK || pTele[Index].m_Type == TILE_TELECHECKIN))
			return true;
	if(m_pSpeedup && m_pSpeedup[Index].m_Force > 0)
		return true;
	if(m_pDoor && m_pDoor[Index].m_Index)
		return true;
	if((m_pSwitch && m_pSwitch[Index].m_Type) || (m_pSwitch2 && m_pSwitch2[Index].m_Type))
		return true;
	if(m_pTune && m_pTune[Index].m_Type)
		return true;
	return TileExistsNext(Index);
}

bool CCollision::TileExistsNext(int Index) const
{
	if(Index < 0)
		return false;
	int TileOnTheLeft = (Index - 1 > 0) ? Index - 1 : Index;
	int TileOnTheRight = (Index + 1 < m_Width * m_Height) ? Index + 1 : Index;
	int TileBelow = (Index + m_Width < m_Width * m_Height) ? Index + m_Width : Index;
	int TileAbove = (Index - m_Width > 0) ? Index - m_Width : Index;

	if((m_pTiles[TileOnTheRight].m_Index == TILE_STOP && m_pTiles[TileOnTheRight].m_Flags == ROTATION_270) || (m_pTiles[TileOnTheLeft].m_Index == TILE_STOP && m_pTiles[TileOnTheLeft].m_Flags == ROTATION_90))
		return true;
	if((m_pTiles[TileBelow].m_Index == TILE_STOP && m_pTiles[TileBelow].m_Flags == ROTATION_0) || (m_pTiles[TileAbove].m_Index == TILE_STOP && m_pTiles[TileAbove].m_Flags == ROTATION_180))
		return true;
	if(m_pTiles[TileOnTheRight].m_Index == TILE_STOPA || m_pTiles[TileOnTheLeft].m_Index == TILE_STOPA || ((m_pTiles[TileOnTheRight].m_Index == TILE_STOPS || m_pTiles[TileOnTheLeft].m_Index == TILE_STOPS)))
		return true;
	if(m_pTiles[TileBelow].m_Index == TILE_STOPA || m_pTiles[TileAbove].m_Index == TILE_STOPA || ((m_pTiles[TileBelow].m_Index == TILE_STOPS || m_pTiles[TileAbove].m_Index == TILE_STOPS) && m_pTiles[TileBelow].m_Flags | ROTATION_180 | ROTATION_0))
		return true;
	if(m_pFront)
	{
		if(m_pFront[TileOnTheRight].m_Index == TILE_STOPA || m_pFront[TileOnTheLeft].m_Index == TILE_STOPA || ((m_pFront[TileOnTheRight].m_Index == TILE_STOPS || m_pFront[TileOnTheLeft].m_Index == TILE_STOPS)))
			return true;
		if(m_pFront[TileBelow].m_Index == TILE_STOPA || m_pFront[TileAbove].m_Index == TILE_STOPA || ((m_pFront[TileBelow].m_Index == TILE_STOPS || m_pFront[TileAbove].m_Index == TILE_STOPS) && m_pFront[TileBelow].m_Flags | ROTATION_180 | ROTATION_0))
			return true;
		if((m_pFront[TileOnTheRight].m_Index == TILE_STOP && m_pFront[TileOnTheRight].m_Flags == ROTATION_270) || (m_pFront[TileOnTheLeft].m_Index == TILE_STOP && m_pFront[TileOnTheLeft].m_Flags == ROTATION_90))
			return true;
		if((m_pFront[TileBelow].m_Index == TILE_STOP && m_pFront[TileBelow].m_Flags == ROTATION_0) || (m_pFront[TileAbove].m_Index == TILE_STOP && m_pFront[TileAbove].m_Flags == ROTATION_180))
			return true;
	}
	if(m_pDoor)
	{
		if(m_pDoor[TileOnTheRight].m_Index == TILE_STOPA || m_pDoor[TileOnTheLeft].m_Index == TILE_STOPA || ((m_pDoor[TileOnTheRight].m_Index == TILE_STOPS || m_pDoor[TileOnTheLeft].m_Index == TILE_STOPS)))
			return true;
		if(m_pDoor[TileBelow].m_Index == TILE_STOPA || m_pDoor[TileAbove].m_Index == TILE_STOPA || ((m_pDoor[TileBelow].m_Index == TILE_STOPS || m_pDoor[TileAbove].m_Index == TILE_STOPS) && m_pDoor[TileBelow].m_Flags | ROTATION_180 | ROTATION_0))
			return true;
		if((m_pDoor[TileOnTheRight].m_Index == TILE_STOP && m_pDoor[TileOnTheRight].m_Flags == ROTATION_270) || (m_pDoor[TileOnTheLeft].m_Index == TILE_STOP && m_pDoor[TileOnTheLeft].m_Flags == ROTATION_90))
			return true;
		if((m_pDoor[TileBelow].m_Index == TILE_STOP && m_pDoor[TileBelow].m_Flags == ROTATION_0) || (m_pDoor[TileAbove].m_Index == TILE_STOP && m_pDoor[TileAbove].m_Flags == ROTATION_180))
			return true;
	}
	return false;
}

int CCollision::GetMapIndex(vec2 Pos) const
{
	int Nx = std::clamp((int)Pos.x / 32, 0, m_Width - 1);
	int Ny = std::clamp((int)Pos.y / 32, 0, m_Height - 1);
	int Index = Ny * m_Width + Nx;

	if(TileExists(Index))
		return Index;
	else
		return -1;
}

std::vector<int> CCollision::GetMapIndices(vec2 PrevPos, vec2 Pos, unsigned MaxIndices) const
{
	std::vector<int> vIndices;
	float d = distance(PrevPos, Pos);
	int End(d + 1);
	if(!d)
	{
		int Nx = std::clamp((int)Pos.x / 32, 0, m_Width - 1);
		int Ny = std::clamp((int)Pos.y / 32, 0, m_Height - 1);
		int Index = Ny * m_Width + Nx;

		if(TileExists(Index))
		{
			vIndices.push_back(Index);
			return vIndices;
		}
		else
			return vIndices;
	}
	else
	{
		int LastIndex = 0;
		for(int i = 0; i < End; i++)
		{
			float a = i / d;
			vec2 Tmp = mix(PrevPos, Pos, a);
			int Nx = std::clamp((int)Tmp.x / 32, 0, m_Width - 1);
			int Ny = std::clamp((int)Tmp.y / 32, 0, m_Height - 1);
			int Index = Ny * m_Width + Nx;
			if(TileExists(Index) && LastIndex != Index)
			{
				if(MaxIndices && vIndices.size() > MaxIndices)
					return vIndices;
				vIndices.push_back(Index);
				LastIndex = Index;
			}
		}

		return vIndices;
	}
}

vec2 CCollision::GetPos(int Index) const
{
	if(Index < 0)
		return vec2(0, 0);

	int x = Index % m_Width;
	int y = Index / m_Width;
	return vec2(x * 32 + 16, y * 32 + 16);
}

int CCollision::GetTileIndex(int Index) const
{
	if(Index < 0)
		return 0;
	return m_pTiles[Index].m_Index;
}

int CCollision::GetFrontTileIndex(int Index) const
{
	if(Index < 0 || !m_pFront)
		return 0;
	return m_pFront[Index].m_Index;
}

int CCollision::GetTileFlags(int Index) const
{
	if(Index < 0)
		return 0;
	return m_pTiles[Index].m_Flags;
}

int CCollision::GetFrontTileFlags(int Index) const
{
	if(Index < 0 || !m_pFront)
		return 0;
	return m_pFront[Index].m_Flags;
}

int CCollision::GetIndex(int Nx, int Ny) const
{
	return m_pTiles[Ny * m_Width + Nx].m_Index;
}

int CCollision::GetIndex(vec2 PrevPos, vec2 Pos) const
{
	float Distance = distance(PrevPos, Pos);

	if(!Distance)
	{
		int Nx = std::clamp((int)Pos.x / 32, 0, m_Width - 1);
		int Ny = std::clamp((int)Pos.y / 32, 0, m_Height - 1);

		if((m_pTele || m_pTele2) ||
			(m_pSpeedup && m_pSpeedup[Ny * m_Width + Nx].m_Force > 0))
		{
			return Ny * m_Width + Nx;
		}
	}

	const int DistanceRounded = std::ceil(Distance);
	for(int i = 0; i < DistanceRounded; i++)
	{
		float a = (float)i / Distance;
		vec2 Tmp = mix(PrevPos, Pos, a);
		int Nx = std::clamp((int)Tmp.x / 32, 0, m_Width - 1);
		int Ny = std::clamp((int)Tmp.y / 32, 0, m_Height - 1);
		if((m_pTele || m_pTele2) ||
			(m_pSpeedup && m_pSpeedup[Ny * m_Width + Nx].m_Force > 0))
		{
			return Ny * m_Width + Nx;
		}
	}

	return -1;
}

int CCollision::GetFrontIndex(int Nx, int Ny) const
{
	if(!m_pFront)
		return 0;
	return m_pFront[Ny * m_Width + Nx].m_Index;
}

int CCollision::GetFrontTile(int x, int y) const
{
	if(!m_pFront)
		return 0;
	int Nx = std::clamp(x / 32, 0, m_Width - 1);
	int Ny = std::clamp(y / 32, 0, m_Height - 1);
	if(m_pFront[Ny * m_Width + Nx].m_Index == TILE_DEATH || m_pFront[Ny * m_Width + Nx].m_Index == TILE_NOLASER)
		return m_pFront[Ny * m_Width + Nx].m_Index;
	else
		return 0;
}

int CCollision::Entity(int x, int y, int Layer, int SwitchLayer) const
{
	if(x < 0 || x >= m_Width || y < 0 || y >= m_Height)
		return 0;

	const int Index = y * m_Width + x;
	switch(Layer)
	{
	case LAYER_GAME:
		return m_pTiles[Index].m_Index - ENTITY_OFFSET;
	case LAYER_FRONT:
		return m_pFront[Index].m_Index - ENTITY_OFFSET;
	case LAYER_SWITCH:
		return (SwitchLayer ? m_pSwitch2 : m_pSwitch)[Index].m_Type - ENTITY_OFFSET;
	case LAYER_TELE:
		return m_pTele[Index].m_Type - ENTITY_OFFSET;
	case LAYER_SPEEDUP:
		return m_pSpeedup[Index].m_Type - ENTITY_OFFSET;
	case LAYER_TUNE:
		return m_pTune[Index].m_Type - ENTITY_OFFSET;
	default:
		dbg_assert_failed("Invalid Layer: %d", Layer);
	}
}

void CCollision::SetCollisionAt(float x, float y, int Index)
{
	int Nx = std::clamp(round_to_int(x) / 32, 0, m_Width - 1);
	int Ny = std::clamp(round_to_int(y) / 32, 0, m_Height - 1);

	m_pTiles[Ny * m_Width + Nx].m_Index = Index;
}

void CCollision::SetDoorCollisionAt(float x, float y, unsigned char Type, unsigned char Flags, int Number)
{
	if(!m_pDoor)
		return;
	int Nx = std::clamp(round_to_int(x) / 32, 0, m_Width - 1);
	int Ny = std::clamp(round_to_int(y) / 32, 0, m_Height - 1);

	m_pDoor[Ny * m_Width + Nx].m_Index = Type;
	m_pDoor[Ny * m_Width + Nx].m_Flags = Flags;
	m_pDoor[Ny * m_Width + Nx].m_Number = Number;
}

void CCollision::GetDoorTile(int Index, CDoorTile *pDoorTile) const
{
	if(!m_pDoor || Index < 0 || !m_pDoor[Index].m_Index)
	{
		pDoorTile->m_Index = 0;
		pDoorTile->m_Flags = 0;
		pDoorTile->m_Number = 0;
		return;
	}
	*pDoorTile = m_pDoor[Index];
}

void ThroughOffset(vec2 Pos0, vec2 Pos1, int *pOffsetX, int *pOffsetY)
{
	float x = Pos0.x - Pos1.x;
	float y = Pos0.y - Pos1.y;
	if(absolute(x) > absolute(y))
	{
		if(x < 0)
		{
			*pOffsetX = -32;
			*pOffsetY = 0;
		}
		else
		{
			*pOffsetX = 32;
			*pOffsetY = 0;
		}
	}
	else
	{
		if(y < 0)
		{
			*pOffsetX = 0;
			*pOffsetY = -32;
		}
		else
		{
			*pOffsetX = 0;
			*pOffsetY = 32;
		}
	}
}

int CCollision::IntersectNoLaser(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const
{
	float Distance = distance(Pos0, Pos1);
	vec2 Last = Pos0;

	const int DistanceRounded = std::ceil(Distance);
	for(int i = 0; i < DistanceRounded; i++)
	{
		float a = i / Distance;
		vec2 Pos = mix(Pos0, Pos1, a);
		int Nx = std::clamp(round_to_int(Pos.x) / 32, 0, m_Width - 1);
		int Ny = std::clamp(round_to_int(Pos.y) / 32, 0, m_Height - 1);
		if(GetIndex(Nx, Ny) == TILE_SOLID || GetIndex(Nx, Ny) == TILE_NOHOOK || GetIndex(Nx, Ny) == TILE_NOLASER || GetFrontIndex(Nx, Ny) == TILE_NOLASER)
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			if(GetFrontIndex(Nx, Ny) == TILE_NOLASER)
				return GetFrontCollisionAt(Pos.x, Pos.y);
			else
				return GetCollisionAt(Pos.x, Pos.y);
		}
		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

int CCollision::IntersectNoLaserNoWalls(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const
{
	float Distance = distance(Pos0, Pos1);
	vec2 Last = Pos0;

	const int DistanceRounded = std::ceil(Distance);
	for(int i = 0; i < DistanceRounded; i++)
	{
		float a = (float)i / Distance;
		vec2 Pos = mix(Pos0, Pos1, a);
		if(IsNoLaser(round_to_int(Pos.x), round_to_int(Pos.y)) || IsFrontNoLaser(round_to_int(Pos.x), round_to_int(Pos.y)))
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			if(IsNoLaser(round_to_int(Pos.x), round_to_int(Pos.y)))
				return GetCollisionAt(Pos.x, Pos.y);
			else
				return GetFrontCollisionAt(Pos.x, Pos.y);
		}
		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

int CCollision::IntersectAir(vec2 Pos0, vec2 Pos1, vec2 *pOutCollision, vec2 *pOutBeforeCollision) const
{
	float Distance = distance(Pos0, Pos1);
	vec2 Last = Pos0;

	const int DistanceRounded = std::ceil(Distance);
	for(int i = 0; i < DistanceRounded; i++)
	{
		float a = (float)i / Distance;
		vec2 Pos = mix(Pos0, Pos1, a);
		if(IsSolid(round_to_int(Pos.x), round_to_int(Pos.y)) || (!GetTile(round_to_int(Pos.x), round_to_int(Pos.y)) && !GetFrontTile(round_to_int(Pos.x), round_to_int(Pos.y))))
		{
			if(pOutCollision)
				*pOutCollision = Pos;
			if(pOutBeforeCollision)
				*pOutBeforeCollision = Last;
			if(!GetTile(round_to_int(Pos.x), round_to_int(Pos.y)) && !GetFrontTile(round_to_int(Pos.x), round_to_int(Pos.y)))
				return -1;
			else if(!GetTile(round_to_int(Pos.x), round_to_int(Pos.y)))
				return GetTile(round_to_int(Pos.x), round_to_int(Pos.y));
			else
				return GetFrontTile(round_to_int(Pos.x), round_to_int(Pos.y));
		}
		Last = Pos;
	}
	if(pOutCollision)
		*pOutCollision = Pos1;
	if(pOutBeforeCollision)
		*pOutBeforeCollision = Pos1;
	return 0;
}

int CCollision::IsTimeCheckpoint(int Index) const
{
	if(Index < 0)
		return -1;

	int z = m_pTiles[Index].m_Index;
	if(z >= TILE_TIME_CHECKPOINT_FIRST && z <= TILE_TIME_CHECKPOINT_LAST)
		return z - TILE_TIME_CHECKPOINT_FIRST;
	return -1;
}

int CCollision::IsFrontTimeCheckpoint(int Index) const
{
	if(Index < 0 || !m_pFront)
		return -1;

	int z = m_pFront[Index].m_Index;
	if(z >= TILE_TIME_CHECKPOINT_FIRST && z <= TILE_TIME_CHECKPOINT_LAST)
		return z - TILE_TIME_CHECKPOINT_FIRST;
	return -1;
}

vec2 CCollision::TeleAllGet(int Number, size_t Offset)
{
	if(m_TeleIns.contains(Number))
	{
		if(m_TeleIns[Number].size() > Offset)
			return m_TeleIns[Number][Offset];
		else
			Offset -= m_TeleIns[Number].size();
	}
	if(m_TeleOuts.contains(Number))
	{
		if(m_TeleOuts[Number].size() > Offset)
			return m_TeleOuts[Number][Offset];
		else
			Offset -= m_TeleOuts[Number].size();
	}
	if(m_TeleCheckOuts.contains(Number))
	{
		if(m_TeleCheckOuts[Number].size() > Offset)
			return m_TeleCheckOuts[Number][Offset];
		else
			Offset -= m_TeleCheckOuts[Number].size();
	}
	if(m_TeleOthers.contains(Number))
	{
		if(m_TeleOthers[Number].size() > Offset)
			return m_TeleOthers[Number][Offset];
	}
	return vec2(-1, -1);
}

size_t CCollision::TeleAllSize(int Number)
{
	size_t Total = 0;
	if(m_TeleIns.contains(Number))
		Total += m_TeleIns[Number].size();
	if(m_TeleOuts.contains(Number))
		Total += m_TeleOuts[Number].size();
	if(m_TeleCheckOuts.contains(Number))
		Total += m_TeleCheckOuts[Number].size();
	if(m_TeleOthers.contains(Number))
		Total += m_TeleOthers[Number].size();
	return Total;
}
