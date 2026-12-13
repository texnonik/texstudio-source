#include "editor.h"
#include "editor_actions.h"

#include <base/hash.h>
#include <base/io.h>

#include <engine/keys.h>

#include <game/client/gameclient.h>
#include <game/mapitems.h>

void CEditor::FillGameTiles(EGameTileOp FillTile) const
{
	std::shared_ptr<CLayerTiles> pTileLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(pTileLayer)
		pTileLayer->FillGameTiles(FillTile);
}

bool CEditor::CanFillGameTiles() const
{
	std::shared_ptr<CLayerTiles> pTileLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(pTileLayer)
		return pTileLayer->CanFillGameTiles();
	return false;
}

void CEditor::AddQuadOrSound()
{
	std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(0);
	if(!pLayer)
		return;
	if(pLayer->m_Type != LAYERTYPE_QUADS && pLayer->m_Type != LAYERTYPE_SOUNDS)
		return;

	std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();

	CScreenRect GroupRect = pGroup->Mapping();
	int x = GroupRect.m_TopLeft.x + GroupRect.Width() / 2;
	int y = GroupRect.m_TopLeft.y + GroupRect.Height() / 2;
	if(m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr && Input()->KeyPress(KEY_Q) && Input()->ModifierIsPressed())
	{
		x += MapView()->MouseWorldPos().x - (MapView()->GetWorldOffset().x * pGroup->m_ParallaxX / 100) - pGroup->m_OffsetX;
		y += MapView()->MouseWorldPos().y - (MapView()->GetWorldOffset().y * pGroup->m_ParallaxY / 100) - pGroup->m_OffsetY;
	}

	if(pLayer->m_Type == LAYERTYPE_QUADS)
		Map()->m_EditorHistory.Execute(std::make_shared<CEditorActionNewEmptyQuad>(Map(), Map()->m_SelectedGroup, Map()->m_vSelectedLayers[0], x, y));
	else if(pLayer->m_Type == LAYERTYPE_SOUNDS)
		Map()->m_EditorHistory.Execute(std::make_shared<CEditorActionNewEmptySound>(Map(), Map()->m_SelectedGroup, Map()->m_vSelectedLayers[0], x, y));
}

void CEditor::AddGroup()
{
	Map()->NewGroup();
	Map()->m_SelectedGroup = Map()->m_vpGroups.size() - 1;
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionGroup>(Map(), Map()->m_SelectedGroup, false));
}

