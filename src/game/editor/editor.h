/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_EDITOR_EDITOR_H
#define GAME_EDITOR_EDITOR_H

#include "texstudio_lang.h"
#include "collab.h"
#include "doodad_tool.h"
#include "pixel_art.h"
#include "editor_history.h"
#include "editor_server_settings.h"
#include "editor_trackers.h"
#include "editor_ui.h"
#include "font_typer.h"
#include "layer_selector.h"
#include "map_view.h"
#include "quad_art.h"

#include <base/bezier.h>
#include <base/fs.h>

#include <engine/editor.h>
#include <engine/graphics.h>

#include <game/client/ui.h>
#include <game/client/ui_listbox.h>
#include <game/editor/enums.h>
#include <game/editor/envelope_editor.h>
#include <game/editor/file_browser.h>
#include <game/editor/mapitems/envelope.h>
#include <game/editor/mapitems/layer.h>
#include <game/editor/mapitems/layer_front.h>
#include <game/editor/mapitems/layer_game.h>
#include <game/editor/mapitems/layer_group.h>
#include <game/editor/mapitems/layer_quads.h>
#include <game/editor/mapitems/layer_sounds.h>
#include <game/editor/mapitems/layer_speedup.h>
#include <game/editor/mapitems/layer_switch.h>
#include <game/editor/mapitems/layer_tele.h>
#include <game/editor/mapitems/layer_tiles.h>
#include <game/editor/mapitems/layer_tune.h>
#include <game/editor/mapitems/map.h>
#include <game/editor/prompt.h>
#include <game/editor/quick_action.h>
#include <game/mapitems.h>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

template<typename T>
using FDropdownRenderCallback = std::function<void(const T &, char (&aOutput)[128], std::vector<STextColorSplit> &)>;

// CEditor SPECIFIC
enum
{
	MODE_LAYERS = 0,
	MODE_IMAGES,
	MODE_SOUNDS,

	NUM_MODES,
};

enum
{
	DIALOG_NONE = 0,
	DIALOG_FILE,
	DIALOG_MAPSETTINGS_ERROR,
	DIALOG_QUICK_PROMPT,

	// The font typer component sets m_Dialog
	// while it is active to make sure no other component
	// interprets the key presses
	DIALOG_PSEUDO_FONT_TYPER,
};

class CProperty
{
public:
	CProperty(const char *pName, int Value, int Type, int Min, int Max) :
		m_pName(pName), m_Value(Value), m_Type(Type), m_Min(Min), m_Max(Max) {}

	CProperty(std::nullptr_t) :
		m_pName(nullptr), m_Value(0), m_Type(0), m_Min(0), m_Max(0) {}

	const char *m_pName;
	int m_Value;
	int m_Type;
	int m_Min;
	int m_Max;
};

enum
{
	PROPTYPE_NULL = 0,
	PROPTYPE_BOOL,
	PROPTYPE_INT,
	PROPTYPE_ANGLE_SCROLL,
	PROPTYPE_COLOR,
	PROPTYPE_IMAGE,
	PROPTYPE_ENVELOPE,
	PROPTYPE_SHIFT,
	PROPTYPE_SOUND,
	PROPTYPE_AUTOMAPPER,
	PROPTYPE_AUTOMAPPER_REFERENCE,
};

class CEditorImage;

class CEditor : public IEditor
{
	friend class CEditorCollab;
	friend class CEditorPixelArt;
	friend class CFontTyper;

	class IInput *m_pInput = nullptr;
	class IClient *m_pClient = nullptr;
	class IConfigManager *m_pConfigManager = nullptr;
	class CConfig *m_pConfig = nullptr;
	class IEngine *m_pEngine = nullptr;
	class IGraphics *m_pGraphics = nullptr;
	class ITextRender *m_pTextRender = nullptr;
	class ISound *m_pSound = nullptr;
	class IStorage *m_pStorage = nullptr;
	CRenderMap m_RenderMap;
	CUi m_UI;
	CEditorLang m_Lang; // TexStudio: Russian editor texts

	std::vector<std::reference_wrapper<CEditorComponent>> m_vComponents;
	CMapView m_MapView;
	CEnvelopeEditor m_EnvelopeEditor;
	CLayerSelector m_LayerSelector;
	CFileBrowser m_FileBrowser;
	CPrompt m_Prompt;
	CFontTyper m_FontTyper;
	CQuadKnife m_QuadKnife;
	CEditorCollab m_Collab;
	CEditorPixelArt m_PixelArt;

	IGraphics::CTextureHandle m_EntitiesTexture;

	IGraphics::CTextureHandle m_FrontTexture;
	IGraphics::CTextureHandle m_TeleTexture;
	IGraphics::CTextureHandle m_SpeedupTexture;
	IGraphics::CTextureHandle m_SwitchTexture;
	IGraphics::CTextureHandle m_TuneTexture;

	enum EPreviewState
	{
		PREVIEW_UNLOADED,
		PREVIEW_LOADED,
		PREVIEW_ERROR,
	};

	std::shared_ptr<CLayerGroup> m_apSavedBrushes[10];
	static constexpr ColorRGBA ms_DefaultPropColor = ColorRGBA(1, 1, 1, 0.5f);

public:
	class IInput *Input() const { return m_pInput; }
	// TexStudio: the co-create connection of the open map tab (or a free one); several servers at once, one per tab
	CEditorCollab *Collab();
	bool GamePasswordForAddress(const char *pAddress, char *pPassword, int PasswordSize) const override;
	CEditorCollab *CollabOf(const CEditorMap *pMap); // the connection whose map this is, or nullptr
	bool AnyCollabMap(const CEditorMap *pMap) { return CollabOf(pMap) != nullptr; }
	CEditorCollab *FreeCollab(const CEditorCollab *pNot = nullptr); // an idle connection (a new one when none)
	template<typename F>
	void ForEachCollab(F Fn)
	{
		Fn(m_Collab);
		for(auto &pCollab : m_vpExtraCollabs)
			Fn(*pCollab);
	}
	std::vector<std::unique_ptr<CEditorCollab>> m_vpExtraCollabs;
	// TexStudio: the co-create servers and game you were on are written at quit and joined again at start
	bool m_ConnectionsRestored = false;
	// TexStudio: a map loaded in place of this one takes over its textures of the same images (co-create updates)
	CEditorMap *m_pTextureDonor = nullptr;
	char m_aLastGameAddress[128] = ""; // the game server you are on (kept while playing: at quit the client already left)
	void TrackGameAddress();
	void SaveConnections();
	void RestoreConnections();
	// TexStudio multi-session editor: shared state file, last-used session wins
	void UpdateSharedSessionState(bool Force = false);
	bool LoadSharedSessionState(bool OnlyIfNewer);
	bool m_SharedSessionLoaded = false;
	int64_t m_SharedSessionTime = 0; // timestamp of shared state we wrote/loaded
	float m_LastSharedSessionCheck = -1.0f;
	std::string m_LastSharedSessionKey;
	class IClient *Client() const { return m_pClient; }
	class IConfigManager *ConfigManager() const { return m_pConfigManager; }
	class CConfig *Config() const { return m_pConfig; }
	class IEngine *Engine() const { return m_pEngine; }
	class IGraphics *Graphics() const { return m_pGraphics; }
	class ISound *Sound() const { return m_pSound; }
	class ITextRender *TextRender() const { return m_pTextRender; }
	class IStorage *Storage() const { return m_pStorage; }
	CUi *Ui() { return &m_UI; }
	CRenderMap *RenderMap() { return &m_RenderMap; }

