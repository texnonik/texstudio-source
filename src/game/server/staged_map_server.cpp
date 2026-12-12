/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
// TexStudio: staged map swap, game server side.
//
// While the old map keeps simulating, a background job diffs the saved map against the
// running one, loads it with a second map object, decompresses the changed physics
// blocks and builds a staged collision. The swap then adopts the changed blocks into
// the live map in place at a tick boundary: players, world, controller and tick all
// continue, nobody rejoins, and the snapshot stream never stalls for a map load.
//
// Instant swap eligibility (anything else falls back to the ordinary same-map reload,
// where ready TexStudio clients still apply their prebuilt map instantly at
// MAP_CHANGE instead of loading it):
//  - structure identical (same items/data layout), and
//  - entity layers unchanged (game/front/switch/switch2 data): spawns, pickups, doors,
//    draggers, guns and lights keep existing exactly as they are.
// Design/image/tele/speedup/tune/moving-quad/settings edits - the common co-create
// saves while playing - all swap instantly.
#include "gamecontext.h"

#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/shared/editor_protocol.h>
#include <engine/shared/jobs.h>
#include <engine/storage.h>

#include <game/collision.h>
#include <game/layers.h>
#include <game/mapitems.h>

#include <algorithm>
#include <atomic>
#include <set>
#include <utility>

namespace
{

using namespace EditorProtocol;

struct SServerPrepareResult
{
	bool m_Ok = false;
	bool m_Eligible = false;
	std::string m_Error;
	std::string m_IneligibleReason;
	std::unique_ptr<IMap> m_pStagedMap;
	CLayers m_StagedLayers;
	CCollision m_StagedCollision;
	bool m_CollisionBuilt = false;
	SDatafileDiff m_Diff;
	bool m_SettingsChanged = false;
	int64_t m_PrepareMs = 0;
};

struct SServerPrepareJob : public IJob
{
	IGameServer::SStagedMapPrepare m_Prepare;
	std::vector<uint8_t> m_vNewMap;
	std::vector<uint8_t> m_vBaseMap;
	IStorage *m_pStorage = nullptr;
	std::atomic<bool> m_Cancelled{false};
	SServerPrepareResult m_Result;

	SServerPrepareJob() { Abortable(true); }
	bool Abort() override
	{
		m_Cancelled = true;
		return IJob::Abort();
	}

	void Run() override
	{
		if(m_Cancelled)
			return;
		const int64_t Start = time_get();
		SServerPrepareResult &Result = m_Result;
		const auto Fail = [&](const char *pError) {
			Result.m_Ok = false;
			Result.m_Error = pError;
		};

		if(m_Cancelled)
			return;
		if(!DiffDatafiles(m_vBaseMap.data(), m_vBaseMap.size(), m_vNewMap.data(), m_vNewMap.size(), Result.m_Diff))
		{
			Fail("could not diff the staged map against the running map");
			return;
		}
		if(!Result.m_Diff.m_StructureSame)
		{
			Result.m_Ok = true;
			Result.m_IneligibleReason = "structural change";
			return;
		}
		m_vBaseMap.clear();
		m_vBaseMap.shrink_to_fit();
		if(m_Cancelled)
			return;

		// write the staged bytes beside the running map and load them with a second
		// map object (the file on disk may already be a newer save by now)
		m_pStorage->CreateFolder("stagedmaps", IStorage::TYPE_SAVE);
		char aSha256[SHA256_MAXSTRSIZE];
		sha256_str(m_Prepare.m_NewSha256, aSha256, sizeof(aSha256));
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "stagedmaps/%s_%s.map", m_Prepare.m_MapName.c_str(), aSha256);
		bool Written = false;
		if(IOHANDLE File = m_pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE))
		{
			Written = io_write(File, m_vNewMap.data(), m_vNewMap.size()) == m_vNewMap.size();
			Written = io_close(File) == 0 && Written;
		}
		m_vNewMap.clear();
		m_vNewMap.shrink_to_fit();
		if(!Written)
		{
			Fail("could not write the staged map");
			return;
		}
		if(m_Cancelled)
			return;
		Result.m_pStagedMap = CreateMap();
		if(!Result.m_pStagedMap->Load(m_Prepare.m_MapName.c_str(), m_pStorage, aPath, IStorage::TYPE_SAVE) ||
			Result.m_pStagedMap->Sha256() != m_Prepare.m_NewSha256)
		{
			Fail("staged map failed the test load");
			return;
		}
		IMap *pStaged = Result.m_pStagedMap.get();
		Result.m_StagedLayers.Init(pStaged, false, false);
		CLayers &StagedLayers = Result.m_StagedLayers;
		if(StagedLayers.GameLayer() == nullptr)
		{
			Fail("staged map has no game layer");
			return;
		}

