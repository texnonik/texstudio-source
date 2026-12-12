#include "map_view.h"

#include "editor.h"

#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>

#include <game/client/ui.h>
#include <game/editor/editor_actions.h>
#include <game/editor/explanations.h>

#include <algorithm>
#include <cmath>

// a cell of the Size x Size square belongs to the circle if its center is inside the radius
static bool IsCircleCell(int x, int y, int Size)
{
	const float Radius = Size / 2.0f - 0.1f;
	const float Dx = x + 0.5f - Size / 2.0f;
	const float Dy = y + 0.5f - Size / 2.0f;
	return Dx * Dx + Dy * Dy <= Radius * Radius;
}

static ivec2 CircleOrigin(float WorldX, float WorldY, int Size)
{
	return ivec2((int)std::floor(WorldX / 32.0f) - Size / 2, (int)std::floor(WorldY / 32.0f) - Size / 2);
}

// the brush cell for a cell of the circle: a brush smaller than the circle repeats on the map grid, so dragging
// the circle continues the same pattern; a brush as big as the circle (grabbed as a circle) stamps from its corner
static ivec2 CircleBrushCell(ivec2 Origin, int x, int y, int Size, int BrushW, int BrushH)
{
	if(BrushW >= Size && BrushH >= Size)
		return ivec2(x % BrushW, y % BrushH);
	return ivec2(((Origin.x + x) % BrushW + BrushW) % BrushW, ((Origin.y + y) % BrushH + BrushH) % BrushH);
}

// the brush tiles repeated in the circle, as the circle will paint them (for the preview); kept alive by vpStore
template<typename T>
static T *CirclePattern(std::vector<std::shared_ptr<void>> &vpStore, const T *pSource, ivec2 Origin, int Size, int BrushW, int BrushH)
{
	auto pPattern = std::make_shared<std::vector<T>>((size_t)Size * Size, T{});
	for(int y = 0; y < Size; y++)
		for(int x = 0; x < Size; x++)
			if(IsCircleCell(x, y, Size))
			{
				const ivec2 Cell = CircleBrushCell(Origin, x, y, Size, BrushW, BrushH);
				(*pPattern)[(size_t)y * Size + x] = pSource[(size_t)Cell.y * BrushW + Cell.x];
			}
	vpStore.push_back(pPattern);
	return pPattern->data();
}

// paints every cell of the circle, repeating the brush as a pattern. Empty brush cells keep what is
// below them, so a brush grabbed as a circle stamps as that circle. A fully empty brush erases.
static void DrawCircleBrush(CLayerTiles *pLayer, CLayerTiles *pBrush, CEditorMap *pBrushMap, ivec2 Origin, int Size)
{
	const bool Erase = pBrush->IsEmpty();
	const bool Single = pBrush->m_Width == 1 && pBrush->m_Height == 1;
	for(int y = 0; y < Size; y++)
	{
		for(int x = 0; x < Size; x++)
		{
			if(!IsCircleCell(x, y, Size))
				continue;
			const ivec2 BrushCell = CircleBrushCell(Origin, x, y, Size, pBrush->m_Width, pBrush->m_Height);
			const int BrushX = BrushCell.x;
			const int BrushY = BrushCell.y;
			if(!Erase && pBrush->CLayerTiles::GetTile(BrushX, BrushY).m_Index == 0)
				continue;
			const vec2 Pos((Origin.x + x) * 32.0f, (Origin.y + y) * 32.0f);
			if(Single)
			{
				pLayer->BrushDraw(pBrush, Pos);
			}
			else
			{
				CLayerGroup Cell(pBrushMap);
				CUIRect CellRect;
				CellRect.x = BrushX * 32.0f;
				CellRect.y = BrushY * 32.0f;
				CellRect.w = 32.0f;
				CellRect.h = 32.0f;
				if(pBrush->BrushGrab(&Cell, CellRect))
					pLayer->BrushDraw(Cell.m_vpLayers[0].get(), Pos);
			}
		}
	}
}

// paints the clicked cell and every cell with the same tile that is connected to it through its
// sides, repeating the brush as a pattern from the clicked cell
static void BucketFill(CLayerTiles *pLayer, CLayerTiles *pBrush, CEditorMap *pBrushMap, ivec2 Start)
{
	const int Width = pLayer->m_Width;
	const int Height = pLayer->m_Height;
	if(Start.x < 0 || Start.y < 0 || Start.x >= Width || Start.y >= Height)
		return;

	const int Target = pLayer->GetTile(Start.x, Start.y).m_Index;
	std::vector<char> vSeen((size_t)Width * Height, 0);
	vSeen[(size_t)Start.y * Width + Start.x] = 1;
	std::vector<ivec2> vStack = {Start};
	std::vector<ivec2> vCells;
	while(!vStack.empty())
	{
		const ivec2 Cell = vStack.back();
		vStack.pop_back();
		vCells.push_back(Cell);
		for(const ivec2 Next : {ivec2(Cell.x + 1, Cell.y), ivec2(Cell.x - 1, Cell.y), ivec2(Cell.x, Cell.y + 1), ivec2(Cell.x, Cell.y - 1)})
		{
			if(Next.x < 0 || Next.y < 0 || Next.x >= Width || Next.y >= Height || vSeen[(size_t)Next.y * Width + Next.x])
				continue;
			if(pLayer->GetTile(Next.x, Next.y).m_Index != Target)
				continue;
			vSeen[(size_t)Next.y * Width + Next.x] = 1;
			vStack.push_back(Next);
		}
	}

	const bool Single = pBrush->m_Width == 1 && pBrush->m_Height == 1;
	// a brush of only air erases, like drawing with it does
	const bool AirBrush = pBrush->IsEmpty();
	if(AirBrush && Target == 0)
		return;
	std::vector<std::unique_ptr<CLayerGroup>> vpBrushCells((size_t)pBrush->m_Width * pBrush->m_Height);
	for(const ivec2 &Cell : vCells)
	{
		const int BrushX = ((Cell.x - Start.x) % pBrush->m_Width + pBrush->m_Width) % pBrush->m_Width;
		const int BrushY = ((Cell.y - Start.y) % pBrush->m_Height + pBrush->m_Height) % pBrush->m_Height;
		if(!AirBrush && pBrush->CLayerTiles::GetTile(BrushX, BrushY).m_Index == 0)
			continue;
		const vec2 Pos(Cell.x * 32.0f, Cell.y * 32.0f);
		if(Single)
		{
			pLayer->BrushDraw(pBrush, Pos);
			continue;
		}
		std::unique_ptr<CLayerGroup> &pBrushCell = vpBrushCells[(size_t)BrushY * pBrush->m_Width + BrushX];
		if(!pBrushCell)
		{
			pBrushCell = std::make_unique<CLayerGroup>(pBrushMap);
			CUIRect CellRect;
			CellRect.x = BrushX * 32.0f;
			CellRect.y = BrushY * 32.0f;
			CellRect.w = 32.0f;
			CellRect.h = 32.0f;
			pBrush->BrushGrab(pBrushCell.get(), CellRect);
		}
		if(!pBrushCell->m_vpLayers.empty())
			pLayer->BrushDraw(pBrushCell->m_vpLayers[0].get(), Pos);
	}
}

// the tiles of the tile picker, as cells: at least the cell that was clicked
static void PickerCells(const CUIRect &Rect, ivec2 *pFrom, ivec2 *pTo)
{
	pFrom->x = (int)std::floor(Rect.x / 32.0f);
	pFrom->y = (int)std::floor(Rect.y / 32.0f);
	pTo->x = std::max((int)std::ceil((Rect.x + Rect.w) / 32.0f), pFrom->x + 1);
	pTo->y = std::max((int)std::ceil((Rect.y + Rect.h) / 32.0f), pFrom->y + 1);
}

// shows which tiles of the tile picker are in the brush
static void RenderPickerSelection(const CLayerGroup *pBrush)
{
	bool aSelected[256] = {false};
	for(const auto &pLayer : pBrush->m_vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_TILES)
			continue;
		const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
		for(int i = 0; i < pTiles->m_Width * pTiles->m_Height; i++)
			aSelected[pTiles->m_pTiles[i].m_Index] = true;
	}
	for(int i = 1; i < 256; i++)
	{
		if(!aSelected[i])
			continue;
		CUIRect Cell;
		Cell.x = (i % 16) * 32.0f;
		Cell.y = (i / 16) * 32.0f;
		Cell.w = 32.0f;
		Cell.h = 32.0f;
		Cell.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.4f), IGraphics::CORNER_NONE, 0.0f);
	}
}

// takes the tiles inside the rectangle of the tile picker out of the brush
static void DeselectPickerTiles(CLayerGroup *pBrush, const CUIRect &Rect)
{
	ivec2 From, To;
	PickerCells(Rect, &From, &To);
	bool Left = false;
	for(const auto &pLayer : pBrush->m_vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_TILES)
		{
			Left = true;
			continue;
		}
		const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
		for(int i = 0; i < pTiles->m_Width * pTiles->m_Height; i++)
		{
			const int Index = pTiles->m_pTiles[i].m_Index;
			if(Index == 0)
				continue;
			if(Index % 16 >= From.x && Index % 16 < To.x && Index / 16 >= From.y && Index / 16 < To.y)
				pTiles->m_pTiles[i] = CTile{};
			else
				Left = true;
		}
	}
	if(!Left)
		pBrush->Clear();
}

// adds the tiles inside the rectangle of the tile picker to the brush. The brush is grabbed again
// from the picker, keeping only the selected tiles, so the tiles stay in the layout of the tileset
static void AddPickerTiles(CLayerGroup *pBrush, CLayerTiles *pPicker, const CUIRect &Rect)
{
	bool aSelected[256] = {false};
	for(const auto &pLayer : pBrush->m_vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_TILES)
			continue;
		const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
		for(int i = 0; i < pTiles->m_Width * pTiles->m_Height; i++)
			aSelected[pTiles->m_pTiles[i].m_Index] = true;
	}

	ivec2 From, To;
	PickerCells(Rect, &From, &To);
	for(int y = std::max(From.y, 0); y < std::min(To.y, 16); y++)
		for(int x = std::max(From.x, 0); x < std::min(To.x, 16); x++)
			aSelected[y * 16 + x] = true;
	aSelected[0] = false;

	ivec2 Min(16, 16), Max(-1, -1);
	for(int i = 1; i < 256; i++)
	{
		if(!aSelected[i])
			continue;
		Min = ivec2(std::min(Min.x, i % 16), std::min(Min.y, i / 16));
		Max = ivec2(std::max(Max.x, i % 16), std::max(Max.y, i / 16));
	}
	if(Max.x < 0)
		return;

	CUIRect Box;
	Box.x = Min.x * 32.0f;
	Box.y = Min.y * 32.0f;
	Box.w = (Max.x - Min.x + 1) * 32.0f;
	Box.h = (Max.y - Min.y + 1) * 32.0f;
	pBrush->Clear();
	pPicker->BrushGrab(pBrush, Box);
	for(const auto &pLayer : pBrush->m_vpLayers)
	{
		const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
		for(int i = 0; i < pTiles->m_Width * pTiles->m_Height; i++)
			if(!aSelected[pTiles->m_pTiles[i].m_Index])
				pTiles->m_pTiles[i] = CTile{};
	}
}

