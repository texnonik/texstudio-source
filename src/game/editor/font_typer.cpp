#include "font_typer.h"

#include "editor.h"

#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/gfx/image_manipulation.h>
#include <engine/keys.h>
#include <engine/storage.h>

#include <game/editor/editor_actions.h>
#include <game/editor/mapitems/image.h>

#include <algorithm>
#include <cmath>

using namespace std::chrono_literals;

void CFontTyper::CState::Reset()
{
	m_Active = false;
	m_TextIndex = ivec2(0, 0);
	m_LineStart = std::nullopt;
	m_pLastLayer = nullptr;
	m_TilesPlacedSinceActivate = 0;
	m_Analyzed = false;
	m_CursorPlaced = false;
	m_StopWhenReleased = false;
	m_vPlacedTiles.clear();
}

void CFontTyper::OnInit(CEditor *pEditor)
{
	CEditorComponent::OnInit(pEditor);

	m_CursorTextTexture = pEditor->Graphics()->LoadTexture("editor/cursor_text.png", IStorage::TYPE_ALL, 0);
}

void CFontTyper::SetTile(ivec2 Pos, unsigned char Index, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CTile Tile = {
		Index, // index
		0, // flags
		0, // skip
		0, // reserved
	};
	pLayer->SetTile(Pos.x, Pos.y, Tile);
	Map()->m_FontTyperState.m_TilesPlacedSinceActivate++;
}

void CFontTyper::PlaceTile(unsigned char Index, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;
	// handle cursor behind right column and do line break
	if(State.m_TextIndex.x == pLayer->m_Width)
	{
		if(Index == 0)
			return;
		State.m_TextIndex.x = State.m_LineStart.value_or(0);
		State.m_TextIndex.y++;

		// corner case
		if(State.m_TextIndex.y >= pLayer->m_Height)
		{
			State.m_TextIndex.x = pLayer->m_Width;
			State.m_TextIndex.y = pLayer->m_Height - 1;
			return;
		}
	}

	if(Index != 0 && (!State.m_LineStart.has_value() || State.m_TextIndex.x < State.m_LineStart))
		State.m_LineStart = State.m_TextIndex.x;
	SetTile(State.m_TextIndex, Index, pLayer);
	State.m_TextIndex.x++;
}

