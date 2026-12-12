/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
// TexStudio: staged map swap, client side.
//
// The old map keeps playing while the new one is prepared beside it:
//  - a background job assembles + verifies (SHA256/CRC) the new standard .map from the
//    changed blocks (or finds it on disk), diffs it against the running map, loads it with
//    a second map object, decompresses only the changed data blocks (all of them, in
//    parallel, for a structural change), computes tile skip for changed layers, builds a
//    staged collision when physics/moving quads changed and hashes changed images;
//  - the main thread then prebuilds, a few ms per frame, the changed image textures, the
//    changed render layers and the changed sounds (for a structural change: whole new
//    background/foreground renderers beside the live ones);
//  - only then does the client reply READY, so the swap itself is an in-place adopt of the
//    changed blocks (structure identical) or a pointer flip to the prebuilt map (structural),
//    with no decompression, no layer build and no texture upload on the swap frame.
#include "gameclient.h"

#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/graphics.h>
#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/shared/editor_protocol.h>
#include <engine/shared/jobs.h>
#include <engine/sound.h>
#include <engine/storage.h>

#include <game/collision.h>
#include <game/layers.h>
#include <game/map/map_renderer.h>
#include <game/mapitems.h>

#include <algorithm>
#include <atomic>
#include <set>
#include <thread>
#include <utility>

#include <zlib.h> // crc32

