// TexStudio saved brushes and brush copies.
// - Saved brushes: a bar of slots under the toolbar, switched on and off with its toolbar button. "+" saves the current
//   brush (all its layers), a left click on a slot takes it as the brush, a right click deletes it. While the bar is on
//   the keys 1-9, 0 are slots 1-10, Ctrl+1-9, 0 slots 11-20, Ctrl+Shift+ 21-30 and Shift+ 31-40: a key takes the saved
//   part, or saves the current brush when its slot is empty. The slots are kept in editor/brushes.bin.
//   Taking a brush selects the matching layers of the selected group (same image or same game layer) and creates the
//   missing ones; a tileset the map doesn't have is loaded from mapres or the copy saved with the brush.
// - Brush copies: makes the brush N copies of itself with a gap of empty blocks between them.

#include "editor.h"
#include "editor_actions.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/font_icons.h>
#include <engine/gfx/image_loader.h>
#include <engine/gfx/image_manipulation.h>
#include <engine/keys.h>
#include <engine/storage.h>

#include <game/editor/mapitems/image.h>
#include <game/editor/mapitems/layer_front.h>
#include <game/editor/mapitems/layer_game.h>
#include <game/editor/mapitems/layer_group.h>
#include <game/editor/mapitems/layer_quads.h>
#include <game/editor/mapitems/layer_speedup.h>
#include <game/editor/mapitems/layer_switch.h>
#include <game/editor/mapitems/layer_tele.h>
#include <game/editor/mapitems/layer_tiles.h>
#include <game/editor/mapitems/layer_tune.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace
{
enum
{
	BK_TILES = 0,
	BK_GAME,
	BK_FRONT,
	BK_TELE,
	BK_SPEEDUP,
	BK_SWITCH,
	BK_TUNE,
	BK_QUADS,
};

constexpr int MAX_SAVED_BRUSHES = 40; // 1-0, Ctrl+, Ctrl+Shift+ and Shift+1-0
constexpr const char *BRUSHES_FILE = "editor/brushes.bin";
constexpr unsigned BRUSHES_MAGIC = 0x31425354; // "TSB1"

struct SSavedBrush
{
	std::vector<std::shared_ptr<CLayer>> m_vpLayers;
	std::vector<std::string> m_vImageNames;
};

std::vector<SSavedBrush> s_vSavedBrushes;
bool s_SavedBrushesLoaded = false;
CUi::SConfirmPopupContext s_CreateLayersConfirm;
std::vector<int> s_vMissingBrushLayers; // brush layers without a matching layer, waiting for the confirm popup
std::vector<int> s_vBrushTargets; // the layer of the selected group for each brush layer, -1 for missing

int TileKind(const CLayerTiles *pLayer)
{
	if(pLayer->m_HasGame)
		return BK_GAME;
	if(pLayer->m_HasFront)
		return BK_FRONT;
	if(pLayer->m_HasTele)
		return BK_TELE;
	if(pLayer->m_HasSpeedup)
		return BK_SPEEDUP;
	if(pLayer->m_HasSwitch)
		return BK_SWITCH;
	if(pLayer->m_HasTune)
		return BK_TUNE;
	return BK_TILES;
}

int LayerKind(const CLayer *pLayer)
{
	if(pLayer->m_Type == LAYERTYPE_QUADS)
		return BK_QUADS;
	if(pLayer->m_Type == LAYERTYPE_TILES)
		return TileKind(static_cast<const CLayerTiles *>(pLayer));
	return -1;
}

std::shared_ptr<CLayerTiles> NewTilesOfKind(CEditorMap *pMap, int Kind, int W, int H)
{
	switch(Kind)
	{
	case BK_GAME: return std::make_shared<CLayerGame>(pMap, W, H);
	case BK_FRONT: return std::make_shared<CLayerFront>(pMap, W, H);
	case BK_TELE: return std::make_shared<CLayerTele>(pMap, W, H);
	case BK_SPEEDUP: return std::make_shared<CLayerSpeedup>(pMap, W, H);
	case BK_SWITCH: return std::make_shared<CLayerSwitch>(pMap, W, H);
	case BK_TUNE: return std::make_shared<CLayerTune>(pMap, W, H);
	default: return std::make_shared<CLayerTiles>(pMap, W, H);
	}
}

std::shared_ptr<CLayerTiles> NewTilesLike(CEditorMap *pMap, const CLayerTiles *pSource, int W, int H)
{
	std::shared_ptr<CLayerTiles> pLayer = NewTilesOfKind(pMap, TileKind(pSource), W, H);
	pLayer->m_Image = pSource->m_Image;
	pLayer->m_Color = pSource->m_Color;
	if(pSource->m_HasTele)
	{
		const auto *pS = static_cast<const CLayerTele *>(pSource);
		auto *pD = static_cast<CLayerTele *>(pLayer.get());
		pD->m_IsTele2 = pS->m_IsTele2;
		pD->m_TeleNumber = pS->m_TeleNumber;
		pD->m_TeleCheckpointNumber = pS->m_TeleCheckpointNumber;
	}
	else if(pSource->m_HasSwitch)
	{
		const auto *pS = static_cast<const CLayerSwitch *>(pSource);
		auto *pD = static_cast<CLayerSwitch *>(pLayer.get());
		pD->m_IsSwitch2 = pS->m_IsSwitch2;
		pD->m_SwitchNumber = pS->m_SwitchNumber;
		pD->m_SwitchDelay = pS->m_SwitchDelay;
	}
	else if(pSource->m_HasSpeedup)
	{
		const auto *pS = static_cast<const CLayerSpeedup *>(pSource);
		auto *pD = static_cast<CLayerSpeedup *>(pLayer.get());
		pD->m_SpeedupForce = pS->m_SpeedupForce;
		pD->m_SpeedupMaxSpeed = pS->m_SpeedupMaxSpeed;
		pD->m_SpeedupAngle = pS->m_SpeedupAngle;
	}
	else if(pSource->m_HasTune)
	{
		static_cast<CLayerTune *>(pLayer.get())->m_TuningNumber = static_cast<const CLayerTune *>(pSource)->m_TuningNumber;
	}
	return pLayer;
}

// copies one block with the data of the game layers
void CopyCell(CLayerTiles *pDst, int Dx, int Dy, const CLayerTiles *pSrc, int Sx, int Sy)
{
	if(Dx < 0 || Dy < 0 || Dx >= pDst->m_Width || Dy >= pDst->m_Height || Sx < 0 || Sy < 0 || Sx >= pSrc->m_Width || Sy >= pSrc->m_Height)
		return;
	const int D = Dy * pDst->m_Width + Dx;
	const int S = Sy * pSrc->m_Width + Sx;
	pDst->m_pTiles[D] = pSrc->m_pTiles[S];
	if(pDst->m_HasTele && pSrc->m_HasTele)
		static_cast<CLayerTele *>(pDst)->m_pTeleTile[D] = static_cast<const CLayerTele *>(pSrc)->m_pTeleTile[S];
	else if(pDst->m_HasSpeedup && pSrc->m_HasSpeedup)
		static_cast<CLayerSpeedup *>(pDst)->m_pSpeedupTile[D] = static_cast<const CLayerSpeedup *>(pSrc)->m_pSpeedupTile[S];
	else if(pDst->m_HasSwitch && pSrc->m_HasSwitch)
		static_cast<CLayerSwitch *>(pDst)->m_pSwitchTile[D] = static_cast<const CLayerSwitch *>(pSrc)->m_pSwitchTile[S];
	else if(pDst->m_HasTune && pSrc->m_HasTune)
		static_cast<CLayerTune *>(pDst)->m_pTuneTile[D] = static_cast<const CLayerTune *>(pSrc)->m_pTuneTile[S];
}

void *ExtraData(CLayerTiles *pLayer, size_t *pSize)
{
	const size_t Num = (size_t)pLayer->m_Width * pLayer->m_Height;
	if(pLayer->m_HasTele)
	{
		*pSize = Num * sizeof(CTeleTile);
		return static_cast<CLayerTele *>(pLayer)->m_pTeleTile;
	}
	if(pLayer->m_HasSpeedup)
	{
		*pSize = Num * sizeof(CSpeedupTile);
		return static_cast<CLayerSpeedup *>(pLayer)->m_pSpeedupTile;
	}
	if(pLayer->m_HasSwitch)
	{
		*pSize = Num * sizeof(CSwitchTile);
		return static_cast<CLayerSwitch *>(pLayer)->m_pSwitchTile;
	}
	if(pLayer->m_HasTune)
	{
		*pSize = Num * sizeof(CTuneTile);
		return static_cast<CLayerTune *>(pLayer)->m_pTuneTile;
	}
	*pSize = 0;
	return nullptr;
}

int FindImage(const CEditorMap *pMap, const std::string &Name)
{
	if(Name.empty())
		return -1;
	for(size_t i = 0; i < pMap->m_vpImages.size(); i++)
		if(str_comp(pMap->m_vpImages[i]->m_aName, Name.c_str()) == 0)
			return i;
	return -1;
}

// the copy of a brush's tileset kept with the saved brushes, for images that are not in mapres
void BrushImagePath(const char *pName, char *pPath, int PathSize)
{
	str_format(pPath, PathSize, "editor/brush_images/%s.png", pName);
}

void SaveBrushImage(CEditor *pEditor, const CEditorImage &Image)
{
	if(Image.m_External || Image.m_Width <= 0 || Image.m_Height <= 0)
		return; // vanilla mapres are always on the pc
	char aPath[IO_MAX_PATH_LENGTH];
	BrushImagePath(Image.m_aName, aPath, sizeof(aPath));
	pEditor->Storage()->CreateFolder("editor/brush_images", IStorage::TYPE_SAVE);
	CImageLoader::SavePng(pEditor->Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE), aPath, Image);
}