bool CFontTyper::OnInput(const IInput::CEvent &Event)
{
	CState &State = Map()->m_FontTyperState;

	std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(!pLayer)
	{
		if(State.m_Active)
			TextModeOff();
		return false;
	}
	if(pLayer->m_Image == -1)
		return false;

	if(!State.m_Active)
	{
		if(Event.m_Key == KEY_T && Input()->ModifierIsPressed() && !Ui()->IsPopupOpen() && Editor()->m_Dialog == DIALOG_NONE)
		{
			if(pLayer && pLayer->m_KnownTextModeLayer)
			{
				TextModeOn();
			}
			else
			{
				m_ConfirmActivatePopupContext.Reset();
				m_ConfirmActivatePopupContext.YesNoButtons();
				str_copy(m_ConfirmActivatePopupContext.m_aMessage, "Enable text mode? Pressing letters and numbers on your keyboard will place tiles.");
				Ui()->ShowPopupConfirm(Ui()->MouseX(), Ui()->MouseY(), &m_ConfirmActivatePopupContext);
			}
		}
		return false;
	}

	if(State.m_Analyzed)
		return OnInputAnalyzed(Event, pLayer);

	// only handle key down and not also key up
	if(!(Event.m_Flags & IInput::FLAG_PRESS))
		return false;

	if(State.m_LineStart.has_value())
		State.m_LineStart = std::clamp(State.m_LineStart.value(), 0, pLayer->m_Width - 1);

	// handle all ctrl+S binds instead of writing "S"
	if(Input()->ModifierIsPressed() && Input()->KeyIsPressed(KEY_S))
	{
		TextModeOff();
		return false;
	}

	if(Input()->ModifierIsPressed() && Input()->KeyIsPressed(KEY_V))
	{
		std::string Clipboard = Input()->GetClipboardText();
		if(!Clipboard.empty())
		{
			if(Clipboard.size() > 10000)
			{
				Editor()->ShowFileDialogError("The clipboard contains %" PRIzu " characters, please post it in chunks", Clipboard.size());
				return false;
			}
			str_sanitize(Clipboard.data());
			for(auto &Char : Clipboard)
			{
				if(Char == '\r')
					continue;
				if(Char == '\t')
					Char = ' ';

				// handle space
				if(Char == ' ')
				{
					PlaceTile(0, pLayer);
				}
				// handle linebreaks
				else if(Char == '\n')
				{
					if(State.m_TextIndex.y < pLayer->m_Height - 1)
					{
						State.m_TextIndex.y++;
						if(State.m_LineStart.has_value())
							State.m_TextIndex.x = State.m_LineStart.value();
					}
				}
				// handle numbers
				else if(str_isnum(Char))
				{
					if(Char == '0')
						PlaceTile(KEY_0 - KEY_1 + NUMBER_OFFSET, pLayer);
					else
						PlaceTile(Char - '1' + NUMBER_OFFSET, pLayer);
				}
				else
				{
					Char = str_uppercase(Char);
					if(Char >= 'A' && Char <= 'Z')
					{
						PlaceTile(Char - 'A' + LETTER_OFFSET, pLayer);
					}
				}
			}
		}
		return false;
	}

	// letters
	if(Event.m_Key >= KEY_A && Event.m_Key <= KEY_Z)
		PlaceTile(Event.m_Key - KEY_A + LETTER_OFFSET, pLayer);
	// numbers
	if(Event.m_Key >= KEY_1 && Event.m_Key <= KEY_0)
		PlaceTile(Event.m_Key - KEY_1 + NUMBER_OFFSET, pLayer);
	if(Event.m_Key >= KEY_KP_1 && Event.m_Key <= KEY_KP_0)
		PlaceTile(Event.m_Key - KEY_KP_1 + NUMBER_OFFSET, pLayer);

	// deletion
	if(Event.m_Key == KEY_BACKSPACE && State.m_TextIndex.x > 0)
	{
		State.m_TextIndex.x--;
		SetTile(State.m_TextIndex, 0, pLayer);
	}
	else if(Event.m_Key == KEY_DELETE)
	{
		if(State.m_TextIndex.x < pLayer->m_Width)
			SetTile(State.m_TextIndex, 0, pLayer);
	}

	// space
	if(Event.m_Key == KEY_SPACE)
		PlaceTile(0, pLayer);
	// newline
	if(Event.m_Key == KEY_RETURN)
	{
		State.m_TextIndex.y++;
		if(State.m_LineStart.has_value())
			State.m_TextIndex.x = State.m_LineStart.value();
	}

	// special key navigation
	if(Event.m_Key == KEY_HOME)
	{
		for(int StartIndex = State.m_LineStart.value_or(0); StartIndex < pLayer->m_Width; ++StartIndex)
		{
			State.m_TextIndex.x = StartIndex;
			if(pLayer->GetTile(StartIndex, State.m_TextIndex.y).m_Index != 0)
				break;
		}
		// no char found
		if(pLayer->GetTile(State.m_TextIndex.x, State.m_TextIndex.y).m_Index == 0)
			State.m_TextIndex.x = State.m_LineStart.value_or(0);
	}
	else if(Event.m_Key == KEY_END)
	{
		int LastIndex = -1;
		for(int EndIndex = State.m_LineStart.value_or(0); EndIndex < pLayer->m_Width; ++EndIndex)
		{
			if(pLayer->GetTile(EndIndex, State.m_TextIndex.y).m_Index)
				LastIndex = EndIndex;
		}
		State.m_TextIndex.x = LastIndex >= 0 ? LastIndex + 1 : State.m_LineStart.value_or(0);
	}

	// arrow key navigation
	if(Event.m_Key == KEY_LEFT)
	{
		State.m_TextIndex.x--;
		if(Input()->ModifierIsPressed())
		{
			while(State.m_TextIndex.x >= 1 && State.m_TextIndex.x <= pLayer->m_Width - 2 && pLayer->GetTile(State.m_TextIndex.x, State.m_TextIndex.y).m_Index)
				State.m_TextIndex.x--;
		}
	}
	if(Event.m_Key == KEY_RIGHT)
	{
		State.m_TextIndex.x++;
		if(Input()->ModifierIsPressed())
		{
			while(State.m_TextIndex.x >= 1 && State.m_TextIndex.x <= pLayer->m_Width - 2 && pLayer->GetTile(State.m_TextIndex.x, State.m_TextIndex.y).m_Index)
				State.m_TextIndex.x++;
		}
	}
	if(Event.m_Key == KEY_UP)
		State.m_TextIndex.y--;
	if(Event.m_Key == KEY_DOWN)
		State.m_TextIndex.y++;
	State.m_TextIndex.x = std::clamp(State.m_TextIndex.x, 0, pLayer->m_Width);
	State.m_TextIndex.y = std::clamp(State.m_TextIndex.y, 0, pLayer->m_Height - 1);
	m_CursorRenderTime = time_get_nanoseconds() - 501ms;
	float Dist = distance(
		vec2(State.m_TextIndex.x, State.m_TextIndex.y),
		(Editor()->MapView()->GetWorldOffset() + Editor()->MapView()->GetEditorOffset()) / 32);
	Dist /= Editor()->MapView()->GetWorldZoom();
	if(Dist > 10.0f)
	{
		Editor()->MapView()->SetWorldOffset(vec2(State.m_TextIndex.x, State.m_TextIndex.y) * 32 - Editor()->MapView()->GetEditorOffset());
	}

	return false;
}

