// Auto terrain: fills the selected areas with new terrain made from the 48 columns next to them (see
// texstudio_terrain_plan.h): when there is a way (corridor) next to the area, a new ceiling and floor are made from its
// own up and down moves and the cells are copied along its walls; else the columns are stitched together again in a
// new order where they fit. With both sides the one way from the left moves to the right side's way. It works
// in the selected layers of all selected groups: game, front, tele and tile layers get the tiles, quad layers get
// copies of the quads of the columns that were used.

#include "editor.h"
#include "editor_actions.h"
#include "texstudio_terrain_plan.h"

#include <base/str.h>

#include <engine/font_icons.h>

#include <game/editor/mapitems/layer_quads.h>
#include <game/editor/mapitems/layer_tele.h>
#include <game/editor/mapitems/layer_tiles.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace
{
enum
{
	SIDE_AUTO,
	SIDE_LEFT,
	SIDE_RIGHT,
	SIDE_BOTH,
};

struct SAutoTerrainSettings
{
	int m_Side = SIDE_AUTO;
	TerrainPlan::SSettings m_Plan;
};
constexpr int TERRAIN_LOOK = 48; // columns looked at on each side
constexpr int TERRAIN_TRIES = 30; // new tries when a tee can't fly through
SAutoTerrainSettings s_AutoTerrain;
// its own areas, in game tiles; they go when another map is opened
std::vector<CDoodadTool::SArea> s_vTerrainAreas;
const CEditorMap *s_pTerrainMap = nullptr; // only compared
SPopupMenuId s_PopupAutoTerrainId;
vec2 s_TerrainPopupPos = vec2(0.0f, 0.0f);
char s_aAutoTerrainStatus[256] = "";
std::shared_ptr<IEditorAction> s_pLastAutoTerrain; // Generate replaces it while it is the last thing done

struct STerrainLayer
{
	int m_Group;
	int m_Layer;
	std::shared_ptr<CLayer> m_pLayer;
	int m_Ox, m_Oy; // the group offset in tiles
	bool m_Tele = false; // tele layer: its numbers are copied too
};

CTile ReadTile(const STerrainLayer &L, int X, int Y)
{
	const CLayerTiles *pTiles = static_cast<const CLayerTiles *>(L.m_pLayer.get());
	X += L.m_Ox;
	Y += L.m_Oy;
	if(X < 0 || Y < 0 || X >= pTiles->m_Width || Y >= pTiles->m_Height)
		return CTile{0};
	return pTiles->m_pTiles[Y * pTiles->m_Width + X];
}

bool SameTile(const CTile &A, const CTile &B)
{
	return A.m_Index == B.m_Index && (A.m_Index == 0 || A.m_Flags == B.m_Flags);
}

}