	CEditorMap *Map();
	const CEditorMap *Map() const;
	CMapView *MapView() { return &m_MapView; }
	const CMapView *MapView() const { return &m_MapView; }
	CQuadKnife *QuadKnife() { return &m_QuadKnife; }
	CFontTyper *FontTyper() { return &m_FontTyper; }
	CEditorPixelArt *PixelArt() { return &m_PixelArt; }
	void SaveCamera(const char *pMapFilename);
	void AskMapFileHandler();
	void SaveMapHandlerChoice(bool TexStudio);
	// TexStudio updates (texstudio_update.cpp): checked when the client starts, and by the update button
	void HandleTexStudioUpdate();
	void CheckTexStudioUpdate(bool Manual);
	void SaveMapsForUpdate();
	void LoadCamera(const char *pMapFilename);
	// TexStudio: your own view of a map (camera, hidden groups/layers, Zoom/detail buttons; on co-create servers also the
	// area/zone view buttons), kept per map name / per co-create server in editor/view/, saved when it changes
	bool MapViewKey(char *pKey, int KeySize);
	void SaveMapView(bool Force = false);
	bool LoadMapView(); // false: no saved view of this map / server yet
	std::string m_LastViewKey, m_LastViewText;
	float m_LastViewCheck = 0.0f;
	const CQuadKnife *QuadKnife() const { return &m_QuadKnife; }
	CLayerSelector *LayerSelector() { return &m_LayerSelector; }

	void FillGameTiles(EGameTileOp FillTile) const;
	bool CanFillGameTiles() const;
	void AddQuadOrSound();
	void AddGroup();
	void AddSoundLayer();
	void AddTileLayer();
	void AddQuadsLayer();
	void AddSwitchLayer();
	void AddSwitch2Layer();
	void AddTele2Layer();
	void AddFrontLayer();
	void AddTuneLayer();
	void AddSpeedupLayer();
	void AddTeleLayer();
	void DeleteSelectedLayer();
	void LayerSelectImage();
	bool IsNonGameTileLayerSelected() const;
	void MapDetails();
	void TestMapLocally();
	void GotoPosition();
#define REGISTER_QUICK_ACTION(name, text, callback, disabled, active, button_color, description) CQuickAction m_QuickAction##name;
#include <game/editor/quick_actions.h>
#undef REGISTER_QUICK_ACTION

	CEditor() :
#define REGISTER_QUICK_ACTION(name, text, callback, disabled, active, button_color, description) m_QuickAction##name(text, description, callback, disabled, active, button_color),
#include <game/editor/quick_actions.h>
#undef REGISTER_QUICK_ACTION
		m_Dialog(DIALOG_NONE)
	{
		m_EntitiesTexture.Invalidate();
		m_FrontTexture.Invalidate();
		m_TeleTexture.Invalidate();
		m_SpeedupTexture.Invalidate();
		m_SwitchTexture.Invalidate();
		m_TuneTexture.Invalidate();

		m_Mode = MODE_LAYERS;

		m_BrushColorEnabled = true;

		m_PopupEventActivated = false;
		m_PopupEventWasActivated = false;

		m_ToolbarPreviewSound = -1;

		m_SelectEntitiesImage = "DDNet";

		m_ShowMousePointer = true;

		m_GuiActive = true;

		m_ShowTileInfo = SHOW_TILE_OFF;

		for(size_t i = 0; i < std::size(m_aSavedColors); ++i)
		{
			m_aSavedColors[i] = color_cast<ColorRGBA>(ColorHSLA(i / (float)std::size(m_aSavedColors), 1.0f, 0.5f));
		}

		m_CheckerTexture.Invalidate();
		for(auto &CursorTexture : m_aCursorTextures)
			CursorTexture.Invalidate();

		m_CursorType = CURSOR_NORMAL;

		// DDRace

		m_TeleNumber = 1;
		m_TeleCheckpointNumber = 1;
		m_ViewTeleNumber = 0;

		m_TuningNumber = 1;
		m_ViewTuning = 0;

		m_SwitchNumber = 1;
		m_SwitchDelay = 0;
		m_SpeedupForce = 50;
		m_SpeedupMaxSpeed = 0;
		m_SpeedupAngle = 0;
		m_LargeLayerWasWarned = false;
		m_PreventUnusedTilesWasWarned = false;
		m_AllowPlaceUnusedTiles = EUnusedEntities::NOT_ALLOWED;
		m_BrushDrawDestructive = true;
	}

	void Init() override;
	void OnUpdate() override;
	// TexStudio: co-create keeps running while you play (it paused before: the host's map didn't grow for new zones and
	// the others waited)
	void OnBackgroundUpdate() override
	{
		// TexStudio: finished saves must complete while playing too, else a co-create
		// Ctrl+S followed by switching to the game never sends the save to the server
		HandleWriterFinishJobs();
		TrackGameAddress();
		ForEachCollab([](CEditorCollab &Collab) {
			Collab.m_Background = true;
			Collab.OnUpdate();
			Collab.m_Background = false;
			Collab.UpdateGameRcon();
		});
	}
	void OnRender() override;
	void OnActivate() override;
	void OnWindowResize() override;
	void OnClose() override;
	void OnQuit() override;
	void OnDialogClose();
	bool HasUnsavedData() const override;
	void UpdateMentions() override { m_Mentions++; }
	void ResetMentions() override { m_Mentions = 0; }
	void OnIngameMoved() override { m_IngameMoved = true; }
	void ResetIngameMoved() override { m_IngameMoved = false; }

	void HandleCursorMovement();
	void OnInput(const IInput::CEvent &Event);
	void MouseAxisLock(vec2 &CursorRel);
	vec2 m_MouseAxisInitialPos = vec2(0.0f, 0.0f);
	enum class EAxisLock
	{
		START,
		NONE,
		HORIZONTAL,
		VERTICAL,
	} m_MouseAxisLockState = EAxisLock::START;

	/**
	 * Global time when the autosave was last updated in the @link HandleAutosave @endlink function.
	 * This is used so that the autosave does not immediately activate when reopening the editor after
	 * a longer time of inactivity, as autosaves are only updated while the editor is open.
	 */
	float m_LastAutosaveUpdateTime = -1.0f;
	void HandleAutosave();
	// crash recovery: modified maps are saved with the time in the name and the open maps are written to a
	// session file, which a clean exit removes; when it is still there at the next start, the maps are opened
	~CEditor() override;
	void HandleCrashRecovery();
	bool m_CrashRecoveryChecked = false;
	float m_LastSessionWriteTime = -1.0f;
	std::string m_LastSessionText;
	std::deque<std::shared_ptr<CDataFileWriterFinishJob>> m_WriterFinishJobs;
	void HandleWriterFinishJobs();
	bool IsSaving(const char *pFilename) const;
	void UpdateMapDisplayNames();

	// TODO: The name of the ShowFileDialogError function is not accurate anymore, this is used for generic error messages.
	//       Popups in UI should be shared_ptrs to make this even more generic.
	class CStringKeyComparator
	{
	public:
		bool operator()(const char *pLhs, const char *pRhs) const;
	};
	std::map<const char *, CUi::SMessagePopupContext *, CStringKeyComparator> m_PopupMessageContexts;
	[[gnu::format(printf, 2, 3)]] void ShowFileDialogError(const char *pFormat, ...);
	[[gnu::format(printf, 2, 3)]] void ShowNotice(const char *pFormat, ...); // TexStudio: a centered message with OK