// a tileset from mapres, else the copy saved with the brushes
std::shared_ptr<CEditorImage> LoadBrushImage(CEditor *pEditor, CEditorMap *pMap, const std::string &Name)
{
	char aMapres[IO_MAX_PATH_LENGTH], aSaved[IO_MAX_PATH_LENGTH];
	str_format(aMapres, sizeof(aMapres), "mapres/%s.png", Name.c_str());
	BrushImagePath(Name.c_str(), aSaved, sizeof(aSaved));
	CImageInfo Info;
	if(!pEditor->Graphics()->LoadPng(Info, aMapres, IStorage::TYPE_ALL) && !pEditor->Graphics()->LoadPng(Info, aSaved, IStorage::TYPE_SAVE))
		return nullptr;
	std::shared_ptr<CEditorImage> pImage = std::make_shared<CEditorImage>(pMap);
	*pImage = std::move(Info);
	pImage->m_External = CEditor::IsVanillaImage(Name.c_str());
	ConvertToRgba(*pImage);
	DilateImage(*pImage);
	int TextureLoadFlag = pEditor->Graphics()->TextureLoadFlags();
	if(pImage->m_Width % 16 != 0 || pImage->m_Height % 16 != 0)
		TextureLoadFlag = 0;
	pImage->m_Texture = pEditor->Graphics()->LoadTextureRaw(*pImage, TextureLoadFlag, Name.c_str());
	str_copy(pImage->m_aName, Name.c_str());
	pImage->m_Automapper.Load(pImage->m_aName);
	return pImage;
}

// the tileset of the brush: from the map, else loaded from mapres or the saved copy and added to the map
int FindOrLoadImage(CEditor *pEditor, const std::string &Name)
{
	CEditorMap *pMap = pEditor->Map();
	const int Found = FindImage(pMap, Name);
	if(Found >= 0 || Name.empty() || pMap->m_vpImages.size() >= MAX_MAPIMAGES)
		return Found;
	std::shared_ptr<CEditorImage> pImage = LoadBrushImage(pEditor, pMap, Name);
	if(!pImage)
		return -1;
	pMap->m_vpImages.push_back(pImage);
	pMap->OnModify();
	return (int)pMap->m_vpImages.size() - 1;
}

// the tilesets of saved brushes that the map doesn't have, only to draw the slots of the bar (never freed: the
// textures must not be unloaded after the graphics at exit)
CEditorMap *s_pPreviewMap = nullptr;
std::vector<std::string> s_vPreviewFailed;

int PreviewImage(CEditor *pEditor, const std::string &Name)
{
	if(Name.empty())
		return -1;
	if(!s_pPreviewMap)
		s_pPreviewMap = new CEditorMap(pEditor);
	const int Found = FindImage(s_pPreviewMap, Name);
	if(Found >= 0 || std::find(s_vPreviewFailed.begin(), s_vPreviewFailed.end(), Name) != s_vPreviewFailed.end())
		return Found;
	std::shared_ptr<CEditorImage> pImage = LoadBrushImage(pEditor, s_pPreviewMap, Name);
	if(!pImage)
	{
		s_vPreviewFailed.push_back(Name);
		return -1;
	}
	s_pPreviewMap->m_vpImages.push_back(pImage);
	return (int)s_pPreviewMap->m_vpImages.size() - 1;
}

int &LayerImage(CLayer *pLayer)
{
	if(pLayer->m_Type == LAYERTYPE_QUADS)
		return static_cast<CLayerQuads *>(pLayer)->m_Image;
	return static_cast<CLayerTiles *>(pLayer)->m_Image;
}

bool HasImage(const CLayer *pLayer)
{
	return pLayer->m_Type == LAYERTYPE_QUADS || pLayer->m_Type == LAYERTYPE_TILES;
}

void WriteInt(IOHANDLE File, int Value) { io_write(File, &Value, sizeof(Value)); }
bool ReadInt(IOHANDLE File, int *pValue) { return io_read(File, pValue, sizeof(*pValue)) == sizeof(*pValue); }
}

