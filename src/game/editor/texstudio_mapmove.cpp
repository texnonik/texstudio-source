/* TexStudio: move the whole map (game layers, design tiles, quads, sounds of every group) by whole tiles, or fit it:
   the first block goes to 1,1 and the game layers end one tile after the last block (one empty tile all around, so
   no edge tiles repeat outside the map). Nothing is deleted: moving right/down makes the map bigger. */
#include "editor.h"

#include "mapitems/layer_speedup.h"
#include "mapitems/layer_switch.h"
#include "mapitems/layer_tele.h"
#include "mapitems/layer_tune.h"

#include <base/str.h>

#include <engine/shared/config.h>

#include <algorithm>
#include <cmath>
#include <vector>

static void *MoveLayerExtra(CLayerTiles *pLayer, size_t *pCellSize)
{
	if(CLayerTele *pTele = dynamic_cast<CLayerTele *>(pLayer))
	{
		*pCellSize = sizeof(CTeleTile);
		return pTele->m_pTeleTile;
	}
	if(CLayerSpeedup *pSpeedup = dynamic_cast<CLayerSpeedup *>(pLayer))
	{
		*pCellSize = sizeof(CSpeedupTile);
		return pSpeedup->m_pSpeedupTile;
	}
	if(CLayerSwitch *pSwitch = dynamic_cast<CLayerSwitch *>(pLayer))
	{
		*pCellSize = sizeof(CSwitchTile);
		return pSwitch->m_pSwitchTile;
	}
	if(CLayerTune *pTune = dynamic_cast<CLayerTune *>(pLayer))
	{
		*pCellSize = sizeof(CTuneTile);
		return pTune->m_pTuneTile;
	}
	*pCellSize = 0;
	return nullptr;
}

// used cells (tile index not 0) of these layers: x0 y0 x1 y1, false when all are empty
static bool UsedBox(const std::vector<CLayerTiles *> &vpLayers, int &X0, int &Y0, int &X1, int &Y1)
{
	X0 = Y0 = 1 << 30;
	X1 = Y1 = -1;
	for(const CLayerTiles *pLayer : vpLayers)
		for(int y = 0; y < pLayer->m_Height; y++)
			for(int x = 0; x < pLayer->m_Width; x++)
				if(pLayer->m_pTiles[y * pLayer->m_Width + x].m_Index != 0)
				{
					X0 = std::min(X0, x);
					X1 = std::max(X1, x);
					Y0 = std::min(Y0, y);
					Y1 = std::max(Y1, y);
				}
	return X1 >= 0;
}

// the layers get the size NewW x NewH and their cells move by (DX, DY); cells moved outside are lost (callers avoid it)
static void ShiftLayers(const std::vector<CLayerTiles *> &vpLayers, int DX, int DY, int NewW, int NewH)
{
	struct SCopy
	{
		int m_W, m_H;
		size_t m_ExtraSize;
		std::vector<CTile> m_vTiles;
		std::vector<uint8_t> m_vExtra;
	};
	// copies first: resizing the game layer also resizes the tele, speedup, front, switch and tune layers
	std::vector<SCopy> vCopies;
	for(CLayerTiles *pLayer : vpLayers)
	{
		SCopy Copy;
		Copy.m_W = pLayer->m_Width;
		Copy.m_H = pLayer->m_Height;
		Copy.m_vTiles.assign(pLayer->m_pTiles, pLayer->m_pTiles + (size_t)Copy.m_W * Copy.m_H);
		const uint8_t *pExtra = static_cast<const uint8_t *>(MoveLayerExtra(pLayer, &Copy.m_ExtraSize));
		if(pExtra)
			Copy.m_vExtra.assign(pExtra, pExtra + (size_t)Copy.m_W * Copy.m_H * Copy.m_ExtraSize);
		vCopies.push_back(std::move(Copy));
	}
	for(CLayerTiles *pLayer : vpLayers)
		if(pLayer->m_Width != NewW || pLayer->m_Height != NewH)
			pLayer->Resize(NewW, NewH);
	for(size_t i = 0; i < vpLayers.size(); i++)
	{
		CLayerTiles *pLayer = vpLayers[i];
		const SCopy &Copy = vCopies[i];
		size_t ExtraSize;
		uint8_t *pExtra = static_cast<uint8_t *>(MoveLayerExtra(pLayer, &ExtraSize));
		mem_zero(pLayer->m_pTiles, (size_t)NewW * NewH * sizeof(CTile));
		if(pExtra)
			mem_zero(pExtra, (size_t)NewW * NewH * ExtraSize);
		for(int y = 0; y < Copy.m_H; y++)
			for(int x = 0; x < Copy.m_W; x++)
			{
				const int nx = x + DX, ny = y + DY;
				if(nx < 0 || ny < 0 || nx >= NewW || ny >= NewH)
					continue;
				const size_t From = (size_t)y * Copy.m_W + x, To = (size_t)ny * NewW + nx;
				pLayer->m_pTiles[To] = Copy.m_vTiles[From];
				if(pExtra && ExtraSize == Copy.m_ExtraSize)
					mem_copy(pExtra + To * ExtraSize, Copy.m_vExtra.data() + From * ExtraSize, ExtraSize);
			}
		pLayer->FlagModified(0, 0, NewW, NewH);
	}
}

