#ifndef GAME_EDITOR_PIXEL_ART_H
#define GAME_EDITOR_PIXEL_ART_H

#include <base/color.h>
#include <base/types.h>
#include <base/vmath.h>

#include <engine/graphics.h>

#include <game/client/lineinput.h>
#include <game/client/ui.h>
#include <game/client/ui_scrollregion.h>
#include <game/editor/component.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class CEditorMap;
class CLayerTiles;

// Makes tilesets that show a picture: the picture is cut into tiles, the same tiles are kept once, every tileset holds 255
// tiles. With merging similar tiles the colors are rounded first, so tiles that look alike become one.
class CTileBaker
{
public:
	CTileBaker(int TilePx, int MaxTilesets, bool MergeSimilar);
	// pRgba is the top left pixel of the tile in a picture with Stride bytes per row. Returns the id of the tile, -1 for
	// an empty tile and -2 when all tilesets are full.
	int Add(const uint8_t *pRgba, size_t Stride);
	int NumTiles() const { return m_NumTiles; }
	int NumTilesets() const { return (m_NumTiles + 254) / 255; }
	// adds the tilesets as images of the map, their indexes are put into vImages
	void AddImages(CEditorMap *pMap, IGraphics *pGraphics, const char *pBaseName, std::vector<int> &vImages) const;
	// one tile layer for every tileset, the ids are of a grid of Width x Height tiles
	static std::vector<std::shared_ptr<CLayerTiles>> MakeLayers(CEditorMap *pMap, const std::vector<int> &vIds, int Width, int Height, const std::vector<int> &vImages, const char *pName);

private:
	int m_TilePx;
	int m_MaxTiles;
	bool m_Merge;
	int m_NumTiles = 0;
	std::vector<uint8_t> m_vData;
	std::unordered_multimap<uint64_t, int> m_Hashes;
};

class CEditorPixelArt : public CEditorComponent
{
public:
	// Opens the file browser. The settings window opens after an image was chosen.
	void ShowImportDialog();

	// The art shown in the map at the size it will have: shift and the mouse wheel change the size, a click goes back
	bool IsPreviewing() const { return m_Previewing; }
	void PreviewScroll(int Direction);
	void EndPreview();
	void RenderMapPreview(class CLayerGroup *pGroup);

private:
	static constexpr int MAX_TILESETS = 16;
	static constexpr int MAX_BLOCK_LAYERS = 64;
	static constexpr int MAX_QUAD_COLORS = 256;
	static constexpr int MAX_RESOLUTION = 1000;
	static constexpr int MAX_QUAD_PIXELS = 100'000;
	static constexpr int NUM_BLOCKS = 256;

	// A color block for the art: the image is a tileset of the map or empty for a plain block.
	class CTileset
	{
	public:
		char m_aName[12] = "";
		std::string m_Image;
		ColorRGBA m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		bool m_Use = true;
		std::array<bool, NUM_BLOCKS> m_aBlocks = {};
		// how often each block is placed, relative to the other selected blocks
		std::array<float, NUM_BLOCKS> m_aBlockWeights;

		CTileset() { m_aBlockWeights.fill(1.0f); }
	};

	// One layer that the art will create
	class CArtLayer
	{
	public:
		char m_aName[12] = "";
		ColorRGBA m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		int m_Image = -1;
	};

	void LoadTilesets();
	void SaveTilesets();
	void AddTileset(const char *pName, ColorRGBA Color);
	int FindImage(const std::string &Name) const;
	ColorRGBA BlockColor(int Image, int Block) const;
	// The selected blocks that aren't fully transparent
	std::vector<int> UsableBlocks(const CTileset &Tileset, int Image) const;

	bool LoadSource(const char *pFilepath, int StorageType);
	void OpenWindow();
	void Process();
	void RenderTilesetEditor(CUIRect View);
	void RenderTilesetList(CUIRect View);
	void RenderPreview(CUIRect View);
	bool CanCreate() const;
	void Create();
	bool CreateGraphic();
	// the size of the art in the map, in world units
	vec2 ArtSize() const;
	void SaveSettings();
	void LoadSettings();
	void UniqueGroupName(char *pName, int NameSize) const;

	static bool CallbackOpen(const char *pFilepath, int StorageType, void *pUser);
	static CUi::EPopupMenuFunctionResult PopupWindow(void *pContext, CUIRect View, bool Active);
	static CUi::EPopupMenuFunctionResult PopupBlockPercents(void *pContext, CUIRect View, bool Active);

	// settings
	bool m_BlocksMode = false;
	int m_Width = 64;
	int m_Height = 64;
	bool m_KeepAspect = true;
	int m_Pixelate = 1;
	int m_MaxColors = 8;
	int m_QuadSize = 32;
	bool m_AutoColors = false;
	// graphic: the image as it is, made of tiles of new tilesets, the size in tiles
	bool m_GraphicMode = false;
	int m_GraphicTilePx = 32;
	bool m_GraphicMerge = false;
	bool m_Previewing = false;
	bool m_SettingsLoaded = false;
	std::vector<CTileset> m_vTilesets;
	int m_SelectedTileset = 0;
	bool m_TilesetsLoaded = false;
	bool m_TilesetsChanged = false;

	// loaded image
	std::vector<uint8_t> m_vSource;
	int m_SourceWidth = 0;
	int m_SourceHeight = 0;

	// result
	bool m_Dirty = true;
	std::vector<int> m_vCellLayers;
	std::vector<uint8_t> m_vCellBlocks;
	std::vector<CArtLayer> m_vLayers;
	char m_aStatus[128] = "";
	IGraphics::CTextureHandle m_PreviewTexture;
	float m_PreviewAspect = 1.0f;

	// ui ids
	SPopupMenuId m_PopupId;
	CLineInputBuffered<12> m_NameInput;
	int m_QuadsButtonId = 0;
	int m_BlocksButtonId = 0;
	int m_GraphicButtonId = 0;
	int m_PreviewButtonId = 0;
	int m_FillMapButtonId = 0;
	int m_aGraphicPropIds[2] = {};
	int m_aCommonPropIds[5] = {};
	int m_aModePropIds[1] = {};
	int m_aTilesetPropIds[2] = {};
	int m_aaTilesetRowIds[MAX_TILESETS][2] = {};
	int m_AddButtonId = 0;
	int m_RemoveButtonId = 0;
	int m_GridButtonId = 0;
	bool m_GridDragging = false;
	int m_GridDragStartX = 0;
	int m_GridDragStartY = 0;
	int m_ClearButtonId = 0;
	int m_PercentButtonId = 0;
	SPopupMenuId m_PercentPopupId;
	CScrollRegion m_PercentScrollRegion;
	int m_aPercentIds[NUM_BLOCKS] = {};
	int m_CancelButtonId = 0;
	int m_CreateButtonId = 0;
};

#endif
