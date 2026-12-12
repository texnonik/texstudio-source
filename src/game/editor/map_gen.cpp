// Map generators like the ones of ddnet-map-gen (github.com/edg-l/ddnet-map-gen), written here from how they work:
// - fly: a corridor flown from the bottom to the top. Its middle and its width walk randomly row by row (the middle in
//   one direction for a stretch of rows, the width one tile more or less), freeze on both sides of it, an unhookable
//   floor at the bottom with the spawn above it, a start line a few rows higher and the finish line near the top;
// - maze: a maze carved with a random depth first search, hookable walls, the spawn and the start in the top left
//   corridor and the finish in the bottom right one.
// They fill the selected areas (every one of them, never out of them) or the whole map when no area is selected.

#include "editor.h"
#include "editor_actions.h"

#include <base/str.h>

#include <engine/font_icons.h>

#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <random>
#include <vector>

namespace
{
struct SMapGenSettings
{
	int m_Generator = 0; // 0 fly, 1 maze
	// fly
	int m_MinFlyWidth = 3;
	int m_MaxFlyWidth = 12;
	int m_DirectionPercent = 30; // the longest stretch of rows the corridor keeps its direction, percent of the height
	// maze
	int m_Corridor = 3; // tiles of a corridor
	int m_Wall = 1; // tiles of a wall
	bool m_Replace = true;
	unsigned m_Seed = 1;
};
SMapGenSettings s_MapGenSettings;
char s_aMapGenStatus[160] = "";

struct SLastGen
{
	const void *m_pMap = nullptr;
	std::vector<std::array<int, 4>> m_vRects;
};
SLastGen s_LastGen;

constexpr int TILE_SPAWN = ENTITY_OFFSET + ENTITY_SPAWN;

// the tiles of one area, written at once
struct SGrid
{
	int m_W, m_H;
	std::vector<unsigned char> m_vTiles;
	SGrid(int W, int H) :
		m_W(W), m_H(H), m_vTiles((size_t)W * H, TILE_AIR) {}
	unsigned char &At(int x, int y) { return m_vTiles[(size_t)y * m_W + x]; }
};

void GenerateFly(SGrid &G, const SMapGenSettings &S, std::mt19937 &Rng)
{
	const auto &&Rand = [&](int Lo, int Hi) { return std::uniform_int_distribution<int>(Lo, std::max(Lo, Hi))(Rng); };
	const int W = G.m_W, H = G.m_H;
	// the floor, the spawn above it, the start a few rows higher, the finish near the top
	for(int x = 0; x < W; x++)
		G.At(x, H - 2) = TILE_NOHOOK;
	G.At(W / 2, H - 3) = TILE_SPAWN;

	// the corridor can not be wider than the area allows
	const int MaxWidth = std::clamp(S.m_MaxFlyWidth, 1, std::max(1, (W - 1) / 2 - 1));
	const int MinWidth = std::clamp(S.m_MinFlyWidth, 1, MaxWidth);
	int Center = W / 2, Width = std::clamp(10, MinWidth, MaxWidth);
	const int MaxSteps = std::max(1, (int)std::lround(H * S.m_DirectionPercent / 100.0));
	int StepsLeft = Rand(MaxSteps / 2, MaxSteps), Direction = Rand(-1, 1);
	for(int y = H - 3; y >= 0; y--)
	{
		if(StepsLeft <= 0)
		{
			StepsLeft = Rand(1, 10);
			Direction = Rand(-1, 1);
		}
		Center += Direction;
		Width = std::clamp(Width + Rand(-1, 1), MinWidth, MaxWidth);
		Center = std::clamp(Center, Width, W - Width - 1);
		for(int x = 0; x <= Center - Width; x++)
			G.At(x, y) = TILE_FREEZE;
		for(int x = Center + Width; x < W; x++)
			G.At(x, y) = TILE_FREEZE;
		StepsLeft--;
	}
	// start and finish across the corridor, not over the freeze
	for(int x = 0; x < W; x++)
	{
		if(H - 6 >= 0 && G.At(x, H - 6) == TILE_AIR)
			G.At(x, H - 6) = TILE_START;
		if(H > 12 && G.At(x, 10) == TILE_AIR)
			G.At(x, 10) = TILE_FINISH;
	}
}

void GenerateMaze(SGrid &G, const SMapGenSettings &S, std::mt19937 &Rng)
{
	const int Corridor = std::max(1, S.m_Corridor), Wall = std::max(1, S.m_Wall), Pitch = Corridor + Wall;
	const int CellsX = (G.m_W - Wall) / Pitch, CellsY = (G.m_H - Wall) / Pitch;
	std::fill(G.m_vTiles.begin(), G.m_vTiles.end(), (unsigned char)TILE_SOLID);
	if(CellsX < 1 || CellsY < 1)
		return;
	const auto &&Open = [&](int x0, int y0, int w, int h) {
		for(int y = y0; y < y0 + h; y++)
			for(int x = x0; x < x0 + w; x++)
				G.At(x, y) = TILE_AIR;
	};
	// depth first search over the cells: every step goes to a random neighbour that was not visited, through the wall
	std::vector<bool> vVisited((size_t)CellsX * CellsY, false);
	std::vector<std::pair<int, int>> vStack = {{0, 0}};
	vVisited[0] = true;
	Open(Wall, Wall, Corridor, Corridor);
	const int aDx[4] = {1, -1, 0, 0}, aDy[4] = {0, 0, 1, -1};
	while(!vStack.empty())
	{
		const auto [Cx, Cy] = vStack.back();
		int aNext[4], Num = 0;
		for(int d = 0; d < 4; d++)
		{
			const int Nx = Cx + aDx[d], Ny = Cy + aDy[d];
			if(Nx >= 0 && Ny >= 0 && Nx < CellsX && Ny < CellsY && !vVisited[(size_t)Ny * CellsX + Nx])
				aNext[Num++] = d;
		}
		if(Num == 0)
		{
			vStack.pop_back();
			continue;
		}
		const int d = aNext[std::uniform_int_distribution<int>(0, Num - 1)(Rng)];
		const int Nx = Cx + aDx[d], Ny = Cy + aDy[d];
		vVisited[(size_t)Ny * CellsX + Nx] = true;
		Open(Wall + Nx * Pitch, Wall + Ny * Pitch, Corridor, Corridor);
		// the wall between the two cells
		Open(Wall + std::min(Cx, Nx) * Pitch + (aDx[d] != 0 ? Corridor : 0), Wall + std::min(Cy, Ny) * Pitch + (aDy[d] != 0 ? Corridor : 0), aDx[d] != 0 ? Wall : Corridor, aDy[d] != 0 ? Wall : Corridor);
		vStack.push_back({Nx, Ny});
	}
	// spawn and start in the first corridor, finish in the last
	G.At(Wall, Wall) = TILE_SPAWN;
	for(int y = Wall; y < Wall + Corridor; y++)
		for(int x = Wall; x < Wall + Corridor; x++)
			if(G.At(x, y) == TILE_AIR)
				G.At(x, y) = TILE_START;
	const int Fx = Wall + (CellsX - 1) * Pitch, Fy = Wall + (CellsY - 1) * Pitch;
	for(int y = Fy; y < Fy + Corridor; y++)
		for(int x = Fx; x < Fx + Corridor; x++)
			G.At(x, y) = TILE_FINISH;
}
}