namespace
{

using namespace EditorProtocol;

std::string DownloadedFilename(const std::string &MapName, const SHA256_DIGEST &Sha256, int Crc, bool Temp)
{
	char aSuffix[32];
	if(Temp)
		IStorage::FormatTmpPath(aSuffix, sizeof(aSuffix), "");
	else
		str_copy(aSuffix, ".map");
	char aBuf[IO_MAX_PATH_LENGTH];
	if(Crc == 0 && Sha256 != SHA256_DIGEST{})
	{
		char aSha256[SHA256_MAXSTRSIZE];
		sha256_str(Sha256, aSha256, sizeof(aSha256));
		str_format(aBuf, sizeof(aBuf), "downloadedmaps/%s_%s%s", MapName.c_str(), aSha256, aSuffix);
	}
	else if(Sha256 != SHA256_DIGEST{})
	{
		char aSha256[SHA256_MAXSTRSIZE];
		sha256_str(Sha256, aSha256, sizeof(aSha256));
		str_format(aBuf, sizeof(aBuf), "downloadedmaps/%s_%s%s", MapName.c_str(), aSha256, aSuffix);
	}
	else
	{
		str_format(aBuf, sizeof(aBuf), "downloadedmaps/%s_%08x%s", MapName.c_str(), Crc, aSuffix);
	}
	return aBuf;
}

bool ReadFileVec(IStorage *pStorage, const std::string &Path, int Type, std::vector<uint8_t> &vOut)
{
	void *pData = nullptr;
	unsigned Size = 0;
	if(!pStorage->ReadFile(Path.c_str(), Type, &pData, &Size) || pData == nullptr)
		return false;
	vOut.assign(static_cast<uint8_t *>(pData), static_cast<uint8_t *>(pData) + Size);
	free(pData);
	return true;
}

bool MatchesMap(const std::vector<uint8_t> &vData, int Size, const SHA256_DIGEST &Sha256)
{
	return (int)vData.size() == Size && sha256(vData.data(), vData.size()) == Sha256;
}

// Find a map file by size + SHA256: downloaded maps, the maps folder, the co-create copies
// and (for the base) the live map path. Runs on a background thread.
bool FindMapFile(IStorage *pStorage, const std::string &MapName, int Size, const SHA256_DIGEST &Sha256,
	const std::string &ExtraPath, std::vector<uint8_t> &vOut, std::string *pFoundPath, int *pFoundType)
{
	const auto Try = [&](const std::string &Path, int Type) {
		if(!vOut.empty())
			return;
		std::vector<uint8_t> vData;
		if(ReadFileVec(pStorage, Path, Type, vData) && MatchesMap(vData, Size, Sha256))
		{
			vOut = std::move(vData);
			if(pFoundPath != nullptr)
				*pFoundPath = Path;
			if(pFoundType != nullptr)
				*pFoundType = Type;
		}
	};
	Try(DownloadedFilename(MapName, Sha256, 0, false), IStorage::TYPE_SAVE);
	Try("maps/" + MapName + ".map", IStorage::TYPE_ALL);
	if(!ExtraPath.empty())
	{
		Try(ExtraPath, IStorage::TYPE_ALL);
		Try(ExtraPath, IStorage::TYPE_SAVE);
	}
	if(vOut.empty())
	{
		std::vector<std::string> vFiles;
		pStorage->ListDirectory(IStorage::TYPE_SAVE, "editor_collab", [](const char *pName, int IsDir, int StorageType, void *pUser) {
			if(!IsDir && str_endswith(pName, ".map"))
				static_cast<std::vector<std::string> *>(pUser)->push_back(std::string("editor_collab/") + pName);
			return 0;
		}, &vFiles);
		for(const std::string &File : vFiles)
			Try(File, IStorage::TYPE_SAVE);
	}
	return !vOut.empty();
}

bool WriteDownloadedMap(IStorage *pStorage, const std::string &MapName, const SHA256_DIGEST &Sha256, int Crc,
	const std::vector<uint8_t> &vData, std::string &TargetPath)
{
	pStorage->CreateFolder("downloadedmaps", IStorage::TYPE_SAVE);
	TargetPath = DownloadedFilename(MapName, Sha256, Crc, false);
	const std::string TempPath = DownloadedFilename(MapName, Sha256, Crc, true);
	bool Written = false;
	if(IOHANDLE File = pStorage->OpenFile(TempPath.c_str(), IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		Written = io_write(File, vData.data(), vData.size()) == vData.size();
		Written = io_close(File) == 0 && Written;
	}
	if(Written)
		Written = pStorage->RenameFile(TempPath.c_str(), TargetPath.c_str(), IStorage::TYPE_SAVE);
	return Written;
}

struct SImagePlan
{
	int m_Index = -1;
	int m_Usage = 0; // 1 tile, 2 quad (like CMapImages::OnMapLoadImpl)
	int m_LoadFlag = 0;
	uint64_t m_Key = 0;
	bool m_External = false;
	bool m_Valid = false;
	std::string m_Name;
	std::string m_Path; // external: mapres/<name>.png
	int m_Width = 0;
	int m_Height = 0;
	int m_DataIndex = -1;
	int m_NameIndex = -1;
};

struct SSoundPlan
{
	int m_Index = -1;
	bool m_External = false;
	bool m_Valid = false;
	uint64_t m_Key = 0; // TexStudio: sound identity, for donor reuse of unchanged sounds
	std::string m_Name;
	int m_DataIndex = -1;
	int m_NameIndex = -1;
};

struct SPrepareResult
{
	bool m_Ok = false;
	bool m_NotOnDisk = false; // disk check only: wait for the payload instead
	std::string m_Error;
	std::unique_ptr<IMap> m_pStagedMap;
	CLayers m_StagedLayers;
	CCollision m_StagedCollision;
	bool m_CollisionBuilt = false;
	SDatafileDiff m_Diff;
	std::vector<SImagePlan> m_vImagePlans; // by image index, only filled entries are valid plans
	std::vector<SSoundPlan> m_vSoundPlans;
	int m_ImageCount = 0;
	int m_SoundCount = 0;
	int64_t m_AssembleMs = 0;
	int64_t m_DecompressMs = 0;
};

struct SPrepareJob : public IJob
{
	IGameClient::SStagedMapPreload m_Preload;
	std::vector<uint8_t> m_vPayload; // empty: disk check only
	IStorage *m_pStorage = nullptr;
	std::string m_LiveMapPath;
	int m_TextureLoadFlags = 0;
	bool m_HasTextureArrays = false;
	bool m_Sixup = false;
	std::atomic<bool> m_Cancelled{false};
	SPrepareResult m_Result;

	SPrepareJob() { Abortable(true); }
	bool Abort() override
	{
		m_Cancelled = true;
		return IJob::Abort();
	}
	void Run() override;
};

int ImageLoadFlag(int Usage, int TextureLoadFlags, bool HasTextureArrays)
{
	return (((Usage & 1) != 0) ? TextureLoadFlags : 0) |
	       (((Usage & 2) != 0) ? 0 : (HasTextureArrays ? IGraphics::TEXLOAD_NO_2D_TEXTURE : 0));
}

void SPrepareJob::Run()
{
	if(m_Cancelled)
		return;
	const int64_t Start = time_get();
	SPrepareResult &Result = m_Result;
	const auto Fail = [&](const char *pError) {
		Result.m_Ok = false;
		Result.m_Error = pError;
	};

	// 1. the new map bytes: from disk (the host who just saved it) or assembled from the payload
	std::vector<uint8_t> vNew;
	std::string NewPath;
	int NewPathType = IStorage::TYPE_SAVE;
	const bool HavePayload = !m_vPayload.empty();
	if(!HavePayload)
	{
		if(!FindMapFile(m_pStorage, m_Preload.m_MapName, m_Preload.m_NewSize, m_Preload.m_NewSha256, "", vNew, &NewPath, &NewPathType))
		{
			Result.m_NotOnDisk = true;
			Fail("new map not on disk yet");
			return;
		}
	}
	if(m_Cancelled)
		return;

	// 2. the base map bytes (for assembly and for the diff)
	std::vector<uint8_t> vBase;
	if(!FindMapFile(m_pStorage, m_Preload.m_MapName, m_Preload.m_BaseSize, m_Preload.m_BaseSha256, m_LiveMapPath, vBase, nullptr, nullptr))
	{
		Fail("base map file not found on disk");
		return;
	}
	if(m_Cancelled)
		return;

	if(HavePayload)
	{
		CEditorUnpacker Unpacker(m_vPayload.data(), m_vPayload.size());
		if(!ReadChangedBlocks(Unpacker, vBase.data(), vBase.size(), vNew) ||
			(int)vNew.size() != m_Preload.m_NewSize ||
			sha256(vNew.data(), vNew.size()) != m_Preload.m_NewSha256 ||
			(int)crc32(0, vNew.data(), vNew.size()) != m_Preload.m_NewCrc)
		{
			Fail("assembled map failed SHA256/CRC verification");
			return;
		}
		if(!WriteDownloadedMap(m_pStorage, m_Preload.m_MapName, m_Preload.m_NewSha256, m_Preload.m_NewCrc, vNew, NewPath))
		{
			Fail("could not write the assembled map to downloadedmaps");
			return;
		}
		NewPathType = IStorage::TYPE_SAVE;
	}
	else
	{
		// keep a downloaded-maps copy for the normal-load fallback and future base lookups
		std::string TargetPath;
		if(WriteDownloadedMap(m_pStorage, m_Preload.m_MapName, m_Preload.m_NewSha256, m_Preload.m_NewCrc, vNew, TargetPath))
		{
			NewPath = TargetPath;
			NewPathType = IStorage::TYPE_SAVE;
		}
	}
	Result.m_AssembleMs = (time_get() - Start) * 1000 / time_freq();
	if(m_Cancelled)
		return;

	// 3. diff against the running map
	if(m_Cancelled)
		return;
	if(!DiffDatafiles(vBase.data(), vBase.size(), vNew.data(), vNew.size(), Result.m_Diff))
	{
		Fail("could not diff the staged map against the running map");
		return;
	}
	vBase.clear();
	vBase.shrink_to_fit();
	vNew.clear();
	vNew.shrink_to_fit();
	m_vPayload.clear();
	m_vPayload.shrink_to_fit();

	// 4. load the staged map beside the live one (validates items, registers tile processors)
	if(m_Cancelled)
		return;
	Result.m_pStagedMap = CreateMap();
	if(!Result.m_pStagedMap->Load(m_Preload.m_MapName.c_str(), m_pStorage, NewPath.c_str(), NewPathType) ||
		Result.m_pStagedMap->Sha256() != m_Preload.m_NewSha256 ||
		(int)Result.m_pStagedMap->Crc() != m_Preload.m_NewCrc ||
		Result.m_pStagedMap->Size() != m_Preload.m_NewSize)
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

	// which data blocks are read swapped (quad and sound-source data), which are physics,
	// and which layers are visual tile layers (tile skip)
	std::set<int> SwappedData;
	std::set<int> PhysicsData;
	std::set<int> MovingQuadData;
	std::vector<std::pair<int, int>> vVisualTileLayers; // (group, layer) with changed data, or all if structural
	const std::set<int> ChangedData(Result.m_Diff.m_vChangedData.begin(), Result.m_Diff.m_vChangedData.end());
	const bool Structural = !Result.m_Diff.m_StructureSame;
	for(int g = 0; g < StagedLayers.NumGroups(); g++)
	{
		const CMapItemGroup *pGroup = StagedLayers.GetGroup(g);
		for(int l = 0; l < pGroup->m_NumLayers; l++)
		{
			const CMapItemLayer *pLayer = StagedLayers.GetLayer(pGroup->m_StartLayer + l);
			if(pLayer->m_Type == LAYERTYPE_TILES)
			{
				const CMapItemLayerTilemap *pTilemap = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
				const bool Physics = (pTilemap->m_Flags & (TILESLAYERFLAG_GAME | TILESLAYERFLAG_TELE | TILESLAYERFLAG_SPEEDUP | TILESLAYERFLAG_FRONT | TILESLAYERFLAG_SWITCH | TILESLAYERFLAG_TUNE)) != 0;
				if(pTilemap->m_Flags & TILESLAYERFLAG_GAME)
					PhysicsData.insert(pTilemap->m_Data);
				if(pTilemap->m_Tele >= 0)
					PhysicsData.insert(pTilemap->m_Tele);
				if(pTilemap->m_Speedup >= 0)
					PhysicsData.insert(pTilemap->m_Speedup);
				if(pTilemap->m_Front >= 0)
					PhysicsData.insert(pTilemap->m_Front);
				if(pTilemap->m_Switch >= 0)
					PhysicsData.insert(pTilemap->m_Switch);
				if(pTilemap->m_Tune >= 0)
					PhysicsData.insert(pTilemap->m_Tune);
				const bool Visual = (pTilemap->m_Flags & (TILESLAYERFLAG_TELE | TILESLAYERFLAG_SPEEDUP | TILESLAYERFLAG_FRONT | TILESLAYERFLAG_SWITCH | TILESLAYERFLAG_TUNE)) == 0;
				if(Visual && (Structural || ChangedData.count(pTilemap->m_Data) != 0))
					vVisualTileLayers.emplace_back(g, l);
				(void)Physics;
			}
			else if(pLayer->m_Type == LAYERTYPE_QUADS)
			{
				const CMapItemLayerQuads *pQuads = reinterpret_cast<const CMapItemLayerQuads *>(pLayer);
				SwappedData.insert(pQuads->m_Data);
				char aName[12] = "";
				if(pQuads->m_Version >= 2)
					IntsToStr(pQuads->m_aName, std::size(pQuads->m_aName), aName, sizeof(aName));
				if(str_startswith_nocase(aName, "QFr") || str_startswith_nocase(aName, "QHook") ||
					str_startswith_nocase(aName, "QUnhook") || str_startswith_nocase(aName, "QDeath"))
					MovingQuadData.insert(pQuads->m_Data);
			}
			else if(pLayer->m_Type == LAYERTYPE_SOUNDS)
			{
				const CMapItemLayerSounds *pSounds = reinterpret_cast<const CMapItemLayerSounds *>(pLayer);
				SwappedData.insert(pSounds->m_Data);
			}
		}
	}

	// 5. decompress: changed blocks only, or everything (in parallel) for a structural change
	const int64_t DecompressStart = time_get();
	const auto LoadBlock = [&](IMap *pMap, int Index) {
		if(Index < 0 || Index >= pMap->NumData() || pMap->GetDataSize(Index) == 0)
			return true;
		void *pData = SwappedData.count(Index) != 0 ? pMap->GetDataSwapped(Index) : pMap->GetData(Index);
		return pData != nullptr;
	};
	if(!Structural)
	{
		for(int Index : Result.m_Diff.m_vChangedData)
		{
			if(m_Cancelled)
				return;
			if(!LoadBlock(pStaged, Index))
			{
				Fail("a changed data block could not be decompressed");
				return;
			}
		}
	}
	else
	{
		const int NumData = pStaged->NumData();
		const int NumThreads = std::clamp((int)std::thread::hardware_concurrency(), 1, 4);
		std::atomic<bool> LoadFailed{false};
		std::vector<std::vector<std::pair<int, std::pair<void *, int>>>> vvLoaded(NumThreads);
		std::vector<std::thread> vThreads;
		for(int t = 0; t < NumThreads; t++)
		{
			vThreads.emplace_back([&, t]() {
				std::unique_ptr<IMap> pReader = CreateMap();
				if(!pReader->Load(m_Preload.m_MapName.c_str(), m_pStorage, NewPath.c_str(), NewPathType))
				{
					LoadFailed = true;
					return;
				}
				for(int Index = t; Index < NumData && !m_Cancelled; Index += NumThreads)
				{
					if(!LoadBlock(pReader.get(), Index))
					{
						LoadFailed = true;
						continue;
					}
					int Size = 0;
					void *pData = pReader->TakeLoadedData(Index, &Size);
					if(pData != nullptr)
						vvLoaded[t].emplace_back(Index, std::make_pair(pData, Size));
				}
			});
		}
		for(std::thread &Thread : vThreads)
			Thread.join();
		if(m_Cancelled)
		{
			for(auto &vLoaded : vvLoaded)
				for(auto &[Index, Data] : vLoaded)
					free(Data.first);
			return;
		}
		if(LoadFailed)
		{
			for(auto &vLoaded : vvLoaded)
				for(auto &[Index, Data] : vLoaded)
					free(Data.first);
			Fail("a data block could not be decompressed");
			return;
		}
		for(auto &vLoaded : vvLoaded)
			for(auto &[Index, Data] : vLoaded)
				pStaged->SetLoadedData(Index, Data.first, Data.second);
	}

	if(m_Cancelled)
		return;
	// tile skip for the layers whose tiles are new (mutates the staged tile buffers)
	for(const auto &[Group, Layer] : vVisualTileLayers)
		StagedLayers.InitTilemapSkipLayer(Group, Layer);

	// 6. staged collision when physics, moving quads or envelopes changed (or structural):
	// decompresses the physics blocks here, on the background thread, never at swap time
	bool NeedCollision = Structural;
	if(!NeedCollision)
	{
		for(int Index : Result.m_Diff.m_vChangedData)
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
	}
	if(m_Cancelled)
		return;
	if(NeedCollision)
	{
		Result.m_StagedCollision.Init(&StagedLayers);
		Result.m_CollisionBuilt = true;
	}
	Result.m_DecompressMs = (time_get() - DecompressStart) * 1000 / time_freq();
	if(m_Cancelled)
		return;

	if(m_Cancelled)
		return;
	// 7. image/sound plans (keys hashed here so the main thread only uploads)
	int ImageStart = 0;
	pStaged->GetType(MAPITEMTYPE_IMAGE, &ImageStart, &Result.m_ImageCount);
	Result.m_ImageCount = std::clamp(Result.m_ImageCount, 0, (int)MAX_MAPIMAGES);
	Result.m_vImagePlans.resize(Result.m_ImageCount);
	std::vector<int> vImageUsage(Result.m_ImageCount, 0);
	for(int g = 0; g < StagedLayers.NumGroups(); g++)
	{
		const CMapItemGroup *pGroup = StagedLayers.GetGroup(g);
		for(int l = 0; l < pGroup->m_NumLayers; l++)
		{
			const CMapItemLayer *pLayer = StagedLayers.GetLayer(pGroup->m_StartLayer + l);
			if(pLayer->m_Type == LAYERTYPE_TILES)
			{
				const int Image = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer)->m_Image;
				if(Image >= 0 && Image < Result.m_ImageCount)
					vImageUsage[Image] |= 1;
			}
			else if(pLayer->m_Type == LAYERTYPE_QUADS)
			{
				const int Image = reinterpret_cast<const CMapItemLayerQuads *>(pLayer)->m_Image;
				if(Image >= 0 && Image < Result.m_ImageCount)
					vImageUsage[Image] |= 2;
			}
		}
	}
	const std::set<int> ChangedItems(Result.m_Diff.m_vChangedItems.begin(), Result.m_Diff.m_vChangedItems.end());
	for(int i = 0; i < Result.m_ImageCount; i++)
	{
		const CMapItemImage_v2 *pImg = static_cast<const CMapItemImage_v2 *>(pStaged->GetItem(ImageStart + i));
		SImagePlan &Plan = Result.m_vImagePlans[i];
		Plan.m_Index = i;
		Plan.m_Usage = vImageUsage[i];
		Plan.m_LoadFlag = ImageLoadFlag(Plan.m_Usage, m_TextureLoadFlags, m_HasTextureArrays);
		Plan.m_External = pImg->m_External != 0;
		Plan.m_Width = pImg->m_Width;
		Plan.m_Height = pImg->m_Height;
		Plan.m_DataIndex = pImg->m_ImageData;
		Plan.m_NameIndex = pImg->m_ImageName;
		const bool Changed = Structural || ChangedItems.count(ImageStart + i) != 0 ||
			ChangedData.count(pImg->m_ImageData) != 0 || ChangedData.count(pImg->m_ImageName) != 0;
		if(Plan.m_Usage == 0 || !Changed)
			continue; // unused, or unchanged: the live texture stays (key not needed)
		const char *pName = pStaged->GetDataString(pImg->m_ImageName);
		if(pName == nullptr || pName[0] == '\0')
		{
			if(Plan.m_External)
				continue;
			pName = "(error)";
		}
		if(pImg->m_Version > 1 && pImg->m_MustBe1 != 1)
			continue;
		Plan.m_Name = pName;
		if(Plan.m_External)
		{
			bool Translated = false;
			if(m_Sixup)
			{
				Translated = !str_comp(pName, "grass_doodads") || !str_comp(pName, "grass_main") ||
					     !str_comp(pName, "winter_main") || !str_comp(pName, "generic_shadows") ||
					     !str_comp(pName, "generic_unhookable") || !str_comp(pName, "easter");
			}
			char aPath[IO_MAX_PATH_LENGTH];
			str_format(aPath, sizeof(aPath), "mapres/%s%s.png", pName, Translated ? "_0.7" : "");
			Plan.m_Path = aPath;
			Plan.m_Key = CMapImages::StagedExternalTextureKey(aPath, Plan.m_LoadFlag);
			Plan.m_Valid = true;
		}
		else
		{
			if(pImg->m_Width <= 0 || pImg->m_Height <= 0)
				continue;
			const size_t DataSize = (size_t)pImg->m_Width * pImg->m_Height * 4;
			void *pData = pStaged->GetData(pImg->m_ImageData);
			if(pData == nullptr || (size_t)pStaged->GetDataSize(pImg->m_ImageData) < DataSize)
				continue;
			Plan.m_Key = CMapImages::StagedEmbeddedTextureKey(pImg->m_Width, pImg->m_Height, Plan.m_LoadFlag, pData, DataSize);
			Plan.m_Valid = true;
		}
	}

	int SoundStart = 0;
	pStaged->GetType(MAPITEMTYPE_SOUND, &SoundStart, &Result.m_SoundCount);
	Result.m_SoundCount = std::clamp(Result.m_SoundCount, 0, (int)MAX_MAPSOUNDS);
	Result.m_vSoundPlans.resize(Result.m_SoundCount);
	for(int i = 0; i < Result.m_SoundCount; i++)
	{
		const CMapItemSound *pSound = static_cast<const CMapItemSound *>(pStaged->GetItem(SoundStart + i));
		SSoundPlan &Plan = Result.m_vSoundPlans[i];
		Plan.m_Index = i;
		Plan.m_External = pSound->m_External != 0;
		Plan.m_DataIndex = pSound->m_SoundData;
		Plan.m_NameIndex = pSound->m_SoundName;
		const bool Changed = Structural || ChangedItems.count(SoundStart + i) != 0 ||
			ChangedData.count(pSound->m_SoundData) != 0 || ChangedData.count(pSound->m_SoundName) != 0;
		if(!Changed)
			continue;
		const char *pName = pStaged->GetDataString(pSound->m_SoundName);
		if(pName == nullptr || pName[0] == '\0')
		{
			if(Plan.m_External)
				continue;
			pName = "(error)";
		}
		Plan.m_Name = pName;
		Plan.m_Valid = true;
	}
	// TexStudio: identity of every sound in the new map. On a structural save
	// every sound counted as "changed" and was re-decoded + restarted; with the
	// key, an unchanged sound reuses the live sample and keeps playing.
	for(int i = 0; i < Result.m_SoundCount; i++)
		Result.m_vSoundPlans[i].m_Key = CMapSounds::ComputeKey(pStaged, static_cast<const CMapItemSound *>(pStaged->GetItem(SoundStart + i)));

	Result.m_Ok = true;
}

struct SCleanupJob : public IJob
{
	std::unique_ptr<IMap> m_pMap;
	CCollision m_Collision;
	std::vector<std::unique_ptr<CRenderLayer>> m_vpLayers;
	CMapRenderer m_Background;
	CMapRenderer m_Foreground;
	void Run() override
	{
		m_vpLayers.clear();
		m_Background.Clear();
		m_Foreground.Clear();
		m_Collision.Unload();
		m_pMap.reset();
	}
};

// IMapImages view for prebuilt layers: prepared textures where there are any, the live
// textures otherwise (entities/overlays always come from the live component). Render
// layers are rebound to the live component at swap time, so this adapter is temporary.
struct SStagedImages : public IMapImages
{
	CMapImages *m_pLive = nullptr;
	const std::vector<std::optional<IGraphics::CTextureHandle>> *m_pPrepared = nullptr;
	int m_Count = 0;
	IGraphics::CTextureHandle Get(int Index) const override
	{
		if(m_pPrepared != nullptr && Index >= 0 && Index < (int)m_pPrepared->size() && (*m_pPrepared)[Index].has_value())
			return (*m_pPrepared)[Index].value();
		if(Index >= 0 && Index < m_Count && Index < m_pLive->Num())
			return m_pLive->Get(Index);
		return IGraphics::CTextureHandle();
	}
	int Num() const override { return m_Count; }
	IGraphics::CTextureHandle GetEntities(EMapImageEntityLayerType Type) override { return m_pLive->GetEntities(Type); }
	IGraphics::CTextureHandle GetSpeedupArrow() override { return m_pLive->GetSpeedupArrow(); }
	IGraphics::CTextureHandle GetTuneColors() override { return m_pLive->GetTuneColors(); }
	IGraphics::CTextureHandle GetOverlayBottom() override { return m_pLive->GetOverlayBottom(); }
	IGraphics::CTextureHandle GetOverlayTop() override { return m_pLive->GetOverlayTop(); }
	IGraphics::CTextureHandle GetOverlayCenter() override { return m_pLive->GetOverlayCenter(); }
};

struct SStagedState
{
	enum class EPhase
	{
		WAIT_PAYLOAD,
		JOB,
		MAIN_PREPARE,
		READY,
		FAILED,
		APPLIED,
	};
	IGameClient::SStagedMapPreload m_Preload;
	EPhase m_Phase = EPhase::WAIT_PAYLOAD;
	std::vector<uint8_t> m_vPayload;
	bool m_PayloadStored = false;
	std::shared_ptr<SPrepareJob> m_pJob;
	std::unique_ptr<SPrepareResult> m_pResult;
	SHA256_DIGEST m_LiveBaseSha256 = {};
	int64_t m_StartTime = 0;