bool CFontTyper::OnInputAnalyzed(const IInput::CEvent &Event, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;

	if(CLineInput::GetActiveInput() == &m_TextBox)
		return false; // the text box under the map gets the keys
	if(Input()->ModifierIsPressed())
	{
		// handle all ctrl+S binds instead of writing "S"
		if((Event.m_Flags & IInput::FLAG_PRESS) && Input()->KeyIsPressed(KEY_S))
			TextModeOff();
		else if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_C && State.m_CursorPlaced)
		{
			CopyText(pLayer);
			return true;
		}
		else if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_V && State.m_CursorPlaced)
		{
			PasteText(pLayer);
			return true;
		}
		return false;
	}
	if(!State.m_CursorPlaced)
		return false;

	// the text tells the characters which depend on the keyboard layout
	if(Event.m_Flags & IInput::FLAG_TEXT)
	{
		const unsigned char Character = Event.m_aText[0];
		if(Character > ' ' && Character < 127 && Event.m_aText[1] == '\0' && !str_isnum(Character) && !((Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z')))
			TypeCharacter(Character, pLayer);
		return true;
	}
	if(!(Event.m_Flags & IInput::FLAG_PRESS) || Event.m_Key >= KEY_MOUSE_1)
		return false;

	if(Event.m_Key >= KEY_A && Event.m_Key <= KEY_Z)
		TypeCharacter((Input()->ShiftIsPressed() ? 'A' : 'a') + (Event.m_Key - KEY_A), pLayer);
	else if(Event.m_Key >= KEY_1 && Event.m_Key <= KEY_0 && !Input()->ShiftIsPressed())
		TypeCharacter(Event.m_Key == KEY_0 ? '0' : '1' + (Event.m_Key - KEY_1), pLayer);
	else if(Event.m_Key >= KEY_KP_1 && Event.m_Key <= KEY_KP_0)
		TypeCharacter(Event.m_Key == KEY_KP_0 ? '0' : '1' + (Event.m_Key - KEY_KP_1), pLayer);
	else if(Event.m_Key == KEY_SPACE)
		PlaceAnalyzedTile(0, pLayer);
	else if(Event.m_Key == KEY_BACKSPACE || Event.m_Key == KEY_DELETE)
	{
		if(!State.m_vPlacedTiles.empty())
		{
			State.m_TextIndex = State.m_vPlacedTiles.back();
			State.m_vPlacedTiles.pop_back();
			SetTile(State.m_TextIndex, 0, pLayer);
		}
	}
	else if(Event.m_Key == KEY_RETURN || Event.m_Key == KEY_KP_ENTER)
	{
		if(State.m_TextIndex.y < pLayer->m_Height - 1)
		{
			State.m_TextIndex.y++;
			State.m_TextIndex.x = State.m_LineStart.value_or(0);
		}
	}

	m_CursorRenderTime = time_get_nanoseconds() - 501ms;
	KeepCursorInView();
	return Event.m_Key != KEY_ESCAPE;
}

void CFontTyper::TypeCharacter(char Character, const std::shared_ptr<CLayerTiles> &pLayer)
{
	int Index = m_aLetterTiles[(int)Character];
	// tilesets often have only one case
	if(Index < 0 && Character >= 'a' && Character <= 'z')
		Index = m_aLetterTiles[Character - 'a' + 'A'];
	else if(Index < 0 && Character >= 'A' && Character <= 'Z')
		Index = m_aLetterTiles[Character - 'A' + 'a'];
	if(Index > 0)
		PlaceAnalyzedTile(Index, pLayer);
}

std::string CFontTyper::CopyText(const std::shared_ptr<CLayerTiles> &pLayer)
{
	const CState &State = Map()->m_FontTyperState;
	// the tiles back to characters
	char aChar[256] = {};
	for(int Character = 126; Character > ' '; Character--)
		if(m_aLetterTiles[Character] > 0 && m_aLetterTiles[Character] < 256 && (!aChar[m_aLetterTiles[Character]] || (Character >= 'A' && Character <= 'Z')))
			aChar[m_aLetterTiles[Character]] = Character;
	int X0, Y0, X1, Y1;
	if(m_HasSelection)
	{
		X0 = std::min(State.m_TextIndex.x, m_SelectionEnd.x);
		X1 = std::max(State.m_TextIndex.x, m_SelectionEnd.x);
		Y0 = std::min(State.m_TextIndex.y, m_SelectionEnd.y);
		Y1 = std::max(State.m_TextIndex.y, m_SelectionEnd.y);
	}
	else
	{
		// the whole line of the cursor
		X0 = 0;
		X1 = pLayer->m_Width - 1;
		Y0 = Y1 = State.m_TextIndex.y;
	}
	X0 = std::clamp(X0, 0, pLayer->m_Width - 1);
	X1 = std::clamp(X1, 0, pLayer->m_Width - 1);
	Y0 = std::clamp(Y0, 0, pLayer->m_Height - 1);
	Y1 = std::clamp(Y1, 0, pLayer->m_Height - 1);
	std::string Text;
	for(int y = Y0; y <= Y1; y++)
	{
		std::string Line;
		for(int x = X0; x <= X1; x++)
		{
			const int Index = pLayer->GetTile(x, y).m_Index;
			Line += Index > 0 && aChar[Index] ? aChar[Index] : ' ';
		}
		// no spaces at the ends of a line
		const size_t First = Line.find_first_not_of(' ');
		Line = First == std::string::npos ? "" : Line.substr(m_HasSelection ? 0 : First, Line.find_last_not_of(' ') + 1 - (m_HasSelection ? 0 : First));
		if(y > Y0)
			Text += '\n';
		Text += Line;
	}
	Input()->SetClipboardText(Text.c_str());
	m_HasSelection = false;
	return Text;
}

void CFontTyper::PasteText(const std::shared_ptr<CLayerTiles> &pLayer)
{
	std::string Clipboard = Input()->GetClipboardText();
	if(Clipboard.size() > 10000)
	{
		Editor()->ShowFileDialogError("The clipboard contains %" PRIzu " characters, please paste it in chunks", Clipboard.size());
		return;
	}
	WriteText(Clipboard, pLayer);
}

void CFontTyper::WriteText(const std::string &Text, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;
	for(const char Char : Text)
	{
		if(Char == '\r')
			continue;
		if(Char == '\n')
		{
			if(State.m_TextIndex.y < pLayer->m_Height - 1)
			{
				State.m_TextIndex.y++;
				State.m_TextIndex.x = State.m_LineStart.value_or(0);
			}
		}
		else if(Char == ' ' || Char == '\t')
			PlaceAnalyzedTile(0, pLayer);
		else if(Char > ' ' && Char < 127)
			TypeCharacter(Char, pLayer);
	}
	KeepCursorInView();
}

void CFontTyper::RenderTextPanel(const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;
	const CUIRect *pScreen = Ui()->Screen();
	CUIRect Panel = {pScreen->w / 2.0f - 260.0f, pScreen->h - 60.0f, 520.0f, 24.0f};
	m_TextPanel = Panel;
	m_TextPanelShown = true;
	Panel.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.6f), IGraphics::CORNER_ALL, 3.0f);
	Panel.Margin(2.0f, &Panel);
	CUIRect Box, Write, Copy;
	Panel.VSplitRight(60.0f, &Panel, &Copy);
	Panel.VSplitRight(2.0f, &Panel, nullptr);
	Panel.VSplitRight(60.0f, &Box, &Write);
	Box.VSplitRight(2.0f, &Box, nullptr);
	Editor()->DoEditBox(&m_TextBox, &Box, 10.0f, IGraphics::CORNER_ALL, "Text to write: type or paste it here (Ctrl+V; Ctrl+C copies from here). \"|\" = a new line.");
	static int s_WriteButton, s_CopyButton;
	if(Editor()->DoButton_Editor(&s_WriteButton, "Write", 0, &Write, BUTTONFLAG_LEFT, "Write the text of the box at the cursor (click on the map first to place the cursor)."))
	{
		if(!State.m_CursorPlaced)
			Editor()->ShowFileDialogError("Click on the map first to place the cursor, then press Write.");
		else
		{
			std::string Text = m_TextBox.GetString();
			for(char &c : Text)
				if(c == '|')
					c = '\n';
			WriteText(Text, pLayer);
		}
		m_TextBox.Deactivate();
	}
	if(Editor()->DoButton_Editor(&s_CopyButton, "Copy", 0, &Copy, BUTTONFLAG_LEFT, "Read the selected block (Shift+click) or the cursor line from the map into the box and the clipboard."))
	{
		if(!State.m_CursorPlaced)
			Editor()->ShowFileDialogError("Click on the map first to place the cursor (Shift+click marks a block).");
		else
		{
			std::string Text = CopyText(pLayer);
			for(char &c : Text)
				if(c == '\n')
					c = '|';
			m_TextBox.Set(Text.c_str());
		}
	}
}