void CEditor::GenerateMapGen()
{
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame || !Map()->m_pGameGroup)
	{
		str_copy(s_aMapGenStatus, "The map has no game layer.");
		return;
	}
	const SMapGenSettings &S = s_MapGenSettings;
	const int GW = pGame->m_Width, GH = pGame->m_Height;
	std::mt19937 Rng(S.m_Seed);

	// the selected areas, or the whole map
	std::vector<std::array<int, 4>> vRects;
	for(const CDoodadTool::SArea &Area : m_DoodadTool.m_vAreas)
	{
		const int X0 = std::max(std::min(Area.m_X0, Area.m_X1), 0), X1 = std::min(std::max(Area.m_X0, Area.m_X1), GW - 1);
		const int Y0 = std::max(std::min(Area.m_Y0, Area.m_Y1), 0), Y1 = std::min(std::max(Area.m_Y0, Area.m_Y1), GH - 1);
		if(X1 >= X0 && Y1 >= Y0)
			vRects.push_back({X0, Y0, X1, Y1});
	}
	if(vRects.empty())
		vRects.push_back({0, 0, GW - 1, GH - 1});

	// the last generation goes first
	if(S.m_Replace && s_LastGen.m_pMap == Map())
		for(const auto &Rect : s_LastGen.m_vRects)
			for(int y = std::max(Rect[1], 0); y <= std::min(Rect[3], GH - 1); y++)
				for(int x = std::max(Rect[0], 0); x <= std::min(Rect[2], GW - 1); x++)
					pGame->SetTile(x, y, CTile{TILE_AIR});
	s_LastGen.m_pMap = Map();
	s_LastGen.m_vRects.clear();

	int Made = 0;
	for(const auto &Rect : vRects)
	{
		SGrid G(Rect[2] - Rect[0] + 1, Rect[3] - Rect[1] + 1);
		if(G.m_W < 8 || G.m_H < 16)
			continue;
		if(S.m_Generator == 0)
			GenerateFly(G, S, Rng);
		else
			GenerateMaze(G, S, Rng);
		for(int y = 0; y < G.m_H; y++)
			for(int x = 0; x < G.m_W; x++)
				pGame->SetTile(Rect[0] + x, Rect[1] + y, CTile{G.At(x, y)});
		s_LastGen.m_vRects.push_back(Rect);
		Made++;
	}
	if(Made == 0)
	{
		str_copy(s_aMapGenStatus, "The areas are too small (at least 8 wide and 16 high).");
		return;
	}
	const int GameGroupIndex = std::find(Map()->m_vpGroups.begin(), Map()->m_vpGroups.end(), Map()->m_pGameGroup) - Map()->m_vpGroups.begin();
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(Map(), GameGroupIndex), S.m_Generator == 0 ? "Map gen: fly" : "Map gen: maze");
	Map()->OnModify();
	str_format(s_aMapGenStatus, sizeof(s_aMapGenStatus), "%s made in %d %s. Random makes another one.", S.m_Generator == 0 ? "Fly map" : "Maze", Made, m_DoodadTool.m_vAreas.empty() ? "map" : (Made == 1 ? "area" : "areas"));
}