	// main-thread preparation plan
	bool m_PlanBuilt = false;
	std::vector<int> m_vImageQueue;
	std::vector<int> m_vSoundQueue;
	struct SLayerWork
	{
		int m_Group = 0;
		int m_Layer = 0;
		bool m_Foreground = false;
	};
	std::vector<SLayerWork> m_vLayerQueue;
	std::vector<std::optional<IGraphics::CTextureHandle>> m_vPreparedTextures;
	std::vector<uint64_t> m_vPreparedTextureKeys;
	std::vector<int> m_vPreparedSounds; // -2 = not prepared, otherwise sample id (-1 = failed)
	std::vector<std::pair<int, int>> m_vAffectedLayers; // (group, layer), changed-only
	std::vector<int> m_vChangedGroups;
	bool m_SettingsChanged = false;
	bool m_EnvelopesChanged = false;
	bool m_SoundQueueChanged = false;
	bool m_AnyTextureAdopted = false;

	struct SPrebuiltLayer
	{
		int m_Group = 0;
		int m_Layer = 0;
		std::unique_ptr<CRenderLayer> m_pBackground;
		std::unique_ptr<CRenderLayer> m_pForeground;
		bool m_HasBackground = false;
		bool m_HasForeground = false;
	};
	std::vector<SPrebuiltLayer> m_vPrebuiltLayers;