void CFontTyper::PlaceAnalyzedTile(int Index, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;
	const int Placed = State.m_TilesPlacedSinceActivate;
	PlaceTile(Index, pLayer);
	if(State.m_TilesPlacedSinceActivate != Placed)
		State.m_vPlacedTiles.push_back(ivec2(State.m_TextIndex.x - 1, State.m_TextIndex.y));
}

void CFontTyper::SetAnalyzedCursor(ivec2 Pos, const std::shared_ptr<CLayerTiles> &pLayer)
{
	CState &State = Map()->m_FontTyperState;
	if(Pos.x < 0 || Pos.y < 0 || Pos.x >= pLayer->m_Width || Pos.y >= pLayer->m_Height)
		return;
	State.m_TextIndex = Pos;
	State.m_LineStart = Pos.x;
	State.m_CursorPlaced = true;
	State.m_vPlacedTiles.clear();
	m_CursorRenderTime = time_get_nanoseconds() - 501ms;
}

void CFontTyper::KeepCursorInView()
{
	const CState &State = Map()->m_FontTyperState;
	const CScreenRect Rect = Map()->SelectedGroup()->Mapping();
	const vec2 Pos = vec2(State.m_TextIndex.x, State.m_TextIndex.y) * 32.0f;
	if(Pos.x < Rect.m_TopLeft.x || Pos.y < Rect.m_TopLeft.y || Pos.x > Rect.m_TopLeft.x + Rect.Width() || Pos.y > Rect.m_TopLeft.y + Rect.Height())
		Editor()->MapView()->SetWorldOffset(Pos - Editor()->MapView()->GetEditorOffset());
}