// Fit = true: first block to 1,1, game layers end 1 tile after the last block, the other groups' tile layers are cut to
// their blocks. Fit = false: everything moves by (DX, DY) tiles, the map grows to the right/down so nothing is lost.
bool CEditor::MoveWholeMap(bool Fit, int DX, int DY, char *pMsg, int MsgSize)
{
	CEditorMap *pMap = Map();
	if(!pMap->m_pGameLayer || !pMap->m_pGameGroup)
	{
		str_copy(pMsg, "This map has no game layer.", MsgSize);
		return false;
	}
	std::vector<CLayerTiles *> vpGameLayers;
	for(const auto &pLayer : pMap->m_pGameGroup->m_vpLayers)
		if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get()))
			vpGameLayers.push_back(pTiles);
	const int OldW = pMap->m_pGameLayer->m_Width, OldH = pMap->m_pGameLayer->m_Height;
	int X0, Y0, X1, Y1;
	const bool Used = UsedBox(vpGameLayers, X0, Y0, X1, Y1);
	int NewW, NewH;
	if(Fit)
	{
		if(!Used)
		{
			str_copy(pMsg, "The game group has no blocks.", MsgSize);
			return false;
		}
		DX = 1 - X0;
		DY = 1 - Y0;
		NewW = X1 - X0 + 3;
		NewH = Y1 - Y0 + 3;
	}
	else
	{
		if(DX == 0 && DY == 0)
		{
			str_copy(pMsg, "Nothing to move (0, 0).", MsgSize);
			return false;
		}
		if(Used && (X0 + DX < 0 || Y0 + DY < 0))
		{
			str_format(pMsg, MsgSize, "Blocks would go past the left/top edge (first block at %d,%d). Move less or use Fit.", X0, Y0);
			return false;
		}
		NewW = std::max(OldW + std::max(DX, 0), Used ? X1 + DX + 1 : 1);
		NewH = std::max(OldH + std::max(DY, 0), Used ? Y1 + DY + 1 : 1);
	}
	if(DX == 0 && DY == 0 && NewW == OldW && NewH == OldH)
	{
		str_copy(pMsg, "The map is already fitted.", MsgSize);
		return false;
	}

	SaveHistoryBefore(pMap);
	ShiftLayers(vpGameLayers, DX, DY, NewW, NewH);
	int NumGroups = 0, NumCut = 0;
	for(const auto &pGroup : pMap->m_vpGroups)
	{
		if(pGroup == pMap->m_pGameGroup)
		{
			// quads and sounds of the game group move with its tiles
			for(const auto &pLayer : pGroup->m_vpLayers)
			{
				if(CLayerQuads *pQuads = dynamic_cast<CLayerQuads *>(pLayer.get()))
					for(CQuad &Quad : pQuads->m_vQuads)
						for(CPoint &Point : Quad.m_aPoints)
						{
							Point.x += i2fx(DX * 32);
							Point.y += i2fx(DY * 32);
						}
				if(CLayerSounds *pSounds = dynamic_cast<CLayerSounds *>(pLayer.get()))
					for(CSoundSource &Source : pSounds->m_vSources)
					{
						Source.m_Position.x += i2fx(DX * 32);
						Source.m_Position.y += i2fx(DY * 32);
					}
			}
		}
		else
		{
			// a group shows its content at (position - offset) + camera * (100 - parallax) / 100: moving the
			// content by D in the world needs offset - D * parallax / 100 (same look from the same place)
			pGroup->m_OffsetX -= (int)std::round(DX * 32 * pGroup->m_ParallaxX / 100.0f);
			pGroup->m_OffsetY -= (int)std::round(DY * 32 * pGroup->m_ParallaxY / 100.0f);
			if(Fit && pGroup->m_ParallaxX == 100 && pGroup->m_ParallaxY == 100)
			{
				// its tile layers keep only the part with blocks
				std::vector<CLayerTiles *> vpTiles;
				for(const auto &pLayer : pGroup->m_vpLayers)
					if(CLayerTiles *pTiles = dynamic_cast<CLayerTiles *>(pLayer.get()))
						vpTiles.push_back(pTiles);
				int A0, B0, A1, B1;
				if(!vpTiles.empty() && UsedBox(vpTiles, A0, B0, A1, B1))
				{
					ShiftLayers(vpTiles, -A0, -B0, A1 - A0 + 1, B1 - B0 + 1);
					pGroup->m_OffsetX -= A0 * 32;
					pGroup->m_OffsetY -= B0 * 32;
					// the group's quads and sounds keep their world place against the new offset
					for(const auto &pLayer : pGroup->m_vpLayers)
					{
						if(CLayerQuads *pQuads = dynamic_cast<CLayerQuads *>(pLayer.get()))
							for(CQuad &Quad : pQuads->m_vQuads)
								for(CPoint &Point : Quad.m_aPoints)
								{
									Point.x -= i2fx(A0 * 32);
									Point.y -= i2fx(B0 * 32);
								}
						if(CLayerSounds *pSounds = dynamic_cast<CLayerSounds *>(pLayer.get()))
							for(CSoundSource &Source : pSounds->m_vSources)
							{
								Source.m_Position.x -= i2fx(A0 * 32);
								Source.m_Position.y -= i2fx(B0 * 32);
							}
					}
					NumCut++;
				}
			}
			NumGroups++;
		}
		if(pGroup->m_UseClipping)
		{
			pGroup->m_ClipX += DX * 32;
			pGroup->m_ClipY += DY * 32;
		}
	}
	pMap->m_EditorHistory.Clear(); // Ctrl+Z loads the map as it was before (saved just now)
	pMap->OnModify();
	// the camera stays on the same blocks
	MapView()->OffsetWorld(vec2(DX * 32.0f, DY * 32.0f));
	if(Fit)
		str_format(pMsg, MsgSize, "Fitted: moved by %d,%d, game layers %dx%d -> %dx%d, %d groups' tile layers cut to their blocks. Ctrl+Z undoes it.", DX, DY, OldW, OldH, NewW, NewH, NumCut);
	else
		str_format(pMsg, MsgSize, "Moved by %d,%d: game layers %dx%d -> %dx%d, %d other groups moved. Ctrl+Z undoes it.", DX, DY, OldW, OldH, NewW, NewH, NumGroups);
	return true;
}