	// structural prebuild
	CMapRenderer m_BackgroundRenderer;
	CMapRenderer m_ForegroundRenderer;
	CEnvelopeState m_BackgroundEnv;
	CEnvelopeState m_ForegroundEnv;
	bool m_RenderersBegun = false;
	SStagedImages m_ImagesAdapter;
};

} // namespace

namespace
{

SStagedState *StateOf(CGameClient *pSelf, std::shared_ptr<void> &Slot, bool Create)
{
	if(!Slot && Create)
		Slot = std::make_shared<SStagedState>();
	return Slot ? static_cast<SStagedState *>(Slot.get()) : nullptr;
}

void StartJob(CGameClient *pSelf, SStagedState &State, bool WithPayload)
{
	auto pJob = std::make_shared<SPrepareJob>();
	pJob->m_Preload = State.m_Preload;
	if(WithPayload)
		pJob->m_vPayload = State.m_vPayload;
	pJob->m_pStorage = pSelf->Storage();
	if(pSelf->Map() != nullptr && pSelf->Map()->IsLoaded() && pSelf->Map()->Sha256() == State.m_Preload.m_BaseSha256)
		pJob->m_LiveMapPath = pSelf->Map()->Path();
	pJob->m_TextureLoadFlags = pSelf->Graphics()->TextureLoadFlags();
	pJob->m_HasTextureArrays = pSelf->Graphics()->HasTextureArraysSupport();
	pJob->m_Sixup = pSelf->Client()->IsSixup();
	State.m_pJob = pJob;
	State.m_Phase = SStagedState::EPhase::JOB;
	pSelf->Engine()->AddJob(pJob);
}

void ResizeSwitchersPreserving(std::vector<SSwitchers> &vSwitchers, int HighestSwitchNumber)
{
	const size_t NewSize = HighestSwitchNumber > 0 ? (size_t)HighestSwitchNumber + 1 : 0;
	const size_t OldSize = vSwitchers.size();
	vSwitchers.resize(NewSize);
	for(size_t i = OldSize; i < NewSize; i++)
	{
		vSwitchers[i].m_Initial = true;
		for(int j = 0; j < NUM_DDRACE_TEAMS; j++)
		{
			vSwitchers[i].m_aStatus[j] = true;
			vSwitchers[i].m_aEndTick[j] = 0;
			vSwitchers[i].m_aType[j] = 0;
			vSwitchers[i].m_aLastUpdateTick[j] = 0;
		}
	}
}

} // namespace