// removes the corners from a brush that was grabbed from the square around the circle
static void MaskCircleBrush(CLayerGroup *pBrush, ivec2 Origin, int Size)
{
	const int GrabX = std::max(Origin.x, 0);
	const int GrabY = std::max(Origin.y, 0);
	for(const auto &pBrushLayer : pBrush->m_vpLayers)
	{
		if(pBrushLayer->m_Type != LAYERTYPE_TILES)
			continue;
		CLayerTiles *pTiles = static_cast<CLayerTiles *>(pBrushLayer.get());
		for(int y = 0; y < pTiles->m_Height; y++)
		{
			for(int x = 0; x < pTiles->m_Width; x++)
			{
				if(!IsCircleCell(GrabX + x - Origin.x, GrabY + y - Origin.y, Size))
					pTiles->m_pTiles[y * pTiles->m_Width + x] = CTile{};
			}
		}
	}
}

static void RenderCirclePreview(IGraphics *pGraphics, CLayerGroup *pGroup, ivec2 Origin, int Size, float Alpha)
{
	pGroup->MapScreen();
	pGraphics->TextureClear();
	pGraphics->QuadsBegin();
	pGraphics->SetColor(1.0f, 1.0f, 1.0f, Alpha);
	for(int y = 0; y < Size; y++)
	{
		for(int x = 0; x < Size; x++)
		{
			if(IsCircleCell(x, y, Size))
			{
				IGraphics::CQuadItem Cell((Origin.x + x) * 32.0f, (Origin.y + y) * 32.0f, 32.0f, 32.0f);
				pGraphics->QuadsDrawTL(&Cell, 1);
			}
		}
	}
	pGraphics->QuadsEnd();
}

void CMapView::CState::Reset(CEditor *pEditor)
{
	m_Zoom = CSmoothValue(200.0f, 10.0f, 20000.0f);
	m_Zoom.OnInit(pEditor);
	m_WorldZoom = 1.0f;
	m_WorldOffset = vec2(0.0f, 0.0f);
	m_WorldOffsetTarget = vec2(0.0f, 0.0f);
	m_EditorOffset = vec2(0.0f, 0.0f);
	m_MouseWorldScale = 1.0f;
	m_MouseWorldPos = vec2(0.0f, 0.0f);
	m_MouseWorldNoParaPos = vec2(0.0f, 0.0f);
	m_MouseDeltaWorld = vec2(0.0f, 0.0f);
	m_ActiveOp = EActiveOp::NONE;
}

// TexStudio smart tile continuation: a one tile brush continues the pattern of the tiles before the drawn spot. In each of
// the four directions the run of tiles that leads to it is read; a repeating pattern (A B A B, A B C A B C) goes on, or
// tile numbers that go up or down by the same step (1 2 3 -> 4); never in game/front layers. The longest run wins. Returns false to draw normally.
static bool SmartTileDraw(CLayerTiles *pLayer, const CLayerTiles *pBrushLayer, vec2 Pos, ivec2 &LastCell)
{
	// never in game layers: there each number is a tile kind, and unhook drawn next to hook / freeze columns became hook or
	// live freeze (user, 2026-12-05); a game tile is always drawn as it is
	if(pBrushLayer->m_Width != 1 || pBrushLayer->m_Height != 1 || pLayer->m_HasGame || pLayer->m_HasFront || pLayer->m_HasTele || pLayer->m_HasSpeedup || pLayer->m_HasSwitch || pLayer->m_HasTune)
		return false;
	const int X = pLayer->ConvertX(Pos.x), Y = pLayer->ConvertY(Pos.y);
	if(X < 0 || Y < 0 || X >= pLayer->m_Width || Y >= pLayer->m_Height)
		return false;
	if(ivec2(X, Y) == LastCell)
		return true;
	const auto &&Same = [](const CTile &A, const CTile &B) { return A.m_Index == B.m_Index && A.m_Flags == B.m_Flags; };
	bool Found = false;
	int BestRun = 0;
	CTile Best{};
	static const int s_aDx[4] = {1, -1, 0, 0}, s_aDy[4] = {0, 0, 1, -1};
	for(int d = 0; d < 4; d++)
	{
		// the tiles leading to the spot, oldest first
		std::vector<CTile> vRun;
		for(int k = 1; k <= 24; k++)
		{
			const int Tx = X - s_aDx[d] * k, Ty = Y - s_aDy[d] * k;
			if(Tx < 0 || Ty < 0 || Tx >= pLayer->m_Width || Ty >= pLayer->m_Height)
				break;
			const CTile Tile = pLayer->GetTile(Tx, Ty);
			if(Tile.m_Index == 0)
				break;
			vRun.insert(vRun.begin(), Tile);
		}
		const int n = (int)vRun.size();
		if(n < 2 || n <= BestRun)
			continue;
		// only a pattern the brush tile is part of goes on: air or another tile next to it is drawn as it is
		const int BrushIndex = pBrushLayer->GetTile(0, 0).m_Index;
		if(std::none_of(vRun.begin(), vRun.end(), [BrushIndex](const CTile &Tile) { return Tile.m_Index == BrushIndex; }))
			continue;
		CTile Next{};
		bool Ok = false;
		for(int P = 1; P * 2 <= n && !Ok; P++)
		{
			bool Repeats = true;
			for(int i = P; i < n && Repeats; i++)
				Repeats = Same(vRun[i], vRun[i - P]);
			if(Repeats)
			{
				Next = vRun[n - P];
				Ok = true;
			}
		}
		// counting up or down needs 3 tiles, and never in game/front layers: there the numbers are tile kinds
		// (hook 1, death 2, unhook 3), so death drawn under a hook tile must not become unhook, 4, ...
		if(!Ok && n >= 3 && !pLayer->m_HasGame && !pLayer->m_HasFront)
		{
			const int Step = vRun[n - 1].m_Index - vRun[n - 2].m_Index;
			bool Even = Step != 0;
			for(int i = 1; i < n && Even; i++)
				Even = vRun[i].m_Index - vRun[i - 1].m_Index == Step && vRun[i].m_Flags == vRun[0].m_Flags;
			const int Index = vRun[n - 1].m_Index + Step;
			if(Even && Index >= 1 && Index <= 255)
			{
				Next = vRun[n - 1];
				Next.m_Index = Index;
				Ok = true;
			}
		}
		if(Ok)
		{
			Found = true;
			BestRun = n;
			Best = Next;
		}
	}
	if(!Found)
		return false;
	LastCell = ivec2(X, Y);
	pLayer->SetTile(X, Y, Best);
	return true;
}

void CMapView::OnInit(CEditor *pEditor)
{
	CEditorComponent::OnInit(pEditor);
	RegisterSubComponent(m_MapGrid);
	RegisterSubComponent(m_ProofMode);
	InitSubComponents();
}

void CMapView::OnMapLoad()
{
	m_ProofMode.OnMapLoad();
}

bool CMapView::IsFocused()
{
	return GetWorldOffset() == (m_ProofMode.IsModeMenu() ? m_ProofMode.CurrentMenuBackgroundPosition() : vec2(0.0f, 0.0f));
}

void CMapView::Focus()
{
	SetWorldOffset(m_ProofMode.IsModeMenu() ? m_ProofMode.CurrentMenuBackgroundPosition() : vec2(0.0f, 0.0f));
}