	void Reset();
	void AddDefaultMap();
	void CloseMap(size_t Index, bool Confirm);
	bool Save(const char *pFilename) override;
	bool Load(const char *pFilename, int StorageType) override;
	bool HandleMapDrop(const char *pFilename, int StorageType) override;
	void LoadIngameMap();
	void Render();

	void UpdateBrushPicker();
	void RenderPressedKeys(CUIRect View);
	void RenderSavingIndicator(CUIRect View);
	void FreeDynamicPopupMenus();
	void UpdateColorPipette();
	void RenderMousePointer();
	void RenderIngameEntities(const CLayerGroup &Group, const CLayerTiles &TilesLayer);

	template<typename E>
	SEditResult<E> DoPropertiesWithState(CUIRect *pToolbox, CProperty *pProps, int *pIds, int *pNewVal, const std::vector<ColorRGBA> &vColors = {});
	int DoProperties(CUIRect *pToolbox, CProperty *pProps, int *pIds, int *pNewVal, const std::vector<ColorRGBA> &vColors = {});

	CUi::SColorPickerPopupContext m_ColorPickerPopupContext;
	const void *m_pColorPickerPopupActiveId = nullptr;
	void DoColorPickerButton(const void *pId, const CUIRect *pRect, ColorRGBA Color, const std::function<void(ColorRGBA Color)> &SetColor);

	int m_Mode;
	int m_Dialog;
	bool m_CloseMapAfterSave = false;
	char m_aTooltip[2048] = "";

	bool m_BrushColorEnabled;

	enum
	{
		POPEVENT_EXIT = 0,
		POPEVENT_CLOSE_MAP,
		POPEVENT_LARGELAYER,
		POPEVENT_PREVENTUNUSEDTILES,
		POPEVENT_IMAGEDIV16,
		POPEVENT_IMAGE_MAX,
		POPEVENT_SOUND_MAX,
		POPEVENT_PLACE_BORDER_TILES,
		POPEVENT_TILE_ART_BIG_IMAGE,
		POPEVENT_TILE_ART_MANY_COLORS,
		POPEVENT_TILE_ART_TOO_MANY_COLORS,
		POPEVENT_QUAD_ART_BIG_IMAGE,
		POPEVENT_REMOVE_USED_IMAGE,
		POPEVENT_REMOVE_USED_SOUND,
		POPEVENT_RESTART_SERVER,
		POPEVENT_RESTARTING_SERVER,
	};

	int m_PopupEventType;
	int m_PopupEventActivated;
	int m_PopupEventWasActivated;
	bool m_LargeLayerWasWarned;
	bool m_PreventUnusedTilesWasWarned;

	enum class EUnusedEntities
	{
		ALLOWED_IMPLICIT = -1,
		NOT_ALLOWED = 0,
		ALLOWED_EXPLICIT = 1,
	};
	EUnusedEntities m_AllowPlaceUnusedTiles;
	bool IsAllowPlaceUnusedTiles() const;

	bool m_BrushDrawDestructive;
	bool m_CircleBrushEnabled = false;
	bool m_BucketEnabled = false;
	int m_CircleBrushSize = 5;
	// holding the circle button changes the size with the mouse
	bool m_CircleButtonHeld = false;
	bool m_CircleSizeAdjusted = false;
	bool m_CircleSizeDragging = false;
	// shift and moving the mouse on the map changes the size too (with ctrl slower), the circle and cursor stay in place meanwhile
	bool m_CircleCtrlSizing = false;
	vec2 m_CircleSizePos = vec2(0.0f, 0.0f);
	float m_CircleSizeMouseDelta = 0.0f; // window pixels moved while shift resizes the circle
	// shift and moving the mouse scales a brush of quads, the brush stays in place meanwhile
	bool m_QuadBrushScaling = false;
	float m_QuadBrushScaleDrag = 0.0f;
	vec2 m_QuadBrushScalePos = vec2(0.0f, 0.0f);
	std::vector<std::vector<CQuad>> m_vvQuadBrushScaleBase;
	void UpdateQuadBrushScale();
	void RenderQuadBrushScale();
	float m_CircleSizeDrag = 0.0f;
	void UpdateCircleSizeDrag();
	void RenderCircleSizeDrag();
	void SetBucketCircleOff();

	int m_Mentions = 0;
	bool m_IngameMoved = false;

	int m_ToolbarPreviewSound;

	std::vector<std::string> m_vSelectEntitiesFiles;
	std::string m_SelectEntitiesImage;

	bool m_ShowMousePointer;
	bool m_GuiActive;

	const void *m_pContainerPanned;
	const void *m_pContainerPannedLast;

	enum EShowTile
	{
		SHOW_TILE_OFF,
		SHOW_TILE_DECIMAL,
		SHOW_TILE_HEXADECIMAL
	};
	EShowTile m_ShowTileInfo;

	enum EExtraEditor
	{
		EXTRAEDITOR_NONE = -1,
		EXTRAEDITOR_ENVELOPES,
		EXTRAEDITOR_SERVER_SETTINGS,
		EXTRAEDITOR_HISTORY,
		NUM_EXTRAEDITORS,
	};
	EExtraEditor m_ActiveExtraEditor = EXTRAEDITOR_NONE;
	float m_aExtraEditorSplits[NUM_EXTRAEDITORS] = {250.0f, 250.0f, 250.0f};
	float m_ToolBoxWidth = 100.0f;

	bool m_ShowEnvelopePreview = false;
	enum class EEnvelopePreview
	{
		NONE,
		SELECTED,
		ALL,
	};
	EEnvelopePreview m_ActiveEnvelopePreview = EEnvelopePreview::NONE;
	enum class EQuadEnvelopePointOperation
	{
		NONE = 0,
		MOVE,
		ROTATE,
	};
	EQuadEnvelopePointOperation m_QuadEnvelopePointOperation = EQuadEnvelopePointOperation::NONE;

	bool m_ShowPicker = false;
	bool m_ShowPickerToggle = false;

	// Color palette and pipette
	ColorRGBA m_aSavedColors[8];
	ColorRGBA m_PipetteColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	bool m_ColorPipetteActive = false;

	IGraphics::CTextureHandle m_CheckerTexture;

	enum ECursorType
	{
		CURSOR_NORMAL,
		CURSOR_RESIZE_V,
		CURSOR_RESIZE_H,
		NUM_CURSORS
	};
	IGraphics::CTextureHandle m_aCursorTextures[ECursorType::NUM_CURSORS];
	ECursorType m_CursorType;

	IGraphics::CTextureHandle GetEntitiesTexture();

	std::unique_ptr<CEditorMap> m_pToolsMap;
	std::shared_ptr<CLayerGroup> m_pBrush;
	std::shared_ptr<CEnvelope> m_pCopiedEnvelope; // stays when switching to another map
	std::shared_ptr<CLayerTiles> m_pTilesetPicker;
	std::shared_ptr<CLayerQuads> m_pQuadsetPicker;

	const void *m_pUiGotContext = nullptr;

	CMapSettingsBackend m_MapSettingsBackend;