void CGameClient::StartStagedMapPreload(const SStagedMapPreload &Preload)
{
	SStagedState *pOld = StateOf(this, m_pStagedMapState, false);
	if(pOld != nullptr && pOld->m_Preload.m_Id == Preload.m_Id && pOld->m_Preload.m_NewSha256 == Preload.m_NewSha256 &&
		pOld->m_Phase != SStagedState::EPhase::FAILED)
		return; // same staging already running (dummy connection / repeated BEGIN)
	if(pOld != nullptr && pOld->m_pJob)
		pOld->m_pJob->Abort(); // queued stale prepares are skipped by the pool
	// release prepared-but-unused textures/sounds of a superseded staging
	if(pOld != nullptr)
	{
		for(auto &Texture : pOld->m_vPreparedTextures)
			if(Texture.has_value() && Texture->IsValid())
			{
				bool Live = false;
				for(int i = 0; i < m_MapImages.Num(); i++)
					if(m_MapImages.Get(i).IsValid() && m_MapImages.Get(i).Id() == Texture->Id())
						Live = true;
				if(!Live)
					Graphics()->UnloadTexture(&Texture.value());
			}
		for(int Sample : pOld->m_vPreparedSounds)
			if(Sample >= 0)
			{
				bool Live = false;
				for(int i = 0; i < m_MapSounds.Count(); i++)
					if(m_MapSounds.Sample(i) == Sample)
						Live = true;
				if(!Live)
					Sound()->UnloadSample(Sample);
			}
		for(auto &Prebuilt : pOld->m_vPrebuiltLayers)
		{
			if(Prebuilt.m_pBackground)
				Prebuilt.m_pBackground->Unload();
			if(Prebuilt.m_pForeground)
				Prebuilt.m_pForeground->Unload();
		}
		pOld->m_BackgroundRenderer.Clear();
		pOld->m_ForegroundRenderer.Clear();
	}

	m_pStagedMapState = std::make_shared<SStagedState>();
	SStagedState &State = *StateOf(this, m_pStagedMapState, false);
	State.m_Preload = Preload;
	State.m_StartTime = time_get();
	if(Map() != nullptr && Map()->IsLoaded())
		State.m_LiveBaseSha256 = Map()->Sha256();
	log_info("client/staged", "staged map swap %u: preparing '%s' beside the running map", Preload.m_Id, Preload.m_MapName.c_str());
	// TexStudio: "Map reloading..." fades in under the broadcast while the
	// new map is prepared beside the running one (not when just joining).
	if(Client()->State() == IClient::STATE_ONLINE)
		m_Broadcast.ShowMapReloadNotification();
	// the new map may already be on disk (the host who just saved it): check in the
	// background right away; if it is not, the payload assembly takes over when it arrives
	StartJob(this, State, false);
}

void CGameClient::ProvideStagedMapPayload(uint32_t Id, std::vector<uint8_t> vPayload)
{
	SStagedState *pState = StateOf(this, m_pStagedMapState, false);
	if(pState == nullptr || pState->m_Preload.m_Id != Id)
		return;
	if(pState->m_Phase == SStagedState::EPhase::READY || pState->m_Phase == SStagedState::EPhase::APPLIED ||
		pState->m_Phase == SStagedState::EPhase::MAIN_PREPARE)
		return; // already prepared from disk
	pState->m_vPayload = std::move(vPayload);
	pState->m_PayloadStored = true;
	if(pState->m_Phase == SStagedState::EPhase::WAIT_PAYLOAD)
		StartJob(this, *pState, true);
	// if the disk-check job is still running, UpdateStagedMap starts the payload job
	// when that check comes back empty
}

IGameClient::EStagedMapState CGameClient::StagedMapState(uint32_t Id, const SHA256_DIGEST &NewSha256)
{
	SStagedState *pState = StateOf(this, m_pStagedMapState, false);
	if(pState == nullptr || pState->m_Preload.m_Id != Id || pState->m_Preload.m_NewSha256 != NewSha256)
		return EStagedMapState::NONE;
	switch(pState->m_Phase)
	{
	case SStagedState::EPhase::READY:
	case SStagedState::EPhase::APPLIED:
		return EStagedMapState::READY;
	case SStagedState::EPhase::FAILED:
		return EStagedMapState::NONE;
	default:
		return EStagedMapState::PREPARING;
	}
}

void CGameClient::AbortStagedMapPreload(uint32_t Id)
{
	SStagedState *pState = StateOf(this, m_pStagedMapState, false);
	if(pState == nullptr)
		return;
	if(Id != 0 && pState->m_Preload.m_Id != Id)
		return;
	if(pState->m_pJob)
		pState->m_pJob->Abort();
	// a fresh StartStagedMapPreload releases prepared textures/sounds; mark failed so the
	// engine does not reply ready and a later BEGIN starts over
	pState->m_Phase = SStagedState::EPhase::FAILED;
	m_StagedAwaitingConReady = false;
	// TexStudio: no swap is coming from this staging, fade the notification out
	m_Broadcast.HideMapReloadNotification();
}

