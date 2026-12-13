// TexStudio editor toolbar extras: smooth camera, select all quads, whole map screenshot, Discord link.

#include "editor.h"

#include <base/io.h>
#include <base/time.h>
#include <base/str.h>

#include <engine/font_icons.h>
#include <engine/gfx/image_loader.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/editor/mapitems/image.h>
#include <game/editor/mapitems/layer_quads.h>
#include <game/editor/mapitems/layer_tiles.h>
#include <game/editor/shot_jpeg.h>

#include <png.h>

#include <algorithm>
#include <csetjmp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>

static constexpr const char *TOOLBAR_ORDER_FILE = "editor/toolbar_order.txt";

// the TexStudio toolbar buttons: keys 1-9, 0 press buttons 1-10, Ctrl+1-9, 0 buttons 11-20.
// Hovering a button and pressing a key moves it to that place; the order is saved.
enum
{
	TB_CIRCLE,
	TB_BUCKET,
	TB_DOODADS,
	TB_DESIGN,
	TB_BACKGROUND,
	TB_PIXELART,
	TB_LETTERS,
	TB_GORES,
	TB_BRUSHES,
	TB_COPIES,
	TB_AXIS,
	TB_CAMERA,
	TB_QUADS,
	TB_TERRAIN,
	TB_SHOT,
	TB_DRAG,
	TB_COPYAREAS,
	TB_INFO,
	TB_AUTORULE,
	TB_RACE,
	TB_GORESGEN,
	TB_SPEED,
	TB_COORDS,
	NUM_TB
};
static const char *const s_apTbNames[NUM_TB] = {"circle", "bucket", "doodads", "design", "background", "pixelart", "letters", "gores", "brushes", "copies", "axis", "camera", "quads", "terrain", "screenshot", "drag", "copyareas", "info", "autorule", "race", "goresgen", "speed", "coords"};
static const char *const s_apTbShortNames[NUM_TB] = {"Brush", "Bucket", "Doodads", "Design", "Background", "Pixel art", "Letters", "Gores parts", "Saved parts", "Copies", "Axis lock", "Smooth camera", "Quads", "Auto terrain", "Screenshot", "Drag parts", "Copy areas", "Video help", "Autorule", "Race parts", "Gores gen", "Speed parts", "Coordinates"};
static const float s_aTbWidth[NUM_TB] = {24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f}; // TexStudio: 24 (was 25) so the bottom row fits one line at 16:9
// the tools that work in selected areas: each shows its areas in its own color
// buttons that never show: Gores gen (part of Gores parts), Speed parts without the pack tools (the user's own tool)
static bool s_OwnTools = false; // pack_tools_on.txt next to texstudio.exe (only the user's copy; releases never have it)
static bool TbOff(int Button) { return Button == TB_GORESGEN || (Button == TB_SPEED && !s_OwnTools); }
static bool TbUsesAreas(int Button) { return Button == TB_DOODADS || Button == TB_BACKGROUND || Button == TB_GORES || Button == TB_DRAG || Button == TB_COPYAREAS || Button == TB_TERRAIN || Button == TB_RACE || Button == TB_GORESGEN || Button == TB_SPEED; }
static ColorRGBA TbAreaColor(int Button)
{
	switch(Button)
	{
	case TB_BACKGROUND: return ColorRGBA(0.3f, 1.0f, 0.4f, 0.25f);
	case TB_GORES: return ColorRGBA(1.0f, 0.6f, 0.1f, 0.25f);
	case TB_DRAG: return ColorRGBA(0.7f, 0.3f, 1.0f, 0.25f);
	case TB_COPYAREAS: return ColorRGBA(1.0f, 1.0f, 0.2f, 0.25f);
	case TB_TERRAIN: return ColorRGBA(1.0f, 0.4f, 0.6f, 0.25f);
	case TB_RACE: return ColorRGBA(1.0f, 0.25f, 0.2f, 0.25f);
	case TB_GORESGEN: return ColorRGBA(0.3f, 0.5f, 1.0f, 0.25f);
	case TB_SPEED: return ColorRGBA(0.55f, 0.4f, 1.0f, 0.25f);
	default: return ColorRGBA(0.2f, 0.7f, 1.0f, 0.25f); // doodads
	}
}
// the icon of each button (Font Awesome solid)
static const char *const s_apTbIcons[NUM_TB] = {
	FontIcon::CIRCLE, // circle
	FontIcon::FILL_DRIP, // bucket
	"", // doodads: tree
	"", // design: palette
	"", // background: images
	"", // pixel art: table cells
	"", // letters: font
	FontIcon::FLAG_CHECKERED, // gores parts
	FontIcon::BRUSH, // saved brushes
	"", // copies: clone
	"", // axis: arrows up down left right
	FontIcon::VIDEO, // smooth camera
	"", // quads: vector square
	"", // terrain: mountain
	FontIcon::CAMERA, // screenshot
	FontIcon::ARROWS_LEFT_RIGHT, // drag parts
	FontIcon::SQUARE_PLUS, // copy areas
	FontIcon::INFO, // video help
	"\xEF\x83\x90", // autorule: magic wand
	"\xEF\x84\xB5", // race parts: rocket
	"\xEF\x8B\x9C", // gores gen: snowflake (freeze)
	"\xEF\x83\xA7", // speed parts: bolt
	"\xEF\x81\x9B", // coordinates: crosshairs
};
// the first order (and keys 1, 2, 3...): the user's saved layout 1
static const int s_aTbDefaultOrder[NUM_TB] = {TB_BRUSHES, TB_CIRCLE, TB_BUCKET, TB_QUADS, TB_DESIGN, TB_DOODADS, TB_AXIS, TB_LETTERS, TB_BACKGROUND, TB_TERRAIN, TB_GORES, TB_CAMERA, TB_DRAG, TB_PIXELART, TB_SHOT, TB_COPYAREAS, TB_COPIES, TB_AUTORULE, TB_RACE, TB_GORESGEN, TB_SPEED, TB_COORDS, TB_INFO};
// these are drawn in the top line next to the keys button, they have no keys
static bool TbInTopLine(int Button) { return Button == TB_CAMERA || Button == TB_SHOT || Button == TB_INFO; }
// video help (the info button): -1 off, else the language (0 English, 1 Russian). While on, the buttons that have a
// video light up and a click on one opens its part of the YouTube video
static int s_InfoLang = -1;
static constexpr const char *INFO_LINKS_FILE = "editor/info_links.txt";
static std::map<std::string, std::string> s_InfoLinks; // "en circle youtube" -> link
static const char *const s_apInfoLangs[] = {"en", "ru"};

// the links file: a line per link, "en circle youtube https://..." (lines starting with # are notes). The one in the
// user's folder wins over the one that comes with TexStudio
static void LoadInfoLinks(IStorage *pStorage)
{
	s_InfoLinks.clear();
	char *pText = pStorage->ReadFileStr(INFO_LINKS_FILE, IStorage::TYPE_ALL);
	if(!pText)
		return;
	const char *pLine = pText;
	while(*pLine)
	{
		const char *pEnd = pLine;
		while(*pEnd && *pEnd != '\n')
			pEnd++;
		char aLine[1024];
		str_truncate(aLine, sizeof(aLine), pLine, pEnd - pLine);
		char aLang[8], aButton[32], aSite[16], aLink[900];
		if(aLine[0] != '#' && sscanf(aLine, "%7s %31s %15s %899s", aLang, aButton, aSite, aLink) == 4)
			s_InfoLinks[std::string(aLang) + " " + aButton + " " + aSite] = aLink;
		pLine = *pEnd ? pEnd + 1 : pEnd;
	}
	free(pText);
}

static const char *InfoLink(const char *pName, int Lang)
{
	const auto It = s_InfoLinks.find(std::string(s_apInfoLangs[std::clamp(Lang, 0, 1)]) + " " + pName + " youtube");
	return It == s_InfoLinks.end() ? nullptr : It->second.c_str();
}