void CFontTyper::AnalyzeTileset()
{
	if(IsTypingAnalyzed())
	{
		TextModeOff();
		return;
	}
	if(IsActive())
		TextModeOff();

	std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	const bool LayerHasLetters = pLayer && pLayer->m_Image >= 0 && pLayer->m_Image < (int)Map()->m_vpImages.size() &&
				     FindLetterTiles(Storage(), *Map()->m_vpImages[pLayer->m_Image], m_aLetterTiles) > 0;
	// TexStudio: on co-create without the right to add layers (people with areas): use a layer with letters that is
	// already in the map (the game group first), never add one
	if(!LayerHasLetters && Editor()->CollabOf(Map()) != nullptr && Editor()->CollabOf(Map())->CannotAddLayers())
	{
		if(!SelectExistingLetterLayer())
		{
			Editor()->ShowFileDialogError("There is no text layer in this map yet. Ask the host or an admin to add one (a tile layer with a tileset that has letters).");
			return;
		}
		StartAnalyzedTyping();
		return;
	}
	if(!LayerHasLetters && !AddLayerForLetters())
	{
		// no tileset with letters in the map: pick one
		Editor()->m_FileBrowser.ShowFileDialog(IStorage::TYPE_ALL, CFileBrowser::EFileType::IMAGE, "Select a tileset with letters", "Select", "mapres", "", SelectLetterTileset, this);
		return;
	}
	StartAnalyzedTyping();
}