void CGameClient::UpdateStagedMap()
{
	SStagedState *pState = StateOf(this, m_pStagedMapState, false);
	if(pState == nullptr)
		return;
	SStagedState &State = *pState;

	if(State.m_Phase == SStagedState::EPhase::JOB)
	{
		if(!State.m_pJob || State.m_pJob->State() != IJob::STATE_DONE)
			return;
		SPrepareResult &Result = State.m_pJob->m_Result;
		if(!Result.m_Ok && Result.m_NotOnDisk && State.m_PayloadStored)
		{
			StartJob(this, State, true);
			return;
		}
		if(!Result.m_Ok && Result.m_NotOnDisk && !State.m_PayloadStored)
		{
			State.m_Phase = SStagedState::EPhase::WAIT_PAYLOAD;
			return;
		}
		if(!Result.m_Ok)
		{
			log_warn("client/staged", "staged map swap %u: preparation failed (%s), not ready (normal load at swap)",
				State.m_Preload.m_Id, Result.m_Error.c_str());
			// TexStudio: keep "Map reloading..." up; the normal load at swap
			// (or an abort) is what hides it.
			State.m_Phase = SStagedState::EPhase::FAILED;
			return;
		}
		State.m_pResult = std::make_unique<SPrepareResult>(std::move(Result));
		State.m_pJob = nullptr;
		State.m_Phase = SStagedState::EPhase::MAIN_PREPARE;
		log_info("client/staged", "staged map swap %u: assembled+verified in background (%lld ms, decompress %lld ms, %s, %zu changed blocks, %zu changed items)",
			State.m_Preload.m_Id, (long long)State.m_pResult->m_AssembleMs, (long long)State.m_pResult->m_DecompressMs,
			State.m_pResult->m_Diff.m_StructureSame ? "structure identical" : "structural change",
			State.m_pResult->m_Diff.m_vChangedData.size(), State.m_pResult->m_Diff.m_vChangedItems.size());
	}

	if(State.m_Phase != SStagedState::EPhase::MAIN_PREPARE)
		return;

	SPrepareResult &Result = *State.m_pResult;
	IMap *pStaged = Result.m_pStagedMap.get();
	CLayers &StagedLayers = Result.m_StagedLayers;
	const bool Structural = !Result.m_Diff.m_StructureSame;
	const bool WatchChild = g_Config.m_ClWatchChild != 0;

	if(!State.m_PlanBuilt)
	{
		State.m_PlanBuilt = true;
		State.m_vPreparedTextures.assign(Result.m_ImageCount, std::nullopt);
		State.m_vPreparedTextureKeys.assign(Result.m_ImageCount, 0);
		State.m_vPreparedSounds.assign(Result.m_SoundCount, -2);
		State.m_ImagesAdapter.m_pLive = &m_MapImages;
		State.m_ImagesAdapter.m_pPrepared = &State.m_vPreparedTextures;
		State.m_ImagesAdapter.m_Count = Result.m_ImageCount;

		const std::set<int> ChangedData(Result.m_Diff.m_vChangedData.begin(), Result.m_Diff.m_vChangedData.end());
		const std::set<int> ChangedItems(Result.m_Diff.m_vChangedItems.begin(), Result.m_Diff.m_vChangedItems.end());

		// images: upload the ones with a valid plan whose key differs from the live texture
		if(!WatchChild)
		{
			for(const SImagePlan &Plan : Result.m_vImagePlans)
			{
				if(!Plan.m_Valid)
					continue;
				if(!Structural && Plan.m_Key == m_MapImages.TextureKey(Plan.m_Index) &&
					m_MapImages.Get(Plan.m_Index).IsValid())
					continue; // same pixels already on the GPU
				if(Structural)
				{
					// donor reuse: an unchanged image keeps its live texture, no upload
					bool Donor = false;
					for(int i = 0; i < m_MapImages.Num(); i++)
						if(m_MapImages.TextureKey(i) == Plan.m_Key && m_MapImages.Get(i).IsValid())
						{
							State.m_vPreparedTextures[Plan.m_Index] = m_MapImages.Get(i);
							State.m_vPreparedTextureKeys[Plan.m_Index] = Plan.m_Key;
							Donor = true;
							break;
						}
					if(Donor)
						continue;
				}
				State.m_vImageQueue.push_back(Plan.m_Index);
			}
			for(const SSoundPlan &Plan : Result.m_vSoundPlans)
			{
				if(!Plan.m_Valid || !Sound()->IsSoundEnabled())
					continue;
				// TexStudio: donor reuse (like textures): the same sound is already
				// decoded and maybe playing - keep that sample, do not re-decode it
				// on the main thread and do not restart its voices at the swap.
				int Donor = -1;
				if(Plan.m_Key != 0)
					for(int i = 0; i < m_MapSounds.Count(); i++)
						if(m_MapSounds.Key(i) == Plan.m_Key && m_MapSounds.Sample(i) >= 0)
						{
							Donor = m_MapSounds.Sample(i);
							break;
						}
				if(Donor >= 0)
					State.m_vPreparedSounds[Plan.m_Index] = Donor;
				else
					State.m_vSoundQueue.push_back(Plan.m_Index);
			}
		}

		if(Structural)
		{
			if(!WatchChild)
			{
				State.m_BackgroundEnv = CEnvelopeState(pStaged, m_MapLayersBackground.OnlineOnly());
				State.m_BackgroundEnv.OnInterfacesInit(this);
				State.m_ForegroundEnv = CEnvelopeState(pStaged, m_MapLayersForeground.OnlineOnly());
				State.m_ForegroundEnv.OnInterfacesInit(this);
				State.m_BackgroundRenderer.OnInit(Graphics(), TextRender(), RenderMap());
				State.m_ForegroundRenderer.OnInit(Graphics(), TextRender(), RenderMap());
				// BeginLoad after the texture queue is known; layers read textures through
				// the adapter, so they can be built before every upload finished, but the
				// textured/untextured choice must match the final texture validity: build
				// renderers only after image uploads (see below).
				State.m_RenderersBegun = false;
			}
			State.m_SettingsChanged = true;
			State.m_EnvelopesChanged = true;
			State.m_SoundQueueChanged = true;
		}
		else
		{
			// changed-only: work out which render layers, groups and settings are affected
			std::set<std::pair<int, int>> Affected;
			std::set<int> ChangedGroups;
			int LayerStart = 0, LayerNum = 0;
			pStaged->GetType(MAPITEMTYPE_LAYER, &LayerStart, &LayerNum);
			int GroupStart = 0, GroupNum = 0;
			pStaged->GetType(MAPITEMTYPE_GROUP, &GroupStart, &GroupNum);
			for(int ItemIndex : Result.m_Diff.m_vChangedItems)
			{
				int TypeId = -1;
				pStaged->GetItem(ItemIndex, &TypeId, nullptr);
				if(TypeId == MAPITEMTYPE_GROUP)
					ChangedGroups.insert(ItemIndex - GroupStart);
				else if(TypeId == MAPITEMTYPE_ENVELOPE || TypeId == MAPITEMTYPE_ENVPOINTS)
					State.m_EnvelopesChanged = true;
				else if(TypeId == MAPITEMTYPE_INFO)
					State.m_SettingsChanged = true;
			}
			// settings data block changed?
			{
				int InfoStart = 0, InfoNum = 0;
				pStaged->GetType(MAPITEMTYPE_INFO, &InfoStart, &InfoNum);
				for(int i = InfoStart; i < InfoStart + InfoNum; i++)
				{
					int ItemId = -1;
					const CMapItemInfoSettings *pInfo = static_cast<const CMapItemInfoSettings *>(pStaged->GetItem(i, nullptr, &ItemId));
					if(pInfo != nullptr && ItemId == 0 && pStaged->GetItemSize(i) >= (int)sizeof(CMapItemInfoSettings) &&
						pInfo->m_Settings >= 0 && ChangedData.count(pInfo->m_Settings) != 0)
						State.m_SettingsChanged = true;
				}
			}
			for(int g = 0; g < StagedLayers.NumGroups(); g++)
			{
				const CMapItemGroup *pGroup = StagedLayers.GetGroup(g);
				for(int l = 0; l < pGroup->m_NumLayers; l++)
				{
					const int ItemIndex = LayerStart + pGroup->m_StartLayer + l;
					const CMapItemLayer *pLayer = StagedLayers.GetLayer(pGroup->m_StartLayer + l);
					bool Hit = ChangedItems.count(ItemIndex) != 0;
					if(pLayer->m_Type == LAYERTYPE_TILES)
					{
						const CMapItemLayerTilemap *pTilemap = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
						Hit = Hit || ChangedData.count(pTilemap->m_Data) != 0 ||
						      ChangedData.count(pTilemap->m_Tele) != 0 || ChangedData.count(pTilemap->m_Speedup) != 0 ||
						      ChangedData.count(pTilemap->m_Front) != 0 || ChangedData.count(pTilemap->m_Switch) != 0 ||
						      ChangedData.count(pTilemap->m_Tune) != 0;
					}
					else if(pLayer->m_Type == LAYERTYPE_QUADS)
					{
						const CMapItemLayerQuads *pQuads = reinterpret_cast<const CMapItemLayerQuads *>(pLayer);
						Hit = Hit || ChangedData.count(pQuads->m_Data) != 0 || State.m_EnvelopesChanged;
					}
					else if(pLayer->m_Type == LAYERTYPE_SOUNDS)
					{
						const CMapItemLayerSounds *pSounds = reinterpret_cast<const CMapItemLayerSounds *>(pLayer);
						if(Hit || ChangedData.count(pSounds->m_Data) != 0)
							State.m_SoundQueueChanged = true;
						Hit = false; // sound layers have no render layer
					}
					if(Hit)
						Affected.emplace(g, l);
				}
			}
			State.m_vAffectedLayers.assign(Affected.begin(), Affected.end());
			State.m_vChangedGroups.assign(ChangedGroups.begin(), ChangedGroups.end());
			if(!WatchChild)
			{
				for(const auto &[Group, Layer] : State.m_vAffectedLayers)
				{
					SStagedState::SPrebuiltLayer Prebuilt;
					Prebuilt.m_Group = Group;
					Prebuilt.m_Layer = Layer;
					Prebuilt.m_HasBackground = m_MapLayersBackground.Renderer().HasLayer(Group, Layer);
					Prebuilt.m_HasForeground = m_MapLayersForeground.Renderer().HasLayer(Group, Layer);
					State.m_vPrebuiltLayers.push_back(std::move(Prebuilt));
					if(Prebuilt.m_HasBackground)
						State.m_vLayerQueue.push_back({Group, Layer, false});
					if(Prebuilt.m_HasForeground)
						State.m_vLayerQueue.push_back({Group, Layer, true});
					// a layer that moved across the game-layer split (flags changed) may need
					// a render layer on the side that does not have one yet: CreateLayer
					// returns nullptr for the wrong side, so queue both sides in that case
					if(!Prebuilt.m_HasBackground && !Prebuilt.m_HasForeground)
					{
						State.m_vLayerQueue.push_back({Group, Layer, false});
						State.m_vLayerQueue.push_back({Group, Layer, true});
						State.m_vPrebuiltLayers.back().m_HasBackground = true;
						State.m_vPrebuiltLayers.back().m_HasForeground = true;
					}
				}
			}
		}
	}

	// sliced main-thread preparation: a few ms per frame, old map keeps playing.
	// At least one step per call so a single huge layer still makes progress.
	const int64_t SliceStart = time_get();
	const int64_t Budget = time_freq() * 4 / 1000;
	bool DidStep = false;
	while(true)
	{
		if(DidStep && time_get() - SliceStart >= Budget)
			break;

		if(!State.m_vImageQueue.empty())
		{
			const int Index = State.m_vImageQueue.front();
			State.m_vImageQueue.erase(State.m_vImageQueue.begin());
			const SImagePlan &Plan = Result.m_vImagePlans[Index];
			IGraphics::CTextureHandle Texture;
			if(Plan.m_External)
			{
				Texture = Graphics()->LoadTexture(Plan.m_Path.c_str(), IStorage::TYPE_ALL, Plan.m_LoadFlag);
			}
			else
			{
				CImageInfo ImageInfo;
				ImageInfo.m_Width = Plan.m_Width;
				ImageInfo.m_Height = Plan.m_Height;
				ImageInfo.m_Format = CImageInfo::FORMAT_RGBA;
				ImageInfo.m_pData = static_cast<uint8_t *>(pStaged->GetData(Plan.m_DataIndex));
				if(ImageInfo.m_pData != nullptr && (size_t)pStaged->GetDataSize(Plan.m_DataIndex) >= ImageInfo.DataSize())
				{
					char aTexName[IO_MAX_PATH_LENGTH];
					str_format(aTexName, sizeof(aTexName), "embedded: %s", Plan.m_Name.c_str());
					Texture = Graphics()->LoadTextureRaw(ImageInfo, Plan.m_LoadFlag, aTexName);
				}
				pStaged->UnloadData(Plan.m_DataIndex);
			}
			pStaged->UnloadData(Plan.m_NameIndex);
			State.m_vPreparedTextures[Index] = Texture;
			State.m_vPreparedTextureKeys[Index] = Texture.IsValid() ? Plan.m_Key : 0;
			DidStep = true;
			continue;
		}

		if(!State.m_vSoundQueue.empty())
		{
			const int Index = State.m_vSoundQueue.front();
			State.m_vSoundQueue.erase(State.m_vSoundQueue.begin());
			const SSoundPlan &Plan = Result.m_vSoundPlans[Index];
			int Sample = -1;
			if(Plan.m_External)
			{
				char aBuf[IO_MAX_PATH_LENGTH];
				str_format(aBuf, sizeof(aBuf), "mapres/%s.opus", Plan.m_Name.c_str());
				Sample = Sound()->LoadOpus(aBuf);
			}
			else
			{
				const void *pData = pStaged->GetData(Plan.m_DataIndex);
				if(pData != nullptr)
					Sample = Sound()->LoadOpusFromMem(pData, pStaged->GetDataSize(Plan.m_DataIndex), false, Plan.m_Name.c_str());
				pStaged->UnloadData(Plan.m_DataIndex);
			}
			pStaged->UnloadData(Plan.m_NameIndex);
			State.m_vPreparedSounds[Index] = Sample;
			DidStep = true;
			continue;
		}

		if(Structural && !WatchChild && !State.m_RenderersBegun)
		{
			State.m_BackgroundRenderer.BeginLoad(ERenderType::RENDERTYPE_BACKGROUND, &StagedLayers, &State.m_ImagesAdapter, &State.m_BackgroundEnv, std::nullopt);
			State.m_ForegroundRenderer.BeginLoad(ERenderType::RENDERTYPE_FOREGROUND, &StagedLayers, &State.m_ImagesAdapter, &State.m_ForegroundEnv, std::nullopt);
			State.m_RenderersBegun = true;
			DidStep = true;
			continue;
		}

		if(Structural && !WatchChild && (State.m_BackgroundRenderer.IsLoading() || State.m_ForegroundRenderer.IsLoading()))
		{
			if(State.m_BackgroundRenderer.IsLoading())
				State.m_BackgroundRenderer.LoadStep(1);
			else
				State.m_ForegroundRenderer.LoadStep(1);
			DidStep = true;
			continue;
		}

		if(!State.m_vLayerQueue.empty())
		{
			const SStagedState::SLayerWork Work = State.m_vLayerQueue.front();
			State.m_vLayerQueue.erase(State.m_vLayerQueue.begin());
			CMapLayers &Side = Work.m_Foreground ? m_MapLayersForeground : m_MapLayersBackground;
			std::unique_ptr<CRenderLayer> pLayer = Side.Renderer().CreateLayer(Side.Type(), &StagedLayers, pStaged, &State.m_ImagesAdapter, Work.m_Group, Work.m_Layer);
			for(auto &Prebuilt : State.m_vPrebuiltLayers)
				if(Prebuilt.m_Group == Work.m_Group && Prebuilt.m_Layer == Work.m_Layer)
					(Work.m_Foreground ? Prebuilt.m_pForeground : Prebuilt.m_pBackground) = std::move(pLayer);
			DidStep = true;
			continue;
		}

		break; // nothing left
	}

	if(State.m_vImageQueue.empty() && State.m_vSoundQueue.empty() && State.m_vLayerQueue.empty() &&
		(!Structural || WatchChild || (!State.m_BackgroundRenderer.IsLoading() && !State.m_ForegroundRenderer.IsLoading())))
	{
		State.m_Phase = SStagedState::EPhase::READY;
		log_info("client/staged", "staged map swap %u: fully prebuilt beside the old map after %lld ms, ready for an instant swap",
			State.m_Preload.m_Id, (long long)((time_get() - State.m_StartTime) * 1000 / time_freq()));
	}
}