static CUi::EPopupMenuFunctionResult PopupInfoLanguage(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	static int s_aLangIds[2], s_aAllIds[2];
	static const char *const s_apLabels[] = {"English", "Русский"};
	for(int l = 0; l < 2; l++)
	{
		CUIRect Button;
		View.HSplitTop(14.0f, &Button, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		if(pEditor->DoButton_Ex(&s_aLangIds[l], s_apLabels[l], 0, &Button, BUTTONFLAG_LEFT, l == 0 ? "The videos in English: then click a lit button to see its video." : "Видео на русском: затем нажмите на подсвеченную кнопку, чтобы посмотреть её видео.", IGraphics::CORNER_ALL))
		{
			s_InfoLang = l;
			LoadInfoLinks(pEditor->Storage());
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	// the full video about all buttons
	static const char *const s_apAllLabels[] = {"All buttons video", "Видео всех кнопок"};
	for(int l = 0; l < 2; l++)
	{
		CUIRect Button;
		View.HSplitTop(14.0f, &Button, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		if(pEditor->DoButton_Ex(&s_aAllIds[l], s_apAllLabels[l], 0, &Button, BUTTONFLAG_LEFT, l == 0 ? "The full video about all TexStudio buttons, in English." : "Полное видео обо всех кнопках TexStudio, на русском.", IGraphics::CORNER_ALL))
		{
			LoadInfoLinks(pEditor->Storage());
			if(const char *pLink = InfoLink("all", l))
				pEditor->Client()->ViewLink(pLink);
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

// video help on: the lit buttons (and the co-create button) open their video
bool CEditor::VideoHelpHasLink(const char *pName) const
{
	return s_InfoLang >= 0 && InfoLink(pName, s_InfoLang) != nullptr;
}

void CEditor::OpenVideoHelp(const char *pName)
{
	if(const char *pLink = InfoLink(pName, s_InfoLang))
		Client()->ViewLink(pLink);
}

static double s_TbAnimUntil = 0.0; // buttons slide only for a moment after the order changed
static double s_aTbChanged[NUM_TB] = {}; // when each button last got a new place: it shows red, then white again
static int s_aTbOrder[NUM_TB];

// a new order: the buttons that got another place flash red and slide there
static void SetToolbarOrder(const int *pNew, double Now)
{
	for(int i = 0; i < NUM_TB; i++)
		if(s_aTbOrder[i] != pNew[i])
			s_aTbChanged[pNew[i]] = Now;
	std::copy(pNew, pNew + NUM_TB, s_aTbOrder);
	s_TbAnimUntil = Now + 0.6;
}

// how red a button is: full while it slides, then back to white
static float ToolbarRed(int Button, double Now)
{
	const double Age = Now - s_aTbChanged[Button];
	if(s_aTbChanged[Button] <= 0.0 || Age < 0.0 || Age > 1.2)
		return 0.0f;
	return Age < 0.6 ? 1.0f : (float)(1.0 - (Age - 0.6) / 0.6);
}
static float s_aTbX[NUM_TB];
static bool s_TbLoaded = false, s_TbPlaced = false;
// layout: buttons removed with a right click in the edit mode ("-name" in the saved orders), dragging moves a button
static bool s_aTbHidden[NUM_TB] = {};
// the key each button was put on (0-9: 1-0, 10-19 Ctrl+, 20-29 Alt+, 30-39 Shift+); -1: the next free key in their
// order. Keys may be left free between them ("key:name:place" in the saved slots)
static constexpr int TB_KEY_PLACES = 40;
static int s_aTbKey[NUM_TB] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static constexpr const char *TOOLBAR_KEYS_FILE = "editor/toolbar_keys.txt";

static void KeysFromNames(const char *pText, int *pKeys)
{
	std::fill(pKeys, pKeys + NUM_TB, -1);
	for(int b = 0; b < NUM_TB; b++)
	{
		char aWord[64];
		str_format(aWord, sizeof(aWord), "key:%s:", s_apTbNames[b]);
		if(const char *pFound = str_find(pText, aWord))
			pKeys[b] = std::clamp(str_toint(pFound + str_length(aWord)), -1, TB_KEY_PLACES - 1);
	}
}

static void WriteKeys(IOHANDLE File, const int *pKeys)
{
	for(int b = 0; b < NUM_TB; b++)
		if(pKeys[b] >= 0)
		{
			char aWord[64];
			str_format(aWord, sizeof(aWord), " key:%s:%d", s_apTbNames[b], pKeys[b]);
			io_write(File, aWord, str_length(aWord));
		}
}

static void SaveTbKeys(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	if(IOHANDLE File = pStorage->OpenFile(TOOLBAR_KEYS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		WriteKeys(File, s_aTbKey);
		io_close(File);
	}
}

static void LoadTbKeys(IStorage *pStorage)
{
	if(IOHANDLE File = pStorage->OpenFile(TOOLBAR_KEYS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE))
	{
		char *pText = io_read_all_str(File);
		io_close(File);
		if(pText)
			KeysFromNames(pText, s_aTbKey);
		free(pText);
	}
}
static bool s_TbLayoutEdit = false;
static int s_TbDragged = -1;
static constexpr const char *TOOLBAR_HIDDEN_FILE = "editor/toolbar_hidden.txt";

static void HiddenFromNames(const char *pText, bool *pHidden)
{
	for(int b = 0; b < NUM_TB; b++)
	{
		char aWord[64];
		str_format(aWord, sizeof(aWord), "-%s", s_apTbNames[b]);
		const char *pFound = pText;
		pHidden[b] = false;
		while((pFound = str_find(pFound, aWord)))
		{
			const char End = pFound[str_length(aWord)];
			if(End == '\0' || End == ' ' || End == '\n' || End == '\r')
			{
				pHidden[b] = true;
				break;
			}
			pFound++;
		}
	}
}

static void WriteHidden(IOHANDLE File, const bool *pHidden)
{
	for(int b = 0; b < NUM_TB; b++)
		if(pHidden[b])
		{
			char aWord[64];
			str_format(aWord, sizeof(aWord), " -%s", s_apTbNames[b]);
			io_write(File, aWord, str_length(aWord));
		}
}

static void SaveHidden(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = pStorage->OpenFile(TOOLBAR_HIDDEN_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	WriteHidden(File, s_aTbHidden);
	io_close(File);
}

// by default the screenshot button is not placed: edit layout brings it back
static void DefaultHidden(bool *pHidden)
{
	std::fill(pHidden, pHidden + NUM_TB, false);
	pHidden[TB_GORESGEN] = true; // merged into Gores parts
	pHidden[TB_DRAG] = true; // drag parts: hidden until shown in the layout edit
	pHidden[TB_SHOT] = true;
}

static void LoadHidden(IStorage *pStorage)
{
	IOHANDLE File = pStorage->OpenFile(TOOLBAR_HIDDEN_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		DefaultHidden(s_aTbHidden);
	else
	{
		char *pText = io_read_all_str(File);
		io_close(File);
		if(pText)
			HiddenFromNames(pText, s_aTbHidden);
		free(pText);
	}
	s_aTbHidden[TB_GORESGEN] = true; // merged into Gores parts
}

static constexpr const char *TOOLBAR_SLOTS_FILE = "editor/toolbar_binds.txt";
static constexpr int MAX_BIND_SLOTS = 10;
static std::vector<std::vector<int>> s_vBindSlots; // saved button orders: Save adds one, right click deletes one
static CUi::SConfirmPopupContext s_ConfirmDefaultBinds;
static char s_aBindsStatus[128] = "";

// an order from button names (separated by spaces or line breaks); buttons not named go to their default place
static void OrderFromNames(char *pText, int *pOrder)
{
	int n = 0;
	bool aUsed[NUM_TB] = {};
	for(char *p = pText; *p; p++)
		if(*p == '\r' || *p == '\n' || *p == '\t')
			*p = ' ';
	char *pWord = pText;
	while(pWord && *pWord)
	{
		while(*pWord == ' ')
			pWord++;
		if(!*pWord)
			break;
		char *pEnd = strchr(pWord, ' ');
		if(pEnd)
			*pEnd = '\0';
		for(int b = 0; b < NUM_TB; b++)
			if(!aUsed[b] && str_comp(pWord, s_apTbNames[b]) == 0)
			{
				aUsed[b] = true;
				pOrder[n++] = b;
			}
		pWord = pEnd ? pEnd + 1 : nullptr;
	}
	for(int d = 0; d < NUM_TB; d++)
	{
		const int b = s_aTbDefaultOrder[d];
		if(!aUsed[b])
		{
			const int Pos = std::min(d, n);
			for(int i = n; i > Pos; i--)
				pOrder[i] = pOrder[i - 1];
			pOrder[Pos] = b;
			n++;
		}
	}
}

static void WriteOrder(IOHANDLE File, const int *pOrder, const char *pSeparator)
{
	for(int i = 0; i < NUM_TB; i++)
	{
		io_write(File, s_apTbNames[pOrder[i]], str_length(s_apTbNames[pOrder[i]]));
		io_write(File, pSeparator, str_length(pSeparator));
	}
}

static void LoadToolbarOrder(IStorage *pStorage)
{
	char *pText = nullptr;
	if(IOHANDLE File = pStorage->OpenFile(TOOLBAR_ORDER_FILE, IOFLAG_READ, IStorage::TYPE_SAVE))
	{
		pText = io_read_all_str(File);
		io_close(File);
	}
	char aEmpty[1] = "";
	OrderFromNames(pText ? pText : aEmpty, s_aTbOrder);
	free(pText);

	// the saved orders, one per line
	s_vBindSlots.clear();
	if(IOHANDLE File = pStorage->OpenFile(TOOLBAR_SLOTS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE))
	{
		char *pSlots = io_read_all_str(File);
		io_close(File);
		if(pSlots)
		{
			char *pLine = pSlots;
			while(pLine && *pLine && (int)s_vBindSlots.size() < MAX_BIND_SLOTS)
			{
				char *pEnd = strchr(pLine, '\n');
				if(pEnd)
					*pEnd = '\0';
				if(str_utf8_skip_whitespaces(pLine)[0] != '\0')
				{
					// the order, then whether each button is removed, then the key each one was put on
					std::vector<int> vOrder(3 * NUM_TB);
					bool aHidden[NUM_TB];
					int aKeys[NUM_TB];
					HiddenFromNames(pLine, aHidden);
					KeysFromNames(pLine, aKeys);
					OrderFromNames(pLine, vOrder.data());
					for(int b = 0; b < NUM_TB; b++)
					{
						vOrder[NUM_TB + b] = aHidden[b];
						vOrder[2 * NUM_TB + b] = aKeys[b];
					}
					s_vBindSlots.push_back(vOrder);
				}
				pLine = pEnd ? pEnd + 1 : nullptr;
			}
			free(pSlots);
		}
	}
	LoadHidden(pStorage);
	LoadTbKeys(pStorage);
}

static void SaveToolbarOrder(IStorage *pStorage)
{
	IOHANDLE File = pStorage->OpenFile(TOOLBAR_ORDER_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	WriteOrder(File, s_aTbOrder, "\n");
	io_close(File);
}

static void SaveBindSlots(IStorage *pStorage)
{
	IOHANDLE File = pStorage->OpenFile(TOOLBAR_SLOTS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	for(const auto &vOrder : s_vBindSlots)
	{
		WriteOrder(File, vOrder.data(), " ");
		bool aHidden[NUM_TB];
		for(int b = 0; b < NUM_TB; b++)
			aHidden[b] = vOrder.size() >= 2 * NUM_TB && vOrder[NUM_TB + b];
		WriteHidden(File, aHidden);
		if(vOrder.size() >= 3 * NUM_TB)
			WriteKeys(File, vOrder.data() + 2 * NUM_TB);
		io_write(File, "\n", 1);
	}
	io_close(File);
}

// ---- layout: moving and removing the lines (menu bar, toolbar rows, map tabs, group panel, status bar) and the
// buttons of the menu bar and toolbar ----

static constexpr const char *UI_LAYOUT_FILE_OLD = "editor/ui_layout.txt";
static constexpr const char *UI_LAYOUT_FILE = "editor/ui_layout2.txt";
static constexpr const char *UI_SLOTS_FILE = "editor/toolbar_binds_ui.txt"; // the layout of each saved slot, one line each
static const char *const s_apUiLineNames[] = {"Menu bar", "Toolbar top row", "Toolbar bottom row", "Map tabs", "Group panel", "Status bar"};
static bool s_UiLayoutLoaded = false;
static int s_UiDragLine = -1; // the line held in the edit mode
static std::set<std::string> s_UiHiddenButtons; // removed buttons, by their tooltip (or text)
static std::map<std::string, vec2> s_UiMoved; // buttons moved away from their place, by their tooltip (or text)
static std::string s_UiDragButton; // the button held in the edit mode
static vec2 s_UiDragStart;
static bool s_UiOverButton = false; // the mouse is on a button in the edit mode: it does not take the line
static std::vector<std::string> s_vSlotUi; // the layout of each saved slot ("" = saved before layouts were kept)
static float s_UiSavedWidth = -1.0f;
// the buttons drawn in the edit mode (the last frame): shift snaps a moved button to them
static std::vector<std::pair<std::string, CUIRect>> s_vUiRects, s_vUiRectsLast;

bool CEditor::LayoutEditing() const { return s_TbLayoutEdit; }

static constexpr float UI_VERT_SLOT = 25.0f; // a button and the space under it in a column along the right edge
static constexpr float UI_VERT_COLUMN = 66.0f;

// a button of a toolbar row that stands along the right edge: from its place in the row (out of the screen) to the
// next place in the column, top to bottom, then the next column to the left
// start of a frame: from the buttons of the last frame, which toolbar rows wrap and where each button goes
void CEditor::UiWrapFrame()
{
	// while a dialog (Ctrl+O / Ctrl+S) or a popup is open the rows keep their layout: what is drawn over the toolbar
	// then must never make a row switch between one row and wrapping (it did at some window sizes)
	const bool Freeze = m_Dialog != DIALOG_NONE || Ui()->IsPopupOpen();
	for(const int Line : {UI_LINE_TOOLTOP, UI_LINE_TOOLBOTTOM})
	{
		std::vector<CUIRect> vSeen;
		vSeen.swap(m_avUiWrapSeen[Line]);
		std::sort(vSeen.begin(), vSeen.end(), [](const CUIRect &a, const CUIRect &b) { return a.x < b.x; });
		const float Width = m_aUiLines[Line].w - 2.0f; // the row's right margin
		if(LayoutEditing() || UiLineRight(Line) || UiLineHidden(Line) || Width < 50.0f)
		{
			m_aUiWrap[Line] = false;
			m_aUiWrapFrames[Line] = 0;
			continue;
		}
		if(vSeen.empty())
		{
			// the row wasn't drawn last frame: keep everything as it is
			m_aUiWrapFrames[Line] = 0;
			continue;
		}
		if(Freeze)
			m_aUiWrapFrames[Line] = 0;
		if(!m_aUiWrap[Line])
		{
			if(Freeze)
				continue;
			// one row: buttons over each other or out of the line's right end = too narrow
			bool Over = false;
			for(size_t i = 0; i < vSeen.size(); i++)
				if(vSeen[i].x + vSeen[i].w > m_aUiLines[Line].x + m_aUiLines[Line].w + 0.5f ||
					(i > 0 && vSeen[i].x < vSeen[i - 1].x + vSeen[i - 1].w - 1.0f))
					Over = true;
			m_aUiWrapFrames[Line] = Over ? m_aUiWrapFrames[Line] + 1 : 0;
			if(m_aUiWrapFrames[Line] >= 30) // TexStudio: long hysteresis, rows must not flip-flop and move every button
			{
				m_aUiWrap[Line] = true;
				m_aUiWrapRows[Line] = 2;
				m_aUiWrapFrames[Line] = 0;
				m_avUiWrapPlace[Line].clear();
			}
			continue;
		}
		// wrapping: the buttons left in the row out of the screen flow first, then those at its right end
		const CUIRect Row = UiVirtualRow(Line);
		const float Middle = Row.x + Row.w / 2.0f;
		const float Start = Row.x + 2.0f;
		const float Step = UiLineHeight(Line);
		float LeftEnd = Start, RightStart = Row.x + Row.w - 2.0f;
		bool AnyRight = false;
		for(const CUIRect &R : vSeen)
		{
			if(R.Center().x < Middle)
				LeftEnd = std::max(LeftEnd, R.x + R.w);
			else
			{
				RightStart = std::min(RightStart, R.x);
				AnyRight = true;
			}
		}
		const float Need = (LeftEnd - Start) + (AnyRight ? 10.0f + (Row.x + Row.w - 2.0f - RightStart) : 0.0f);
		m_aUiWrapFrames[Line] = !Freeze && Need <= Width - 48.0f ? m_aUiWrapFrames[Line] + 1 : 0;
		if(m_aUiWrapFrames[Line] >= 30)
		{
			m_aUiWrap[Line] = false;
			m_aUiWrapFrames[Line] = 0;
			continue;
		}
		std::stable_partition(vSeen.begin(), vSeen.end(), [&](const CUIRect &R) { return R.Center().x < Middle; });
		m_avUiWrapPlace[Line].clear();
		const float Lead = vSeen.empty() ? 0.0f : std::min(vSeen[0].x - Row.x, 300.0f);
		float X = Lead, Y = 0.0f, PrevRight = 0.0f;
		int Rows = 1;
		for(size_t i = 0; i < vSeen.size(); i++)
		{
			const CUIRect &R = vSeen[i];
			float Gap = 0.0f;
			if(i > 0)
				Gap = (R.Center().x < Middle) == (vSeen[i - 1].Center().x < Middle) ? std::clamp(R.x - PrevRight, 0.0f, 20.0f) : 10.0f;
			float Left = X + Gap;
			if(Left + R.w > Width && X > Lead + 0.5f)
			{
				Rows++;
				Y += Step;
				Left = Lead;
			}
			m_avUiWrapPlace[Line].push_back({R, vec2(Left, Y + (R.y - Row.y))});
			X = Left + R.w;
			PrevRight = R.x + R.w;
		}
		m_aUiWrapRows[Line] = Rows;
	}
}

// one button of a toolbar row: kept for UiWrapFrame, and moved to its place when the row wraps
static bool UiWrapMap(CEditor *pEditor, CUIRect *pRect)
{
	// only buttons of the toolbar itself: anything else drawn over a row (file dialog, hover boxes, popups) made the
	// row switch between one row and wrapping
	if(!pEditor->m_InToolbar || pEditor->m_InPopups || pEditor->m_UiNoWrapMap)
		return false;
	const vec2 Center = pRect->Center();
	for(const int Line : {CEditor::UI_LINE_TOOLTOP, CEditor::UI_LINE_TOOLBOTTOM})
	{
		if(pEditor->UiLineRight(Line) || pEditor->UiLineHidden(Line) || pRect->w <= 0.0f)
			continue;
		std::vector<CUIRect> &vSeen = pEditor->m_avUiWrapSeen[Line];
		const auto Same = [](const CUIRect &a, const CUIRect &b) { return absolute(a.x - b.x) < 0.25f && absolute(a.w - b.w) < 0.25f && absolute(a.y - b.y) < 0.25f; };
		if(!pEditor->UiLineWraps(Line))
		{
			const CUIRect &L = pEditor->m_aUiLines[Line];
			if(Center.y >= L.y && Center.y < L.y + L.h && std::none_of(vSeen.begin(), vSeen.end(), [&](const CUIRect &R) { return Same(R, *pRect); }))
				vSeen.push_back(*pRect);
			continue;
		}
		const CUIRect Row = CEditor::UiVirtualRow(Line);
		if(Center.y < Row.y - 5.0f || Center.y > Row.y + Row.h + 5.0f)
			continue;
		if(std::none_of(vSeen.begin(), vSeen.end(), [&](const CUIRect &R) { return Same(R, *pRect); }))
			vSeen.push_back(*pRect);
		const CUIRect &L = pEditor->m_aUiLines[Line];
		// TexStudio: already wrap-mapped this frame (TexStudio buttons are mapped once for their target and
		// again when drawn): mapping again moved them every frame
		for(const auto &Place : pEditor->m_avUiWrapPlace[Line])
		{
			const CUIRect Mapped = {L.x + Place.m_Offset.x, L.y + Place.m_Offset.y, Place.m_Virtual.w, Place.m_Virtual.h};
			if(Same(Mapped, *pRect))
				return true;
		}
		vec2 Offset(std::min(pRect->x - Row.x, std::max(0.0f, L.w - 2.0f - pRect->w)), pRect->y - Row.y); // new this frame
		for(const auto &Place : pEditor->m_avUiWrapPlace[Line])
			if(Same(Place.m_Virtual, *pRect))
				Offset = Place.m_Offset;
		pRect->x = L.x + Offset.x;
		pRect->y = L.y + Offset.y;
		return true;
	}
	return false;
}

bool CEditor::UiMapVertical(CUIRect *pRect)
{
	if(UiWrapMap(this, pRect))
		return true;
	if(!m_UiRight)
		return false;
	const vec2 Center = pRect->Center();
	for(const int Line : {UI_LINE_TOOLTOP, UI_LINE_TOOLBOTTOM})
	{
		if(!UiLineRight(Line) || UiLineHidden(Line))
			continue;
		const CUIRect Row = UiVirtualRow(Line);
		if(Center.y < Row.y - 5.0f || Center.y > Row.y + Row.h + 5.0f)
			continue;
		const CUIRect &Column = m_aUiLines[Line];
		const int PerColumn = std::max(1, (int)((Column.h - 4.0f) / UI_VERT_SLOT));
		const int Index = m_aUiVertCursor[Line]++;
		const float W = std::min(pRect->w, UI_VERT_COLUMN - 4.0f);
		pRect->x = Column.x + Column.w - 2.0f - (Index / PerColumn + 1) * UI_VERT_COLUMN + (UI_VERT_COLUMN - W) / 2.0f;
		pRect->y = Column.y + 2.0f + (Index % PerColumn) * UI_VERT_SLOT;
		pRect->w = W;
		pRect->h = UI_VERT_SLOT - 3.0f;
		return true;
	}
	return false;
}

// the keys button, the support button and the updates button can be moved, not removed
static bool UiProtected(const char *pToolTip)
{
	return pToolTip && (str_startswith(pToolTip, "Button keys") || str_startswith(pToolTip, "Support TexStudio") || str_startswith(pToolTip, "Check for TexStudio updates"));
}

// buttons moved in the edit mode: kept in the line they were let go in, at that place in it (Line -1: on the map)
struct SUiPlace
{
	int m_Line;
	vec2 m_Pos;
};
static std::map<std::string, SUiPlace> s_UiPlaced;
// moved buttons drawn this frame and the last one: the ones put into the keys line (the bottom toolbar row) get the
// next keys after the TexStudio buttons; a key press clicks the button the next frame
static std::map<std::string, CUIRect> s_UiShown, s_UiShownLast;
static std::string s_UiKeyPressed;

// the name of the key of place Index: 1-9, 0, then Ctrl+, Alt+ and Shift+
static void UiKeyName(int Index, char *pBuf, int Size)
{
	static const char *const s_apRow[] = {"", "Ctrl+", "Alt+", "Shift+"};
	str_format(pBuf, Size, "%s%d", s_apRow[std::clamp(Index / 10, 0, 3)], (Index % 10 + 1) % 10);
}
static int s_UiResizeLine = -1; // the line whose height is changed in the edit mode

static bool UiLineRemoved(const CUIRect &Line) { return Line.y > -1100.0f && Line.y < -900.0f; }

// how far a held button moved: freely; with shift it goes into the line under the mouse like the buttons there (in
// the middle of the line, next to the others with the usual space), in a column along the right edge one under another
static vec2 UiDragDelta(const CUIRect &Rect, vec2 Raw, const std::string &Self, bool Shift, const CUIRect *pLines, vec2 Mouse)
{
	vec2 Delta(std::round(Raw.x), std::round(Raw.y));
	if(!Shift)
		return Delta;
	const float X = Rect.x + Delta.x, Y = Rect.y + Delta.y;
	int Line = -1;
	for(int i = 0; i < CEditor::NUM_UI_LINES; i++)
		if(i != CEditor::UI_LINE_PANEL && pLines[i].Inside(Mouse))
			Line = i;
	vec2 Snapped = Delta;
	float BestX = 25.0f, BestY = 25.0f;
	const bool Column = Line >= 0 && pLines[Line].h > pLines[Line].w;
	if(Line >= 0)
	{
		const CUIRect &L = pLines[Line];
		if(Column)
		{
			Snapped.x = L.x + (L.w - Rect.w) / 2.0f - Rect.x;
			BestX = 0.0f;
			if(absolute(L.y + 2.0f - Y) < BestY)
			{
				BestY = absolute(L.y + 2.0f - Y);
				Snapped.y = L.y + 2.0f - Rect.y;
			}
		}
		else
		{
			// a taller line holds several rows of buttons: the row nearest to the mouse
			const float Top = std::clamp((L.h - Rect.h) / 2.0f, 0.0f, 2.0f);
			const float Step = Rect.h + 4.0f;
			const int Rows = std::max(1, (int)((L.h - Top) / Step));
			const int Row = std::clamp((int)((Mouse.y - L.y - Top) / Step), 0, Rows - 1);
			Snapped.y = L.y + Top + Row * Step - Rect.y;
			BestY = 0.0f;
			if(absolute(L.x + 4.0f - X) < BestX) // the start of the line
			{
				BestX = absolute(L.x + 4.0f - X);
				Snapped.x = L.x + 4.0f - Rect.x;
			}
		}
	}
	for(const auto &[Name, Other] : s_vUiRectsLast)
	{
		if(Name == Self || (Line >= 0 && !pLines[Line].Inside(Other.Center())))
			continue;
		// in a line: next to the buttons of the same row (touching, like the grid and its settings, or with the usual
		// space), in a column with the buttons of the other rows
		const bool SameRow = Line < 0 || Column || absolute(Other.y - (Rect.y + Snapped.y)) <= Rect.h / 2.0f;
		if(Line < 0 || !Column)
		{
			const float aSameRow[] = {Other.x + Other.w, Other.x - Rect.w, Other.x + Other.w + 5.0f, Other.x - Rect.w - 5.0f, Other.x};
			const float aOtherRow[] = {Other.x, Other.x + Other.w - Rect.w};
			for(const float Cx : SameRow ? std::vector<float>(std::begin(aSameRow), std::end(aSameRow)) : std::vector<float>(std::begin(aOtherRow), std::end(aOtherRow)))
				if(absolute(Cx - X) < BestX)
				{
					BestX = absolute(Cx - X);
					Snapped.x = Cx - Rect.x;
				}
		}
		if(!SameRow)
			continue;
		if(Line < 0 || Column)
			for(const float Cy : {Other.y, Other.y + Other.h + 3.0f, Other.y - Rect.h - 3.0f})
				if(absolute(Cy - Y) < BestY)
				{
					BestY = absolute(Cy - Y);
					Snapped.y = Cy - Rect.y;
				}
	}
	// nothing near: the x position still snaps, in steps of 5 from the start of the line
	if(BestX >= 25.0f)
	{
		const float Origin = Line >= 0 ? pLines[Line].x + 4.0f : 0.0f;
		Snapped.x = Origin + std::round((X - Origin) / 5.0f) * 5.0f - Rect.x;
	}
	return Snapped;
}

bool CEditor::UiPlacedRect(const std::string &Name, CUIRect *pRect)
{
	const auto Placed = s_UiPlaced.find(Name);
	if(Placed == s_UiPlaced.end())
	{
		// moved before buttons were kept in their line: away from their place by that much
		// (those moved out of the screen, when their line changed place, stay in their place)
		const auto Moved = s_UiMoved.find(Name);
		if(Moved != s_UiMoved.end() && pRect->x + Moved->second.x >= 0.0f && pRect->y + Moved->second.y >= 0.0f &&
			pRect->x + Moved->second.x + pRect->w <= Ui()->Screen()->w && pRect->y + Moved->second.y + pRect->h <= Ui()->Screen()->h)
		{
			pRect->x += Moved->second.x;
			pRect->y += Moved->second.y;
		}
		return true;
	}
	const SUiPlace &Place = Placed->second;
	if(Place.m_Line >= 0 && Place.m_Line < NUM_UI_LINES)
	{
		const CUIRect &Line = m_aUiLines[Place.m_Line];
		if(UiLineRemoved(Line))
			return false;
		pRect->x = Line.x + Place.m_Pos.x;
		pRect->y = Line.y + Place.m_Pos.y;
	}
	else
	{
		pRect->x = Place.m_Pos.x;
		pRect->y = Place.m_Pos.y;
	}
	return true;
}

void CEditor::UiStorePlace(const std::string &Name, const CUIRect &Rect)
{
	s_UiMoved.erase(Name);
	const vec2 Center = Rect.Center();
	for(int i = 0; i < NUM_UI_LINES; i++)
		if(m_aUiLines[i].Inside(Center))
		{
			s_UiPlaced[Name] = {i, vec2(Rect.x - m_aUiLines[i].x, Rect.y - m_aUiLines[i].y)};
			return;
		}
	s_UiPlaced[Name] = {-1, vec2(Rect.x, Rect.y)};
}

float CEditor::UiLineHeight(int Line) const
{
	static const float s_aDefault[NUM_UI_LINES] = {20.0f, 26.5f, 26.5f, 24.0f, 200.0f, 16.0f};
	return m_aUiHeight[Line] > 0.0f ? m_aUiHeight[Line] : s_aDefault[Line];
}

static std::string UiLayoutLine(const CEditor *pEditor)
{
	char aBuf[96];
	str_format(aBuf, sizeof(aBuf), "other %d\thidden %d\twidth %d\tright %d", pEditor->m_UiOther, pEditor->m_UiHiddenLines, (int)pEditor->m_ToolBoxWidth, pEditor->m_UiRight);
	std::string Line = aBuf;
	for(const std::string &Name : s_UiHiddenButtons)
		Line += "\thide " + Name;
	for(const auto &[Name, Offset] : s_UiMoved)
	{
		str_format(aBuf, sizeof(aBuf), "\tmove %d %d ", (int)Offset.x, (int)Offset.y);
		Line += aBuf + Name;
	}
	for(const auto &[Name, Place] : s_UiPlaced)
	{
		str_format(aBuf, sizeof(aBuf), "\tplace %d %d %d ", Place.m_Line, (int)Place.m_Pos.x, (int)Place.m_Pos.y);
		Line += aBuf + Name;
	}
	for(int i = 0; i < CEditor::NUM_UI_LINES; i++)
		if(pEditor->m_aUiHeight[i] > 0.0f)
		{
			str_format(aBuf, sizeof(aBuf), "\theight %d %d", i, (int)pEditor->m_aUiHeight[i]);
			Line += aBuf;
		}
	return Line;
}

static void UiLayoutFromLine(CEditor *pEditor, const char *pLine)
{
	pEditor->m_UiOther = 0;
	pEditor->m_UiHiddenLines = 0;
	pEditor->m_UiRight = 0;
	s_UiHiddenButtons.clear();
	s_UiMoved.clear();
	s_UiPlaced.clear();
	std::fill(std::begin(pEditor->m_aUiHeight), std::end(pEditor->m_aUiHeight), 0.0f);
	std::string Text = pLine;
	size_t Start = 0;
	while(Start <= Text.size())
	{
		size_t End = Text.find_first_of("\t\r\n", Start);
		if(End == std::string::npos)
			End = Text.size();
		const std::string Token = Text.substr(Start, End - Start);
		int A = 0, B = 0, C = 0, Used = 0;
		if(sscanf(Token.c_str(), "place %d %d %d %n", &A, &B, &C, &Used) == 3 && Used > 0 && Used < (int)Token.size())
			s_UiPlaced[Token.substr(Used)] = {A, vec2(B, C)};
		else if(sscanf(Token.c_str(), "height %d %d", &A, &B) == 2 && A >= 0 && A < CEditor::NUM_UI_LINES)
			pEditor->m_aUiHeight[A] = std::clamp((float)B, 10.0f, 150.0f);
		else if(sscanf(Token.c_str(), "other %d", &A) == 1)
			pEditor->m_UiOther = A;
		else if(sscanf(Token.c_str(), "hidden %d", &A) == 1)
			pEditor->m_UiHiddenLines = A;
		else if(sscanf(Token.c_str(), "right %d", &A) == 1)
			pEditor->m_UiRight = A & ((1 << CEditor::UI_LINE_TOOLTOP) | (1 << CEditor::UI_LINE_TOOLBOTTOM));
		else if(sscanf(Token.c_str(), "width %d", &A) == 1)
			pEditor->m_ToolBoxWidth = std::clamp((float)A, 50.0f, 800.0f);
		else if(str_startswith(Token.c_str(), "hide ") && Token.size() > 5)
			s_UiHiddenButtons.insert(Token.substr(5));
		else if(sscanf(Token.c_str(), "move %d %d %n", &A, &B, &Used) == 2 && Used > 0 && Used < (int)Token.size())
			s_UiMoved[Token.substr(Used)] = vec2(A, B);
		Start = End + 1;
	}
	s_UiSavedWidth = pEditor->m_ToolBoxWidth;
}

void CEditor::SaveUiLayout()
{
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	if(IOHANDLE File = Storage()->OpenFile(UI_LAYOUT_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		const std::string Line = UiLayoutLine(this);
		io_write(File, Line.c_str(), Line.size());
		io_close(File);
	}
	s_UiSavedWidth = m_ToolBoxWidth;
}

static void SaveSlotUi(IStorage *pStorage)
{
	IOHANDLE File = pStorage->OpenFile(UI_SLOTS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	for(const std::string &Line : s_vSlotUi)
	{
		io_write(File, Line.c_str(), Line.size());
		io_write(File, "\n", 1);
	}
	io_close(File);
}

void CEditor::ResetUiLayout()
{
	UiLayoutFromLine(this, "");
	m_ToolBoxWidth = 100.0f;
	SaveUiLayout();
}

void CEditor::LoadUiLayout()
{
	if(s_UiLayoutLoaded)
		return;
	s_UiLayoutLoaded = true;
	if(IOHANDLE File = Storage()->OpenFile(UI_SLOTS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE))
	{
		char *pText = io_read_all_str(File);
		io_close(File);
		for(char *pLine = pText; pLine && *pLine;)
		{
			char *pEnd = strchr(pLine, '\n');
			if(pEnd)
				*pEnd = '\0';
			s_vSlotUi.emplace_back(pLine);
			pLine = pEnd ? pEnd + 1 : nullptr;
		}
		free(pText);
	}
	if(IOHANDLE File = Storage()->OpenFile(UI_LAYOUT_FILE, IOFLAG_READ, IStorage::TYPE_SAVE))
	{
		char *pText = io_read_all_str(File);
		io_close(File);
		if(pText)
			UiLayoutFromLine(this, pText);
		free(pText);
		return;
	}
	// the first layout file: the sides and the removed buttons
	IOHANDLE File = Storage()->OpenFile(UI_LAYOUT_FILE_OLD, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char *pText = io_read_all_str(File);
	io_close(File);
	for(char *pLine = pText; pLine && *pLine;)
	{
		char *pEnd = strchr(pLine, '\n');
		if(pEnd)
			*pEnd = '\0';
		int A = 0;
		if(sscanf(pLine, "toolbar_bottom %d", &A) == 1 && A)
			m_UiOther |= (1 << UI_LINE_TOOLTOP) | (1 << UI_LINE_TOOLBOTTOM);
		else if(sscanf(pLine, "tabs_bottom %d", &A) == 1 && A)
			m_UiOther |= (1 << UI_LINE_TABS);
		else if(sscanf(pLine, "panel_right %d", &A) == 1 && A)
			m_UiOther |= (1 << UI_LINE_PANEL);
		else if(str_startswith(pLine, "hide ") && pLine[5])
			s_UiHiddenButtons.insert(pLine + 5);
		pLine = pEnd ? pEnd + 1 : nullptr;
	}
	free(pText);
}

// the lines from the screen edges inward: menu bar, map tabs, toolbar top row, toolbar bottom row (each on top or at the
// bottom, in this order seen from above), then the group panel left or right, then the status bar under (or over) the
// map. Middle: the removed lines wait in the middle of the map, with their buttons (the edit mode)
void CEditor::PlaceUiPanels(CUIRect Area, int Other, int Hidden, int Right, CUIRect *pLines, CUIRect *pView, bool Middle) const
{
	const CUIRect Off = {-1000.0f, -1000.0f, 400.0f, 20.0f};
	for(int i = 0; i < NUM_UI_LINES; i++)
		pLines[i] = Off;
	float aHeight[NUM_UI_LINES];
	for(int i = 0; i < NUM_UI_LINES; i++)
		aHeight[i] = UiLineHeight(i) * (UiLineWraps(i) ? std::max(1, m_aUiWrapRows[i]) : 1);
	const int aOrder[] = {UI_LINE_MENU, UI_LINE_TABS, UI_LINE_TOOLTOP, UI_LINE_TOOLBOTTOM};
	const auto Shown = [&](int Line) { return !((Hidden >> Line) & 1) && !((Right >> Line) & 1); };
	for(const int Line : aOrder)
		if(Shown(Line) && !((Other >> Line) & 1))
			Area.HSplitTop(aHeight[Line], &pLines[Line], &Area);
	for(int k = (int)std::size(aOrder) - 1; k >= 0; k--)
		if(Shown(aOrder[k]) && ((Other >> aOrder[k]) & 1))
			Area.HSplitBottom(aHeight[aOrder[k]], &Area, &pLines[aOrder[k]]);
	// the toolbar rows standing along the right edge: as many columns of buttons as they need
	for(const int Line : {UI_LINE_TOOLTOP, UI_LINE_TOOLBOTTOM})
	{
		if(((Hidden >> Line) & 1) || !((Right >> Line) & 1))
			continue;
		const int PerColumn = std::max(1, (int)((Area.h - 4.0f) / UI_VERT_SLOT));
		const int Columns = std::max(1, (std::max(1, m_aUiVertCount[Line]) + PerColumn - 1) / PerColumn);
		Area.VSplitRight(Columns * UI_VERT_COLUMN + 4.0f, &Area, &pLines[Line]);
	}
	if(!((Hidden >> UI_LINE_PANEL) & 1))
	{
		if((Other >> UI_LINE_PANEL) & 1)
			Area.VSplitRight(m_ToolBoxWidth, &Area, &pLines[UI_LINE_PANEL]);
		else
			Area.VSplitLeft(m_ToolBoxWidth, &pLines[UI_LINE_PANEL], &Area);
	}
	if(!((Hidden >> UI_LINE_STATUS) & 1))
	{
		if((Other >> UI_LINE_STATUS) & 1)
			Area.HSplitTop(aHeight[UI_LINE_STATUS], &pLines[UI_LINE_STATUS], &Area);
		else
			Area.HSplitBottom(aHeight[UI_LINE_STATUS], &Area, &pLines[UI_LINE_STATUS]);
	}
	*pView = Area;
	if(!Middle)
		return;
	float Total = 0.0f;
	for(int i = 0; i < NUM_UI_LINES; i++)
		if((Hidden >> i) & 1)
			Total += aHeight[i] + 8.0f;
	float Y = Area.y + std::max(0.0f, (Area.h - Total) / 2.0f);
	for(int i = 0; i < NUM_UI_LINES; i++)
	{
		if(!((Hidden >> i) & 1))
			continue;
		if(i == UI_LINE_PANEL)
			pLines[i] = {Area.x + (Area.w - m_ToolBoxWidth) / 2.0f, Y, m_ToolBoxWidth, aHeight[i]};
		else
			pLines[i] = {Area.x + Area.w * 0.05f, Y, Area.w * 0.9f, aHeight[i]};
		Y += aHeight[i] + 8.0f;
	}
}

void CEditor::DoUiLayoutEdit(CUIRect Area, const CUIRect *pLines)
{
	// the group panel width (its drag bar) is kept too
	if(s_UiSavedWidth >= 0.0f && s_UiSavedWidth != m_ToolBoxWidth && !Ui()->MouseButton(0))
		SaveUiLayout();
	if(s_UiSavedWidth < 0.0f)
		s_UiSavedWidth = m_ToolBoxWidth;
	if(!Ui()->MouseButton(0))
		s_UiDragButton.clear(); // let go where the button wasn't drawn
	s_vUiRectsLast.swap(s_vUiRects);
	s_vUiRects.clear();
	s_UiShownLast.swap(s_UiShown);
	s_UiShown.clear();
	static int s_KeyPressedFrames = 0; // a key press for a button that isn't drawn anymore is dropped
	if(s_UiKeyPressed.empty())
		s_KeyPressedFrames = 0;
	else if(++s_KeyPressedFrames > 2)
		s_UiKeyPressed.clear();
	if(!s_TbLayoutEdit)
	{
		s_UiDragLine = -1;
		s_UiResizeLine = -1;
		return;
	}
	const bool OverButton = s_UiOverButton;
	s_UiOverButton = false;
	bool Free = s_UiDragLine < 0 && s_UiResizeLine < 0 && s_UiDragButton.empty() && !OverButton && !m_TexStudioToolbarHover && !Ui()->IsPopupOpen() && Ui()->HotItem() == nullptr;

	// Esc, or a right click on an empty spot (the map, not a line), ends the edit and saves it
	bool OnLine = false;
	for(int i = 0; i < NUM_UI_LINES; i++)
		OnLine = OnLine || (!UiLineHidden(i) && Ui()->MouseInside(&pLines[i]));
	if(!Ui()->IsPopupOpen() && (Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE) || (Free && !OnLine && Ui()->MouseButtonClicked(1))))
	{
		s_TbLayoutEdit = false;
		s_UiDragLine = -1;
		s_UiResizeLine = -1;
		SaveUiLayout();
		return;
	}

	// the height of a line: hold its edge toward the map and move it
	const auto InnerEdgeLow = [&](int i) {
		// true: the edge toward the map is its bottom edge (the line is on top)
		return i == UI_LINE_STATUS ? UiLineOther(i) : !UiLineOther(i);
	};
	for(int i = 0; i < NUM_UI_LINES; i++)
	{
		if(i == UI_LINE_PANEL || UiLineHidden(i) || UiLineRight(i))
			continue;
		const CUIRect &L = pLines[i];
		const float EdgeY = InnerEdgeLow(i) ? L.y + L.h : L.y;
		const CUIRect Edge = {L.x, EdgeY - 3.0f, L.w, 6.0f};
		if((Free && Ui()->MouseInside(&Edge)) || s_UiResizeLine == i)
		{
			Edge.Draw(ColorRGBA(1.0f, 0.9f, 0.3f, 0.6f), IGraphics::CORNER_NONE, 0.0f);
			m_CursorType = CURSOR_RESIZE_V;
			str_format(m_aTooltip, sizeof(m_aTooltip), "Layout: %s height %d. Hold the left button and move up or down, with shift it snaps to exactly 1 or 2 lines of buttons.", s_apUiLineNames[i], (int)UiLineHeight(i));
			if(Free && Ui()->MouseButtonClicked(0))
				s_UiResizeLine = i;
			Free = false;
		}
		if(s_UiResizeLine == i)
		{
			float Height = InnerEdgeLow(i) ? Ui()->MouseY() - L.y : L.y + L.h - Ui()->MouseY();
			if(Input()->ShiftIsPressed())
			{
				// with shift it snaps to exactly 1, 2 or more lines of buttons
				const float Saved = m_aUiHeight[i];
				m_aUiHeight[i] = 0.0f;
				const float One = UiLineHeight(i);
				m_aUiHeight[i] = Saved;
				Height = std::max(1.0f, std::round(Height / One)) * One;
				while(Height > 150.0f)
					Height -= One;
			}
			else
				Height = std::round(Height);
			m_aUiHeight[i] = std::clamp(Height, 10.0f, 150.0f);
			if(!Ui()->MouseButton(0))
			{
				s_UiResizeLine = -1;
				SaveUiLayout();
			}
		}
	}

	// each line: held by an empty spot it moves to a side, right click removes it; the removed ones are in the middle
	// (with their buttons) until they are dragged to a side
	for(int i = 0; i < NUM_UI_LINES; i++)
	{
		const bool Removed = UiLineHidden(i);
		if(Removed)
		{
			pLines[i].Draw(ColorRGBA(0.7f, 0.1f, 0.1f, 0.25f), IGraphics::CORNER_ALL, 3.0f);
			CUIRect Label = {pLines[i].x, pLines[i].y - 12.0f, pLines[i].w, 11.0f};
			char aLabel[96];
			str_format(aLabel, sizeof(aLabel), "%s (removed): hold an empty spot and drag it to a side", s_apUiLineNames[i]);
			Ui()->DoLabel(&Label, aLabel, 9.0f, TEXTALIGN_ML);
		}
		pLines[i].DrawOutline(Removed ? ColorRGBA(1.0f, 0.2f, 0.2f, 1.0f) : ColorRGBA(1.0f, 0.8f, 0.2f, i == s_UiDragLine ? 1.0f : 0.35f));
		if(!Free || !Ui()->MouseInside(&pLines[i]))
			continue;
		str_format(m_aTooltip, sizeof(m_aTooltip), "Layout: %s%s. Hold the left button on an empty spot and move it to a side%s.", s_apUiLineNames[i], Removed ? " (removed)" : "", Removed ? "" : ", right click removes it (it waits in the middle in this mode)");
		if(Ui()->MouseButtonClicked(0))
			s_UiDragLine = i;
		else if(Ui()->MouseButtonClicked(1) && !Removed)
		{
			m_UiHiddenLines |= 1 << i;
			SaveUiLayout();
		}
	}
	if(s_UiDragLine < 0)
		return;

	// it snaps to the side the mouse is on, the place shows while it is held
	const int Line = s_UiDragLine;
	int Other = m_UiOther & ~(1 << Line);
	const bool Lower = Ui()->MouseY() > Area.y + Area.h / 2.0f;
	bool OtherSide;
	if(Line == UI_LINE_PANEL)
		OtherSide = Ui()->MouseX() > Area.x + Area.w / 2.0f;
	else if(Line == UI_LINE_STATUS)
		OtherSide = !Lower;
	else
		OtherSide = Lower;
	if(OtherSide)
		Other |= 1 << Line;
	// a toolbar row taken to the right edge stands there as a column of buttons
	int Right = m_UiRight & ~(1 << Line);
	if((Line == UI_LINE_TOOLTOP || Line == UI_LINE_TOOLBOTTOM) && Ui()->MouseX() > Area.x + Area.w * 0.85f)
		Right |= 1 << Line;
	const int Hidden = m_UiHiddenLines & ~(1 << Line);
	CUIRect aNew[NUM_UI_LINES], Rest;
	PlaceUiPanels(Area, Other, Hidden, Right, aNew, &Rest, false);
	aNew[Line].Draw(ColorRGBA(1.0f, 0.8f, 0.2f, 0.35f), IGraphics::CORNER_ALL, 3.0f);
	aNew[Line].DrawOutline(ColorRGBA(1.0f, 0.9f, 0.3f, 1.0f));
	str_copy(m_aTooltip, "Layout: let go of the button to put it here.");
	if(!Ui()->MouseButton(0))
	{
		m_UiOther = Other;
		m_UiHiddenLines = Hidden;
		m_UiRight = Right;
		s_UiDragLine = -1;
		SaveUiLayout();
	}
}

static std::string LayoutButtonName(const char *pText, const char *pToolTip)
{
	std::string Name = pToolTip && pToolTip[0] ? pToolTip : (pText ? pText : "");
	for(char &c : Name)
		if(c == '\n' || c == '\r' || c == '\t')
			c = ' ';
	return Name;
}

// the buttons in the menu bar, the toolbar rows (with the mode buttons) and the status bar, and the group panel buttons
// (not the map tabs, not the TexStudio buttons that have their own layout)
int CEditor::LayoutButton(CUIRect *pRect, const char *pText, const char *pToolTip)
{
	if(m_InPopups)
		return 0;
	UiMapVertical(pRect);
	// the keys button and the updates and support button always stay on the screen: when their line is removed (or
	// they were moved out), they go to the bottom right corner
	if(UiProtected(pToolTip))
	{
		const std::string Name = LayoutButtonName(pText, pToolTip);
		if(!UiPlacedRect(Name, pRect))
			pRect->y = -1000.0f;
		const CUIRect *pScreen = Ui()->Screen();
		// the UI hidden with Tab: they hide too
		if(!m_GuiActive)
			pRect->y = -1000.0f;
		else if(pRect->x < 0.0f || pRect->y < 0.0f || pRect->x + pRect->w > pScreen->w || pRect->y + pRect->h > pScreen->h)
		{
			const bool Keys = str_startswith(pToolTip, "Button keys");
			pRect->x = pScreen->w - 4.0f - (Keys ? 52.0f : 24.0f);
			pRect->y = pScreen->h - 46.0f;
		}
		if(s_TbLayoutEdit)
		{
			s_vUiRects.emplace_back(Name, *pRect);
			return 2;
		}
		return 0;
	}
	if(!s_TbLayoutEdit && s_UiHiddenButtons.empty() && s_UiMoved.empty() && s_UiPlaced.empty())
		return 0;
	const vec2 Center = pRect->Center();
	const std::string Name = LayoutButtonName(pText, pToolTip);
	// a button moved into another line is shown there also when its own line is removed
	if(!m_UiForceLayout && !s_UiPlaced.count(Name) && !m_aUiLines[UI_LINE_MENU].Inside(Center) && !m_aUiLines[UI_LINE_TOOLTOP].Inside(Center) && !m_aUiLines[UI_LINE_TOOLBOTTOM].Inside(Center) && !m_aUiLines[UI_LINE_STATUS].Inside(Center))
		return 0;
	// moved into another line: shown there, removed with that line
	if(!UiPlacedRect(Name, pRect))
		return 1;
	if(s_TbLayoutEdit)
	{
		s_vUiRects.emplace_back(Name, *pRect);
		return 2;
	}
	if(s_UiHiddenButtons.count(Name))
		return 1;
	if(s_UiPlaced.count(Name))
	{
		s_UiShown[Name] = *pRect;
		if(s_UiKeyPressed == Name)
		{
			s_UiKeyPressed.clear();
			return 3;
		}
	}
	return 0;
}

int CEditor::LayoutButtonEdit(const CUIRect *pRect, const char *pText, const char *pToolTip)
{
	const std::string Name = LayoutButtonName(pText, pToolTip);
	const bool Protected = UiProtected(pToolTip);
	const bool Removed = s_UiHiddenButtons.count(Name) > 0 && !Protected;
	if(Removed)
		pRect->Draw(ColorRGBA(0.85f, 0.1f, 0.1f, 0.9f), IGraphics::CORNER_NONE, 0.0f);
	if(Ui()->MouseInside(pRect) && !Ui()->IsPopupOpen() && s_UiDragLine < 0 && s_UiResizeLine < 0)
	{
		s_UiOverButton = true;
		pRect->DrawOutline(ColorRGBA(1.0f, 1.0f, 0.3f, 1.0f));
		if(s_UiDragButton.empty())
		{
			if(Protected)
				str_copy(m_aTooltip, "Layout: this button stays (a click uses it), hold the left button and move it anywhere; with shift it goes into the line like the buttons there.");
			else
				str_format(m_aTooltip, sizeof(m_aTooltip), "Layout: right click %s this button, hold the left button and move it anywhere (with shift it goes into the line like the buttons there). The keys button ends the edit mode.", Removed ? "brings back" : "removes");
		}
		if(Ui()->MouseButtonClicked(1) && !Protected)
		{
			if(Removed)
				s_UiHiddenButtons.erase(Name);
			else
				s_UiHiddenButtons.insert(Name);
			SaveUiLayout();
		}
		else if(Ui()->MouseButtonClicked(0) && s_UiDragButton.empty())
		{
			s_UiDragButton = Name;
			s_UiDragStart = Ui()->MousePos();
		}
	}
	if(s_UiDragButton == Name)
	{
		const vec2 Raw = Ui()->MousePos() - s_UiDragStart;
		const vec2 Delta = UiDragDelta(*pRect, Raw, Name, Input()->ShiftIsPressed(), m_aUiLines, Ui()->MousePos());
		CUIRect Ghost = *pRect;
		Ghost.x += Delta.x;
		Ghost.y += Delta.y;
		Ghost.Draw(ColorRGBA(1.0f, 0.8f, 0.2f, 0.5f), IGraphics::CORNER_ALL, 3.0f);
		Ghost.DrawOutline(ColorRGBA(1.0f, 0.9f, 0.3f, 1.0f));
		if(!Ui()->MouseButton(0))
		{
			s_UiDragButton.clear();
			// a click without moving: the keys and support buttons are used, the others stay
			if(length(Raw) < 3.0f)
				return Protected ? 1 : 0;
			UiStorePlace(Name, Ghost);
			SaveUiLayout();
		}
	}
	return 0;
}

bool CEditor::LayoutWidget(const char *pName, const char *pLabel, CUIRect *pRect)
{
	const int Layout = LayoutButton(pRect, pName, pName);
	if(Layout == 1)
		return false;
	if(Layout == 2)
	{
		pRect->Draw(ColorRGBA(0.3f, 0.3f, 0.3f, 0.8f), IGraphics::CORNER_ALL, 3.0f);
		Ui()->DoLabel(pRect, pLabel, 8.0f, TEXTALIGN_MC);
		LayoutButtonEdit(pRect, pName, pName);
		return false;
	}
	return true;
}

CUi::EPopupMenuFunctionResult CEditor::PopupToolbarBinds(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUIRect Row, Button;

	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Button keys and layout", 10.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	View.HSplitTop(14.0f, &Row, &View);
	Row.VSplitMid(&Button, &Row, 4.0f);
	static int s_DefaultsButton = 0;
	if(pEditor->DoButton_Editor(&s_DefaultsButton, "Default buttons", 0, &Button, BUTTONFLAG_LEFT, "Bring all removed buttons back and put them in their first order, so every key is the default one again. It asks first."))
	{
		s_ConfirmDefaultBinds.Reset();
		s_ConfirmDefaultBinds.YesNoButtons();
		str_copy(s_ConfirmDefaultBinds.m_aMessage, "Bring all buttons back and reset their keys to the defaults? Are you sure?");
		pEditor->Ui()->ShowPopupConfirm(pEditor->Ui()->MouseX(), pEditor->Ui()->MouseY(), &s_ConfirmDefaultBinds);
	}
	static int s_LayoutButton = 0;
	if(pEditor->DoButton_Editor(&s_LayoutButton, "Edit layout", s_TbLayoutEdit, &Row, BUTTONFLAG_LEFT, "Edit mode: right click a button to remove it, hold the left button on one and move it to another place. Click again to finish."))
	{
		s_TbLayoutEdit = !s_TbLayoutEdit;
		s_TbDragged = -1;
		if(s_TbLayoutEdit)
			return CUi::POPUP_CLOSE_CURRENT;
	}
	View.HSplitTop(4.0f, nullptr, &View);

	// Save adds a slot, left click on a slot loads it, right click deletes it
	View.HSplitTop(14.0f, &Row, &View);
	Row.VSplitLeft(40.0f, &Button, &Row);
	Row.VSplitLeft(4.0f, nullptr, &Row);
	static int s_SaveButton = 0;
	if(pEditor->DoButton_Editor(&s_SaveButton, "Save", 0, &Button, BUTTONFLAG_LEFT, "Save the current button keys into a new slot."))
	{
		if((int)s_vBindSlots.size() >= MAX_BIND_SLOTS)
			str_format(s_aBindsStatus, sizeof(s_aBindsStatus), "All %d slots are used, delete one with a right click", MAX_BIND_SLOTS);
		else
		{
			std::vector<int> vSlot(s_aTbOrder, s_aTbOrder + NUM_TB);
			for(int b = 0; b < NUM_TB; b++)
				vSlot.push_back(s_aTbHidden[b]);
			vSlot.insert(vSlot.end(), s_aTbKey, s_aTbKey + NUM_TB);
			s_vBindSlots.push_back(vSlot);
			SaveBindSlots(pEditor->Storage());
			// the layout too: removed and moved buttons and lines
			s_vSlotUi.resize(s_vBindSlots.size() - 1);
			s_vSlotUi.push_back(UiLayoutLine(pEditor));
			SaveSlotUi(pEditor->Storage());
			str_format(s_aBindsStatus, sizeof(s_aBindsStatus), "Saved the keys into %d", (int)s_vBindSlots.size());
		}
	}
	static int s_aSlotButtons[MAX_BIND_SLOTS] = {};
	for(int i = 0; i < (int)s_vBindSlots.size(); i++)
	{
		Row.VSplitLeft(20.0f, &Button, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		char aText[8];
		str_format(aText, sizeof(aText), "%d", i + 1);
		const int Clicked = pEditor->DoButton_Editor(&s_aSlotButtons[i], aText, 0, &Button, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Left click loads these keys, right click deletes this save.");
		if(Clicked == 1)
		{
			SetToolbarOrder(s_vBindSlots[i].data(), pEditor->Client()->GlobalTime());
			SaveToolbarOrder(pEditor->Storage());
			for(int b = 0; b < NUM_TB; b++)
				s_aTbHidden[b] = (int)s_vBindSlots[i].size() >= 2 * NUM_TB && s_vBindSlots[i][NUM_TB + b];
			SaveHidden(pEditor->Storage());
			for(int b = 0; b < NUM_TB; b++)
				s_aTbKey[b] = (int)s_vBindSlots[i].size() >= 3 * NUM_TB ? s_vBindSlots[i][2 * NUM_TB + b] : -1;
			SaveTbKeys(pEditor->Storage());
			if(i < (int)s_vSlotUi.size() && !s_vSlotUi[i].empty())
			{
				UiLayoutFromLine(pEditor, s_vSlotUi[i].c_str());
				pEditor->SaveUiLayout();
			}
			str_format(s_aBindsStatus, sizeof(s_aBindsStatus), "Loaded the keys %d", i + 1);
		}
		else if(Clicked == 2)
		{
			s_vBindSlots.erase(s_vBindSlots.begin() + i);
			SaveBindSlots(pEditor->Storage());
			if(i < (int)s_vSlotUi.size())
			{
				s_vSlotUi.erase(s_vSlotUi.begin() + i);
				SaveSlotUi(pEditor->Storage());
			}
			str_format(s_aBindsStatus, sizeof(s_aBindsStatus), "Deleted the save %d", i + 1);
			break;
		}
	}
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, s_aBindsStatus, 8.0f, TEXTALIGN_ML);
	return CUi::POPUP_KEEP_OPEN;
}

void CEditor::DoToolbarBindsButton(const CUIRect &Button)
{
	static int s_BindsButton = 0;
	if(DoButton_FontIcon(&s_BindsButton, FontIcon::KEYBOARD, 0, &Button, BUTTONFLAG_LEFT, "Button keys: reset them to the defaults, or save the current keys into a slot, load a slot or delete it.", IGraphics::CORNER_ALL))
	{
		// pressed again while editing the layout: the edit ends and is saved, the menu doesn't open
		if(s_TbLayoutEdit)
		{
			s_TbLayoutEdit = false;
			SaveUiLayout();
			return;
		}
		static SPopupMenuId s_PopupBindsId;
		s_aBindsStatus[0] = '\0';
		Ui()->DoPopupMenu(&s_PopupBindsId, Button.x, Button.y + Button.h, 270.0f, 70.0f, this, PopupToolbarBinds);
		s_TbLayoutEdit = false;
	}
}

// ---- whole map screenshot: any size, made of screen-sized pieces put together ----

static constexpr const char *SHOT_SETTINGS_FILE = "editor/screenshot_settings.txt";
static constexpr long long SHOT_MAX_PIXELS = 2000000000LL; // written row by row, so only the file gets big
static constexpr int SHOT_MAX_SIDE = 100000;
static bool s_ShotOnlyArea = false;
static bool s_ShotDrawn = true; // the picture is drawn from the map data, not taken from the screen in pieces
// drawn like ddnet.org/mappreview: every group the same size around the camera moved by its parallax, groups with
// parallax 0,0 at the fixed zoom 4, no clipping, gray where nothing is drawn, tile layers without a tileset left out
static bool s_ShotPreview = true;
static constexpr int SHOT_DRAW_STRIP = 32; // rows drawn together
static bool s_ShotKeepRatio = true; // a new size gets the shape of the map
static constexpr int SHOT_MULTIPLIERS[] = {1, 2, 4, 8, 10};
static int s_ShotMultiplier = 1; // the chosen size times this
static std::vector<ivec2> s_vShotSizes = {ivec2(3840, 2160), ivec2(1920, 1080)};
static int s_ShotSize = 0;
static int s_ShotNewW = 7680, s_ShotNewH = 4320;
static bool s_ShotJpg = false;
static constexpr int SHOT_JPG_MAX_SIDE = 65535;
static int s_ShotBgZoom = 0; // how many game screens of the far background the picture shows, 0 = all of it (fit)
static bool s_ShotWindowsSize = false; // not more than the Windows Photos app can open
static constexpr int SHOT_WINDOWS_MAX_SIDE = 16384;
static bool s_ShotSettingsLoaded = false;

static void LoadShotSettings(IStorage *pStorage)
{
	s_ShotSettingsLoaded = true;
	IOHANDLE File = pStorage->OpenFile(SHOT_SETTINGS_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char *pText = io_read_all_str(File);
	io_close(File);
	if(!pText)
		return;
	std::vector<ivec2> vSizes;
	for(char *pLine = pText; pLine && *pLine;)
	{
		char *pEnd = strchr(pLine, '\n');
		if(pEnd)
			*pEnd = '\0';
		int A = 0, B = 0;
		if(sscanf(pLine, "drawn %d", &A) == 1)
			s_ShotDrawn = A != 0;
		else if(sscanf(pLine, "preview %d", &A) == 1)
			s_ShotPreview = A != 0;
		else if(sscanf(pLine, "ratio %d", &A) == 1)
			s_ShotKeepRatio = A != 0;
		else if(sscanf(pLine, "times %d", &A) == 1)
			s_ShotMultiplier = std::find(std::begin(SHOT_MULTIPLIERS), std::end(SHOT_MULTIPLIERS), A) != std::end(SHOT_MULTIPLIERS) ? A : 1;
		else if(sscanf(pLine, "area %d", &A) == 1)
			s_ShotOnlyArea = A != 0;
		else if(sscanf(pLine, "chosen %d", &A) == 1)
			s_ShotSize = A;
		else if(sscanf(pLine, "jpg %d", &A) == 1)
			s_ShotJpg = A != 0;
		else if(sscanf(pLine, "windows %d", &A) == 1)
			s_ShotWindowsSize = A != 0;
		else if(sscanf(pLine, "bgview %d", &A) == 1)
			s_ShotBgZoom = std::clamp(A, 0, 100);
		else if(sscanf(pLine, "size %d %d", &A, &B) == 2 && A > 0 && B > 0)
			vSizes.emplace_back(std::min(A, SHOT_MAX_SIDE), std::min(B, SHOT_MAX_SIDE));
		pLine = pEnd ? pEnd + 1 : nullptr;
	}
	free(pText);
	if(s_ShotPreview)
		s_ShotDrawn = true;
	s_vShotSizes = vSizes;
	s_ShotSize = std::clamp(s_ShotSize, 0, std::max(0, (int)s_vShotSizes.size() - 1));
}

static void SaveShotSettings(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = pStorage->OpenFile(SHOT_SETTINGS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char aLine[160];
	str_format(aLine, sizeof(aLine), "drawn %d\npreview %d\nratio %d\ntimes %d\narea %d\nchosen %d\njpg %d\nwindows %d\nbgview %d\n", s_ShotDrawn ? 1 : 0, s_ShotPreview ? 1 : 0, s_ShotKeepRatio ? 1 : 0, s_ShotMultiplier, s_ShotOnlyArea ? 1 : 0, s_ShotSize, s_ShotJpg ? 1 : 0, s_ShotWindowsSize ? 1 : 0, s_ShotBgZoom);
	io_write(File, aLine, str_length(aLine));
	for(const ivec2 &Size : s_vShotSizes)
	{
		str_format(aLine, sizeof(aLine), "size %d %d\n", Size.x, Size.y);
		io_write(File, aLine, str_length(aLine));
	}
	io_close(File);
}

void CEditor::DoToolbarTexStudio(CUIRect &ToolbarBottom)
{
	if(!s_TbLoaded && Storage()->FileExists("pack_tools_on.txt", IStorage::TYPE_ALL))
	{
		s_OwnTools = true;
		g_Config.m_EdPackTools = 1;
	} // the user's own tools (Speed parts) show from the start, not only after the Images tab
	if(!s_TbLoaded)
	{
		LoadToolbarOrder(Storage());
		s_TbLoaded = true;
	}

	// "Default keys" asked: yes puts the buttons back in their first order
	if(s_ConfirmDefaultBinds.m_Result == CUi::SConfirmPopupContext::CONFIRMED)
	{
		SetToolbarOrder(s_aTbDefaultOrder, Client()->GlobalTime());
		SaveToolbarOrder(Storage());
		DefaultHidden(s_aTbHidden);
		std::fill(std::begin(s_aTbKey), std::end(s_aTbKey), -1);
		SaveTbKeys(Storage());
		SaveHidden(Storage());
		ResetUiLayout();
		str_copy(s_aBindsStatus, "All buttons and lines are back in their places with their default keys");
	}
	if(s_ConfirmDefaultBinds.m_Result != CUi::SConfirmPopupContext::UNSET)
		s_ConfirmDefaultBinds.Reset();

	// where each button belongs now
	CUIRect aTarget[NUM_TB];
	for(int i = 0; i < NUM_TB; i++)
	{
		const int b = s_aTbOrder[i];
		if((s_aTbHidden[b] && !s_TbLayoutEdit) || TbOff(b)) // Gores gen is part of Gores parts now (user, 2026-12-01)
		{
			// removed: no place, no key
			aTarget[b] = CUIRect{-10000.0f, -10000.0f, 0.0f, 0.0f};
			continue;
		}
		if(TbInTopLine(b))
		{
			aTarget[b] = b == TB_CAMERA ? m_TbCameraRect : b == TB_SHOT ? m_TbShotRect : m_TbInfoRect;
			continue;
		}
		ToolbarBottom.VSplitLeft(s_aTbWidth[b], &aTarget[b], &ToolbarBottom);
		ToolbarBottom.VSplitLeft(4.0f, nullptr, &ToolbarBottom); // TexStudio: 4, not 5, so the bottom row fits one line at 1920x1080/2560x1440 (UI width 1066.7)
	}
	// the row stands along the right edge: each button to its place in the column, in their order
	for(int i = 0; i < NUM_TB; i++)
		UiMapVertical(&aTarget[s_aTbOrder[i]]);
	// moved in the edit mode: in the line they were let go in (removed with that line)
	for(int b = 0; b < NUM_TB; b++)
		if(aTarget[b].w > 0.0f && !UiPlacedRect(std::string("tb:") + s_apTbNames[b], &aTarget[b]))
			aTarget[b] = CUIRect{-10000.0f, -10000.0f, 0.0f, 0.0f};

	// TexStudio: buttons stand still at their place (no slide/lift animation: it looked like every
	// button was moving and bugging, and the moving rects fed the wrap detection)
	CUIRect aRect[NUM_TB];
	int Hovered = -1;
	for(int b = 0; b < NUM_TB; b++)
	{
		s_aTbX[b] = aTarget[b].x;
		aRect[b] = aTarget[b];
		// not through an open popup lying over the button (e.g. the animation settings over saved parts)
		if(Ui()->MouseInside(&aTarget[b]) && !Ui()->IsPopupHovered())
			Hovered = b;
	}
	s_TbPlaced = true;
	m_TexStudioToolbarHover = Hovered >= 0;
	// the keys stay shown while the mouse is between the buttons too
	int FirstBottom = -1, LastBottom = -1;
	for(int i = 0; i < NUM_TB; i++)
		if(!TbInTopLine(s_aTbOrder[i]) && !TbOff(s_aTbOrder[i]) && (!s_aTbHidden[s_aTbOrder[i]] || s_TbLayoutEdit))
		{
			if(FirstBottom < 0)
				FirstBottom = s_aTbOrder[i];
			LastBottom = s_aTbOrder[i];
		}
	CUIRect Bar = FirstBottom >= 0 ? aTarget[FirstBottom] : CUIRect{-10000.0f, -10000.0f, 0.0f, 0.0f};
	if(FirstBottom >= 0)
		Bar.w = aTarget[LastBottom].x + aTarget[LastBottom].w - Bar.x;
	Bar.y -= 12.0f; // and on the key labels above them
	Bar.h += 12.0f;
	const bool InBar = Ui()->MouseInside(&Bar) && !Ui()->IsPopupHovered();
	// smooth camera and screenshot in the top line have no keys, hovering them shows no key labels
	if(Hovered >= 0 && TbInTopLine(Hovered))
		Hovered = -1;

	// number keys: the bottom buttons from left to right
	std::vector<int> vKeyed;
	for(int i = 0; i < NUM_TB; i++)
		if(!TbInTopLine(s_aTbOrder[i]) && !s_aTbHidden[s_aTbOrder[i]])
			vKeyed.push_back(s_aTbOrder[i]);
	// the key of each button: the one it was put on, else the next free one in their order (only the TexStudio
	// buttons have keys, not the other buttons moved into this line)
	int aPlaceOf[NUM_TB], aAt[TB_KEY_PLACES];
	std::fill(std::begin(aPlaceOf), std::end(aPlaceOf), -1);
	std::fill(std::begin(aAt), std::end(aAt), -1);
	for(const int b : vKeyed)
		if(s_aTbKey[b] >= 0 && s_aTbKey[b] < TB_KEY_PLACES && aAt[s_aTbKey[b]] < 0)
		{
			aAt[s_aTbKey[b]] = b;
			aPlaceOf[b] = s_aTbKey[b];
		}
	int NextFree = 0;
	for(const int b : vKeyed)
	{
		if(aPlaceOf[b] >= 0)
			continue;
		while(NextFree < TB_KEY_PLACES && aAt[NextFree] >= 0)
			NextFree++;
		if(NextFree >= TB_KEY_PLACES)
			break;
		aAt[NextFree] = b;
		aPlaceOf[b] = NextFree;
	}
	// no empty keys between buttons: in each row (no modifier, Ctrl, Alt, Shift) the buttons take the keys from 1 on
	// in the order of their keys (buttons on 1 and 9 are on 1 and 2)
	for(int Row = 0; Row < TB_KEY_PLACES / 10; Row++)
	{
		int Next = Row * 10;
		for(int Place = Row * 10; Place < Row * 10 + 10; Place++)
		{
			const int b = aAt[Place];
			if(b < 0)
				continue;
			aAt[Place] = -1;
			aAt[Next] = b;
			aPlaceOf[b] = Next++;
		}
	}

	// Alt + right click cancels the tool in use (Alt alone does nothing), twice quickly also deselects the
	// selected areas
	const bool AltNow = Input()->KeyIsPressed(KEY_LALT) || Input()->KeyIsPressed(KEY_RALT);
	const bool AltTapped = AltNow && Ui()->MouseButtonClicked(1);
	if(AltTapped && CLineInput::GetActiveInput() == nullptr)
	{
		static double s_LastAlt = -1.0;
		m_SavedBrushesOn = false; // the number keys go back to the toolbar buttons
		const double AltTime = Client()->GlobalTime();
		if(m_CircleBrushEnabled)
		{
			m_CircleBrushEnabled = false;
			SaveCircleBrush();
		}
		m_BucketEnabled = false;
		m_BrushCopiesMode = false;
		m_DoodadTool.m_SelectingArea = false;
		m_DoodadTool.m_DrawingPath = false;
		m_TerrainSelecting = false;
		if(m_Dialog == DIALOG_PSEUDO_FONT_TYPER)
			m_Dialog = DIALOG_NONE; // the font typer stops itself
		Ui()->ClosePopupMenus();
		if(s_LastAlt >= 0.0 && AltTime - s_LastAlt < 0.4)
		{
			m_DoodadTool.m_vAreas.clear();
			m_DoodadTool.m_vPaths.clear();
			m_DoodadTool.Save();
			ClearAutoTerrainAreas();
			s_LastAlt = -1.0;
		}
		else
			s_LastAlt = AltTime;
	}
	bool aPressed[NUM_TB] = {};
	// with a button's menu open, clicking another button (or its key) closes the menu and opens that button;
	// the same button only closes it
	static int s_PopupOwner = -1;
	const bool PopupOpenBefore = Ui()->IsPopupOpen();
	if(!PopupOpenBefore)
		s_PopupOwner = -1;
	int SwitchTo = -1;
	// a click in the popup itself never counts for a button behind it
	if(PopupOpenBefore && Ui()->MouseButtonClicked(0) && !Ui()->IsPopupHovered())
		for(int b = 0; b < NUM_TB; b++)
			if(Ui()->MouseInside(&aTarget[b]))
				SwitchTo = b;
	if(m_Dialog == DIALOG_NONE && CLineInput::GetActiveInput() == nullptr && !m_FontTyper.IsActive() && !m_FontTyper.IsTypingAnalyzed())
	{
		for(int Key = KEY_1; Key <= KEY_0; Key++)
		{
			if(!Input()->KeyPress(Key))
				continue;
			const int Place = (Key - KEY_1) + 10 * KeyRowOfModifiers();
			if(Place >= TB_KEY_PLACES)
				continue;
			if(Hovered >= 0 && aPlaceOf[Hovered] >= 0)
			{
				// the hovered button goes on that key, any key, free or not (the button there gets its old key); the
				// others keep their keys
				if(aPlaceOf[Hovered] != Place)
				{
					for(const int b : vKeyed)
						s_aTbKey[b] = aPlaceOf[b];
					if(aAt[Place] >= 0)
						s_aTbKey[aAt[Place]] = aPlaceOf[Hovered];
					s_aTbKey[Hovered] = Place;
					SaveTbKeys(Storage());
					// the buttons also change places: the keyed buttons stand in the order of their keys
					std::vector<int> vSlots, vButtons;
					for(int i = 0; i < NUM_TB; i++)
						if(std::find(vKeyed.begin(), vKeyed.end(), s_aTbOrder[i]) != vKeyed.end())
						{
							vSlots.push_back(i);
							vButtons.push_back(s_aTbOrder[i]);
						}
					std::stable_sort(vButtons.begin(), vButtons.end(), [](int A, int B) { return s_aTbKey[A] < s_aTbKey[B]; });
					for(size_t i = 0; i < vSlots.size(); i++)
						s_aTbOrder[vSlots[i]] = vButtons[i];
					SaveToolbarOrder(Storage());
					s_aTbChanged[Hovered] = Client()->GlobalTime();
					if(aAt[Place] >= 0)
						s_aTbChanged[aAt[Place]] = Client()->GlobalTime();
					s_TbAnimUntil = Client()->GlobalTime() + 0.6;
				}
			}
			else if(!m_SavedBrushesOn && aAt[Place] >= 0) // while the brush bar is on, the keys take brushes
			{
				if(PopupOpenBefore)
				{
					if(s_PopupOwner >= 0) // other menus (confirmations, layer menus) keep the number keys away
						SwitchTo = aAt[Place];
				}
				else
					aPressed[aAt[Place]] = true;
			}
		}
	}
	if(SwitchTo >= 0)
	{
		Ui()->ClosePopupMenus();
		if(SwitchTo != s_PopupOwner)
			aPressed[SwitchTo] = true;
		s_PopupOwner = -1;
	}
	// video help: the keys use no tools, Esc ends it
	if(s_InfoLang >= 0)
	{
		std::fill(std::begin(aPressed), std::end(aPressed), false);
		if(Input()->KeyPress(KEY_ESCAPE) && !Ui()->IsPopupOpen())
			s_InfoLang = -1;
	}
	int KeyButton = -1;
	for(int b = 0; b < NUM_TB; b++)
		if(aPressed[b])
			KeyButton = b;

	// the area tools all work the same: their button (or key) starts selecting areas when none are selected,
	// else it opens the tool; finishing the selection (right click away from the areas, or the button again)
	// opens the tool. Each tool shows the areas in its own color.
	static int s_AreaTool = -1;
	static bool s_WasSelecting = false;
	// each selection tool has its own areas: going to another one, the areas selected with the last one disappear
	static int s_AreaOwner = -1;
	if(s_AreaTool >= 0 && TbUsesAreas(s_AreaTool) && s_AreaTool != s_AreaOwner)
	{
		if(s_AreaOwner >= 0 && !m_DoodadTool.m_vAreas.empty())
		{
			m_DoodadTool.m_vAreas.clear();
			m_DoodadTool.Save();
		}
		s_AreaOwner = s_AreaTool;
	}
	// the gores way drawing ended by switching to something else (not by generating): the drawn way is removed
	static bool s_WasDrawingPath = false;
	if(m_DoodadTool.m_DrawingPath && !s_WasDrawingPath)
	{
		m_DoodadTool.m_PathGenerated = false;
		m_DoodadTool.m_GoresActive = true;
	}
	else if(!m_DoodadTool.m_DrawingPath && s_WasDrawingPath && !m_DoodadTool.m_PathGenerated)
		m_DoodadTool.CancelPath();
	// another tool chosen (its button or key) after drawing, also after generating: the drawn way is removed
	// (the race / speed buttons open their window over the drawn way: it stays)
	const auto KeepsWay = [](int b) { return b == TB_GORES || b == TB_AXIS || b == TB_RACE || b == TB_GORESGEN || b == TB_SPEED; };
	const bool OtherTool = (KeyButton >= 0 && !KeepsWay(KeyButton)) ||
			       (Hovered >= 0 && !KeepsWay(Hovered) && Ui()->MouseButtonClicked(0));
	if(OtherTool && m_DoodadTool.m_GoresActive)
		m_DoodadTool.CancelPath();
	s_WasDrawingPath = m_DoodadTool.m_DrawingPath;
	const auto OpenAreaTool = [&](int b) {
		const float X = aTarget[b].x, Y = aTarget[b].y + aTarget[b].h;
		switch(b)
		{
		case TB_DOODADS: OpenDoodads(X, Y); break;
		case TB_BACKGROUND: OpenBackground(X, Y); break;
		case TB_GORES: OpenGoresParts(X, Y); break;
		case TB_DRAG: OpenDragParts(X, Y); break;
		case TB_COPYAREAS: CopyAreasToBrush(); break;
		case TB_TERRAIN: OpenAutoTerrain(X, Y); break;
		case TB_RACE:
			SetRaceKind(0);
			OpenRaceParts(X, Y);
			break;
		case TB_GORESGEN:
			SetRaceKind(1);
			OpenRaceParts(X, Y);
			break;
		case TB_SPEED:
			SetRaceKind(2);
			OpenRaceParts(X, Y);
			break;
		}
	};
	// a button is red while its tool is on, and only then the tool works
	const auto AreaActive = [&](int b) {
		return s_AreaTool == b && (m_DoodadTool.m_SelectingArea || m_DoodadTool.m_DrawingPath || !m_DoodadTool.m_vAreas.empty() ||
						  ((b == TB_GORES || b == TB_DRAG) && !m_DoodadTool.m_vPaths.empty()) || Ui()->IsPopupOpen());
	};
	const auto PopupOwned = [&](int b) { return Ui()->IsPopupOpen() && s_PopupOwner == b; };
	// right click on a button turns its tool off
	const auto TurnOff = [&](int b) {
		if(PopupOwned(b) || (TbUsesAreas(b) && s_AreaTool == b && Ui()->IsPopupOpen()))
			Ui()->ClosePopupMenus();
		if(TbUsesAreas(b))
		{
			if(s_AreaTool == b || s_AreaOwner == b)
			{
				m_DoodadTool.m_SelectingArea = false;
				m_DoodadTool.m_DrawingPath = false;
				if(!m_DoodadTool.m_vPaths.empty())
					m_DoodadTool.PushPathUndo();
				m_DoodadTool.m_vAreas.clear();
				m_DoodadTool.m_vPaths.clear();
				m_DoodadTool.Save();
				s_AreaTool = -1;
				s_AreaOwner = -1;
			}
			return;
		}
		switch(b)
		{
		case TB_CIRCLE:
			if(m_CircleBrushEnabled)
			{
				m_CircleBrushEnabled = false;
				SaveCircleBrush();
			}
			break;
		case TB_BUCKET: m_BucketEnabled = false; break;
		case TB_BRUSHES: m_SavedBrushesOn = false; break;
		case TB_COPIES: m_BrushCopiesMode = false; break;
		case TB_AXIS: m_AxisLockOn = false; break;
		case TB_COORDS: m_CoordsOn = false; break;
		case TB_CAMERA: g_Config.m_EdSmoothCamera = 0; break;
		case TB_INFO: s_InfoLang = -1; break;
		case TB_LETTERS:
			if(m_FontTyper.IsTypingAnalyzed())
				m_FontTyper.AnalyzeTileset(); // turns the typing off
			break;
		default: break;
		}
	};
	const auto AreaToolPressed = [&](int b) {
		if(s_AreaOwner >= 0 && s_AreaOwner != b && !m_DoodadTool.m_vAreas.empty())
		{
			// the areas of another tool disappear first, so this one starts selecting its own
			m_DoodadTool.m_vAreas.clear();
			m_DoodadTool.Save();
		}
		s_AreaOwner = b;
		s_AreaTool = b;
		m_DoodadTool.m_AreaColor = TbAreaColor(b);
		if(m_DoodadTool.m_SelectingArea)
		{
			m_DoodadTool.m_SelectingArea = false; // finished: the tool opens
			OpenAreaTool(b);
		}
		else if(m_DoodadTool.m_vAreas.empty())
		{
			m_DoodadTool.m_SelectingArea = true;
			m_DoodadTool.m_DrawingPath = false;
		}
		else
			OpenAreaTool(b);
	};
	// another button (or its key) while areas are selected or being selected: the old areas disappear and their
	// selecting stops, for every tool (axis lock keeps them)
	const int ChosenTool = KeyButton >= 0 ? KeyButton : (Hovered >= 0 && !s_aTbHidden[Hovered] && !s_TbLayoutEdit && Ui()->MouseButtonClicked(0) ? Hovered : -1);
	if(ChosenTool >= 0 && ChosenTool != s_AreaTool && ChosenTool != TB_AXIS && (m_DoodadTool.m_SelectingArea || m_DoodadTool.m_DrawingPath || !m_DoodadTool.m_vAreas.empty()))
	{
		// the previous area tool goes off, the new one comes on
		m_DoodadTool.m_SelectingArea = false;
		m_DoodadTool.m_DrawingPath = false;
		if(!m_DoodadTool.m_vAreas.empty())
		{
			m_DoodadTool.m_vAreas.clear();
			m_DoodadTool.Save();
		}
		s_AreaTool = -1;
		s_AreaOwner = -1;
	}
	if(AltTapped)
		s_AreaTool = -1;
	// while selecting, a right click makes the drag parts in all areas, or ends copy areas (which copies them all)
	m_DoodadTool.m_AreaRightClick = s_AreaTool == TB_DRAG ? 1 : s_AreaTool == TB_COPYAREAS ? 2 : s_AreaTool == TB_TERRAIN ? 3 : s_AreaTool == TB_DOODADS ? 4 : (s_AreaTool == TB_RACE || s_AreaTool == TB_GORESGEN || s_AreaTool == TB_SPEED) ? 5 : 0;
	if(s_AreaTool == TB_RACE || s_AreaTool == TB_GORESGEN || s_AreaTool == TB_SPEED)
		SetRaceKind(s_AreaTool == TB_GORESGEN ? 1 : s_AreaTool == TB_SPEED ? 2 : 0); // a right click on the map makes this kind
	if(!Ui()->MouseButton(1))
		m_DoodadTool.m_RightHeldAfterCopy = false;
	if(s_WasSelecting && !m_DoodadTool.m_SelectingArea && s_AreaTool >= 0 && TbUsesAreas(s_AreaTool))
		OpenAreaTool(s_AreaTool);

	char aaTip[NUM_TB][1024];
	for(int b = 0; b < NUM_TB; b++)
	{
		static const char *const s_apTips[NUM_TB] = {
			"Brush (circular selection): left click turns it on (with the size menu) or off, right click turns it off. Hold it and move the mouse left or right to change the size, with shift slower.",
			"Bucket: with a brush, a click fills the clicked block and the same blocks touching it.",
			"Doodads: place the objects of the chosen map randomly on the floor, walls and ceiling in the selected areas. While selecting: drag selects, shift+drag deselects, a right click on the map places them in all selected areas.",
			"Design: make the hook, unhook and freeze tile layers from the game layer with the automapper of the tilesets you choose, in colors you choose.",
			"Background: copy the selected groups of the chosen map into the selected areas.",
			"Import an image and make pixel art from it, with quads or with blocks of your tilesets.",
			"Find the letters in the tileset of the selected layer and write with your keyboard. Left click places the cursor, right click stops.",
			"Gores parts: a click (or its key) starts drawing the way, a second click opens the window with the settings. Its key again or a right click on the map generates the parts along the way (Esc or holding the right button removes the drawn way, Ctrl+Z takes back each drawing). Right click on this button deselects the areas and removes the drawn ways (Ctrl+Z brings them back).",
			"Saved parts: shows the bar of slots. Hold it 1 second: the brush becomes only its middle block. + saves the current brush (all its layers), a click on a slot takes it, a right click deletes it. While it is on, keys 1-9, 0 (and with Ctrl, Shift or Ctrl+Shift) take the part saved there, or save the current brush there when the slot is empty.",
			"Brush copies: the first click (or its key) turns it on, a click while on opens the menu, right click turns it off. While on: place the brush, hold Shift and move the mouse: the copies from the last object show with the gap, a click places them (the mouse wheel changes how many, letting go of Shift cancels; with axis lock on they go only along X or Y). In the menu, right after placing copies, it changes their number and gap (the first object stays).",
			"Axis lock: while on, each brush stroke goes only along X or only along Y (the way you move first), like holding Alt.",
			"Smooth camera movement: moving the camera (mouse, W A S D) glides instead of jumping.",
			"Select all quads of the selected quad layer: a click shows the menu (all quads, all quads and their corners, only the corners), the key goes to the next one each press. With several quad layers selected, all their quads are selected and a drag moves them all.",
			"Auto terrain: the first press selects areas (drag selects, shift+drag deselects, a right click on the map generates in all of them), pressing again opens the window that fills them with a pattern like the one next to them, in the selected layers and groups. Right click turns it off.",
			"Take a screenshot of the whole map (or of the selected area), without the game layers and sounds, in the size you choose with a right click. It is saved in the screenshots folder.",
			"Drag parts: generate drag parts like dragpart.map in the selected areas: the dragger runs on the stepping ceiling, the frozen tee is in the pool under it (evil teles, windows, platforms, stoppers), each part ends in a shaft and a hole into the next part, with a time checkpoint at the start and end of each part. While selecting: drag selects, shift+drag deselects, a right click on the map makes the parts in all selected areas. Right click on this button deselects the areas and removes the drawn ways.",
			"Copy areas: the first click (or key) starts selecting areas (drag selects, shift+drag deselects), a right click on the map or the next click copies the selected areas of all selected layers and groups (tiles, game layer and quads) into the brush. Right click on this button deselects the areas.",
			"Video help: a click turns it on, all buttons light up: yellow ones (also Co-create) have a video, a click on one opens it; blue ones have no video yet. Hovering a button shows what it does and how to put it on a key. A right click on this button picks the language or the video about all buttons. This button again, a right click anywhere or Esc ends it.",
			"Autorule: opens a menu: New template, or Edit / Delete a saved set. New template makes group \"Autorule\" with a grass_main template and an empty layer; pick your tileset for that layer and draw your tiles on the same places. The next press makes the automapper rules for your tileset (editor/automap/<tileset>.rules, a new set each time, or the edited set again) and deletes the template and grass_main.",
			"Race parts: the first press selects areas (drag selects, shift+drag deselects), pressing again opens the window that turns each area into a closed rocket race course: the outline becomes the wall, the way goes from one end of the shape to the other (grenade boosts, shoot under, double grenade, hook swings, landings), checked with the game's own physics so it can be finished. Ctrl+Z undoes it. Right click turns it off.",
			"Gores gen: like Race parts, for gores. The first press starts drawing the way and opens the window (or select areas there); a right click on the map makes the course: tunnels with freeze along the walls and unhook parts, played with hook, jumps and falls only and checked with the game's own physics (the tee never touches the freeze). Its own settings and presets, and Rules from a map: measure a map (this one or a file) and make new parts like it. Ctrl+Z undoes it. Right click turns it off.",
			"Speed parts (your own tool, with the pack tools): the first press starts drawing the way and opens the window. Draw from where the tee starts standing to the end; a right click on the map builds a speed course along it like the Celeste room: voids (freeze, no gravity, speedup), up voids, bounce pads, refill orbs and spiky islands, placed where the tee really flies and checked with timing slack for every jump. The looks are copied from the same pieces already in the map. Ctrl+Z undoes it. Right click turns it off.",
			"Coordinates: while on, Ctrl+C copies the tile position under the mouse as text (like \"696 77\") to paste anywhere, and Ctrl+V with such a position in the clipboard moves the camera there. Off: Ctrl+C / Ctrl+V work as before."};
		// the key shows over the button while hovering; how to put a button on a key is told only while video
		// help is on (rebinding works always)
		if(s_InfoLang >= 0 && b != TB_INFO)
			str_format(aaTip[b], sizeof(aaTip[b]), "%s To put it on a key: hover the button and press 1-0 (also with Ctrl, Alt or Shift).", s_apTips[b]);
		else
			str_copy(aaTip[b], s_apTips[b]);
	}

	static int s_aTbIds[NUM_TB] = {};

	// layout edit mode: the buttons only show their names; right click removes (or brings back) one,
	// holding the left button on one and letting go on another place moves it there
	if(s_TbLayoutEdit)
	{
		static int s_aEditIds[NUM_TB] = {};
		int Under = -1;
		for(int b = 0; b < NUM_TB; b++)
		{
			if(aTarget[b].w <= 0.0f)
				continue;
			if(Ui()->MouseInside(&aTarget[b]) && !Ui()->IsPopupHovered())
				Under = b;
			const bool Removed = s_aTbHidden[b];
			const ColorRGBA Color = b == s_TbDragged ? ColorRGBA(1.0f, 0.8f, 0.2f, 0.7f) : Removed ? ColorRGBA(0.85f, 0.1f, 0.1f, 0.9f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.5f);
			aTarget[b].Draw(Color, IGraphics::CORNER_ALL, 3.0f);
			// the same icon as outside the edit mode
			const char *const *s_apIcons = s_apTbIcons;
			if(s_apIcons[b])
			{
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING);
				Ui()->DoLabel(&aTarget[b], s_apIcons[b], 10.0f, TEXTALIGN_MC);
				TextRender()->SetRenderFlags(0);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
			}
			else
				Ui()->DoLabel(&aTarget[b], b == TB_COPIES ? "×N" : "X|Y", 10.0f, TEXTALIGN_MC);
			s_vUiRects.emplace_back(std::string("tb:") + s_apTbNames[b], aTarget[b]); // shift snaps other buttons to it
			const int Clicked = Ui()->DoButtonLogic(&s_aEditIds[b], 0, &aTarget[b], BUTTONFLAG_RIGHT);
			if(Clicked == 2 && s_TbDragged < 0)
			{
				s_aTbHidden[b] = !s_aTbHidden[b];
				SaveHidden(Storage());
			}
			if(Ui()->HotItem() == &s_aEditIds[b])
				str_format(m_aTooltip, sizeof(m_aTooltip), "Layout: %s%s. %s, hold the left button and move it to another place. The keys button ends the edit mode.", s_apTbNames[b], Removed ? " (removed)" : "", Removed ? "Click or right click brings it back" : "Right click removes it");
		}
		static vec2 s_TbDragStart;
		if(Ui()->MouseButtonClicked(0) && Under >= 0)
		{
			s_TbDragged = Under;
			s_TbDragStart = Ui()->MousePos();
		}
		if(s_TbDragged >= 0)
		{
			// where it goes shows while it is held
			// on another button: it takes that place; anywhere else: it moves there (with shift it snaps to the others)
			const vec2 Delta = UiDragDelta(aTarget[s_TbDragged], Ui()->MousePos() - s_TbDragStart, std::string("tb:") + s_apTbNames[s_TbDragged], Input()->ShiftIsPressed(), m_aUiLines, Ui()->MousePos());
			const bool OnOther = Under >= 0 && Under != s_TbDragged && TbInTopLine(Under) == TbInTopLine(s_TbDragged);
			CUIRect Ghost = aTarget[s_TbDragged];
			Ghost.x += Delta.x;
			Ghost.y += Delta.y;
			if(!OnOther)
				Ghost.Draw(ColorRGBA(1.0f, 0.8f, 0.2f, 0.5f), IGraphics::CORNER_ALL, 3.0f);
			else
				aTarget[Under].DrawOutline(ColorRGBA(1.0f, 1.0f, 0.3f, 1.0f));
			if(!Ui()->MouseButton(0))
			{
				const std::string Key = std::string("tb:") + s_apTbNames[s_TbDragged];
				// a removed button clicked without moving it comes back
				if(s_aTbHidden[s_TbDragged] && !OnOther && distance(Ui()->MousePos(), s_TbDragStart) < 3.0f)
				{
					s_aTbHidden[s_TbDragged] = false;
					SaveHidden(Storage());
				}
				else if(!OnOther && (Delta.x != 0.0f || Delta.y != 0.0f))
				{
					UiStorePlace(Key, Ghost);
					SaveUiLayout();
				}
				// both in the same line: the dragged button takes that place, the others move up
				if(OnOther)
				{
					if(s_UiMoved.erase(Key) + s_UiPlaced.erase(Key))
						SaveUiLayout();
					std::vector<int> vOrder(s_aTbOrder, s_aTbOrder + NUM_TB);
					vOrder.erase(std::find(vOrder.begin(), vOrder.end(), s_TbDragged));
					const auto To = std::find(vOrder.begin(), vOrder.end(), Under);
					const bool After = std::find(s_aTbOrder, s_aTbOrder + NUM_TB, s_TbDragged) < std::find(s_aTbOrder, s_aTbOrder + NUM_TB, Under);
					vOrder.insert(After ? To + 1 : To, s_TbDragged);
					SetToolbarOrder(vOrder.data(), Client()->GlobalTime());
					SaveToolbarOrder(Storage());
				}
				s_TbDragged = -1;
			}
		}
		s_WasSelecting = m_DoodadTool.m_SelectingArea;
		return;
	}

	bool InfoRightClick = false;
	for(int b = 0; b < NUM_TB; b++)
	{
		if(s_aTbHidden[b])
			continue;
		CUIRect *pButton = &aRect[b];
		void *pId = &s_aTbIds[b];
		// video help: the buttons on keys 1 to Ctrl+5 light up, a click shows the links of that button
		if(s_InfoLang >= 0 && b != TB_INFO && !VideoHelpHasLink(s_apTbNames[b]))
		{
			// no video for it yet: lit in blue, the hint tells what it does and how to put it on a key
			DoButton_FontIcon(pId, s_apTbIcons[b], 1, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL);
			const float Pulse = 0.3f + 0.15f * std::sin((float)Client()->GlobalTime() * 4.0f);
			pButton->Draw(ColorRGBA(0.3f, 0.65f, 1.0f, Pulse), IGraphics::CORNER_ALL, 3.0f);
			continue;
		}
		if(s_InfoLang >= 0 && b != TB_INFO && VideoHelpHasLink(s_apTbNames[b]))
		{
			static char s_aaVideoTip[NUM_TB][1100];
			str_format(s_aaVideoTip[b], sizeof(s_aaVideoTip[b]), "%s Click: see its video.", aaTip[b]);
			const int InfoClicked = DoButton_FontIcon(pId, s_apTbIcons[b], 1, pButton, BUTTONFLAG_LEFT, s_aaVideoTip[b], IGraphics::CORNER_ALL);
			const float Pulse = 0.3f + 0.15f * std::sin((float)Client()->GlobalTime() * 4.0f);
			pButton->Draw(ColorRGBA(1.0f, 0.85f, 0.2f, Pulse), IGraphics::CORNER_ALL, 3.0f);
			if(InfoClicked)
				OpenVideoHelp(s_apTbNames[b]);
			continue;
		}
		switch(b)
		{
		case TB_INFO:
		{
			// click: on (in the editor's language) / off; right click: language menu
			const int InfoResult = DoButton_FontIcon(pId, s_apTbIcons[b], s_InfoLang >= 0, pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			if(s_InfoLang >= 0)
				pButton->Draw(ColorRGBA(1.0f, 0.85f, 0.2f, 0.45f), IGraphics::CORNER_ALL, 3.0f);
			if(InfoResult == 1)
			{
				if(s_InfoLang >= 0)
					s_InfoLang = -1;
				else
				{
					s_InfoLang = m_Lang.Active() ? 1 : 0;
					LoadInfoLinks(Storage());
				}
			}
			else if(InfoResult == 2)
			{
				InfoRightClick = true;
				static SPopupMenuId s_PopupInfoLanguageId;
				Ui()->DoPopupMenu(&s_PopupInfoLanguageId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 120.0f, 68.0f, this, PopupInfoLanguage);
			}
			break;
		}
		case TB_CIRCLE:
		{
			const int CircleResult = DoButton_FontIcon(pId, FontIcon::CIRCLE, m_CircleBrushEnabled, pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			static SPopupMenuId s_PopupCircleBrushId;
			const bool MouseClick = CircleResult == 1 && !m_CircleSizeAdjusted;
			if(MouseClick || aPressed[b])
			{
				m_CircleBrushEnabled = !m_CircleBrushEnabled;
				if(m_CircleBrushEnabled)
					m_BucketEnabled = false;
				SaveCircleBrush();
			}
			// a mouse click that turns it on also opens the size menu (right click turns it off)
			if(MouseClick && m_CircleBrushEnabled)
			{
				if(!Ui()->IsPopupOpen(&s_PopupCircleBrushId))
					Ui()->DoPopupMenu(&s_PopupCircleBrushId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 120.0f, 10.0f + 13.0f, this, PopupCircleBrush);
			}
			m_CircleButtonHeld = Ui()->CheckActiveItem(pId) && Ui()->MouseButton(0);
			if(!m_CircleButtonHeld)
				m_CircleSizeAdjusted = false;
			break;
		}
		case TB_BUCKET:
			if(DoButton_FontIcon(pId, FontIcon::FILL_DRIP, m_BucketEnabled, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
			{
				m_BucketEnabled = !m_BucketEnabled;
				SetBucketCircleOff();
			}
			break;
		case TB_DOODADS:
		{
			// a click starts selecting areas, the next click opens the doodads menu (like the other area tools).
			// Its key starts selecting areas without the menu; the key again ends selecting and generates the doodads
			const int DoodadsResult = DoButton_FontIcon(pId, s_apTbIcons[b], AreaActive(b) || PopupOwned(b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL);
			if(aPressed[b])
			{
				s_AreaTool = b;
				m_DoodadTool.m_AreaColor = TbAreaColor(b);
				if(m_DoodadTool.m_SelectingArea)
				{
					m_DoodadTool.m_SelectingArea = false;
					if(!m_DoodadTool.m_vAreas.empty())
						m_DoodadTool.Place();
				}
				else
				{
					m_DoodadTool.m_SelectingArea = true;
					m_DoodadTool.m_DrawingPath = false;
				}
			}
			else if(DoodadsResult)
				AreaToolPressed(b); // first click selects areas, the second opens the menu
			break;
		}
		case TB_AUTORULE:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], 0, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				str_copy(g_Config.m_EdAutoruleRun, "press"); // done at the start of the next frame: it deletes layers and an image, which
							      // the rest of this frame may still be drawing
			break;
		case TB_DESIGN:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], PopupOwned(b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				OpenDesign(aTarget[b].x, aTarget[b].y + aTarget[b].h);
			break;
		case TB_BACKGROUND:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], AreaActive(b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				AreaToolPressed(b);
			break;
		case TB_PIXELART:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], 0, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				m_PixelArt.ShowImportDialog();
			break;
		case TB_LETTERS:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], m_FontTyper.IsTypingAnalyzed() ? 1 : 0, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				m_FontTyper.AnalyzeTileset();
			break;
		case TB_GORES:
		{
			// on while drawing the way, selecting its areas or with its window open: a second press keeps it on
			const bool GoresOn = AreaActive(b) || PopupOwned(b);
			const int GoresResult = DoButton_FontIcon(pId, FontIcon::FLAG_CHECKERED, GoresOn, pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			if(aPressed[b] && m_DoodadTool.m_DrawingPath)
			{
				// the key again while drawing the way: the parts are made along it, the drawing goes on
				GenerateGoresParts();
			}
			else if(GoresResult == 1 && (m_DoodadTool.m_DrawingPath || Input()->ShiftIsPressed()))
			{
				// the second click (while drawing) or shift+click: the window with its settings, the drawing stays on
				const bool WasDrawing = m_DoodadTool.m_DrawingPath;
				s_AreaTool = b;
				s_AreaOwner = b;
				m_DoodadTool.m_AreaColor = TbAreaColor(b);
				OpenAreaTool(b);
				m_DoodadTool.m_DrawingPath = WasDrawing;
			}
			else if(aPressed[b] || GoresResult == 1)
			{
				// the button or key starts drawing the way
				s_AreaTool = b;
				s_AreaOwner = b;
				m_DoodadTool.m_AreaColor = TbAreaColor(b);
				m_DoodadTool.m_SelectingArea = false;
				m_DoodadTool.m_DrawingPath = true;
				m_DoodadTool.m_RacePath = false;
			}
			else if(GoresResult == 2)
			{
				m_DoodadTool.m_vAreas.clear();
				if(!m_DoodadTool.m_vPaths.empty())
					m_DoodadTool.PushPathUndo();
				m_DoodadTool.m_vPaths.clear();
				m_DoodadTool.Save();
			}
			break;
		}
		case TB_DRAG:
		{
			// on while selecting its areas and with its window open (a second press opens it): it stays on
			const int DragResult = DoButton_FontIcon(pId, FontIcon::ARROWS_LEFT_RIGHT, AreaActive(b) || PopupOwned(b), pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			if(DragResult == 1 || aPressed[b])
				AreaToolPressed(b);
			else if(DragResult == 2)
			{
				m_DoodadTool.m_vAreas.clear();
				if(!m_DoodadTool.m_vPaths.empty())
					m_DoodadTool.PushPathUndo();
				m_DoodadTool.m_vPaths.clear();
				m_DoodadTool.Save();
			}
			break;
		}
		case TB_COPYAREAS:
		{
			const int CopyResult = DoButton_FontIcon(pId, FontIcon::SQUARE_PLUS, AreaActive(b), pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			if(CopyResult == 1 || aPressed[b])
			{
				// starts selecting; while selecting, or with areas selected, it copies
				s_AreaTool = b;
				m_DoodadTool.m_AreaColor = TbAreaColor(b);
				if(!m_DoodadTool.m_SelectingArea && m_DoodadTool.m_vAreas.empty())
				{
					m_DoodadTool.m_SelectingArea = true;
					m_DoodadTool.m_DrawingPath = false;
				}
				else
					CopyAreasToBrush();
			}
			else if(CopyResult == 2)
			{
				m_DoodadTool.m_vAreas.clear();
				m_DoodadTool.Save();
			}
			break;
		}
		case TB_BRUSHES:
		{
			// held for 1 second: the brush becomes its middle block, the bar is not turned on or off
			static double s_HoldStart = -1.0;
			static bool s_HoldDone = false;
			const int BrushesResult = DoButton_FontIcon(pId, s_apTbIcons[b], m_SavedBrushesOn, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL);
			if((BrushesResult && !s_HoldDone) || aPressed[b])
				m_SavedBrushesOn = !m_SavedBrushesOn;
			if(Ui()->CheckActiveItem(pId) && Ui()->MouseButton(0))
			{
				if(s_HoldStart < 0.0)
				{
					s_HoldStart = Client()->GlobalTime();
					s_HoldDone = false;
				}
				else if(!s_HoldDone && Client()->GlobalTime() - s_HoldStart >= 1.0)
				{
					BrushToMiddleBlock();
					s_HoldDone = true;
				}
			}
			else
			{
				s_HoldStart = -1.0;
				if(!BrushesResult)
					s_HoldDone = false;
			}
			m_SavedBrushesBarPos = vec2(aTarget[b].x, aTarget[b].y + aTarget[b].h + 8.0f);
			break;
		}
		case TB_COPIES:
		{
			// the first left click (or its key) turns the Shift copies on, a left click while on opens the copies menu,
			// right click turns them off; the key while on turns them off
			const int CopiesResult = DoButton_FontIcon(pId, s_apTbIcons[b], m_BrushCopiesMode, pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aaTip[b], IGraphics::CORNER_ALL);
			if(aPressed[b] || (CopiesResult == 1 && !m_BrushCopiesMode))
				m_BrushCopiesMode = !m_BrushCopiesMode;
			else if(CopiesResult == 2)
			{
				m_BrushCopiesMode = false;
				Ui()->ClosePopupMenus();
			}
			else if(CopiesResult == 1)
			{
				m_CopiesPopupInit = true;
				static SPopupMenuId s_PopupBrushCopiesId;
				Ui()->DoPopupMenu(&s_PopupBrushCopiesId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 150.0f, 110.0f, this, PopupBrushCopies);
			}
			break;
		}
		case TB_AXIS:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], m_AxisLockOn, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				m_AxisLockOn = !m_AxisLockOn;
			break;
		case TB_COORDS:
			if(DoButton_FontIcon(pId, s_apTbIcons[b], m_CoordsOn, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				m_CoordsOn = !m_CoordsOn;
			break;
		case TB_CAMERA:
			if(DoButton_FontIcon(pId, FontIcon::VIDEO, g_Config.m_EdSmoothCamera, pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL))
			{
				// a double click turns it on and opens how smooth it is
				if(Ui()->DoDoubleClickLogic(pId))
				{
					g_Config.m_EdSmoothCamera = 1;
					static SPopupMenuId s_PopupSmoothCameraId;
					Ui()->DoPopupMenu(&s_PopupSmoothCameraId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 160.0f, 62.0f, this, PopupSmoothCamera);
				}
				else
					g_Config.m_EdSmoothCamera ^= 1;
			}
			else if(aPressed[b])
				g_Config.m_EdSmoothCamera ^= 1;
			break;
		case TB_QUADS:
			// a click shows what to select, the key goes on to the next: all quads, quads and corners, only corners
			if(DoButton_FontIcon(pId, s_apTbIcons[b], PopupOwned(b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL))
			{
				static SPopupMenuId s_PopupAllQuadsId;
				Ui()->DoPopupMenu(&s_PopupAllQuadsId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 150.0f, 64.0f, this, PopupAllQuads);
			}
			else if(aPressed[b])
				SelectAllQuads(Map()->m_vSelectedQuads.empty() && m_vpAllQuadsLayers.empty() ? 0 : (m_AllQuadsMode + 1) % 3);
			break;
		case TB_RACE:
		case TB_GORESGEN:
		case TB_SPEED:
		{
			// the first press starts drawing the way (right click on the map makes the course) and opens the window
			// (settings, Draw way / Select area / Generate), so does a press while drawing; with its areas it is an area tool
			const bool RaceDrawing = m_DoodadTool.m_DrawingPath && m_DoodadTool.m_RacePath;
			// only the button whose tool draws is lit (the race and speed buttons share the way drawing)
			if(DoButton_FontIcon(pId, s_apTbIcons[b], AreaActive(b) || PopupOwned(b) || (RaceDrawing && s_AreaTool == b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
			{
				if(RaceDrawing)
				{
					s_AreaTool = b;
					OpenAreaTool(b);
					m_DoodadTool.m_DrawingPath = true;
				}
				else if(s_AreaOwner == b && (m_DoodadTool.m_SelectingArea || !m_DoodadTool.m_vAreas.empty()))
					AreaToolPressed(b);
				else
				{
					// the first press starts drawing the way and also opens the window with the settings (closing it
					// goes on drawing)
					s_AreaTool = b;
					s_AreaOwner = b;
					m_DoodadTool.m_AreaColor = TbAreaColor(b);
					m_DoodadTool.m_SelectingArea = false;
					m_DoodadTool.m_DrawingPath = true;
					m_DoodadTool.m_RacePath = true;
					OpenAreaTool(b);
				}
			}
			break;
		}
		case TB_TERRAIN:
			// an area tool like copy areas: the first press selects areas, the next opens the auto terrain window
			if(DoButton_FontIcon(pId, s_apTbIcons[b], AreaActive(b) || PopupOwned(b), pButton, BUTTONFLAG_LEFT, aaTip[b], IGraphics::CORNER_ALL) || aPressed[b])
				AreaToolPressed(b);
			break;
		case TB_SHOT:
		{
			if(!s_ShotSettingsLoaded)
				LoadShotSettings(Storage());
			char aShotTip[128];
			if(MapShotBusy())
				str_format(aShotTip, sizeof(aShotTip), "Making the map picture: %d%%", (int)(MapShotProgress() * 100.0f));
			else
				str_copy(aShotTip, aaTip[b]);
			const int ShotResult = DoButton_FontIcon(pId, FontIcon::CAMERA, MapShotBusy(), pButton, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, aShotTip, IGraphics::CORNER_ALL);
			if(MapShotBusy())
				str_copy(m_aTooltip, aShotTip);
			if((ShotResult == 1 || aPressed[b]) && !MapShotBusy())
				StartMapScreenshot();
			else if(ShotResult == 2)
			{
				static SPopupMenuId s_PopupMapShotId;
				const float Height = 326.0f + 16.0f * std::min<int>(s_vShotSizes.size(), 16) + 36.0f;
				Ui()->DoPopupMenu(&s_PopupMapShotId, aTarget[b].x, aTarget[b].y + aTarget[b].h, 200.0f, Height, this, PopupMapShot);
			}
			break;
		}
		}
	}

	// video help: a right click anywhere (not in a menu, not on the video help button) ends it
	if(s_InfoLang >= 0 && !InfoRightClick && Ui()->MouseButtonClicked(1) && !Ui()->IsPopupOpen())
		s_InfoLang = -1;

	// right click on a button turns it off (the screenshot button keeps its settings menu there)
	// Alt + right click: on a button turns it off, elsewhere turns every tool off (not the smooth camera setting)
	const bool AltRight = Ui()->MouseButtonClicked(1) && Input()->AltIsPressed() && CLineInput::GetActiveInput() == nullptr;
	if(Hovered >= 0 && !s_aTbHidden[Hovered] && ((Hovered != TB_SHOT && s_InfoLang < 0 && Ui()->MouseButtonClicked(1)) || AltRight))
		TurnOff(Hovered);
	else if(AltRight)
	{
		for(int b = 0; b < NUM_TB; b++)
			if(b != TB_CAMERA)
				TurnOff(b);
		m_DoodadTool.m_SelectingArea = false;
		m_DoodadTool.m_DrawingPath = false;
		m_TerrainSelecting = false;
		Ui()->ClosePopupMenus();
	}

	// a button that just got a new place is red, then turns white again
	const double Now = Client()->GlobalTime();
	bool AnyRed = false;
	for(int b = 0; b < NUM_TB; b++)
	{
		const float Red = ToolbarRed(b, Now);
		if(Red <= 0.0f)
			continue;
		AnyRed = true;
		aRect[b].Draw(ColorRGBA(1.0f, 0.1f, 0.1f, 0.55f * Red), IGraphics::CORNER_ALL, 3.0f);
	}

	// the keys of all buttons, shown above them while the mouse is on one (and while they change)
	if(Hovered >= 0 || InBar || AnyRed)
	{
		for(int i = 0; i < (int)vKeyed.size(); i++)
		{
			const int b = vKeyed[i];
			if(TbInTopLine(b)) // a label above the top line would cover the menu
				continue;
			char aKey[16];
			if(aPlaceOf[b] < 0)
				continue;
			UiKeyName(aPlaceOf[b], aKey, sizeof(aKey));
			const float Red = ToolbarRed(b, Now);
			const float FontSize = 8.0f;
			const float Width = std::max(14.0f, TextRender()->TextWidth(FontSize, aKey) + 6.0f);
			CUIRect Badge;
			Badge.w = Width;
			Badge.h = 11.0f;
			Badge.x = aRect[b].x + (aRect[b].w - Width) / 2.0f;
			Badge.y = aRect[b].y - Badge.h - 1.0f;
			Badge.Draw(ColorRGBA(0.9f * Red, 0.05f * Red, 0.05f * Red, 0.8f + 0.15f * Red), IGraphics::CORNER_ALL, 3.0f);
			Ui()->DoLabel(&Badge, aKey, FontSize, TEXTALIGN_MC);
		}
	}

	// the short name of the button under the mouse, under it: it fades in and out
	{
		// one label only: going to the next button it slides there and shows the new name, so labels never overlap
		static float s_NameAlpha = 0.0f, s_NameX = 0.0f;
		static int s_NameButton = -1;
		int Over = -1;
		for(int b = 0; b < NUM_TB; b++)
			if(!s_aTbHidden[b] && Ui()->MouseInside(&aTarget[b]) && !Ui()->IsPopupHovered() && s_TbDragged < 0)
				Over = b;
		const float Step = std::min(1.0f, Client()->RenderFrameTime() * 8.0f);
		const float FontSize = 8.0f;
		if(Over >= 0)
		{
			const float TargetX = aRect[Over].x + aRect[Over].w / 2.0f;
			if(s_NameButton < 0 || s_NameAlpha < 0.05f)
				s_NameX = TargetX;
			s_NameButton = Over;
			s_NameX += (TargetX - s_NameX) * std::min(1.0f, Client()->RenderFrameTime() * 18.0f);
		}
		s_NameAlpha += ((Over >= 0 ? 1.0f : 0.0f) - s_NameAlpha) * Step;
		if(Over < 0 && s_NameAlpha < 0.02f)
			s_NameAlpha = 0.0f;
		if(s_NameButton >= 0 && s_NameAlpha > 0.0f)
		{
			const int b = s_NameButton;
			const float Alpha = s_NameAlpha;
			CUIRect Name;
			const char *pShortName = m_Lang.Translate(s_apTbShortNames[b]);
			Name.w = TextRender()->TextWidth(FontSize, pShortName) + 8.0f;
			Name.h = 11.0f;
			Name.x = s_NameX - Name.w / 2.0f;
			Name.y = aRect[b].y + aRect[b].h + 2.0f;
			Name.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.75f * Alpha), IGraphics::CORNER_ALL, 3.0f);
			// the outline must fade too, else the text turns black while it disappears: labels always draw the outline
			// in the default color, so the text is drawn here with both colors faded
			CTextCursor Cursor;
			Cursor.SetPosition(vec2(Name.x + 4.0f, Name.y + (Name.h - FontSize) / 2.0f - 1.0f));
			Cursor.m_FontSize = FontSize;
			STextContainerIndex NameText;
			TextRender()->CreateTextContainer(NameText, &Cursor, pShortName);
			if(NameText.Valid())
			{
				TextRender()->RenderTextContainer(NameText, ColorRGBA(1.0f, 1.0f, 1.0f, Alpha), ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f * Alpha * Alpha));
				TextRender()->DeleteTextContainer(NameText);
			}
		}
	}

	// which button the open menu belongs to
	if(Ui()->IsPopupOpen() && (!PopupOpenBefore || SwitchTo >= 0))
		s_PopupOwner = KeyButton >= 0 ? KeyButton : SwitchTo >= 0 ? SwitchTo : Hovered;
	s_WasSelecting = m_DoodadTool.m_SelectingArea;
}

void CEditor::CopyAreasToBrush()
{
	const std::vector<CDoodadTool::SArea> &vAreas = m_DoodadTool.m_vAreas;
	m_DoodadTool.m_SelectingArea = false;
	if(vAreas.empty())
	{
		ShowFileDialogError("Select areas first: hold shift and drag on the map.");
		return;
	}
	int X0 = vAreas[0].m_X0, Y0 = vAreas[0].m_Y0, X1 = vAreas[0].m_X1, Y1 = vAreas[0].m_Y1;
	for(const auto &Area : vAreas)
	{
		X0 = std::min(X0, Area.m_X0);
		Y0 = std::min(Y0, Area.m_Y0);
		X1 = std::max(X1, Area.m_X1);
		Y1 = std::max(Y1, Area.m_Y1);
	}
	const auto InAreas = [&](int x, int y) {
		for(const auto &Area : vAreas)
			if(x >= Area.m_X0 && x <= Area.m_X1 && y >= Area.m_Y0 && y <= Area.m_Y1)
				return true;
		return false;
	};

	// the selected layers, and every layer of the other selected groups
	std::vector<std::shared_ptr<CLayer>> vpLayers;
	for(size_t i = 0; i < Map()->m_vSelectedLayers.size(); i++)
		if(std::shared_ptr<CLayer> pLayer = Map()->SelectedLayer(i))
			vpLayers.push_back(pLayer);
	for(int g = 0; g < (int)Map()->m_vpGroups.size(); g++)
		if(g != Map()->m_SelectedGroup && Map()->IsGroupExtraSelected(g))
			for(const auto &pLayer : Map()->m_vpGroups[g]->m_vpLayers)
				vpLayers.push_back(pLayer);

	m_pBrush->Clear();
	CUIRect Rect;
	Rect.x = X0 * 32.0f;
	Rect.y = Y0 * 32.0f;
	Rect.w = (X1 - X0 + 1) * 32.0f;
	Rect.h = (Y1 - Y0 + 1) * 32.0f;
	int Grabbed = 0;
	for(const auto &pLayer : vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_TILES && pLayer->m_Type != LAYERTYPE_QUADS)
			continue;
		const size_t Before = m_pBrush->m_vpLayers.size();
		Grabbed += pLayer->BrushGrab(m_pBrush.get(), Rect);
		// several areas: the tiles between them are not copied
		if(vAreas.size() > 1)
			for(size_t l = Before; l < m_pBrush->m_vpLayers.size(); l++)
				if(m_pBrush->m_vpLayers[l]->m_Type == LAYERTYPE_TILES)
				{
					auto *pTiles = static_cast<CLayerTiles *>(m_pBrush->m_vpLayers[l].get());
					for(int y = 0; y < pTiles->m_Height; y++)
						for(int x = 0; x < pTiles->m_Width; x++)
							if(!InAreas(X0 + x, Y0 + y))
								pTiles->CLayerTiles::SetTile(x, y, CTile{}); // NOLINT(bugprone-parent-virtual-call) only the brush's own tile
				}
	}
	if(m_pBrush->m_vpLayers.empty())
		ShowFileDialogError("Nothing to copy: select tile or quad layers (or groups) first.");
	else
	{
		m_BrushGrabbedForSlot = true; // a number key right after saves it in a saved brush slot
		// copied: the areas are deselected
		m_DoodadTool.m_vAreas.clear();
		m_DoodadTool.Save();
	}
	(void)Grabbed;
}

// true when pLayer is one of the layers "All Q" selected; the selection ends when the selected layers change
// or a quad is selected the normal way
bool CEditor::AllQuadsSelected(const CLayerQuads *pLayer)
{
	if(m_vpAllQuadsLayers.empty())
		return false;
	bool Same = Map()->m_vSelectedQuads.empty();
	for(const auto &pAll : m_vpAllQuadsLayers)
	{
		bool Found = false;
		for(size_t i = 0; i < Map()->m_vSelectedLayers.size() && !Found; i++)
			Found = Map()->SelectedLayerType(i, LAYERTYPE_QUADS) == pAll;
		Same = Same && Found;
	}
	if(!Same)
	{
		m_vpAllQuadsLayers.clear();
		return false;
	}
	for(const auto &pAll : m_vpAllQuadsLayers)
		if(pAll.get() == pLayer)
			return true;
	return false;
}

int CEditor::KeyRowOfModifiers()
{
	if(Input()->ModifierIsPressed())
		return 1;
	if(Input()->KeyIsPressed(KEY_LALT) || Input()->KeyIsPressed(KEY_RALT))
		return 2;
	if(Input()->ShiftIsPressed())
		return 3;
	return 0;
}

// how smooth the camera glides, opened with a double click on the smooth camera button
CUi::EPopupMenuFunctionResult CEditor::PopupSmoothCamera(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUIRect Row;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Smooth camera", 10.0f, TEXTALIGN_MC);

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_AmountId;
	g_Config.m_EdSmoothCameraAmount = pEditor->UiDoValueSelector(&s_AmountId, &Row, "Smoothness", g_Config.m_EdSmoothCameraAmount, 1, 50, 1, 1.0f, "How smooth the camera glides: 1 is almost instant, 50 is very slow.", false, false, IGraphics::CORNER_ALL).m_Value;

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_ResetId;
	if(pEditor->DoButton_Editor(&s_ResetId, "Reset", 0, &Row, BUTTONFLAG_LEFT, "Back to the default smoothness (10)."))
		g_Config.m_EdSmoothCameraAmount = 10;
	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditor::PopupAllQuads(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	static const char *const s_apModes[] = {"All quads", "All quads and corners", "Only the corners"};
	static int s_aIds[3];
	for(int m = 0; m < 3; m++)
	{
		CUIRect Button;
		View.HSplitTop(16.0f, &Button, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		if(pEditor->DoButton_Editor(&s_aIds[m], s_apModes[m], pEditor->m_AllQuadsMode == m, &Button, BUTTONFLAG_LEFT, nullptr))
		{
			pEditor->SelectAllQuads(m);
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CEditor::SelectAllQuads(int Mode)
{
	m_AllQuadsMode = Mode;
	std::vector<std::shared_ptr<CLayerQuads>> vpQuadLayers;
	for(size_t i = 0; i < Map()->m_vSelectedLayers.size(); i++)
	{
		std::shared_ptr<CLayer> pLayer = Map()->SelectedLayerType(i, LAYERTYPE_QUADS);
		if(pLayer)
			vpQuadLayers.push_back(std::static_pointer_cast<CLayerQuads>(pLayer));
	}
	if(vpQuadLayers.empty())
	{
		ShowFileDialogError("Select a quad layer first.");
		return;
	}

	if(vpQuadLayers.size() == 1)
	{
		m_vpAllQuadsLayers.clear();
		Map()->DeselectQuads();
		Map()->DeselectQuadPoints();
		for(size_t i = 0; i < vpQuadLayers[0]->m_vQuads.size(); i++)
			Map()->m_vSelectedQuads.push_back(i);
		// the corners are the red points (0-3), the green middle point is 4
		if(Mode == 1)
			Map()->m_SelectedQuadPoints = 0x1f;
		else if(Mode == 2)
			Map()->m_SelectedQuadPoints = 0x0f;
		return;
	}

	// several layers: all their quads are selected together (the editor's own selection is for one layer),
	// dragging one of them moves them all (CEditor::DoQuad)
	Map()->DeselectQuads();
	Map()->DeselectQuadPoints();
	m_vpAllQuadsLayers = vpQuadLayers;
}

struct SMapShotJob
{
	vec2 m_AreaPos;
	float m_Scale; // world units per pixel
	int m_OutW, m_OutH;
	int m_PieceW, m_PieceH;
	int m_Nx, m_Ny;
	int m_Piece;
	int m_Phase;
	CImageInfo m_Frame;
	std::vector<ivec2> m_vGroupOffsets; // the group offsets before, to put back
	// the picture is written to the file one row of pieces at a time, so a big picture needs little memory
	uint8_t *m_pStrip = nullptr; // m_OutW * m_PieceH RGB pixels
	size_t m_StripSize = 0;
	IOHANDLE m_File = nullptr;
	png_structp m_pPng = nullptr;
	png_infop m_pPngInfo = nullptr;
	void *m_pJpeg = nullptr; // the JPG writer instead of the PNG one
	// the background as seen in the game: the picture is cut into cells about one game screen big,
	// and in each cell the groups with parallax are drawn as a player sees them with the camera on that cell
	int m_CellNx = 1, m_CellNy = 1; // pieces in a cell
	char m_aPath[IO_MAX_PATH_LENGTH] = "";
	char m_aWholePath[IO_MAX_PATH_LENGTH] = "";
};
static SMapShotJob s_Shot;

static void ShotPngWrite(png_structp pPng, png_bytep pData, png_size_t Size)
{
	io_write(static_cast<IOHANDLE>(png_get_io_ptr(pPng)), pData, Size);
}

static void ShotPngFlush(png_structp pPng)
{
}

// libpng reports errors with longjmp, so these keep no objects that need destructors
static bool ShotPngBegin(int W, int H)
{
	s_Shot.m_pPng = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
	if(!s_Shot.m_pPng)
		return false;
	s_Shot.m_pPngInfo = png_create_info_struct(s_Shot.m_pPng);
	if(!s_Shot.m_pPngInfo)
		return false;
	if(setjmp(png_jmpbuf(s_Shot.m_pPng)))
		return false;
	png_set_write_fn(s_Shot.m_pPng, s_Shot.m_File, ShotPngWrite, ShotPngFlush);
	png_set_compression_level(s_Shot.m_pPng, 6);
	png_set_IHDR(s_Shot.m_pPng, s_Shot.m_pPngInfo, W, H, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE);
	png_write_info(s_Shot.m_pPng, s_Shot.m_pPngInfo);
	return true;
}

static bool ShotPngRows(const uint8_t *pData, size_t Stride, int Rows)
{
	if(s_Shot.m_pJpeg)
		return ShotJpegRows(s_Shot.m_pJpeg, pData, Stride, Rows);
	if(setjmp(png_jmpbuf(s_Shot.m_pPng)))
		return false;
	for(int y = 0; y < Rows; y++)
		png_write_row(s_Shot.m_pPng, const_cast<png_bytep>(pData + (size_t)y * Stride));
	return true;
}

static bool ShotPngEnd()
{
	if(s_Shot.m_pJpeg)
	{
		const bool Ok = ShotJpegEnd(s_Shot.m_pJpeg);
		s_Shot.m_pJpeg = nullptr;
		return Ok;
	}
	if(setjmp(png_jmpbuf(s_Shot.m_pPng)))
		return false;
	png_write_end(s_Shot.m_pPng, s_Shot.m_pPngInfo);
	return true;
}

static void ShotPngClose()
{
	if(s_Shot.m_pPng)
		png_destroy_write_struct(&s_Shot.m_pPng, s_Shot.m_pPngInfo ? &s_Shot.m_pPngInfo : nullptr);
	s_Shot.m_pPng = nullptr;
	s_Shot.m_pPngInfo = nullptr;
	ShotJpegClose(s_Shot.m_pJpeg);
	s_Shot.m_pJpeg = nullptr;
	if(s_Shot.m_File)
		io_close(s_Shot.m_File);
	s_Shot.m_File = nullptr;
	free(s_Shot.m_pStrip);
	s_Shot.m_pStrip = nullptr;
	s_Shot.m_StripSize = 0;
}

// the part of the map in the picture and the picture size
bool CEditor::MapShotPlan(vec2 *pPos, vec2 *pSize, float *pScale, int *pW, int *pH)
{
	if(!Map()->m_pGameLayer)
		return false;
	*pPos = vec2(0.0f, 0.0f);
	*pSize = vec2(Map()->m_pGameLayer->m_Width, Map()->m_pGameLayer->m_Height) * 32.0f;
	if(s_ShotOnlyArea && m_HasLastGrab && !m_pBrush->IsEmpty())
	{
		int W, H;
		BrushCopySize(&W, &H);
		*pPos = vec2(m_LastGrabOrigin.x, m_LastGrabOrigin.y) * 32.0f;
		*pSize = vec2(W, H) * 32.0f;
	}
	// the chosen size (the screen when there is none) times the resolution; the map keeps its shape inside it
	vec2 Target = vec2(Graphics()->ScreenWidth(), Graphics()->ScreenHeight());
	if(!s_vShotSizes.empty())
	{
		const ivec2 Size = s_vShotSizes[std::clamp(s_ShotSize, 0, (int)s_vShotSizes.size() - 1)];
		Target = vec2(Size.x, Size.y);
	}
	Target *= (float)s_ShotMultiplier;
	float Scale = std::max(pSize->x / Target.x, pSize->y / Target.y);
	// not more than the memory can hold
	const float MaxSide = s_ShotWindowsSize ? SHOT_WINDOWS_MAX_SIDE : (s_ShotJpg ? SHOT_JPG_MAX_SIDE : SHOT_MAX_SIDE);
	Scale = std::max({Scale, pSize->x / MaxSide, pSize->y / MaxSide, std::sqrt(pSize->x * pSize->y / (float)SHOT_MAX_PIXELS)});
	*pScale = Scale;
	*pW = std::clamp((int)std::round(pSize->x / Scale), 1, (int)MaxSide);
	*pH = std::clamp((int)std::round(pSize->y / Scale), 1, (int)MaxSide);
	return true;
}

void CEditor::StartMapScreenshot()
{
	vec2 Pos, Size;
	float Scale;
	int W, H;
	if(!MapShotPlan(&Pos, &Size, &Scale, &W, &H))
		return;
	m_MapShotOldOffset = MapView()->GetWorldOffset();
	m_MapShotOldEditorOffset = MapView()->GetEditorOffset();
	m_MapShotOldZoom = MapView()->Zoom()->GetValue();
	m_MapShotOldGui = m_GuiActive;
	s_Shot.m_AreaPos = Pos;
	s_Shot.m_Scale = Scale;
	s_Shot.m_OutW = W;
	s_Shot.m_OutH = H;
	s_Shot.m_PieceW = Graphics()->ScreenWidth();
	s_Shot.m_PieceH = Graphics()->ScreenHeight();
	s_Shot.m_Nx = (W + s_Shot.m_PieceW - 1) / s_Shot.m_PieceW;
	s_Shot.m_Ny = (H + s_Shot.m_PieceH - 1) / s_Shot.m_PieceH;
	s_Shot.m_Piece = 0;
	s_Shot.m_Phase = 0;
	s_Shot.m_Frame.Free();
	ShotPngClose();

	// the file is written while the pieces are taken
	char aName[IO_MAX_PATH_LENGTH];
	str_copy(aName, Map()->m_aFilename[0] ? fs_filename(Map()->m_aFilename) : "map");
	if(str_endswith(aName, ".map"))
		aName[str_length(aName) - 4] = '\0';
	char aDate[20];
	str_timestamp(aDate, sizeof(aDate));
	str_format(s_Shot.m_aPath, sizeof(s_Shot.m_aPath), "screenshots/map_%s_%s.%s", aName, aDate, s_ShotJpg ? "jpg" : "png");
	Storage()->CreateFolder("screenshots", IStorage::TYPE_SAVE);
	s_Shot.m_File = Storage()->OpenFile(s_Shot.m_aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE, s_Shot.m_aWholePath, sizeof(s_Shot.m_aWholePath));
	bool Ready = s_Shot.m_File != nullptr;
	if(Ready)
	{
		s_Shot.m_StripSize = (size_t)W * (s_ShotDrawn ? SHOT_DRAW_STRIP : s_Shot.m_PieceH) * 3;
		s_Shot.m_pStrip = static_cast<uint8_t *>(calloc(s_Shot.m_StripSize, 1));
		Ready = s_Shot.m_pStrip != nullptr;
	}
	if(Ready && s_ShotJpg)
	{
		// the system encoder writes the file itself
		io_close(s_Shot.m_File);
		s_Shot.m_File = nullptr;
		s_Shot.m_pJpeg = ShotJpegBegin(s_Shot.m_aWholePath, W, H, 0.95f);
		Ready = s_Shot.m_pJpeg != nullptr;
	}
	else if(Ready)
		Ready = ShotPngBegin(W, H);

	// cells about one game screen big (whole pieces, so a piece is never split between two cells)
	const CScreenRect GameScreen = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
	s_Shot.m_CellNx = std::max(1, (int)std::round(GameScreen.Width() / (s_Shot.m_PieceW * Scale)));
	s_Shot.m_CellNy = std::max(1, (int)std::round(GameScreen.Height() / (s_Shot.m_PieceH * Scale)));
	if(!Ready)
	{
		ShotPngClose();
		Storage()->RemoveFile(s_Shot.m_aPath, IStorage::TYPE_SAVE);
		ShowFileDialogError("The map screenshot could not be started (no memory or the file can't be written).");
		return;
	}
	if(s_ShotDrawn)
	{
		StartMapDrawing(Scale);
		return;
	}
	s_Shot.m_vGroupOffsets.clear();
	for(const auto &pGroup : Map()->m_vpGroups)
		s_Shot.m_vGroupOffsets.emplace_back(pGroup->m_OffsetX, pGroup->m_OffsetY);

	m_MapShotStep = 1;
}

// ---- the map picture drawn from the map data (tilesets and quads), a strip of rows at a time ----
// No screen pieces: nothing on the screen changes, and big pictures don't need the window.

struct SShotDrawLayer
{
	std::shared_ptr<CLayer> m_pLayer;
	std::shared_ptr<CEditorImage> m_pImage; // null: plain color
	// group content position of a pixel center: q = m_B + X * m_D
	double m_Bx, m_By, m_D;
	bool m_Clip;
	double m_ClipX0, m_ClipY0, m_ClipX1, m_ClipY1; // in pixels
};

static struct SShotDraw
{
	bool m_Active = false;
	int m_Row = 0;
	std::vector<SShotDrawLayer> m_vLayers;
} s_Draw;

static inline void ShotBlend(uint8_t *pDst, int R, int G, int B, int A)
{
	if(A <= 0)
		return;
	if(A >= 255)
	{
		pDst[0] = R;
		pDst[1] = G;
		pDst[2] = B;
		return;
	}
	pDst[0] = (R * A + pDst[0] * (255 - A)) / 255;
	pDst[1] = (G * A + pDst[1] * (255 - A)) / 255;
	pDst[2] = (B * A + pDst[2] * (255 - A)) / 255;
}

// RGBA of an image pixel, x and y already inside the image
static inline void ShotTexel(const CEditorImage *pImage, int x, int y, int *pR, int *pG, int *pB, int *pA)
{
	const size_t Pixel = pImage->PixelSize();
	const uint8_t *p = pImage->m_pData + ((size_t)y * pImage->m_Width + x) * Pixel;
	if(Pixel >= 3)
	{
		*pR = p[0];
		*pG = p[1];
		*pB = p[2];
		*pA = Pixel >= 4 ? p[3] : 255;
	}
	else
	{
		*pR = *pG = *pB = p[0];
		*pA = Pixel == 2 ? p[1] : 255;
	}
}

static bool ShotPixelClipped(const SShotDrawLayer &Layer, int X, int Y)
{
	return Layer.m_Clip && (X + 0.5 < Layer.m_ClipX0 || X + 0.5 >= Layer.m_ClipX1 || Y + 0.5 < Layer.m_ClipY0 || Y + 0.5 >= Layer.m_ClipY1);
}

static void ShotDrawTilesRow(const SShotDrawLayer &Layer, const CLayerTiles *pTiles, int Y, uint8_t *pRow, int OutW)
{
	const double Qy = Layer.m_By + Y * Layer.m_D;
	if(Qy < 0.0 || Qy >= pTiles->m_Height * 32.0)
		return;
	const int Ty = (int)(Qy / 32.0);
	const double V = Qy / 32.0 - Ty;
	const int X0 = std::max(0, (int)std::ceil((0.0 - Layer.m_Bx) / Layer.m_D));
	const int X1 = std::min(OutW, (int)std::ceil((pTiles->m_Width * 32.0 - Layer.m_Bx) / Layer.m_D));
	const CEditorImage *pImage = Layer.m_pImage.get();
	const int TileW = pImage ? std::max(1, (int)pImage->m_Width / 16) : 1;
	const int TileH = pImage ? std::max(1, (int)pImage->m_Height / 16) : 1;
	const CColor Color = pTiles->m_Color;
	const CTile *pTileRow = pTiles->m_pTiles + (size_t)Ty * pTiles->m_Width;
	for(int X = X0; X < X1; X++)
	{
		const double Qx = Layer.m_Bx + X * Layer.m_D;
		const int Tx = (int)(Qx / 32.0);
		if(Tx < 0 || Tx >= pTiles->m_Width)
			continue;
		const CTile Tile = pTileRow[Tx];
		if(Tile.m_Index == 0 || ShotPixelClipped(Layer, X, Y))
			continue;
		int R = 255, G = 255, B = 255, A = 255;
		if(pImage)
		{
			// the texture corner of each tile corner, like the game (flips first, then the rotation)
			int aTexX[4] = {0, 1, 1, 0}, aTexY[4] = {0, 0, 1, 1};
			if(Tile.m_Flags & TILEFLAG_XFLIP)
				std::rotate(aTexX, aTexX + 2, aTexX + 4);
			if(Tile.m_Flags & TILEFLAG_YFLIP)
				std::rotate(aTexY, aTexY + 2, aTexY + 4);
			if(Tile.m_Flags & TILEFLAG_ROTATE)
			{
				std::rotate(aTexX, aTexX + 3, aTexX + 4);
				std::rotate(aTexY, aTexY + 3, aTexY + 4);
			}
			const double U = Qx / 32.0 - Tx;
			const double Tu = aTexX[0] + (aTexX[1] - aTexX[0]) * U + (aTexX[3] - aTexX[0]) * V;
			const double Tv = aTexY[0] + (aTexY[1] - aTexY[0]) * U + (aTexY[3] - aTexY[0]) * V;
			const int Px = (Tile.m_Index % 16) * TileW + std::clamp((int)(Tu * TileW), 0, TileW - 1);
			const int Py = (Tile.m_Index / 16) * TileH + std::clamp((int)(Tv * TileH), 0, TileH - 1);
			ShotTexel(pImage, std::min(Px, (int)pImage->m_Width - 1), std::min(Py, (int)pImage->m_Height - 1), &R, &G, &B, &A);
		}
		ShotBlend(pRow + (size_t)X * 3, R * Color.r / 255, G * Color.g / 255, B * Color.b / 255, A * Color.a / 255);
	}
}

// one triangle of a quad, in pixel coordinates, into the rows [Y0, Y1) of the strip
static void ShotDrawTriangle(const SShotDrawLayer &Layer, const vec2 *pPos, const vec2 *pTex, const ColorRGBA *pColor, int Y0, int Y1, uint8_t *pStrip, int OutW)
{
	const float MinY = std::min({pPos[0].y, pPos[1].y, pPos[2].y}), MaxY = std::max({pPos[0].y, pPos[1].y, pPos[2].y});
	const float MinX = std::min({pPos[0].x, pPos[1].x, pPos[2].x}), MaxX = std::max({pPos[0].x, pPos[1].x, pPos[2].x});
	const int Ya = std::max(Y0, (int)std::ceil(MinY - 0.5f)), Yb = std::min(Y1, (int)std::floor(MaxY - 0.5f) + 1);
	const int Xa = std::max(0, (int)std::ceil(MinX - 0.5f)), Xb = std::min(OutW, (int)std::floor(MaxX - 0.5f) + 1);
	if(Ya >= Yb || Xa >= Xb)
		return;
	const float Area = (pPos[1].x - pPos[0].x) * (pPos[2].y - pPos[0].y) - (pPos[2].x - pPos[0].x) * (pPos[1].y - pPos[0].y);
	if(std::fabs(Area) < 1e-9f)
		return;
	const CEditorImage *pImage = Layer.m_pImage.get();
	for(int Y = Ya; Y < Yb; Y++)
	{
		uint8_t *pRow = pStrip + (size_t)(Y - Y0) * OutW * 3;
		const float Cy = Y + 0.5f;
		for(int X = Xa; X < Xb; X++)
		{
			const float Cx = X + 0.5f;
			const float W1 = ((Cx - pPos[0].x) * (pPos[2].y - pPos[0].y) - (pPos[2].x - pPos[0].x) * (Cy - pPos[0].y)) / Area;
			const float W2 = ((pPos[1].x - pPos[0].x) * (Cy - pPos[0].y) - (Cx - pPos[0].x) * (pPos[1].y - pPos[0].y)) / Area;
			const float W0 = 1.0f - W1 - W2;
			if(W0 < 0.0f || W1 < 0.0f || W2 < 0.0f || ShotPixelClipped(Layer, X, Y))
				continue;
			const ColorRGBA C(pColor[0].r * W0 + pColor[1].r * W1 + pColor[2].r * W2, pColor[0].g * W0 + pColor[1].g * W1 + pColor[2].g * W2,
				pColor[0].b * W0 + pColor[1].b * W1 + pColor[2].b * W2, pColor[0].a * W0 + pColor[1].a * W1 + pColor[2].a * W2);
			int R = 255, G = 255, B = 255, A = 255;
			if(pImage)
			{
				// the texture repeats
				float U = pTex[0].x * W0 + pTex[1].x * W1 + pTex[2].x * W2;
				float V = pTex[0].y * W0 + pTex[1].y * W1 + pTex[2].y * W2;
				U -= std::floor(U);
				V -= std::floor(V);
				ShotTexel(pImage, std::min((int)(U * pImage->m_Width), (int)pImage->m_Width - 1), std::min((int)(V * pImage->m_Height), (int)pImage->m_Height - 1), &R, &G, &B, &A);
			}
			ShotBlend(pRow + (size_t)X * 3, (int)(R * C.r), (int)(G * C.g), (int)(B * C.b), (int)(A * C.a));
		}
	}
}

static void ShotDrawQuads(const SShotDrawLayer &Layer, const CLayerQuads *pQuads, int Y0, int Y1, uint8_t *pStrip, int OutW)
{
	for(const CQuad &Quad : pQuads->m_vQuads)
	{
		vec2 aPos[4], aTex[4];
		ColorRGBA aColor[4];
		for(int k = 0; k < 4; k++)
		{
			aPos[k] = vec2((float)((fx2f(Quad.m_aPoints[k].x) - Layer.m_Bx) / Layer.m_D + 0.5), (float)((fx2f(Quad.m_aPoints[k].y) - Layer.m_By) / Layer.m_D + 0.5));
			aTex[k] = vec2(fx2f(Quad.m_aTexcoords[k].x), fx2f(Quad.m_aTexcoords[k].y));
			aColor[k] = ColorRGBA(Quad.m_aColors[k].r / 255.0f, Quad.m_aColors[k].g / 255.0f, Quad.m_aColors[k].b / 255.0f, Quad.m_aColors[k].a / 255.0f);
		}
		// quick test against the strip
		const float MinY = std::min({aPos[0].y, aPos[1].y, aPos[2].y, aPos[3].y}), MaxY = std::max({aPos[0].y, aPos[1].y, aPos[2].y, aPos[3].y});
		if(MaxY < Y0 || MinY > Y1)
			continue;
		// two triangles like the game: 0 1 2 and 1 3 2
		const vec2 aPosA[3] = {aPos[0], aPos[1], aPos[2]}, aTexA[3] = {aTex[0], aTex[1], aTex[2]};
		const ColorRGBA aColorA[3] = {aColor[0], aColor[1], aColor[2]};
		ShotDrawTriangle(Layer, aPosA, aTexA, aColorA, Y0, Y1, pStrip, OutW);
		const vec2 aPosB[3] = {aPos[1], aPos[3], aPos[2]}, aTexB[3] = {aTex[1], aTex[3], aTex[2]};
		const ColorRGBA aColorB[3] = {aColor[1], aColor[3], aColor[2]};
		ShotDrawTriangle(Layer, aPosB, aTexB, aColorB, Y0, Y1, pStrip, OutW);
	}
}

// groups that stay on the screen above the game layer (vignettes, menus, snow, texts)
static bool ShotIsOverlayGroup(const CEditorMap *pMap, const CLayerGroup *pGroup)
{
	if(std::max(pGroup->m_ParallaxX, pGroup->m_ParallaxY) >= 50)
		return false;
	for(const auto &pOther : pMap->m_vpGroups)
	{
		if(pOther.get() == pGroup)
			return false;
		if(pOther == pMap->m_pGameGroup)
			return true;
	}
	return false;
}

void CEditor::StartMapDrawing(float Scale)
{
	// where each group's content is in the picture: like the camera shot with "fit" (each place shows what the game
	// shows behind a camera on that place; far backgrounds are made bigger where needed to fill the picture)
	const vec2 AreaSize = vec2(s_Shot.m_OutW, s_Shot.m_OutH) * Scale;
	const vec2 AreaCenter = s_Shot.m_AreaPos + AreaSize / 2.0f;
	const CScreenRect GameScreen = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
	const float Fill = std::max(GameScreen.Width() / AreaSize.x, GameScreen.Height() / AreaSize.y);
	s_Draw.m_vLayers.clear();
	for(const auto &pGroup : Map()->m_vpGroups)
	{
		// screen overlays (menus, texts, vignettes) are left out in both looks: stretched over the whole map they hide it
		if(!pGroup->m_Visible || ShotIsOverlayGroup(Map(), pGroup.get()))
			continue;
		const float Parallax = std::max(pGroup->m_ParallaxX, pGroup->m_ParallaxY) / 100.0f;
		float Rate = Parallax;
		if(s_ShotPreview)
		{
			// ddnet.org map preview: its view is 1000 high at zoom 1, parallax 0,0 groups always at zoom 4 (250 high)
			Rate = pGroup->m_ParallaxX == 0 && pGroup->m_ParallaxY == 0 ? 250.0f / AreaSize.y : 1.0f;
		}
		else if(Parallax < 0.5f)
			Rate = s_ShotBgZoom == 0 ? std::max(Parallax, Fill) : GameScreen.Width() * s_ShotBgZoom / AreaSize.x;
		if(Rate <= 0.0f)
			continue;
		const vec2 Middle = vec2(pGroup->m_OffsetX, pGroup->m_OffsetY) + AreaCenter * vec2(pGroup->m_ParallaxX, pGroup->m_ParallaxY) / 100.0f;
		SShotDrawLayer Base;
		Base.m_Bx = Middle.x - AreaCenter.x * Rate + (s_Shot.m_AreaPos.x + 0.5 * Scale) * Rate;
		Base.m_By = Middle.y - AreaCenter.y * Rate + (s_Shot.m_AreaPos.y + 0.5 * Scale) * Rate;
		Base.m_D = Scale * Rate;
		Base.m_Clip = pGroup->m_UseClipping != 0 && !s_ShotPreview;
		Base.m_ClipX0 = (pGroup->m_ClipX - s_Shot.m_AreaPos.x) / Scale;
		Base.m_ClipY0 = (pGroup->m_ClipY - s_Shot.m_AreaPos.y) / Scale;
		Base.m_ClipX1 = (pGroup->m_ClipX + pGroup->m_ClipW - s_Shot.m_AreaPos.x) / Scale;
		Base.m_ClipY1 = (pGroup->m_ClipY + pGroup->m_ClipH - s_Shot.m_AreaPos.y) / Scale;
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			if(!pLayer->m_Visible || pLayer->IsEntitiesLayer() || (pLayer->m_Type != LAYERTYPE_TILES && pLayer->m_Type != LAYERTYPE_QUADS))
				continue;
			SShotDrawLayer Layer = Base;
			Layer.m_pLayer = pLayer;
			const int Image = pLayer->m_Type == LAYERTYPE_TILES ? std::static_pointer_cast<CLayerTiles>(pLayer)->m_Image : std::static_pointer_cast<CLayerQuads>(pLayer)->m_Image;
			if(Image >= 0 && Image < (int)Map()->m_vpImages.size() && Map()->m_vpImages[Image]->m_pData && Map()->m_vpImages[Image]->m_Width > 0)
				Layer.m_pImage = Map()->m_vpImages[Image];
			else if(s_ShotPreview && pLayer->m_Type == LAYERTYPE_TILES)
				continue; // the preview leaves out tile layers without a tileset
			s_Draw.m_vLayers.push_back(std::move(Layer));
		}
	}
	s_Draw.m_Row = 0;
	s_Draw.m_Active = true;
}

void CEditor::UpdateMapDrawing()
{
	const int64_t Start = time_get();
	while(s_Draw.m_Row < s_Shot.m_OutH)
	{
		const int Y0 = s_Draw.m_Row, Y1 = std::min(s_Shot.m_OutH, Y0 + SHOT_DRAW_STRIP);
		const int OutW = s_Shot.m_OutW;
		if(s_ShotPreview)
			memset(s_Shot.m_pStrip, 128, (size_t)OutW * (Y1 - Y0) * 3); // the preview's gray
		else
			mem_zero(s_Shot.m_pStrip, (size_t)OutW * (Y1 - Y0) * 3);
		for(const SShotDrawLayer &Layer : s_Draw.m_vLayers)
		{
			if(Layer.m_pLayer->m_Type == LAYERTYPE_TILES)
			{
				const CLayerTiles *pTiles = static_cast<const CLayerTiles *>(Layer.m_pLayer.get());
				for(int Y = Y0; Y < Y1; Y++)
					ShotDrawTilesRow(Layer, pTiles, Y, s_Shot.m_pStrip + (size_t)(Y - Y0) * OutW * 3, OutW);
			}
			else
				ShotDrawQuads(Layer, static_cast<const CLayerQuads *>(Layer.m_pLayer.get()), Y0, Y1, s_Shot.m_pStrip, OutW);
		}
		bool Ok = ShotPngRows(s_Shot.m_pStrip, (size_t)OutW * 3, Y1 - Y0);
		s_Draw.m_Row = Y1;
		const bool Done = s_Draw.m_Row >= s_Shot.m_OutH;
		if(Ok && Done)
			Ok = ShotPngEnd();
		if(!Ok || Done)
		{
			ShotPngClose();
			if(!Ok)
				Storage()->RemoveFile(s_Shot.m_aPath, IStorage::TYPE_SAVE);
			s_Draw.m_Active = false;
			s_Draw.m_vLayers.clear();
			if(Ok)
				ShowFileDialogError("Map picture saved (%d × %d): %s", s_Shot.m_OutW, s_Shot.m_OutH, s_Shot.m_aWholePath);
			else
				ShowFileDialogError("The map picture could not be written.");
			s_Shot.m_aPath[0] = '\0';
			return;
		}
		if(time_get() - Start > time_freq() / 25) // the editor keeps running between strips
			break;
	}
}

bool CEditor::MapShotBusy() const
{
	return m_MapShotStep != 0 || s_Draw.m_Active;
}

float CEditor::MapShotProgress() const
{
	if(s_Draw.m_Active)
		return s_Shot.m_OutH > 0 ? (float)s_Draw.m_Row / s_Shot.m_OutH : 0.0f;
	if(m_MapShotStep != 0)
		return s_Shot.m_Nx * s_Shot.m_Ny > 0 ? (float)s_Shot.m_Piece / (s_Shot.m_Nx * s_Shot.m_Ny) : 0.0f;
	return 0.0f;
}

void CEditor::UpdateMapScreenshot()
{
	if(s_Draw.m_Active)
	{
		UpdateMapDrawing();
		return;
	}
	if(m_MapShotStep == 0)
		return;
	const bool GroupsSame = s_Shot.m_vGroupOffsets.size() == Map()->m_vpGroups.size();
	auto Finish = [&](const char *pMessage, bool Saved = false) {
		ShotPngClose();
		if(!Saved && s_Shot.m_aPath[0])
			Storage()->RemoveFile(s_Shot.m_aPath, IStorage::TYPE_SAVE);
		s_Shot.m_aPath[0] = '\0';
		if(GroupsSame)
			for(size_t g = 0; g < Map()->m_vpGroups.size(); g++)
			{
				Map()->m_vpGroups[g]->m_OffsetX = s_Shot.m_vGroupOffsets[g].x;
				Map()->m_vpGroups[g]->m_OffsetY = s_Shot.m_vGroupOffsets[g].y;
			}
		m_GuiActive = m_MapShotOldGui;
		MapView()->Zoom()->SetValueInstant(m_MapShotOldZoom);
		MapView()->SetEditorOffset(m_MapShotOldEditorOffset);
		MapView()->SetWorldOffset(m_MapShotOldOffset);
		s_Shot.m_Frame.Free();
		m_MapShotStep = 0;
		if(pMessage)
			ShowFileDialogError("%s", pMessage);
	};
	if(!Map()->m_pGameLayer || !GroupsSame)
	{
		Finish(nullptr);
		return;
	}

	// a piece was taken last frame: put it into the big picture
	if(s_Shot.m_Phase == 2)
	{
		CImageInfo &Frame = s_Shot.m_Frame;
		if(!Frame.m_pData)
		{
			Finish("The screenshot failed (the window must be active).");
			return;
		}
		// the piece into its place in the strip, as RGB; a frame with another size than the screen (high DPI) is scaled
		const int Col = s_Shot.m_Piece % s_Shot.m_Nx, RowOfPieces = s_Shot.m_Piece / s_Shot.m_Nx;
		const int Px = Col * s_Shot.m_PieceW;
		const int Py = RowOfPieces * s_Shot.m_PieceH;
		const int CopyW = std::max(0, std::min(s_Shot.m_PieceW, s_Shot.m_OutW - Px));
		const int Rows = std::max(0, std::min(s_Shot.m_PieceH, s_Shot.m_OutH - Py));
		const int FrameW = (int)Frame.m_Width, FrameH = (int)Frame.m_Height;
		const size_t Pixel = Frame.PixelSize();
		if(FrameW > 0 && FrameH > 0 && Pixel >= 3)
			for(int y = 0; y < Rows; y++)
			{
				const int Sy = std::min(FrameH - 1, (int)((long long)y * FrameH / s_Shot.m_PieceH));
				uint8_t *pDst = s_Shot.m_pStrip + ((size_t)y * s_Shot.m_OutW + Px) * 3;
				const uint8_t *pRow = Frame.m_pData + (size_t)Sy * FrameW * Pixel;
				for(int x = 0; x < CopyW; x++)
				{
					const int Sx = std::min(FrameW - 1, (int)((long long)x * FrameW / s_Shot.m_PieceW));
					mem_copy(pDst + (size_t)x * 3, pRow + (size_t)Sx * Pixel, 3);
				}
			}
		Frame.Free();
		s_Shot.m_Piece++;
		s_Shot.m_Phase = 0;
		// a whole row of pieces: into the file
		if(Col == s_Shot.m_Nx - 1)
		{
			if(!ShotPngRows(s_Shot.m_pStrip, (size_t)s_Shot.m_OutW * 3, Rows))
			{
				Finish("The map screenshot could not be written.");
				return;
			}
			mem_zero(s_Shot.m_pStrip, s_Shot.m_StripSize);
		}
		if(s_Shot.m_Piece >= s_Shot.m_Nx * s_Shot.m_Ny)
		{
			// all pieces: finish the file
			if(!ShotPngEnd())
			{
				Finish("The map screenshot could not be written.");
				return;
			}
			char aMessage[IO_MAX_PATH_LENGTH + 64];
			str_format(aMessage, sizeof(aMessage), "Map screenshot saved (%d × %d): %s", s_Shot.m_OutW, s_Shot.m_OutH, s_Shot.m_aWholePath);
			Finish(aMessage, true);
			return;
		}
	}

	// the camera on this piece, without the editor interface; the groups are placed by MapShotGroupMapping
	m_GuiActive = false;
	const int i = s_Shot.m_Piece % s_Shot.m_Nx, j = s_Shot.m_Piece / s_Shot.m_Nx;
	const vec2 PieceWorld = vec2(s_Shot.m_PieceW, s_Shot.m_PieceH) * s_Shot.m_Scale;
	const vec2 Center = s_Shot.m_AreaPos + vec2((i + 0.5f) * PieceWorld.x, (j + 0.5f) * PieceWorld.y);
	const CScreenRect ScreenRect = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
	MapView()->Zoom()->SetValueInstant(PieceWorld.x / ScreenRect.Width() * 100.0f);
	MapView()->SetEditorOffset(vec2(0.0f, 0.0f));
	MapView()->SetWorldOffset(Center);
	if(s_Shot.m_Phase == 1)
		Graphics()->CaptureNextFrame(&s_Shot.m_Frame);
	s_Shot.m_Phase++;
}

// where a group is drawn in the current piece: each cell shows the group as the game does with the camera on the cell
bool CEditor::MapShotGroupMapping(const CLayerGroup *pGroup, CScreenRect *pRect) const
{
	if(m_MapShotStep == 0 || s_Shot.m_Nx <= 0)
		return false;
	if(pGroup->m_ParallaxX == 100 && pGroup->m_ParallaxY == 100)
		return false; // the editor already draws it right
	const int i = s_Shot.m_Piece % s_Shot.m_Nx, j = s_Shot.m_Piece / s_Shot.m_Nx;
	const vec2 PieceSize = vec2(s_Shot.m_PieceW, s_Shot.m_PieceH) * s_Shot.m_Scale;
	const float ParallaxZoom = std::clamp((float)std::max(pGroup->m_ParallaxX, pGroup->m_ParallaxY), 0.0f, 100.0f);
	if(ParallaxZoom < 50.0f)
	{
		// a far background: drawn once for the whole picture, with the camera on the middle of the picture,
		// zoomed out by the background zoom (1 = one game screen), then made bigger to fill the picture
		const vec2 AreaSize = vec2(s_Shot.m_OutW, s_Shot.m_OutH) * s_Shot.m_Scale;
		const vec2 AreaCenter = s_Shot.m_AreaPos + AreaSize / 2.0f;
		if(s_ShotBgZoom == 0)
		{
			// fit: every place of the picture shows what the game shows behind a camera on that place, so the
			// background moves smoothly over the picture. It is made bigger where needed so it fills the picture.
			const CScreenRect GameScreen = Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), 1.0f);
			const float Fill = std::max(GameScreen.Width() / AreaSize.x, GameScreen.Height() / AreaSize.y);
			const float Rate = std::max(std::max(pGroup->m_ParallaxX, pGroup->m_ParallaxY) / 100.0f, Fill);
			const vec2 Middle = vec2(pGroup->m_OffsetX, pGroup->m_OffsetY) + AreaCenter * vec2(pGroup->m_ParallaxX, pGroup->m_ParallaxY) / 100.0f;
			const vec2 PieceTopLeft = s_Shot.m_AreaPos + vec2(i * PieceSize.x, j * PieceSize.y);
			const vec2 TopLeft = Middle + (PieceTopLeft - AreaCenter) * Rate;
			*pRect = CScreenRect(TopLeft.x, TopLeft.y, PieceSize.x * Rate, PieceSize.y * Rate);
			return true;
		}
		const CScreenRect View = Graphics()->MapScreenToWorld(AreaCenter.x, AreaCenter.y, pGroup->m_ParallaxX, pGroup->m_ParallaxY, 100.0f,
			pGroup->m_OffsetX, pGroup->m_OffsetY, Graphics()->ScreenAspect(), s_ShotBgZoom);
		// the middle part of the view with the shape of the picture
		const float PictureAspect = AreaSize.x / AreaSize.y;
		vec2 Crop = View.Size();
		if(PictureAspect > Crop.x / Crop.y)
			Crop.y = Crop.x / PictureAspect;
		else
			Crop.x = Crop.y * PictureAspect;
		const vec2 CropTopLeft = View.m_TopLeft + (View.Size() - Crop) / 2.0f;
		const vec2 PieceFrom = vec2(i * PieceSize.x / AreaSize.x, j * PieceSize.y / AreaSize.y);
		*pRect = CScreenRect(CropTopLeft.x + Crop.x * PieceFrom.x, CropTopLeft.y + Crop.y * PieceFrom.y,
			Crop.x * PieceSize.x / AreaSize.x, Crop.y * PieceSize.y / AreaSize.y);
		return true;
	}
	const int CellX = i / s_Shot.m_CellNx, CellY = j / s_Shot.m_CellNy;
	const int InX = i % s_Shot.m_CellNx, InY = j % s_Shot.m_CellNy;
	const vec2 PieceWorld = PieceSize;
	const vec2 CellWorld = vec2(PieceWorld.x * s_Shot.m_CellNx, PieceWorld.y * s_Shot.m_CellNy);
	const vec2 CellCenter = s_Shot.m_AreaPos + vec2((CellX + 0.5f) * CellWorld.x, (CellY + 0.5f) * CellWorld.y);
	const float Aspect = CellWorld.x / CellWorld.y;
	const float Zoom = CellWorld.x / Graphics()->MapScreenToWorld(0.0f, 0.0f, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Aspect, 1.0f).Width();
	const CScreenRect Cell = Graphics()->MapScreenToWorld(CellCenter.x, CellCenter.y, pGroup->m_ParallaxX, pGroup->m_ParallaxY, ParallaxZoom,
		pGroup->m_OffsetX, pGroup->m_OffsetY, Aspect, Zoom);
	const vec2 Size = vec2(Cell.Width() / s_Shot.m_CellNx, Cell.Height() / s_Shot.m_CellNy);
	*pRect = CScreenRect(Cell.m_TopLeft.x + Size.x * InX, Cell.m_TopLeft.y + Size.y * InY, Size.x, Size.y);
	return true;
}

// screen-fixed groups above the game layer (vignettes, menus, snow, texts) are left out of the map screenshot
bool CEditor::MapShotHidesGroup(const CLayerGroup *pGroup) const
{
	if(m_MapShotStep == 0 || std::max(pGroup->m_ParallaxX, pGroup->m_ParallaxY) >= 50)
		return false;
	for(const auto &pOther : Map()->m_vpGroups)
	{
		if(pOther.get() == pGroup)
			return false; // under the game layer: a background
		if(pOther == Map()->m_pGameGroup)
			return true;
	}
	return false;
}

CUi::EPopupMenuFunctionResult CEditor::PopupMapShot(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	bool Changed = false;
	CUIRect Row;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Map screenshot", 10.0f, TEXTALIGN_MC);

	{
		// the saved sizes: a click takes one, a right click deletes it
		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(12.0f, &Row, &View);
		pEditor->Ui()->DoLabel(&Row, "1. Base size (right click deletes):", 9.0f, TEXTALIGN_ML);
		static int s_aSizeIds[16];
		for(int i = 0; i < (int)s_vShotSizes.size() && i < 16; i++)
		{
			View.HSplitTop(2.0f, nullptr, &View);
			View.HSplitTop(14.0f, &Row, &View);
			char aSize[32];
			str_format(aSize, sizeof(aSize), "%d × %d", s_vShotSizes[i].x, s_vShotSizes[i].y);
			const int Click = pEditor->DoButton_Editor(&s_aSizeIds[i], aSize, i == s_ShotSize, &Row, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Left click: use this size. Right click: delete it.");
			if(Click == 1)
			{
				s_ShotSize = i;
				Changed = true;
			}
			else if(Click == 2)
			{
				s_vShotSizes.erase(s_vShotSizes.begin() + i);
				s_ShotSize = std::clamp(s_ShotSize, 0, std::max(0, (int)s_vShotSizes.size() - 1));
				Changed = true;
				break;
			}
		}
		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_RatioId;
		if(pEditor->DoButton_Editor(&s_RatioId, s_ShotKeepRatio ? "Map shape: on" : "Map shape: off", s_ShotKeepRatio, &Row, BUTTONFLAG_LEFT, "On: H of a new size follows W with the shape of the map (or of the selected area)."))
		{
			s_ShotKeepRatio = !s_ShotKeepRatio;
			Changed = true;
		}
		View.HSplitTop(2.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		CUIRect Left, Right;
		Row.VSplitMid(&Left, &Right, 2.0f);
		static int s_NewWId, s_NewHId;
		s_ShotNewW = pEditor->UiDoValueSelector(&s_NewWId, &Left, "W", s_ShotNewW, 16, SHOT_MAX_SIDE, 10, 1.0f, "Width of a new size.", false, false, IGraphics::CORNER_ALL).m_Value;
		vec2 AreaPos, AreaSize;
		float AreaScale;
		int AreaW, AreaH;
		if(s_ShotKeepRatio && pEditor->MapShotPlan(&AreaPos, &AreaSize, &AreaScale, &AreaW, &AreaH) && AreaSize.x > 0.0f)
		{
			s_ShotNewH = std::clamp((int)std::round(s_ShotNewW * AreaSize.y / AreaSize.x), 1, SHOT_MAX_SIDE);
			char aH[32];
			str_format(aH, sizeof(aH), "H: %d", s_ShotNewH);
			pEditor->Ui()->DoLabel(&Right, aH, 10.0f, TEXTALIGN_MC);
		}
		else
			s_ShotNewH = pEditor->UiDoValueSelector(&s_NewHId, &Right, "H", s_ShotNewH, 16, SHOT_MAX_SIDE, 10, 1.0f, "Height of a new size.", false, false, IGraphics::CORNER_ALL).m_Value;
		View.HSplitTop(2.0f, nullptr, &View);
		View.HSplitTop(14.0f, &Row, &View);
		static int s_SaveSizeId;
		if(pEditor->DoButton_Editor(&s_SaveSizeId, "Add W × H as a base size", 0, &Row, BUTTONFLAG_LEFT, "Add W × H to the base sizes and use it.") && s_vShotSizes.size() < 16)
		{
			s_vShotSizes.emplace_back(s_ShotNewW, s_ShotNewH);
			s_ShotSize = s_vShotSizes.size() - 1;
			Changed = true;
		}

		// the resolution: the chosen size times 1, 2, 4, 8 or 10
		// each button shows the picture it makes, so the size and the resolution are seen together
		View.HSplitTop(4.0f, nullptr, &View);
		View.HSplitTop(12.0f, &Row, &View);
		pEditor->Ui()->DoLabel(&Row, "2. Resolution = base size × N:", 9.0f, TEXTALIGN_ML);
		static int s_aTimesIds[std::size(SHOT_MULTIPLIERS)];
		const int ChosenMultiplier = s_ShotMultiplier;
		int NewMultiplier = ChosenMultiplier;
		int LastW = 0;
		for(size_t m = 0; m < std::size(SHOT_MULTIPLIERS); m++)
		{
			View.HSplitTop(14.0f, &Row, &View);
			View.HSplitTop(2.0f, nullptr, &View);
			vec2 TimesPos, TimesSize;
			float TimesScale;
			int TimesW = 0, TimesH = 0;
			s_ShotMultiplier = SHOT_MULTIPLIERS[m];
			pEditor->MapShotPlan(&TimesPos, &TimesSize, &TimesScale, &TimesW, &TimesH);
			s_ShotMultiplier = ChosenMultiplier;
			char aTimes[64];
			str_format(aTimes, sizeof(aTimes), "x%d resolution: %d × %d%s", SHOT_MULTIPLIERS[m], TimesW, TimesH, TimesW == LastW ? " (limit)" : "");
			LastW = TimesW;
			if(pEditor->DoButton_Editor(&s_aTimesIds[m], aTimes, ChosenMultiplier == SHOT_MULTIPLIERS[m], &Row, BUTTONFLAG_LEFT, "x1 is the base size in the shape of the map; x2, x4, x8, x10 make the same picture with that many times more pixels each way."))
			{
				NewMultiplier = SHOT_MULTIPLIERS[m];
				Changed = true;
			}
		}
		s_ShotMultiplier = NewMultiplier;
	}

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_DrawnId;
	if(pEditor->DoButton_Editor(&s_DrawnId, s_ShotDrawn ? "Way: draw from map data" : "Way: screen pieces", s_ShotDrawn, &Row, BUTTONFLAG_LEFT, "Draw from map data: the tilesets and quads are drawn into the picture row by row; the editor keeps working and the screen doesn't change. Screen pieces: the old way, the camera takes the map piece by piece (shows envelopes and everything the editor draws)."))
	{
		s_ShotDrawn = !s_ShotDrawn;
		if(!s_ShotDrawn)
			s_ShotPreview = false;
		Changed = true;
	}

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_PreviewId;
	if(pEditor->DoButton_Editor(&s_PreviewId, s_ShotPreview ? "Look: ddnet.org map preview" : "Look: TexStudio (fit background)", s_ShotPreview, &Row, BUTTONFLAG_LEFT, "ddnet.org map preview: drawn like ddnet.org/mappreview: all groups the same size, moved by their parallax; parallax 0,0 groups at its fixed zoom (also the ones above the game layer), no clipping, gray where nothing is. TexStudio: far backgrounds are made bigger to fill the picture, overlays left out, \"Background zoom out\" works."))
	{
		s_ShotPreview = !s_ShotPreview;
		if(s_ShotPreview)
			s_ShotDrawn = true;
		Changed = true;
	}

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_AreaId;
	if(pEditor->DoButton_Editor(&s_AreaId, s_ShotOnlyArea ? "Only the selected area: on" : "Only the selected area: off", s_ShotOnlyArea, &Row, BUTTONFLAG_LEFT, "On: the picture is of the last area you selected (while it is your brush). Off: the whole map."))
	{
		s_ShotOnlyArea = !s_ShotOnlyArea;
		Changed = true;
	}

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_FormatId;
	if(pEditor->DoButton_Editor(&s_FormatId, s_ShotJpg ? "Format: JPG" : "Format: PNG", 0, &Row, BUTTONFLAG_LEFT, "PNG: exact pixels. JPG: a much smaller file, at most 65535 pixels a side."))
	{
		s_ShotJpg = !s_ShotJpg;
		Changed = true;
	}
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_WindowsSizeId;
	if(pEditor->DoButton_Editor(&s_WindowsSizeId, s_ShotWindowsSize ? "Opens in Windows: on" : "Opens in Windows: off", s_ShotWindowsSize, &Row, BUTTONFLAG_LEFT, "On: the picture is at most 16384 pixels a side, the biggest the Windows Photos app can open."))
	{
		s_ShotWindowsSize = !s_ShotWindowsSize;
		Changed = true;
	}
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_BgZoomId;
	const int OldBgZoom = s_ShotBgZoom;
	s_ShotBgZoom = pEditor->UiDoValueSelector(&s_BgZoomId, &Row, "Background zoom out", s_ShotBgZoom, 0, 100, 1, 1.0f, "How far the background (groups with parallax under 50) is zoomed out. 0 = fit: all the background pictures fill the picture. 1 = one game screen fills the picture, bigger = smaller background.", false, false, IGraphics::CORNER_ALL).m_Value;
	Changed |= OldBgZoom != s_ShotBgZoom;

	vec2 Pos, Size;
	float Scale;
	int W, H;
	char aInfo[64] = "";
	if(pEditor->MapShotPlan(&Pos, &Size, &Scale, &W, &H))
		str_format(aInfo, sizeof(aInfo), "Picture: %d × %d", W, H);
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, aInfo, 9.0f, TEXTALIGN_MC);

	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_TakeId;
	if(Changed)
		SaveShotSettings(pEditor->Storage());
	if(pEditor->DoButton_Editor(&s_TakeId, "Take screenshot", 0, &Row, BUTTONFLAG_LEFT, "Take the map screenshot now.") && !pEditor->MapShotBusy())
	{
		pEditor->StartMapScreenshot();
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}