bool CFontTyper::SelectLetterTileset(const char *pFilename, int StorageType, void *pUser)
{
	CFontTyper *pThis = static_cast<CFontTyper *>(pUser);
	CEditor *pEditor = pThis->Editor();
	char aName[IO_MAX_PATH_LENGTH];
	fs_split_file_extension(fs_filename(pFilename), aName, sizeof(aName));

	// look for the letters before the image is added, a tileset without letters is not added
	CImageInfo Image;
	if(!pEditor->Graphics()->LoadPng(Image, pFilename, StorageType))
	{
		pEditor->ShowFileDialogError("Failed to load image from file '%s'.", pFilename);
		return false;
	}
	ConvertToRgba(Image);
	CLetterTiles aTiles;
	const int Found = FindLetterTiles(pThis->Storage(), Image, aTiles);
	Image.Free();
	if(Found == 0)
	{
		pEditor->ShowFileDialogError("No letters were found in '%s', select another tileset.", aName);
		return false;
	}

	int ImageIndex = -1;
	for(size_t i = 0; i < pEditor->Map()->m_vpImages.size(); i++)
		if(!str_comp(pEditor->Map()->m_vpImages[i]->m_aName, aName))
			ImageIndex = i;
	if(ImageIndex < 0)
	{
		if(!CEditor::AddImage(pFilename, StorageType, pEditor))
			return false;
		for(size_t i = 0; i < pEditor->Map()->m_vpImages.size(); i++)
			if(!str_comp(pEditor->Map()->m_vpImages[i]->m_aName, aName))
				ImageIndex = i;
	}
	pEditor->OnDialogClose();
	if(ImageIndex < 0 || !pThis->AddTextLayer(ImageIndex))
		return false;
	pThis->m_aLetterTiles = aTiles;
	pThis->StartAnalyzedTyping();
	return true;
}

void CFontTyper::StartAnalyzedTyping()
{
	int Length = 0;
	for(int Character = '!'; Character < 127 && Length < (int)sizeof(m_aFoundLetters) - 1; Character++)
	{
		if(m_aLetterTiles[Character] >= 0)
			m_aFoundLetters[Length++] = Character;
	}
	m_aFoundLetters[Length] = '\0';

	TextModeOn();
	Map()->m_FontTyperState.m_Analyzed = true;
	Map()->m_FontTyperState.m_CursorPlaced = false;
	Map()->m_FontTyperState.m_LineStart = std::nullopt;
}

// TexStudio: selects a tile layer of the map whose tileset has letters (the game group first, then the others)
bool CFontTyper::SelectExistingLetterLayer()
{
	int GameGroup = -1;
	for(size_t g = 0; g < Map()->m_vpGroups.size(); g++)
		if(Map()->m_vpGroups[g]->m_GameGroup)
			GameGroup = g;
	std::vector<int> vOrder;
	if(GameGroup >= 0)
		vOrder.push_back(GameGroup);
	for(int g = 0; g < (int)Map()->m_vpGroups.size(); g++)
		if(g != GameGroup)
			vOrder.push_back(g);
	for(int g : vOrder)
	{
		const auto &vpLayers = Map()->m_vpGroups[g]->m_vpLayers;
		for(size_t l = 0; l < vpLayers.size(); l++)
		{
			std::shared_ptr<CLayerTiles> pLayer = std::dynamic_pointer_cast<CLayerTiles>(vpLayers[l]);
			if(!pLayer || pLayer->m_Image < 0 || pLayer->m_Image >= (int)Map()->m_vpImages.size())
				continue;
			CLetterTiles aTiles;
			if(FindLetterTiles(Storage(), *Map()->m_vpImages[pLayer->m_Image], aTiles) == 0)
				continue;
			Map()->SelectLayer(l, g);
			m_aLetterTiles = aTiles;
			return true;
		}
	}
	return false;
}