void CMapView::RenderGroupBorder()
{
	std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
	if(pGroup)
	{
		pGroup->MapScreen();

		for(size_t i = 0; i < Map()->m_vSelectedLayers.size(); i++)
		{
			std::shared_ptr<CLayer> pLayer = Map()->SelectedLayerType(i, LAYERTYPE_TILES);
			if(pLayer)
			{
				CUIRect BorderRect;
				BorderRect.x = 0.0f;
				BorderRect.y = 0.0f;
				pLayer->GetSize(&BorderRect.w, &BorderRect.h);
				BorderRect.DrawOutline(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
			}
		}

		// layers selected in other groups
		for(const auto &pLayer : Map()->m_vpExtraSelectedLayers)
		{
			if(pLayer->m_Type != LAYERTYPE_TILES)
				continue;
			Map()->m_vpGroups[Map()->FindLayerGroup(pLayer)]->MapScreen();
			CUIRect BorderRect;
			BorderRect.x = 0.0f;
			BorderRect.y = 0.0f;
			pLayer->GetSize(&BorderRect.w, &BorderRect.h);
			BorderRect.DrawOutline(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
		}
		pGroup->MapScreen();
	}
}

void CMapView::RenderEditorMap()
{
	if(Editor()->m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr && Input()->ShiftIsPressed() && !Input()->ModifierIsPressed() && Input()->KeyPress(KEY_G))
	{
		const bool AnyHidden =
			!Map()->m_pGameLayer->m_Visible ||
			(Map()->m_pFrontLayer && !Map()->m_pFrontLayer->m_Visible) ||
			(Map()->m_pTeleLayer && !Map()->m_pTeleLayer->m_Visible) ||
			(Map()->m_pTele2Layer && !Map()->m_pTele2Layer->m_Visible) ||
			(Map()->m_pSpeedupLayer && !Map()->m_pSpeedupLayer->m_Visible) ||
			(Map()->m_pTuneLayer && !Map()->m_pTuneLayer->m_Visible) ||
			(Map()->m_pSwitchLayer && !Map()->m_pSwitchLayer->m_Visible) ||
			(Map()->m_pSwitch2Layer && !Map()->m_pSwitch2Layer->m_Visible);
		Map()->m_pGameLayer->m_Visible = AnyHidden;
		if(Map()->m_pFrontLayer)
			Map()->m_pFrontLayer->m_Visible = AnyHidden;
		if(Map()->m_pTeleLayer)
			Map()->m_pTeleLayer->m_Visible = AnyHidden;
		if(Map()->m_pTele2Layer)
			Map()->m_pTele2Layer->m_Visible = AnyHidden;
		if(Map()->m_pSpeedupLayer)
			Map()->m_pSpeedupLayer->m_Visible = AnyHidden;
		if(Map()->m_pTuneLayer)
			Map()->m_pTuneLayer->m_Visible = AnyHidden;
		if(Map()->m_pSwitchLayer)
			Map()->m_pSwitchLayer->m_Visible = AnyHidden;
		if(Map()->m_pSwitch2Layer)
			Map()->m_pSwitch2Layer->m_Visible = AnyHidden;
	}

	// TexStudio: the whole map screenshot shows no game layers (game, front, tele, tune, switch, speedup) and no sounds
	const bool MapShot = Editor()->m_MapShotStep != 0;
	std::vector<std::shared_ptr<CLayer>> vpShotHidden;
	if(MapShot)
	{
		for(auto &pGroup : Map()->m_vpGroups)
			for(auto &pLayer : pGroup->m_vpLayers)
				if(pLayer->m_Visible && (pLayer->IsEntitiesLayer() || pLayer->m_Type == LAYERTYPE_SOUNDS))
				{
					pLayer->m_Visible = false;
					vpShotHidden.push_back(pLayer);
				}
	}

	for(auto &pGroup : Map()->m_vpGroups)
	{
		if(pGroup->m_Visible)
			pGroup->Render(Map());
	}

	for(auto &pLayer : vpShotHidden)
		pLayer->m_Visible = true;
	if(MapShot)
		return;

	// render the game, tele, speedup, front, tune and switch above everything else
	if(Map()->m_pGameGroup->m_Visible)
	{
		Map()->m_pGameGroup->MapScreen();
		for(auto &pLayer : Map()->m_pGameGroup->m_vpLayers)
		{
			if(pLayer->m_Visible && pLayer->IsEntitiesLayer())
				pLayer->Render(Map());
		}
	}

	std::shared_ptr<CLayerTiles> pSelectedTilesLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(Editor()->m_ShowTileInfo != CEditor::SHOW_TILE_OFF && pSelectedTilesLayer && pSelectedTilesLayer->m_Visible && Zoom()->GetValue() <= 300.0f)
	{
		Map()->SelectedGroup()->MapScreen();
		pSelectedTilesLayer->ShowInfo();
	}
}

void CMapView::Render(CUIRect View)
{
	m_LastViewport = View;
	if(m_HasPendingMiddle)
	{
		m_HasPendingMiddle = false;
		SetEditorOffset(ViewCenterCorrection());
		SetWorldOffset(m_PendingMiddle);
	}
	Editor()->m_DoodadTool.CheckMapChange(Map());

	// render all good stuff
	if(!Editor()->m_ShowPicker)
	{
		RenderEditorMap();
		// TexStudio: the whole map screenshot shows only the map: no borders, grid, brush or sound icons
		if(Editor()->m_MapShotStep != 0)
		{
			Ui()->MapScreen();
			return;
		}

		// TexStudio: while the "×N" menu is open, the copies it makes show on the map: the first object white,
		// the copies that would be taken away red, the new ones yellow
		const CEditor::SCopiesPreview &Preview = Editor()->m_CopiesPreview;
		std::shared_ptr<CLayerGroup> pPreviewGroup = Map()->SelectedGroup() ? Map()->SelectedGroup() : Map()->m_pGameGroup;
		if(Preview.m_Time >= 0.0 && Client()->GlobalTime() - Preview.m_Time < 0.25 && pPreviewGroup)
		{
			pPreviewGroup->MapScreen();
			const auto &&Box = [&](ivec2 Cell, int W, int H, ColorRGBA Color, float FillAlpha) {
				CUIRect Rect;
				Rect.x = Cell.x * 32.0f;
				Rect.y = Cell.y * 32.0f;
				Rect.w = W * 32.0f;
				Rect.h = H * 32.0f;
				Rect.Draw(ColorRGBA(Color.r, Color.g, Color.b, FillAlpha), IGraphics::CORNER_NONE, 0.0f);
				Rect.DrawOutline(Color);
			};
			const CEditor::SLastCopies &Last = Editor()->m_LastCopies;
			if(Last.m_Valid)
				for(int c = 1; c <= Last.m_Count; c++)
					Box(Last.m_First + Last.m_Step * c, Last.m_W, Last.m_H, ColorRGBA(1.0f, 0.2f, 0.2f, 1.0f), 0.15f);
			Box(Preview.m_First, Preview.m_W, Preview.m_H, ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), 0.1f);
			if(Preview.m_Step != ivec2(0, 0))
				for(int c = 1; c <= Preview.m_Count; c++)
					Box(Preview.m_First + Preview.m_Step * c, Preview.m_W, Preview.m_H, ColorRGBA(1.0f, 0.8f, 0.2f, 1.0f), 0.3f);
			Ui()->MapScreen();
		}
	}
	else
	{
		// fix aspect ratio of the image in the picker
		float Max = std::min(View.w, View.h);
		View.w = View.h = Max;
	}

	// TexStudio: in the layout edit mode the map is not edited, the mouse moves the lines and buttons
	// a click on an open menu (gores parts, drag parts, doodads...) is not for the map below it
	const bool Inside = Ui()->MouseInside(&View) && !Editor()->LayoutEditing() && !Ui()->IsPopupHovered();

	// fetch mouse position
	float wx = Editor()->m_QuadBrushScaling ? Editor()->m_QuadBrushScalePos.x : Editor()->m_CircleCtrlSizing ? Editor()->m_CircleSizePos.x : MouseWorldPos().x;
	float wy = Editor()->m_QuadBrushScaling ? Editor()->m_QuadBrushScalePos.y : Editor()->m_CircleCtrlSizing ? Editor()->m_CircleSizePos.y : MouseWorldPos().y;
	float mx = Ui()->MouseX();
	float my = Ui()->MouseY();

	static float s_StartWx = 0;
	static float s_StartWy = 0;
	static float s_PressTime = 0; // when the mouse button was pressed on the map

	// remap the screen so it can display the whole tileset
	if(Editor()->m_ShowPicker)
	{
		CUIRect Screen = *Ui()->Screen();
		float Size = 32.0f * 16.0f;
		float w = Size * (Screen.w / View.w);
		float h = Size * (Screen.h / View.h);
		float x = -(View.x / Screen.w) * w;
		float y = -(View.y / Screen.h) * h;
		wx = x + w * mx / Screen.w;
		wy = y + h * my / Screen.h;
		std::shared_ptr<CLayerTiles> pTileLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
		if(pTileLayer)
		{
			CScreenRect ScreenRect(x, y, w, h);
			Graphics()->MapScreen(ScreenRect);
			Editor()->m_pTilesetPicker->m_Image = pTileLayer->m_Image;
			if(Editor()->m_BrushColorEnabled)
			{
				Editor()->m_pTilesetPicker->m_Color = pTileLayer->m_Color;
				Editor()->m_pTilesetPicker->m_Color.a = 255;
			}
			else
			{
				Editor()->m_pTilesetPicker->m_Color = {255, 255, 255, 255};
			}

			Editor()->m_pTilesetPicker->m_HasGame = pTileLayer->m_HasGame;
			Editor()->m_pTilesetPicker->m_HasTele = pTileLayer->m_HasTele;
			Editor()->m_pTilesetPicker->m_HasSpeedup = pTileLayer->m_HasSpeedup;
			Editor()->m_pTilesetPicker->m_HasFront = pTileLayer->m_HasFront;
			Editor()->m_pTilesetPicker->m_HasSwitch = pTileLayer->m_HasSwitch;
			Editor()->m_pTilesetPicker->m_HasTune = pTileLayer->m_HasTune;

			Editor()->m_pTilesetPicker->Render(Map());

			if(Editor()->m_ShowTileInfo != CEditor::SHOW_TILE_OFF)
				Editor()->m_pTilesetPicker->ShowInfo();

			RenderPickerSelection(Editor()->m_pBrush.get());

			str_copy(Editor()->m_aTooltip, "Click or drag left mouse button to create a brush or add tiles to it. Hold shift and drag to deselect tiles of the brush. Hover individual tiles for explanation.");
		}
		else
		{
			std::shared_ptr<CLayerQuads> pQuadLayer = std::static_pointer_cast<CLayerQuads>(Map()->SelectedLayerType(0, LAYERTYPE_QUADS));
			if(pQuadLayer)
			{
				Editor()->m_pQuadsetPicker->m_Image = pQuadLayer->m_Image;
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[0].x = f2fx(View.x);
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[0].y = f2fx(View.y);
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[1].x = f2fx((View.x + View.w));
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[1].y = f2fx(View.y);
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[2].x = f2fx(View.x);
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[2].y = f2fx((View.y + View.h));
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[3].x = f2fx((View.x + View.w));
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[3].y = f2fx((View.y + View.h));
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[4].x = f2fx((View.x + View.w / 2));
				Editor()->m_pQuadsetPicker->m_vQuads[0].m_aPoints[4].y = f2fx((View.y + View.h / 2));
				Editor()->m_pQuadsetPicker->Render(Map());
			}
		}
	}

	// draw layer borders
	std::pair<int, std::shared_ptr<CLayer>> apEditLayers[128];
	size_t NumEditLayers = 0;

	if(Editor()->m_ShowPicker && Map()->SelectedLayer(0) && Map()->SelectedLayer(0)->m_Type == LAYERTYPE_TILES)
	{
		apEditLayers[0] = {0, Editor()->m_pTilesetPicker};
		NumEditLayers++;
	}
	else if(Editor()->m_ShowPicker)
	{
		apEditLayers[0] = {0, Editor()->m_pQuadsetPicker};
		NumEditLayers++;
	}
	else
	{
		Map()->CleanExtraSelection();

		// pick a type of layers to edit, preferring Tiles layers.
		int EditingType = -1;
		for(size_t i = 0; i < Map()->m_vSelectedLayers.size(); i++)
		{
			std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(i);
			// TexStudio: the "Edit quads" button (tile and quad layers selected) prefers the quad layers
			const int Preferred = Editor()->m_MixedEditQuads ? LAYERTYPE_QUADS : LAYERTYPE_TILES;
			if(pLayer && (EditingType == -1 || pLayer->m_Type == Preferred))
			{
				EditingType = pLayer->m_Type;
				if(EditingType == Preferred)
					break;
			}
		}
		for(size_t i = 0; i < Map()->m_vSelectedLayers.size() && NumEditLayers < 128; i++)
		{
			apEditLayers[NumEditLayers] = {Map()->m_vSelectedLayers[i], Map()->SelectedLayerType(i, EditingType)};
			if(apEditLayers[NumEditLayers].second)
			{
				NumEditLayers++;
			}
		}
		// tile layers selected in other groups get the same brush at the same tile positions
		if(EditingType == LAYERTYPE_TILES)
		{
			for(const auto &pLayer : Map()->m_vpExtraSelectedLayers)
			{
				if(pLayer->m_Type == LAYERTYPE_TILES && NumEditLayers < 128)
					apEditLayers[NumEditLayers++] = {-1, pLayer};
			}
		}

		if(Map()->m_pGameGroup)
		{
			Editor()->m_DoodadTool.RenderAreas(Map()->m_pGameGroup.get());
			Editor()->RenderGenRoutes(Map()->m_pGameGroup.get());
			Editor()->RenderAutoTerrainAreas();
			Editor()->PixelArt()->RenderMapPreview(Map()->m_pGameGroup.get());
		}
		RenderGroupBorder();
		MapGrid()->Render();
	}

	// TexStudio: dragging a co-create area: the view scrolls when the mouse is near (or past) an edge of the map view
	if(Editor()->Collab()->IsMovingArea())
	{
		constexpr float EDGE = 40.0f, SPEED = 900.0f;
		const vec2 Mouse = Ui()->MousePos();
		vec2 Dir(0.0f, 0.0f);
		if(Mouse.x < View.x + EDGE)
			Dir.x = -std::clamp((View.x + EDGE - Mouse.x) / EDGE, 0.0f, 2.0f);
		else if(Mouse.x > View.x + View.w - EDGE)
			Dir.x = std::clamp((Mouse.x - (View.x + View.w - EDGE)) / EDGE, 0.0f, 2.0f);
		if(Mouse.y < View.y + EDGE)
			Dir.y = -std::clamp((View.y + EDGE - Mouse.y) / EDGE, 0.0f, 2.0f);
		else if(Mouse.y > View.y + View.h - EDGE)
			Dir.y = std::clamp((Mouse.y - (View.y + View.h - EDGE)) / EDGE, 0.0f, 2.0f);
		if(Dir != vec2(0.0f, 0.0f))
			PanWorld(Dir * SPEED * Client()->RenderFrameTime() * MouseWorldScale());
		// the mouse left the map view: the drag still follows it (the map input below runs only inside)
		if(!Inside)
			Editor()->Collab()->DoAreaDeleteInput(MouseWorldNoParaPos());
	}

	const bool ShouldPan = Ui()->HotItem() == Editor()->MapView() && ((Input()->ModifierIsPressed() && Ui()->MouseButton(0)) || Ui()->MouseButton(2));
	if(Editor()->m_pContainerPanned == Editor()->MapView())
	{
		// do panning
		if(ShouldPan)
		{
			if(Input()->ShiftIsPressed())
				Map()->m_MapViewState.m_ActiveOp = EActiveOp::PAN_EDITOR;
			else
				Map()->m_MapViewState.m_ActiveOp = EActiveOp::PAN_WORLD;
			Ui()->SetActiveItem(Editor()->MapView());
		}
		else
			Map()->m_MapViewState.m_ActiveOp = EActiveOp::NONE;

		if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::PAN_WORLD)
			PanWorld(-Ui()->MouseDelta() * MouseWorldScale());
		else if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::PAN_EDITOR)
			OffsetEditor(-Ui()->MouseDelta() * MouseWorldScale());

		if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::NONE)
			Editor()->m_pContainerPanned = nullptr;
	}

	if(Inside)
	{
		Ui()->SetHotItem(Editor()->MapView());

		// do global operations like pan and zoom
		if(Ui()->CheckActiveItem(nullptr) && (Ui()->MouseButton(0) || Ui()->MouseButton(2)))
		{
			s_StartWx = wx;
			s_StartWy = wy;
			s_PressTime = Editor()->Client()->GlobalTime();

			if(ShouldPan && Editor()->m_pContainerPanned == nullptr)
				Editor()->m_pContainerPanned = Editor()->MapView();
		}

		const bool TerrainSelecting = Editor()->m_TerrainSelecting && !Editor()->m_ShowPicker && Map()->m_pGameGroup;
		const bool DrawingPath = !TerrainSelecting && Editor()->m_DoodadTool.m_DrawingPath && !Editor()->m_ShowPicker && Map()->m_pGameGroup;
		const bool SelectingArea = !TerrainSelecting && !DrawingPath && Editor()->m_DoodadTool.m_SelectingArea && !Editor()->m_ShowPicker && Map()->m_pGameGroup;
		// after generating (the drawing has ended), holding the right button still removes the drawn gores way until
		// another tool is chosen; while drawing the drawing does it itself
		{
			CDoodadTool &Tool = Editor()->m_DoodadTool;
			static float s_WayHoldStart = -1.0f;
			if(!Tool.m_DrawingPath && Tool.m_GoresActive && !Tool.m_vPaths.empty() && Ui()->MouseButton(1))
			{
				if(s_WayHoldStart < 0.0f)
					s_WayHoldStart = Client()->GlobalTime();
				else if(Client()->GlobalTime() - s_WayHoldStart > 0.4f)
					Tool.CancelPath();
			}
			else if(!Ui()->MouseButton(1))
				s_WayHoldStart = -1.0f;
		}
		if(Editor()->Collab()->IsPlayersOpen())
		{
			// TexStudio: the co-create Players window is open, clicks on the map do nothing (moving the map still works)
		}
		else if(Editor()->Collab()->DoAreaDeleteInput(MouseWorldNoParaPos()))
		{
			// TexStudio: the mouse is on a co-create area's delete button
		}
		else if(Editor()->Collab()->IsPickingArea() && !Editor()->m_ShowPicker)
		{
			// TexStudio: co-create edit areas for somebody
			Editor()->Collab()->DoAreaPickInput(MouseWorldNoParaPos());
		}
		else if(TerrainSelecting)
		{
			// the auto terrain areas, its own selection
			Editor()->DoAutoTerrainAreaInput(MouseWorldNoParaPos());
		}
		else if(DrawingPath)
		{
			// drawing the way of the gores parts in game tiles, with shift a second way
			CDoodadTool &Tool = Editor()->m_DoodadTool;
			const vec2 PathPos = MouseWorldNoParaPos();
			static bool s_DrawingPath = false;
			static bool s_PathRightHeld = false;
			static float s_PathRightStart = 0.0f;
			if(Tool.m_RacePath)
				str_copy(Editor()->m_aTooltip, "Race parts: drag to draw the way from the start to the finish, drawing again goes on with it from its end. Right click makes a race course along it (again: a new one replaces it). Esc or holding the right button removes the drawn way.");
			else
				str_copy(Editor()->m_aTooltip, "Drag to draw the way from the start to the finish, drawing again goes on with it from its end (Ctrl+Z takes back the last drawing). Hold shift to draw a second, harder way from one spot of the way to a later one. Right click generates the parts along the way. Esc or holding the right button removes the drawn way.");
			const int TileX = (int)std::floor(PathPos.x / 32.0f);
			const int TileY = (int)std::floor(PathPos.y / 32.0f);
			// a click on the map that closes a menu (the gores parts window) draws nothing, until the button is let go
			static bool s_ClosingClick = false;
			if(!s_DrawingPath && Ui()->MouseButton(0) && Ui()->IsPopupOpen())
				s_ClosingClick = true;
			else if(!Ui()->MouseButton(0))
				s_ClosingClick = false;
			if(Ui()->MouseButton(0) && !Input()->ModifierIsPressed() && !s_ClosingClick)
			{
				if(!s_DrawingPath)
				{
					s_DrawingPath = true;
					Ui()->SetActiveItem(Editor()->MapView());
					Tool.BeginPath(TileX, TileY, Input()->ShiftIsPressed());
				}
				else
					Tool.ExtendPath(TileX, TileY);
			}
			else if(s_DrawingPath)
			{
				s_DrawingPath = false;
				if(Tool.m_DrawnPath >= 0 && Tool.m_DrawnPath < (int)Tool.m_vPaths.size() && Tool.m_vPaths[Tool.m_DrawnPath].m_vPoints.size() < 2)
					Tool.m_vPaths.erase(Tool.m_vPaths.begin() + Tool.m_DrawnPath);
				Tool.m_DrawnPath = -1;
				Tool.Save();
			}

			// a right click that closes a menu does not generate, until the button is let go
			static bool s_RightClosing = false;
			if(Ui()->MouseButton(1) && !s_PathRightHeld && (Ui()->IsPopupOpen() || Input()->AltIsPressed()))
				s_RightClosing = true;
			else if(!Ui()->MouseButton(1))
				s_RightClosing = false;

			// right click: the parts are generated along the way; holding the right button or Esc removes the drawn way
			if(Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE))
			{
				s_PathRightHeld = false;
				Tool.CancelPath();
			}
			else if(s_RightClosing)
			{
			}
			else if(Ui()->MouseButton(1))
			{
				if(!s_PathRightHeld)
					s_PathRightStart = Client()->GlobalTime();
				s_PathRightHeld = true;
				if(Client()->GlobalTime() - s_PathRightStart > 0.4f)
				{
					s_PathRightHeld = false;
					Tool.CancelPath();
				}
			}
			else if(s_PathRightHeld)
			{
				// a short right click generates, the drawing goes on
				s_PathRightHeld = false;
				if(Tool.m_RacePath)
					Editor()->GenerateRaceParts();
				else
					Editor()->GenerateGoresParts();
			}
		}
		else if(SelectingArea)
		{
			// doodad area selection, in game layer coordinates and independent of the selected layer
			CDoodadTool &Tool = Editor()->m_DoodadTool;
			const vec2 AreaPos = MouseWorldNoParaPos();
			static bool s_DraggingArea = false;
			static bool s_RightClickHeld = false;
			static vec2 s_AreaStart;

			static bool s_Removing = false; // the drag started with shift: it deselects
			if(Tool.m_AreaRightClick == 1)
				str_copy(Editor()->m_aTooltip, "Drag to select an area, hold shift and drag to deselect that part. Right click makes the drag parts in all selected areas (again: new ones replace them if \"Replace the last ones\" is on).");
			else if(Tool.m_AreaRightClick == 3)
				str_copy(Editor()->m_aTooltip, "Drag to select an area, hold shift and drag to deselect that part. Right click generates auto terrain in all selected areas, in the selected layers (again: a new one replaces it).");
			else if(Tool.m_AreaRightClick == 4)
				str_copy(Editor()->m_aTooltip, "Drag to select an area, hold shift and drag to deselect that part. Right click places doodads in all selected areas (again: new ones replace them); right click on a placed object switches it off.");
			else if(Tool.m_AreaRightClick == 2)
				str_copy(Editor()->m_aTooltip, "Drag to select an area, hold shift and drag to deselect that part. Right click copies all selected areas into the brush.");
			else if(Tool.m_AreaRightClick == 5)
				str_copy(Editor()->m_aTooltip, "Race parts: drag to select areas (the first one is the start, the last one the finish), hold shift and drag to deselect that part. Right click makes the race course (again: a new one replaces it).");
			else
				str_copy(Editor()->m_aTooltip, "Drag to select an area, hold shift and drag to deselect that part. Right click an area to deselect it, right click elsewhere to finish.");

			const int ToX = (int)std::floor(AreaPos.x / 32.0f);
			const int ToY = (int)std::floor(AreaPos.y / 32.0f);
			if(Ui()->MouseButton(0) && !Input()->ModifierIsPressed())
			{
				if(!s_DraggingArea)
				{
					s_DraggingArea = true;
					s_Removing = Input()->ShiftIsPressed();
					s_AreaStart = AreaPos;
					Ui()->SetActiveItem(Editor()->MapView());
				}
				const int FromX = (int)std::floor(s_AreaStart.x / 32.0f);
				const int FromY = (int)std::floor(s_AreaStart.y / 32.0f);
				CUIRect Rect;
				Rect.x = std::min(FromX, ToX) * 32.0f;
				Rect.y = std::min(FromY, ToY) * 32.0f;
				Rect.w = (std::abs(ToX - FromX) + 1) * 32.0f;
				Rect.h = (std::abs(ToY - FromY) + 1) * 32.0f;
				Map()->m_pGameGroup->MapScreen();
				Rect.Draw(s_Removing ? ColorRGBA(1.0f, 0.2f, 0.2f, 0.4f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.4f), IGraphics::CORNER_NONE, 0.0f);
				Ui()->MapScreen();
			}
			else if(s_DraggingArea)
			{
				s_DraggingArea = false;
				const int FromX = (int)std::floor(s_AreaStart.x / 32.0f);
				const int FromY = (int)std::floor(s_AreaStart.y / 32.0f);
				Tool.SelectArea(std::min(FromX, ToX), std::min(FromY, ToY), std::max(FromX, ToX), std::max(FromY, ToY), !s_Removing);
			}

			if(Ui()->MouseButton(1))
			{
				if(!s_RightClickHeld && !Input()->AltIsPressed()) // Alt + right click turns the tools off
				{
					// drag parts, auto terrain and doodads: the selecting goes on, the areas can be changed and made again
					if(Tool.m_AreaRightClick == 1)
						Editor()->GenerateDragParts();
					else if(Tool.m_AreaRightClick == 5)
						Editor()->GenerateRaceParts();
					else if(Tool.m_AreaRightClick == 3)
						Editor()->RegenerateAutoTerrain();
					else if(Tool.m_AreaRightClick == 4)
					{
						if(!Tool.ExcludePlacedAt(ToX, ToY))
						{
							if(!Tool.m_Scanned)
								Tool.Scan();
							Tool.Place();
						}
					}
					else if(Tool.m_AreaRightClick == 2)
					{
						Tool.m_SelectingArea = false; // finished: copy areas copies them all
						Tool.m_RightHeldAfterCopy = true;
					}
					else if(!Tool.ExcludePlacedAt(ToX, ToY) && !Tool.RemoveAreaAt(ToX, ToY))
						Tool.m_SelectingArea = false;
				}
				s_RightClickHeld = true;
			}
			else
			{
				s_RightClickHeld = false;
			}
		}
		// right click on an object the last doodad placing put on the map: it is switched off and the doodads are placed again
		else if(Ui()->HotItem() == Editor()->MapView() && Ui()->MouseButtonClicked(1) && !Input()->AltIsPressed() && !Editor()->m_DoodadTool.m_vPlacements.empty() &&
			Editor()->m_DoodadTool.ExcludePlacedAt((int)std::floor(MouseWorldNoParaPos().x / 32.0f), (int)std::floor(MouseWorldNoParaPos().y / 32.0f)))
		{
		}
		// typing with the letters found by Analyze
		else if(Editor()->FontTyper()->IsTypingAnalyzed() && Ui()->HotItem() == Editor()->MapView())
		{
			Editor()->FontTyper()->DoMapInput();
		}
		// brush editing
		else if(Ui()->HotItem() == Editor()->MapView())
		{
			if(Editor()->m_ShowPicker)
			{
				std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(0);
				int Layer;
				if(pLayer == Map()->m_pGameLayer)
					Layer = LAYER_GAME;
				else if(pLayer == Map()->m_pFrontLayer)
					Layer = LAYER_FRONT;
				else if(pLayer == Map()->m_pSwitchLayer || pLayer == Map()->m_pSwitch2Layer)
					Layer = LAYER_SWITCH;
				else if(pLayer == Map()->m_pTeleLayer || pLayer == Map()->m_pTele2Layer)
					Layer = LAYER_TELE;
				else if(pLayer == Map()->m_pSpeedupLayer)
					Layer = LAYER_SPEEDUP;
				else if(pLayer == Map()->m_pTuneLayer)
					Layer = LAYER_TUNE;
				else
					Layer = NUM_LAYERS;

				CExplanations::EGametype ExplanationGametype;
				if(Editor()->m_SelectEntitiesImage == "DDNet")
					ExplanationGametype = CExplanations::EGametype::DDNET;
				else if(Editor()->m_SelectEntitiesImage == "FNG")
					ExplanationGametype = CExplanations::EGametype::FNG;
				else if(Editor()->m_SelectEntitiesImage == "Race")
					ExplanationGametype = CExplanations::EGametype::RACE;
				else if(Editor()->m_SelectEntitiesImage == "Vanilla")
					ExplanationGametype = CExplanations::EGametype::VANILLA;
				else if(Editor()->m_SelectEntitiesImage == "blockworlds")
					ExplanationGametype = CExplanations::EGametype::BLOCKWORLDS;
				else
					ExplanationGametype = CExplanations::EGametype::NONE;

				if(Layer != NUM_LAYERS)
				{
					const char *pExplanation = CExplanations::Explain(ExplanationGametype, (int)wx / 32 + (int)wy / 32 * 16, Layer);
					if(pExplanation)
						str_copy(Editor()->m_aTooltip, pExplanation);
				}
			}
			else if(Editor()->m_pBrush->IsEmpty() && Map()->SelectedLayerType(0, LAYERTYPE_QUADS) != nullptr)
				str_copy(Editor()->m_aTooltip, "Use left mouse button to drag and create a brush. Hold shift to select multiple quads. Press R to rotate selected quads. Use ctrl+right click to select layer.");
			else if(Editor()->m_pBrush->IsEmpty())
			{
				if(g_Config.m_EdLayerSelector)
					str_copy(Editor()->m_aTooltip, "Use left mouse button to drag and create a brush. Use ctrl+right click to select layer of hovered tile.");
				else
					str_copy(Editor()->m_aTooltip, "Use left mouse button to drag and create a brush.");
			}
			else
			{
				// Alt behavior handled in CEditor::MouseAxisLock
				str_copy(Editor()->m_aTooltip, "Use left mouse button to paint with the brush. Right click to clear the brush. Hold Alt to lock the mouse movement to a single axis.");
			}

			const int CircleSize = Editor()->m_CircleBrushSize;
			const std::shared_ptr<CLayerGroup> pCircleGroup = Map()->SelectedGroup();
			const bool CircleMode = Editor()->m_CircleBrushEnabled && !Editor()->m_ShowPicker && pCircleGroup && Map()->SelectedLayerType(0, LAYERTYPE_TILES) != nullptr;
			const ivec2 CircleStart = CircleOrigin(wx, wy, CircleSize);
			static ivec2 s_LastCircleStart;
			static vec2 s_LastDrawPos;
			static ivec2 s_LastSmartCell(-1, -1);
			static bool s_PickerDeselect = false;
			static bool s_PickerAdd = false;
			// TexStudio: with "×N" on, hold Shift after placing the brush: the copies from the last object show,
			// a click places them, letting go of Shift without a click cancels
			static bool s_CopiesDrag = false; // the click that placed copies: nothing else happens until it is let go
			bool &s_HasLastStamp = Editor()->m_CopiesHasLastStamp;
			ivec2 &s_LastStamp = Editor()->m_CopiesLastStamp;
			static bool s_ShiftCopies = false;
			static ivec2 s_ShiftDelta;
			int &s_ShiftCount = Editor()->m_BrushCopiesCount;
			const ivec2 MouseCell((int)std::floor(wx / 32.0f), (int)std::floor(wy / 32.0f));
			// a click selects a circle, dragging selects a rectangle like without the circle tool, holding the button
			// in place (0.4 s) selects the one block
			const bool CircleClick = CircleMode && (int)std::floor(wx / 32.0f) == (int)std::floor(s_StartWx / 32.0f) && (int)std::floor(wy / 32.0f) == (int)std::floor(s_StartWy / 32.0f) &&
						 Editor()->Client()->GlobalTime() - s_PressTime < 0.4f;

			if(Ui()->CheckActiveItem(Editor()->MapView()))
			{
				CUIRect r;
				r.x = s_StartWx;
				r.y = s_StartWy;
				r.w = wx - s_StartWx;
				r.h = wy - s_StartWy;
				if(r.w < 0)
				{
					r.x += r.w;
					r.w = -r.w;
				}

				if(r.h < 0)
				{
					r.y += r.h;
					r.h = -r.h;
				}

				if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::BRUSH_DRAW)
				{
					if(!Editor()->m_pBrush->IsEmpty())
					{
						// draw with brush
						for(size_t k = 0; k < NumEditLayers; k++)
						{
							size_t BrushIndex = k % Editor()->m_pBrush->m_vpLayers.size();
							if(apEditLayers[k].second->m_Type == Editor()->m_pBrush->m_vpLayers[BrushIndex]->m_Type)
							{
								if(apEditLayers[k].second->m_Type == LAYERTYPE_TILES)
								{
									std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(apEditLayers[k].second);
									std::shared_ptr<CLayerTiles> pBrushLayer = std::static_pointer_cast<CLayerTiles>(Editor()->m_pBrush->m_vpLayers[BrushIndex]);

									if((!pLayer->m_HasTele || pBrushLayer->m_HasTele) && (!pLayer->m_HasSpeedup || pBrushLayer->m_HasSpeedup) && (!pLayer->m_HasFront || pBrushLayer->m_HasFront) && (!pLayer->m_HasGame || pBrushLayer->m_HasGame) && (!pLayer->m_HasSwitch || pBrushLayer->m_HasSwitch) && (!pLayer->m_HasTune || pBrushLayer->m_HasTune))
									{
										if(!CircleMode)
										{
											// a fast stroke (also with the axis lock) leaves no gaps: the spots between the last one and this one are drawn too
											const vec2 To(wx, wy);
											const int Steps = std::clamp((int)std::ceil(std::max(std::abs(To.x - s_LastDrawPos.x), std::abs(To.y - s_LastDrawPos.y)) / 32.0f), 1, 1024);
											for(int s = 1; s <= Steps; s++)
											{
												const vec2 Spot = mix(s_LastDrawPos, To, s / (float)Steps);
												if(!Editor()->m_SmartTileOn || !SmartTileDraw(pLayer.get(), pBrushLayer.get(), Spot, s_LastSmartCell))
													pLayer->BrushDraw(pBrushLayer.get(), Spot);
											}
										}
										else if(CircleStart != s_LastCircleStart)
											DrawCircleBrush(pLayer.get(), pBrushLayer.get(), Editor()->m_pBrush->Map(), CircleStart, CircleSize);
									}
								}
								else
								{
									apEditLayers[k].second->BrushDraw(Editor()->m_pBrush->m_vpLayers[BrushIndex].get(), vec2(wx, wy));
								}
							}
						}
						s_LastCircleStart = CircleStart;
						s_LastDrawPos = vec2(wx, wy);
						s_LastStamp = MouseCell;
						s_HasLastStamp = !CircleMode;
					}
				}
				else if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::BRUSH_GRAB)
				{
					if(!Ui()->MouseButton(0))
					{
						std::shared_ptr<CLayerQuads> pQuadLayer = std::static_pointer_cast<CLayerQuads>(Map()->SelectedLayerType(0, LAYERTYPE_QUADS));
						if(Input()->ShiftIsPressed() && pQuadLayer)
						{
							Map()->DeselectQuads();
							for(size_t i = 0; i < pQuadLayer->m_vQuads.size(); i++)
							{
								const CQuad &Quad = pQuadLayer->m_vQuads[i];
								vec2 Position = vec2(fx2f(Quad.m_aPoints[4].x), fx2f(Quad.m_aPoints[4].y));
								if(r.Inside(Position) && !Map()->IsQuadSelected(i))
									Map()->ToggleSelectQuad(i);
							}
						}
						else
						{
							if(CircleClick)
							{
								r.x = CircleStart.x * 32.0f;
								r.y = CircleStart.y * 32.0f;
								r.w = CircleSize * 32.0f;
								r.h = CircleSize * 32.0f;
							}

							const ivec2 GrabOrigin = ivec2(std::max(0, (int)(r.x / 32.0f)), std::max(0, (int)(r.y / 32.0f)));
							if(Input()->ModifierIsPressed() && !CircleClick && !Editor()->m_pBrush->IsEmpty() && Editor()->m_HasLastGrab)
							{
								// TexStudio: Ctrl+drag adds this area to the brush, where it is from the first one
								auto pAdded = std::make_shared<CLayerGroup>(Editor()->m_pBrush->Map());
								int Grabs = 0;
								for(size_t k = 0; k < NumEditLayers; k++)
									Grabs += apEditLayers[k].second->BrushGrab(pAdded.get(), r);
								if(Grabs > 0)
									Editor()->MergeGrabIntoBrush(pAdded, GrabOrigin);
							}
							else
							{
								// TODO: do all layers
								int Grabs = 0;
								for(size_t k = 0; k < NumEditLayers; k++)
									Grabs += apEditLayers[k].second->BrushGrab(Editor()->m_pBrush.get(), r);
								if(Grabs == 0)
									Editor()->m_pBrush->Clear();
								else if(CircleClick)
									MaskCircleBrush(Editor()->m_pBrush.get(), CircleStart, CircleSize);
								Editor()->m_HasLastGrab = Grabs > 0 && !CircleClick;
								Editor()->m_BrushGrabbedForSlot = Grabs > 0;
								Editor()->m_LastGrabOrigin = GrabOrigin;
								// TexStudio: copies start from the grabbed area itself, no need to place it first
								Editor()->m_CopiesLastStamp = GrabOrigin;
								Editor()->m_CopiesHasLastStamp = Grabs > 0 && !CircleClick;
								Editor()->m_LastCopies.m_Valid = false;
							}

							Editor()->m_ShowPickerToggle = false; // Close the tile picker after grabbing brush if it was toggled open
							Map()->DeselectQuads();
							Map()->DeselectQuadPoints();
						}
					}
					else
					{
						if(CircleClick)
						{
							RenderCirclePreview(Graphics(), pCircleGroup.get(), CircleStart, CircleSize, 0.4f);
						}
						else if(NumEditLayers > 0)
						{
							apEditLayers[0].second->BrushSelecting(r);
						}
						Ui()->MapScreen();
					}
				}
				else if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::BRUSH_PAINT)
				{
					if(s_CopiesDrag)
					{
						if(!Ui()->MouseButton(0))
							s_CopiesDrag = false;
					}
					else if(s_PickerDeselect || s_PickerAdd)
					{
						if(!Ui()->MouseButton(0))
						{
							if(Editor()->m_ShowPicker && s_PickerAdd)
								AddPickerTiles(Editor()->m_pBrush.get(), Editor()->m_pTilesetPicker.get(), r);
							else if(Editor()->m_ShowPicker)
								DeselectPickerTiles(Editor()->m_pBrush.get(), r);
							s_PickerDeselect = false;
							s_PickerAdd = false;
						}
						else if(Editor()->m_ShowPicker)
						{
							ivec2 From, To;
							PickerCells(r, &From, &To);
							CUIRect Cells;
							Cells.x = From.x * 32.0f;
							Cells.y = From.y * 32.0f;
							Cells.w = (To.x - From.x) * 32.0f;
							Cells.h = (To.y - From.y) * 32.0f;
							Cells.Draw(s_PickerAdd ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.5f) : ColorRGBA(1.0f, 0.0f, 0.0f, 0.5f), IGraphics::CORNER_NONE, 0.0f);
							Ui()->MapScreen();
						}
					}
					else if(!Ui()->MouseButton(0))
					{
						for(size_t k = 0; k < NumEditLayers; k++)
						{
							size_t BrushIndex = k;
							if(Editor()->m_pBrush->m_vpLayers.size() != NumEditLayers)
								BrushIndex = 0;
							std::shared_ptr<CLayer> pBrush = Editor()->m_pBrush->IsEmpty() ? nullptr : Editor()->m_pBrush->m_vpLayers[BrushIndex];
							apEditLayers[k].second->FillSelection(Editor()->m_pBrush->IsEmpty(), pBrush.get(), r);
						}
						Map()->RecordBrushDrawActions();
					}
					else
					{
						if(NumEditLayers > 0)
						{
							apEditLayers[0].second->BrushSelecting(r);
						}
						Ui()->MapScreen();
					}
				}
			}
			else
			{
				// the right click that just copied areas into the brush is still held: it does not clear it
				CDoodadTool &AreaTool = Editor()->m_DoodadTool;
				if(!Ui()->MouseButton(1))
					AreaTool.m_RightHeldAfterCopy = false;
				if(Ui()->MouseButton(1) && !AreaTool.m_RightHeldAfterCopy)
				{
					Editor()->m_pBrush->Clear();
				}

				// without a brush the mouse keeps working as usual, so a brush can be grabbed
				const bool BucketMode = Editor()->m_BucketEnabled && !Editor()->m_ShowPicker && !Editor()->m_pBrush->IsEmpty() && Map()->SelectedLayerType(0, LAYERTYPE_TILES) != nullptr;
				if(BucketMode)
				{
					if(!Input()->ModifierIsPressed() && Ui()->MouseButtonClicked(0) && Map()->m_MapViewState.m_ActiveOp == EActiveOp::NONE && !Editor()->QuadKnife()->IsActive())
					{
						const ivec2 BucketStart((int)std::floor(wx / 32.0f), (int)std::floor(wy / 32.0f));
						for(size_t k = 0; k < NumEditLayers; k++)
						{
							const size_t BrushIndex = k % Editor()->m_pBrush->m_vpLayers.size();
							if(apEditLayers[k].second->m_Type != LAYERTYPE_TILES || Editor()->m_pBrush->m_vpLayers[BrushIndex]->m_Type != LAYERTYPE_TILES)
								continue;
							std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(apEditLayers[k].second);
							std::shared_ptr<CLayerTiles> pBrushLayer = std::static_pointer_cast<CLayerTiles>(Editor()->m_pBrush->m_vpLayers[BrushIndex]);
							if((!pLayer->m_HasTele || pBrushLayer->m_HasTele) && (!pLayer->m_HasSpeedup || pBrushLayer->m_HasSpeedup) && (!pLayer->m_HasFront || pBrushLayer->m_HasFront) && (!pLayer->m_HasGame || pBrushLayer->m_HasGame) && (!pLayer->m_HasSwitch || pBrushLayer->m_HasSwitch) && (!pLayer->m_HasTune || pBrushLayer->m_HasTune))
								BucketFill(pLayer.get(), pBrushLayer.get(), Editor()->m_pBrush->Map(), BucketStart);
						}
						Map()->RecordBrushDrawActions();
					}
				}
				else if(!Input()->ModifierIsPressed() && Ui()->MouseButton(0) && Map()->m_MapViewState.m_ActiveOp == EActiveOp::NONE && !Editor()->QuadKnife()->IsActive())
				{
					Ui()->SetActiveItem(Editor()->MapView());
					s_LastCircleStart = CircleStart - ivec2(1, 0);
					s_LastDrawPos = vec2(wx, wy);
					s_LastSmartCell = ivec2(-1, -1);
					s_CopiesDrag = false;

					const bool CopiesShift = Editor()->m_BrushCopiesMode && Input()->ShiftIsPressed() && !Editor()->m_pBrush->IsEmpty() && !Editor()->m_ShowPicker && !CircleMode;
					if(CopiesShift && s_ShiftCopies && s_ShiftDelta != ivec2(0, 0))
					{
						// TexStudio: Shift+click places the copies shown, from the last object
						std::vector<std::shared_ptr<CLayer>> vpTargets, vpBrush;
						for(size_t k = 0; k < NumEditLayers; k++)
						{
							const size_t BrushIndex = Editor()->m_pBrush->m_vpLayers.size() != NumEditLayers ? 0 : k;
							vpTargets.push_back(apEditLayers[k].second);
							vpBrush.push_back(Editor()->m_pBrush->m_vpLayers[BrushIndex]->Duplicate());
						}
						Editor()->PlaceBrushCopies(vpTargets, vpBrush, s_LastStamp, s_ShiftDelta, s_ShiftCount);
						Map()->m_MapViewState.m_ActiveOp = EActiveOp::BRUSH_PAINT;
						s_CopiesDrag = true;
						s_ShiftCopies = false;
						s_PickerDeselect = false;
						s_PickerAdd = false;
					}
					else if(Editor()->m_pBrush->IsEmpty())
					{
						Map()->m_MapViewState.m_ActiveOp = EActiveOp::BRUSH_GRAB;
						s_HasLastStamp = false;
						Editor()->m_LastCopies.m_Valid = false;
					}
					else
					{
						// a new object: the copies made before can't be changed anymore
						Editor()->m_LastCopies.m_Valid = false;
						Map()->m_MapViewState.m_ActiveOp = EActiveOp::BRUSH_DRAW;
						for(size_t k = 0; k < NumEditLayers; k++)
						{
							size_t BrushIndex = k;
							if(Editor()->m_pBrush->m_vpLayers.size() != NumEditLayers)
								BrushIndex = 0;

							if(apEditLayers[k].second->m_Type == Editor()->m_pBrush->m_vpLayers[BrushIndex]->m_Type)
								apEditLayers[k].second->BrushPlace(Editor()->m_pBrush->m_vpLayers[BrushIndex].get(), vec2(wx, wy));
						}
					}

					std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
					if(NumEditLayers > 0 && apEditLayers[0].second->m_Type == LAYERTYPE_QUADS)
						pLayer = nullptr; // TexStudio: "Edit quads" with tile layers selected too: Shift+drag selects quads
					if(s_CopiesDrag || CopiesShift)
					{
					}
					else if(Input()->ShiftIsPressed() && pLayer)
					{
						Map()->m_MapViewState.m_ActiveOp = EActiveOp::BRUSH_PAINT;
						s_PickerDeselect = Editor()->m_ShowPicker;
						s_PickerAdd = false;
					}
					else if(Editor()->m_ShowPicker && pLayer && !Editor()->m_pBrush->IsEmpty() && Editor()->m_pBrush->m_vpLayers[0]->m_Type == LAYERTYPE_TILES)
					{
						Map()->m_MapViewState.m_ActiveOp = EActiveOp::BRUSH_PAINT;
						s_PickerDeselect = false;
						s_PickerAdd = true;
					}
				}

				if(CircleMode)
				{
					// show the selected blocks at the place where they will be stamped
					const bool HasBrush = !Editor()->m_pBrush->IsEmpty();
					if(HasBrush)
					{
						Editor()->m_pBrush->m_OffsetX = -CircleStart.x * 32 + pCircleGroup->m_OffsetX;
						Editor()->m_pBrush->m_OffsetY = -CircleStart.y * 32 + pCircleGroup->m_OffsetY;
						Editor()->m_pBrush->m_ParallaxX = pCircleGroup->m_ParallaxX;
						Editor()->m_pBrush->m_ParallaxY = pCircleGroup->m_ParallaxY;
						// the whole circle as it will be painted: the brush repeated in it, only on the cells of the circle;
						// layers with numbers (tele, speedup, switch, tune) get their numbers repeated the same way
						struct SSwap
						{
							CLayerTiles *m_pLayer;
							CTile *m_pTiles;
							void **m_ppExtra; // the numbers of a tele/speedup/switch/tune layer
							void *m_pExtra;
							int m_Width, m_Height;
						};
						std::vector<SSwap> vSwaps;
						std::vector<std::shared_ptr<void>> vpPatterns;
						for(const auto &pLayer : Editor()->m_pBrush->m_vpLayers)
						{
							if(pLayer->m_Type != LAYERTYPE_TILES)
								continue;
							CLayerTiles *pTiles = static_cast<CLayerTiles *>(pLayer.get());
							const int W = pTiles->m_Width, H = pTiles->m_Height;
							if(W <= 0 || H <= 0)
								continue;
							SSwap Swap = {pTiles, pTiles->m_pTiles, nullptr, nullptr, W, H};
							void *pExtraPattern = nullptr;
							if(pTiles->m_HasTele)
							{
								auto *p = static_cast<CLayerTele *>(pTiles);
								Swap.m_ppExtra = reinterpret_cast<void **>(&p->m_pTeleTile);
								pExtraPattern = CirclePattern(vpPatterns, p->m_pTeleTile, CircleStart, CircleSize, W, H);
							}
							else if(pTiles->m_HasSpeedup)
							{
								auto *p = static_cast<CLayerSpeedup *>(pTiles);
								Swap.m_ppExtra = reinterpret_cast<void **>(&p->m_pSpeedupTile);
								pExtraPattern = CirclePattern(vpPatterns, p->m_pSpeedupTile, CircleStart, CircleSize, W, H);
							}
							else if(pTiles->m_HasSwitch)
							{
								auto *p = static_cast<CLayerSwitch *>(pTiles);
								Swap.m_ppExtra = reinterpret_cast<void **>(&p->m_pSwitchTile);
								pExtraPattern = CirclePattern(vpPatterns, p->m_pSwitchTile, CircleStart, CircleSize, W, H);
							}
							else if(pTiles->m_HasTune)
							{
								auto *p = static_cast<CLayerTune *>(pTiles);
								Swap.m_ppExtra = reinterpret_cast<void **>(&p->m_pTuneTile);
								pExtraPattern = CirclePattern(vpPatterns, p->m_pTuneTile, CircleStart, CircleSize, W, H);
							}
							if(Swap.m_ppExtra)
							{
								Swap.m_pExtra = *Swap.m_ppExtra;
								*Swap.m_ppExtra = pExtraPattern;
							}
							pTiles->m_pTiles = CirclePattern(vpPatterns, pTiles->m_pTiles, CircleStart, CircleSize, W, H);
							pTiles->m_Width = CircleSize;
							pTiles->m_Height = CircleSize;
							vSwaps.push_back(Swap);
						}
						Editor()->m_pBrush->Render(Map());
						for(const SSwap &Swap : vSwaps)
						{
							Swap.m_pLayer->m_pTiles = Swap.m_pTiles;
							if(Swap.m_ppExtra)
								*Swap.m_ppExtra = Swap.m_pExtra;
							Swap.m_pLayer->m_Width = Swap.m_Width;
							Swap.m_pLayer->m_Height = Swap.m_Height;
						}
					}
					RenderCirclePreview(Graphics(), pCircleGroup.get(), CircleStart, CircleSize, HasBrush ? 0.15f : 0.4f);
					Ui()->MapScreen();
				}
				else if(!Editor()->m_pBrush->IsEmpty())
				{
					// TexStudio: with "×N" on, after placing the brush hold Shift and move the mouse: the copies from the last
					// object show with the gap, a click places them; the mouse wheel changes how many
					const bool ShiftCopiesOn = Editor()->m_BrushCopiesMode && s_HasLastStamp && !Editor()->m_ShowPicker && Input()->ShiftIsPressed() && !Ui()->MouseButton(0) && !Ui()->MouseButton(1) &&
								   !Ui()->CheckActiveItem(Editor()->MapView()) && CLineInput::GetActiveInput() == nullptr;
					if(ShiftCopiesOn)
					{
						// the copies go any way the mouse goes; with the X|Y button on, along the X or Y axis (the one
						// the mouse is further along)
						ivec2 Delta = MouseCell - s_LastStamp;
						if(Editor()->m_AxisLockOn)
						{
							if(std::abs(Delta.x) >= std::abs(Delta.y))
								Delta.y = 0;
							else
								Delta.x = 0;
						}
						s_ShiftCopies = true;
						s_ShiftDelta = Delta;
						if(Input()->KeyPress(KEY_MOUSE_WHEEL_UP))
							s_ShiftCount = std::min(100, s_ShiftCount + 1);
						if(Input()->KeyPress(KEY_MOUSE_WHEEL_DOWN))
							s_ShiftCount = std::max(1, s_ShiftCount - 1);
					}
					else if(!Ui()->MouseButton(0))
						s_ShiftCopies = false; // Shift let go without a click: nothing is placed

					Editor()->m_pBrush->m_OffsetX = -(int)wx;
					Editor()->m_pBrush->m_OffsetY = -(int)wy;
					for(const auto &pLayer : Editor()->m_pBrush->m_vpLayers)
					{
						if(pLayer->m_Type == LAYERTYPE_TILES)
						{
							Editor()->m_pBrush->m_OffsetX = -(int)(wx / 32.0f) * 32;
							Editor()->m_pBrush->m_OffsetY = -(int)(wy / 32.0f) * 32;
							break;
						}
					}

					std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
					if(ShiftCopiesOn && pGroup)
					{
						// the copy already placed, then the waiting copies with the gap
						Editor()->m_pBrush->m_ParallaxX = pGroup->m_ParallaxX;
						Editor()->m_pBrush->m_ParallaxY = pGroup->m_ParallaxY;
						const int Count = s_ShiftDelta == ivec2(0, 0) ? 0 : s_ShiftCount;
						for(int c = 0; c <= Count; c++)
						{
							const ivec2 Cell = s_LastStamp + s_ShiftDelta * c;
							Editor()->m_pBrush->m_OffsetX = -Cell.x * 32 + pGroup->m_OffsetX;
							Editor()->m_pBrush->m_OffsetY = -Cell.y * 32 + pGroup->m_OffsetY;
							if(c > 0)
								Editor()->m_pBrush->Render(Map());
							CUIRect BorderRect;
							BorderRect.x = 0.0f;
							BorderRect.y = 0.0f;
							Editor()->m_pBrush->GetSize(&BorderRect.w, &BorderRect.h);
							BorderRect.DrawOutline(c == 0 ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.5f) : ColorRGBA(1.0f, 0.8f, 0.2f, 1.0f));
						}
						int W, H;
						Editor()->BrushCopySize(&W, &H);
						const int GapX = s_ShiftDelta.x == 0 ? 0 : std::abs(s_ShiftDelta.x) - W;
						const int GapY = s_ShiftDelta.y == 0 ? 0 : std::abs(s_ShiftDelta.y) - H;
						str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Copies: %d (mouse wheel changes it), gap %d × %d blocks. Click to place them, let go of Shift to cancel. Right click on ×N changes them after.", Count, GapX, GapY);
					}
					else if(!Editor()->m_ShowPicker && pGroup)
					{
						Editor()->m_pBrush->m_OffsetX += pGroup->m_OffsetX;
						Editor()->m_pBrush->m_OffsetY += pGroup->m_OffsetY;
						Editor()->m_pBrush->m_ParallaxX = pGroup->m_ParallaxX;
						Editor()->m_pBrush->m_ParallaxY = pGroup->m_ParallaxY;
						Editor()->m_pBrush->Render(Map());

						CUIRect BorderRect;
						BorderRect.x = 0.0f;
						BorderRect.y = 0.0f;
						Editor()->m_pBrush->GetSize(&BorderRect.w, &BorderRect.h);
						BorderRect.DrawOutline(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
					}
				}
			}
		}

		// quad & sound editing
		{
			if(!Editor()->m_ShowPicker && Editor()->m_pBrush->IsEmpty() && !SelectingArea)
			{
				// fetch layers
				std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
				if(pGroup)
					pGroup->MapScreen();

				for(size_t k = 0; k < NumEditLayers; k++)
				{
					auto &[LayerIndex, pEditLayer] = apEditLayers[k];

					if(pEditLayer->m_Type == LAYERTYPE_QUADS)
					{
						std::shared_ptr<CLayerQuads> pLayer = std::static_pointer_cast<CLayerQuads>(pEditLayer);

						if(Editor()->m_ActiveEnvelopePreview == CEditor::EEnvelopePreview::NONE)
							Editor()->m_ActiveEnvelopePreview = CEditor::EEnvelopePreview::ALL;

						if(Editor()->QuadKnife()->IsActive())
						{
							Editor()->QuadKnife()->DoSlice();
						}
						else
						{
							Editor()->UpdateHotQuadPoint(pLayer.get());

							Graphics()->TextureClear();
							Graphics()->QuadsBegin();
							for(size_t i = 0; i < pLayer->m_vQuads.size(); i++)
							{
								for(int v = 0; v < 4; v++)
									Editor()->DoQuadPoint(LayerIndex, pLayer, &pLayer->m_vQuads[i], i, v);

								Editor()->DoQuad(LayerIndex, pLayer, &pLayer->m_vQuads[i], i);
							}
							Graphics()->QuadsEnd();
						}
					}
					else if(pEditLayer->m_Type == LAYERTYPE_SOUNDS)
					{
						std::shared_ptr<CLayerSounds> pLayer = std::static_pointer_cast<CLayerSounds>(pEditLayer);

						Editor()->UpdateHotSoundSource(pLayer.get());

						Graphics()->TextureClear();
						Graphics()->QuadsBegin();
						for(size_t i = 0; i < pLayer->m_vSources.size(); i++)
						{
							Editor()->DoSoundSource(LayerIndex, &pLayer->m_vSources[i], i);
						}
						Graphics()->QuadsEnd();
					}
				}

				Ui()->MapScreen();
			}
		}

		// menu proof selection
		if(ProofMode()->IsModeMenu() && !Editor()->m_ShowPicker)
		{
			ProofMode()->InitMenuBackgroundPositions();
			const std::vector<vec2> &MenuBackgroundPositions = ProofMode()->MenuBackgroundPositions();
			for(int i = 0; i < (int)MenuBackgroundPositions.size(); i++)
			{
				vec2 Pos = MenuBackgroundPositions[i];
				const void *pId = &MenuBackgroundPositions[i];
				Pos += GetWorldOffset() - MenuBackgroundPositions[ProofMode()->CurrentMenuProofIndex()];
				Pos.y -= 3.0f;

				if(distance(Pos, MouseWorldNoParaPos()) <= 20.0f)
				{
					Ui()->SetHotItem(pId);

					if(i != ProofMode()->CurrentMenuProofIndex() && Ui()->CheckActiveItem(pId))
					{
						if(!Ui()->MouseButton(0))
						{
							ProofMode()->SetCurrentMenuProofIndex(i);
							SetWorldOffset(MenuBackgroundPositions[i]);
							Ui()->SetActiveItem(nullptr);
						}
					}
					else if(Ui()->HotItem() == pId)
					{
						char aTooltipPrefix[32] = "Switch proof position to";
						if(i == ProofMode()->CurrentMenuProofIndex())
							str_copy(aTooltipPrefix, "Current proof position at");

						char aNumBuf[8];
						if(i < (TILE_TIME_CHECKPOINT_LAST - TILE_TIME_CHECKPOINT_FIRST))
							str_format(aNumBuf, sizeof(aNumBuf), "#%d", i + 1);
						else
							aNumBuf[0] = '\0';

						char aTooltipPositions[128];
						str_format(aTooltipPositions, sizeof(aTooltipPositions), "%s %s", ProofMode()->MenuBackgroundPositionName(i), aNumBuf);

						for(int k : ProofMode()->MenuBackgroundCollisions(i))
						{
							if(k == ProofMode()->CurrentMenuProofIndex())
								str_copy(aTooltipPrefix, "Current proof position at");

							Pos = MenuBackgroundPositions[k];
							Pos += GetWorldOffset() - MenuBackgroundPositions[ProofMode()->CurrentMenuProofIndex()];
							Pos.y -= 3.0f;

							if(distance(Pos, MouseWorldNoParaPos()) > 20.0f)
								continue;

							if(i < (TILE_TIME_CHECKPOINT_LAST - TILE_TIME_CHECKPOINT_FIRST))
								str_format(aNumBuf, sizeof(aNumBuf), "#%d", k + 1);
							else
								aNumBuf[0] = '\0';

							char aTooltipPositionsCopy[128];
							str_copy(aTooltipPositionsCopy, aTooltipPositions);
							str_format(aTooltipPositions, sizeof(aTooltipPositions), "%s, %s %s", aTooltipPositionsCopy, ProofMode()->MenuBackgroundPositionName(k), aNumBuf);
						}
						str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "%s %s.", aTooltipPrefix, aTooltipPositions);

						if(Ui()->MouseButton(0))
							Ui()->SetActiveItem(pId);
					}
					break;
				}
			}
		}

		if(!Input()->ModifierIsPressed() && Editor()->m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr)
		{
			float PanSpeed = Input()->ShiftIsPressed() ? 200.0f : 64.0f;
			if(Input()->KeyPress(KEY_A))
				PanWorld({-PanSpeed * MouseWorldScale(), 0});
			else if(Input()->KeyPress(KEY_D))
				PanWorld({PanSpeed * MouseWorldScale(), 0});
			if(Input()->KeyPress(KEY_W))
				PanWorld({0, -PanSpeed * MouseWorldScale()});
			else if(Input()->KeyPress(KEY_S))
				PanWorld({0, PanSpeed * MouseWorldScale()});
		}
	}

	if(Ui()->CheckActiveItem(Editor()->MapView()) && Editor()->m_pContainerPanned == nullptr)
	{
		// release mouse
		if(!Ui()->MouseButton(0))
		{
			if(Map()->m_MapViewState.m_ActiveOp == EActiveOp::BRUSH_DRAW)
			{
				Map()->RecordBrushDrawActions();
			}

			Map()->m_MapViewState.m_ActiveOp = EActiveOp::NONE;
			Ui()->SetActiveItem(nullptr);
		}
	}

	if(!Editor()->m_ShowPicker && Map()->SelectedGroup() && Map()->SelectedGroup()->m_UseClipping)
	{
		std::shared_ptr<CLayerGroup> pGameGroup = Map()->m_pGameGroup;
		pGameGroup->MapScreen();

		CUIRect ClipRect;
		ClipRect.x = Map()->SelectedGroup()->m_ClipX;
		ClipRect.y = Map()->SelectedGroup()->m_ClipY;
		ClipRect.w = Map()->SelectedGroup()->m_ClipW;
		ClipRect.h = Map()->SelectedGroup()->m_ClipH;
		ClipRect.DrawOutline(ColorRGBA(1.0f, 0.0f, 0.0f, 1.0f));
	}

	if(!Editor()->m_ShowPicker)
		ProofMode()->RenderScreenSizes();

	if(!Editor()->m_ShowPicker && Editor()->m_ShowEnvelopePreview && Editor()->m_ActiveEnvelopePreview != CEditor::EEnvelopePreview::NONE)
	{
		const std::shared_ptr<CLayer> pSelectedLayer = Map()->SelectedLayer(0);
		if(pSelectedLayer != nullptr && pSelectedLayer->m_Type == LAYERTYPE_QUADS)
		{
			Editor()->DoQuadEnvelopes(static_cast<const CLayerQuads *>(pSelectedLayer.get()));
		}
		Editor()->m_ActiveEnvelopePreview = CEditor::EEnvelopePreview::NONE;
	}

	Ui()->MapScreen();
}