void CEditor::AddSoundLayer()
{
	std::shared_ptr<CLayer> pSoundLayer = std::make_shared<CLayerSounds>(Map());
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pSoundLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->m_Collapse = false;
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddTileLayer()
{
	std::shared_ptr<CLayer> pTileLayer = std::make_shared<CLayerTiles>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pTileLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->m_Collapse = false;
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddQuadsLayer()
{
	std::shared_ptr<CLayer> pQuadLayer = std::make_shared<CLayerQuads>(Map());
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pQuadLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->m_Collapse = false;
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddSwitchLayer()
{
	std::shared_ptr<CLayer> pSwitchLayer = std::make_shared<CLayerSwitch>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->MakeSwitchLayer(pSwitchLayer);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pSwitchLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddSwitch2Layer()
{
	std::shared_ptr<CLayerSwitch> pSwitchLayer = std::make_shared<CLayerSwitch>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	pSwitchLayer->m_IsSwitch2 = true;
	str_copy(pSwitchLayer->m_aName, "Switch 2");
	Map()->MakeSwitchLayer(pSwitchLayer);	ShowFileDialogError("Switch 2 layer added. Note: it works only on TexStudio servers, not on DDNet servers.");

	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pSwitchLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddFrontLayer()
{
	std::shared_ptr<CLayer> pFrontLayer = std::make_shared<CLayerFront>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->MakeFrontLayer(pFrontLayer);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pFrontLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddTuneLayer()
{
	std::shared_ptr<CLayer> pTuneLayer = std::make_shared<CLayerTune>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->MakeTuneLayer(pTuneLayer);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pTuneLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddSpeedupLayer()
{
	std::shared_ptr<CLayer> pSpeedupLayer = std::make_shared<CLayerSpeedup>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->MakeSpeedupLayer(pSpeedupLayer);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pSpeedupLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddTeleLayer()
{
	std::shared_ptr<CLayer> pTeleLayer = std::make_shared<CLayerTele>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	Map()->MakeTeleLayer(pTeleLayer);
	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pTeleLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

void CEditor::AddTele2Layer()
{
	std::shared_ptr<CLayerTele> pTeleLayer = std::make_shared<CLayerTele>(Map(), Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height);
	pTeleLayer->m_IsTele2 = true;
	str_copy(pTeleLayer->m_aName, "Tele 2");
	Map()->MakeTeleLayer(pTeleLayer);	ShowFileDialogError("Tele 2 layer added. Note: it works only on TexStudio servers, not on DDNet servers.");

	Map()->m_vpGroups[Map()->m_SelectedGroup]->AddLayer(pTeleLayer);
	int LayerIndex = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	m_pBrush->Clear();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
}

bool CEditor::IsNonGameTileLayerSelected() const
{
	std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(0);
	if(!pLayer)
		return false;
	if(pLayer->m_Type != LAYERTYPE_TILES)
		return false;
	if(
		pLayer == Map()->m_pGameLayer ||
		pLayer == Map()->m_pFrontLayer ||
		pLayer == Map()->m_pSwitchLayer ||
		pLayer == Map()->m_pSwitch2Layer ||
		pLayer == Map()->m_pTeleLayer ||
		pLayer == Map()->m_pTele2Layer ||
		pLayer == Map()->m_pSpeedupLayer ||
		pLayer == Map()->m_pTuneLayer)
		return false;

	return true;
}

void CEditor::LayerSelectImage()
{
	if(!IsNonGameTileLayerSelected())
		return;

	std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(0);
	std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);

	static SLayerPopupContext s_LayerPopupContext = {};
	s_LayerPopupContext.m_pEditor = this;
	Ui()->DoPopupMenu(&s_LayerPopupContext, Ui()->MouseX(), Ui()->MouseY(), 150, 318, &s_LayerPopupContext, PopupLayer);
	PopupSelectImageInvoke(pTiles->m_Image, Ui()->MouseX(), Ui()->MouseY());
}

void CEditor::MapDetails()
{
	const CUIRect *pScreen = Ui()->Screen();
	Map()->m_MapInfoTmp.Copy(Map()->m_MapInfo);
	static SPopupMenuId s_PopupMapInfoId;
	constexpr float PopupWidth = 400.0f;
	constexpr float PopupHeight = 170.0f;
	Ui()->DoPopupMenu(
		&s_PopupMapInfoId,
		pScreen->w / 2.0f - PopupWidth / 2.0f,
		pScreen->h / 2.0f - PopupHeight / 2.0f,
		PopupWidth,
		PopupHeight,
		this,
		PopupMapInfo);
	Ui()->SetActiveItem(nullptr);
}

void CEditor::GotoPosition()
{
	static SPopupMenuId s_PopupGotoId;
	Ui()->DoPopupMenu(&s_PopupGotoId, Ui()->MouseX(), Ui()->MouseY(), 120.0f, 52.0f, this, PopupGoto);
	Ui()->SetActiveItem(nullptr);
}

void CEditor::DeleteSelectedLayer()
{
	std::shared_ptr<CLayer> pCurrentLayer = Map()->SelectedLayer(0);
	if(!pCurrentLayer)
		return;
	if(Map()->m_pGameLayer == pCurrentLayer)
		return;

	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionDeleteLayer>(Map(), Map()->m_SelectedGroup, Map()->m_vSelectedLayers[0]));

	if(pCurrentLayer == Map()->m_pFrontLayer)
		Map()->m_pFrontLayer = nullptr;
	if(pCurrentLayer == Map()->m_pTeleLayer)
		Map()->m_pTeleLayer = nullptr;
	if(pCurrentLayer == Map()->m_pTele2Layer)
		Map()->m_pTele2Layer = nullptr;
	if(pCurrentLayer == Map()->m_pSpeedupLayer)
		Map()->m_pSpeedupLayer = nullptr;
	if(pCurrentLayer == Map()->m_pSwitchLayer)
		Map()->m_pSwitchLayer = nullptr;
	if(pCurrentLayer == Map()->m_pSwitch2Layer)
		Map()->m_pSwitch2Layer = nullptr;
	if(pCurrentLayer == Map()->m_pTuneLayer)
		Map()->m_pTuneLayer = nullptr;
	Map()->m_vpGroups[Map()->m_SelectedGroup]->DeleteLayer(Map()->m_vSelectedLayers[0]);

	Map()->SelectPreviousLayer();
}

// TexStudio play test: F5 (and File > Test map locally) saves a copy of the map as it is in the editor now,
// the editor closes and a new local server of this TexStudio plays that copy (never the server you are on).
// Shift+F5: the copy's only spawn is where the camera looks, so the tee starts right in the part being made
static constexpr const char *PLAY_TEST_MAP = "maps/_texstudio_test.map";

// the game may have loaded the play test copy straight from maps/: before a new copy replaces it, the old one
// is kept as downloadedmaps/_texstudio_test_<sha256>.map, where the staged map swap finds its base map
// (else the swap falls back to a normal load); older kept copies are removed
void CEditor::KeepPlayTestBase()
{
	void *pData = nullptr;
	unsigned Size = 0;
	if(!Storage()->ReadFile(PLAY_TEST_MAP, IStorage::TYPE_SAVE, &pData, &Size))
		return;
	char aSha256[SHA256_MAXSTRSIZE];
	sha256_str(sha256(pData, Size), aSha256, sizeof(aSha256));
	char aKeep[IO_MAX_PATH_LENGTH];
	str_format(aKeep, sizeof(aKeep), "_texstudio_test_%s.map", aSha256);
	std::vector<std::string> vOld;
	Storage()->ListDirectory(IStorage::TYPE_SAVE, "downloadedmaps", [](const char *pName, int IsDir, int StorageType, void *pUser) {
		if(!IsDir && str_startswith(pName, "_texstudio_test_") && str_endswith(pName, ".map"))
			static_cast<std::vector<std::string> *>(pUser)->push_back(pName);
		return 0;
	}, &vOld);
	char aPath[IO_MAX_PATH_LENGTH];
	for(const std::string &Name : vOld)
		if(Name != aKeep)
		{
			str_format(aPath, sizeof(aPath), "downloadedmaps/%s", Name.c_str());
			Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE);
		}
	str_format(aPath, sizeof(aPath), "downloadedmaps/%s", aKeep);
	if(!Storage()->FileExists(aPath, IStorage::TYPE_SAVE))
	{
		Storage()->CreateFolder("downloadedmaps", IStorage::TYPE_SAVE);
		if(IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE))
		{
			io_write(File, pData, Size);
			io_close(File);
		}
	}
	free(pData);
}

// writes the play test copy of pMap; Spawn.x >= 0 = its only spawn is there (Shift+F5)
bool CEditor::SavePlayTestCopy(CEditorMap *pMap, ivec2 Spawn)
{
	bool Failed = false;
	const auto &&ErrorHandler = [this, &Failed](const char *pErrorMessage) {
		Failed = true;
		ShowFileDialogError("%s", pErrorMessage);
	};
	KeepPlayTestBase();
	std::shared_ptr<CLayerTiles> pGame = pMap->m_pGameLayer;
	if(Spawn.x < 0 || !pGame || Spawn.x >= pGame->m_Width || Spawn.y >= pGame->m_Height)
		return pMap->Save(PLAY_TEST_MAP, ErrorHandler) && !Failed;
	std::shared_ptr<CLayerTiles> pFront = pMap->m_pFrontLayer;

	// the other spawns are removed in the copy, put back after saving
	struct SOld
	{
		CLayerTiles *m_pLayer;
		int m_X, m_Y;
		CTile m_Tile;
	};
	std::vector<SOld> vOld;
	for(CLayerTiles *pLayer : {pGame.get(), pFront.get()})
	{
		if(!pLayer)
			continue;
		for(int y = 0; y < pLayer->m_Height; y++)
			for(int x = 0; x < pLayer->m_Width; x++)
			{
				const int Index = pLayer->GetTile(x, y).m_Index;
				if(Index >= ENTITY_OFFSET + ENTITY_SPAWN && Index <= ENTITY_OFFSET + ENTITY_SPAWN_BLUE)
				{
					vOld.push_back({pLayer, x, y, pLayer->GetTile(x, y)});
					pLayer->m_pTiles[y * pLayer->m_Width + x] = CTile{};
				}
			}
	}
	vOld.push_back({pGame.get(), Spawn.x, Spawn.y, pGame->GetTile(Spawn.x, Spawn.y)});
	CTile SpawnTile{};
	SpawnTile.m_Index = ENTITY_OFFSET + ENTITY_SPAWN;
	pGame->m_pTiles[Spawn.y * pGame->m_Width + Spawn.x] = SpawnTile;

	const bool Saved = pMap->Save(PLAY_TEST_MAP, ErrorHandler) && !Failed;
	for(auto It = vOld.rbegin(); It != vOld.rend(); ++It)
		It->m_pLayer->m_pTiles[It->m_Y * It->m_pLayer->m_Width + It->m_X] = It->m_Tile;
	return Saved;
}

void CEditor::UpdatePlayTest()
{
	// saving the tested map while its test server runs also writes the copy; the copy's save then
	// reloads the server like on co-create (staged_hot_reload, see the save finish jobs)
	if(m_PlayTestResave)
	{
		m_PlayTestResave = false;
		CGameClient *pGameClient = (CGameClient *)Kernel()->RequestInterface<IGameClient>();
		for(const auto &pMap : m_vpMaps)
			if(pMap.get() == m_pPlayTestMap && pMap->m_pGameLayer && pGameClient->m_LocalServer.IsServerRunning())
			{
				SavePlayTestCopy(pMap.get(), m_PlayTestSpawn);
				break;
			}
	}

	if(!m_PlayTestPending)
	{
		if(m_PlayTestRequest == 0 && Input()->KeyPress(KEY_F5) && m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr)
			m_PlayTestRequest = Input()->ShiftIsPressed() ? 2 : 1;
		const int Request = m_PlayTestRequest;
		m_PlayTestRequest = 0;
		if(Request == 0 || !Map()->m_pGameLayer)
			return;
		ivec2 Spawn(-1, -1);
		if(Request == 2)
		{
			std::shared_ptr<CLayerTiles> pGame = Map()->m_pGameLayer;
			std::shared_ptr<CLayerTiles> pFront = Map()->m_pFrontLayer;
			const auto Free = [&](int x, int y) {
				return x >= 0 && y >= 0 && x < pGame->m_Width && y < pGame->m_Height && pGame->GetTile(x, y).m_Index == 0 && (!pFront || pFront->GetTile(x, y).m_Index == 0);
			};
			// the empty block nearest to the middle of the screen
			const vec2 Center = (MapView()->GetWorldOffset() + MapView()->GetEditorOffset()) / 32.0f;
			const ivec2 Mid(std::floor(Center.x), std::floor(Center.y));
			for(int r = 0; r < 64 && Spawn.x < 0; r++)
				for(int dy = -r; dy <= r && Spawn.x < 0; dy++)
					for(int dx = -r; dx <= r && Spawn.x < 0; dx++)
						if(std::max(std::abs(dx), std::abs(dy)) == r && Free(Mid.x + dx, Mid.y + dy))
							Spawn = ivec2(Mid.x + dx, Mid.y + dy);
			if(Spawn.x < 0)
			{
				ShowFileDialogError("No empty block near the middle of the screen to start from.");
				return;
			}
		}
		m_PlayTestPending = SavePlayTestCopy(Map(), Spawn);
		if(m_PlayTestPending)
		{
			m_pPlayTestMap = Map();
			m_PlayTestSpawn = Spawn;
		}
		return;
	}

	// wait until the copy is written
	if(IsSaving(PLAY_TEST_MAP))
		return;
	m_PlayTestPending = false;
	CGameClient *pGameClient = (CGameClient *)Kernel()->RequestInterface<IGameClient>();
	if(pGameClient->m_LocalServer.IsServerRunning())
		pGameClient->m_LocalServer.KillServer();
	if(pGameClient->m_LocalServer.RunServer({"sv_register 0", "change_map _texstudio_test"}))
	{
		OnClose();
		g_Config.m_ClEditor = 0;
		pGameClient->m_LocalServer.Connect("_texstudio_test");
	}
	else
		ShowFileDialogError("Local server could not be started.");
}

void CEditor::TestMapLocally()
{
	// TexStudio: same as F5, the map as it is in the editor on a new local server
	m_PlayTestRequest = 1;
}