void CEditor::SaveSavedBrushes()
{
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(BRUSHES_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	WriteInt(File, (int)BRUSHES_MAGIC);
	WriteInt(File, (int)s_vSavedBrushes.size());
	for(const SSavedBrush &Brush : s_vSavedBrushes)
	{
		WriteInt(File, (int)Brush.m_vpLayers.size());
		for(size_t l = 0; l < Brush.m_vpLayers.size(); l++)
		{
			CLayer *pLayer = Brush.m_vpLayers[l].get();
			const int Kind = LayerKind(pLayer);
			WriteInt(File, Kind);
			const std::string &Name = Brush.m_vImageNames[l];
			WriteInt(File, (int)Name.size());
			io_write(File, Name.data(), Name.size());
			if(Kind == BK_QUADS)
			{
				const auto *pQuads = static_cast<CLayerQuads *>(pLayer);
				WriteInt(File, (int)pQuads->m_vQuads.size());
				if(!pQuads->m_vQuads.empty())
					io_write(File, pQuads->m_vQuads.data(), pQuads->m_vQuads.size() * sizeof(CQuad));
			}
			else
			{
				auto *pTiles = static_cast<CLayerTiles *>(pLayer);
				WriteInt(File, pTiles->m_Width);
				WriteInt(File, pTiles->m_Height);
				io_write(File, &pTiles->m_Color, sizeof(pTiles->m_Color));
				io_write(File, pTiles->m_pTiles, (size_t)pTiles->m_Width * pTiles->m_Height * sizeof(CTile));
				size_t ExtraSize;
				if(void *pExtra = ExtraData(pTiles, &ExtraSize))
					io_write(File, pExtra, ExtraSize);
			}
		}
	}
	io_close(File);
}

void CEditor::LoadSavedBrushes()
{
	s_SavedBrushesLoaded = true;
	s_vSavedBrushes.clear();
	IOHANDLE File = Storage()->OpenFile(BRUSHES_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return;
	int Magic = 0, NumBrushes = 0;
	if(!ReadInt(File, &Magic) || Magic != (int)BRUSHES_MAGIC || !ReadInt(File, &NumBrushes) || NumBrushes < 0 || NumBrushes > MAX_SAVED_BRUSHES)
	{
		io_close(File);
		return;
	}
	bool Ok = true;
	for(int b = 0; b < NumBrushes && Ok; b++)
	{
		SSavedBrush Brush;
		int NumLayers = 0;
		Ok = ReadInt(File, &NumLayers) && NumLayers >= 0 && NumLayers <= 64; // 0: an empty slot before one saved with its key
		for(int l = 0; l < NumLayers && Ok; l++)
		{
			int Kind = 0, NameSize = 0;
			Ok = ReadInt(File, &Kind) && Kind >= BK_TILES && Kind <= BK_QUADS && ReadInt(File, &NameSize) && NameSize >= 0 && NameSize < IO_MAX_PATH_LENGTH;
			if(!Ok)
				break;
			std::string Name(NameSize, '\0');
			if(NameSize > 0)
				Ok = io_read(File, Name.data(), NameSize) == (unsigned)NameSize;
			if(!Ok)
				break;
			if(Kind == BK_QUADS)
			{
				int NumQuads = 0;
				Ok = ReadInt(File, &NumQuads) && NumQuads >= 0 && NumQuads <= 100000;
				if(!Ok)
					break;
				auto pQuads = std::make_shared<CLayerQuads>(m_pBrush->Map());
				pQuads->m_vQuads.resize(NumQuads);
				if(NumQuads > 0)
					Ok = io_read(File, pQuads->m_vQuads.data(), NumQuads * sizeof(CQuad)) == NumQuads * sizeof(CQuad);
				Brush.m_vpLayers.push_back(pQuads);
			}
			else
			{
				int W = 0, H = 0;
				Ok = ReadInt(File, &W) && ReadInt(File, &H) && W > 0 && H > 0 && (long long)W * H <= 4000000;
				if(!Ok)
					break;
				std::shared_ptr<CLayerTiles> pTiles = NewTilesOfKind(m_pBrush->Map(), Kind, W, H);
				Ok = io_read(File, &pTiles->m_Color, sizeof(pTiles->m_Color)) == sizeof(pTiles->m_Color) &&
				     io_read(File, pTiles->m_pTiles, (size_t)W * H * sizeof(CTile)) == (size_t)W * H * sizeof(CTile);
				size_t ExtraSize;
				if(Ok)
					if(void *pExtra = ExtraData(pTiles.get(), &ExtraSize))
						Ok = io_read(File, pExtra, ExtraSize) == ExtraSize;
				Brush.m_vpLayers.push_back(pTiles);
			}
			Brush.m_vImageNames.push_back(Name);
		}
		if(Ok)
			s_vSavedBrushes.push_back(Brush);
	}
	io_close(File);
}

void CEditor::SaveBrushToSlot(int Slot)
{
	if(m_pBrush->IsEmpty())
	{
		ShowFileDialogError("Select an area first: the brush is saved in a new slot.");
		return;
	}
	if(Slot >= MAX_SAVED_BRUSHES)
		return;
	if(Slot < 0 && (int)s_vSavedBrushes.size() >= MAX_SAVED_BRUSHES)
	{
		ShowFileDialogError("All %d slots are used. Delete one with a right click first.", MAX_SAVED_BRUSHES);
		return;
	}
	SSavedBrush Brush;
	for(size_t l = 0; l < m_pBrush->m_vpLayers.size(); l++)
	{
		const auto &pLayer = m_pBrush->m_vpLayers[l];
		if(LayerKind(pLayer.get()) < 0)
			continue;
		std::shared_ptr<CLayer> pCopy = pLayer->Duplicate();
		pCopy->OnAttach(m_pBrush->Map());
		// the grabbed brush has alpha 255 (and no color when brush color is off): keep the color of the layer it was copied from
		if(pCopy->m_Type == LAYERTYPE_TILES && l < Map()->m_vSelectedLayers.size())
		{
			std::shared_ptr<CLayer> pSource = Map()->SelectedLayer(l);
			if(pSource && pSource->m_Type == LAYERTYPE_TILES && LayerKind(pSource.get()) == LayerKind(pCopy.get()) &&
				LayerImage(pSource.get()) == LayerImage(pCopy.get()))
				static_cast<CLayerTiles *>(pCopy.get())->m_Color = static_cast<CLayerTiles *>(pSource.get())->m_Color;
		}
		std::string Name;
		const int Image = LayerImage(pCopy.get());
		if(Image >= 0 && Image < (int)Map()->m_vpImages.size())
		{
			Name = Map()->m_vpImages[Image]->m_aName;
			SaveBrushImage(this, *Map()->m_vpImages[Image]);
		}
		Brush.m_vpLayers.push_back(pCopy);
		Brush.m_vImageNames.push_back(Name);
	}
	if(Brush.m_vpLayers.empty())
		return;
	if(Slot < 0)
		s_vSavedBrushes.push_back(Brush);
	else
	{
		// that key's slot: the slots before it that don't exist yet stay empty
		if(Slot >= (int)s_vSavedBrushes.size())
			s_vSavedBrushes.resize(Slot + 1);
		s_vSavedBrushes[Slot] = Brush;
	}
	SaveSavedBrushes();
}

void CEditor::DeleteBrushSlot(int Slot)
{
	if(Slot < 0 || Slot >= (int)s_vSavedBrushes.size())
		return;
	// the slot becomes empty, the others keep their keys; empty slots at the end go away
	s_vSavedBrushes[Slot] = SSavedBrush();
	while(!s_vSavedBrushes.empty() && s_vSavedBrushes.back().m_vpLayers.empty())
		s_vSavedBrushes.pop_back();
	SaveSavedBrushes();
}

void CEditor::UseBrushSlot(int Slot)
{
	if(Slot < 0 || Slot >= (int)s_vSavedBrushes.size())
		return;
	const SSavedBrush &Brush = s_vSavedBrushes[Slot];
	if(Brush.m_vpLayers.empty())
		return;
	m_BrushGrabbedForSlot = false;
	m_pBrush->Clear();
	for(size_t l = 0; l < Brush.m_vpLayers.size(); l++)
	{
		std::shared_ptr<CLayer> pCopy = Brush.m_vpLayers[l]->Duplicate();
		pCopy->OnAttach(m_pBrush->Map());
		if(HasImage(pCopy.get()))
			LayerImage(pCopy.get()) = FindOrLoadImage(this, Brush.m_vImageNames[l]);
		m_pBrush->AddLayer(pCopy);
	}
	m_ShowPicker = false;

	// select the matching layers of the selected group, in the order of the brush; the missing ones are created
	std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
	// game, front, tele... layers are only in the game group
	const bool GameKinds = std::any_of(m_pBrush->m_vpLayers.begin(), m_pBrush->m_vpLayers.end(), [](const auto &pLayer) {
		const int Kind = LayerKind(pLayer.get());
		return Kind != BK_TILES && Kind != BK_QUADS;
	});
	if(!pGroup || (GameKinds && pGroup != Map()->m_pGameGroup))
	{
		Map()->m_SelectedGroup = 0;
		for(size_t g = 0; g < Map()->m_vpGroups.size(); g++)
			if(Map()->m_vpGroups[g] == Map()->m_pGameGroup)
				Map()->m_SelectedGroup = g;
		pGroup = Map()->SelectedGroup();
	}
	if(!pGroup)
		return;
	if(m_pBrush->m_vpLayers.size() == 1)
	{
		// one layer: the selected layer is kept when it fits the brush
		std::shared_ptr<CLayer> pSelected = Map()->SelectedLayer(0);
		CLayer *pBrushLayer = m_pBrush->m_vpLayers[0].get();
		const int Kind = LayerKind(pBrushLayer);
		if(pSelected && Map()->m_vSelectedLayers.size() == 1 && LayerKind(pSelected.get()) == Kind &&
			(!HasImage(pBrushLayer) || LayerImage(pSelected.get()) == LayerImage(pBrushLayer)))
			return;
	}
	s_vBrushTargets.assign(m_pBrush->m_vpLayers.size(), -1);
	s_vMissingBrushLayers.clear();
	std::vector<bool> vUsed(pGroup->m_vpLayers.size(), false);
	for(size_t k = 0; k < m_pBrush->m_vpLayers.size(); k++)
	{
		CLayer *pBrushLayer = m_pBrush->m_vpLayers[k].get();
		const int Kind = LayerKind(pBrushLayer);
		for(size_t j = 0; j < pGroup->m_vpLayers.size(); j++)
		{
			CLayer *pLayer = pGroup->m_vpLayers[j].get();
			if(vUsed[j] || LayerKind(pLayer) != Kind)
				continue;
			if((Kind == BK_TILES || Kind == BK_QUADS) && LayerImage(pLayer) != LayerImage(pBrushLayer))
				continue;
			s_vBrushTargets[k] = j;
			vUsed[j] = true;
			break;
		}
		if(s_vBrushTargets[k] < 0)
			s_vMissingBrushLayers.push_back(k);
	}
	if(s_vMissingBrushLayers.empty())
	{
		SelectBrushTargets();
		return;
	}
	// created without asking, in UpdateSavedBrushes
	s_CreateLayersConfirm.Reset();
	s_CreateLayersConfirm.m_Result = CUi::SConfirmPopupContext::CONFIRMED;
}

void CEditor::SelectBrushTargets()
{
	std::vector<int> vSelect;
	for(const int Target : s_vBrushTargets)
		if(Target >= 0)
			vSelect.push_back(Target);
	if(vSelect.size() != m_pBrush->m_vpLayers.size())
		return;
	Map()->SelectLayer(vSelect[0], Map()->m_SelectedGroup);
	Map()->m_vSelectedLayers = vSelect;
}

void CEditor::UpdateSavedBrushes()
{
	if(!s_SavedBrushesLoaded)
		LoadSavedBrushes();

	if(s_CreateLayersConfirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED)
	{
		s_CreateLayersConfirm.Reset();
		std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
		int NotCreated = 0;
		if(pGroup && Map()->m_pGameLayer)
		{
			for(const int k : s_vMissingBrushLayers)
			{
				if(k >= (int)m_pBrush->m_vpLayers.size())
					continue;
				CLayer *pBrushLayer = m_pBrush->m_vpLayers[k].get();
				const int Kind = LayerKind(pBrushLayer);
				std::shared_ptr<CLayer> pNew;
				if(Kind == BK_TILES)
				{
					auto pTiles = std::make_shared<CLayerTiles>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
					pTiles->m_Image = LayerImage(pBrushLayer);
					pTiles->m_Color = static_cast<CLayerTiles *>(pBrushLayer)->m_Color;
					pNew = pTiles;
				}
				else if(Kind == BK_QUADS)
				{
					auto pQuads = std::make_shared<CLayerQuads>(Map());
					pQuads->m_Image = LayerImage(pBrushLayer);
					pNew = pQuads;
				}
				else if(Kind != BK_GAME && pGroup == Map()->m_pGameGroup)
				{
					// front, tele, speedup, switch, tune: one of each, in the game group
					auto pTiles = NewTilesOfKind(Map(), Kind, Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
					if(Kind == BK_FRONT)
						Map()->MakeFrontLayer(pTiles);
					else if(Kind == BK_TELE)
						Map()->MakeTeleLayer(pTiles);
					else if(Kind == BK_SPEEDUP)
						Map()->MakeSpeedupLayer(pTiles);
					else if(Kind == BK_SWITCH)
						Map()->MakeSwitchLayer(pTiles);
					else
						Map()->MakeTuneLayer(pTiles);
					pNew = pTiles;
				}
				else
				{
					NotCreated++;
					continue;
				}
				const int Image = LayerImage(pNew.get());
				if(Image >= 0 && Image < (int)Map()->m_vpImages.size())
					str_copy(pNew->m_aName, Map()->m_vpImages[Image]->m_aName, sizeof(pNew->m_aName));
				pGroup->AddLayer(pNew);
				const int Index = pGroup->m_vpLayers.size() - 1;
				s_vBrushTargets[k] = Index;
				Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, Index));
			}
			Map()->OnModify();
		}
		if(NotCreated > 0)
			ShowFileDialogError("%d game layer(s) (tele, switch...) are missing: add them to the game group first.", NotCreated);
		SelectBrushTargets();
		s_vMissingBrushLayers.clear();
	}
	else if(s_CreateLayersConfirm.m_Result == CUi::SConfirmPopupContext::CANCELED)
	{
		s_CreateLayersConfirm.Reset();
		s_vMissingBrushLayers.clear();
	}

	// (Alt + right click turns the bar off, in DoToolbarTexStudio, so the number keys go back to the toolbar buttons)

	// a selected area can be saved into several keys one after another; drawing (a click) ends that
	if(Ui()->MouseButtonClicked(0) || Ui()->MouseButtonClicked(1))
		m_BrushGrabbedForSlot = false;

	// keys 1-9, 0 then Ctrl+, Ctrl+Shift+ and Shift+1-9, 0 while the bar is on: a saved part is taken, an empty slot
	// gets the current brush
	const bool AltDown = Input()->KeyIsPressed(KEY_LALT) || Input()->KeyIsPressed(KEY_RALT);
	if(m_SavedBrushesOn && !AltDown && !m_TexStudioToolbarHover && m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr && !m_FontTyper.IsActive() && !Ui()->IsPopupOpen())
	{
		const bool Ctrl = Input()->ModifierIsPressed(), Shift = Input()->ShiftIsPressed();
		const int Row = Ctrl && Shift ? 2 : Ctrl ? 1 : Shift ? 3 : 0;
		for(int Key = KEY_1; Key <= KEY_0; Key++)
		{
			if(!Input()->KeyPress(Key))
				continue;
			const int Slot = (Key - KEY_1) + 10 * Row;
			const bool Empty = Slot >= (int)s_vSavedBrushes.size() || s_vSavedBrushes[Slot].m_vpLayers.empty();
			if(!Empty)
				UseBrushSlot(Slot);
			else if(!m_pBrush->IsEmpty())
				SaveBrushToSlot(Slot);
		}
	}
}

void CEditor::RenderSavedBrushesBar()
{
	// not over the tile picker (space) nor in the images and sounds pages
	if(!m_SavedBrushesOn || !m_GuiActive || m_ShowPicker || m_Mode != MODE_LAYERS)
		return;

	constexpr float SlotSize = 34.0f;
	constexpr float Spacing = 3.0f;
	const int NumSlots = s_vSavedBrushes.size();
	CUIRect Bar;
	Bar.x = m_SavedBrushesBarPos.x;
	Bar.y = m_SavedBrushesBarPos.y;
	Bar.w = (NumSlots + 1) * (SlotSize + Spacing) + Spacing;
	Bar.h = SlotSize + 2 * Spacing;
	// the bar stays beside the group panel (layers, groups...), never over it
	float Left = 5.0f, RightEdge = Ui()->Screen()->w - 5.0f;
	const CUIRect &Panel = m_aUiLines[UI_LINE_PANEL];
	if(Panel.x >= 0.0f && Panel.y < Bar.y + Bar.h && Panel.y + Panel.h > Bar.y)
	{
		if(Panel.x + Panel.w / 2.0f < Ui()->Screen()->w / 2.0f)
			Left = std::max(Left, Panel.x + Panel.w + 3.0f);
		else
			RightEdge = std::min(RightEdge, Panel.x - 3.0f);
	}
	// not enough room on the right: the bar starts more to the left
	Bar.x = std::max(Left, std::min(Bar.x, RightEdge - Bar.w));
	Bar.w = std::max(0.0f, std::min(Bar.w, RightEdge - Bar.x));
	Bar.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.6f), IGraphics::CORNER_ALL, 4.0f);

	// holding the left button on the bar and moving left or right shows the slots that don't fit
	static float s_Scroll = 0.0f;
	static bool s_Pressing = false, s_Dragging = false;
	static float s_DragStartX = 0.0f, s_ScrollStart = 0.0f;
	const float MaxScroll = std::max(0.0f, (NumSlots + 1) * (SlotSize + Spacing) + Spacing - Bar.w);
	if(!Ui()->MouseButton(0))
	{
		if(!s_Pressing)
			s_Dragging = false; // stays one frame after the release, so the slot under the mouse isn't taken
		s_Pressing = false;
	}
	else if(!s_Pressing && Ui()->MouseButtonClicked(0) && Ui()->MouseInside(&Bar) && !Ui()->IsPopupHovered())
	{
		s_Pressing = true;
		s_DragStartX = Ui()->MouseX();
		s_ScrollStart = s_Scroll;
	}
	if(s_Pressing && absolute(Ui()->MouseX() - s_DragStartX) > 4.0f)
		s_Dragging = true;
	if(s_Dragging && s_Pressing)
		s_Scroll = s_ScrollStart - (Ui()->MouseX() - s_DragStartX);
	s_Scroll = std::clamp(s_Scroll, 0.0f, MaxScroll);

	static int s_aSlotIds[MAX_SAVED_BRUSHES];
	static int s_AddId;
	CUIRect Row;
	Bar.Margin(Spacing, &Row);
	Row.x -= s_Scroll;
	Row.w += s_Scroll;
	for(int i = 0; i < NumSlots; i++)
	{
		CUIRect Slot;
		Row.VSplitLeft(SlotSize, &Slot, &Row);
		Row.VSplitLeft(Spacing, nullptr, &Row);
		// slots half out of the bar are cut, not left out (moving the bar a little keeps them)
		if(Slot.x + Slot.w <= Bar.x)
			continue;
		if(Slot.x >= Bar.x + Bar.w)
			break;
		CUIRect Visible = Slot;
		Visible.x = std::max(Slot.x, Bar.x);
		Visible.w = std::min(Slot.x + Slot.w, Bar.x + Bar.w) - Visible.x;
		int Clicked = Ui()->DoButtonLogic(&s_aSlotIds[i], 0, &Visible, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT);
		if(s_Dragging)
			Clicked = 0;
		const bool Hot = Ui()->HotItem() == &s_aSlotIds[i];
		SSavedBrush &Brush = s_vSavedBrushes[i];
		const bool Empty = Brush.m_vpLayers.empty();
		Ui()->ClipEnable(&Bar);
		Slot.Draw(Hot ? ColorRGBA(0.5f, 0.5f, 0.5f, 0.8f) : Empty ? ColorRGBA(0.12f, 0.12f, 0.12f, 0.8f) : ColorRGBA(0.25f, 0.25f, 0.25f, 0.8f), IGraphics::CORNER_ALL, 3.0f);

		// preview of the brush
		float WorldW = 32.0f, WorldH = 32.0f;
		std::vector<CEditorMap *> vpRenderMaps(Brush.m_vpLayers.size(), Map());
		for(size_t l = 0; l < Brush.m_vpLayers.size(); l++)
		{
			CLayer *pLayer = Brush.m_vpLayers[l].get();
			if(HasImage(pLayer))
			{
				// a tileset the map doesn't have is drawn from the preview images
				LayerImage(pLayer) = FindImage(Map(), Brush.m_vImageNames[l]);
				if(LayerImage(pLayer) < 0 && !Brush.m_vImageNames[l].empty())
				{
					LayerImage(pLayer) = PreviewImage(this, Brush.m_vImageNames[l]);
					vpRenderMaps[l] = s_pPreviewMap;
				}
			}
			float W, H;
			pLayer->GetSize(&W, &H);
			if(pLayer->m_Type == LAYERTYPE_QUADS)
			{
				W = H = 0.0f;
				for(const CQuad &Quad : static_cast<CLayerQuads *>(pLayer)->m_vQuads)
					for(const auto &Point : Quad.m_aPoints)
					{
						W = std::max(W, fx2f(Point.x));
						H = std::max(H, fx2f(Point.y));
					}
			}
			WorldW = std::max(WorldW, W);
			WorldH = std::max(WorldH, H);
		}
		CUIRect Preview;
		Slot.Margin(2.0f, &Preview);
		const float Scale = std::max(WorldW / Preview.w, WorldH / Preview.h);
		const CUIRect *pScreen = Ui()->Screen();
		Ui()->ClipEnable(&Preview);
		Graphics()->MapScreen(CScreenRect(vec2(-Preview.x * Scale, -Preview.y * Scale), vec2((pScreen->w - Preview.x) * Scale, (pScreen->h - Preview.y) * Scale)));
		for(size_t l = 0; l < Brush.m_vpLayers.size(); l++)
			Brush.m_vpLayers[l]->Render(vpRenderMaps[l]);
		Ui()->MapScreen();
		Ui()->ClipDisable();

		// the key of the slot: 1-9, 0, then Ctrl+, Ctrl+Shift+ and Shift+1-9, 0
		static const char *const s_apLong[] = {"", "Ctrl+", "Ctrl+Shift+", "Shift+"};
		char aNumber[16];
		str_format(aNumber, sizeof(aNumber), "%s%d", s_apLong[i / 10], (i % 10 + 1) % 10);
		Ui()->DoLabel(&Slot, aNumber, 7.0f, TEXTALIGN_TL);
		Ui()->ClipDisable();

		if(Hot)
		{
			if(Empty)
				str_format(m_aTooltip, sizeof(m_aTooltip), "Empty slot [%s]: left click saves the current brush here.", aNumber);
			else
				str_format(m_aTooltip, sizeof(m_aTooltip), "Saved part [%s]: left click takes it, shift+click puts the current brush here too (copy it to many slots), right click deletes it. Hold the left button and move left or right to see more slots.", aNumber);
		}
		// an empty slot or shift+click: the current brush goes there (the same brush can be put into many slots)
		if(Clicked == 1 && (Empty || Input()->ShiftIsPressed()))
			SaveBrushToSlot(i);
		else if(Clicked == 1)
			UseBrushSlot(i);
		else if(Clicked == 2)
		{
			// the list just got shorter: stop drawing it this frame
			DeleteBrushSlot(i);
			break;
		}
	}

	CUIRect Add;
	Row.VSplitLeft(SlotSize, &Add, &Row);
	if(Add.x + Add.w <= Bar.x + Bar.w + 0.5f)
	{
		if(DoButton_Editor(&s_AddId, "+", 0, &Add, BUTTONFLAG_LEFT, "Save the current brush (all its layers) in a new slot."))
			SaveBrushToSlot();
	}
}