void CEditor::GenerateAutoTerrain()
{
	if(!Map()->m_pGameLayer)
	{
		str_copy(s_aAutoTerrainStatus, "The map has no game layer.");
		return;
	}
	// the areas are the shared ones of the area tools (selected like copy areas)
	const std::vector<CDoodadTool::SArea> &vAreas = m_DoodadTool.m_vAreas;
	if(vAreas.empty())
	{
		str_copy(s_aAutoTerrainStatus, "Select an area first (Select area).");
		return;
	}

	// the selected layers of all selected groups; a click on a group (or folder) takes all its layers
	Map()->CleanExtraSelection();
	std::vector<std::shared_ptr<CLayer>> vpSelected;
	if(m_LastListClickGroup && Map()->m_SelectedGroup >= 0 && Map()->m_SelectedGroup < (int)Map()->m_vpGroups.size())
		vpSelected = Map()->m_vpGroups[Map()->m_SelectedGroup]->m_vpLayers;
	else
		for(size_t i = 0; i < Map()->m_vSelectedLayers.size(); i++)
			if(std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(i))
				vpSelected.push_back(pLayer);
	for(const auto &pLayer : Map()->m_vpExtraSelectedLayers)
		vpSelected.push_back(pLayer);
	std::vector<STerrainLayer> vTiles, vQuads;
	for(const auto &pLayer : vpSelected)
	{
		const int Group = Map()->FindLayerGroup(pLayer);
		if(Group < 0)
			continue;
		const auto &pGroup = Map()->m_vpGroups[Group];
		const int Layer = std::find(pGroup->m_vpLayers.begin(), pGroup->m_vpLayers.end(), pLayer) - pGroup->m_vpLayers.begin();
		STerrainLayer L{Group, Layer, pLayer, (int)std::round(pGroup->m_OffsetX / 32.0f), (int)std::round(pGroup->m_OffsetY / 32.0f)};
		if(pLayer->m_Type == LAYERTYPE_TILES)
		{
			const CLayerTiles *pTiles = static_cast<const CLayerTiles *>(pLayer.get());
			// speedup, switch and tune keep more than a tile index: left alone; tele is copied with its numbers
			L.m_Tele = pTiles->m_HasTele;
			if(!pTiles->m_HasSpeedup && !pTiles->m_HasSwitch && !pTiles->m_HasTune)
				vTiles.push_back(L);
		}
		else if(pLayer->m_Type == LAYERTYPE_QUADS)
			vQuads.push_back(L);
	}
	if(vTiles.empty() && vQuads.empty())
	{
		str_copy(s_aAutoTerrainStatus, "Select the layers to fill (game, tile or quad layers, or several groups).");
		return;
	}

	const int MapW = Map()->m_pGameLayer->m_Width, MapH = Map()->m_pGameLayer->m_Height;
	std::mt19937 Rng(std::random_device{}()); // every generation is a new one
	// what is a wall for the joining path: the game layer's solid blocks, else any block of the first tile layer
	const STerrainLayer *pRef = nullptr;
	for(const STerrainLayer &L : vTiles)
		if(L.m_pLayer == Map()->m_pGameLayer)
			pRef = &L;
	for(const STerrainLayer &L : vTiles)
		if(!pRef && !L.m_Tele)
			pRef = &L;
	const bool RefGame = pRef && pRef->m_pLayer == Map()->m_pGameLayer;
	const auto Solid = [&](int x, int y) {
		if(!pRef)
			return false;
		const int Index = ReadTile(*pRef, x, y).m_Index;
		return RefGame ? (Index == TILE_SOLID || Index == TILE_NOHOOK) : Index != 0;
	};
	// what a tee can't fly through: hook, unhook and hookthrough blocks of the game and front layers
	const auto TeeBlocked = [&](int x, int y) {
		const auto Stops = [](int Index) { return Index == TILE_SOLID || Index == TILE_NOHOOK || Index == TILE_THROUGH_CUT || Index == TILE_THROUGH || Index == TILE_THROUGH_ALL || Index == TILE_THROUGH_DIR; };
		if(x == TerrainPlan::EMPTY_X)
			return false; // made empty: air
		if(x < 0 || y < 0 || x >= MapW || y >= MapH)
			return true;
		if(Stops(Map()->m_pGameLayer->GetTile(x, y).m_Index))
			return true;
		return Map()->m_pFrontLayer && x < Map()->m_pFrontLayer->m_Width && y < Map()->m_pFrontLayer->m_Height && Stops(Map()->m_pFrontLayer->GetTile(x, y).m_Index);
	};
	std::vector<std::vector<CQuad>> vvNewQuads(vQuads.size());
	int Made = 0, TilesChanged = 0, Blocked = 0;
	// the areas are one selection (it is often many small areas): areas that touch are filled as one, planned in their
	// box, and only their own cells are written
	std::vector<int> vComp(MapW * MapH, 0);
	for(const CDoodadTool::SArea &Area : vAreas)
		for(int y = std::max(std::min(Area.m_Y0, Area.m_Y1), 0); y <= std::min(std::max(Area.m_Y0, Area.m_Y1), MapH - 1); y++)
			for(int x = std::max(std::min(Area.m_X0, Area.m_X1), 0); x <= std::min(std::max(Area.m_X0, Area.m_X1), MapW - 1); x++)
				vComp[y * MapW + x] = -1;
	std::vector<CDoodadTool::SArea> vBoxes;
	for(int s = 0; s < MapW * MapH; s++)
	{
		if(vComp[s] != -1)
			continue;
		const int Id = vBoxes.size() + 1;
		CDoodadTool::SArea Box{s % MapW, s / MapW, s % MapW, s / MapW};
		std::vector<int> vStack = {s};
		vComp[s] = Id;
		while(!vStack.empty())
		{
			const int k = vStack.back(), x = k % MapW, y = k / MapW;
			vStack.pop_back();
			Box = {std::min(Box.m_X0, x), std::min(Box.m_Y0, y), std::max(Box.m_X1, x), std::max(Box.m_Y1, y)};
			const int aN[4] = {x > 0 ? k - 1 : -1, x + 1 < MapW ? k + 1 : -1, y > 0 ? k - MapW : -1, y + 1 < MapH ? k + MapW : -1};
			for(const int n : aN)
				if(n >= 0 && vComp[n] == -1)
				{
					vComp[n] = Id;
					vStack.push_back(n);
				}
		}
		vBoxes.push_back(Box);
	}
	for(size_t b = 0; b < vBoxes.size(); b++)
	{
		const int Id = b + 1;
		const int X0 = vBoxes[b].m_X0, X1 = vBoxes[b].m_X1, Y0 = vBoxes[b].m_Y0, Y1 = vBoxes[b].m_Y1;
		const int W = X1 - X0 + 1;
		const auto InArea = [&](int x, int y) { return x >= 0 && y >= 0 && x < MapW && y < MapH && vComp[y * MapW + x] == Id; };
		const int Look = TERRAIN_LOOK;
		// the looked at columns on each side, in the order they lead to the area (the last one touches it)
		std::vector<int> vLeftCols, vRightCols;
		for(int x = std::max(0, X0 - Look); x < X0; x++)
			vLeftCols.push_back(x);
		for(int x = std::min(MapW - 1, X1 + Look); x > X1; x--)
			vRightCols.push_back(x);
		bool UseLeft = s_AutoTerrain.m_Side == SIDE_LEFT || s_AutoTerrain.m_Side == SIDE_BOTH || s_AutoTerrain.m_Side == SIDE_AUTO;
		bool UseRight = s_AutoTerrain.m_Side == SIDE_RIGHT || s_AutoTerrain.m_Side == SIDE_BOTH || s_AutoTerrain.m_Side == SIDE_AUTO;
		UseLeft = UseLeft && !vLeftCols.empty();
		UseRight = UseRight && !vRightCols.empty();
		if(!UseLeft && !UseRight)
			continue;
		// what a map cell holds in all the tile layers, to compare cells
		const auto Key = [&](int x, int y) {
			unsigned K = 0;
			for(const STerrainLayer &L : vTiles)
			{
				const CTile Tile = ReadTile(L, x, y);
				K = K * 1000003u + (Tile.m_Index == 0 ? 0u : (unsigned)(Tile.m_Index | (Tile.m_Flags << 8)));
			}
			return (int)K;
		};
		// for each cell of the area the cell next to it that it copies (never one in the area, so all reads are of the old map)
		// a tee must be able to fly through it (it can't pass hook, unhook or hookthrough): else it is made again
		TerrainPlan::SPlan Plan;
		bool Passable = false;
		for(int Try = 0; Try < TERRAIN_TRIES && !Passable; Try++)
		{
			Plan = TerrainPlan::PlanArea(X0, X1, Y0, Y1, vLeftCols, vRightCols, UseLeft, UseRight, s_AutoTerrain.m_Plan, Rng, Key, Solid);
			// cells of the box outside the areas stay as they are (they copy themselves)
			for(int i = 0; i < W; i++)
			{
				bool Partial = false;
				for(int y = Y0; y <= Y1 && !Partial; y++)
					Partial = !InArea(X0 + i, y);
				if(!Partial)
					continue;
				std::vector<TerrainPlan::SCell> vCells(Y1 - Y0 + 1);
				for(int y = Y0; y <= Y1; y++)
					vCells[y - Y0] = InArea(X0 + i, y) ? Plan.Src(i, y) : TerrainPlan::SCell{X0 + i, y};
				Plan.m_vBand[i] = vCells;
			}
			Passable = !RefGame || TerrainPlan::TeeCanPass(Plan, X1, Y1, UseLeft, UseLeft && UseRight, TeeBlocked);
		}
		if(!Passable)
			Blocked++;

		// tiles: the copied columns are outside the area, so they are never changed before they are read
		for(const STerrainLayer &L : vTiles)
		{
			CLayerTiles *pTiles = static_cast<CLayerTiles *>(L.m_pLayer.get());
			for(int i = 0; i < W; i++)
			{
				const int Lx = X0 + i + L.m_Ox;
				if(Lx < 0 || Lx >= pTiles->m_Width)
					continue;
				for(int y = Y0; y <= Y1; y++)
				{
					const int Ly = y + L.m_Oy;
					if(Ly < 0 || Ly >= pTiles->m_Height)
						continue;
					const TerrainPlan::SCell Cell = Plan.Src(i, y);
					if(L.m_Tele)
					{
						CLayerTele *pTele = static_cast<CLayerTele *>(pTiles);
						const int Sx = Cell.x + L.m_Ox, Sy = Cell.y + L.m_Oy;
						CTeleTile Src{};
						if(Sx >= 0 && Sx < pTele->m_Width && Sy >= 0 && Sy < pTele->m_Height)
							Src = pTele->m_pTeleTile[Sy * pTele->m_Width + Sx];
						const CTeleTile &Old = pTele->m_pTeleTile[Ly * pTele->m_Width + Lx];
						if(Old.m_Type == Src.m_Type && Old.m_Number == Src.m_Number)
							continue;
						pTele->SetTeleTile(Lx, Ly, Src.m_Type, Src.m_Number);
						TilesChanged++;
						continue;
					}
					const CTile New = ReadTile(L, Cell.x, Cell.y);
					if(SameTile(New, pTiles->m_pTiles[Ly * pTiles->m_Width + Lx]))
						continue;
					pTiles->SetTile(Lx, Ly, New);
					TilesChanged++;
				}
			}
		}

		// quads: the columns are copied in runs that move by the same amount (none in the joining path)
		for(size_t q = 0; q < vQuads.size(); q++)
		{
			const CLayerQuads *pLayerQuads = static_cast<const CLayerQuads *>(vQuads[q].m_pLayer.get());
			const auto &pGroup = Map()->m_vpGroups[vQuads[q].m_Group];
			const float Ox = pGroup->m_OffsetX, Oy = pGroup->m_OffsetY;
			for(int i0 = 0; i0 < W;)
			{
				const int Shift = X0 + i0 - Plan.m_vSrc[i0], Down = Plan.m_vOff[i0];
				int i1 = i0;
				while(i1 + 1 < W && X0 + i1 + 1 - Plan.m_vSrc[i1 + 1] == Shift && Plan.m_vOff[i1 + 1] == Down)
					i1++;
				const float SrcLeft = (X0 + i0 - Shift) * 32.0f + Ox, SrcRight = (X0 + i1 + 1 - Shift) * 32.0f + Ox;
				const float Top = (Y0 - Down) * 32.0f + Oy, Bottom = (Y1 + 1 - Down) * 32.0f + Oy;
				for(const CQuad &Quad : pLayerQuads->m_vQuads)
				{
					const float Cx = fx2f(Quad.m_aPoints[4].x), Cy = fx2f(Quad.m_aPoints[4].y);
					if(Cx < SrcLeft || Cx >= SrcRight || Cy < Top || Cy >= Bottom)
						continue;
					if(!InArea((int)std::floor((Cx + Shift * 32.0f - Ox) / 32.0f), (int)std::floor((Cy + Down * 32.0f - Oy) / 32.0f)))
						continue;
					CQuad Copy = Quad;
					for(auto &Point : Copy.m_aPoints)
					{
						Point.x += f2fx(Shift * 32.0f);
						Point.y += f2fx(Down * 32.0f);
					}
					vvNewQuads[q].push_back(Copy);
				}
				i0 = i1 + 1;
			}
		}
		Made++;
	}
	if(Made == 0)
	{
		str_copy(s_aAutoTerrainStatus, "Nothing next to the areas on the chosen side.");
		return;
	}

	// one undo step for all of it
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	std::vector<int> vGroups;
	for(const STerrainLayer &L : vTiles)
		if(std::find(vGroups.begin(), vGroups.end(), L.m_Group) == vGroups.end())
			vGroups.push_back(L.m_Group);
	for(int Group : vGroups)
	{
		auto pAction = std::make_shared<CEditorBrushDrawAction>(Map(), Group);
		if(!pAction->IsEmpty())
			vpActions.push_back(pAction);
	}
	int QuadsMade = 0;
	for(size_t q = 0; q < vQuads.size(); q++)
	{
		if(vvNewQuads[q].empty())
			continue;
		auto pAction = std::make_shared<CEditorActionQuadPlace>(Map(), vQuads[q].m_Group, vQuads[q].m_Layer, vvNewQuads[q]);
		pAction->Redo();
		vpActions.push_back(pAction);
		QuadsMade += vvNewQuads[q].size();
	}
	s_pLastAutoTerrain = nullptr;
	if(!vpActions.empty())
	{
		s_pLastAutoTerrain = std::make_shared<CEditorActionBulk>(Map(), vpActions, "Auto terrain");
		Map()->m_EditorHistory.RecordAction(s_pLastAutoTerrain);
	}
	Map()->OnModify();
	if(TilesChanged == 0 && QuadsMade == 0)
		str_format(s_aAutoTerrainStatus, sizeof(s_aAutoTerrainStatus), "Nothing changed: next to the areas the %d selected layers are empty or the same.", (int)(vTiles.size() + vQuads.size()));
	else
		str_format(s_aAutoTerrainStatus, sizeof(s_aAutoTerrainStatus), "Filled %d %s: %d tiles in %d layers, %d quads.%s Generate again makes a new one.", Made, Made == 1 ? "area" : "areas", TilesChanged, (int)vTiles.size(), QuadsMade,
			Blocked ? " Tee can't fly through: try other settings." : (RefGame ? " Tee flies through." : ""));
}