CUi::EPopupMenuFunctionResult CEditor::PopupMapGen(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	SMapGenSettings &Settings = s_MapGenSettings;
	CUIRect Row, Button;

	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Map gen (like ddnet-map-gen)", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	// which generator
	View.HSplitTop(16.0f, &Row, &View);
	{
		CUIRect Fly, Maze, Parts, Cross;
		Row.VSplitLeft((Row.w - 6.0f) / 3.0f, &Fly, &Row);
		Row.VSplitLeft(3.0f, nullptr, &Row);
		Row.VSplitLeft((Row.w - 3.0f) / 2.0f, &Maze, &Row);
		Row.VSplitLeft(3.0f, nullptr, &Parts);
		static int s_FlyButton, s_MazeButton, s_PartsButton, s_CrossButton;
		if(pEditor->DoButton_Ex(&s_FlyButton, "Fly", Settings.m_Generator == 0, &Fly, BUTTONFLAG_LEFT, "A corridor to fly up from the bottom to the top, its middle and width walk randomly, freeze on both sides.", IGraphics::CORNER_L))
			Settings.m_Generator = 0;
		if(pEditor->DoButton_Ex(&s_MazeButton, "Maze", Settings.m_Generator == 1, &Maze, BUTTONFLAG_LEFT, "A random maze with hookable walls, from the top left to the bottom right.", IGraphics::CORNER_NONE))
			Settings.m_Generator = 1;
		// the third generator of ddnet-map-gen was only planned and never made: shown crossed out, it does nothing
		Parts.VSplitRight(Parts.h, &Parts, &Cross);
		const char *pNotMade = "DDNet parts: ddnet-map-gen only planned this generator, it was never made, so it is not here.";
		pEditor->DoButton_Ex(&s_PartsButton, "Parts", -1, &Parts, BUTTONFLAG_LEFT, pNotMade, IGraphics::CORNER_NONE);
		pEditor->DoButton_FontIcon(&s_CrossButton, FontIcon::XMARK, -1, &Cross, BUTTONFLAG_LEFT, pNotMade, IGraphics::CORNER_R, 9.0f);
	}
	View.HSplitTop(4.0f, nullptr, &View);

	// the bottom: area, random and generate
	{
		static int s_RandomButton, s_GenerateButton;
		View.HSplitBottom(16.0f, &View, &Row);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_RandomButton, "Random", 0, &Button, BUTTONFLAG_LEFT, "Generate another one with the same settings. It replaces the one made before.", IGraphics::CORNER_ALL))
		{
			Settings.m_Seed = std::random_device{}();
			pEditor->GenerateMapGen();
		}
		if(pEditor->DoButton_Ex(&s_GenerateButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Generate in every selected area (never out of them), or in the whole map when no area is selected. Ctrl+Z undoes it.", IGraphics::CORNER_ALL))
			pEditor->GenerateMapGen();
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	{
		static int s_AreaButton, s_DeselectButton;
		View.HSplitBottom(14.0f, &View, &Row);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !pEditor->m_DoodadTool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select areas on the map. Drag to select, hold shift and drag to deselect that part, right click an area to deselect it, right click elsewhere to finish.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = true;
			pEditor->m_DoodadTool.m_DrawingPath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect (whole map)", 0, &Row, BUTTONFLAG_LEFT, "Deselect all areas, the whole map is generated.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_vAreas.clear();
			pEditor->m_DoodadTool.Save();
		}
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	View.HSplitBottom(12.0f, &View, &Row);
	pEditor->Ui()->DoLabel(&Row, s_aMapGenStatus[0] != '\0' ? s_aMapGenStatus : "Select areas or use the whole map, then generate.", 9.0f, TEXTALIGN_ML);
	View.HSplitBottom(4.0f, &View, nullptr);

	int NewVal = 0;
	if(Settings.m_Generator == 0)
	{
		CProperty aProps[] = {
			{"Min fly width", Settings.m_MinFlyWidth, PROPTYPE_INT, 1, 50},
			{"Max fly width", Settings.m_MaxFlyWidth, PROPTYPE_INT, 1, 50},
			{"Direction stretch % of height", Settings.m_DirectionPercent, PROPTYPE_INT, 1, 100},
			{"Replace the last one", Settings.m_Replace, PROPTYPE_BOOL, 0, 1},
			{nullptr},
		};
		static int s_aIds[4] = {};
		switch(pEditor->DoProperties(&View, aProps, s_aIds, &NewVal))
		{
		case 0: Settings.m_MinFlyWidth = std::min(NewVal, Settings.m_MaxFlyWidth); break;
		case 1: Settings.m_MaxFlyWidth = std::max(NewVal, Settings.m_MinFlyWidth); break;
		case 2: Settings.m_DirectionPercent = NewVal; break;
		case 3: Settings.m_Replace = NewVal != 0; break;
		default: break;
		}
	}
	else
	{
		CProperty aProps[] = {
			{"Corridor width", Settings.m_Corridor, PROPTYPE_INT, 1, 20},
			{"Wall width", Settings.m_Wall, PROPTYPE_INT, 1, 10},
			{"Replace the last one", Settings.m_Replace, PROPTYPE_BOOL, 0, 1},
			{nullptr},
		};
		static int s_aIds[3] = {};
		switch(pEditor->DoProperties(&View, aProps, s_aIds, &NewVal))
		{
		case 0: Settings.m_Corridor = NewVal; break;
		case 1: Settings.m_Wall = NewVal; break;
		case 2: Settings.m_Replace = NewVal != 0; break;
		default: break;
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CEditor::OpenMapGen(float X, float Y)
{
	static SPopupMenuId s_PopupMapGenId;
	Ui()->DoPopupMenu(&s_PopupMapGenId, X, Y, 280.0f, 190.0f, this, PopupMapGen);
}