// the size of one copy of the brush in blocks: the biggest tile layer, else the quads
void CEditor::BrushCopySize(int *pW, int *pH)
{
	int W = 0, H = 0;
	for(const auto &pLayer : m_pBrush->m_vpLayers)
		if(pLayer->m_Type == LAYERTYPE_TILES)
		{
			W = std::max(W, static_cast<CLayerTiles *>(pLayer.get())->m_Width);
			H = std::max(H, static_cast<CLayerTiles *>(pLayer.get())->m_Height);
		}
	if(W == 0)
	{
		float MaxX = 0.0f, MaxY = 0.0f;
		for(const auto &pLayer : m_pBrush->m_vpLayers)
			if(pLayer->m_Type == LAYERTYPE_QUADS)
				for(const CQuad &Quad : static_cast<CLayerQuads *>(pLayer.get())->m_vQuads)
					for(const auto &Point : Quad.m_aPoints)
					{
						MaxX = std::max(MaxX, fx2f(Point.x));
						MaxY = std::max(MaxY, fx2f(Point.y));
					}
		W = std::max(1, (int)std::ceil(MaxX / 32.0f));
		H = std::max(1, (int)std::ceil(MaxY / 32.0f));
	}
	*pW = W;
	*pH = H;
}

void CEditor::ApplyBrushCopies(int Count, int Gap, int Direction)
{
	if(m_pBrush->IsEmpty() || Count < 2)
		return;
	int W, H;
	BrushCopySize(&W, &H);
	const int StepX = (Direction == 0 || Direction == 2) ? W + Gap : 0;
	const int StepY = (Direction == 1 || Direction == 2) ? H + Gap : 0;
	ApplyBrushCopiesStep(Count, ivec2(StepX, StepY));
}

