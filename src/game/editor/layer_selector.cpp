#include "layer_selector.h"

#include "editor.h"
#include "mapitems/layer_quads.h"

#include <engine/shared/config.h>

#include <algorithm>

void CLayerSelector::OnInit(CEditor *pEditor)
{
	CEditorComponent::OnInit(pEditor);

	m_SelectionOffset = 0;
}

bool CLayerSelector::SelectByTile()
{
	// ctrl+right click a map index to select the layer that has a tile there
	if(Ui()->HotItem() != Editor()->MapView())
		return false;
	if(!Input()->ModifierIsPressed() || !Ui()->MouseButtonClicked(1))
		return false;
	if(!g_Config.m_EdLayerSelector)
		return false;

	// TexStudio: what is found (the button left of Co-create): tile layers, quads or both; the "from the front" ones start
	// with the layer drawn on top and go one lower with each click there
	const int Pick = g_Config.m_EdLayerPick;
	const bool WantTiles = Pick == 0 || Pick == 2 || Pick == 3;
	const bool WantQuads = Pick == 1 || Pick == 2 || Pick == 4;
	std::vector<CHoverTile> vHover;
	for(const auto &HoverTile : m_vHoverTiles)
		if(HoverTile.m_Quad >= 0 ? WantQuads : WantTiles)
			vHover.push_back(HoverTile);
	if(Pick == 3 || Pick == 4)
		std::reverse(vHover.begin(), vHover.end());
	// another place (other layers under the mouse): it starts again from the first
	std::vector<std::pair<int, int>> vMatches;
	for(const auto &HoverTile : vHover)
		vMatches.emplace_back(HoverTile.m_Group, HoverTile.m_Layer);
	if(vMatches != m_vLastMatches)
		m_SelectionOffset = 0;
	m_vLastMatches = vMatches;

	int MatchedGroup = -1;
	int MatchedLayer = -1;
	int Matches = 0;
	bool IsFound = false;
	for(const auto &HoverTile : vHover)
	{
		if(!Map()->m_vpGroups[HoverTile.m_Group]->m_Visible ||
			!Map()->m_vpGroups[HoverTile.m_Group]->m_vpLayers[HoverTile.m_Layer]->m_Visible)
			continue;

		if(MatchedGroup == -1)
		{
			MatchedGroup = HoverTile.m_Group;
			MatchedLayer = HoverTile.m_Layer;
		}
		if(++Matches > m_SelectionOffset)
		{
			m_SelectionOffset++;
			MatchedGroup = HoverTile.m_Group;
			MatchedLayer = HoverTile.m_Layer;
			IsFound = true;
			break;
		}
	}
	if(MatchedGroup != -1 && MatchedLayer != -1)
	{
		if(!IsFound)
			m_SelectionOffset = 1;
		Map()->SelectLayer(MatchedLayer, MatchedGroup);
		// a quad found: it gets selected too
		for(const auto &HoverTile : vHover)
			if(HoverTile.m_Group == MatchedGroup && HoverTile.m_Layer == MatchedLayer && HoverTile.m_Quad >= 0)
			{
				Map()->SelectQuad(HoverTile.m_Quad);
				break;
			}
		return true;
	}
	return false;
}

void CLayerSelector::UpdateHoveredTiles()
{
	const vec2 UpdatedMousePos = Ui()->UpdatedMousePos();

	m_vHoverTiles.clear();
	for(size_t g = 0; g < Map()->m_vpGroups.size(); g++)
	{
		const std::shared_ptr<CLayerGroup> pGroup = Map()->m_vpGroups[g];
		for(size_t l = 0; l < pGroup->m_vpLayers.size(); l++)
		{
			const std::shared_ptr<CLayer> pLayer = pGroup->m_vpLayers[l];
			int LayerType = pLayer->m_Type;
			if(LayerType == LAYERTYPE_QUADS)
			{
				// TexStudio: quads are found too, the top one under the mouse
				pGroup->MapScreen();
				const CScreenRect GroupRect = pGroup->Mapping();
				const vec2 Pos(GroupRect.m_TopLeft.x + GroupRect.Width() * (UpdatedMousePos.x / Graphics()->WindowWidth()),
					GroupRect.m_TopLeft.y + GroupRect.Height() * (UpdatedMousePos.y / Graphics()->WindowHeight()));
				const auto &&InTriangle = [&](vec2 A, vec2 B, vec2 C) {
					const float D1 = (Pos.x - B.x) * (A.y - B.y) - (A.x - B.x) * (Pos.y - B.y);
					const float D2 = (Pos.x - C.x) * (B.y - C.y) - (B.x - C.x) * (Pos.y - C.y);
					const float D3 = (Pos.x - A.x) * (C.y - A.y) - (C.x - A.x) * (Pos.y - A.y);
					return !((D1 < 0 || D2 < 0 || D3 < 0) && (D1 > 0 || D2 > 0 || D3 > 0));
				};
				const std::shared_ptr<CLayerQuads> pQuads = std::static_pointer_cast<CLayerQuads>(pLayer);
				for(int q = (int)pQuads->m_vQuads.size() - 1; q >= 0; q--)
				{
					const CQuad &Quad = pQuads->m_vQuads[q];
					vec2 aP[4];
					for(int k = 0; k < 4; k++)
						aP[k] = vec2(fx2f(Quad.m_aPoints[k].x), fx2f(Quad.m_aPoints[k].y));
					if(InTriangle(aP[0], aP[1], aP[2]) || InTriangle(aP[1], aP[3], aP[2]))
					{
						m_vHoverTiles.emplace_back(g, l, q);
						break;
					}
				}
				continue;
			}
			if(LayerType != LAYERTYPE_TILES &&
				LayerType != LAYERTYPE_FRONT &&
				LayerType != LAYERTYPE_TELE &&
				LayerType != LAYERTYPE_SPEEDUP &&
				LayerType != LAYERTYPE_SWITCH &&
				LayerType != LAYERTYPE_TUNE)
				continue;

			std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
			pGroup->MapScreen();
			CScreenRect GroupRect = pGroup->Mapping();

			CUIRect Rect;
			Rect.x = GroupRect.m_TopLeft.x + GroupRect.Width() * (UpdatedMousePos.x / Graphics()->WindowWidth());
			Rect.y = GroupRect.m_TopLeft.y + GroupRect.Height() * (UpdatedMousePos.y / Graphics()->WindowHeight());
			Rect.w = 0;
			Rect.h = 0;
			CIntRect r;
			pTiles->Convert(Rect, &r);
			pTiles->Clamp(&r);
			int x = r.x;
			int y = r.y;

			if(x < 0 || x >= pTiles->m_Width)
				continue;
			if(y < 0 || y >= pTiles->m_Height)
				continue;

			if(pTiles->GetTile(x, y).m_Index > 0)
				m_vHoverTiles.emplace_back(g, l);
		}
	}
	Ui()->MapScreen();
}
