// TexStudio: "Teles to checkpoints" (tele layer menu). Every tele-to that red tele-froms lead to becomes a checkpoint
// tele: the tele-to moves 2 blocks left as CTT (checkpoint tele-to), a checkpoint line goes from its old place up
// (7 blocks, stops at a wall), its red tele-froms become red cfrm. They are numbered 1, 2, 3: first the numbers typed
// in "First", then the others in their old order.

#include "editor.h"
#include "editor_actions.h"

#include "mapitems/layer_tele.h"

#include <base/str.h>

#include <game/mapitems.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace
{
constexpr int CP_LINE = 7; // checkpoint line: the old tele-to block and 6 above it
constexpr int CTT_LEFT = 2; // the CTT goes this many blocks left of the old tele-to

bool IsWall(const CLayerTiles *pGame, int x, int y)
{
	if(!pGame || x < 0 || y < 0 || x >= pGame->m_Width || y >= pGame->m_Height)
		return true;
	const int Index = pGame->m_pTiles[y * pGame->m_Width + x].m_Index;
	return Index == TILE_SOLID || Index == TILE_NOHOOK;
}
} // namespace

bool CEditor::TeleToCheckpoints(const char *pFirst, char *pMsg, int MsgSize)
{
	CEditorMap *pMap = Map();
	const std::shared_ptr<CLayerTele> pTele = pMap->m_pTeleLayer;
	if(!pTele)
	{
		str_copy(pMsg, "This map has no tele layer.", MsgSize);
		return false;
	}
	const CLayerTiles *pGame = pMap->m_pGameLayer.get();
	const int W = pTele->m_Width, H = pTele->m_Height;
	// read everything first: new numbers must not mix with old ones still to be read
	struct STele
	{
		std::vector<int> m_vFroms; // red tele-from places (y * W + x)
		std::vector<int> m_vOuts;
	};
	std::map<int, STele> Teles;
	for(int i = 0; i < W * H; i++)
	{
		const CTeleTile &Tile = pTele->m_pTeleTile[i];
		if(Tile.m_Type == TILE_TELEINEVIL)
			Teles[Tile.m_Number].m_vFroms.push_back(i);
		else if(Tile.m_Type == TILE_TELEOUT)
			Teles[Tile.m_Number].m_vOuts.push_back(i);
	}
	// only one tele-to and red froms: a respawn tele (5-wide link teles and the like stay normal teles)
	std::vector<int> vOrder, vRest;
	for(const auto &[Number, Tele] : Teles)
		if(Tele.m_vOuts.size() == 1 && !Tele.m_vFroms.empty())
			vRest.push_back(Number);
	if(vRest.empty())
	{
		str_copy(pMsg, "No tele-to with red tele-froms found.", MsgSize);
		return false;
	}
	for(const char *p = pFirst; *p;)
	{
		while(*p && (*p < '0' || *p > '9'))
			p++;
		if(!*p)
			break;
		const int Number = str_toint(p);
		while(*p >= '0' && *p <= '9')
			p++;
		const auto It = std::find(vRest.begin(), vRest.end(), Number);
		if(It != vRest.end())
		{
			vOrder.push_back(Number);
			vRest.erase(It);
		}
	}
	vOrder.insert(vOrder.end(), vRest.begin(), vRest.end());
	if((int)vOrder.size() > 255)
	{
		str_format(pMsg, MsgSize, "%d teles, but checkpoint numbers go only up to 255.", (int)vOrder.size());
		return false;
	}

	std::string Skipped;
	int Done = 0;
	for(int k = 0; k < (int)vOrder.size(); k++)
	{
		const int New = k + 1; // a skipped tele keeps its number free, so the order stays
		const STele &Tele = Teles[vOrder[k]];
		const int Out = Tele.m_vOuts[0], X = Out % W, Y = Out / W;
		const int CttX = X - CTT_LEFT;
		const bool CttFree = CttX >= 0 && !IsWall(pGame, CttX, Y) && (pTele->m_pTeleTile[Y * W + CttX].m_Type == 0 || pTele->m_pTeleTile[Y * W + CttX].m_Type == TILE_TELEOUT);
		if(!CttFree)
		{
			char aOne[32];
			str_format(aOne, sizeof(aOne), "%s%d (old %d)", Skipped.empty() ? "" : ", ", New, vOrder[k]);
			Skipped += aOne;
			continue;
		}
		for(int From : Tele.m_vFroms)
			pTele->SetTeleTile(From % W, From / W, TILE_TELECHECKINEVIL, New);
		// the line from the old tele-to up, until a wall or another tele tile
		pTele->SetTeleTile(X, Y, TILE_TELECHECK, New);
		for(int y = Y - 1; y > Y - CP_LINE && y >= 0; y--)
		{
			if(IsWall(pGame, X, y) || pTele->m_pTeleTile[y * W + X].m_Type != 0)
				break;
			pTele->SetTeleTile(X, y, TILE_TELECHECK, New);
		}
		pTele->SetTeleTile(CttX, Y, TILE_TELECHECKOUT, New);
		Done++;
	}
	if(Done)
	{
		const int GameGroupIndex = std::find(pMap->m_vpGroups.begin(), pMap->m_vpGroups.end(), pMap->m_pGameGroup) - pMap->m_vpGroups.begin();
		pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(pMap, GameGroupIndex), "Teles to checkpoints");
		pMap->OnModify();
	}
	if(Skipped.empty())
		str_format(pMsg, MsgSize, "%d teles are checkpoint teles now (1-%d). Ctrl+Z undoes it.", Done, Done);
	else
		str_format(pMsg, MsgSize, "%d teles are checkpoint teles now. Left as they were (a wall or a tele tile 2 blocks left of the tele-to), new number to use: %s", Done, Skipped.c_str());
	return Done > 0;
}

CUi::EPopupMenuFunctionResult CEditor::PopupTeleCheckpoints(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	static char s_aFirst[128] = "";
	static char s_aMsg[512] = "";
	static CLineInput s_FirstInput;
	CUIRect Row, Label;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Teles to checkpoints", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	Row.VSplitLeft(40.0f, &Label, &Row);
	pEditor->Ui()->DoLabel(&Label, "First:", 10.0f, TEXTALIGN_ML);
	s_FirstInput.SetBuffer(s_aFirst, sizeof(s_aFirst));
	pEditor->DoEditBox(&s_FirstInput, &Row, 10.0f, IGraphics::CORNER_ALL, "Old tele numbers that go first, in this order (e.g. 28 99). They become 1, 2, ..., the other teles follow in their old order.");
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_RunButton = 0;
	if(pEditor->DoButton_Editor(&s_RunButton, "Make checkpoint teles", 0, &Row, BUTTONFLAG_LEFT, "CTT 2 blocks left of each tele-to, a checkpoint line from its old place 6 blocks up (stops at walls), its red tele-froms become red cfrm. Ctrl+Z undoes it."))
		pEditor->TeleToCheckpoints(s_aFirst, s_aMsg, sizeof(s_aMsg));
	View.HSplitTop(4.0f, nullptr, &View);
	SLabelProperties Props;
	Props.m_MaxWidth = View.w;
	pEditor->Ui()->DoLabel(&View, s_aMsg[0] ? s_aMsg : "Each tele-to that red tele-froms lead to becomes a checkpoint tele. 5-wide link teles stay.", 9.0f, TEXTALIGN_TL, Props);
	return CUi::POPUP_KEEP_OPEN;
}