void CMapView::UpdateMouseWorld()
{
	const vec2 UpdatedMousePos = Ui()->UpdatedMousePos();
	const vec2 UpdatedMouseDelta = Ui()->UpdatedMouseDelta();

	// fix correct world x and y
	const std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
	if(pGroup)
	{
		CScreenRect GroupRect = pGroup->Mapping();

		float WorldWidth = GroupRect.Width();
		float WorldHeight = GroupRect.Height();

		Map()->m_MapViewState.m_MouseWorldScale = WorldWidth / Graphics()->WindowWidth();

		Map()->m_MapViewState.m_MouseWorldPos.x = GroupRect.m_TopLeft.x + WorldWidth * (UpdatedMousePos.x / Graphics()->WindowWidth());
		Map()->m_MapViewState.m_MouseWorldPos.y = GroupRect.m_TopLeft.y + WorldHeight * (UpdatedMousePos.y / Graphics()->WindowHeight());
		Map()->m_MapViewState.m_MouseDeltaWorld.x = UpdatedMouseDelta.x * (WorldWidth / Graphics()->WindowWidth());
		Map()->m_MapViewState.m_MouseDeltaWorld.y = UpdatedMouseDelta.y * (WorldHeight / Graphics()->WindowHeight());
	}
	else
	{
		Map()->m_MapViewState.m_MouseWorldPos = vec2(-1.0f, -1.0f);
		Map()->m_MapViewState.m_MouseDeltaWorld = vec2(0.0f, 0.0f);
	}

	Map()->m_MapViewState.m_MouseWorldNoParaPos = vec2(-1.0f, -1.0f);
	for(const std::shared_ptr<CLayerGroup> &pGameGroup : Map()->m_vpGroups)
	{
		if(!pGameGroup->m_GameGroup)
			continue;

		CScreenRect GroupRect = pGameGroup->Mapping();

		float WorldWidth = GroupRect.Width();
		float WorldHeight = GroupRect.Height();

		Map()->m_MapViewState.m_MouseWorldNoParaPos.x = GroupRect.m_TopLeft.x + WorldWidth * (UpdatedMousePos.x / Graphics()->WindowWidth());
		Map()->m_MapViewState.m_MouseWorldNoParaPos.y = GroupRect.m_TopLeft.y + WorldHeight * (UpdatedMousePos.y / Graphics()->WindowHeight());
	}
}