bool CGameClient::ApplyStagedMapSwap(const char *pMapName, const std::optional<SHA256_DIGEST> &Sha256, int Crc)
{
	SStagedState *pState = StateOf(this, m_pStagedMapState, false);
	if(pState == nullptr || Map() == nullptr)
		return false;
	SStagedState &State = *pState;
	if(State.m_Phase == SStagedState::EPhase::APPLIED)
	{
		m_Broadcast.HideMapReloadNotification(); // TexStudio: reload already done
		return Map()->IsLoaded() && Map()->Sha256() == State.m_Preload.m_NewSha256;
	}
	if(State.m_Phase != SStagedState::EPhase::READY || State.m_pResult == nullptr)
		return false;
	if(str_comp(State.m_Preload.m_MapName.c_str(), pMapName) != 0)
		return false;
	if(Sha256.has_value() && Sha256.value() != State.m_Preload.m_NewSha256)
		return false;
	if(Crc != 0 && Crc != State.m_Preload.m_NewCrc)
		return false;
	if(!Map()->IsLoaded())
		return false;
	if(Map()->Sha256() == State.m_Preload.m_NewSha256)
	{
		State.m_Phase = SStagedState::EPhase::APPLIED;
		m_Broadcast.HideMapReloadNotification(); // TexStudio: reload already done
		return true; // already on the new map
	}
	if(Map()->Sha256() != State.m_Preload.m_BaseSha256)
	{
		log_warn("client/staged", "staged map swap %u: running map is not the staging base, falling back to a normal load", State.m_Preload.m_Id);
		return false;
	}

	const int64_t SwapStart = time_get();
	SPrepareResult &Result = *State.m_pResult;
	IMap *pStaged = Result.m_pStagedMap.get();
	const bool Structural = !Result.m_Diff.m_StructureSame;
	const bool WatchChild = g_Config.m_ClWatchChild != 0;
	auto pCleanup = std::make_shared<SCleanupJob>();
	bool AnyTextureAdopted = false;

	if(!Structural)
	{
		// adopt the changed blocks/items into the live datafile in place: item pointers
		// held by layers/render layers stay valid, unchanged data stays decompressed
		if(!Map()->AdoptStagedInPlace(std::move(Result.m_pStagedMap), Result.m_Diff.m_vChangedData, Result.m_Diff.m_vChangedItems))
		{
			log_warn("client/staged", "staged map swap %u: in-place adopt failed, falling back to a normal load", State.m_Preload.m_Id);
			State.m_Phase = SStagedState::EPhase::FAILED;
			return false;
		}
		pStaged = Map();
		m_Layers.Init(Map(), false, false);
		if(Result.m_CollisionBuilt)
		{
			m_Collision.Swap(Result.m_StagedCollision);
			pCleanup->m_Collision.Swap(Result.m_StagedCollision); // old collision, freed in background
		}
		m_Collision.RefreshPointers(&m_Layers);

		if(!WatchChild)
		{
			for(int i = 0; i < Result.m_ImageCount; i++)
				if(State.m_vPreparedTextures[i].has_value())
				{
					m_MapImages.AdoptStagedTexture(i, State.m_vPreparedTextures[i].value(), State.m_vPreparedTextureKeys[i]);
					AnyTextureAdopted = true;
				}
			for(auto &Prebuilt : State.m_vPrebuiltLayers)
			{
				if(Prebuilt.m_HasBackground)
				{
					auto pOld = m_MapLayersBackground.Renderer().ReplaceLayer(Prebuilt.m_Group, Prebuilt.m_Layer, std::move(Prebuilt.m_pBackground));
					if(pOld)
					{
						pOld->Unload();
						pCleanup->m_vpLayers.push_back(std::move(pOld));
					}
					m_MapLayersBackground.Renderer().RebindLayer(Prebuilt.m_Group, Prebuilt.m_Layer, &m_Layers, Map(), &m_MapImages);
				}
				if(Prebuilt.m_HasForeground)
				{
					auto pOld = m_MapLayersForeground.Renderer().ReplaceLayer(Prebuilt.m_Group, Prebuilt.m_Layer, std::move(Prebuilt.m_pForeground));
					if(pOld)
					{
						pOld->Unload();
						pCleanup->m_vpLayers.push_back(std::move(pOld));
					}
					m_MapLayersForeground.Renderer().RebindLayer(Prebuilt.m_Group, Prebuilt.m_Layer, &m_Layers, Map(), &m_MapImages);
				}
			}
			for(int Group : State.m_vChangedGroups)
			{
				m_MapLayersBackground.Renderer().RebindLayer(Group, -1, &m_Layers, Map(), &m_MapImages);
				m_MapLayersForeground.Renderer().RebindLayer(Group, -1, &m_Layers, Map(), &m_MapImages);
			}
			if(AnyTextureAdopted)
			{
				m_MapLayersBackground.Renderer().RefreshTextures();
				m_MapLayersForeground.Renderer().RefreshTextures();
			}
			if(State.m_EnvelopesChanged)
			{
				m_MapLayersBackground.RefreshAfterStagedSwap();
				m_MapLayersForeground.RefreshAfterStagedSwap();
			}
		}
	}
	else
	{
		// structural change: flip to the fully prebuilt map beside the old one
		pCleanup->m_pMap = std::move(m_pMap);
		m_pMap = std::move(Result.m_pStagedMap);
		pStaged = Map();
		m_Layers = Result.m_StagedLayers;
		if(Result.m_CollisionBuilt)
			m_Collision.Swap(Result.m_StagedCollision);
		else
			m_Collision.Init(&m_Layers);
		pCleanup->m_Collision.Swap(Result.m_StagedCollision); // old collision, freed in background
		m_Collision.RefreshPointers(&m_Layers);

		if(!WatchChild)
		{
			// textures first (render layers rebind to them), then the prebuilt renderers;
			// the old renderers are unloaded here and destroyed in the background
			pCleanup->m_Background = std::move(m_MapLayersBackground.Renderer());
			pCleanup->m_Foreground = std::move(m_MapLayersForeground.Renderer());
			pCleanup->m_Background.Clear();
			pCleanup->m_Foreground.Clear();
			m_MapLayersBackground.AdoptStagedRenderer(std::move(State.m_BackgroundRenderer), std::move(State.m_BackgroundEnv));
			m_MapLayersForeground.AdoptStagedRenderer(std::move(State.m_ForegroundRenderer), std::move(State.m_ForegroundEnv));
			std::vector<IGraphics::CTextureHandle> vTextures(Result.m_ImageCount);
			for(int i = 0; i < Result.m_ImageCount; i++)
				if(State.m_vPreparedTextures[i].has_value())
					vTextures[i] = State.m_vPreparedTextures[i].value();
			m_MapImages.AdoptStagedTextures(vTextures, State.m_vPreparedTextureKeys, Result.m_ImageCount);
			AnyTextureAdopted = true;
			m_MapLayersBackground.Renderer().RebindAll(&m_Layers, Map(), &m_MapImages);
			m_MapLayersForeground.Renderer().RebindAll(&m_Layers, Map(), &m_MapImages);
			m_MapLayersBackground.RefreshAfterStagedSwap();
			m_MapLayersForeground.RefreshAfterStagedSwap();
		}
		else
		{
			m_Layers.Init(Map(), false, false);
		}
	}

	// sounds: adopt prepared samples / rebuild the source queue from the new map
	if(!WatchChild)
	{
		bool AnySoundPrepared = false;
		for(int Sample : State.m_vPreparedSounds)
			if(Sample != -2)
				AnySoundPrepared = true;
		if(AnySoundPrepared || Structural)
		{
			std::vector<int> vSamples(Result.m_SoundCount, -1);
			std::vector<uint64_t> vKeys(Result.m_SoundCount, 0);
			for(int i = 0; i < Result.m_SoundCount; i++)
			{
				vKeys[i] = Result.m_vSoundPlans[i].m_Key;
				if(State.m_vPreparedSounds[i] != -2)
					vSamples[i] = State.m_vPreparedSounds[i];
				else if(!Structural && i < m_MapSounds.Count())
				{
					vSamples[i] = m_MapSounds.Sample(i);
					if(vKeys[i] == 0)
						vKeys[i] = m_MapSounds.Key(i);
				}
			}
			m_MapSounds.AdoptStagedSounds(vSamples, Result.m_SoundCount, vKeys);
		}
		else if(State.m_SoundQueueChanged)
		{
			m_MapSounds.RebuildSourceQueue();
		}
	}

	// settings / map bugs / race helper: cheap, and only when they actually changed
	if(State.m_SettingsChanged || Structural)
	{
		ConfigManager()->ResetGameSettings();
		LoadMapSettings();
	}
	else
	{
		m_MapBugs = CMapBugs::Create(Map()->BaseName(), Map()->Size(), Map()->Sha256());
	}
	m_RaceHelper.Init(this);
	m_RaceDemo.OnMapLoad();
	m_Ghost.OnMapLoad();

	// prediction keeps running (no snapshot invalidation, no rejoin): collision/tuning
	// addresses are stable, only the switcher arrays may need to grow/shrink in place
	const int Highest = m_Collision.m_HighestSwitchNumber;
	ResizeSwitchersPreserving(m_GameWorld.Switchers(), Highest);
	ResizeSwitchersPreserving(m_PredictedWorld.Switchers(), Highest);
	ResizeSwitchersPreserving(m_PrevPredictedWorld.Switchers(), Highest);
	m_GameWorld.m_PredictedEvents.clear();

	Engine()->AddJob(pCleanup);
	State.m_Phase = SStagedState::EPhase::APPLIED;
	log_info("client/staged", "staged map swap %u: swapped to '%s' in %lld ms on the main thread (%s, %zu changed blocks, %zu changed layers)",
		State.m_Preload.m_Id, pMapName, (long long)((time_get() - SwapStart) * 1000 / time_freq()),
		Structural ? "structural prebuilt flip" : "changed-only in place",
		Result.m_Diff.m_vChangedData.size(), State.m_vAffectedLayers.size());
	// TexStudio: swap done, "Map reloading..." fades out smoothly. Failed
	// applies above deliberately keep it up: a normal load follows, whose
	// online -> loading -> online round trip hides it (broadcast.cpp).
	m_Broadcast.HideMapReloadNotification();
	return true;
}