void CEditor::RunAutoTerrain(const char *pArgs)
{
	int X0, Y0, X1, Y1, Side = SIDE_AUTO, WholeGroup = 0;
	if(sscanf(pArgs, "areas %d %d", &Side, &WholeGroup) >= 1)
		; // the selected areas as they are
	else if(sscanf(pArgs, "%d %d %d %d %d %d", &X0, &Y0, &X1, &Y1, &Side, &WholeGroup) >= 4)
		m_DoodadTool.m_vAreas = {CDoodadTool::SArea{std::min(X0, X1), std::min(Y0, Y1), std::max(X0, X1), std::max(Y0, Y1)}};
	else
	{
		dbg_msg("auto_terrain", "usage: ed_auto_terrain_run \"x0 y0 x1 y1 [side] [whole selected group 0/1]\" or \"areas side [whole selected group 0/1]\"");
		return;
	}
	s_AutoTerrain.m_Side = std::clamp(Side, (int)SIDE_AUTO, (int)SIDE_BOTH);
	const bool OldGroupClick = m_LastListClickGroup;
	m_LastListClickGroup = WholeGroup != 0;
	GenerateAutoTerrain();
	m_LastListClickGroup = OldGroupClick;
	dbg_msg("auto_terrain", "%s", s_aAutoTerrainStatus);
}