bool CFontTyper::AddLayerForLetters()
{
	// the tileset with the most characters is the most likely font
	int BestImage = -1, BestFound = 0;
	CLetterTiles aBestTiles;
	for(size_t Image = 0; Image < Map()->m_vpImages.size(); Image++)
	{
		CLetterTiles aTiles;
		bool Ordered;
		const int Found = FindLetterTiles(Storage(), *Map()->m_vpImages[Image], aTiles, &Ordered);
		if(Ordered && Found > BestFound)
		{
			BestImage = Image;
			BestFound = Found;
			aBestTiles = aTiles;
		}
	}
	if(BestImage < 0 || !AddTextLayer(BestImage))
		return false;
	m_aLetterTiles = aBestTiles;
	return true;
}

bool CFontTyper::AddTextLayer(int BestImage)
{
	std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
	if(!pGroup || !Map()->m_pGameLayer)
		return false;

	const CLayerTiles *pGameLayer = Map()->m_pGameLayer.get();
	std::shared_ptr<CLayerTiles> pLayer = std::make_shared<CLayerTiles>(Map(), pGameLayer->m_Width, pGameLayer->m_Height);
	str_copy(pLayer->m_aName, "Text");
	pLayer->m_Image = BestImage;
	pGroup->AddLayer(pLayer);
	const int LayerIndex = pGroup->m_vpLayers.size() - 1;
	Map()->SelectLayer(LayerIndex);
	pGroup->m_Collapse = false;
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), Map()->m_SelectedGroup, LayerIndex));
	return true;
}

bool CFontTyper::IsTypingAnalyzed() const
{
	return Map()->m_FontTyperState.m_Active && Map()->m_FontTyperState.m_Analyzed;
}

void CFontTyper::DoMapInput()
{
	if(!Ui()->MouseButtonClicked(0) || Input()->ModifierIsPressed() || Ui()->IsPopupHovered())
		return;
	if(m_TextPanelShown && Ui()->MouseInside(&m_TextPanel))
		return; // a click on the text box under the map
	if(CLineInput::GetActiveInput() == &m_TextBox)
		m_TextBox.Deactivate();
	std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(!pLayer)
		return;
	const CScreenRect Rect = Map()->SelectedGroup()->Mapping();
	const float WorldX = Rect.m_TopLeft.x + Ui()->MouseX() / Ui()->Screen()->w * Rect.Width();
	const float WorldY = Rect.m_TopLeft.y + Ui()->MouseY() / Ui()->Screen()->h * Rect.Height();
	if(Input()->ShiftIsPressed() && Map()->m_FontTyperState.m_CursorPlaced)
	{
		// the other corner of the block Ctrl+C copies
		m_SelectionEnd = ivec2(std::floor(WorldX / 32.0f), std::floor(WorldY / 32.0f));
		m_HasSelection = true;
		return;
	}
	m_HasSelection = false;
	SetAnalyzedCursor(ivec2(std::floor(WorldX / 32.0f), std::floor(WorldY / 32.0f)), pLayer);
}

void CFontTyper::TextModeOn()
{
	std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(!pLayer)
		return;
	if(pLayer->m_Image == -1)
		return;

	SetCursor();
	Map()->m_FontTyperState.m_TilesPlacedSinceActivate = 0;
	Map()->m_FontTyperState.m_Active = true;
	pLayer->m_KnownTextModeLayer = true;

	// hack to not show picker when pressing space
	Editor()->m_Dialog = DIALOG_PSEUDO_FONT_TYPER;
}

void CFontTyper::TextModeOff()
{
	if(Editor()->m_Dialog == DIALOG_PSEUDO_FONT_TYPER)
		Editor()->m_Dialog = DIALOG_NONE;
	if(Map()->m_FontTyperState.m_TilesPlacedSinceActivate)
		Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(Map(), Map()->m_SelectedGroup), "Font typer");
	Map()->m_FontTyperState.Reset();
}

void CFontTyper::SetCursor()
{
	Map()->m_FontTyperState.m_TextIndex.x = (int)(Editor()->MapView()->MouseWorldPos().x / 32);
	Map()->m_FontTyperState.m_TextIndex.y = (int)(Editor()->MapView()->MouseWorldPos().y / 32);
	m_CursorRenderTime = time_get_nanoseconds() - 501ms;
}