CUi::EPopupMenuFunctionResult CEditor::PopupMoveMap(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	static int s_DX = 0, s_DY = 0;
	static char s_aMsg[256] = "";
	CUIRect Row, Label, Minus, Plus;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Move / fit the whole map", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_FitButton = 0;
	if(pEditor->DoButton_Editor(&s_FitButton, "Fit: first block at 1,1, 1 empty tile around", 0, &Row, BUTTONFLAG_LEFT, "Moves everything (game layers, design tiles, quads, sounds of all groups) up-left so the first block is at 1,1, and the game layers end 1 tile after the last block right/down: one empty tile all around, so no edge tiles repeat outside the map. Other groups' tile layers are cut to their blocks. Ctrl+Z undoes it."))
		pEditor->MoveWholeMap(true, 0, 0, s_aMsg, sizeof(s_aMsg));
	View.HSplitTop(6.0f, nullptr, &View);
	static int s_aButtons[4] = {0};
	const auto &&ValueRow = [&](int Index, const char *pName, int &Value) {
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		Row.VSplitRight(20.0f, &Row, &Plus);
		Row.VSplitRight(2.0f, &Row, nullptr);
		Row.VSplitRight(20.0f, &Label, &Minus);
		char aText[64];
		str_format(aText, sizeof(aText), "%s: %d", pName, Value);
		pEditor->Ui()->DoLabel(&Label, aText, 10.0f, TEXTALIGN_ML);
		const int Step = pEditor->Input()->ShiftIsPressed() ? 10 : 1;
		if(pEditor->DoButton_Editor(&s_aButtons[Index * 2], "-", 0, &Minus, BUTTONFLAG_LEFT, "Less (Shift: by 10)."))
			Value -= Step;
		if(pEditor->DoButton_Editor(&s_aButtons[Index * 2 + 1], "+", 0, &Plus, BUTTONFLAG_LEFT, "More (Shift: by 10)."))
			Value += Step;
	};
	ValueRow(0, "Move right (- = left)", s_DX);
	ValueRow(1, "Move down (- = up)", s_DY);
	View.HSplitTop(2.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_MoveButton = 0;
	if(pEditor->DoButton_Editor(&s_MoveButton, "Move everything", 0, &Row, BUTTONFLAG_LEFT, "Moves all groups (game layers, tiles, quads, sounds) by these tiles. Moving right/down makes the map bigger so nothing is deleted; moving left/up is refused when blocks would go past the edge. Ctrl+Z undoes it."))
		pEditor->MoveWholeMap(false, s_DX, s_DY, s_aMsg, sizeof(s_aMsg));
	View.HSplitTop(4.0f, nullptr, &View);
	SLabelProperties Props;
	Props.m_MaxWidth = View.w;
	pEditor->Ui()->DoLabel(&View, s_aMsg[0] ? s_aMsg : "Everything keeps its place relative to each other; only the map coordinates change.", 9.0f, TEXTALIGN_TL, Props);
	return CUi::POPUP_KEEP_OPEN;
}
