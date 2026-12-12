// TexStudio clipboard for the layer list: copy groups, a folder or layers with Ctrl+C and paste them with Ctrl+V,
// in the same map or in another one (also after a restart). The copy is the map saved to editor/clipboard.map plus
// what to take from it in editor/clipboard.txt; pasting appends only that, with the images, envelopes and sounds it uses.

#include "editor.h"
#include "editor_actions.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/shared/linereader.h>
#include <engine/storage.h>

#include <game/editor/mapitems/layer_group.h>

#include <algorithm>
#include <memory>
#include <vector>

static constexpr const char *CLIPBOARD_MAP = "editor/clipboard.map";
static constexpr const char *CLIPBOARD_INFO = "editor/clipboard.txt";

int CEditor::CountSelectedGroups()
{
	int Count = 0;
	for(int g = 0; g < (int)Map()->m_vpGroups.size(); g++)
		if(g == Map()->m_SelectedGroup || Map()->IsGroupExtraSelected(g))
			Count++;
	return Count;
}

static bool SaveClipboard(CEditor *pEditor, const char *pMode, const std::vector<int> &vIndices)
{
	if(pEditor->IsSaving(CLIPBOARD_MAP))
	{
		pEditor->ShowFileDialogError("Still copying, try again in a moment.");
		return false;
	}
	pEditor->Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	bool Failed = false;
	const auto &&ErrorHandler = [pEditor, &Failed](const char *pErrorMessage) {
		Failed = true;
		pEditor->ShowFileDialogError("%s", pErrorMessage);
	};
	if(!pEditor->Map()->Save(CLIPBOARD_MAP, ErrorHandler) || Failed)
		return false;

	IOHANDLE File = pEditor->Storage()->OpenFile(CLIPBOARD_INFO, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	io_write(File, pMode, str_length(pMode));
	io_write_newline(File);
	for(const int Index : vIndices)
	{
		char aBuf[16];
		str_format(aBuf, sizeof(aBuf), "%d ", Index);
		io_write(File, aBuf, str_length(aBuf));
	}
	io_write_newline(File);
	io_close(File);
	return true;
}

void CEditor::CopyGroupsToClipboard(const std::vector<int> &vGroups, bool Folder)
{
	std::vector<int> vCopy;
	for(const int g : vGroups)
		if(g >= 0 && g < (int)Map()->m_vpGroups.size() && Map()->m_vpGroups[g] != Map()->m_pGameGroup)
			vCopy.push_back(g);
	if(vCopy.empty())
	{
		ShowFileDialogError("The game group can't be copied.");
		return;
	}
	SaveClipboard(this, Folder ? "folder" : "groups", vCopy);
}

void CEditor::CopyFolderToClipboard(int Folder)
{
	std::vector<int> vGroups;
	for(int g = 0; g < (int)Map()->m_vpGroups.size(); g++)
		if(Map()->m_vpGroups[g]->m_Folder == Folder)
			vGroups.push_back(g);
	CopyGroupsToClipboard(vGroups, true);
}

void CEditor::CopySelectionToClipboard()
{
	if(m_LastListClickGroup || CountSelectedGroups() > 1)
	{
		std::vector<int> vGroups;
		for(int g = 0; g < (int)Map()->m_vpGroups.size(); g++)
			if(g == Map()->m_SelectedGroup || Map()->IsGroupExtraSelected(g))
				vGroups.push_back(g);
		CopyGroupsToClipboard(vGroups, false);
		return;
	}

	// the selected layers of the selected group; the first number is the group
	if(Map()->m_SelectedGroup < 0 || Map()->m_SelectedGroup >= (int)Map()->m_vpGroups.size() || Map()->m_vSelectedLayers.empty())
		return;
	std::vector<int> vIndices = {Map()->m_SelectedGroup};
	const auto &pGroup = Map()->m_vpGroups[Map()->m_SelectedGroup];
	std::vector<int> vLayers = Map()->m_vSelectedLayers;
	std::sort(vLayers.begin(), vLayers.end());
	for(const int l : vLayers)
		if(l >= 0 && l < (int)pGroup->m_vpLayers.size() && !pGroup->m_vpLayers[l]->IsEntitiesLayer())
			vIndices.push_back(l);
	if(vIndices.size() == 1)
	{
		ShowFileDialogError("Game layers (game, front, tele, switch, speedup, tune) can't be copied.");
		return;
	}
	SaveClipboard(this, "layers", vIndices);
}

// keep only the images, envelopes and sounds that the groups of the map use
// TexStudio: also used by the speed parts void look template
void TexStudioPruneUnused(CEditorMap &NewMap);
static void PruneUnused(CEditorMap &NewMap) { TexStudioPruneUnused(NewMap); }
void TexStudioPruneUnused(CEditorMap &NewMap)
{
	const auto &&Used = [&NewMap](const auto &&IsUsed) {
		for(const auto &pGroup : NewMap.m_vpGroups)
			for(const auto &pLayer : pGroup->m_vpLayers)
				if(IsUsed(pLayer))
					return true;
		return false;
	};
	const auto &&MakeRemap = [](std::vector<int> vRemap) {
		return [vRemap](int *pIndex) {
			if(*pIndex >= 0 && *pIndex < (int)vRemap.size())
				*pIndex = vRemap[*pIndex];
		};
	};

	{
		std::vector<int> vRemap(NewMap.m_vpImages.size(), -1);
		std::vector<std::shared_ptr<CEditorImage>> vpKeep;
		for(int i = 0; i < (int)NewMap.m_vpImages.size(); i++)
			if(Used([i](const std::shared_ptr<CLayer> &pLayer) { return pLayer->IsImageUsed(i); }))
			{
				vRemap[i] = vpKeep.size();
				vpKeep.push_back(NewMap.m_vpImages[i]);
			}
		NewMap.ModifyImageIndex(MakeRemap(vRemap));
		NewMap.m_vpImages = vpKeep;
	}
	{
		std::vector<int> vRemap(NewMap.m_vpEnvelopes.size(), -1);
		std::vector<std::shared_ptr<CEnvelope>> vpKeep;
		for(int i = 0; i < (int)NewMap.m_vpEnvelopes.size(); i++)
			if(Used([i](const std::shared_ptr<CLayer> &pLayer) { return pLayer->IsEnvelopeUsed(i); }))
			{
				vRemap[i] = vpKeep.size();
				vpKeep.push_back(NewMap.m_vpEnvelopes[i]);
			}
		NewMap.ModifyEnvelopeIndex(MakeRemap(vRemap));
		NewMap.m_vpEnvelopes = vpKeep;
	}
	{
		std::vector<int> vRemap(NewMap.m_vpSounds.size(), -1);
		std::vector<std::shared_ptr<CEditorSound>> vpKeep;
		for(int i = 0; i < (int)NewMap.m_vpSounds.size(); i++)
			if(Used([i](const std::shared_ptr<CLayer> &pLayer) { return pLayer->IsSoundUsed(i); }))
			{
				vRemap[i] = vpKeep.size();
				vpKeep.push_back(NewMap.m_vpSounds[i]);
			}
		NewMap.ModifySoundIndex(MakeRemap(vRemap));
		NewMap.m_vpSounds = vpKeep;
	}
}

void CEditor::PasteClipboard()
{
	if(IsSaving(CLIPBOARD_MAP))
	{
		ShowFileDialogError("Still copying, try again in a moment.");
		return;
	}

	char aMode[16] = "";
	std::vector<int> vIndices;
	{
		CLineReader LineReader;
		if(!LineReader.OpenFile(Storage()->OpenFile(CLIPBOARD_INFO, IOFLAG_READ, IStorage::TYPE_SAVE)))
		{
			ShowFileDialogError("Nothing copied yet. Select groups, a folder or layers and press Ctrl+C over the layer list.");
			return;
		}
		if(const char *pLine = LineReader.Get())
			str_copy(aMode, pLine);
		if(const char *pLine = LineReader.Get())
		{
			const char *p = pLine;
			while(*p)
			{
				while(*p == ' ')
					p++;
				if(!*p)
					break;
				vIndices.push_back(str_toint(p));
				while(*p && *p != ' ')
					p++;
			}
		}
	}
	const bool LayersMode = str_comp(aMode, "layers") == 0;
	const bool FolderMode = str_comp(aMode, "folder") == 0;
	if(vIndices.empty() || (LayersMode && vIndices.size() < 2))
		return;

	const auto &&Prepare = [&](CEditorMap &NewMap) {
		std::vector<std::shared_ptr<CLayerGroup>> vpKeep;
		if(LayersMode)
		{
			const int g = vIndices[0];
			if(g >= 0 && g < (int)NewMap.m_vpGroups.size())
			{
				const auto &pSource = NewMap.m_vpGroups[g];
				auto pGroup = std::make_shared<CLayerGroup>(&NewMap);
				if(!pSource->m_GameGroup)
				{
					pGroup->m_OffsetX = pSource->m_OffsetX;
					pGroup->m_OffsetY = pSource->m_OffsetY;
					pGroup->m_ParallaxX = pSource->m_ParallaxX;
					pGroup->m_ParallaxY = pSource->m_ParallaxY;
					pGroup->m_UseClipping = pSource->m_UseClipping;
					pGroup->m_ClipX = pSource->m_ClipX;
					pGroup->m_ClipY = pSource->m_ClipY;
					pGroup->m_ClipW = pSource->m_ClipW;
					pGroup->m_ClipH = pSource->m_ClipH;
				}
				for(size_t i = 1; i < vIndices.size(); i++)
				{
					const int l = vIndices[i];
					if(l >= 0 && l < (int)pSource->m_vpLayers.size() && !pSource->m_vpLayers[l]->IsEntitiesLayer())
						pGroup->m_vpLayers.push_back(pSource->m_vpLayers[l]);
				}
				pGroup->OnAttach(&NewMap);
				vpKeep.push_back(pGroup);
			}
		}
		else
		{
			for(const int g : vIndices)
				if(g >= 0 && g < (int)NewMap.m_vpGroups.size() && NewMap.m_vpGroups[g] != NewMap.m_pGameGroup)
				{
					if(!FolderMode)
						NewMap.m_vpGroups[g]->m_Folder = -1;
					vpKeep.push_back(NewMap.m_vpGroups[g]);
				}
		}
		// the game group stays for the loaded map to be whole, append skips it; drop its layers so their images don't count
		if(NewMap.m_pGameGroup)
		{
			std::vector<std::shared_ptr<CLayer>> vpEntities;
			for(const auto &pLayer : NewMap.m_pGameGroup->m_vpLayers)
				if(pLayer->IsEntitiesLayer())
					vpEntities.push_back(pLayer);
			NewMap.m_pGameGroup->m_vpLayers = vpEntities;
			vpKeep.push_back(NewMap.m_pGameGroup);
		}
		NewMap.m_vpGroups = vpKeep;
		PruneUnused(NewMap);
	};

	const int OldNumGroups = Map()->m_vpGroups.size();
	const int TargetGroup = Map()->m_SelectedGroup;
	bool Failed = false;
	const auto &&ErrorHandler = [this, &Failed](const char *pErrorMessage) {
		Failed = true;
		ShowFileDialogError("%s", pErrorMessage);
	};
	if(!Map()->Append(CLIPBOARD_MAP, IStorage::TYPE_SAVE, true, ErrorHandler, Prepare) || Failed)
		return;
	if((int)Map()->m_vpGroups.size() <= OldNumGroups)
		return;

	if(!LayersMode)
	{
		std::vector<std::shared_ptr<IEditorAction>> vpActions;
		for(int g = OldNumGroups; g < (int)Map()->m_vpGroups.size(); g++)
			vpActions.push_back(std::make_shared<CEditorActionGroup>(Map(), g, false));
		Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(Map(), vpActions, "Paste groups", true));
		Map()->SelectLayer(0, OldNumGroups);
		for(int g = OldNumGroups + 1; g < (int)Map()->m_vpGroups.size(); g++)
			Map()->ToggleExtraSelectedGroup(g);
		m_LastListClickGroup = true;
		return;
	}

	// layers go into the selected group, after its layers
	std::shared_ptr<CLayerGroup> pPasted = Map()->m_vpGroups.back();
	Map()->m_vpGroups.pop_back();
	if(TargetGroup < 0 || TargetGroup >= (int)Map()->m_vpGroups.size())
		return;
	const auto &pTarget = Map()->m_vpGroups[TargetGroup];
	const int First = pTarget->m_vpLayers.size();
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	for(const auto &pLayer : pPasted->m_vpLayers)
	{
		pLayer->OnAttach(Map());
		pTarget->m_vpLayers.push_back(pLayer);
		vpActions.push_back(std::make_shared<CEditorActionAddLayer>(Map(), TargetGroup, (int)pTarget->m_vpLayers.size() - 1));
	}
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(Map(), vpActions, "Paste layers", true));
	Map()->SelectLayer(First, TargetGroup);
	for(int l = First + 1; l < (int)pTarget->m_vpLayers.size(); l++)
		Map()->AddSelectedLayer(l);
	m_LastListClickGroup = false;
	Map()->OnModify();
}