// Count copies of the brush, each Step blocks after the one before, starting after the object at First.
// What was under the tile copies is kept, so the copies can be taken away again.
void CEditor::PlaceBrushCopies(const std::vector<std::shared_ptr<CLayer>> &vpTargets, const std::vector<std::shared_ptr<CLayer>> &vpBrush, ivec2 First, ivec2 Step, int Count)
{
	m_LastCopies.m_Valid = true;
	m_LastCopies.m_vpTargets = vpTargets;
	m_LastCopies.m_vpBrush = vpBrush;
	m_LastCopies.m_First = First;
	m_LastCopies.m_Step = Step;
	m_LastCopies.m_Count = Count;
	m_LastCopies.m_vBackups.clear();
	m_LastCopies.m_W = m_LastCopies.m_H = 1;
	for(const auto &pLayer : vpBrush)
		if(pLayer->m_Type == LAYERTYPE_TILES)
		{
			m_LastCopies.m_W = std::max(m_LastCopies.m_W, static_cast<CLayerTiles *>(pLayer.get())->m_Width);
			m_LastCopies.m_H = std::max(m_LastCopies.m_H, static_cast<CLayerTiles *>(pLayer.get())->m_Height);
		}
	for(int c = 1; c <= Count; c++)
	{
		const ivec2 Cell = First + Step * c;
		const vec2 Pos(Cell.x * 32.0f + 0.5f, Cell.y * 32.0f + 0.5f);
		for(size_t i = 0; i < vpTargets.size() && i < vpBrush.size(); i++)
		{
			CLayer *pTarget = vpTargets[i].get();
			CLayer *pBrushLayer = vpBrush[i].get();
			if(pTarget->m_Type != pBrushLayer->m_Type)
				continue;
			if(pTarget->m_Type == LAYERTYPE_TILES)
			{
				float W, H;
				pBrushLayer->GetSize(&W, &H);
				CUIRect Rect;
				Rect.x = Cell.x * 32.0f;
				Rect.y = Cell.y * 32.0f;
				Rect.w = W;
				Rect.h = H;
				auto pSaved = std::make_shared<CLayerGroup>(m_pBrush->Map());
				if(pTarget->BrushGrab(pSaved.get(), Rect) > 0 && !pSaved->m_vpLayers.empty())
					m_LastCopies.m_vBackups.push_back({vpTargets[i], pSaved->m_vpLayers[0], ivec2(std::max(0, Cell.x), std::max(0, Cell.y))});
			}
			pTarget->BrushPlace(pBrushLayer, Pos);
			pTarget->BrushDraw(pBrushLayer, Pos);
		}
	}
	// copies closer than their size (gap below 0) overlap: the empty blocks of a later copy (Destructive) erased the
	// blocks of the copy before. The earlier copies are drawn again without erasing: they fill only what became empty,
	// so a later copy's blocks still win where both have one
	const bool OldDestructive = m_BrushDrawDestructive;
	m_BrushDrawDestructive = false;
	for(int c = Count - 1; c >= 0; c--) // 0: the object the copies start from (the same brush)
	{
		const ivec2 Cell = First + Step * c;
		const vec2 Pos(Cell.x * 32.0f + 0.5f, Cell.y * 32.0f + 0.5f);
		if(std::abs(Step.x) >= m_LastCopies.m_W || std::abs(Step.y) >= m_LastCopies.m_H)
			break; // no overlap
		for(size_t i = 0; i < vpTargets.size() && i < vpBrush.size(); i++)
			if(vpTargets[i]->m_Type == LAYERTYPE_TILES && vpBrush[i]->m_Type == LAYERTYPE_TILES)
				vpTargets[i]->BrushDraw(vpBrush[i].get(), Pos);
	}
	m_BrushDrawDestructive = OldDestructive;
	Map()->RecordBrushDrawActions();
	m_CopiesLastStamp = First + Step * Count;
	m_CopiesHasLastStamp = true;
}