		const std::set<int> ChangedData(Result.m_Diff.m_vChangedData.begin(), Result.m_Diff.m_vChangedData.end());
		std::set<int> EntityData;
		std::set<int> PhysicsData;
		std::set<int> MovingQuadData;
		for(int g = 0; g < StagedLayers.NumGroups(); g++)
		{
			const CMapItemGroup *pGroup = StagedLayers.GetGroup(g);
			for(int l = 0; l < pGroup->m_NumLayers; l++)
			{
				const CMapItemLayer *pLayer = StagedLayers.GetLayer(pGroup->m_StartLayer + l);
				if(pLayer->m_Type == LAYERTYPE_TILES)
				{
					const CMapItemLayerTilemap *pTilemap = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
					if(pTilemap->m_Flags & TILESLAYERFLAG_GAME)
					{
						EntityData.insert(pTilemap->m_Data);
						PhysicsData.insert(pTilemap->m_Data);
					}
					if(pTilemap->m_Front >= 0)
					{
						EntityData.insert(pTilemap->m_Front);
						PhysicsData.insert(pTilemap->m_Front);
					}
					if(pTilemap->m_Switch >= 0)
					{
						EntityData.insert(pTilemap->m_Switch);
						PhysicsData.insert(pTilemap->m_Switch);
					}
					if(pTilemap->m_Tele >= 0)
						PhysicsData.insert(pTilemap->m_Tele);
					if(pTilemap->m_Speedup >= 0)
						PhysicsData.insert(pTilemap->m_Speedup);
					if(pTilemap->m_Tune >= 0)
						PhysicsData.insert(pTilemap->m_Tune);
				}
				else if(pLayer->m_Type == LAYERTYPE_QUADS)
				{
					const CMapItemLayerQuads *pQuads = reinterpret_cast<const CMapItemLayerQuads *>(pLayer);
					char aName[12] = "";
					if(pQuads->m_Version >= 2)
						IntsToStr(pQuads->m_aName, std::size(pQuads->m_aName), aName, sizeof(aName));
					if(str_startswith_nocase(aName, "QFr") || str_startswith_nocase(aName, "QHook") ||
						str_startswith_nocase(aName, "QUnhook") || str_startswith_nocase(aName, "QDeath"))
						MovingQuadData.insert(pQuads->m_Data);
				}
			}
		}
		for(int Index : ChangedData)
		{
			if(EntityData.count(Index) != 0)
			{
				Result.m_Ok = true;
				Result.m_IneligibleReason = "game/front/switch layer changed (entities would change)";
				return;
			}
		}

		// settings changed?
		int InfoStart = 0, InfoNum = 0;
		pStaged->GetType(MAPITEMTYPE_INFO, &InfoStart, &InfoNum);
		for(int i = InfoStart; i < InfoStart + InfoNum; i++)
		{
			int ItemId = -1;
			const CMapItemInfoSettings *pInfo = static_cast<const CMapItemInfoSettings *>(pStaged->GetItem(i, nullptr, &ItemId));
			if(pInfo != nullptr && ItemId == 0 && pStaged->GetItemSize(i) >= (int)sizeof(CMapItemInfoSettings) &&
				pInfo->m_Settings >= 0 && ChangedData.count(pInfo->m_Settings) != 0)
				Result.m_SettingsChanged = true;
		}
		for(int ItemIndex : Result.m_Diff.m_vChangedItems)
		{
			int TypeId = -1;
			pStaged->GetItem(ItemIndex, &TypeId, nullptr);
			if(TypeId == MAPITEMTYPE_INFO)
				Result.m_SettingsChanged = true;
		}