void CEditor::OpenGroupsMenu()
{
	static SPopupMenuId s_PopupGroupsId;
	const auto PopupGroups = [](void *pContext, CUIRect View, bool Active) -> CUi::EPopupMenuFunctionResult {
		CEditor *pEditor = static_cast<CEditor *>(pContext);
		CUIRect Row;
		char aTitle[64];
		str_format(aTitle, sizeof(aTitle), "%d groups selected", pEditor->CountSelectedGroups());
		View.HSplitTop(12.0f, &Row, &View);
		pEditor->Ui()->DoLabel(&Row, aTitle, 10.0f, TEXTALIGN_MC);

		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_FolderButton;
		if(pEditor->DoButton_Editor(&s_FolderButton, "Create folder", 0, &Row, BUTTONFLAG_LEFT, "Put the selected groups into a new folder."))
		{
			pEditor->CreateGroupFolder();
			return CUi::POPUP_CLOSE_CURRENT;
		}

		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_CopyButton;
		if(pEditor->DoButton_Editor(&s_CopyButton, "Copy selected groups", 0, &Row, BUTTONFLAG_LEFT, "[Ctrl+C] Copy the selected groups. Paste them with Ctrl+V over the layer list, in this map or another one."))
		{
			pEditor->m_LastListClickGroup = true;
			pEditor->CopySelectionToClipboard();
			return CUi::POPUP_CLOSE_CURRENT;
		}

		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_PasteButton;
		if(pEditor->DoButton_Editor(&s_PasteButton, "Paste", 0, &Row, BUTTONFLAG_LEFT, "[Ctrl+V] Paste what was copied."))
		{
			pEditor->PasteClipboard();
			return CUi::POPUP_CLOSE_CURRENT;
		}
		return CUi::POPUP_KEEP_OPEN;
	};
	Ui()->DoPopupMenu(&s_PopupGroupsId, Ui()->MouseX(), Ui()->MouseY(), 150.0f, 76.0f, this, PopupGroups);
}