	// editor_ui.cpp
	void UpdateTooltip(const void *pId, const CUIRect *pRect, const char *pToolTip);
	ColorRGBA GetButtonColor(const void *pId, int Checked);
	int DoButtonLogic(const void *pId, int Checked, const CUIRect *pRect, int Flags, const char *pToolTip);
	int DoButton_Editor(const void *pId, const char *pText, int Checked, const CUIRect *pRect, int Flags, const char *pToolTip);
	int DoButton_Env(const void *pId, const char *pText, int Checked, const CUIRect *pRect, const char *pToolTip, ColorRGBA Color, int Corners);
	int DoButton_Ex(const void *pId, const char *pText, int Checked, const CUIRect *pRect, int Flags, const char *pToolTip, int Corners, float FontSize = EditorFontSizes::MENU, int Align = TEXTALIGN_MC);
	int DoButton_FontIcon(const void *pId, const char *pText, int Checked, const CUIRect *pRect, int Flags, const char *pToolTip, int Corners, float FontSize = 10.0f);
	int DoButton_MenuItem(const void *pId, const char *pText, int Checked, const CUIRect *pRect, int Flags = BUTTONFLAG_LEFT, const char *pToolTip = nullptr);
	int DoButton_DraggableEx(const void *pId, const char *pText, int Checked, const CUIRect *pRect, bool *pClicked, bool *pAbrupted, int Flags, const char *pToolTip = nullptr, int Corners = IGraphics::CORNER_ALL, float FontSize = 10.0f);
	bool DoEditBox(CLineInput *pLineInput, const CUIRect *pRect, float FontSize, int Corners = IGraphics::CORNER_ALL, const char *pToolTip = nullptr, const std::vector<STextColorSplit> &vColorSplits = {});
	bool DoClearableEditBox(CLineInput *pLineInput, const CUIRect *pRect, float FontSize, int Corners = IGraphics::CORNER_ALL, const char *pToolTip = nullptr, const std::vector<STextColorSplit> &vColorSplits = {});
	SEditResult<int> UiDoValueSelector(const void *pId, CUIRect *pRect, const char *pLabel, int Current, int Min, int Max, int Step, float Scale, const char *pToolTip, bool IsDegree = false, bool IsHex = false, int Corners = IGraphics::CORNER_ALL, const ColorRGBA *pColor = nullptr, bool ShowValue = true);
	void RenderBackground(CUIRect View, IGraphics::CTextureHandle Texture, float Size, float Brightness) const;

	// editor_server_settings.cpp
	void DoMapSettingsEditBox(CMapSettingsBackend::CContextWithInput *pContext, const CUIRect *pRect, float FontSize, float DropdownMaxHeight, int Corners = IGraphics::CORNER_ALL, const char *pToolTip = nullptr);
	template<typename T>
	int DoEditBoxDropdown(SEditBoxDropdownContext *pDropdown, CLineInput *pLineInput, const CUIRect *pEditBoxRect, int x, float MaxHeight, bool AutoWidth, const std::vector<T> &vData, const FDropdownRenderCallback<T> &pfnMatchCallback);
	template<typename T>
	int RenderEditBoxDropdown(SEditBoxDropdownContext *pDropdown, CUIRect View, CLineInput *pLineInput, int x, float MaxHeight, bool AutoWidth, const std::vector<T> &vData, const FDropdownRenderCallback<T> &pfnMatchCallback);

	// For tile art popups
	CImageInfo m_TileArtImageInfo;
	char m_aTileArtFilename[IO_MAX_PATH_LENGTH];
	void TileArtCheckColors();

	// For quad art popups
	CImageInfo m_QuadArtImageInfo;
	CQuadArtParameters m_QuadArtParameters;