void CMapView::ResetMouseDeltaWorld()
{
	Map()->m_MapViewState.m_MouseDeltaWorld = vec2(0.0f, 0.0f);
}

float CMapView::MouseWorldScale() const
{
	return Map()->m_MapViewState.m_MouseWorldScale;
}

vec2 CMapView::MouseDeltaWorld() const
{
	return Map()->m_MapViewState.m_MouseDeltaWorld;
}

vec2 CMapView::MouseWorldPos() const
{
	return Map()->m_MapViewState.m_MouseWorldPos;
}

vec2 CMapView::MouseWorldNoParaPos() const
{
	return Map()->m_MapViewState.m_MouseWorldNoParaPos;
}

void CMapView::ResetZoom()
{
	Zoom()->SetValue(100.0f);
	// TexStudio: the camera (and the proof borders) in the middle of the map area, not of the whole window, which
	// is higher when toolbars are above the map
	const CUIRect *pScreen = Ui()->Screen();
	if(m_LastViewport.w <= 0.0f || m_LastViewport.h <= 0.0f || pScreen->w <= 0.0f || pScreen->h <= 0.0f)
	{
		SetEditorOffset({0, 0});
		return;
	}
	const CScreenRect ScreenRect = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
	const vec2 Scale(ScreenRect.Width() / pScreen->w, ScreenRect.Height() / pScreen->h);
	const vec2 ScreenCenter(pScreen->w / 2.0f, pScreen->h / 2.0f);
	const vec2 ViewCenter(m_LastViewport.x + m_LastViewport.w / 2.0f, m_LastViewport.y + m_LastViewport.h / 2.0f);
	SetEditorOffset((ScreenCenter - ViewCenter) * Scale);
}