		// decompress the changed physics/moving-quad blocks here, and build the staged
		// collision (door/tele/switch indices, moving quads) in the background
		bool NeedCollision = false;
		for(int Index : ChangedData)
			if(PhysicsData.count(Index) != 0 || MovingQuadData.count(Index) != 0)
				NeedCollision = true;
		for(int ItemIndex : Result.m_Diff.m_vChangedItems)
		{
			int TypeId = -1;
			pStaged->GetItem(ItemIndex, &TypeId, nullptr);
			if(TypeId == MAPITEMTYPE_GROUP || TypeId == MAPITEMTYPE_LAYER ||
				TypeId == MAPITEMTYPE_ENVELOPE || TypeId == MAPITEMTYPE_ENVPOINTS)
				NeedCollision = true;
		}
		if(m_Cancelled)
			return;
		if(NeedCollision)
		{
			// quad data is read swapped; collision init reads it through the layers
			Result.m_StagedCollision.Init(&StagedLayers);
			Result.m_CollisionBuilt = true;
		}
		else
		{
			for(int Index : ChangedData)
			{
				if(m_Cancelled)
					return;
				if(Index >= 0 && Index < pStaged->NumData() && pStaged->GetDataSize(Index) > 0 &&
					PhysicsData.count(Index) != 0 && pStaged->GetData(Index) == nullptr)
				{
					Fail("a changed physics block could not be decompressed");
					return;
				}
			}
		}

		Result.m_Eligible = true;
		Result.m_Ok = true;
		Result.m_PrepareMs = (time_get() - Start) * 1000 / time_freq();
	}
};

struct SCleanupJob : public IJob
{
	CCollision m_Collision;
	void Run() override { m_Collision.Unload(); }
};

struct SServerStagedState
{
	IGameServer::SStagedMapPrepare m_Prepare;
	std::shared_ptr<SServerPrepareJob> m_pJob;
	bool m_Failed = false;
	bool m_Applied = false;
};

SServerStagedState *StateOf(std::shared_ptr<void> &Slot)
{
	return Slot ? static_cast<SServerStagedState *>(Slot.get()) : nullptr;
}

} // namespace

void CGameContext::StartStagedMapPrepare(const SStagedMapPrepare &Prepare, std::vector<uint8_t> vNewMap, std::vector<uint8_t> vBaseMap)
{
	SServerStagedState *pOld = StateOf(m_pStagedMapState);
	if(pOld != nullptr && pOld->m_pJob)
		pOld->m_pJob->Abort(); // queued stale prepares are skipped by the pool
	m_pStagedMapState = std::make_shared<SServerStagedState>();
	SServerStagedState &State = *StateOf(m_pStagedMapState);
	State.m_Prepare = Prepare;
	auto pJob = std::make_shared<SServerPrepareJob>();
	pJob->m_Prepare = Prepare;
	pJob->m_vNewMap = std::move(vNewMap);
	pJob->m_vBaseMap = std::move(vBaseMap);
	pJob->m_pStorage = Storage();
	State.m_pJob = pJob;
	Engine()->AddJob(pJob);
	log_info("server/staged", "staged map swap %u: preparing '%s' in the background (old map keeps simulating)", Prepare.m_Id, Prepare.m_MapName.c_str());
}

