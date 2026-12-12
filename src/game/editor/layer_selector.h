#ifndef GAME_EDITOR_LAYER_SELECTOR_H
#define GAME_EDITOR_LAYER_SELECTOR_H

#include "component.h"

class CHoverTile
{
public:
	CHoverTile(int Group, int Layer, int Quad = -1) :
		m_Group(Group),
		m_Layer(Layer),
		m_Quad(Quad)
	{
	}

	int m_Group;
	int m_Layer;
	int m_Quad; // TexStudio: the quad under the mouse in a quad layer
};

class CLayerSelector : public CEditorComponent
{
	int m_SelectionOffset;
	std::vector<CHoverTile> m_vHoverTiles;
	std::vector<std::pair<int, int>> m_vLastMatches; // the layers found by the last Ctrl+right click

public:
	void OnInit(CEditor *pEditor) override;
	bool SelectByTile();
	void UpdateHoveredTiles();
};

#endif