// the editor offset that puts the world offset in the middle of the map area (below the toolbars), like ResetZoom
vec2 CMapView::ViewCenterCorrection()
{
	const CUIRect *pScreen = Ui()->Screen();
	if(m_LastViewport.w <= 0.0f || m_LastViewport.h <= 0.0f || pScreen->w <= 0.0f || pScreen->h <= 0.0f)
		return vec2(0.0f, 0.0f);
	const CScreenRect ScreenRect = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
	const vec2 Scale(ScreenRect.Width() / pScreen->w, ScreenRect.Height() / pScreen->h);
	const vec2 ScreenCenter(pScreen->w / 2.0f, pScreen->h / 2.0f);
	const vec2 ViewCenter(m_LastViewport.x + m_LastViewport.w / 2.0f, m_LastViewport.y + m_LastViewport.h / 2.0f);
	return (ScreenCenter - ViewCenter) * Scale;
}

vec2 CMapView::ViewMiddle()
{
	return GetWorldOffset() + GetEditorOffset() - ViewCenterCorrection();
}

void CMapView::SetViewMiddle(vec2 Middle, float ZoomPercent)
{
	Zoom()->SetValueInstant(ZoomPercent);
	Map()->m_MapViewState.m_WorldZoom = Zoom()->GetValue() / 100.0f;
	if(m_LastViewport.w <= 0.0f || m_LastViewport.h <= 0.0f)
	{
		// the map area wasn't drawn yet: set it when its size is known
		SetEditorOffset(vec2(0.0f, 0.0f));
		SetWorldOffset(Middle);
		m_HasPendingMiddle = true;
		m_PendingMiddle = Middle;
		return;
	}
	SetEditorOffset(ViewCenterCorrection());
	SetWorldOffset(Middle);
}

