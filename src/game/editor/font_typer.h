#ifndef GAME_EDITOR_FONT_TYPER_H
#define GAME_EDITOR_FONT_TYPER_H

#include "component.h"
#include "letter_finder.h"

#include <base/vmath.h>

#include <engine/graphics.h>

#include <game/client/lineinput.h>
#include <game/client/ui.h>

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

class CLayer;
class CLayerTiles;

class CFontTyper : public CEditorComponent
{
public:
	class CState
	{
	public:
		bool m_Active;
		ivec2 m_TextIndex;
		// column a newline returns to
		std::optional<int> m_LineStart;
		std::shared_ptr<CLayer> m_pLastLayer;
		int m_TilesPlacedSinceActivate;
		// typing with the letters found in the tileset of the layer
		bool m_Analyzed;
		bool m_CursorPlaced;
		bool m_StopWhenReleased;
		std::vector<ivec2> m_vPlacedTiles;

		void Reset();
	};

	void OnInit(CEditor *pEditor) override;
	bool OnInput(const IInput::CEvent &Event) override;
	void Render();

	bool IsActive() const;

	// Finds the letters in the tileset of the selected layer and starts typing with them.
	void AnalyzeTileset();
	bool IsTypingAnalyzed() const;
	// Mouse in the map while typing: left button places the cursor.
	void DoMapInput();

private:
	enum
	{
		LETTER_OFFSET = 1,
		NUMBER_OFFSET = 54,
	};
	std::chrono::nanoseconds m_CursorRenderTime;
	IGraphics::CTextureHandle m_CursorTextTexture;
	CUi::SConfirmPopupContext m_ConfirmActivatePopupContext;
	CLetterTiles m_aLetterTiles;
	char m_aFoundLetters[128];

	bool AddLayerForLetters();
	bool SelectExistingLetterLayer(); // TexStudio: co-create without the right to add layers
	bool AddTextLayer(int Image);
	void StartAnalyzedTyping();
	static bool SelectLetterTileset(const char *pFilename, int StorageType, void *pUser);
	bool OnInputAnalyzed(const IInput::CEvent &Event, const std::shared_ptr<CLayerTiles> &pLayer);
	void TypeCharacter(char Character, const std::shared_ptr<CLayerTiles> &pLayer);
	void PlaceAnalyzedTile(int Index, const std::shared_ptr<CLayerTiles> &pLayer);
	void SetAnalyzedCursor(ivec2 Pos, const std::shared_ptr<CLayerTiles> &pLayer);
	void KeepCursorInView();
	// Shift+click marks the other corner of a text block, Ctrl+C copies it (or the cursor line), Ctrl+V types the clipboard
	bool m_HasSelection = false;
	ivec2 m_SelectionEnd = ivec2(0, 0);
	std::string CopyText(const std::shared_ptr<CLayerTiles> &pLayer);
	void PasteText(const std::shared_ptr<CLayerTiles> &pLayer);
	// types the text at the cursor (new lines go back to the line start)
	void WriteText(const std::string &Text, const std::shared_ptr<CLayerTiles> &pLayer);
	// the text box under the map while typing with found letters: write or paste text there, Write puts it on the map,
	// Copy reads the selected block (or the cursor line) into it; "|" in the box = a new line
	CLineInputBuffered<1024> m_TextBox;
	CUIRect m_TextPanel = {0, 0, 0, 0};
	bool m_TextPanelShown = false;
	void RenderTextPanel(const std::shared_ptr<CLayerTiles> &pLayer);

	void SetCursor();
	void TextModeOff();
	void TextModeOn();
	void SetTile(ivec2 Pos, unsigned char Index, const std::shared_ptr<CLayerTiles> &pLayer);
	void PlaceTile(unsigned char Index, const std::shared_ptr<CLayerTiles> &pLayer);
};

#endif