// takes the last copies away again (tile layers): what was there before comes back
void CEditor::RemoveLastCopies()
{
	if(!m_LastCopies.m_Valid)
		return;
	const bool OldDestructive = m_BrushDrawDestructive;
	m_BrushDrawDestructive = true;
	for(auto It = m_LastCopies.m_vBackups.rbegin(); It != m_LastCopies.m_vBackups.rend(); ++It)
		It->m_pTarget->BrushDraw(It->m_pSaved.get(), vec2(It->m_Origin.x * 32.0f + 0.5f, It->m_Origin.y * 32.0f + 0.5f));
	m_BrushDrawDestructive = OldDestructive;
	m_LastCopies.m_vBackups.clear();
}

// the brush becomes only its middle block (of each tile layer)
void CEditor::BrushToMiddleBlock()
{
	if(m_pBrush->IsEmpty())
	{
		ShowFileDialogError("Select an area first: its middle block becomes the brush.");
		return;
	}
	std::vector<std::shared_ptr<CLayer>> vpNew;
	for(const auto &pLayer : m_pBrush->m_vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_TILES)
			continue;
		const auto *pSrc = static_cast<CLayerTiles *>(pLayer.get());
		std::shared_ptr<CLayerTiles> pDst = NewTilesLike(m_pBrush->Map(), pSrc, 1, 1);
		CopyCell(pDst.get(), 0, 0, pSrc, pSrc->m_Width / 2, pSrc->m_Height / 2);
		vpNew.push_back(pDst);
	}
	if(!vpNew.empty())
		m_pBrush->m_vpLayers = vpNew;
}