float CMapView::ScaleLength(float Value) const
{
	return GetWorldZoom() * Value;
}

void CMapView::ZoomMouseTarget(float ZoomFactor)
{
	// zoom to the current mouse position
	// get absolute mouse position

	CScreenRect ScreenRect = Graphics()->MapScreenToWorld(
		GetWorldOffset().x, GetWorldOffset().y,
		100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), GetWorldZoom());

	float WorldWidth = ScreenRect.Width();
	float WorldHeight = ScreenRect.Height();

	float MouseWorldX = ScreenRect.m_TopLeft.x + WorldWidth * (Ui()->MouseX() / Ui()->Screen()->w);
	float MouseWorldY = ScreenRect.m_TopLeft.y + WorldHeight * (Ui()->MouseY() / Ui()->Screen()->h);

	// adjust camera
	OffsetWorld((vec2(MouseWorldX, MouseWorldY) - GetWorldOffset()) * (1.0f - ZoomFactor));
}

void CMapView::UpdateZoom()
{
	UpdateSmoothCamera();
	float OldLevel = Zoom()->GetValue();
	bool UpdatedZoom = Zoom()->UpdateValue();
	if(Editor()->m_MapShotStep != 0) // the map screenshot may zoom in further for big pictures
		Zoom()->SetValueRange(0.01f, std::numeric_limits<float>::max());
	else
		Zoom()->SetValueRange(10.0f, g_Config.m_EdLimitMaxZoomLevel ? 20000.0f : std::numeric_limits<float>::max());
	float NewLevel = Zoom()->GetValue();
	if(UpdatedZoom && g_Config.m_EdZoomTarget)
		ZoomMouseTarget(NewLevel / OldLevel);
	Map()->m_MapViewState.m_WorldZoom = NewLevel / 100.0f;
}

