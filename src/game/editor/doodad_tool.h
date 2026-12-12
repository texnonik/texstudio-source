#ifndef GAME_EDITOR_DOODAD_TOOL_H
#define GAME_EDITOR_DOODAD_TOOL_H

#include <base/vmath.h>
#include <engine/graphics.h>

#include <game/client/ui_rect.h>
#include <game/mapitems.h>

#include <vector>

class CEditor;
class CLayerGroup;

// Sorts the objects of one group of a source map by the surface they are attached to
// and places them on the same kind of surface in the selected areas of the edited map.
class CDoodadTool
{
public:
	enum EKind
	{
		KIND_FLOOR = 0,
		KIND_CEILING,
		KIND_LEFT_WALL, // the wall is on the left of the object
		KIND_RIGHT_WALL,
		KIND_MIDDLE, // in the air, at least three blocks from every block
		NUM_KINDS,
	};

	struct SCell
	{
		int m_X; // relative to the surface cell the object is placed on
		int m_Y;
		int m_Layer;
		CTile m_Tile;
		bool m_Solid; // it covers a block in the source map
	};

	struct SQuad
	{
		int m_Layer;
		CQuad m_Quad; // relative to the surface cell the object is placed on
	};

	struct SObject
	{
		int m_Span = 0; // length of the surface it needs
		std::vector<int> m_vProfile; // height of the surface along the span, as it is in the source map
		int m_SpotIndex = 0; // the position along the span that is on the main surface
		std::vector<SCell> m_vCells; // cells without a tile only mark the place of a quad
		std::vector<SQuad> m_vQuads;
		// in the air: a pole goes from block to block and repeats its middle (1 up-down, 2 left-right), its first
		// m_PoleStart and last m_PoleEnd rows are the ends kept as they are, m_PoleCross is where the line is across
		int m_Pole = 0;
		int m_PoleStart = 1;
		int m_PoleEnd = 1;
		int m_PoleCross = 0;
		bool m_Exact = false; // in the air: blocks and air of its whole box have to be as in the source map
	};

	struct SSource
	{
		char m_aName[128];
		char m_aPath[512];
		char m_aGroupName[12]; // a group name in a map has at most 11 characters
		int m_Group; // the group with the doodads, -1 finds the layers automatically
		std::vector<int> m_vGroups; // the groups chosen for a map the user added, empty finds the layers automatically
		bool m_UseMainLayer; // the game layer can be only an outline, then the largest tile layer shows the blocks
		bool m_DetailOnly; // the group also holds parts of the level, only its detail layers are doodads
	};

	struct SLayer
	{
		int m_SourceImage = -1;
		char m_aName[16] = "";
		char m_aImage[128] = "";
		CColor m_Color;
		int m_LayerFlags = 0;
		bool m_Quads = false;
		IGraphics::CTextureHandle m_Texture;
	};

	struct SGroupChoice
	{
		int m_Group;
		char m_aName[32];
	};

	struct SArea
	{
		int m_X0 = 0;
		int m_Y0 = 0;
		int m_X1 = 0;
		int m_Y1 = 0;
	};

	enum
	{
		CHOICE_ALL = -1,
		CHOICE_NONE = -2,
		CHOICE_SEVERAL = -3, // the objects in m_avPicked
	};

	void Init(CEditor *pEditor);
	void SetSource(int Source);
	void AddSource(const char *pPath);
	void RemoveSource(int Source);
	void SetSourceGroup(int Group);
	void ToggleSourceGroup(int Group);
	void ToggleObject(int Kind, int Object);
	void ExcludeObject(int Kind, int Object); // switches one object off (or back on)
	bool ExcludePlacedAt(int X, int Y); // the placed object there is switched off and the doodads are placed again
	bool m_RightClickExclude = false; // the red button: a right click on a placed object switches it off
	void SaveSlot(int Slot);
	bool LoadSlot(int Slot);
	void DeleteSlot(int Slot);
	void CountSlots();
	int m_NumSlots = 0;
	void PushPathUndo(); // before ways are removed, Ctrl+Z brings them back
	bool UndoPath();
	bool RedoPath(); // Ctrl+Y after Ctrl+Z
	void CancelPath(); // the drawn ways are removed (Ctrl+Z brings them back) and the drawing ends
	bool m_RacePath = false; // the drawn way is for race parts (right click generates a race course), not gores parts
	bool m_GoresActive = false; // the gores way drawing is the current tool (also after generating), until another is chosen
	bool m_PathGenerated = false; // the drawing ended by generating (or opening the window): the ways stay
	bool Scan();
	void RenderObject(const SObject &Object, CUIRect Rect, float MaxSize = 16.0f) const;
	void Place();
	void RemovePlaced();
	void SetBgSource(int Source);
	void SetBgGroup(int Group);
	void ToggleBgGroup(int Group);
	void ScanBgGroups();
	void PlaceBackground();
	void RemoveBackground();
	void RenderBgGroup(int Group, CUIRect Rect);
	void SelectArea(int X0, int Y0, int X1, int Y1, bool Add);
	bool RemoveAreaAt(int X, int Y);
	void RenderAreas(CLayerGroup *pGroup);
	void BeginPath(int X, int Y, bool Second);
	void ExtendPath(int X, int Y);
	bool RemovePathAt(int X, int Y);
	void CheckMapChange(const class CEditorMap *pMap);
	void Save() const;