CUi::EPopupMenuFunctionResult CEditor::PopupAutoTerrain(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	SAutoTerrainSettings &Settings = s_AutoTerrain;
	CUIRect Row, Button;

	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Auto terrain BETA 0.1", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	// which side the pattern comes from
	View.HSplitTop(16.0f, &Row, &View);
	{
		static int s_aSideButtons[4] = {};
		const char *apNames[4] = {"Auto", "Left", "Right", "Both"};
		const char *apTips[4] = {
			"Both sides where there is something next to the area, else the side that has it.",
			"Make it from the left side, going to the right.",
			"Make it from the right side, going to the left.",
			"One way from the left side through the whole area that moves to the right side's way (Join length: the last columns where it moves, 0 = all) and goes on into it."};
		const float Width = (Row.w - 9.0f) / 4.0f;
		for(int s = 0; s < 4; s++)
		{
			Row.VSplitLeft(Width, &Button, &Row);
			Row.VSplitLeft(3.0f, nullptr, &Row);
			const int Corners = s == 0 ? IGraphics::CORNER_L : (s == 3 ? IGraphics::CORNER_R : IGraphics::CORNER_NONE);
			if(pEditor->DoButton_Ex(&s_aSideButtons[s], apNames[s], Settings.m_Side == s, &Button, BUTTONFLAG_LEFT, apTips[s], Corners))
				Settings.m_Side = s;
		}
	}
	View.HSplitTop(4.0f, nullptr, &View);

	// the bottom: generate, area, status
	{
		static int s_GenerateButton;
		View.HSplitBottom(16.0f, &View, &Row);
		if(pEditor->DoButton_Ex(&s_GenerateButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Fill every selected area in the selected layers with a new generation. Pressing it again replaces the last one with another new one (while nothing else was done since). Ctrl+Z undoes it.", IGraphics::CORNER_ALL))
			pEditor->RegenerateAutoTerrain();
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	{
		static int s_AreaButton, s_DeselectButton;
		View.HSplitBottom(14.0f, &View, &Row);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !pEditor->m_DoodadTool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select areas on the map, like copy areas: drag to select, hold shift and drag to deselect that part, right click generates in all selected areas. Its button again finishes: this window opens again.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = true;
			pEditor->m_DoodadTool.m_DrawingPath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect areas", 0, &Row, BUTTONFLAG_LEFT, "Deselect all areas.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_vAreas.clear();
			pEditor->m_DoodadTool.Save();
		}
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	View.HSplitBottom(12.0f, &View, &Row);
	char aInfo[256];
	if(s_aAutoTerrainStatus[0] != '\0')
		str_copy(aInfo, s_aAutoTerrainStatus);
	else
		str_format(aInfo, sizeof(aInfo), "%d areas selected. Select the layers or groups to fill, then generate.", (int)pEditor->m_DoodadTool.m_vAreas.size());
	pEditor->Ui()->DoLabel(&Row, aInfo, 9.0f, TEXTALIGN_ML);
	View.HSplitBottom(4.0f, &View, nullptr);

	TerrainPlan::SSettings &Plan = Settings.m_Plan;
	CProperty aProps[] = {
		{"Variation %", Plan.m_Variation, PROPTYPE_INT, 0, 100},
		{"Part length", Plan.m_PartLength, PROPTYPE_INT, 1, 24},
		{"Roughness %", Plan.m_Roughness, PROPTYPE_INT, 0, 200},
		{"Slope %", Plan.m_Slope, PROPTYPE_INT, 0, 100},
		{"Bends (rows)", Plan.m_Wander, PROPTYPE_INT, 0, 20},
		{"Join length (0 all)", Plan.m_Connect, PROPTYPE_INT, 0, 128},
		{nullptr},
	};
	static int s_aIds[6] = {};
	int NewVal = 0;
	switch(pEditor->DoProperties(&View, aProps, s_aIds, &NewVal))
	{
	case 0: Plan.m_Variation = NewVal; break;
	case 1: Plan.m_PartLength = NewVal; break;
	case 2: Plan.m_Roughness = NewVal; break;
	case 3: Plan.m_Slope = NewVal; break;
	case 4: Plan.m_Wander = NewVal; break;
	case 5: Plan.m_Connect = NewVal; break;
	default: break;
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CEditor::OpenAutoTerrain(float X, float Y)
{
	s_aAutoTerrainStatus[0] = '\0';
	s_TerrainPopupPos = vec2(X, Y);
	if(s_pTerrainMap != Map())
	{
		s_vTerrainAreas.clear();
		s_pTerrainMap = Map();
	}
	Ui()->DoPopupMenu(&s_PopupAutoTerrainId, X, Y, 280.0f, 205.0f, this, PopupAutoTerrain);
}

// the Generate button and a right click while selecting: the last generation is replaced (while nothing else was done since)
void CEditor::RegenerateAutoTerrain()
{
	if(s_pLastAutoTerrain && !Map()->m_EditorHistory.m_vpUndoActions.empty() && Map()->m_EditorHistory.m_vpUndoActions.back() == s_pLastAutoTerrain)
		Map()->m_EditorHistory.Undo();
	GenerateAutoTerrain();
}

void CEditor::ClearAutoTerrainAreas()
{
	s_vTerrainAreas.clear();
}

bool CEditor::AutoTerrainActive()
{
	return m_TerrainSelecting || Ui()->IsPopupOpen(&s_PopupAutoTerrainId);
}

void CEditor::DoAutoTerrainAreaInput(vec2 MousePos)
{
	static bool s_Dragging = false, s_RightHeld = false;
	static ivec2 s_Start;
	if(s_pTerrainMap != Map())
	{
		s_vTerrainAreas.clear();
		s_pTerrainMap = Map();
	}
	str_copy(m_aTooltip, "Auto terrain areas: drag to select an area, Shift+drag to add one, click to deselect, right click an area to remove it, right click elsewhere to finish.");
	const ivec2 Tile((int)std::floor(MousePos.x / 32.0f), (int)std::floor(MousePos.y / 32.0f));
	// a drag whose mouse went off the map is dropped, so letting go there adds nothing later
	static double s_LastCall = 0.0;
	const double Now = Client()->GlobalTime();
	if(s_Dragging && Now - s_LastCall > 0.1)
		s_Dragging = false;
	s_LastCall = Now;
	// a drag starts only with a new press on the map (not a press left over from a button or the window)
	if(!s_Dragging && Ui()->MouseButtonClicked(0) && !Input()->ModifierIsPressed() && !Ui()->IsPopupHovered())
	{
		s_Dragging = true;
		s_Start = Tile;
		Ui()->SetActiveItem(MapView());
	}
	else if(s_Dragging && !Ui()->MouseButton(0))
	{
		s_Dragging = false;
		// Shift + drag adds an area to the others; without Shift the old areas go first (a plain click only deselects)
		if(!Input()->ShiftIsPressed())
			s_vTerrainAreas.clear();
		if(Tile != s_Start)
		{
			// areas that overlap or touch the new one become one area with it (one color, generated as one)
			CDoodadTool::SArea New{std::min(s_Start.x, Tile.x), std::min(s_Start.y, Tile.y), std::max(s_Start.x, Tile.x), std::max(s_Start.y, Tile.y)};
			for(bool Merged = true; Merged;)
			{
				Merged = false;
				for(auto It = s_vTerrainAreas.begin(); It != s_vTerrainAreas.end(); ++It)
					if(It->m_X0 <= New.m_X1 + 1 && New.m_X0 <= It->m_X1 + 1 && It->m_Y0 <= New.m_Y1 + 1 && New.m_Y0 <= It->m_Y1 + 1)
					{
						New = {std::min(New.m_X0, It->m_X0), std::min(New.m_Y0, It->m_Y0), std::max(New.m_X1, It->m_X1), std::max(New.m_Y1, It->m_Y1)};
						s_vTerrainAreas.erase(It);
						Merged = true;
						break;
					}
			}
			s_vTerrainAreas.push_back(New);
		}
	}
	// the area being dragged
	if(s_Dragging && Map()->m_pGameGroup)
	{
		CUIRect Rect;
		Rect.x = std::min(s_Start.x, Tile.x) * 32.0f;
		Rect.y = std::min(s_Start.y, Tile.y) * 32.0f;
		Rect.w = (std::abs(Tile.x - s_Start.x) + 1) * 32.0f;
		Rect.h = (std::abs(Tile.y - s_Start.y) + 1) * 32.0f;
		Map()->m_pGameGroup->MapScreen();
		Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.4f), IGraphics::CORNER_NONE, 0.0f);
		Ui()->MapScreen();
	}

	if(Ui()->MouseButton(1))
	{
		if(!s_RightHeld && Ui()->MouseButtonClicked(1) && !Ui()->IsPopupHovered())
		{
			const auto It = std::find_if(s_vTerrainAreas.begin(), s_vTerrainAreas.end(), [&](const CDoodadTool::SArea &A) {
				return Tile.x >= A.m_X0 && Tile.x <= A.m_X1 && Tile.y >= A.m_Y0 && Tile.y <= A.m_Y1;
			});
			if(It != s_vTerrainAreas.end())
				s_vTerrainAreas.erase(It);
			else
			{
				// finished: the window comes back
				m_TerrainSelecting = false;
				s_aAutoTerrainStatus[0] = '\0';
				Ui()->DoPopupMenu(&s_PopupAutoTerrainId, s_TerrainPopupPos.x, s_TerrainPopupPos.y, 280.0f, 205.0f, this, PopupAutoTerrain);
			}
		}
		s_RightHeld = true;
	}
	else
		s_RightHeld = false;
}

void CEditor::RenderAutoTerrainAreas()
{
	if(!AutoTerrainActive() || s_pTerrainMap != Map() || s_vTerrainAreas.empty() || !Map()->m_pGameGroup)
		return;
	Map()->m_pGameGroup->MapScreen();
	for(const CDoodadTool::SArea &Area : s_vTerrainAreas)
	{
		CUIRect Rect;
		Rect.x = Area.m_X0 * 32.0f;
		Rect.y = Area.m_Y0 * 32.0f;
		Rect.w = (Area.m_X1 - Area.m_X0 + 1) * 32.0f;
		Rect.h = (Area.m_Y1 - Area.m_Y0 + 1) * 32.0f;
		Rect.Draw(ColorRGBA(0.3f, 1.0f, 0.4f, 0.25f), IGraphics::CORNER_NONE, 0.0f);
	}
	Ui()->MapScreen();
}