void CFontTyper::Render()
{
	CState &State = Map()->m_FontTyperState;
	m_TextPanelShown = false;

	if(m_ConfirmActivatePopupContext.m_Result == CUi::SConfirmPopupContext::CONFIRMED)
	{
		TextModeOn();
		m_ConfirmActivatePopupContext.Reset();
	}
	if(m_ConfirmActivatePopupContext.m_Result != CUi::SConfirmPopupContext::UNSET)
		m_ConfirmActivatePopupContext.Reset();

	if(!State.m_Active)
		return;

	if(Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE))
		TextModeOff();
	if(!State.m_Active)
		return;
	if(State.m_Analyzed)
	{
		// wait for the release, the map view must not use the button anymore
		if(Ui()->MouseButtonClicked(1))
			State.m_StopWhenReleased = true;
		if(State.m_StopWhenReleased && !Ui()->MouseButton(1))
		{
			TextModeOff();
			return;
		}
		str_format(Editor()->m_aTooltip, sizeof(Editor()->m_aTooltip), "Left click: place the cursor. Shift+click: select a block. Ctrl+C: copy the block (or the line), Ctrl+V: paste. The box under the map: write/paste text, Write puts it at the cursor, Copy reads the map text. Right click: stop. Found: %s", m_aFoundLetters);
	}
	else
		str_copy(Editor()->m_aTooltip, "Type on your keyboard to insert letters and numbers. Press Escape to end text mode.");

	std::shared_ptr<CLayerTiles> pLayer = std::static_pointer_cast<CLayerTiles>(Map()->SelectedLayerType(0, LAYERTYPE_TILES));
	if(!pLayer)
		return;

	// exit if selected layer changes
	if(State.m_pLastLayer && State.m_pLastLayer != pLayer)
	{
		TextModeOff();
		State.m_pLastLayer = pLayer;
		return;
	}
	// exit if dialog or edit box pops up
	if(Editor()->m_Dialog != DIALOG_PSEUDO_FONT_TYPER || (CLineInput::GetActiveInput() && CLineInput::GetActiveInput() != &m_TextBox))
	{
		TextModeOff();
		return;
	}
	State.m_pLastLayer = pLayer;
	State.m_TextIndex.x = std::clamp(State.m_TextIndex.x, 0, pLayer->m_Width);
	State.m_TextIndex.y = std::clamp(State.m_TextIndex.y, 0, pLayer->m_Height - 1);

	if(State.m_Analyzed)
		RenderTextPanel(pLayer);
	if(m_HasSelection && State.m_Analyzed)
	{
		// the block Ctrl+C copies
		Map()->SelectedGroup()->MapScreen();
		CUIRect Block;
		Block.x = std::min(State.m_TextIndex.x, m_SelectionEnd.x) * 32.0f;
		Block.y = std::min(State.m_TextIndex.y, m_SelectionEnd.y) * 32.0f;
		Block.w = (std::abs(State.m_TextIndex.x - m_SelectionEnd.x) + 1) * 32.0f;
		Block.h = (std::abs(State.m_TextIndex.y - m_SelectionEnd.y) + 1) * 32.0f;
		Block.Draw(ColorRGBA(0.3f, 0.6f, 1.0f, 0.3f), IGraphics::CORNER_NONE, 0.0f);
		Ui()->MapScreen();
	}

	const auto CurTime = time_get_nanoseconds();
	if((CurTime - m_CursorRenderTime) > 1s)
		m_CursorRenderTime = time_get_nanoseconds();
	if((CurTime - m_CursorRenderTime) > 500ms && (!State.m_Analyzed || State.m_CursorPlaced))
	{
		std::shared_ptr<CLayerGroup> pGroup = Map()->SelectedGroup();
		pGroup->MapScreen();
		Graphics()->WrapClamp();
		Graphics()->TextureSet(m_CursorTextTexture);
		Graphics()->QuadsBegin();
		Graphics()->SetColor(1, 1, 1, 1);
		IGraphics::CQuadItem QuadItem(State.m_TextIndex.x * 32, State.m_TextIndex.y * 32, 32.0f, 32.0f);
		Graphics()->QuadsDrawTL(&QuadItem, 1);
		Graphics()->QuadsEnd();
		Graphics()->WrapNormal();
		Ui()->MapScreen();
	}
}

bool CFontTyper::IsActive() const
{
	return Map()->m_FontTyperState.m_Active;
}