// the brush becomes Count copies of itself, each one Step blocks from the one before (any way, also back)
void CEditor::ApplyBrushCopiesStep(int Count, ivec2 Step)
{
	if(m_pBrush->IsEmpty() || Count < 2 || Step == ivec2(0, 0))
		return;
	int W, H;
	BrushCopySize(&W, &H);
	const int StepX = Step.x, StepY = Step.y;
	// copies going left or up: the first one moves right or down so all fit
	const int BaseX = StepX < 0 ? -StepX * (Count - 1) : 0;
	const int BaseY = StepY < 0 ? -StepY * (Count - 1) : 0;
	const int TotalW = W + std::abs(StepX) * (Count - 1);
	const int TotalH = H + std::abs(StepY) * (Count - 1);
	if((long long)TotalW * TotalH > 4000000)
	{
		ShowFileDialogError("That is too big (%d×%d blocks).", TotalW, TotalH);
		return;
	}

	std::vector<std::shared_ptr<CLayer>> vpNew;
	for(const auto &pLayer : m_pBrush->m_vpLayers)
	{
		if(pLayer->m_Type == LAYERTYPE_TILES)
		{
			const auto *pSrc = static_cast<CLayerTiles *>(pLayer.get());
			std::shared_ptr<CLayerTiles> pDst = NewTilesLike(m_pBrush->Map(), pSrc, TotalW, TotalH);
			for(int c = 0; c < Count; c++)
				for(int y = 0; y < pSrc->m_Height; y++)
					for(int x = 0; x < pSrc->m_Width; x++)
						if(pSrc->m_pTiles[y * pSrc->m_Width + x].m_Index != 0) // empty blocks of a copy don't cover the copy before
							CopyCell(pDst.get(), BaseX + c * StepX + x, BaseY + c * StepY + y, pSrc, x, y);
			vpNew.push_back(pDst);
		}
		else if(pLayer->m_Type == LAYERTYPE_QUADS)
		{
			auto pDst = std::static_pointer_cast<CLayerQuads>(pLayer->Duplicate());
			const std::vector<CQuad> vOne = pDst->m_vQuads;
			pDst->m_vQuads.clear();
			for(int c = 0; c < Count; c++)
				for(CQuad Quad : vOne)
				{
					for(auto &Point : Quad.m_aPoints)
					{
						Point.x += f2fx((BaseX + c * StepX) * 32.0f);
						Point.y += f2fx((BaseY + c * StepY) * 32.0f);
					}
					pDst->m_vQuads.push_back(Quad);
				}
			vpNew.push_back(pDst);
		}
		else
			vpNew.push_back(pLayer);
	}
	m_pBrush->m_vpLayers = vpNew;
}