	std::vector<SLayer> m_vLayers;
	std::vector<SObject> m_avObjects[NUM_KINDS];
	std::vector<SSource> m_vSources;
	int m_Source = 0;
	int m_aChoice[NUM_KINDS] = {CHOICE_ALL, CHOICE_ALL, CHOICE_ALL, CHOICE_ALL, CHOICE_ALL};
	std::vector<int> m_avPicked[NUM_KINDS];
	std::vector<SGroupChoice> m_vGroupChoices; // the groups of the source map that line up with its game layer
	int m_BgSource = 0;
	std::vector<int> m_vBgGroups; // nothing is selected until the user does
	std::vector<SGroupChoice> m_vBgChoices;
	bool m_Scanned = false;
	bool m_SelectingArea = false;
	ColorRGBA m_AreaColor = ColorRGBA(0.2f, 0.7f, 1.0f, 0.25f); // the color of the tool the areas are for
	// what a right click does while selecting areas: 0 = deselects the area under it or finishes, 1 = makes the drag parts
	// in all selected areas, 2 = finishes (copy areas then copies them all into the brush), 3 = auto terrain generates in
	// them, 4 = doodads are placed in them
	int m_AreaRightClick = 0;
	bool m_RightHeldAfterCopy = false; // the right click that copied areas into the brush: it does not clear the brush
	const class CEditorMap *m_pLastMap = nullptr; // only compared, may be closed already
	std::vector<SArea> m_vAreas;
	// the drawn ways for the gores parts, in game tiles: the first is the way, the others second ways
	struct SPath
	{
		bool m_Second = false;
		std::vector<ivec2> m_vPoints;
	};
	std::vector<SPath> m_vPaths;
	struct SPathUndo
	{
		std::vector<SPath> m_vPaths;
		const void *m_pHistoryTop; // the map undo step that was last then; a newer map change is undone first
	};
	std::vector<SPathUndo> m_vPathUndo;
	std::vector<SPathUndo> m_vPathRedo;
	// the objects the last placing put on the map, to find them by a right click
	struct SPlacement
	{
		int m_Kind;
		int m_Object;
		std::vector<ivec2> m_vCells;
	};
	std::vector<SPlacement> m_vPlacements;
	int m_DrawnPath = -1;
	bool m_DrawingPath = false;
	int m_Amount = 10;	char m_aStatus[128] = "";

private:
	void PushSource(const char *pName, const char *pPath, const char *pGroupName, int Group, bool UseMainLayer, bool DetailOnly);
	int FindOrAddImage(const SLayer &Layer);
	int FindOrAddEnvelope(int SourceEnvelope);

	std::vector<IGraphics::CTextureHandle> m_vTextures;

	// the preview of a group of the background map
	struct SBgPreviewLayer
	{
		IGraphics::CTextureHandle m_Texture;
		bool m_Quads = false;
		int m_Width = 0;
		int m_Height = 0;
		CColor m_Color;
		std::vector<CTile> m_vTiles;
		std::vector<CQuad> m_vQuads;
	};
	std::vector<SBgPreviewLayer> m_vBgPreview;
	std::vector<IGraphics::CTextureHandle> m_vBgPreviewTextures;
	int m_BgPreviewGroup = -1;
	int m_BgPreviewSource = -1;
	bool m_BgPreviewBoundsValid = false;
	float m_aBgPreviewBounds[4] = {0.0f, 0.0f, 0.0f, 0.0f};

	CEditor *m_pEditor = nullptr;
};

#endif