	static CUi::EPopupMenuFunctionResult PopupMenuFile(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMenuTools(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMenuSettings(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMcp(void *pContext, CUIRect View, bool Active);
	std::shared_ptr<class CEditorMcpServer> m_pMcpServer; // editor MCP server (Teero888/ddnet_editor_mcp)
	// what the MCP operations (automation.cpp) use of the editor
	std::map<std::string, std::string> m_AutomationSaveResults;
	class IEngineGraphics *EngineGraphics() { return Kernel()->RequestInterface<IEngineGraphics>(); }
	class IConsole *Console(); // in mcp.cpp
	size_t MapCount() const { return m_vpMaps.size(); }
	size_t SelectedMapIndex() const { return m_SelectedMap; }
	const CEditorMap *MapAt(size_t Index) const { return m_vpMaps.at(Index).get(); }
	void SelectMap(size_t Index)
	{
		dbg_assert(Index < m_vpMaps.size(), "Invalid map index");
		Reset();
		m_SelectedMap = Index;
		m_MapTabsRevealSelected = true;
	}
	class CPopupMapTab : public SPopupMenuId
	{
	public:
		CEditor *m_pEditor;
		size_t m_SelectedMap;
		static CUi::EPopupMenuFunctionResult Render(void *pContext, CUIRect View, bool Active);

	private:
		const char m_CloseButtonId = 0;
		const char m_CopyNameButtonId = 0;
		const char m_CopyPathButtonId = 0;
		const char m_ShowFileButtonId = 0;
	};
	CPopupMapTab m_PopupMapTab;
	static CUi::EPopupMenuFunctionResult PopupGroup(void *pContext, CUIRect View, bool Active);
	struct SLayerPopupContext : public SPopupMenuId
	{
		CEditor *m_pEditor;
		std::vector<std::shared_ptr<CLayerTiles>> m_vpLayers;
		std::vector<int> m_vLayerIndices;
		CLayerTiles::SCommonPropState m_CommonPropState;
	};
	static CUi::EPopupMenuFunctionResult PopupLayer(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupLayerSelection(void *pContext, CUIRect View, bool Active);
	class CQuadPopupContext : public SPopupMenuId
	{
	public:
		CEditor *m_pEditor;
		int m_SelectedQuadIndex;
		int m_Color;
	};
	CQuadPopupContext m_QuadPopupContext;
	static CUi::EPopupMenuFunctionResult PopupQuad(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSource(void *pContext, CUIRect View, bool Active);
	class CPointPopupContext : public SPopupMenuId
	{
	public:
		CEditor *m_pEditor;
		int m_SelectedQuadPoint;
		int m_SelectedQuadIndex;
	};
	CPointPopupContext m_PointPopupContext;
	static CUi::EPopupMenuFunctionResult PopupPoint(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupImage(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSound(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMapInfo(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupEvent(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSelectImage(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSelectSound(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSelectGametileOp(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSelectAutomapperConfig(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSelectAutomapperReference(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupTele(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSpeedup(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSwitch(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupCircleBrush(void *pContext, CUIRect View, bool Active);
	CDoodadTool m_DoodadTool;
	static CUi::EPopupMenuFunctionResult PopupDoodads(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupBackground(void *pContext, CUIRect View, bool Active);
	static bool CallbackAddDoodadMap(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackAddBackgroundMap(const char *pFilename, int StorageType, void *pUser);
	void OpenDoodads(float X, float Y);
	void OpenBackground(float X, float Y);
	static CUi::EPopupMenuFunctionResult PopupDesign(void *pContext, CUIRect View, bool Active);
	void OpenDesign(float X, float Y);
	int RemoveUnusedMapImages();
	// texstudio_pack.cpp: smaller quad images and merged tilesets (Image < 0: all images)
	enum
	{
		PACK_ALL,
		PACK_QUADS,
		PACK_TILESETS,
		PACK_COMBINE,
	};
	void PackImages(int Image, int Mode = PACK_ALL);
	void OpenPackAll();
	void RenderImageUsage(CUIRect View) const;
	void DoPackToolbarButtons(CUIRect &Toolbar);
	bool ArrangeActive() const;
	void CloseArrange();
	bool PackNamedImages(const char *pNames, int Arrange);
	bool CombineChosen(const std::vector<int> &vImages);
	bool ArrangeAddImage(int Image, bool Whole);
	void OpenArrange(int Image, bool Canvas);
	bool ArrangeAuto(bool Tidy);
	bool ArrangeApply();
	void RenderArrange(CUIRect View);
	static CUi::EPopupMenuFunctionResult PopupArrangeAdd(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupArrangeSize(void *pContext, CUIRect View, bool Active);
	void FindUnused();
	bool PackToolUndo(bool Redo);
	bool TileArrangeActive() const;
	void CloseTileArrange();
	void OpenTileArrange(int Image);
	bool TileArrangeAdd(int Image);
	bool TileArrangeApply();
	void TileArrangeRun(const char *pNames);
	void RenderTileArrange(CUIRect View);
	static CUi::EPopupMenuFunctionResult PopupTileArrangeAdd(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupCombineChosen(void *pContext, CUIRect View, bool Active);
	bool m_ShowImageUsage = false;
	static CUi::EPopupMenuFunctionResult PopupPackAll(void *pContext, CUIRect View, bool Active);
	int PackMergeTilesets(int Image, std::vector<std::shared_ptr<CEditorImage>> &vpGone);
	long long PackQuadImages(const std::vector<int> &vImages, bool Commit, std::vector<std::shared_ptr<CEditorImage>> &vpGone, char *pWhy, int WhySize, bool Force = false, long long *pNewBytes = nullptr);
	int PackTrimQuads(int Image);
	int PackCombine(int Image, std::vector<std::shared_ptr<CEditorImage>> &vpGone, long long *pSaved, char *pWhy, int WhySize);
	// gores_parts.cpp
	static CUi::EPopupMenuFunctionResult PopupGoresParts(void *pContext, CUIRect View, bool Active);
	void OpenGoresParts(float X, float Y);
	// map_gen.cpp
	static CUi::EPopupMenuFunctionResult PopupMapGen(void *pContext, CUIRect View, bool Active);
	void OpenMapGen(float X, float Y);
	void GenerateMapGen();
	// drag_parts.cpp
	static CUi::EPopupMenuFunctionResult PopupDragParts(void *pContext, CUIRect View, bool Active);
	void OpenDragParts(float X, float Y);
	void GenerateDragParts();
	void RunDragParts(const char *pArgs); // "x0 y0 x1 y1 seed", for testing from the console
	// texstudio_race.cpp: rocket race parts in the selected areas
	static CUi::EPopupMenuFunctionResult PopupRaceParts(void *pContext, CUIRect View, bool Active);
	void OpenRaceParts(float X, float Y);
	void SetRaceKind(int Kind); // 0 race parts, 1 the gores generator (same window and tool, own settings)
	void RaceRulesFromThisMap();
	void RaceRulesFromFile(const char *pPath, int StorageType);
	static bool CallbackRaceRulesMap(const char *pFilename, int StorageType, void *pUser);
	void GenerateRaceParts(); // starts generating in a thread
	void UpdateRaceParts(); // every update: puts finished courses into the map
	void RenderRaceProgress(); // the "Generating..." box while courses are made
	void RunRaceParts(const char *pArgs); // "x0 y0 x1 y1 seed", for testing from the console
	// texstudio_speed.cpp: speed parts (voids like the Celeste room) along a drawn way, only with the pack tools
	static CUi::EPopupMenuFunctionResult PopupSpeedParts(void *pContext, CUIRect View, bool Active);
	void OpenSpeedParts(float X, float Y);
	void GenerateSpeedParts(); // starts generating in a thread
	void UpdateSpeedParts(); // every update: writes a finished course into the map
	void RenderSpeedProgress(); // the "Generating..." box
	void RunSpeedParts(const char *pArgs); // test: "way x y x y ... [seed N]" | "set name value" | "window"
	bool m_SpeedKind = false; // the race tool's way drawing and right click make speed parts (the Speed parts button)
	// TexStudio: tele layer -> checkpoint teles (see texstudio_telecp.cpp); pFirst: numbers that go first ("28 99")
	bool TeleToCheckpoints(const char *pFirst, char *pMsg, int MsgSize);
	void AutoruleButton(const char *pAction); // TexStudio: template for your tileset, then its automapper rules (texstudio_autorule.cpp); "press", "new", "edit N TILESET", "delete N TILESET"
	static CUi::EPopupMenuFunctionResult PopupAutorule(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupTeleCheckpoints(void *pContext, CUIRect View, bool Active);
	// TexStudio: move the whole map by tiles, or fit it (first block at 1,1, 1 empty tile around); texstudio_mapmove.cpp
	bool MoveWholeMap(bool Fit, int DX, int DY, char *pMsg, int MsgSize);
	static CUi::EPopupMenuFunctionResult PopupMoveMap(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupMapSize(void *pContext, CUIRect View, bool Active); // TexStudio: map width/height button
	void CreateGroupFolder();
	void RemoveEmptyFolders();
	// texstudio_history.cpp
	void UpdateHistorySnapshots(bool Now = false); // Now: keep the changes not kept yet right away (closing)
	void UpdateHistorySnapshot(CEditorMap *pMap, bool Now);
	bool UndoFromSnapshot();
	bool RedoFromSnapshot();
	bool LoadHistoryState(const char *pFolder, int Index);
	bool LoadHistoryFile();
	int HistoryAfterCrash(); // the map opened again after a crash: Ctrl+Y goes forward to its unsaved states
	// the saved steps of the map (oldest first, names are dates) for the History panel, and opening one of them
	std::vector<std::string> HistoryStates();
	void SaveHistoryBefore(CEditorMap *pMap); // TexStudio: keeps the map as it is before Pack / Apply
	void DeleteMapHistory(const char *pMapPath); // TexStudio: a map deleted in the file browser takes its saved history with it
	int DeleteHistory(bool AllMaps); // the saved history of the open map (or of all maps), returns the states removed
	std::string HistoryStateNote(const std::string &Name); // what was changed in that step
	bool GoToHistoryState(int Index);
	// texstudio_brushes.cpp
	void SaveSavedBrushes();
	void LoadSavedBrushes();
	void SaveBrushToSlot(int Slot = -1);
	bool m_BrushGrabbedForSlot = false; // an area was just selected on the map: a number key saves it in that slot
	void DeleteBrushSlot(int Slot);
	void UseBrushSlot(int Slot);
	void SelectBrushTargets();
	void UpdateSavedBrushes();
	void RenderSavedBrushesBar();
	void ApplyBrushCopies(int Count, int Gap, int Direction);
	static CUi::EPopupMenuFunctionResult PopupBrushCopies(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupSmoothCamera(void *pContext, CUIRect View, bool Active);
	bool m_SavedBrushesOn = false;
	bool m_SmartTileOn = true; // TexStudio: a one tile brush continues the pattern of the tiles before it (always on)
	bool m_MixedEditQuads = false; // tile and quad layers selected: the map edits the quads (else the tiles)
	void DoMixedEditButton(CUIRect View);
	bool m_BrushCopiesMode = false; // the "×N" button is on: Shift makes copies of the brush
	int m_BrushCopiesCount = 2; // copies besides the first object
	// the copies placed last with Shift: the menu can change their number and gap (the first object stays)
	struct SCopyBackup
	{
		std::shared_ptr<CLayer> m_pTarget;
		std::shared_ptr<CLayer> m_pSaved; // what was there before the copy
		ivec2 m_Origin;
	};
	struct SLastCopies
	{
		bool m_Valid = false;
		std::vector<std::shared_ptr<CLayer>> m_vpTargets;
		std::vector<std::shared_ptr<CLayer>> m_vpBrush;
		ivec2 m_First = ivec2(0, 0);
		ivec2 m_Step = ivec2(0, 0);
		int m_W = 1, m_H = 1;
		int m_Count = 0;
		std::vector<SCopyBackup> m_vBackups;
	};
	SLastCopies m_LastCopies;
	bool m_CopiesHasLastStamp = false; // where the last object was placed: Shift copies start there
	ivec2 m_CopiesLastStamp = ivec2(0, 0);
	bool m_CopiesPopupInit = false;
	// what the open "×N" menu would make, drawn on the map
	struct SCopiesPreview
	{
		double m_Time = -1.0;
		ivec2 m_First = ivec2(0, 0);
		ivec2 m_Step = ivec2(0, 0);
		int m_Count = 0;
		int m_W = 1, m_H = 1;
	};
	SCopiesPreview m_CopiesPreview;
	void PlaceBrushCopies(const std::vector<std::shared_ptr<CLayer>> &vpTargets, const std::vector<std::shared_ptr<CLayer>> &vpBrush, ivec2 First, ivec2 Step, int Count);
	void RemoveLastCopies(); // the copies of the "×N" menu, also used by Shift+drag
	void ApplyBrushCopiesStep(int Count, ivec2 Step);
	void BrushCopySize(int *pW, int *pH);
	void BrushToMiddleBlock();
	bool m_AxisLockOn = false;
	bool m_CoordsOn = false; // TexStudio coordinates button: Ctrl+C copies the tile position under the mouse, Ctrl+V goes to one
	void UpdateCoordsKeys();
	void MergeGrabIntoBrush(const std::shared_ptr<CLayerGroup> &pAdded, ivec2 AddedOrigin);
	bool m_HasLastGrab = false;
	ivec2 m_LastGrabOrigin = ivec2(0, 0);
	vec2 m_SavedBrushesBarPos = vec2(0.0f, 0.0f);
	// texstudio_clipboard.cpp
	int CountSelectedGroups();
	void CopyGroupsToClipboard(const std::vector<int> &vGroups, bool Folder);
	void CopyFolderToClipboard(int Folder);
	void CopySelectionToClipboard();
	void PasteClipboard();
	void OpenGroupsMenu();
	bool m_LastListClickGroup = false;
	CUIRect m_LayersListRect = {0.0f, 0.0f, 0.0f, 0.0f};
	// texstudio_tools.cpp
	void DoToolbarTexStudio(CUIRect &ToolbarBottom);
	// TexStudio video help (texstudio_tools.cpp): names are the toolbar button names, "cocreate" or "all"
	bool VideoHelpHasLink(const char *pName) const;
	void OpenVideoHelp(const char *pName);
	void DoToolbarBindsButton(const CUIRect &Button);
	static CUi::EPopupMenuFunctionResult PopupToolbarBinds(void *pContext, CUIRect View, bool Active);
	bool m_TexStudioToolbarHover = false; // the mouse is on a TexStudio toolbar button: number keys move it
	CUIRect m_TbCameraRect = {0.0f, 0.0f, 0.0f, 0.0f}; // smooth camera and screenshot sit in the top line, by the keys button
	CUIRect m_TbShotRect = {0.0f, 0.0f, 0.0f, 0.0f};
	CUIRect m_TbInfoRect = {0.0f, 0.0f, 0.0f, 0.0f}; // the video help button, next to the screenshot one
	// layout edit mode (keys button → Edit layout): the toolbar, map tabs and left panel are moved by holding the left
	// button on an empty spot of them, the buttons of the menu bar and toolbar are removed with a right click
	bool LayoutEditing() const;
	enum
	{
		UI_LINE_MENU,
		UI_LINE_TOOLTOP,
		UI_LINE_TOOLBOTTOM,
		UI_LINE_TABS,
		UI_LINE_PANEL,
		UI_LINE_STATUS,
		NUM_UI_LINES
	};
	int m_UiOther = 0; // bits per line: on the other side (bottom, the group panel right, the status bar top)
	int m_UiHiddenLines = 0; // bits per line: removed
	bool UiLineOther(int Line) const { return (m_UiOther >> Line) & 1; }
	bool UiLineHidden(int Line) const { return (m_UiHiddenLines >> Line) & 1; }
	CUIRect m_aUiLines[NUM_UI_LINES] = {}; // where each line is this frame (removed ones: in the middle in the edit mode)
	CUIRect m_UiRowTop = {0.0f, 0.0f, 0.0f, 0.0f}; // the toolbar rows without the mode buttons
	CUIRect m_UiRowBottom = {0.0f, 0.0f, 0.0f, 0.0f};
	bool m_UiForceLayout = false; // buttons outside the lines that can be removed and moved too (the group panel buttons)
	// toolbar rows standing along the right edge: the row is laid out as usual out of the screen, each of its buttons
	// goes to the next place in the column (UiMapVertical)
	int m_UiRight = 0; // bits per line
	bool UiLineRight(int Line) const { return (m_UiRight >> Line) & 1; }
	int m_aUiVertCursor[NUM_UI_LINES] = {};
	int m_aUiVertCount[NUM_UI_LINES] = {};
	static CUIRect UiVirtualRow(int Line) { return {0.0f, Line == UI_LINE_TOOLTOP ? -3000.0f : -2000.0f, 4000.0f, 22.5f}; }
	bool UiMapVertical(CUIRect *pRect);
	// a toolbar row too narrow for its buttons (small window): laid out out of the screen like a right edge row, its
	// buttons flow into more rows and the line gets taller (UiWrapFrame, UiMapVertical); back to one row when they fit
	struct SUiWrapPlace
	{
		CUIRect m_Virtual; // where the button is in the row out of the screen
		vec2 m_Offset; // its place from the line's top left
	};
	bool m_InToolbar = false; // TexStudio: the toolbar rows, menu bar and mode bar are being drawn (only their buttons count for wrapping)
	bool m_InPopups = false; // TexStudio: popup menus are being drawn (their buttons are not toolbar buttons)
	bool m_UiNoWrapMap = false; // TexStudio: fixed buttons (mode bar on the layers panel, menu bar): never wrap-mapped or counted
	bool m_aUiWrap[NUM_UI_LINES] = {};
	int m_aUiWrapRows[NUM_UI_LINES] = {};
	int m_aUiWrapFrames[NUM_UI_LINES] = {}; // frames in a row that want the other mode
	std::vector<CUIRect> m_avUiWrapSeen[NUM_UI_LINES]; // the buttons of this frame (out of the screen when wrapping)
	std::vector<SUiWrapPlace> m_avUiWrapPlace[NUM_UI_LINES];
	bool UiLineWraps(int Line) const { return m_aUiWrap[Line] && !UiLineRight(Line) && !UiLineHidden(Line); }
	void UiWrapFrame();
	float m_aUiHeight[NUM_UI_LINES] = {}; // changed line heights (0: the default)
	float UiLineHeight(int Line) const;
	bool UiPlacedRect(const std::string &Name, CUIRect *pRect); // a moved button: where it is now; false: its line is removed
	void UiStorePlace(const std::string &Name, const CUIRect &Rect); // a button let go: kept in the line it is in
	void LoadUiLayout();
	void SaveUiLayout();
	void ResetUiLayout();
	void PlaceUiPanels(CUIRect Area, int Other, int Hidden, int Right, CUIRect *pLines, CUIRect *pView, bool Middle) const;
	void DoUiLayoutEdit(CUIRect Area, const CUIRect *pLines);
	int LayoutButton(CUIRect *pRect, const char *pText, const char *pToolTip); // 0 normal, 1 removed, 2 editing; moves *pRect
	int LayoutButtonEdit(const CUIRect *pRect, const char *pText, const char *pToolTip); // red when removed, right click toggles, left drag moves
	bool LayoutWidget(const char *pName, const char *pLabel, CUIRect *pRect); // other widgets: false when removed or editing
	// texstudio_terrain.cpp: continue the pattern next to the selected areas into them
	void OpenAutoTerrain(float X, float Y);
	void RunAutoTerrain(const char *pArgs); // "x0 y0 x1 y1 side", for testing from the console
	void GenerateAutoTerrain();
	static CUi::EPopupMenuFunctionResult PopupAutoTerrain(void *pContext, CUIRect View, bool Active);
	bool AutoTerrainActive(); // its window is open or its areas are being selected
	void DoAutoTerrainAreaInput(vec2 MousePos);
	void RenderAutoTerrainAreas();
	bool m_TerrainSelecting = false;
	void SelectAllQuads(int Mode = 0); // 0 all quads, 1 all quads and their corners, 2 only the corners
	int m_AllQuadsMode = -1; // the last mode chosen with the quads button, its key goes to the next one
	static CUi::EPopupMenuFunctionResult PopupAllQuads(void *pContext, CUIRect View, bool Active);
	void ClearAutoTerrainAreas();
	void RegenerateAutoTerrain(); // replaces the last generation (Generate button, right click while selecting)
	int KeyRowOfModifiers();
	void CopyAreasToBrush(); // the selected areas of the selected layers and groups into the brush
	// F5: a copy of the map with the only spawn where the camera is, played on the local server; the editor closes
	void UpdatePlayTest();
	bool m_PlayTestPending = false; // the number keys: 0 alone, 1 with Ctrl, 2 with Alt, 3 with Shift
	// "All Q" with several quad layers: every quad of these layers is selected, a drag moves them all
	std::vector<std::shared_ptr<CLayerQuads>> m_vpAllQuadsLayers;
	std::vector<std::vector<CQuad>> m_vvAllQuadsStart; // the quads when the drag started
	bool AllQuadsSelected(const CLayerQuads *pLayer);
	void StartMapScreenshot();
	void UpdateMapScreenshot();
	int m_MapShotStep = 0;
	vec2 m_MapShotOldOffset = vec2(0.0f, 0.0f);
	vec2 m_MapShotOldEditorOffset = vec2(0.0f, 0.0f);
	float m_MapShotOldZoom = 200.0f;
	bool m_MapShotOldGui = true;
	static CUi::EPopupMenuFunctionResult PopupMapShot(void *pContext, CUIRect View, bool Active);
	bool MapShotPlan(vec2 *pPos, vec2 *pSize, float *pScale, int *pW, int *pH);
	bool MapShotGroupMapping(const class CLayerGroup *pGroup, CScreenRect *pRect) const;
	bool MapShotHidesGroup(const class CLayerGroup *pGroup) const;
	void StartMapDrawing(float Scale);
	void UpdateMapDrawing();
	bool MapShotBusy() const;
	float MapShotProgress() const;
	void GenerateGoresParts();
	void LoadCircleBrush();
	void SaveCircleBrush();
	static CUi::EPopupMenuFunctionResult PopupTune(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupGoto(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupEntities(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupProofMode(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupAnimateSettings(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupQuadArt(void *pContext, CUIRect View, bool Active);

	static bool CallbackOpenMap(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackAppendMap(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackSaveMap(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackSaveCopyMap(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackAddTileArt(const char *pFilepath, int StorageType, void *pUser);
	static bool CallbackAddQuadArt(const char *pFilepath, int StorageType, void *pUser);
	static bool CallbackSaveImage(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackSaveSound(const char *pFilename, int StorageType, void *pUser);
	static bool CallbackCustomEntities(const char *pFilename, int StorageType, void *pUser);

	void PopupSelectImageInvoke(int Current, float x, float y);
	int PopupSelectImageResult();

	void PopupSelectGametileOpInvoke(float x, float y);
	int PopupSelectGameTileOpResult();

	void PopupSelectAutomapperConfigInvoke(int Current, float x, float y);
	int PopupSelectAutomapperConfigResult();

	void PopupSelectSoundInvoke(int Current, float x, float y);
	int PopupSelectSoundResult();

	void PopupSelectAutomapperReferenceInvoke(int Current, float x, float y);
	int PopupSelectAutomapperReferenceResult();

	void DoQuadEnvelopes(const CLayerQuads *pLayerQuads);
	void DoQuadEnvPoint(const CQuad *pQuad, CEnvelope *pEnvelope, int QuadIndex, int PointIndex);
	void DoQuadPoint(int LayerIndex, const std::shared_ptr<CLayerQuads> &pLayer, CQuad *pQuad, int QuadIndex, int v);
	void UpdateHotQuadPoint(const CLayerQuads *pLayer);

	void DoSoundSource(int LayerIndex, CSoundSource *pSource, int Index);
	void UpdateHotSoundSource(const CLayerSounds *pLayer);

	enum class EAxis
	{
		NONE = 0,
		X,
		Y,
	};
	struct SAxisAlignedBoundingBox
	{
		enum
		{
			POINT_TL = 0,
			POINT_TR,
			POINT_BL,
			POINT_BR,
			POINT_CENTER,
			NUM_POINTS
		};
		CPoint m_aPoints[NUM_POINTS];
	};

	CScrollRegion m_MapTabsScrollRegion;
	bool m_MapTabsRevealSelected = false;
	void DoMapTabs(CUIRect MapTabs);

	void DoToolbarLayers(CUIRect Toolbar);
	void DoToolbarImages(CUIRect Toolbar);
	void DoToolbarSounds(CUIRect Toolbar);
	void DoQuad(int LayerIndex, const std::shared_ptr<CLayerQuads> &pLayer, CQuad *pQuad, int Index);
	void PreparePointDrag(const CQuad *pQuad, int QuadIndex, int PointIndex);
	void DoPointDrag(CQuad *pQuad, int QuadIndex, int PointIndex, ivec2 Offset);
	EAxis GetDragAxis(ivec2 Offset) const;
	void DrawAxis(EAxis Axis, CPoint &OriginalPoint, CPoint &Point) const;
	void DrawAABB(const SAxisAlignedBoundingBox &AABB, ivec2 Offset) const;

	// Alignment methods
	// These methods take `OffsetX` and `OffsetY` because the calculations are made with the original positions
	// of the quad(s), before we started dragging. This allows us to edit `OffsetX` and `OffsetY` based on the previously
	// calculated alignments.
	struct SAlignmentInfo
	{
		CPoint m_AlignedPoint; // The "aligned" point, which we want to align/snap to
		union
		{
			// The current changing value when aligned to this point. When aligning to a point on the X axis, then the X value is changing because
			// we aligned the Y values (X axis aligned => Y values are the same, Y axis aligned => X values are the same).
			int m_X;
			int m_Y;
		};
		EAxis m_Axis; // The axis we are aligning on
		int m_PointIndex; // The point index we are aligning
		int m_Diff; // Store the difference
	};
	void ComputePointAlignments(const std::shared_ptr<CLayerQuads> &pLayer, CQuad *pQuad, int QuadIndex, int PointIndex, ivec2 Offset, std::vector<SAlignmentInfo> &vAlignments, bool Append = false) const;
	void ComputePointsAlignments(const std::shared_ptr<CLayerQuads> &pLayer, bool Pivot, ivec2 Offset, std::vector<SAlignmentInfo> &vAlignments) const;
	void ComputeAABBAlignments(const std::shared_ptr<CLayerQuads> &pLayer, const SAxisAlignedBoundingBox &AABB, ivec2 Offset, std::vector<SAlignmentInfo> &vAlignments) const;
	void DrawPointAlignments(const std::vector<SAlignmentInfo> &vAlignments, ivec2 Offset) const;
	void QuadSelectionAABB(const std::shared_ptr<CLayerQuads> &pLayer, SAxisAlignedBoundingBox &OutAABB);
	void ApplyAlignments(const std::vector<SAlignmentInfo> &vAlignments, ivec2 &Offset);
	void ApplyAxisAlignment(ivec2 &Offset) const;

	bool ReplaceImage(const char *pFilename, int StorageType, bool CheckDuplicate);
	static bool ReplaceImageCallback(const char *pFilename, int StorageType, void *pUser);
	bool ReplaceSound(const char *pFilename, int StorageType, bool CheckDuplicate);
	static bool ReplaceSoundCallback(const char *pFilename, int StorageType, void *pUser);
	static bool AddImage(const char *pFilename, int StorageType, void *pUser);
	static bool AddSound(const char *pFilename, int StorageType, void *pUser);

	static bool IsVanillaImage(const char *pImage);

	enum class ELayerOperation
	{
		NONE,
		CLICK,
		LAYER_DRAG,
		GROUP_DRAG,
	};
	class CRenderLayersState
	{
	public:
		ELayerOperation m_Operation;
		ELayerOperation m_PreviousOperation;
		const void *m_pDraggedButton;
		float m_InitialMouseY;
		float m_InitialCutHeight;
		bool m_ScrollToSelectionNext;
		int m_InitialGroupIndex;
		std::vector<int> m_vInitialLayerIndices;
		const char m_AddGroupButtonId = 0;
		const char m_CollapseAllButtonId = 0;
		const SPopupMenuId m_PopupGroupId = {};
		SLayerPopupContext m_LayerPopupContext;

		void Reset();
	};
	CRenderLayersState m_RenderLayersState;
	void RenderLayers(CUIRect LayersBox);

	void RenderImagesList(CUIRect Toolbox);
	void RenderSelectedImage(CUIRect View) const;
	void RenderSounds(CUIRect Toolbox);
	void RenderModebar(CUIRect View);
	void RenderStatusbar(CUIRect View, CUIRect *pTooltipRect);
	// TexStudio: the whole status bar (a long tooltip covers the History / Server settings / Envelopes buttons)
	CUIRect m_StatusBarRect = {0.0f, 0.0f, 0.0f, 0.0f};
	void RenderTooltip(CUIRect TooltipRect);

	void RenderMapSettingsErrorDialog();
	void RenderServerSettingsEditor(CUIRect View, bool ShowServerSettingsEditorLast);
	static void MapSettingsDropdownRenderCallback(const SPossibleValueMatch &Match, char (&aOutput)[128], std::vector<STextColorSplit> &vColorSplits);

	void RenderEditorHistory(CUIRect View);

	enum class EDragSide // Which side is the drag bar on
	{
		BOTTOM,
		LEFT,
		TOP,
		RIGHT,
	};
	void DoEditorDragBar(CUIRect View, CUIRect *pDragBar, EDragSide Side, float *pValue, float MinValue = 100.0f, float MaxValue = 400.0f);

	void RenderMenubar(CUIRect Menubar);
	void ShowHelp();
	void Exit();

	void DoAudioPreview(CUIRect View, const void *pPlayPauseButtonId, const void *pStopButtonId, const void *pSeekBarId, int SampleId);

	// DDRace

	IGraphics::CTextureHandle GetFrontTexture();
	IGraphics::CTextureHandle GetTeleTexture();
	IGraphics::CTextureHandle GetSpeedupTexture();
	IGraphics::CTextureHandle GetSwitchTexture();
	IGraphics::CTextureHandle GetTuneTexture();

	unsigned char m_TeleNumber;
	unsigned char m_TeleCheckpointNumber;
	unsigned char m_ViewTeleNumber;

	unsigned char m_TuningNumber;
	unsigned char m_ViewTuning;

	unsigned char m_SpeedupForce;
	unsigned char m_SpeedupMaxSpeed;
	short m_SpeedupAngle;

	unsigned char m_SwitchNumber;
	unsigned char m_SwitchDelay;
	unsigned char m_ViewSwitch;

	// AdjustValue must be -1, 0 or 1
	bool BrushOnGameLayer();
	// TexStudio: the route the last race / gores generation took, drawn on the map (ed_show_gen_route)
	struct SGenRoute
	{
		std::vector<vec2> m_vPoints; // world positions along the way, in order
		std::vector<ColorRGBA> m_vColors; // per point: the move it belongs to (race) or one color (gores)
		std::vector<std::pair<vec2, vec2>> m_vHooks; // tee -> hook while hooked (race)
		std::vector<vec2> m_vExplosions; // grenades exploding (race)
		std::vector<vec2> m_vMoveStarts; // where each move starts (race)
	};
	std::vector<SGenRoute> m_vGenRoutes;
	char m_aGenRouteMap[IO_MAX_PATH_LENGTH] = ""; // the map they are for
	void RenderGenRoutes(CLayerGroup *pGroup);
	void ClearGenRoutes() { m_vGenRoutes.clear(); }
	bool ReadMapGameLayer(const char *pPath, int StorageType, std::vector<int> &vGame, int &W, int &H);
	void GoresRulesFromThisMap();
	void RunGoresParts(const char *pArgs);
	void GoresRulesFromFile(const char *pPath, int StorageType);
	static bool CallbackGoresRulesMap(const char *pFilename, int StorageType, void *pUser);
	void AdjustBrushSpecialTiles(bool UseNextFree, int AdjustModifiers, int AdjustValue);
	void SyncBrushSpecialFromGlobals(); // popup number/delay/etc into a single-value brush; multi-value copied brush is left alone
	// TexStudio: double-tap Ctrl fast-change mode for the brush (ed_ctrl_wheel_fast_change)
	bool m_FastChangeOn = false;
	// delay scrolling only while Shift is held (no tap toggle), brush block only;
	// number scrolling only while Alt is held and wins over Shift-delay if both held
	bool FastChangeNumberActive() const { return m_FastChangeOn && Input()->AltIsPressed(); }
	bool FastChangeDelayActive() const { return m_FastChangeOn && !Input()->AltIsPressed() && Input()->ShiftIsPressed(); }
	int m_FastChangeLastVariant = 0; // 0 type, 1 delay, 2 number at last wheel notch (slow-scroll reset)
	int64_t m_FastChangeFirstTap = 0; // press time of the first clean Ctrl tap, 0 = none armed
	bool m_CtrlTapCandidate = false;
	bool m_CtrlTapDirty = false;
	bool m_CtrlTapWithShift = false; // Shift held during the tap: can cancel, never arms/activates
	bool m_CtrlTapWithAlt = false; // Alt held during the tap: can cancel, never arms/activates
	int64_t m_CtrlTapPressTime = 0;
	int m_FastChangeSlowAccum = 0; // wheel notches collected while Ctrl is held (slow scrolling)
	void FastChangeOnInput(const IInput::CEvent &Event);
	void FastChangeBrushWheel(int Direction); // +1 wheel up, -1 wheel down
	void FastChangeTooltip();

private:
	std::vector<std::unique_ptr<CEditorMap>> m_vpMaps;
	size_t m_SelectedMap;

	CEditorHistory &ActiveHistory();

	std::map<int, CPoint[5]> m_QuadDragOriginalPoints;
};

#endif