CUi::EPopupMenuFunctionResult CEditor::PopupBrushCopies(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	int &s_Count = pEditor->m_BrushCopiesCount;
	static int s_Gap = 1;
	static int s_Direction = 0;
	static const char *s_apDirections[] = {"Right", "Down", "Diagonal"};
	static int s_PlacedGap = 0; // the gap of the placed copies when the menu opened
	static bool s_Opposite = false; // the copies go to the other side of the first object
	SLastCopies &Last = pEditor->m_LastCopies;

	// just opened after placing copies with Shift: show their gap and way
	if(pEditor->m_CopiesPopupInit)
	{
		pEditor->m_CopiesPopupInit = false;
		if(Last.m_Valid)
		{
			s_Direction = Last.m_Step.x != 0 && Last.m_Step.y != 0 ? 2 : (Last.m_Step.x != 0 ? 0 : 1);
			s_Gap = Last.m_Step.x != 0 ? std::abs(Last.m_Step.x) - Last.m_W : std::abs(Last.m_Step.y) - Last.m_H;
			s_PlacedGap = s_Gap;
		}
		s_Opposite = !Last.m_Valid && s_Gap < 0;
	}

	CUIRect Row;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, Last.m_Valid ? "Last copies" : "Brush copies", 10.0f, TEXTALIGN_MC);

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_CountId;
	s_Count = pEditor->UiDoValueSelector(&s_CountId, &Row, "Copies", s_Count, 1, 100, 1, 10.0f, "How many copies besides the first object.", false, false, IGraphics::CORNER_ALL).m_Value;

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_GapId;
	{
		const int OldGap = s_Gap;
		s_Gap = pEditor->UiDoValueSelector(&s_GapId, &Row, "Gap", s_Gap, -100, 100, 1, 10.0f, "Empty blocks between the copies (below 0 they overlap and go to the other side).", false, false, IGraphics::CORNER_ALL).m_Value;
		if((OldGap < 0) != (s_Gap < 0))
			s_Opposite = s_Gap < 0; // below 0 the copies go to the other side by themselves
	}

	// the way of placed copies stays as they were placed, only brush copies choose it
	if(!Last.m_Valid)
	{
		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_DirectionId;
		char aDirection[32];
		str_format(aDirection, sizeof(aDirection), "Way: %s", s_apDirections[s_Direction]);
		const int DirClick = pEditor->DoButton_Editor(&s_DirectionId, aDirection, 0, &Row, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Which way the copies go. Click to change.");
		if(DirClick == 1)
			s_Direction = (s_Direction + 1) % 3;
		else if(DirClick == 2)
			s_Direction = (s_Direction + 2) % 3;
	}

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_OppositeId;
	if(pEditor->DoButton_Editor(&s_OppositeId, s_Opposite ? "Side: opposite" : "Side: normal", s_Opposite, &Row, BUTTONFLAG_LEFT, "Opposite: the copies go to the other side of the first object (left instead of right, up instead of down)."))
		s_Opposite = !s_Opposite;

	// what it makes, shown on the map: the placed copies keep their way (left or right, up or down) with the new gap
	SCopiesPreview &Preview = pEditor->m_CopiesPreview;
	{
		int W = Last.m_W, H = Last.m_H, Sx = 1, Sy = 1;
		ivec2 First = Last.m_First;
		if(Last.m_Valid)
		{
			Sx = Last.m_Step.x < 0 ? -1 : 1;
			Sy = Last.m_Step.y < 0 ? -1 : 1;
		}
		else
		{
			pEditor->BrushCopySize(&W, &H);
			First = pEditor->m_CopiesLastStamp;
		}
		if(Last.m_Valid)
		{
			// placed copies go any way (not only along an axis): they keep it, the gap grows or shrinks the same on both axes
			const int Change = s_Gap - s_PlacedGap;
			Preview.m_Step = ivec2(Last.m_Step.x == 0 ? 0 : Sx * std::max(1, std::abs(Last.m_Step.x) + Change), Last.m_Step.y == 0 ? 0 : Sy * std::max(1, std::abs(Last.m_Step.y) + Change));
		}
		else
			Preview.m_Step = ivec2((s_Direction == 0 || s_Direction == 2) ? Sx * (W + s_Gap) : 0, (s_Direction == 1 || s_Direction == 2) ? Sy * (H + s_Gap) : 0);
		if(s_Opposite)
			Preview.m_Step = -Preview.m_Step;
		Preview.m_First = First;
		Preview.m_Count = s_Count;
		Preview.m_W = W;
		Preview.m_H = H;
		Preview.m_Time = (Last.m_Valid || (pEditor->m_CopiesHasLastStamp && !pEditor->m_pBrush->IsEmpty())) ? pEditor->Client()->GlobalTime() : -1.0;
	}

	View.HSplitTop(6.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_ApplyId;
	if(pEditor->DoButton_Editor(&s_ApplyId, "Make copies", 0, &Row, BUTTONFLAG_LEFT, Last.m_Valid ? "The red copies are taken away and the yellow ones are made; the first object stays." : "Make the copies shown on the map, next to where the brush was taken from (or placed last). Without that spot the brush becomes the copies, to place with a click."))
	{
		if(Last.m_Valid)
		{
			const ivec2 Step = Preview.m_Step;
			if(Step == ivec2(0, 0))
				return CUi::POPUP_KEEP_OPEN;
			pEditor->RemoveLastCopies();
			const std::vector<std::shared_ptr<CLayer>> vpTargets = Last.m_vpTargets, vpBrush = Last.m_vpBrush;
			pEditor->PlaceBrushCopies(vpTargets, vpBrush, Last.m_First, Step, s_Count);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->m_pBrush->IsEmpty())
			pEditor->ShowFileDialogError("Select an area for the brush first.");
		else if(pEditor->m_CopiesHasLastStamp && Preview.m_Step != ivec2(0, 0))
		{
			// the copies go on the map right away, from where the brush was taken (or placed last): it needs no placing
			std::vector<std::shared_ptr<CLayer>> vpTargets, vpBrush;
			const size_t NumSel = pEditor->Map()->m_vSelectedLayers.size();
			for(size_t k = 0; k < NumSel; k++)
			{
				std::shared_ptr<CLayer> pLayer = pEditor->Map()->SelectedLayer(k);
				if(!pLayer)
					continue;
				const size_t BrushIndex = pEditor->m_pBrush->m_vpLayers.size() != NumSel ? 0 : k;
				vpTargets.push_back(pLayer);
				vpBrush.push_back(pEditor->m_pBrush->m_vpLayers[BrushIndex]->Duplicate());
			}
			if(vpTargets.empty())
				pEditor->ShowFileDialogError("Select the layers to put the copies in first.");
			else
			{
				pEditor->PlaceBrushCopies(vpTargets, vpBrush, pEditor->m_CopiesLastStamp, Preview.m_Step, s_Count);
				return CUi::POPUP_CLOSE_CURRENT;
			}
		}
		else
		{
			if(s_Opposite)
				pEditor->ApplyBrushCopiesStep(s_Count + 1, Preview.m_Step);
			else
				pEditor->ApplyBrushCopies(s_Count + 1, s_Gap, s_Direction);
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

// Ctrl+drag: the new area joins the brush at its place relative to the area grabbed before; tile layers only
void CEditor::MergeGrabIntoBrush(const std::shared_ptr<CLayerGroup> &pAdded, ivec2 AddedOrigin)
{
	if(pAdded->m_vpLayers.size() != m_pBrush->m_vpLayers.size())
		return;
	for(size_t k = 0; k < m_pBrush->m_vpLayers.size(); k++)
		if(m_pBrush->m_vpLayers[k]->m_Type != LAYERTYPE_TILES || pAdded->m_vpLayers[k]->m_Type != LAYERTYPE_TILES)
		{
			ShowFileDialogError("Adding areas with Ctrl works with tile layers only.");
			return;
		}

	const ivec2 OldOrigin = m_LastGrabOrigin;
	ivec2 Min = ivec2(std::min(OldOrigin.x, AddedOrigin.x), std::min(OldOrigin.y, AddedOrigin.y));
	std::vector<std::shared_ptr<CLayer>> vpNew;
	for(size_t k = 0; k < m_pBrush->m_vpLayers.size(); k++)
	{
		const auto *pOld = static_cast<CLayerTiles *>(m_pBrush->m_vpLayers[k].get());
		const auto *pAdd = static_cast<CLayerTiles *>(pAdded->m_vpLayers[k].get());
		const int MaxX = std::max(OldOrigin.x + pOld->m_Width, AddedOrigin.x + pAdd->m_Width);
		const int MaxY = std::max(OldOrigin.y + pOld->m_Height, AddedOrigin.y + pAdd->m_Height);
		const int W = MaxX - Min.x, H = MaxY - Min.y;
		if((long long)W * H > 4000000)
		{
			ShowFileDialogError("The areas are too far apart.");
			return;
		}
		std::shared_ptr<CLayerTiles> pDst = NewTilesLike(m_pBrush->Map(), pOld, W, H);
		for(int y = 0; y < pOld->m_Height; y++)
			for(int x = 0; x < pOld->m_Width; x++)
				CopyCell(pDst.get(), OldOrigin.x - Min.x + x, OldOrigin.y - Min.y + y, pOld, x, y);
		for(int y = 0; y < pAdd->m_Height; y++)
			for(int x = 0; x < pAdd->m_Width; x++)
				if(pAdd->m_pTiles[y * pAdd->m_Width + x].m_Index != 0)
					CopyCell(pDst.get(), AddedOrigin.x - Min.x + x, AddedOrigin.y - Min.y + y, pAdd, x, y);
		vpNew.push_back(pDst);
	}
	m_pBrush->m_vpLayers = vpNew;
	m_LastGrabOrigin = Min;
	m_CopiesLastStamp = Min; // copies start from the grabbed areas
	m_CopiesHasLastStamp = true;
}