IGameServer::EStagedPrepareState CGameContext::StagedMapPrepareState(uint32_t Id, const SHA256_DIGEST &NewSha256)
{
	SServerStagedState *pState = StateOf(m_pStagedMapState);
	if(pState == nullptr || pState->m_Prepare.m_Id != Id || pState->m_Prepare.m_NewSha256 != NewSha256 || pState->m_Failed)
		return EStagedPrepareState::NONE;
	if(pState->m_Applied)
		return EStagedPrepareState::READY;
	if(!pState->m_pJob || pState->m_pJob->State() != IJob::STATE_DONE)
		return EStagedPrepareState::PREPARING;
	if(!pState->m_pJob->m_Result.m_Ok)
	{
		log_warn("server/staged", "staged map swap %u: server preparation failed (%s), falling back to a reload",
			Id, pState->m_pJob->m_Result.m_Error.c_str());
		pState->m_Failed = true;
		return EStagedPrepareState::NONE;
	}
	return EStagedPrepareState::READY;
}

bool CGameContext::ApplyStagedMapInstant(const SStagedMapPrepare &Prepare)
{
	SServerStagedState *pState = StateOf(m_pStagedMapState);
	if(pState == nullptr || pState->m_Prepare.m_Id != Prepare.m_Id || pState->m_Prepare.m_NewSha256 != Prepare.m_NewSha256)
		return false;
	if(pState->m_Applied)
		return Map() != nullptr && Map()->IsLoaded() && Map()->Sha256() == Prepare.m_NewSha256;
	if(StagedMapPrepareState(Prepare.m_Id, Prepare.m_NewSha256) != EStagedPrepareState::READY)
		return false;
	SServerPrepareResult &Result = pState->m_pJob->m_Result;
	if(!Result.m_Eligible)
	{
		log_info("server/staged", "staged map swap %u: no instant server swap (%s), using the reload path",
			Prepare.m_Id, Result.m_IneligibleReason.c_str());
		return false;
	}
	if(Map() == nullptr || !Map()->IsLoaded() || Map()->Sha256() != Prepare.m_BaseSha256)
		return false;

	const int64_t SwapStart = time_get();
	if(!Map()->AdoptStagedInPlace(std::move(Result.m_pStagedMap), Result.m_Diff.m_vChangedData, Result.m_Diff.m_vChangedItems))
	{
		log_warn("server/staged", "staged map swap %u: in-place adopt failed, using the reload path", Prepare.m_Id);
		pState->m_Failed = true;
		return false;
	}
	m_Layers.Init(Map(), false, false);
	auto pCleanup = std::make_shared<SCleanupJob>();
	if(Result.m_CollisionBuilt)
	{
		m_Collision.Swap(Result.m_StagedCollision);
		pCleanup->m_Collision.Swap(Result.m_StagedCollision); // old collision, freed in background
	}
	m_Collision.RefreshPointers(&m_Layers);
	Engine()->AddJob(pCleanup);

	m_MapBugs = CMapBugs::Create(Map()->BaseName(), Map()->Size(), Map()->Sha256());
	if(Result.m_SettingsChanged)
	{
		ConfigManager()->ResetGameSettings();
		LoadMapSettings();
		SendTuningParams(-1, 0);
	}
	pState->m_Applied = true;
	log_info("server/staged", "staged map swap %u: swapped to '%s' instantly in %lld ms (prepared in background in %lld ms, %zu changed blocks, players/world/tick continue, no rejoin)",
		Prepare.m_Id, Prepare.m_MapName.c_str(),
		(long long)((time_get() - SwapStart) * 1000 / time_freq()),
		(long long)Result.m_PrepareMs, Result.m_Diff.m_vChangedData.size());
	return true;
}

void CGameContext::AbortStagedMapPrepare(uint32_t Id)
{
	SServerStagedState *pState = StateOf(m_pStagedMapState);
	if(pState == nullptr)
		return;
	if(Id != 0 && pState->m_Prepare.m_Id != Id)
		return;
	if(pState->m_pJob)
		pState->m_pJob->Abort();
	pState->m_Failed = true;
}
