// TexStudio: this part is not in the public source (the author's own tools); only empty functions so it builds.
#include "editor.h"
#include "mapitems/image.h"
#include "mapitems/layer_quads.h"
#include "mapitems/layer_tiles.h"
#include <base/dbg.h>
#include <base/mem.h>
#include <base/str.h>
#include <engine/font_icons.h>
#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <engine/textrender.h>
#include <game/client/ui.h>
#include <game/mapitems.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <string>
#include <vector>
int CEditor::PackMergeTilesets(int Image, std::vector<std::shared_ptr<CEditorImage>> &vpGone)
{
	return {};
}
int CEditor::PackTrimQuads(int Image)
{
	return {};
}
long long CEditor::PackQuadImages(const std::vector<int> &vImages, bool Commit, std::vector<std::shared_ptr<CEditorImage>> &vpGone, char *pWhy, int WhySize, bool Force, long long *pNewBytes)
{
	return {};
}
int CEditor::PackCombine(int Image, std::vector<std::shared_ptr<CEditorImage>> &vpGone, long long *pSaved, char *pWhy, int WhySize)
{
	return {};
}
void CEditor::PackImages(int Image, int Mode)
{
}
void CEditor::RenderImageUsage(CUIRect View) const
{
}
void CEditor::DoPackToolbarButtons(CUIRect &Toolbar)
{
}
void CEditor::FindUnused()
{
}
void CEditor::OpenPackAll()
{
}
CUi::EPopupMenuFunctionResult CEditor::PopupPackAll(void *pContext, CUIRect View, bool Active)
{
	return {};
}
CUi::EPopupMenuFunctionResult CEditor::PopupCombineChosen(void *pContext, CUIRect View, bool Active)
{
	return {};
}
bool CEditor::ArrangeActive() const
{
	return {};
}
void CEditor::CloseArrange()
{
}
bool CEditor::PackNamedImages(const char *pNames, int Arrange)
{
	return {};
}
bool CEditor::CombineChosen(const std::vector<int> &vImages)
{
	return {};
}
bool CEditor::ArrangeAddImage(int Image, bool Whole)
{
	return {};
}
void CEditor::OpenArrange(int Image, bool Canvas)
{
}
bool CEditor::ArrangeAuto(bool Tidy)
{
	return {};
}
bool CEditor::ArrangeApply()
{
	return {};
}
void CEditor::RenderArrange(CUIRect View)
{
}
CUi::EPopupMenuFunctionResult CEditor::PopupArrangeSize(void *pContext, CUIRect View, bool Active)
{
	return {};
}
CUi::EPopupMenuFunctionResult CEditor::PopupArrangeAdd(void *pContext, CUIRect View, bool Active)
{
	return {};
}
bool CEditor::PackToolUndo(bool Redo)
{
	return {};
}
bool CEditor::TileArrangeActive() const
{
	return {};
}
void CEditor::CloseTileArrange()
{
}
void CEditor::OpenTileArrange(int Image)
{
}
bool CEditor::TileArrangeAdd(int Image)
{
	return {};
}
bool CEditor::TileArrangeApply()
{
	return {};
}
CUi::EPopupMenuFunctionResult CEditor::PopupTileArrangeAdd(void *pContext, CUIRect View, bool Active)
{
	return {};
}
void CEditor::RenderTileArrange(CUIRect View)
{
}
void CEditor::TileArrangeRun(const char *pNames)
{
}