CSmoothValue *CMapView::Zoom()
{
	return &Map()->m_MapViewState.m_Zoom;
}

const CSmoothValue *CMapView::Zoom() const
{
	return &Map()->m_MapViewState.m_Zoom;
}

CProofMode *CMapView::ProofMode()
{
	return &m_ProofMode;
}

const CProofMode *CMapView::ProofMode() const
{
	return &m_ProofMode;
}

CMapGrid *CMapView::MapGrid()
{
	return &m_MapGrid;
}

const CMapGrid *CMapView::MapGrid() const
{
	return &m_MapGrid;
}

void CMapView::OffsetWorld(vec2 Offset)
{
	Map()->m_MapViewState.m_WorldOffset += Offset;
	Map()->m_MapViewState.m_WorldOffsetTarget += Offset;
}

void CMapView::PanWorld(vec2 Offset)
{
	// TexStudio: with smooth camera on, panning moves a target and the camera glides to it
	if(g_Config.m_EdSmoothCamera)
		Map()->m_MapViewState.m_WorldOffsetTarget += Offset;
	else
		OffsetWorld(Offset);
}

void CMapView::UpdateSmoothCamera()
{
	CState &State = Map()->m_MapViewState;
	if(!g_Config.m_EdSmoothCamera)
	{
		State.m_WorldOffsetTarget = State.m_WorldOffset;
		return;
	}
	const vec2 Diff = State.m_WorldOffsetTarget - State.m_WorldOffset;
	if(length(Diff) < 0.01f)
	{
		State.m_WorldOffset = State.m_WorldOffsetTarget;
		return;
	}
	const float Amount = 1.0f - std::exp(-Client()->RenderFrameTime() * 100.0f / std::max(1, g_Config.m_EdSmoothCameraAmount));
	State.m_WorldOffset += Diff * Amount;
}

void CMapView::OffsetEditor(vec2 Offset)
{
	Map()->m_MapViewState.m_EditorOffset += Offset;
}

void CMapView::SetWorldOffset(vec2 WorldOffset)
{
	Map()->m_MapViewState.m_WorldOffset = WorldOffset;
	Map()->m_MapViewState.m_WorldOffsetTarget = WorldOffset;
}

void CMapView::SetEditorOffset(vec2 EditorOffset)
{
	Map()->m_MapViewState.m_EditorOffset = EditorOffset;
}

vec2 CMapView::GetWorldOffset() const
{
	return Map()->m_MapViewState.m_WorldOffset;
}

vec2 CMapView::GetEditorOffset() const
{
	return Map()->m_MapViewState.m_EditorOffset;
}

float CMapView::GetWorldZoom() const
{
	return Map()->m_MapViewState.m_WorldZoom;
}
