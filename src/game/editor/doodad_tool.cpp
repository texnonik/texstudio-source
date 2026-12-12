#include "doodad_tool.h"

#include "editor.h"
#include "editor_actions.h"

#include "mapitems/envelope.h"
#include "mapitems/layer_quads.h"

#include <base/io.h>
#include <base/mem.h>
#include <base/str.h>

#include <engine/gfx/image_manipulation.h>
#include <engine/graphics.h>
#include <engine/shared/datafile.h>
#include <engine/storage.h>

#include <game/client/ui.h>
#include <game/gamecore.h>
#include <game/editor/mapitems/image.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>

struct SDoodadSource
{
	const char *m_pName;
	const char *m_pPath;
	const char *m_pGroupName;
	int m_Group;
	bool m_UseMainLayer;
	bool m_DetailOnly;
};
static const SDoodadSource s_aDoodadSources[] = {
	{"run_overworld", "maps/run_overworld.map", "run_overwor", 1, true, false},
	{"Sunny Side Up", "maps/Sunny Side Up.map", "Sunny Side", 6, true, false},
	{"run_short_for_fudgy", "maps/run_short_for_fudgy.map", "run_short_f", 9, false, false},
	{"run_4noobbasher", "maps/run_4noobbasher.map", "run_4noobba", 6, false, false},
	{"run_4Tezcan3", "maps/run_4Tezcan3.map", "run_4Tezcan", 8, false, true},
};
static const char *const DOODAD_SETTINGS_FILE = "editor/surface_doodads.txt";
static const char *const DOODAD_OLD_GROUP_NAME = "doodads";

static const ivec2 s_aAirDirection[CDoodadTool::NUM_KINDS] = {ivec2(0, -1), ivec2(0, 1), ivec2(1, 0), ivec2(-1, 0), ivec2(0, 0)};
static const char *const s_apKindNames[CDoodadTool::NUM_KINDS] = {"Floor", "Ceiling", "Left wall", "Right wall", "Middle"};
static const int MIDDLE_GAP = 3; // the middle objects are this far from every block

static std::vector<CTile> ReadLayer(CDataFileReader &Reader, const CMapItemLayerTilemap *pItem)
{
	const int64_t Total = (int64_t)pItem->m_Width * pItem->m_Height;
	std::vector<CTile> vTiles(Total, CTile{});
	const CTile *pData = static_cast<const CTile *>(Reader.GetData(pItem->m_Data));
	if(pData == nullptr)
		return vTiles;
	const int NumStored = Reader.GetDataSize(pItem->m_Data) / sizeof(CTile);
	const bool UsesSkip = pItem->m_Version >= 4;
	int64_t Pos = 0;
	for(int i = 0; i < NumStored && Pos < Total; i++)
	{
		const int Repeat = UsesSkip ? pData[i].m_Skip + 1 : 1;
		for(int r = 0; r < Repeat && Pos + r < Total; r++)
		{
			vTiles[Pos + r] = pData[i];
			vTiles[Pos + r].m_Skip = 0;
		}
		Pos += Repeat;
	}
	Reader.UnloadData(pItem->m_Data);
	return vTiles;
}

static bool LoadSourceImage(IGraphics *pGraphics, CDataFileReader &Reader, int ImageIndex, CImageInfo &Image, int *pExternal)
{
	int ImageStart, NumImages;
	Reader.GetType(MAPITEMTYPE_IMAGE, &ImageStart, &NumImages);
	if(ImageIndex < 0 || ImageIndex >= NumImages)
		return false;
	const CMapItemImage_v2 *pItem = static_cast<const CMapItemImage_v2 *>(Reader.GetItem(ImageStart + ImageIndex));
	*pExternal = pItem->m_External;
	if(pItem->m_External)
	{
		const char *pName = Reader.GetDataString(pItem->m_ImageName);
		if(pName == nullptr)
			return false;
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "mapres/%s.png", pName);
		Reader.UnloadData(pItem->m_ImageName);
		if(!pGraphics->LoadPng(Image, aPath, IStorage::TYPE_ALL))
			return false;
		ConvertToRgba(Image);
	}
	else
	{
		const void *pData = Reader.GetData(pItem->m_ImageData);
		if(pData == nullptr)
			return false;
		Image.m_Width = pItem->m_Width;
		Image.m_Height = pItem->m_Height;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		const size_t Size = Image.DataSize();
		Image.m_pData = static_cast<uint8_t *>(malloc(Size));
		mem_copy(Image.m_pData, pData, Size);
		Reader.UnloadData(pItem->m_ImageData);
	}
	return true;
}

// what is left of the areas without this rectangle
static void CutAreas(std::vector<CDoodadTool::SArea> &vAreas, int X0, int Y0, int X1, int Y1)
{
	std::vector<CDoodadTool::SArea> vLeft;
	for(const CDoodadTool::SArea &Area : vAreas)
	{
		if(Area.m_X1 < X0 || Area.m_X0 > X1 || Area.m_Y1 < Y0 || Area.m_Y0 > Y1)
		{
			vLeft.push_back(Area);
			continue;
		}
		const int RowTop = std::max(Area.m_Y0, Y0);
		const int RowBottom = std::min(Area.m_Y1, Y1);
		if(Area.m_Y0 < Y0)
			vLeft.push_back({Area.m_X0, Area.m_Y0, Area.m_X1, Y0 - 1});
		if(Area.m_Y1 > Y1)
			vLeft.push_back({Area.m_X0, Y1 + 1, Area.m_X1, Area.m_Y1});
		if(Area.m_X0 < X0)
			vLeft.push_back({Area.m_X0, RowTop, X0 - 1, RowBottom});
		if(Area.m_X1 > X1)
			vLeft.push_back({X1 + 1, RowTop, Area.m_X1, RowBottom});
	}
	vAreas = vLeft;
}

void CDoodadTool::Init(CEditor *pEditor)
{
	if(m_pEditor != nullptr)
		return;
	m_pEditor = pEditor;
	for(const SDoodadSource &Source : s_aDoodadSources)
		PushSource(Source.m_pName, Source.m_pPath, Source.m_pGroupName, Source.m_Group, Source.m_UseMainLayer, Source.m_DetailOnly);

	char *pFile = pEditor->Storage()->ReadFileStr(DOODAD_SETTINGS_FILE, IStorage::TYPE_SAVE);
	if(pFile == nullptr)
		return;
	char *pLine = pFile;
	while(pLine != nullptr && *pLine != '\0')
	{
		char *pNext = strchr(pLine, '\n');
		if(pNext != nullptr)
			*pNext++ = '\0';
		int a, b, c, d;
		if(str_startswith(pLine, "map "))
		{
			// a map the user added, named after its file
			const char *pPath = pLine + 4;
			const char *pSlash = strrchr(pPath, '/');
			char aName[128];
			str_copy(aName, pSlash != nullptr ? pSlash + 1 : pPath);
			if(str_endswith(aName, ".map"))
				aName[str_length(aName) - 4] = '\0';
			PushSource(aName, pPath, aName, -1, true, false);
		}
		else if(sscanf(pLine, "bgsource %d", &a) == 1)
			m_BgSource = std::clamp(a, 0, (int)m_vSources.size() - 1);
		else if(str_startswith(pLine, "bggroups "))
		{
			int Used = 0;
			const char *pRead = pLine + 9;
			while(sscanf(pRead, "%d%n", &a, &Used) == 1)
			{
				m_vBgGroups.push_back(a);
				pRead += Used;
			}
		}
		else if(str_startswith(pLine, "mapgroup "))
		{
			int Used = 0;
			const char *pRead = pLine + 9;
			while(sscanf(pRead, "%d%n", &a, &Used) == 1)
			{
				if(m_vSources.size() > std::size(s_aDoodadSources))
					m_vSources.back().m_vGroups.push_back(a);
				pRead += Used;
			}
		}
		else if(str_startswith(pLine, "pick "))
		{
			int Used = 0;
			const char *pRead = pLine + 5;
			if(sscanf(pRead, "%d%n", &a, &Used) == 1 && a >= 0 && a < NUM_KINDS)
			{
				const int Kind = a;
				m_avPicked[Kind].clear();
				pRead += Used;
				while(sscanf(pRead, "%d%n", &a, &Used) == 1)
				{
					m_avPicked[Kind].push_back(a);
					pRead += Used;
				}
			}
		}
		else if(sscanf(pLine, "amount %d", &a) == 1)
			m_Amount = std::clamp(a, 0, 100000);
		else if(sscanf(pLine, "source %d", &a) == 1)
			m_Source = std::clamp(a, 0, (int)m_vSources.size() - 1);
		else if(sscanf(pLine, "choice %d %d %d %d", &a, &b, &c, &d) == 4)
		{
			m_aChoice[KIND_FLOOR] = a;
			m_aChoice[KIND_CEILING] = b;
			m_aChoice[KIND_LEFT_WALL] = c;
			m_aChoice[KIND_RIGHT_WALL] = d;
			int e;
			if(sscanf(pLine, "choice %d %d %d %d %d", &a, &b, &c, &d, &e) == 5)
				m_aChoice[KIND_MIDDLE] = e;
		}
		else if(sscanf(pLine, "area %d %d %d %d", &a, &b, &c, &d) == 4)
		{
			CutAreas(m_vAreas, a, b, c, d);
			m_vAreas.push_back({a, b, c, d});
		}
		else if(str_startswith(pLine, "path "))
		{
			int Used = 0;
			const char *pRead = pLine + 5;
			if(sscanf(pRead, "%d%n", &a, &Used) == 1)
			{
				SPath Path;
				Path.m_Second = a != 0;
				pRead += Used;
				while(sscanf(pRead, "%d %d%n", &b, &c, &Used) == 2)
				{
					Path.m_vPoints.emplace_back(b, c);
					pRead += Used;
				}
				// the way first, the second ways after it
				if(Path.m_vPoints.size() >= 2)
					m_vPaths.insert(Path.m_Second ? m_vPaths.end() : m_vPaths.begin(), Path);
			}
		}
		pLine = pNext;
	}
	free(pFile);
}

void CDoodadTool::PushSource(const char *pName, const char *pPath, const char *pGroupName, int Group, bool UseMainLayer, bool DetailOnly)
{
	SSource Source;
	str_copy(Source.m_aName, pName);
	str_copy(Source.m_aPath, pPath);
	Source.m_Group = Group;
	Source.m_UseMainLayer = UseMainLayer;
	Source.m_DetailOnly = DetailOnly;

	// every map has its own group, also when the names only differ after 11 characters
	char aBase[9];
	str_copy(aBase, pGroupName);
	str_copy(Source.m_aGroupName, pGroupName);
	for(int Number = 2;; Number++)
	{
		bool Taken = false;
		for(const SSource &Other : m_vSources)
			Taken = Taken || str_comp(Other.m_aGroupName, Source.m_aGroupName) == 0;
		if(!Taken)
			break;
		str_format(Source.m_aGroupName, sizeof(Source.m_aGroupName), "%s %d", aBase, Number);
	}
	m_vSources.push_back(Source);
}

void CDoodadTool::AddSource(const char *pPath)
{
	for(size_t i = 0; i < m_vSources.size(); i++)
	{
		if(str_comp_nocase(m_vSources[i].m_aPath, pPath) == 0)
		{
			SetSource(i);
			return;
		}
	}
	const char *pSlash = strrchr(pPath, '/');
	char aName[128];
	str_copy(aName, pSlash != nullptr ? pSlash + 1 : pPath);
	if(str_endswith(aName, ".map"))
		aName[str_length(aName) - 4] = '\0';
	PushSource(aName, pPath, aName, -1, true, false);
	SetSource((int)m_vSources.size() - 1);
}

void CDoodadTool::RemoveSource(int Source)
{
	// only maps the user added, the map file itself stays
	if(Source < (int)std::size(s_aDoodadSources) || Source >= (int)m_vSources.size())
		return;
	m_vSources.erase(m_vSources.begin() + Source);
	if(m_BgSource == Source)
		SetBgSource(std::min(Source, (int)m_vSources.size() - 1));
	else if(m_BgSource > Source)
		m_BgSource--;
	if(m_Source == Source)
	{
		SetSource(std::min(Source, (int)m_vSources.size() - 1));
		return;
	}
	if(m_Source > Source)
		m_Source--;
	Save();
}

void CDoodadTool::SetBgSource(int Source)
{
	m_BgSource = Source;
	m_vBgGroups.clear();
	m_aStatus[0] = '\0';
	ScanBgGroups();
	Save();
}

void CDoodadTool::SetBgGroup(int Group)
{
	m_vBgGroups.clear();
	if(Group >= 0)
		m_vBgGroups.push_back(Group);
	Save();
}

void CDoodadTool::ToggleBgGroup(int Group)
{
	const auto Found = std::find(m_vBgGroups.begin(), m_vBgGroups.end(), Group);
	if(Found != m_vBgGroups.end())
		m_vBgGroups.erase(Found);
	else
		m_vBgGroups.insert(std::lower_bound(m_vBgGroups.begin(), m_vBgGroups.end(), Group), Group);
	Save();
}

void CDoodadTool::ScanBgGroups()
{
	m_vBgChoices.clear();
	CDataFileReader Reader;
	if(!Reader.Open(m_pEditor->Storage(), m_vSources[m_BgSource].m_aPath, IStorage::TYPE_ALL))
	{
		str_format(m_aStatus, sizeof(m_aStatus), "Could not open %s", m_vSources[m_BgSource].m_aPath);
		return;
	}
	int GroupStart, NumGroups;
	Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &NumGroups);
	for(int g = 0; g < NumGroups; g++)
	{
		const CMapItemGroup *pGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		char aGroupName[12] = "";
		if(pGroup->m_Version >= 3)
			IntsToStr(pGroup->m_aName, std::size(pGroup->m_aName), aGroupName, std::size(aGroupName));
		SGroupChoice Choice;
		Choice.m_Group = g;
		str_format(Choice.m_aName, sizeof(Choice.m_aName), "%d: %s", g, aGroupName[0] != '\0' ? aGroupName : "no name");
		m_vBgChoices.push_back(Choice);
	}
}

void CDoodadTool::SetSourceGroup(int Group)
{
	m_vSources[m_Source].m_vGroups.clear();
	if(Group >= 0)
		m_vSources[m_Source].m_vGroups.push_back(Group);
	SetSource(m_Source);
}

void CDoodadTool::ToggleSourceGroup(int Group)
{
	std::vector<int> &vGroups = m_vSources[m_Source].m_vGroups;
	const auto Found = std::find(vGroups.begin(), vGroups.end(), Group);
	if(Found != vGroups.end())
		vGroups.erase(Found);
	else
		vGroups.insert(std::lower_bound(vGroups.begin(), vGroups.end(), Group), Group);
	SetSource(m_Source);
}

void CDoodadTool::ToggleObject(int Kind, int Object)
{
	std::vector<int> &vPicked = m_avPicked[Kind];
	if(m_aChoice[Kind] >= 0)
		vPicked = {m_aChoice[Kind]};
	else if(m_aChoice[Kind] != CHOICE_SEVERAL)
		vPicked.clear();

	const auto Found = std::find(vPicked.begin(), vPicked.end(), Object);
	if(Found != vPicked.end())
		vPicked.erase(Found);
	else
		vPicked.insert(std::lower_bound(vPicked.begin(), vPicked.end(), Object), Object);

	m_aChoice[Kind] = vPicked.empty() ? CHOICE_ALL : vPicked.size() == 1 ? vPicked[0] : CHOICE_SEVERAL;
	Save();
}

void CDoodadTool::ExcludeObject(int Kind, int Object)
{
	const int Num = (int)m_avObjects[Kind].size();
	if(Object < 0 || Object >= Num)
		return;
	std::vector<int> vOn;
	if(m_aChoice[Kind] == CHOICE_ALL)
		for(int i = 0; i < Num; i++)
			vOn.push_back(i);
	else if(m_aChoice[Kind] == CHOICE_SEVERAL)
		vOn = m_avPicked[Kind];
	else if(m_aChoice[Kind] >= 0)
		vOn.push_back(m_aChoice[Kind]);
	const auto Found = std::find(vOn.begin(), vOn.end(), Object);
	if(Found != vOn.end())
		vOn.erase(Found);
	else
		vOn.insert(std::lower_bound(vOn.begin(), vOn.end(), Object), Object);
	m_avPicked[Kind] = vOn;
	m_aChoice[Kind] = vOn.empty() ? CHOICE_NONE : (int)vOn.size() == Num ? CHOICE_ALL : vOn.size() == 1 ? vOn[0] : CHOICE_SEVERAL;
	Save();
}

bool CDoodadTool::ExcludePlacedAt(int X, int Y)
{
	if(!m_RightClickExclude)
		return false;
	for(const SPlacement &Placement : m_vPlacements)
	{
		for(const ivec2 &Cell : Placement.m_vCells)
		{
			if(Cell.x != X || Cell.y != Y)
				continue;
			const int Kind = Placement.m_Kind, Object = Placement.m_Object;
			const int Choice = m_aChoice[Kind];
			const bool On = Choice == CHOICE_ALL || Choice == Object || (Choice == CHOICE_SEVERAL && std::find(m_avPicked[Kind].begin(), m_avPicked[Kind].end(), Object) != m_avPicked[Kind].end());
			if(On)
				ExcludeObject(Kind, Object);
			Place();
			char aStatus[sizeof(m_aStatus)];
			str_format(aStatus, sizeof(aStatus), "%s object %d off. %s", s_apKindNames[Kind], Object + 1, m_aStatus);
			str_copy(m_aStatus, aStatus);
			return true;
		}
	}
	return false;
}

static void DoodadSlotPath(int Slot, char *pPath, int Size)
{
	str_format(pPath, Size, "editor/doodad_slot_%d.txt", Slot);
}

constexpr int MAX_DOODAD_SLOTS = 12;

void CDoodadTool::CountSlots()
{
	m_NumSlots = 0;
	char aPath[64];
	for(int Slot = 1; Slot <= MAX_DOODAD_SLOTS; Slot++)
	{
		DoodadSlotPath(Slot, aPath, sizeof(aPath));
		if(!m_pEditor->Storage()->FileExists(aPath, IStorage::TYPE_SAVE))
			break;
		m_NumSlots = Slot;
	}
}

// a slot keeps the map, the objects on each surface and the amount
void CDoodadTool::SaveSlot(int Slot)
{
	char aPath[64];
	DoodadSlotPath(Slot, aPath, sizeof(aPath));
	m_pEditor->Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = m_pEditor->Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		str_format(m_aStatus, sizeof(m_aStatus), "Could not save slot %d.", Slot);
		return;
	}
	char aLine[640];
	str_format(aLine, sizeof(aLine), "map %s\namount %d\nchoice %d %d %d %d %d\n", m_vSources[m_Source].m_aPath, m_Amount, m_aChoice[KIND_FLOOR], m_aChoice[KIND_CEILING], m_aChoice[KIND_LEFT_WALL], m_aChoice[KIND_RIGHT_WALL], m_aChoice[KIND_MIDDLE]);
	io_write(File, aLine, str_length(aLine));
	for(int k = 0; k < NUM_KINDS; k++)
	{
		if(m_aChoice[k] != CHOICE_SEVERAL)
			continue;
		str_format(aLine, sizeof(aLine), "pick %d", k);
		io_write(File, aLine, str_length(aLine));
		for(const int Object : m_avPicked[k])
		{
			str_format(aLine, sizeof(aLine), " %d", Object);
			io_write(File, aLine, str_length(aLine));
		}
		io_write(File, "\n", 1);
	}
	io_close(File);
	str_format(m_aStatus, sizeof(m_aStatus), "Saved the doodad settings into slot %d.", Slot);
}

bool CDoodadTool::LoadSlot(int Slot)
{
	char aPath[64];
	DoodadSlotPath(Slot, aPath, sizeof(aPath));
	char *pFile = m_pEditor->Storage()->ReadFileStr(aPath, IStorage::TYPE_SAVE);
	if(pFile == nullptr)
	{
		str_format(m_aStatus, sizeof(m_aStatus), "Slot %d is empty.", Slot);
		return false;
	}
	int aChoice[NUM_KINDS] = {CHOICE_ALL, CHOICE_ALL, CHOICE_ALL, CHOICE_ALL, CHOICE_ALL};
	std::vector<int> avPicked[NUM_KINDS];
	int Amount = m_Amount;
	char *pLine = pFile;
	while(pLine != nullptr && *pLine != '\0')
	{
		char *pNext = strchr(pLine, '\n');
		if(pNext != nullptr)
			*pNext++ = '\0';
		const int Length = str_length(pLine);
		if(Length > 0 && pLine[Length - 1] == '\r')
			pLine[Length - 1] = '\0';
		int a, b, c, d, e, Used = 0;
		if(str_startswith(pLine, "map "))
			AddSource(pLine + 4); // finds the map in the list, or adds it again
		else if(sscanf(pLine, "amount %d", &a) == 1)
			Amount = std::clamp(a, 0, 100000);
		else if(sscanf(pLine, "choice %d %d %d %d %d", &a, &b, &c, &d, &e) == 5)
		{
			aChoice[KIND_FLOOR] = a;
			aChoice[KIND_CEILING] = b;
			aChoice[KIND_LEFT_WALL] = c;
			aChoice[KIND_RIGHT_WALL] = d;
			aChoice[KIND_MIDDLE] = e;
		}
		else if(sscanf(pLine, "pick %d%n", &a, &Used) == 1 && a >= 0 && a < NUM_KINDS)
		{
			const char *pRead = pLine + Used;
			while(sscanf(pRead, "%d%n", &b, &Used) == 1)
			{
				avPicked[a].push_back(b);
				pRead += Used;
			}
		}
		pLine = pNext;
	}
	free(pFile);
	m_Amount = Amount;
	for(int k = 0; k < NUM_KINDS; k++)
	{
		// objects the map does not have any more are left out
		const int Num = (int)m_avObjects[k].size();
		avPicked[k].erase(std::remove_if(avPicked[k].begin(), avPicked[k].end(), [Num](int Object) { return Object < 0 || Object >= Num; }), avPicked[k].end());
		m_avPicked[k] = avPicked[k];
		m_aChoice[k] = aChoice[k] >= Num ? CHOICE_ALL : aChoice[k] == CHOICE_SEVERAL && avPicked[k].empty() ? CHOICE_ALL : aChoice[k];
	}
	Save();
	str_format(m_aStatus, sizeof(m_aStatus), "Loaded the doodad settings of slot %d.", Slot);
	return true;
}

void CDoodadTool::DeleteSlot(int Slot)
{
	char aPath[64], aNext[64];
	DoodadSlotPath(Slot, aPath, sizeof(aPath));
	m_pEditor->Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE);
	for(int s = Slot + 1; s <= m_NumSlots; s++)
	{
		DoodadSlotPath(s - 1, aPath, sizeof(aPath));
		DoodadSlotPath(s, aNext, sizeof(aNext));
		m_pEditor->Storage()->RenameFile(aNext, aPath, IStorage::TYPE_SAVE);
	}
	CountSlots();
	str_format(m_aStatus, sizeof(m_aStatus), "Deleted the save %d.", Slot);
}

void CDoodadTool::PushPathUndo()
{
	const auto &vpUndo = m_pEditor->Map()->m_EditorHistory.m_vpUndoActions;
	m_vPathUndo.push_back({m_vPaths, vpUndo.empty() ? nullptr : vpUndo.back().get()});
	if(m_vPathUndo.size() > 50)
		m_vPathUndo.erase(m_vPathUndo.begin());
	m_vPathRedo.clear(); // a new change: what was taken back can't come again
}

bool CDoodadTool::RedoPath()
{
	if(m_vPathRedo.empty())
		return false;
	// a map change taken back after the ways is redone after them
	const auto &vpUndo = m_pEditor->Map()->m_EditorHistory.m_vpUndoActions;
	const void *pTop = vpUndo.empty() ? nullptr : vpUndo.back().get();
	if(pTop != m_vPathRedo.back().m_pHistoryTop)
		return false;
	m_vPathUndo.push_back({m_vPaths, pTop});
	m_vPaths = m_vPathRedo.back().m_vPaths;
	m_vPathRedo.pop_back();
	m_DrawnPath = -1;
	m_SelectingArea = false;
	m_DrawingPath = true;
	Save();
	return true;
}

bool CDoodadTool::UndoPath()
{
	if(m_vPathUndo.empty())
		return false;
	// a map change made after the ways were removed is undone first
	const auto &vpUndo = m_pEditor->Map()->m_EditorHistory.m_vpUndoActions;
	const void *pTop = vpUndo.empty() ? nullptr : vpUndo.back().get();
	if(pTop != m_vPathUndo.back().m_pHistoryTop)
		return false;
	m_vPathRedo.push_back({m_vPaths, pTop}); // Ctrl+Y brings this back
	m_vPaths = m_vPathUndo.back().m_vPaths;
	m_vPathUndo.pop_back();
	m_DrawnPath = -1;
	// the way comes back with the gores button selected, to draw on
	m_SelectingArea = false;
	m_DrawingPath = true;
	Save();
	return true;
}

void CDoodadTool::CancelPath()
{
	if(!m_vPaths.empty())
	{
		PushPathUndo();
		m_vPaths.clear();
		m_DrawnPath = -1;
		Save();
	}
	m_DrawingPath = false;
	m_PathGenerated = true; // nothing is left to remove
	m_GoresActive = false;
}

void CDoodadTool::SetSource(int Source)
{
	m_Source = Source;
	for(int &Choice : m_aChoice)
		Choice = CHOICE_ALL;
	m_aStatus[0] = '\0';
	Scan();
	Save();
}

void CDoodadTool::Save() const
{
	m_pEditor->Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = m_pEditor->Storage()->OpenFile(DOODAD_SETTINGS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char aLine[640];
	for(size_t i = std::size(s_aDoodadSources); i < m_vSources.size(); i++)
	{
		str_format(aLine, sizeof(aLine), "map %s\n", m_vSources[i].m_aPath);
		io_write(File, aLine, str_length(aLine));
		if(!m_vSources[i].m_vGroups.empty())
		{
			io_write(File, "mapgroup", 8);
			for(const int Group : m_vSources[i].m_vGroups)
			{
				str_format(aLine, sizeof(aLine), " %d", Group);
				io_write(File, aLine, str_length(aLine));
			}
			io_write(File, "\n", 1);
		}
	}
	str_format(aLine, sizeof(aLine), "amount %d\nsource %d\nchoice %d %d %d %d %d\n", m_Amount, m_Source, m_aChoice[KIND_FLOOR], m_aChoice[KIND_CEILING], m_aChoice[KIND_LEFT_WALL], m_aChoice[KIND_RIGHT_WALL], m_aChoice[KIND_MIDDLE]);
	io_write(File, aLine, str_length(aLine));
	str_format(aLine, sizeof(aLine), "bgsource %d\n", m_BgSource);
	io_write(File, aLine, str_length(aLine));
	if(!m_vBgGroups.empty())
	{
		io_write(File, "bggroups", 8);
		for(const int Group : m_vBgGroups)
		{
			str_format(aLine, sizeof(aLine), " %d", Group);
			io_write(File, aLine, str_length(aLine));
		}
		io_write(File, "\n", 1);
	}
	for(int k = 0; k < NUM_KINDS; k++)
	{
		if(m_aChoice[k] != CHOICE_SEVERAL)
			continue;
		str_format(aLine, sizeof(aLine), "pick %d", k);
		io_write(File, aLine, str_length(aLine));
		for(const int Object : m_avPicked[k])
		{
			str_format(aLine, sizeof(aLine), " %d", Object);
			io_write(File, aLine, str_length(aLine));
		}
		io_write(File, "\n", 1);
	}
	for(const SArea &Area : m_vAreas)
	{
		str_format(aLine, sizeof(aLine), "area %d %d %d %d\n", Area.m_X0, Area.m_Y0, Area.m_X1, Area.m_Y1);
		io_write(File, aLine, str_length(aLine));
	}
	for(const SPath &Path : m_vPaths)
	{
		str_format(aLine, sizeof(aLine), "path %d", Path.m_Second ? 1 : 0);
		io_write(File, aLine, str_length(aLine));
		for(const ivec2 &Point : Path.m_vPoints)
		{
			str_format(aLine, sizeof(aLine), " %d %d", Point.x, Point.y);
			io_write(File, aLine, str_length(aLine));
		}
		io_write(File, "\n", 1);
	}
	io_close(File);
}

void CDoodadTool::SelectArea(int X0, int Y0, int X1, int Y1, bool Add)
{
	// Add: the dragged part is selected; else (shift held) it is deselected, what is left of an area stays selected
	CutAreas(m_vAreas, X0, Y0, X1, Y1);
	if(Add)
		m_vAreas.push_back({X0, Y0, X1, Y1});
	Save();
}

bool CDoodadTool::RemoveAreaAt(int X, int Y)
{
	for(size_t i = m_vAreas.size(); i-- > 0;)
	{
		const SArea &Area = m_vAreas[i];
		if(X >= Area.m_X0 && X <= Area.m_X1 && Y >= Area.m_Y0 && Y <= Area.m_Y1)
		{
			m_vAreas.erase(m_vAreas.begin() + i);
			Save();
			return true;
		}
	}
	return false;
}

void CDoodadTool::CheckMapChange(const CEditorMap *pMap)
{
	if(pMap == m_pLastMap)
		return;
	const bool First = m_pLastMap == nullptr;
	m_pLastMap = pMap;
	if(First)
		return;
	m_SelectingArea = false;
	m_DrawingPath = false;
	m_vPathUndo.clear();
	m_vPathRedo.clear();
	m_vPlacements.clear();
	if(!m_vAreas.empty() || !m_vPaths.empty())
	{
		m_vAreas.clear();
		m_vPaths.clear();
		Save();
	}
}

void CDoodadTool::RenderAreas(CLayerGroup *pGroup)
{
	if(m_vAreas.empty() && m_vPaths.empty())
		return;
	pGroup->MapScreen();
	for(const SArea &Area : m_vAreas)
	{
		CUIRect Rect;
		Rect.x = Area.m_X0 * 32.0f;
		Rect.y = Area.m_Y0 * 32.0f;
		Rect.w = (Area.m_X1 - Area.m_X0 + 1) * 32.0f;
		Rect.h = (Area.m_Y1 - Area.m_Y0 + 1) * 32.0f;
		Rect.Draw(m_AreaColor, IGraphics::CORNER_NONE, 0.0f);
	}
	// the way orange with its start green and its finish red, the second ways pink;
	// zoomed far out the dots grow so the way stays seen (at least 5 and 10 pixels), zoomed in they are normal again
	const float WorldPerPixel = m_pEditor->Graphics()->GetScreen().Width() / std::max(1, m_pEditor->Graphics()->ScreenWidth());
	const float DotSize = std::max(16.0f, 5.0f * WorldPerPixel);
	const float EndSize = std::max(28.0f, 10.0f * WorldPerPixel);
	for(const SPath &Path : m_vPaths)
	{
		for(size_t i = 0; i < Path.m_vPoints.size(); i++)
		{
			const bool End = !Path.m_Second && (i == 0 || i + 1 == Path.m_vPoints.size());
			const float Size = End ? EndSize : DotSize;
			CUIRect Rect;
			Rect.x = Path.m_vPoints[i].x * 32.0f + 16.0f - Size / 2.0f;
			Rect.y = Path.m_vPoints[i].y * 32.0f + 16.0f - Size / 2.0f;
			Rect.w = Rect.h = Size;
			const ColorRGBA Color = Path.m_Second ? ColorRGBA(1.0f, 0.3f, 0.9f, 0.8f) : !End ? ColorRGBA(1.0f, 0.6f, 0.1f, 0.8f) : i == 0 ? ColorRGBA(0.2f, 1.0f, 0.3f, 0.9f) : ColorRGBA(1.0f, 0.2f, 0.2f, 0.9f);
			Rect.Draw(Color, IGraphics::CORNER_ALL, Size * 0.25f);
		}
	}
	m_pEditor->Ui()->MapScreen();
}

void CDoodadTool::BeginPath(int X, int Y, bool Second)
{
	// without shift: the way, drawing again goes on with it; with shift a new second way
	// each drawing is one Ctrl+Z step
	PushPathUndo();
	if(!Second)
	{
		if(!m_vPaths.empty() && !m_vPaths[0].m_Second)
		{
			// drawing again goes on with the way, from its end straight to where the drawing starts
			m_DrawnPath = 0;
			ExtendPath(X, Y);
			return;
		}
		m_vPaths.insert(m_vPaths.begin(), SPath{false, {ivec2(X, Y)}});
		m_DrawnPath = 0;
	}
	else
	{
		m_vPaths.push_back(SPath{true, {ivec2(X, Y)}});
		m_DrawnPath = (int)m_vPaths.size() - 1;
	}
}

void CDoodadTool::ExtendPath(int X, int Y)
{
	if(m_DrawnPath < 0 || m_DrawnPath >= (int)m_vPaths.size())
		return;
	std::vector<ivec2> &vPoints = m_vPaths[m_DrawnPath].m_vPoints;
	// one tile at a time without diagonal steps, drawing back over the way takes it back
	for(int Guard = 0; Guard < 4096 && (vPoints.back().x != X || vPoints.back().y != Y); Guard++)
	{
		const ivec2 Last = vPoints.back();
		const int Dx = X - Last.x, Dy = Y - Last.y;
		const ivec2 Next = std::abs(Dx) >= std::abs(Dy) ? ivec2(Last.x + (Dx > 0 ? 1 : -1), Last.y) : ivec2(Last.x, Last.y + (Dy > 0 ? 1 : -1));
		if(vPoints.size() >= 2 && vPoints[vPoints.size() - 2] == Next)
			vPoints.pop_back();
		else
			vPoints.push_back(Next);
	}
}

bool CDoodadTool::RemovePathAt(int X, int Y)
{
	for(size_t i = m_vPaths.size(); i-- > 0;)
		for(const ivec2 &Point : m_vPaths[i].m_vPoints)
			if(std::abs(Point.x - X) <= 1 && std::abs(Point.y - Y) <= 1)
			{
				PushPathUndo();
				m_vPaths.erase(m_vPaths.begin() + i);
				m_DrawnPath = -1;
				Save();
				return true;
			}
	return false;
}
// the spiky wall plants, they only grow out of a left or right wall
static bool IsWallPlant(int Index)
{
	return Index == 54 || Index == 55 || Index == 70 || Index == 71 || Index == 86 || Index == 87;
}

bool CDoodadTool::Scan()
{
	m_vPlacements.clear(); // the object numbers change
	m_Scanned = false;
	for(IGraphics::CTextureHandle &Texture : m_vTextures)
		m_pEditor->Graphics()->UnloadTexture(&Texture);
	m_vTextures.clear();
	m_vLayers.clear();
	for(auto &vObjects : m_avObjects)
		vObjects.clear();

	const SSource &Source = m_vSources[m_Source];
	const char *pSourcePath = Source.m_aPath;
	const int SourceGroup = Source.m_Group;
	CDataFileReader Reader;
	if(!Reader.Open(m_pEditor->Storage(), pSourcePath, IStorage::TYPE_ALL))
	{
		str_format(m_aStatus, sizeof(m_aStatus), "Could not open %s", pSourcePath);
		return false;
	}

	int GroupStart, NumGroups, LayerStart, NumLayers;
	Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &NumGroups);
	Reader.GetType(MAPITEMTYPE_LAYER, &LayerStart, &NumLayers);
	m_vGroupChoices.clear();
	for(int g = 0; g < NumGroups; g++)
	{
		const CMapItemGroup *pGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		if(pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100)
			continue;
		char aGroupName[12] = "";
		if(pGroup->m_Version >= 3)
			IntsToStr(pGroup->m_aName, std::size(pGroup->m_aName), aGroupName, std::size(aGroupName));
		SGroupChoice Choice;
		Choice.m_Group = g;
		str_format(Choice.m_aName, sizeof(Choice.m_aName), "%d: %s", g, aGroupName[0] != '\0' ? aGroupName : "no name");
		m_vGroupChoices.push_back(Choice);
	}
	if(SourceGroup >= NumGroups)
	{
		str_format(m_aStatus, sizeof(m_aStatus), "%s has no group %d", pSourcePath, SourceGroup);
		return false;
	}

	const auto &&TilemapOf = [&](const CMapItemGroup *pGroup, int l) -> const CMapItemLayerTilemap * {
		if(pGroup->m_StartLayer + l >= NumLayers)
			return nullptr;
		const CMapItemLayer *pLayer = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pGroup->m_StartLayer + l));
		if(pLayer == nullptr || pLayer->m_Type != LAYERTYPE_TILES)
			return nullptr;
		return reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
	};

	// solid are the game blocks and the main tile layer, the game layer can be only an outline
	int W = 0, H = 0;
	std::vector<char> vSolid;
	const CMapItemLayerTilemap *pMain = nullptr;
	size_t MainCells = 0;
	for(int g = 0; g < NumGroups; g++)
	{
		const CMapItemGroup *pGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		if(pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100)
			continue;
		for(int l = 0; l < pGroup->m_NumLayers; l++)
		{
			const CMapItemLayerTilemap *pTilemap = TilemapOf(pGroup, l);
			if(pTilemap == nullptr)
				continue;
			if(pTilemap->m_Flags & TILESLAYERFLAG_GAME)
			{
				W = pTilemap->m_Width;
				H = pTilemap->m_Height;
				const std::vector<CTile> vGame = ReadLayer(Reader, pTilemap);
				vSolid.assign((size_t)W * H, 0);
				for(size_t i = 0; i < vGame.size(); i++)
					vSolid[i] = vGame[i].m_Index == TILE_SOLID || vGame[i].m_Index == TILE_NOHOOK;
			}
			else if(pTilemap->m_Flags == 0 && !(pTilemap->m_Layer.m_Flags & LAYERFLAG_DETAIL))
			{
				const std::vector<CTile> vTiles = ReadLayer(Reader, pTilemap);
				const size_t Cells = std::count_if(vTiles.begin(), vTiles.end(), [](const CTile &Tile) { return Tile.m_Index != 0; });
				if(Cells > MainCells)
				{
					MainCells = Cells;
					pMain = pTilemap;
				}
			}
		}
	}
	if(vSolid.empty())
	{
		str_format(m_aStatus, sizeof(m_aStatus), "No game layer in %s", pSourcePath);
		return false;
	}
	// a map added by the user: the game layer is only an outline when another layer has more tiles
	const size_t GameCells = std::count(vSolid.begin(), vSolid.end(), 1);
	const bool AddedMap = m_Source >= (int)std::size(s_aDoodadSources);
	if(pMain != nullptr && (SourceGroup >= 0 && !AddedMap ? Source.m_UseMainLayer : MainCells > GameCells))
	{
		const std::vector<CTile> vMain = ReadLayer(Reader, pMain);
		for(int y = 0; y < std::min(H, pMain->m_Height); y++)
			for(int x = 0; x < std::min(W, pMain->m_Width); x++)
				if(vMain[(size_t)y * pMain->m_Width + x].m_Index != 0)
					vSolid[(size_t)y * W + x] = 1;
	}
	const auto &&Solid = [&](int x, int y) {
		return x >= 0 && x < W && y >= 0 && y < H && vSolid[(size_t)y * W + x];
	};

	// these tile numbers only mean something in this tileset
	const auto &&UsesTileRules = [&](const SLayer &Layer) { return str_comp(Layer.m_aImage, "jungle_doodads") == 0; };

	// the layers of the placed group are found by name, so they need different names
	const auto &&MakeNameUnique = [&](SLayer &Layer) {
		char aBase[9];
		str_copy(aBase, Layer.m_aName);
		for(int Number = 2;; Number++)
		{
			bool Taken = false;
			for(const SLayer &Other : m_vLayers)
				Taken = Taken || str_comp(Other.m_aName, Layer.m_aName) == 0;
			if(!Taken)
				return;
			str_format(Layer.m_aName, sizeof(Layer.m_aName), "%s %d", aBase, Number);
		}
	};

	// the look decides: the same tiles of the same image in the same shape, or quads of the same
	// image part that only differ by a little rotation
	const auto &&SameObject = [&](const SObject &A, const SObject &B) {
		if(A.m_vQuads.size() != B.m_vQuads.size() || A.m_Pole != B.m_Pole || A.m_Exact != B.m_Exact)
			return false;
		for(size_t q = 0; q < A.m_vQuads.size(); q++)
		{
			const CQuad &QuadA = A.m_vQuads[q].m_Quad;
			const CQuad &QuadB = B.m_vQuads[q].m_Quad;
			if(str_comp(m_vLayers[A.m_vQuads[q].m_Layer].m_aImage, m_vLayers[B.m_vQuads[q].m_Layer].m_aImage) != 0 || mem_comp(QuadA.m_aTexcoords, QuadB.m_aTexcoords, sizeof(QuadA.m_aTexcoords)) != 0)
				return false;
			const int Tolerance = 8 * 1024; // a quarter of a tile
			for(int p = 1; p < 4; p++)
			{
				if(std::abs((QuadA.m_aPoints[p].x - QuadA.m_aPoints[0].x) - (QuadB.m_aPoints[p].x - QuadB.m_aPoints[0].x)) > Tolerance ||
					std::abs((QuadA.m_aPoints[p].y - QuadA.m_aPoints[0].y) - (QuadB.m_aPoints[p].y - QuadB.m_aPoints[0].y)) > Tolerance)
					return false;
			}
		}
		if(!A.m_vQuads.empty())
			return true;
		if(A.m_vCells.size() != B.m_vCells.size())
			return false;
		for(size_t c = 0; c < A.m_vCells.size(); c++)
		{
			const SCell &CellA = A.m_vCells[c];
			const SCell &CellB = B.m_vCells[c];
			if(CellA.m_X - A.m_vCells[0].m_X != CellB.m_X - B.m_vCells[0].m_X || CellA.m_Y - A.m_vCells[0].m_Y != CellB.m_Y - B.m_vCells[0].m_Y ||
				CellA.m_Tile.m_Index != CellB.m_Tile.m_Index || CellA.m_Tile.m_Flags != CellB.m_Tile.m_Flags ||
				(A.m_Exact && CellA.m_Solid != CellB.m_Solid) || // another shape of the blocks is another variation
				str_comp(m_vLayers[CellA.m_Layer].m_aImage, m_vLayers[CellB.m_Layer].m_aImage) != 0)
				return false;
		}
		return true;
	};

	// one object: the cells it covers in the source map and its quads. A pole or an exact object is always in the air.
	struct SPoleInfo
	{
		int m_Dir = 0; // 1 up-down, 2 left-right
		int m_Start = 1;
		int m_End = 1;
		int m_Cross = 0; // the column (row) of the line in the source map
	};
	// Exact: 1 always (a bridge), 2 one of several variations (the caller checked them with 3), 3 only returns whether
	// it is a variation: it does not fit as an object of a surface and has tiles in the blocks of a corner
	const auto &&AddObject = [&](const std::vector<SCell> &vSource, const std::vector<SQuad> &vQuads, int Exact, const SPoleInfo &Pole) -> bool {
		// this tile on its own is a leftover in these maps, not an object
		if(vQuads.empty() && vSource.size() == 1 && vSource[0].m_Tile.m_Index == 255 && str_startswith(Source.m_aName, "run_4Tezcan"))
			return false;

		// the columns and rows it covers
		std::map<int, int> ColumnTop, RowLeft;
		int MinX = 1 << 30, MaxX = -1, MinY = 1 << 30, MaxY = -1;
		for(const SCell &Source : vSource)
		{
			const int x = Source.m_X;
			const int y = Source.m_Y;
			MinX = std::min(MinX, x);
			MaxX = std::max(MaxX, x);
			MinY = std::min(MinY, y);
			MaxY = std::max(MaxY, y);
			ColumnTop[x] = ColumnTop.count(x) ? std::min(ColumnTop[x], y) : y;
			RowLeft[y] = RowLeft.count(y) ? std::min(RowLeft[y], x) : x;
		}

		// which surface is it attached to. Next to a floor or ceiling it is never a wall object.
		std::map<int, int> aSurfaces[NUM_KINDS], aFound[NUM_KINDS];
		for(const auto &[x, Top] : ColumnTop)
		{
			for(int y = MinY; y <= MaxY + 2; y++)
			{
				if(Solid(x, y) && !Solid(x, y - 1))
				{
					aSurfaces[KIND_FLOOR][y]++;
					aFound[KIND_FLOOR][x] = y;
					break;
				}
			}
			for(int y = MaxY; y >= MinY - 2; y--)
			{
				if(Solid(x, y) && !Solid(x, y + 1))
				{
					aSurfaces[KIND_CEILING][y]++;
					aFound[KIND_CEILING][x] = y;
					break;
				}
			}
		}
		for(const auto &[y, Left] : RowLeft)
		{
			for(int x = MaxX; x >= MinX - 2; x--)
			{
				if(Solid(x, y) && !Solid(x + 1, y))
				{
					aSurfaces[KIND_LEFT_WALL][x]++;
					aFound[KIND_LEFT_WALL][y] = x;
					break;
				}
			}
			for(int x = MinX; x <= MaxX + 2; x++)
			{
				if(Solid(x, y) && !Solid(x - 1, y))
				{
					aSurfaces[KIND_RIGHT_WALL][x]++;
					aFound[KIND_RIGHT_WALL][y] = x;
					break;
				}
			}
		}

		// the surface most of it stands on is the one it is measured from
		const auto &&MainSurface = [&](int k) {
			int Anchor = 0, AnchorCount = 0;
			for(const auto &[Position, Num] : aSurfaces[k])
			{
				if(Num > AnchorCount)
				{
					AnchorCount = Num;
					Anchor = Position;
				}
			}
			return Anchor;
		};

		float aShares[NUM_KINDS];
		for(int k = 0; k < NUM_KINDS; k++)
		{
			int Count = 0;
			for(const auto &[Position, Num] : aSurfaces[k])
				Count += Num;
			aShares[k] = Count / (float)(k == KIND_LEFT_WALL || k == KIND_RIGHT_WALL ? RowLeft.size() : ColumnTop.size());
		}
		bool WallPlant = false, FloorPair = false;
		for(const SCell &Source : vSource)
		{
			const bool TileRules = UsesTileRules(m_vLayers[Source.m_Layer]);
			WallPlant = WallPlant || (TileRules && IsWallPlant(Source.m_Tile.m_Index));
			FloorPair = FloorPair || (TileRules && (Source.m_Tile.m_Index == 62 || Source.m_Tile.m_Index == 63));
		}
		int Kind = -1;
		if(Exact == 1 || Pole.m_Dir != 0)
			Kind = KIND_MIDDLE;
		else if(WallPlant)
		{
			if(aShares[KIND_LEFT_WALL] >= 0.5f || aShares[KIND_RIGHT_WALL] >= 0.5f)
				Kind = aShares[KIND_LEFT_WALL] >= aShares[KIND_RIGHT_WALL] ? KIND_LEFT_WALL : KIND_RIGHT_WALL;
		}
		else if(FloorPair)
		{
			if(aShares[KIND_FLOOR] >= 0.5f)
				Kind = KIND_FLOOR;
		}
		else if(aShares[KIND_FLOOR] >= 0.5f && aShares[KIND_CEILING] >= 0.5f)
			Kind = MainSurface(KIND_FLOOR) - MaxY <= MinY - MainSurface(KIND_CEILING) ? KIND_FLOOR : KIND_CEILING; // the closer one, a long vine can almost reach the floor
		else if(aShares[KIND_FLOOR] >= 0.5f)
			Kind = KIND_FLOOR;
		else if(aShares[KIND_CEILING] >= 0.5f)
			Kind = KIND_CEILING;
		else if(aShares[KIND_LEFT_WALL] >= 0.5f || aShares[KIND_RIGHT_WALL] >= 0.5f)
			Kind = aShares[KIND_LEFT_WALL] >= aShares[KIND_RIGHT_WALL] ? KIND_LEFT_WALL : KIND_RIGHT_WALL;
		if(Exact == 3)
		{
			// a variation does not have its surface along its whole length and is in the blocks above or below and beside
			bool Fits = Kind >= 0 && Kind != KIND_MIDDLE;
			if(Fits && (Kind == KIND_LEFT_WALL || Kind == KIND_RIGHT_WALL))
				for(const auto &[y, Left] : RowLeft)
					Fits = Fits && aFound[Kind].count(y);
			else if(Fits)
				for(const auto &[x, Top] : ColumnTop)
					Fits = Fits && aFound[Kind].count(x);
			bool Vertical = false, Horizontal = false;
			for(const SCell &Cell : vSource)
			{
				if(!Solid(Cell.m_X, Cell.m_Y))
					continue;
				Vertical = Vertical || !Solid(Cell.m_X, Cell.m_Y - 1) || !Solid(Cell.m_X, Cell.m_Y + 1);
				Horizontal = Horizontal || !Solid(Cell.m_X - 1, Cell.m_Y) || !Solid(Cell.m_X + 1, Cell.m_Y);
			}
			return !Fits && Vertical && Horizontal;
		}
		if(Exact == 2)
			Kind = KIND_MIDDLE;
		if(Kind < 0)
		{
			// attached to nothing: only an object far from every block is one, in the middle of the air
			for(int y = MinY - MIDDLE_GAP; y <= MaxY + MIDDLE_GAP; y++)
				for(int x = MinX - MIDDLE_GAP; x <= MaxX + MIDDLE_GAP; x++)
					if(Solid(x, y))
						return false;
			Kind = KIND_MIDDLE;
		}

		// a gap to the surface in the source map is not kept, it always touches its surface
		const int Main = MainSurface(Kind);
		int Anchor = Main;
		if(Kind == KIND_MIDDLE)
			Anchor = MinY;
		else if(Kind == KIND_FLOOR)
			Anchor = std::min(Anchor, MaxY + 1);
		else if(Kind == KIND_CEILING)
			Anchor = std::max(Anchor, MinY - 1);
		else if(Kind == KIND_LEFT_WALL)
			Anchor = std::max(Anchor, MinX - 1);
		else
			Anchor = std::min(Anchor, MaxX + 1);

		const bool Wall = Kind == KIND_LEFT_WALL || Kind == KIND_RIGHT_WALL;
		SObject Object;
		Object.m_Span = Wall ? MaxY - MinY + 1 : MaxX - MinX + 1;
		for(int i = 0; i < Object.m_Span; i++)
		{
			const auto It = aFound[Kind].find((Wall ? MinY : MinX) + i);
			Object.m_vProfile.push_back(It == aFound[Kind].end() ? 0 : It->second - Main);
		}
		Object.m_SpotIndex = std::find(Object.m_vProfile.begin(), Object.m_vProfile.end(), 0) - Object.m_vProfile.begin();
		for(const SCell &Source : vSource)
		{
			const int x = Source.m_X;
			const int y = Source.m_Y;
			Object.m_vCells.push_back({Wall ? x - Anchor : x - MinX, Wall ? y - MinY : y - Anchor, Source.m_Layer, Source.m_Tile, (bool)Solid(x, y)});
		}
		for(SQuad Quad : vQuads)
		{
			for(CPoint &Point : Quad.m_Quad.m_aPoints)
			{
				Point.x -= (Wall ? Anchor : MinX) * 32 * 1024;
				Point.y -= (Wall ? MinY : Anchor) * 32 * 1024;
			}
			Object.m_vQuads.push_back(Quad);
		}

		if(Pole.m_Dir != 0)
		{
			Object.m_Pole = Pole.m_Dir;
			Object.m_PoleStart = Pole.m_Start;
			Object.m_PoleEnd = Pole.m_End;
			Object.m_PoleCross = Pole.m_Cross - (Pole.m_Dir == 1 ? MinX : MinY);
		}
		else if(Exact)
		{
			// the rest of its box is kept as blocks and air it needs
			Object.m_Exact = true;
			for(int y = MinY; y <= MaxY; y++)
				for(int x = MinX; x <= MaxX; x++)
					if(std::none_of(vSource.begin(), vSource.end(), [&](const SCell &Cell) { return Cell.m_X == x && Cell.m_Y == y; }))
						Object.m_vCells.push_back({x - MinX, y - MinY, vSource[0].m_Layer, CTile{}, (bool)Solid(x, y)});
		}

		// an object from the floor to the ceiling needs both, the other surface is kept as blocks it needs
		if(Kind == KIND_FLOOR || Kind == KIND_CEILING)
		{
			const int Other = Kind == KIND_FLOOR ? KIND_CEILING : KIND_FLOOR;
			const int Touch = Kind == KIND_FLOOR ? MinY - 1 : MaxY + 1;
			std::vector<int> vColumns;
			for(const auto &[x, Top] : ColumnTop)
			{
				const auto It = aFound[Other].find(x);
				if(It != aFound[Other].end() && It->second == Touch)
					vColumns.push_back(x);
			}
			if(!vColumns.empty() && vColumns.size() * 2 >= ColumnTop.size())
				for(int x : vColumns)
					Object.m_vCells.push_back({x - MinX, Touch - Anchor, vSource[0].m_Layer, CTile{}, true});
		}

		// a hanging vine always starts inside the ceiling, also where it only touches it in the source map
		if(Kind == KIND_CEILING && Object.m_vQuads.empty())
		{
			int TopY = 1 << 30;
			bool AnySolid = false, Vine = false;
			for(const SCell &Cell : Object.m_vCells)
			{
				TopY = std::min(TopY, Cell.m_Y);
				AnySolid = AnySolid || Cell.m_Solid;
			}
			for(const SCell &Cell : Object.m_vCells)
				Vine = Vine || (Cell.m_Y == TopY && UsesTileRules(m_vLayers[Cell.m_Layer]) && (Cell.m_Tile.m_Index == 206 || Cell.m_Tile.m_Index == 207));
			if(Vine && !AnySolid && TopY == 1)
			{
				for(SCell &Cell : Object.m_vCells)
				{
					Cell.m_Y--;
					Cell.m_Solid = Cell.m_X >= 0 && Cell.m_X < Object.m_Span && Cell.m_Y <= Object.m_vProfile[Cell.m_X];
				}
			}
		}

		// an object drawn without its part inside the block gets it: the row touching the surface, mirrored into the block
		if((Kind == KIND_FLOOR || Kind == KIND_CEILING) && Object.m_vQuads.empty() &&
			std::none_of(Object.m_vCells.begin(), Object.m_vCells.end(), [](const SCell &Cell) { return Cell.m_Solid && Cell.m_Tile.m_Index != 0; }))
		{
			const ivec2 Into = -s_aAirDirection[Kind];
			std::vector<SCell> vCopies;
			for(const SCell &Cell : Object.m_vCells)
			{
				if(Cell.m_Tile.m_Index == 0)
					continue;
				const int Along = Wall ? Cell.m_Y : Cell.m_X;
				if(Along < 0 || Along >= Object.m_Span || (Wall ? Cell.m_X : Cell.m_Y) + (Wall ? Into.x : Into.y) != Object.m_vProfile[Along])
					continue; // it does not touch the surface
				SCell Copy = Cell;
				Copy.m_X += Into.x;
				Copy.m_Y += Into.y;
				Copy.m_Solid = true;
				if(Wall)
					Copy.m_Tile.m_Flags ^= (Copy.m_Tile.m_Flags & TILEFLAG_ROTATE) ? TILEFLAG_YFLIP : TILEFLAG_XFLIP;
				else
					Copy.m_Tile.m_Flags ^= (Copy.m_Tile.m_Flags & TILEFLAG_ROTATE) ? TILEFLAG_XFLIP : TILEFLAG_YFLIP;
				const bool Taken = std::any_of(Object.m_vCells.begin(), Object.m_vCells.end(), [&](const SCell &Other) {
					return Other.m_X == Copy.m_X && Other.m_Y == Copy.m_Y && Other.m_Layer == Copy.m_Layer;
				});
				if(!Taken)
					vCopies.push_back(Copy);
			}
			Object.m_vCells.insert(Object.m_vCells.end(), vCopies.begin(), vCopies.end());
		}

		// the same order for every object, so the same shapes compare equal
		std::sort(Object.m_vCells.begin(), Object.m_vCells.end(), [](const SCell &A, const SCell &B) {
			return A.m_Y != B.m_Y ? A.m_Y < B.m_Y : A.m_X != B.m_X ? A.m_X < B.m_X : A.m_Layer < B.m_Layer;
		});

		// the same object at another place of the map is not a new one. When it is both,
		// the one on a flat surface is kept, that one fits in more places
		const auto &&IsFlat = [](const SObject &Candidate) {
			return std::all_of(Candidate.m_vProfile.begin(), Candidate.m_vProfile.end(), [](int Height) { return Height == 0; });
		};
		for(SObject &Other : m_avObjects[Kind])
		{
			if(SameObject(Other, Object))
			{
				if(!IsFlat(Other) && IsFlat(Object))
					Other = std::move(Object);
				return false;
			}
		}
		m_avObjects[Kind].push_back(std::move(Object));
		return false;
	};

	std::map<int, IGraphics::CTextureHandle> Textures;
	const auto &&LoadLayerImage = [&](int ImageIndex, SLayer &Layer) {
		int ImageStart, NumImages;
		Reader.GetType(MAPITEMTYPE_IMAGE, &ImageStart, &NumImages);
		if(ImageIndex >= 0 && ImageIndex < NumImages)
		{
			const CMapItemImage_v2 *pImageItem = static_cast<const CMapItemImage_v2 *>(Reader.GetItem(ImageStart + ImageIndex));
			const char *pName = Reader.GetDataString(pImageItem->m_ImageName);
			if(pName != nullptr)
				str_copy(Layer.m_aImage, pName);
			Reader.UnloadData(pImageItem->m_ImageName);

			const auto It = Textures.find(ImageIndex);
			if(It != Textures.end())
			{
				Layer.m_Texture = It->second;
			}
			else
			{
				CImageInfo Image;
				int External = 0;
				if(LoadSourceImage(m_pEditor->Graphics(), Reader, ImageIndex, Image, &External))
				{
					Layer.m_Texture = m_pEditor->Graphics()->LoadTextureRaw(Image, 0, Layer.m_aImage);
					Image.Free();
					Textures[ImageIndex] = Layer.m_Texture;
					m_vTextures.push_back(Layer.m_Texture);
				}
			}
		}
	};

	// a map added by the user: its detail layers with a parallax of 100 are the doodads,
	// or everything but the main layer when it has none
	std::vector<std::pair<const CMapItemGroup *, int>> vScanLayers, vOtherLayers;
	std::vector<int> vChosenGroups = Source.m_vGroups;
	if(SourceGroup >= 0)
		vChosenGroups.push_back(SourceGroup);
	if(!vChosenGroups.empty())
	{
		for(const int ChosenGroup : vChosenGroups)
		{
			if(ChosenGroup < 0 || ChosenGroup >= NumGroups)
				continue;
			const CMapItemGroup *pSourceGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + ChosenGroup));
			for(int l = 0; l < pSourceGroup->m_NumLayers; l++)
			{
				if(AddedMap)
				{
					// the group is the user's choice, but the blocks and game layers are never objects
					if(pSourceGroup->m_StartLayer + l >= NumLayers)
						continue;
					const CMapItemLayer *pLayerItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pSourceGroup->m_StartLayer + l));
					const CMapItemLayerTilemap *pTilemap = TilemapOf(pSourceGroup, l);
					const bool Tiles = pTilemap != nullptr && pTilemap->m_Flags == 0 && pTilemap != pMain;
					const bool Quads = pLayerItem->m_Type == LAYERTYPE_QUADS && reinterpret_cast<const CMapItemLayerQuads *>(pLayerItem)->m_Image >= 0;
					if(!Tiles && !Quads)
						continue;
				}
				vScanLayers.emplace_back(pSourceGroup, l);
			}
		}
	}
	else
	{
		for(int g = 0; g < NumGroups; g++)
		{
			const CMapItemGroup *pScanGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
			if(pScanGroup->m_ParallaxX != 100 || pScanGroup->m_ParallaxY != 100)
				continue;
			for(int l = 0; l < pScanGroup->m_NumLayers && pScanGroup->m_StartLayer + l < NumLayers; l++)
			{
				const CMapItemLayer *pLayerItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pScanGroup->m_StartLayer + l));
				const CMapItemLayerTilemap *pTilemap = TilemapOf(pScanGroup, l);
				const bool Tiles = pTilemap != nullptr && pTilemap->m_Flags == 0;
				const bool Quads = pLayerItem->m_Type == LAYERTYPE_QUADS && reinterpret_cast<const CMapItemLayerQuads *>(pLayerItem)->m_Image >= 0;
				if(!Tiles && !Quads)
					continue;
				if(pLayerItem->m_Flags & LAYERFLAG_DETAIL)
					vScanLayers.emplace_back(pScanGroup, l);
				else if(pTilemap != pMain)
					vOtherLayers.emplace_back(pScanGroup, l);
			}
		}
		if(vScanLayers.empty())
			vScanLayers = vOtherLayers;
	}
	if(vScanLayers.empty())
	{
		str_format(m_aStatus, sizeof(m_aStatus), "No doodad layers in %s", pSourcePath);
		return false;
	}

	// the objects of all layers, a bridge can be made of tiles of several layers
	std::vector<std::vector<SCell>> vComponents;
	for(const auto &[pGroup, l] : vScanLayers)
	{
		// every quad is one object
		if(pGroup->m_StartLayer + l < NumLayers)
		{
			const CMapItemLayer *pCheckItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pGroup->m_StartLayer + l));
			if(Source.m_DetailOnly && pCheckItem != nullptr && !(pCheckItem->m_Flags & LAYERFLAG_DETAIL))
				continue;
			const CMapItemLayer *pLayerItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pGroup->m_StartLayer + l));
			if(pLayerItem != nullptr && pLayerItem->m_Type == LAYERTYPE_QUADS)
			{
				const CMapItemLayerQuads *pQuadsItem = reinterpret_cast<const CMapItemLayerQuads *>(pLayerItem);
				SLayer Layer;
				Layer.m_Quads = true;
				Layer.m_SourceImage = pQuadsItem->m_Image;
				Layer.m_LayerFlags = pLayerItem->m_Flags;
				if(pQuadsItem->m_Version >= 2)
					IntsToStr(pQuadsItem->m_aName, std::size(pQuadsItem->m_aName), Layer.m_aName, std::size(Layer.m_aName));
				LoadLayerImage(pQuadsItem->m_Image, Layer);
				if(Layer.m_aName[0] == '\0')
				{
					char aShortName[12]; // the size of a layer name in a map
					str_copy(aShortName, Layer.m_aImage);
					str_copy(Layer.m_aName, aShortName);
				}
				MakeNameUnique(Layer);
				const int QuadsLayerIndex = m_vLayers.size();
				m_vLayers.push_back(Layer);
				const CQuad *pQuads = static_cast<const CQuad *>(Reader.GetData(pQuadsItem->m_Data));
				for(int q = 0; pQuads != nullptr && q < pQuadsItem->m_NumQuads; q++)
				{
					const CQuad &Quad = pQuads[q];
					int X0 = Quad.m_aPoints[0].x, X1 = X0, Y0 = Quad.m_aPoints[0].y, Y1 = Y0;
					for(int p = 1; p < 4; p++)
					{
						X0 = std::min(X0, Quad.m_aPoints[p].x);
						X1 = std::max(X1, Quad.m_aPoints[p].x);
						Y0 = std::min(Y0, Quad.m_aPoints[p].y);
						Y1 = std::max(Y1, Quad.m_aPoints[p].y);
					}
					const int TileSize = 32 * 1024;
					std::vector<SCell> vSource;
					for(int y = (int)std::floor(Y0 / (float)TileSize); y <= (int)std::floor((Y1 - 1) / (float)TileSize); y++)
						for(int x = (int)std::floor(X0 / (float)TileSize); x <= (int)std::floor((X1 - 1) / (float)TileSize); x++)
							vSource.push_back({x, y, QuadsLayerIndex, CTile{}, false});
					if(!vSource.empty())
						AddObject(vSource, {SQuad{QuadsLayerIndex, Quad}}, false, SPoleInfo{});
				}
				if(pQuads != nullptr)
					Reader.UnloadData(pQuadsItem->m_Data);
				continue;
			}
		}

		const CMapItemLayerTilemap *pItem = TilemapOf(pGroup, l);
		if(pItem == nullptr || pItem->m_Flags != 0)
			continue;

		SLayer Layer;
		Layer.m_SourceImage = pItem->m_Image;
		Layer.m_Color = pItem->m_Color;
		Layer.m_LayerFlags = pItem->m_Layer.m_Flags;
		if(pItem->m_Version >= 3)
			IntsToStr(pItem->m_aName, std::size(pItem->m_aName), Layer.m_aName, std::size(Layer.m_aName));
		LoadLayerImage(pItem->m_Image, Layer);
		MakeNameUnique(Layer);
		const bool TileRules = UsesTileRules(Layer);
		const int LayerIndex = m_vLayers.size();
		m_vLayers.push_back(Layer);

		// connected tiles of one layer are one object and are never cut
		const std::vector<CTile> vTiles = ReadLayer(Reader, pItem);
		const int LayerW = pItem->m_Width;
		const int LayerH = pItem->m_Height;
		std::vector<char> vVisited(vTiles.size(), 0);
		for(int Start = 0; Start < (int)vTiles.size(); Start++)
		{
			if(vTiles[Start].m_Index == 0 || vVisited[Start])
				continue;
			std::vector<int> vKeys, vStack = {Start};
			vVisited[Start] = 1;
			while(!vStack.empty())
			{
				const int Key = vStack.back();
				vStack.pop_back();
				vKeys.push_back(Key);
				const int x = Key % LayerW;
				const int y = Key / LayerW;
				const ivec2 aDirections[] = {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)};
				for(const ivec2 &Direction : aDirections)
				{
					const int NextX = x + Direction.x;
					const int NextY = y + Direction.y;
					if(NextX < 0 || NextX >= LayerW || NextY < 0 || NextY >= LayerH)
						continue;
					const int Next = NextY * LayerW + NextX;
					if(vTiles[Next].m_Index != 0 && !vVisited[Next] && (!TileRules || IsWallPlant(vTiles[Next].m_Index) == IsWallPlant(vTiles[Key].m_Index)))
					{
						vVisited[Next] = 1;
						vStack.push_back(Next);
					}
				}
			}
			std::sort(vKeys.begin(), vKeys.end());

			std::vector<SCell> vSource;
			for(int Key : vKeys)
				vSource.push_back({Key % LayerW, Key / LayerW, LayerIndex, vTiles[Key], false});

			// a wall plant with only one half gets the mirrored half, like the others have
			if(TileRules && IsWallPlant(vSource[0].m_Tile.m_Index))
			{
				std::vector<SCell> vAdded;
				for(const SCell &Stem : vSource)
				{
					const int Index = Stem.m_Tile.m_Index;
					if(Index != 54 && Index != 70 && Index != 86)
						continue;
					const bool Flipped = Stem.m_Tile.m_Flags & TILEFLAG_XFLIP;
					const bool HasOther = std::any_of(vSource.begin(), vSource.end(), [&](const SCell &Cell) {
						return Cell.m_Y == Stem.m_Y && Cell.m_Tile.m_Index == Index && (bool)(Cell.m_Tile.m_Flags & TILEFLAG_XFLIP) != Flipped;
					});
					if(HasOther)
						continue;
					for(const SCell &Cell : vSource)
					{
						if(Cell.m_Y != Stem.m_Y)
							continue;
						SCell Mirror = Cell;
						Mirror.m_X = Flipped ? 2 * Stem.m_X + 1 - Cell.m_X : 2 * Stem.m_X - 1 - Cell.m_X;
						Mirror.m_Tile.m_Flags ^= TILEFLAG_XFLIP;
						vAdded.push_back(Mirror);
					}
				}
				vSource.insert(vSource.end(), vAdded.begin(), vAdded.end());
			}

			// a bush under the ceiling with only its flipped half gets the half inside the ceiling, like the others have
			if(TileRules)
			{
				const auto &&Bush = [](int Index) { return (Index >= 56 && Index <= 59) || (Index >= 72 && Index <= 75); };
				int TopY = 1 << 30;
				bool HalfBush = true;
				for(const SCell &Cell : vSource)
				{
					HalfBush = HalfBush && Bush(Cell.m_Tile.m_Index) && (Cell.m_Tile.m_Flags & TILEFLAG_YFLIP) && !(Cell.m_Tile.m_Flags & TILEFLAG_ROTATE);
					TopY = std::min(TopY, Cell.m_Y);
				}
				for(const SCell &Cell : vSource)
					HalfBush = HalfBush && (Cell.m_Y != TopY || Solid(Cell.m_X, TopY - 1));
				if(HalfBush)
				{
					const size_t Count = vSource.size();
					for(size_t c = 0; c < Count; c++)
					{
						SCell Mirror = vSource[c];
						Mirror.m_Y = 2 * TopY - 1 - Mirror.m_Y;
						Mirror.m_Tile.m_Flags ^= TILEFLAG_YFLIP;
						vSource.push_back(Mirror);
					}
				}
			}
			vComponents.push_back(std::move(vSource));
		}
	}

	// a pole: one tile repeated in a straight line from a block through the air into the opposite block
	const auto &&PoleOf = [&](const std::vector<SCell> &vCells, SPoleInfo &Info) {
		std::map<std::pair<int, int>, int> Counts;
		for(const SCell &Cell : vCells)
			Counts[{Cell.m_Tile.m_Index, Cell.m_Tile.m_Flags}]++;
		const auto Most = std::max_element(Counts.begin(), Counts.end(), [](const auto &A, const auto &B) { return A.second < B.second; });
		if(Most->second < 3)
			return false;
		const auto &&IsLine = [&](const SCell &Cell) { return Cell.m_Tile.m_Index == Most->first.first && Cell.m_Tile.m_Flags == Most->first.second; };
		std::vector<const SCell *> vLine;
		for(const SCell &Cell : vCells)
			if(IsLine(Cell))
				vLine.push_back(&Cell);
		for(int Dir = 1; Dir <= 2; Dir++)
		{
			const bool Vertical = Dir == 1;
			const int Cross = Vertical ? vLine[0]->m_X : vLine[0]->m_Y;
			if(std::any_of(vLine.begin(), vLine.end(), [&](const SCell *pCell) { return (Vertical ? pCell->m_X : pCell->m_Y) != Cross; }))
				continue;
			int First = 1 << 30, Last = -(1 << 30), ObjectFirst = 1 << 30, ObjectLast = -(1 << 30);
			for(const SCell *pCell : vLine)
			{
				First = std::min(First, Vertical ? pCell->m_Y : pCell->m_X);
				Last = std::max(Last, Vertical ? pCell->m_Y : pCell->m_X);
			}
			for(const SCell &Cell : vCells)
			{
				ObjectFirst = std::min(ObjectFirst, Vertical ? Cell.m_Y : Cell.m_X);
				ObjectLast = std::max(ObjectLast, Vertical ? Cell.m_Y : Cell.m_X);
			}
			if(Last - First + 1 != (int)vLine.size() || First != ObjectFirst || Last != ObjectLast)
				return false;
			// blocks at both ends and only air between them
			const auto &&SolidAt = [&](int Along) { return Vertical ? Solid(Cross, Along) : Solid(Along, Cross); };
			if(!SolidAt(First) || !SolidAt(Last))
				return false;
			int Changes = 0;
			for(int a = First + 1; a <= Last; a++)
				Changes += SolidAt(a) != SolidAt(a - 1) ? 1 : 0;
			if(Changes != 2)
				return false;
			// the ends (like caps) are the rows with more than the line, the rows between are only the line
			const auto &&Plain = [&](int Along) {
				return std::all_of(vCells.begin(), vCells.end(), [&](const SCell &Cell) {
					return (Vertical ? Cell.m_Y : Cell.m_X) != Along || ((Vertical ? Cell.m_X : Cell.m_Y) == Cross && IsLine(Cell));
				});
			};
			int Start = 0, End = 0;
			while(First + Start <= Last && !Plain(First + Start))
				Start++;
			while(Last - End >= First && !Plain(Last - End))
				End++;
			Info.m_Dir = Dir;
			Info.m_Start = std::max(Start, 1);
			Info.m_End = std::max(End, 1);
			Info.m_Cross = Cross;
			if(Info.m_Start + Info.m_End >= Last - First + 1)
				return false;
			for(int a = First + Info.m_Start; a <= Last - Info.m_End; a++)
				if(!Plain(a))
					return false;
			return true;
		}
		return false;
	};

	// a bridge goes over a gap from one wall into the other: rows of tiles (of one or more layers) on one row of air
	// between two blocks that together cover the whole gap and go into both walls. It only fits a gap of that width.
	struct SPiece
	{
		size_t m_Component, m_Begin, m_End;
		int m_Y, m_Left, m_Right;
	};
	std::vector<SPiece> vPieces;
	std::vector<char> vIsPole(vComponents.size(), 0);
	for(size_t c = 0; c < vComponents.size(); c++)
	{
		std::vector<SCell> &vCells = vComponents[c];
		SPoleInfo Pole;
		if(PoleOf(vCells, Pole))
		{
			AddObject(vCells, {}, false, Pole);
			vIsPole[c] = 1;
			continue;
		}
		std::sort(vCells.begin(), vCells.end(), [](const SCell &A, const SCell &B) { return A.m_Y != B.m_Y ? A.m_Y < B.m_Y : A.m_X < B.m_X; });
		for(size_t i = 0; i < vCells.size();)
		{
			size_t j = i + 1;
			while(j < vCells.size() && vCells[j].m_Y == vCells[i].m_Y && vCells[j].m_X == vCells[j - 1].m_X + 1)
				j++;
			const int y = vCells[i].m_Y;
			size_t k = i;
			while(k < j && Solid(vCells[k].m_X, y))
				k++;
			if(k < j)
			{
				// the gap of its first air cell, outside of it the row is only in the blocks
				int Left = vCells[k].m_X, Right = Left;
				while(Left >= 0 && !Solid(Left, y))
					Left--;
				while(Right < W && !Solid(Right, y))
					Right++;
				bool InGap = Left >= 0 && Right < W;
				for(size_t m = i; InGap && m < j; m++)
					InGap = (vCells[m].m_X > Left && vCells[m].m_X < Right) || Solid(vCells[m].m_X, y);
				if(InGap)
					vPieces.push_back({c, i, j, y, Left, Right});
			}
			i = j;
		}
	}
	std::vector<std::vector<char>> vTaken(vComponents.size());
	for(size_t c = 0; c < vComponents.size(); c++)
		vTaken[c].assign(vComponents[c].size(), 0);
	std::vector<char> vGrouped(vPieces.size(), 0);
	for(size_t p = 0; p < vPieces.size(); p++)
	{
		if(vGrouped[p])
			continue;
		std::vector<size_t> vGroup;
		for(size_t q = p; q < vPieces.size(); q++)
		{
			if(!vGrouped[q] && vPieces[q].m_Y == vPieces[p].m_Y && vPieces[q].m_Left == vPieces[p].m_Left && vPieces[q].m_Right == vPieces[p].m_Right)
			{
				vGrouped[q] = 1;
				vGroup.push_back(q);
			}
		}
		bool Covered = true;
		for(int x = vPieces[p].m_Left; Covered && x <= vPieces[p].m_Right; x++)
			Covered = std::any_of(vGroup.begin(), vGroup.end(), [&](size_t q) {
				const std::vector<SCell> &vCells = vComponents[vPieces[q].m_Component];
				return x >= vCells[vPieces[q].m_Begin].m_X && x <= vCells[vPieces[q].m_End - 1].m_X;
			});
		if(!Covered)
			continue;
		std::vector<SCell> vBridge;
		for(size_t q : vGroup)
		{
			const SPiece &Piece = vPieces[q];
			for(size_t m = Piece.m_Begin; m < Piece.m_End; m++)
			{
				vBridge.push_back(vComponents[Piece.m_Component][m]);
				vTaken[Piece.m_Component][m] = 1;
			}
		}
		AddObject(vBridge, {}, 1, SPoleInfo{});
	}
	std::vector<std::vector<SCell>> vRest;
	for(size_t c = 0; c < vComponents.size(); c++)
	{
		if(vIsPole[c])
			continue;
		std::vector<SCell> vOthers;
		for(size_t m = 0; m < vComponents[c].size(); m++)
			if(!vTaken[c][m])
				vOthers.push_back(vComponents[c][m]);
		if(!vOthers.empty())
			vRest.push_back(std::move(vOthers));
	}

	// the same tiles drawn more than once on other shapes of blocks are variations: each only fits where the blocks
	// and the air of its whole box are the same
	const auto &&BoxOf = [&](const std::vector<SCell> &vCells, std::vector<int> &vTiles, std::vector<char> &vMask) {
		int MinX = 1 << 30, MinY = 1 << 30, MaxX = -(1 << 30), MaxY = -(1 << 30);
		for(const SCell &Cell : vCells)
		{
			MinX = std::min(MinX, Cell.m_X);
			MinY = std::min(MinY, Cell.m_Y);
			MaxX = std::max(MaxX, Cell.m_X);
			MaxY = std::max(MaxY, Cell.m_Y);
		}
		vTiles = {MaxX - MinX, MaxY - MinY};
		for(const SCell &Cell : vCells)
		{
			vTiles.push_back(Cell.m_X - MinX);
			vTiles.push_back(Cell.m_Y - MinY);
			vTiles.push_back(Cell.m_Tile.m_Index);
			vTiles.push_back(Cell.m_Tile.m_Flags);
			vTiles.push_back(Cell.m_Layer);
		}
		vMask.clear();
		for(int y = MinY; y <= MaxY; y++)
			for(int x = MinX; x <= MaxX; x++)
				vMask.push_back(Solid(x, y));
	};
	std::vector<std::vector<int>> vKeys(vRest.size());
	std::vector<std::vector<char>> vMasks(vRest.size());
	for(size_t i = 0; i < vRest.size(); i++)
	{
		std::sort(vRest[i].begin(), vRest[i].end(), [](const SCell &A, const SCell &B) { return A.m_Y != B.m_Y ? A.m_Y < B.m_Y : A.m_X < B.m_X; });
		BoxOf(vRest[i], vKeys[i], vMasks[i]);
	}
	// only when every copy is one (else they are ordinary objects of a surface, drawn more than once)
	std::vector<char> vVariation(vRest.size(), 0);
	for(size_t i = 0; i < vRest.size(); i++)
		vVariation[i] = AddObject(vRest[i], {}, 3, SPoleInfo{});
	for(size_t i = 0; i < vRest.size(); i++)
	{
		bool Variations = false, AllVariations = true;
		for(size_t j = 0; j < vRest.size(); j++)
		{
			if(vKeys[j] != vKeys[i])
				continue;
			Variations = Variations || vMasks[j] != vMasks[i];
			AllVariations = AllVariations && vVariation[j];
		}
		AddObject(vRest[i], {}, Variations && AllVariations ? 2 : 0, SPoleInfo{});
	}

	// a map without objects for the ceiling gets its floor objects upside down for it
	const bool NoCeiling = m_avObjects[KIND_CEILING].empty();
	const size_t NumFloor = m_avObjects[KIND_FLOOR].size();
	for(size_t o = 0; o < NumFloor && NoCeiling; o++)
	{
		const SObject &Floor = m_avObjects[KIND_FLOOR][o];
		if(!Floor.m_vQuads.empty())
			continue;
		if(NoCeiling)
		{
			SObject Ceiling = Floor;
			for(SCell &Cell : Ceiling.m_vCells)
			{
				Cell.m_Y = -Cell.m_Y;
				Cell.m_Tile.m_Flags ^= (Cell.m_Tile.m_Flags & TILEFLAG_ROTATE) ? TILEFLAG_XFLIP : TILEFLAG_YFLIP;
			}
			for(int &Height : Ceiling.m_vProfile)
				Height = -Height;
			std::sort(Ceiling.m_vCells.begin(), Ceiling.m_vCells.end(), [](const SCell &A, const SCell &B) {
				return A.m_Y != B.m_Y ? A.m_Y < B.m_Y : A.m_X != B.m_X ? A.m_X < B.m_X : A.m_Layer < B.m_Layer;
			});
			if(std::none_of(m_avObjects[KIND_CEILING].begin(), m_avObjects[KIND_CEILING].end(), [&](const SObject &Other) { return SameObject(Other, Ceiling); }))
				m_avObjects[KIND_CEILING].push_back(std::move(Ceiling));
		}
	}

	// every object also mirrored, the wall objects go to the other wall
	size_t aScanned[NUM_KINDS];
	for(int k = 0; k < NUM_KINDS; k++)
		aScanned[k] = m_avObjects[k].size();
	for(int k = 0; k < NUM_KINDS; k++)
	{
		const bool Wall = k == KIND_LEFT_WALL || k == KIND_RIGHT_WALL;
		const int Target = k == KIND_LEFT_WALL ? KIND_RIGHT_WALL : k == KIND_RIGHT_WALL ? KIND_LEFT_WALL : k;
		const size_t Count = aScanned[k];
		for(size_t o = 0; o < Count; o++)
		{
			if(m_avObjects[k][o].m_Pole != 0)
				continue; // its ends are found by the blocks, the line is not mirrored
			SObject Mirror = m_avObjects[k][o];
			for(SCell &Cell : Mirror.m_vCells)
			{
				Cell.m_X = Wall ? -Cell.m_X : Mirror.m_Span - 1 - Cell.m_X;
				Cell.m_Tile.m_Flags ^= (Cell.m_Tile.m_Flags & TILEFLAG_ROTATE) ? TILEFLAG_YFLIP : TILEFLAG_XFLIP;
			}
			std::sort(Mirror.m_vCells.begin(), Mirror.m_vCells.end(), [](const SCell &A, const SCell &B) {
				return A.m_Y != B.m_Y ? A.m_Y < B.m_Y : A.m_X != B.m_X ? A.m_X < B.m_X : A.m_Layer < B.m_Layer;
			});
			for(SQuad &Quad : Mirror.m_vQuads)
				for(CPoint &Point : Quad.m_Quad.m_aPoints)
					Point.x = (Wall ? 1 : Mirror.m_Span) * 32 * 1024 - Point.x;
			if(Wall)
				for(int &Height : Mirror.m_vProfile)
					Height = -Height;
			else
				std::reverse(Mirror.m_vProfile.begin(), Mirror.m_vProfile.end());
			Mirror.m_SpotIndex = std::find(Mirror.m_vProfile.begin(), Mirror.m_vProfile.end(), 0) - Mirror.m_vProfile.begin();
			const bool Known = std::any_of(m_avObjects[Target].begin(), m_avObjects[Target].end(), [&](const SObject &Other) { return SameObject(Other, Mirror); });
			if(!Known)
				m_avObjects[Target].push_back(std::move(Mirror));
		}
	}

	// the largest are shown first
	for(auto &vObjects : m_avObjects)
		std::stable_sort(vObjects.begin(), vObjects.end(), [](const SObject &A, const SObject &B) { return A.m_vCells.size() > B.m_vCells.size(); });

	for(int k = 0; k < NUM_KINDS; k++)
	{
		if(m_aChoice[k] >= (int)m_avObjects[k].size())
			m_aChoice[k] = CHOICE_ALL;
		if(m_aChoice[k] == CHOICE_SEVERAL)
		{
			std::vector<int> &vPicked = m_avPicked[k];
			vPicked.erase(std::remove_if(vPicked.begin(), vPicked.end(), [&](int Object) { return Object < 0 || Object >= (int)m_avObjects[k].size(); }), vPicked.end());
			if(vPicked.size() < 2)
				m_aChoice[k] = vPicked.empty() ? CHOICE_ALL : vPicked[0];
		}
	}

	m_Scanned = true;
	m_aStatus[0] = '\0';
	return true;
}

void CDoodadTool::RenderObject(const SObject &Object, CUIRect Rect, float MaxSize) const
{
	int MinX = 1 << 30, MaxX = -(1 << 30), MinY = 1 << 30, MaxY = -(1 << 30);
	for(const SCell &Cell : Object.m_vCells)
	{
		MinX = std::min(MinX, Cell.m_X);
		MaxX = std::max(MaxX, Cell.m_X);
		MinY = std::min(MinY, Cell.m_Y);
		MaxY = std::max(MaxY, Cell.m_Y);
	}
	const float Size = std::min({Rect.w / (MaxX - MinX + 1), Rect.h / (MaxY - MinY + 1), MaxSize});
	const float StartX = Rect.x + (Rect.w - Size * (MaxX - MinX + 1)) / 2.0f;
	const float StartY = Rect.y + (Rect.h - Size * (MaxY - MinY + 1)) / 2.0f;

	// one batch per run of the same layer, objects from big maps have thousands of quads and tiles
	IGraphics *pGraphics = m_pEditor->Graphics();
	int BatchLayer = -1;
	const auto &&Batch = [&](int Layer) {
		if(Layer == BatchLayer)
			return;
		if(BatchLayer >= 0)
			pGraphics->QuadsEnd();
		BatchLayer = Layer;
		pGraphics->TextureSet(m_vLayers[Layer].m_Texture);
		pGraphics->QuadsBegin();
	};
	for(const SQuad &Quad : Object.m_vQuads)
	{
		Batch(Quad.m_Layer);
		const CColor &Color = Quad.m_Quad.m_aColors[0];
		pGraphics->SetColor(Color.r / 255.0f, Color.g / 255.0f, Color.b / 255.0f, Color.a / 255.0f);
		const CPoint *pTex = Quad.m_Quad.m_aTexcoords;
		pGraphics->QuadsSetSubsetFree(pTex[0].x / 1024.0f, pTex[0].y / 1024.0f, pTex[1].x / 1024.0f, pTex[1].y / 1024.0f, pTex[2].x / 1024.0f, pTex[2].y / 1024.0f, pTex[3].x / 1024.0f, pTex[3].y / 1024.0f);
		const auto &&ScreenX = [&](int p) { return StartX + (Quad.m_Quad.m_aPoints[p].x / (32.0f * 1024.0f) - MinX) * Size; };
		const auto &&ScreenY = [&](int p) { return StartY + (Quad.m_Quad.m_aPoints[p].y / (32.0f * 1024.0f) - MinY) * Size; };
		const IGraphics::CFreeformItem Item(ScreenX(0), ScreenY(0), ScreenX(1), ScreenY(1), ScreenX(2), ScreenY(2), ScreenX(3), ScreenY(3));
		pGraphics->QuadsDrawFreeform(&Item, 1);
	}
	if(BatchLayer >= 0) // the tiles start their own batches
	{
		pGraphics->QuadsEnd();
		BatchLayer = -1;
	}
	for(const SCell &Cell : Object.m_vCells)
	{
		if(Cell.m_Tile.m_Index == 0)
			continue;
		const SLayer &Layer = m_vLayers[Cell.m_Layer];
		Batch(Cell.m_Layer);
		pGraphics->SetColor(Layer.m_Color.r / 255.0f, Layer.m_Color.g / 255.0f, Layer.m_Color.b / 255.0f, Layer.m_Color.a / 255.0f);
		const float Inset = 0.25f / 1024.0f;
		float U0 = (Cell.m_Tile.m_Index % 16) / 16.0f + Inset;
		float V0 = (Cell.m_Tile.m_Index / 16) / 16.0f + Inset;
		float U1 = U0 + 1.0f / 16.0f - 2.0f * Inset;
		float V1 = V0 + 1.0f / 16.0f - 2.0f * Inset;
		if(Cell.m_Tile.m_Flags & TILEFLAG_XFLIP)
			std::swap(U0, U1);
		if(Cell.m_Tile.m_Flags & TILEFLAG_YFLIP)
			std::swap(V0, V1);
		pGraphics->QuadsSetSubset(U0, V0, U1, V1);
		const IGraphics::CQuadItem Item(StartX + (Cell.m_X - MinX) * Size, StartY + (Cell.m_Y - MinY) * Size, Size, Size);
		pGraphics->QuadsDrawTL(&Item, 1);
	}
	if(BatchLayer >= 0)
		pGraphics->QuadsEnd();
	pGraphics->TextureClear();
}

static std::shared_ptr<CLayerGroup> FindDoodadGroup(CEditorMap *pMap, const CDoodadTool::SSource &Source)
{
	for(const auto &pGroup : pMap->m_vpGroups)
	{
		if(str_comp(pGroup->m_aName, Source.m_aGroupName) == 0)
			return pGroup;
		if(str_comp(Source.m_aPath, s_aDoodadSources[0].m_pPath) == 0 && str_comp(pGroup->m_aName, DOODAD_OLD_GROUP_NAME) == 0)
		{
			str_copy(pGroup->m_aName, Source.m_aGroupName);
			return pGroup;
		}
	}
	return nullptr;
}

// a copy made by the BG tool, named BG<source group> <its name>
static bool IsBackgroundGroup(const CLayerGroup &Group)
{
	return Group.m_aName[0] == 'B' && Group.m_aName[1] == 'G' && Group.m_aName[2] >= '0' && Group.m_aName[2] <= '9';
}

static bool IsDoodadGroup(const CLayerGroup &Group, const std::vector<CDoodadTool::SSource> &vSources)
{
	if(IsBackgroundGroup(Group))
		return true;
	if(str_comp(Group.m_aName, DOODAD_OLD_GROUP_NAME) == 0)
		return true;
	for(const CDoodadTool::SSource &Source : vSources)
		if(str_comp(Group.m_aName, Source.m_aGroupName) == 0)
			return true;
	return false;
}

// tile changes have their own undo action, this one is for the quads of one layer
class CEditorActionDoodadQuads : public IEditorAction
{
public:
	CEditorActionDoodadQuads(CEditorMap *pMap, std::shared_ptr<CLayerQuads> pLayer, std::vector<CQuad> vBefore) :
		IEditorAction(pMap), m_pLayer(std::move(pLayer)), m_vBefore(std::move(vBefore)), m_vAfter(m_pLayer->m_vQuads)
	{
		str_copy(m_aDisplayText, "Doodad quads");
	}
	void Undo() override { Apply(m_vBefore); }
	void Redo() override { Apply(m_vAfter); }

private:
	void Apply(const std::vector<CQuad> &vQuads)
	{
		Map()->m_vSelectedQuads.clear();
		m_pLayer->m_vQuads = vQuads;
		Map()->OnModify();
	}
	std::shared_ptr<CLayerQuads> m_pLayer;
	std::vector<CQuad> m_vBefore;
	std::vector<CQuad> m_vAfter;
};

using CQuadsSnapshot = std::map<const CLayer *, std::vector<CQuad>>;

static CQuadsSnapshot SnapshotQuads(const std::shared_ptr<CLayerGroup> &pGroup)
{
	CQuadsSnapshot Snapshot;
	if(pGroup)
		for(const auto &pLayer : pGroup->m_vpLayers)
			if(pLayer->m_Type == LAYERTYPE_QUADS)
				Snapshot[pLayer.get()] = std::static_pointer_cast<CLayerQuads>(pLayer)->m_vQuads;
	return Snapshot;
}

static void AddQuadActions(CEditorMap *pMap, const std::shared_ptr<CLayerGroup> &pGroup, const CQuadsSnapshot &Before, std::vector<std::shared_ptr<IEditorAction>> &vpActions)
{
	if(!pGroup)
		return;
	for(const auto &pLayer : pGroup->m_vpLayers)
	{
		if(pLayer->m_Type != LAYERTYPE_QUADS)
			continue;
		const auto It = Before.find(pLayer.get());
		std::vector<CQuad> vBefore = It == Before.end() ? std::vector<CQuad>() : It->second;
		const std::shared_ptr<CLayerQuads> pQuads = std::static_pointer_cast<CLayerQuads>(pLayer);
		if(!vBefore.empty() || !pQuads->m_vQuads.empty())
			vpActions.push_back(std::make_shared<CEditorActionDoodadQuads>(pMap, pQuads, std::move(vBefore)));
	}
}

static int GroupIndexOf(CEditorMap *pMap, const std::shared_ptr<CLayerGroup> &pGroup)
{
	return (int)(std::find(pMap->m_vpGroups.begin(), pMap->m_vpGroups.end(), pGroup) - pMap->m_vpGroups.begin());
}

static bool ClearGroup(const std::shared_ptr<CLayerGroup> &pGroup, const std::vector<CDoodadTool::SArea> &vAreas)
{
	if(!pGroup)
		return false;
	bool Changed = false;
	for(const auto &pLayer : pGroup->m_vpLayers)
	{
		if(pLayer->m_Type == LAYERTYPE_QUADS)
		{
			std::vector<CQuad> &vQuads = std::static_pointer_cast<CLayerQuads>(pLayer)->m_vQuads;
			const size_t Size = vQuads.size();
			vQuads.erase(std::remove_if(vQuads.begin(), vQuads.end(), [&](const CQuad &Quad) {
				const int x = (int)std::floor(Quad.m_aPoints[4].x / (32.0f * 1024.0f));
				const int y = (int)std::floor(Quad.m_aPoints[4].y / (32.0f * 1024.0f));
				for(const CDoodadTool::SArea &Area : vAreas)
					if(x >= Area.m_X0 && x <= Area.m_X1 && y >= Area.m_Y0 && y <= Area.m_Y1)
						return true;
				return false;
			}),
				vQuads.end());
			Changed = Changed || vQuads.size() != Size;
			continue;
		}
		if(pLayer->m_Type != LAYERTYPE_TILES)
			continue;
		const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
		for(const CDoodadTool::SArea &Area : vAreas)
		{
			for(int y = std::max(Area.m_Y0, 0); y <= std::min(Area.m_Y1, pTiles->m_Height - 1); y++)
			{
				for(int x = std::max(Area.m_X0, 0); x <= std::min(Area.m_X1, pTiles->m_Width - 1); x++)
				{
					if(pTiles->GetTile(x, y).m_Index != 0)
					{
						pTiles->SetTile(x, y, CTile{});
						Changed = true;
					}
				}
			}
		}
	}
	return Changed;
}

// an image the tool added or removed, the layers follow its index in both directions
class CEditorActionDoodadImage : public IEditorAction
{
public:
	CEditorActionDoodadImage(CEditorMap *pMap, int Index, bool Added) :
		IEditorAction(pMap), m_Index(Index), m_Added(Added), m_pImage(pMap->m_vpImages[Index])
	{
		str_copy(m_aDisplayText, "Doodad image");
	}
	void Undo() override { Apply(!m_Added); }
	void Redo() override { Apply(m_Added); }

private:
	void Apply(bool Insert)
	{
		const int Index = m_Index;
		if(Insert)
		{
			Map()->m_vpImages.insert(Map()->m_vpImages.begin() + Index, m_pImage);
			Map()->ModifyImageIndex([Index](int *pIndex) {
				if(*pIndex >= Index)
					*pIndex = *pIndex + 1;
			});
		}
		else
		{
			Map()->m_vpImages.erase(Map()->m_vpImages.begin() + Index);
			Map()->ModifyImageIndex([Index](int *pIndex) {
				if(*pIndex == Index)
					*pIndex = -1;
				else if(*pIndex > Index)
					*pIndex = *pIndex - 1;
			});
		}
		Map()->m_SelectedImage = std::clamp(Map()->m_SelectedImage, 0, std::max(0, (int)Map()->m_vpImages.size() - 1));
		Map()->OnModify();
	}
	int m_Index;
	bool m_Added;
	std::shared_ptr<CEditorImage> m_pImage;
};

// images that no layer uses any more go
static void RemoveUnusedImages(CEditorMap *pMap, std::vector<int> vImages, std::vector<std::shared_ptr<IEditorAction>> &vpActions)
{
	std::sort(vImages.begin(), vImages.end(), std::greater<int>());
	vImages.erase(std::unique(vImages.begin(), vImages.end()), vImages.end());
	for(const int Image : vImages)
	{
		if(Image >= (int)pMap->m_vpImages.size())
			continue;
		const bool Used = std::any_of(pMap->m_vpGroups.cbegin(), pMap->m_vpGroups.cend(), [Image](const auto &pOther) {
			return std::any_of(pOther->m_vpLayers.cbegin(), pOther->m_vpLayers.cend(), [Image](const auto &pLayer) { return pLayer->IsImageUsed(Image); });
		});
		if(Used)
			continue;
		const std::shared_ptr<CEditorActionDoodadImage> pAction = std::make_shared<CEditorActionDoodadImage>(pMap, Image, false);
		pAction->Redo();
		vpActions.push_back(pAction);
	}
}

// layers of the doodad group that hold nothing go, and so do images only they were using
static void RemoveEmptyLayers(CEditorMap *pMap, const std::shared_ptr<CLayerGroup> &pGroup, std::vector<std::shared_ptr<IEditorAction>> &vpActions)
{
	if(!pGroup)
		return;
	const int GroupIndex = GroupIndexOf(pMap, pGroup);
	std::vector<int> vImages;
	bool Deleted = false;
	for(int i = (int)pGroup->m_vpLayers.size() - 1; i >= 0; i--)
	{
		const std::shared_ptr<CLayer> pLayer = pGroup->m_vpLayers[i];
		bool Empty = false;
		int Image = -1;
		if(pLayer->m_Type == LAYERTYPE_QUADS)
		{
			const std::shared_ptr<CLayerQuads> pQuads = std::static_pointer_cast<CLayerQuads>(pLayer);
			Empty = pQuads->m_vQuads.empty();
			Image = pQuads->m_Image;
		}
		else if(pLayer->m_Type == LAYERTYPE_TILES)
		{
			const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
			Empty = true;
			for(int y = 0; Empty && y < pTiles->m_Height; y++)
				for(int x = 0; Empty && x < pTiles->m_Width; x++)
					Empty = pTiles->GetTile(x, y).m_Index == 0;
			Image = pTiles->m_Image;
		}
		if(!Empty)
			continue;
		vpActions.push_back(std::make_shared<CEditorActionDeleteLayer>(pMap, GroupIndex, i));
		pGroup->DeleteLayer(i);
		Deleted = true;
		if(Image >= 0)
			vImages.push_back(Image);
	}
	if(Deleted && pMap->m_SelectedGroup == GroupIndex)
		pMap->SelectLayer(0, GroupIndex);
	RemoveUnusedImages(pMap, std::move(vImages), vpActions);
}

static void DeleteBackgroundGroup(CEditorMap *pMap, int Index, std::vector<int> &vImages, std::vector<std::shared_ptr<IEditorAction>> &vpActions)
{
	for(const auto &pLayer : pMap->m_vpGroups[Index]->m_vpLayers)
	{
		if(pLayer->m_Type == LAYERTYPE_QUADS)
			vImages.push_back(std::static_pointer_cast<CLayerQuads>(pLayer)->m_Image);
		else if(pLayer->m_Type == LAYERTYPE_TILES)
			vImages.push_back(std::static_pointer_cast<CLayerTiles>(pLayer)->m_Image);
	}
	vpActions.push_back(std::make_shared<CEditorActionGroup>(pMap, Index, true));
	pMap->DeleteGroup(Index);
}

// groups were moved or removed, the selection stays on the same group when it still exists
static void RestoreSelectedGroup(CEditorMap *pMap, const std::shared_ptr<CLayerGroup> &pSelected)
{
	const auto It = std::find(pMap->m_vpGroups.begin(), pMap->m_vpGroups.end(), pSelected);
	if(It != pMap->m_vpGroups.end())
		pMap->m_SelectedGroup = (int)(It - pMap->m_vpGroups.begin());
	else
		pMap->SelectLayer(0, GroupIndexOf(pMap, pMap->m_pGameGroup));
}

void CDoodadTool::RemovePlaced()
{
	if(m_vAreas.empty())
	{
		str_copy(m_aStatus, "Select an area first");
		return;
	}
	m_vPlacements.clear();
	CEditorMap *pMap = m_pEditor->Map();
	const std::shared_ptr<CLayerGroup> pGroup = FindDoodadGroup(pMap, m_vSources[m_Source]);
	const CQuadsSnapshot QuadsBefore = SnapshotQuads(pGroup);
	pMap->m_vSelectedQuads.clear();
	if(ClearGroup(pGroup, m_vAreas))
	{
		std::vector<std::shared_ptr<IEditorAction>> vpActions;
		vpActions.push_back(std::make_shared<CEditorBrushDrawAction>(pMap, GroupIndexOf(pMap, pGroup)));
		AddQuadActions(pMap, pGroup, QuadsBefore, vpActions);
		RemoveEmptyLayers(pMap, pGroup, vpActions);
		pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Remove doodads", true));
		pMap->OnModify();
		str_copy(m_aStatus, "Removed the doodads in the areas");
	}
	else
	{
		str_copy(m_aStatus, "No doodads in the areas");
	}
}

// the images have to be in this map too
int CDoodadTool::FindOrAddImage(const SLayer &Layer)
{
	CEditorMap *pMap = m_pEditor->Map();
	for(size_t i = 0; i < pMap->m_vpImages.size(); i++)
		if(str_comp(pMap->m_vpImages[i]->m_aName, Layer.m_aImage) == 0)
			return (int)i;
	CDataFileReader Reader;
	if(!Reader.Open(m_pEditor->Storage(), m_vSources[m_Source].m_aPath, IStorage::TYPE_ALL))
		return -1;
	std::shared_ptr<CEditorImage> pImage = std::make_shared<CEditorImage>(pMap);
	int External = 0;
	if(!LoadSourceImage(m_pEditor->Graphics(), Reader, Layer.m_SourceImage, *pImage, &External))
		return -1;
	pImage->m_External = External;
	str_copy(pImage->m_aName, Layer.m_aImage);
	DilateImage(*pImage);
	int TextureLoadFlag = m_pEditor->Graphics()->TextureLoadFlags();
	if(pImage->m_Width % 16 != 0 || pImage->m_Height % 16 != 0)
		TextureLoadFlag = 0;
	pImage->m_Texture = m_pEditor->Graphics()->LoadTextureRaw(*pImage, TextureLoadFlag, pImage->m_aName);
	pImage->m_Automapper.Load(pImage->m_aName);
	pMap->m_vpImages.push_back(pImage);
	return (int)pMap->m_vpImages.size() - 1;
}

// quads move with the envelopes of the source map, they have to be in this map too
int CDoodadTool::FindOrAddEnvelope(int SourceEnvelope)
{
	if(SourceEnvelope < 0)
		return -1;
	CDataFileReader Reader;
	if(!Reader.Open(m_pEditor->Storage(), m_vSources[m_Source].m_aPath, IStorage::TYPE_ALL))
		return -1;
	int EnvelopeStart, NumEnvelopes, PointsStart, NumPointItems;
	Reader.GetType(MAPITEMTYPE_ENVELOPE, &EnvelopeStart, &NumEnvelopes);
	Reader.GetType(MAPITEMTYPE_ENVPOINTS, &PointsStart, &NumPointItems);
	if(SourceEnvelope >= NumEnvelopes || NumPointItems <= 0)
		return -1;

	// the size of a stored point depends on the version of the map
	int NumPoints = 0;
	for(int i = 0; i < NumEnvelopes; i++)
		NumPoints += static_cast<const CMapItemEnvelope *>(Reader.GetItem(EnvelopeStart + i))->m_NumPoints;
	if(NumPoints <= 0)
		return -1;
	const int Stride = Reader.GetItemSize(PointsStart) / NumPoints;
	const char *pPoints = static_cast<const char *>(Reader.GetItem(PointsStart));

	const CMapItemEnvelope *pItem = static_cast<const CMapItemEnvelope *>(Reader.GetItem(EnvelopeStart + SourceEnvelope));
	int Channels = pItem->m_Channels;
	if(Channels <= 0 || Channels == 2 || Channels > CEnvPoint::MAX_CHANNELS)
		Channels = CEnvPoint::MAX_CHANNELS;
	std::shared_ptr<CEnvelope> pEnvelope = std::make_shared<CEnvelope>(Channels);
	pEnvelope->m_vPoints.resize(pItem->m_NumPoints);
	for(int i = 0; i < pItem->m_NumPoints; i++)
		mem_copy(static_cast<CEnvPoint *>(&pEnvelope->m_vPoints[i]), pPoints + (size_t)(pItem->m_StartPoint + i) * Stride, std::min((int)sizeof(CEnvPoint), Stride));
	if(pItem->m_aName[0] != -1)
		IntsToStr(pItem->m_aName, std::size(pItem->m_aName), pEnvelope->m_aName, std::size(pEnvelope->m_aName));
	if(pItem->m_Version >= 2)
		pEnvelope->m_Synchronized = pItem->m_Synchronized;

	CEditorMap *pMap = m_pEditor->Map();
	for(size_t e = 0; e < pMap->m_vpEnvelopes.size(); e++)
	{
		const CEnvelope &Other = *pMap->m_vpEnvelopes[e];
		bool Same = Other.GetChannels() == pEnvelope->GetChannels() && Other.m_vPoints.size() == pEnvelope->m_vPoints.size() && str_comp(Other.m_aName, pEnvelope->m_aName) == 0;
		for(size_t p = 0; Same && p < Other.m_vPoints.size(); p++)
			Same = mem_comp(static_cast<const CEnvPoint *>(&Other.m_vPoints[p]), static_cast<const CEnvPoint *>(&pEnvelope->m_vPoints[p]), sizeof(CEnvPoint)) == 0;
		if(Same)
			return (int)e;
	}
	pMap->m_vpEnvelopes.push_back(pEnvelope);
	return (int)pMap->m_vpEnvelopes.size() - 1;
}

void CDoodadTool::Place()
{
	if(!m_Scanned && !Scan())
		return;
	if(m_vAreas.empty())
	{
		str_copy(m_aStatus, "Select an area first");
		return;
	}
	CEditorMap *pMap = m_pEditor->Map();
	const std::shared_ptr<CLayerGame> pGame = pMap->m_pGameLayer;
	if(!pGame || !pMap->m_pGameGroup)
		return;
	const int MapW = pGame->m_Width;
	const int MapH = pGame->m_Height;

	// solid are the game blocks and the main tile layer, the game layer can be only an outline
	std::shared_ptr<CLayerTiles> pMain;
	int MainCells = 0;
	for(const auto &pGroup : pMap->m_vpGroups)
	{
		if(pGroup->m_ParallaxX != 100 || pGroup->m_ParallaxY != 100 || IsDoodadGroup(*pGroup, m_vSources))
			continue;
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			if(pLayer->m_Type != LAYERTYPE_TILES || (pLayer->m_Flags & LAYERFLAG_DETAIL))
				continue;
			const std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
			if(pTiles->m_Image < 0 || pTiles->m_Image >= (int)pMap->m_vpImages.size())
				continue;
			// a freeze layer (like Design's Freeze, which also covers the hook blocks) is not the blocks
			if(str_find_nocase(pMap->m_vpImages[pTiles->m_Image]->m_aName, "freeze") || str_find_nocase(pTiles->m_aName, "freeze"))
				continue;
			int Cells = 0;
			for(int i = 0; i < pTiles->m_Width * pTiles->m_Height; i++)
				Cells += pTiles->m_pTiles[i].m_Index != 0 ? 1 : 0;
			if(Cells > MainCells)
			{
				MainCells = Cells;
				pMain = pTiles;
			}
		}
	}
	const auto &&GameSolid = [&](int x, int y) {
		if(x < 0 || x >= MapW || y < 0 || y >= MapH)
			return false;
		const int Index = pGame->GetTile(x, y).m_Index;
		return Index == TILE_SOLID || Index == TILE_NOHOOK;
	};
	// the freeze is ignored: it is air for the doodads, also where a tile layer draws it
	const auto &&Freeze = [&](int x, int y) {
		if(x < 0 || x >= MapW || y < 0 || y >= MapH)
			return false;
		const auto &&IsFreeze = [](int Tile) { return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE; };
		if(IsFreeze(pGame->GetTile(x, y).m_Index))
			return true;
		const auto &pFront = pMap->m_pFrontLayer;
		return pFront && x < pFront->m_Width && y < pFront->m_Height && IsFreeze(pFront->GetTile(x, y).m_Index);
	};
	const auto &&Solid = [&](int x, int y) {
		if(GameSolid(x, y))
			return true;
		return !Freeze(x, y) && pMain &&x >= 0 && x < pMain->m_Width && y >= 0 && y < pMain->m_Height && pMain->GetTile(x, y).m_Index != 0;
	};
	const auto &&InsideAreas = [&](int x, int y) {
		for(const SArea &Area : m_vAreas)
			if(x >= Area.m_X0 && x <= Area.m_X1 && y >= Area.m_Y0 && y <= Area.m_Y1)
				return true;
		return false;
	};

	// every surface of the blocks in the areas, with the direction of the air next to it
	struct SSpot
	{
		int m_X, m_Y, m_Kind;
	};
	std::vector<SSpot> vSpots;
	for(int y = 0; y < MapH; y++)
	{
		for(int x = 0; x < MapW; x++)
		{
			if(!GameSolid(x, y) || !InsideAreas(x, y))
				continue;
			for(int k = 0; k < KIND_MIDDLE; k++)
			{
				const int AirX = x + s_aAirDirection[k].x;
				const int AirY = y + s_aAirDirection[k].y;
				if(m_aChoice[k] != CHOICE_NONE && !m_avObjects[k].empty() && AirX >= 0 && AirX < MapW && AirY >= 0 && AirY < MapH && !Solid(AirX, AirY))
					vSpots.push_back({x, y, k});
			}
		}
	}

	// the middle objects in the air far from every block
	const auto &&FarFromBlocks = [&](int x, int y) {
		for(int Dy = -MIDDLE_GAP; Dy <= MIDDLE_GAP; Dy++)
			for(int Dx = -MIDDLE_GAP; Dx <= MIDDLE_GAP; Dx++)
				if(Solid(x + Dx, y + Dy))
					return false;
		return true;
	};
	// poles and exact objects (like bridges) go near blocks too, the others are checked to be far from them
	const bool NearBlocks = std::any_of(m_avObjects[KIND_MIDDLE].begin(), m_avObjects[KIND_MIDDLE].end(), [](const SObject &Object) { return Object.m_Pole != 0 || Object.m_Exact; });
	if(m_aChoice[KIND_MIDDLE] != CHOICE_NONE && !m_avObjects[KIND_MIDDLE].empty())
		for(int y = 0; y < MapH; y++)
			for(int x = 0; x < MapW; x++)
				if(InsideAreas(x, y) && (NearBlocks ? !Solid(x, y) : FarFromBlocks(x, y)))
					vSpots.push_back({x, y, KIND_MIDDLE});

	// placing again replaces what the tool placed in the areas before
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	const CQuadsSnapshot QuadsBefore = SnapshotQuads(FindDoodadGroup(pMap, m_vSources[m_Source]));
	pMap->m_vSelectedQuads.clear();
	const bool Cleared = ClearGroup(FindDoodadGroup(pMap, m_vSources[m_Source]), m_vAreas);

	struct SPlaced
	{
		int m_X, m_Y, m_Layer;
		CTile m_Tile;
		int m_Kind;
	};
	std::vector<SPlaced> vPlaced;
	std::vector<SQuad> vPlacedQuads;
	std::unordered_set<int64_t> Used;
	int aPlacedKinds[NUM_KINDS] = {0};
	int NumPlaced = 0;
	int Failures = 0;
	m_vPlacements.clear();
	const int Wanted = vSpots.empty() ? 0 : m_Amount;
	const int MaxAttempts = std::max(Wanted * 1000, 20000);
	const auto &&Random = [](size_t Size) { return ((size_t)rand() * ((size_t)RAND_MAX + 1) + rand()) % Size; };

	// the spots of each surface apart: a surface with few spots (the floors next to the many middle spots
	// of a whole map) is chosen as often as the others, else its objects are almost never tried
	std::vector<int> avSpotsOf[NUM_KINDS];
	for(int i = 0; i < (int)vSpots.size(); i++)
		avSpotsOf[vSpots[i].m_Kind].push_back(i);
	std::vector<int> vKinds;
	for(int k = 0; k < NUM_KINDS; k++)
		if(!avSpotsOf[k].empty())
			vKinds.push_back(k);
	// the objects that may go on each surface
	std::vector<int> avAllowed[NUM_KINDS];
	for(int k = 0; k < NUM_KINDS; k++)
	{
		if(m_aChoice[k] >= 0 && m_aChoice[k] < (int)m_avObjects[k].size())
			avAllowed[k].push_back(m_aChoice[k]);
		else if(m_aChoice[k] == CHOICE_SEVERAL)
			for(const int Object : m_avPicked[k])
				if(Object >= 0 && Object < (int)m_avObjects[k].size())
					avAllowed[k].push_back(Object);
		if(m_aChoice[k] == CHOICE_ALL)
			for(int i = 0; i < (int)m_avObjects[k].size(); i++)
				avAllowed[k].push_back(i);
	}

	std::vector<int> vTry;
	for(int Attempt = 0; !vKinds.empty() && Attempt < MaxAttempts && NumPlaced < Wanted; Attempt++)
	{
		const int Kind = vKinds[Random(vKinds.size())];
		const SSpot &Spot = vSpots[avSpotsOf[Kind][Random(avSpotsOf[Kind].size())]];
		const std::vector<SObject> &vObjects = m_avObjects[Spot.m_Kind];
		if(avAllowed[Spot.m_Kind].empty())
			continue;
		// a few of the allowed objects in a random order, the first that fits this spot is placed
		vTry = avAllowed[Spot.m_Kind];
		const size_t NumTry = std::min<size_t>(vTry.size(), 6);
		for(size_t i = 0; i < NumTry; i++)
			std::swap(vTry[i], vTry[i + Random(vTry.size() - i)]);
		for(size_t t = 0; t < NumTry; t++)
		{
		const int ObjectIndex = vTry[t];
		const SObject &Object = vObjects[ObjectIndex];
		const ivec2 Air = s_aAirDirection[Spot.m_Kind];
		const bool Wall = Spot.m_Kind == KIND_LEFT_WALL || Spot.m_Kind == KIND_RIGHT_WALL;

		// the surface has to have the same shape as in the source map along the whole object
		int OriginX = Spot.m_X - (Wall ? 0 : Object.m_SpotIndex);
		int OriginY = Spot.m_Y - (Wall ? Object.m_SpotIndex : 0);
		const bool Middle = Spot.m_Kind == KIND_MIDDLE;
		const bool Special = Object.m_Pole != 0 || Object.m_Exact;
		if(Middle && !Special && !FarFromBlocks(Spot.m_X, Spot.m_Y))
			continue;
		if(Middle && Object.m_Exact)
		{
			// its first air cell is on the spot
			const auto It = std::find_if(Object.m_vCells.begin(), Object.m_vCells.end(), [](const SCell &Cell) { return !Cell.m_Solid; });
			if(It != Object.m_vCells.end())
			{
				OriginX -= It->m_X;
				OriginY -= It->m_Y;
			}
		}
		bool Fits = true;
		for(int i = 0; Fits && !Middle && i < Object.m_Span; i++)
		{
			const int x = OriginX + (Wall ? Object.m_vProfile[i] : i);
			const int y = OriginY + (Wall ? i : Object.m_vProfile[i]);
			Fits = Solid(x, y) && !Solid(x + Air.x, y + Air.y);
		}

		// where each cell goes; the ends of a pole go into the blocks at both sides of the air, its middle is repeated
		struct SPut
		{
			int m_X, m_Y;
			const SCell *m_pCell;
			bool m_CheckSolid;
		};
		std::vector<SPut> vPut;
		if(Object.m_Pole != 0)
		{
			const bool Vertical = Object.m_Pole == 1;
			const int SpotAlong = Vertical ? Spot.m_Y : Spot.m_X;
			const int SpotCross = Vertical ? Spot.m_X : Spot.m_Y;
			const int Size = Vertical ? MapH : MapW;
			const auto &&SolidAt = [&](int Along) { return Vertical ? Solid(SpotCross, Along) : Solid(Along, SpotCross); };
			int First = SpotAlong, Last = SpotAlong;
			while(First >= 0 && !SolidAt(First))
				First--;
			while(Last < Size && !SolidAt(Last))
				Last++;
			int Length = 0;
			for(const SCell &Cell : Object.m_vCells)
				Length = std::max(Length, (Vertical ? Cell.m_Y : Cell.m_X) + 1);
			Fits = Fits && First >= 0 && Last < Size && Last - First + 1 >= Object.m_PoleStart + Object.m_PoleEnd + 1;
			const int CrossOrigin = SpotCross - Object.m_PoleCross;
			for(const SCell &Cell : Object.m_vCells)
			{
				if(!Fits)
					break;
				const int Along = Vertical ? Cell.m_Y : Cell.m_X;
				const int Across = CrossOrigin + (Vertical ? Cell.m_X : Cell.m_Y);
				const auto &&Put = [&](int PlacedAlong, bool Check) {
					vPut.push_back({Vertical ? Across : PlacedAlong, Vertical ? PlacedAlong : Across, &Cell, Check});
				};
				if(Along < Object.m_PoleStart)
					Put(First + Along, true);
				else if(Along >= Length - Object.m_PoleEnd)
					Put(Last - (Length - 1 - Along), true);
				else if(Along == Object.m_PoleStart)
					for(int a = First + Object.m_PoleStart; a <= Last - Object.m_PoleEnd; a++)
						Put(a, false); // in the air between the ends
			}
		}
		else
		{
			for(const SCell &Cell : Object.m_vCells)
				vPut.push_back({OriginX + Cell.m_X, OriginY + Cell.m_Y, &Cell, true});
		}
		for(size_t c = 0; Fits && c < vPut.size(); c++)
		{
			const SCell &Cell = *vPut[c].m_pCell;
			const int x = vPut[c].m_X;
			const int y = vPut[c].m_Y;
			if(x < 0 || x >= MapW || y < 0 || y >= MapH || !InsideAreas(x, y))
				Fits = false; // only inside the selected areas and never cut
			else if(vPut[c].m_CheckSolid && Solid(x, y) != Cell.m_Solid)
				Fits = false; // in blocks and in air exactly as in the source map
			else if(Middle && !Special && !FarFromBlocks(x, y))
				Fits = false;
			else if(Used.count((int64_t)y * MapW + x) || Used.count((int64_t)y * MapW + x + 1) || Used.count((int64_t)y * MapW + x - 1) || Used.count((int64_t)(y + 1) * MapW + x) || Used.count((int64_t)(y - 1) * MapW + x))
				Fits = false; // objects keep a gap, so they do not look connected
		}
		if(!Fits)
			continue;
		Failures = -1;

		SPlacement Placement;
		Placement.m_Kind = Spot.m_Kind;
		Placement.m_Object = ObjectIndex;
		for(const SPut &Put : vPut)
		{
			if(Put.m_pCell->m_Tile.m_Index != 0)
				vPlaced.push_back({Put.m_X, Put.m_Y, Put.m_pCell->m_Layer, Put.m_pCell->m_Tile, Spot.m_Kind});
			Used.insert((int64_t)Put.m_Y * MapW + Put.m_X);
			Placement.m_vCells.emplace_back(Put.m_X, Put.m_Y);
		}
		m_vPlacements.push_back(std::move(Placement));
		for(SQuad Quad : Object.m_vQuads)
		{
			for(CPoint &Point : Quad.m_Quad.m_aPoints)
			{
				Point.x += OriginX * 32 * 1024;
				Point.y += OriginY * 32 * 1024;
			}
			vPlacedQuads.push_back(Quad);
		}
		aPlacedKinds[Spot.m_Kind]++;
		NumPlaced++;
		break;
		}
		if(Failures < 0)
			Failures = 0;
		else if(++Failures > 200000)
			break; // nothing fits anymore
	}

	// the group is behind the game layer and stays for later placing
	std::shared_ptr<CLayerGroup> pGroup = FindDoodadGroup(pMap, m_vSources[m_Source]);
	if(!pGroup && (!vPlaced.empty() || !vPlacedQuads.empty()))
	{
		const int Index = GroupIndexOf(pMap, pMap->m_pGameGroup);
		pGroup = pMap->NewGroup();
		pMap->m_vpGroups.pop_back();
		pMap->m_vpGroups.insert(pMap->m_vpGroups.begin() + Index, pGroup);
		str_copy(pGroup->m_aName, m_vSources[m_Source].m_aGroupName);
		if(pMap->m_SelectedGroup >= Index)
			pMap->m_SelectedGroup++;
		vpActions.push_back(std::make_shared<CEditorActionGroup>(pMap, Index, false));
	}

	// one layer per source layer and kind of surface (named like JDoodsUP: UP ceiling, DOWN floor, LEFT/RIGHT the
	// wall on that side, MID in the air), quads one per source layer; new ones are only made when the group does not
	// have them yet
	std::vector<std::shared_ptr<CLayer>> vpTargets(m_vLayers.size() * (NUM_KINDS + 1));
	const auto &&Target = [&](int LayerIndex, int Kind) {
		std::shared_ptr<CLayer> &pTarget = vpTargets[LayerIndex * (NUM_KINDS + 1) + Kind + 1];
		if(pTarget)
			return pTarget;
		const SLayer &Layer = m_vLayers[LayerIndex];
		const int Type = Layer.m_Quads ? LAYERTYPE_QUADS : LAYERTYPE_TILES;
		char aName[sizeof(Layer.m_aName)];
		str_copy(aName, Layer.m_aName);
		if(Kind >= 0 && !Layer.m_Quads)
		{
			static const char *const s_apKindSuffix[NUM_KINDS] = {"DOWN", "UP", "LEFT", "RIGHT", "MID"};
			char aBase[sizeof(Layer.m_aName)];
			str_copy(aBase, Layer.m_aName);
			int Length = str_length(aBase);
			while(Length > 0 && ((aBase[Length - 1] >= '0' && aBase[Length - 1] <= '9') || aBase[Length - 1] == ' '))
				aBase[--Length] = '\0';
			if(Length == 0)
				str_copy(aBase, "Doods");
			// a layer name has at most 11 characters
			aBase[std::max(0, std::min(str_length(aBase), 11 - str_length(s_apKindSuffix[Kind])))] = '\0';
			str_format(aName, sizeof(aName), "%s%s", aBase, s_apKindSuffix[Kind]);
		}
		for(const auto &pLayer : pGroup->m_vpLayers)
		{
			if(pLayer->m_Type != Type || str_comp(pLayer->m_aName, aName) != 0)
				continue;
			// two source layers with other images give layers of the same name, each keeps its image
			if(Type == LAYERTYPE_TILES)
			{
				const int Image = std::static_pointer_cast<CLayerTiles>(pLayer)->m_Image;
				if(Image < 0 || Image >= (int)pMap->m_vpImages.size() || str_comp(pMap->m_vpImages[Image]->m_aName, Layer.m_aImage) != 0)
					continue;
			}
			pTarget = pLayer;
		}
		if(pTarget)
			return pTarget;
		std::shared_ptr<CLayer> pNew;
		const size_t ImagesBefore = pMap->m_vpImages.size();
		const int Image = FindOrAddImage(Layer);
		if(pMap->m_vpImages.size() > ImagesBefore)
			vpActions.push_back(std::make_shared<CEditorActionDoodadImage>(pMap, Image, true));
		if(Layer.m_Quads)
		{
			std::shared_ptr<CLayerQuads> pQuads = std::make_shared<CLayerQuads>(pMap);
			pQuads->m_Image = Image;
			pNew = pQuads;
		}
		else
		{
			std::shared_ptr<CLayerTiles> pTiles = std::make_shared<CLayerTiles>(pMap, MapW, MapH);
			pTiles->m_Color = Layer.m_Color;
			pTiles->m_Image = Image;
			pNew = pTiles;
		}
		pNew->m_Flags = Layer.m_LayerFlags;
		str_copy(pNew->m_aName, aName);
		pGroup->AddLayer(pNew);
		vpActions.push_back(std::make_shared<CEditorActionAddLayer>(pMap, GroupIndexOf(pMap, pGroup), (int)pGroup->m_vpLayers.size() - 1));
		pTarget = pNew;
		return pNew;
	};

	for(const SPlaced &Placed : vPlaced)
	{
		const std::shared_ptr<CLayerTiles> pTarget = std::static_pointer_cast<CLayerTiles>(Target(Placed.m_Layer, Placed.m_Kind));
		if(Placed.m_X < pTarget->m_Width && Placed.m_Y < pTarget->m_Height)
			pTarget->SetTile(Placed.m_X, Placed.m_Y, Placed.m_Tile);
	}

	std::map<int, int> Envelopes;
	const auto &&TargetEnvelope = [&](int SourceEnvelope) {
		const auto It = Envelopes.find(SourceEnvelope);
		if(It != Envelopes.end())
			return It->second;
		return Envelopes[SourceEnvelope] = FindOrAddEnvelope(SourceEnvelope);
	};
	for(SQuad &Placed : vPlacedQuads)
	{
		Placed.m_Quad.m_PosEnv = TargetEnvelope(Placed.m_Quad.m_PosEnv);
		Placed.m_Quad.m_ColorEnv = TargetEnvelope(Placed.m_Quad.m_ColorEnv);
		std::static_pointer_cast<CLayerQuads>(Target(Placed.m_Layer, -1))->m_vQuads.push_back(Placed.m_Quad);
	}

	if(Cleared || !vPlaced.empty() || !vPlacedQuads.empty())
		vpActions.push_back(std::make_shared<CEditorBrushDrawAction>(pMap, GroupIndexOf(pMap, pGroup)));
	AddQuadActions(pMap, pGroup, QuadsBefore, vpActions);
	RemoveEmptyLayers(pMap, pGroup, vpActions);
	if(!vpActions.empty())
	{
		pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Place doodads", true));
		pMap->OnModify();
	}

	if(vSpots.empty())
		str_copy(m_aStatus, "No matching surface in the areas");
	else
		str_format(m_aStatus, sizeof(m_aStatus), "Placed %d of %d: floor %d, ceiling %d, walls %d %d, middle %d", NumPlaced, Wanted, aPlacedKinds[KIND_FLOOR], aPlacedKinds[KIND_CEILING], aPlacedKinds[KIND_LEFT_WALL], aPlacedKinds[KIND_RIGHT_WALL], aPlacedKinds[KIND_MIDDLE]);
}

// the list works like the one for choosing the image of a layer: -1 is the list of maps, else a surface
void CDoodadTool::RenderBgGroup(int Group, CUIRect Rect)
{
	IGraphics *pGraphics = m_pEditor->Graphics();
	if(Group != m_BgPreviewGroup || m_BgSource != m_BgPreviewSource)
	{
		m_BgPreviewGroup = Group;
		m_BgPreviewSource = m_BgSource;
		for(IGraphics::CTextureHandle &Texture : m_vBgPreviewTextures)
			pGraphics->UnloadTexture(&Texture);
		m_vBgPreviewTextures.clear();
		m_vBgPreview.clear();
		CDataFileReader Reader;
		if(Group < 0 || !Reader.Open(m_pEditor->Storage(), m_vSources[m_BgSource].m_aPath, IStorage::TYPE_ALL))
			return;
		int GroupStart, NumGroups, LayerStart, NumLayers;
		Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &NumGroups);
		Reader.GetType(MAPITEMTYPE_LAYER, &LayerStart, &NumLayers);
		if(Group >= NumGroups)
			return;
		const CMapItemGroup *pSource = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + Group));
		std::map<int, IGraphics::CTextureHandle> Textures;
		const auto &&TextureOf = [&](int Image) {
			if(Image < 0)
				return IGraphics::CTextureHandle();
			const auto It = Textures.find(Image);
			if(It != Textures.end())
				return It->second;
			IGraphics::CTextureHandle Texture;
			CImageInfo Info;
			int External = 0;
			if(LoadSourceImage(pGraphics, Reader, Image, Info, &External))
			{
				Texture = pGraphics->LoadTextureRaw(Info, 0, "background preview");
				Info.Free();
				m_vBgPreviewTextures.push_back(Texture);
			}
			return Textures[Image] = Texture;
		};
		for(int l = 0; l < pSource->m_NumLayers && pSource->m_StartLayer + l < NumLayers; l++)
		{
			const CMapItemLayer *pLayerItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pSource->m_StartLayer + l));
			SBgPreviewLayer Layer;
			if(pLayerItem->m_Type == LAYERTYPE_TILES)
			{
				const CMapItemLayerTilemap *pItem = reinterpret_cast<const CMapItemLayerTilemap *>(pLayerItem);
				if(pItem->m_Flags != 0)
					continue;
				Layer.m_Width = pItem->m_Width;
				Layer.m_Height = pItem->m_Height;
				Layer.m_Color = pItem->m_Color;
				Layer.m_vTiles = ReadLayer(Reader, pItem);
				Layer.m_Texture = TextureOf(pItem->m_Image);
			}
			else if(pLayerItem->m_Type == LAYERTYPE_QUADS)
			{
				const CMapItemLayerQuads *pItem = reinterpret_cast<const CMapItemLayerQuads *>(pLayerItem);
				Layer.m_Quads = true;
				const CQuad *pData = static_cast<const CQuad *>(Reader.GetData(pItem->m_Data));
				if(pData != nullptr)
				{
					Layer.m_vQuads.assign(pData, pData + pItem->m_NumQuads);
					Reader.UnloadData(pItem->m_Data);
				}
				Layer.m_Texture = TextureOf(pItem->m_Image);
			}
			else
				continue;
			m_vBgPreview.push_back(std::move(Layer));
		}
		m_BgPreviewBoundsValid = false;
	}

	// what the group covers, in pixels of the map, found once per loaded group: big maps have millions of quads
	if(!m_BgPreviewBoundsValid)
	{
	m_BgPreviewBoundsValid = true;
	float &X0 = m_aBgPreviewBounds[0], &Y0 = m_aBgPreviewBounds[1], &X1 = m_aBgPreviewBounds[2], &Y1 = m_aBgPreviewBounds[3];
	X0 = 1e9f, Y0 = 1e9f, X1 = -1e9f, Y1 = -1e9f;
	for(const SBgPreviewLayer &Layer : m_vBgPreview)
	{
		for(int y = 0; y < Layer.m_Height; y++)
			for(int x = 0; x < Layer.m_Width; x++)
				if(Layer.m_vTiles[(size_t)y * Layer.m_Width + x].m_Index != 0)
				{
					X0 = std::min(X0, x * 32.0f);
					Y0 = std::min(Y0, y * 32.0f);
					X1 = std::max(X1, (x + 1) * 32.0f);
					Y1 = std::max(Y1, (y + 1) * 32.0f);
				}
		for(const CQuad &Quad : Layer.m_vQuads)
			for(int p = 0; p < 4; p++)
			{
				X0 = std::min(X0, Quad.m_aPoints[p].x / 1024.0f);
				Y0 = std::min(Y0, Quad.m_aPoints[p].y / 1024.0f);
				X1 = std::max(X1, Quad.m_aPoints[p].x / 1024.0f);
				Y1 = std::max(Y1, Quad.m_aPoints[p].y / 1024.0f);
			}
	}
	}
	const float X0 = m_aBgPreviewBounds[0], Y0 = m_aBgPreviewBounds[1], X1 = m_aBgPreviewBounds[2], Y1 = m_aBgPreviewBounds[3];
	if(X1 <= X0 || Y1 <= Y0)
	{
		m_pEditor->Ui()->DoLabel(&Rect, "Nothing to show", 10.0f, TEXTALIGN_MC);
		return;
	}
	const float Scale = std::min(Rect.w / (X1 - X0), Rect.h / (Y1 - Y0));
	const float OffX = Rect.x + (Rect.w - (X1 - X0) * Scale) / 2.0f - X0 * Scale;
	const float OffY = Rect.y + (Rect.h - (Y1 - Y0) * Scale) / 2.0f - Y0 * Scale;

	m_pEditor->Ui()->ClipEnable(&Rect);
	for(const SBgPreviewLayer &Layer : m_vBgPreview)
	{
		if(Layer.m_Texture.IsValid())
			pGraphics->TextureSet(Layer.m_Texture);
		else
			pGraphics->TextureClear();
		if(Layer.m_Quads)
		{
			pGraphics->QuadsBegin();
			for(const CQuad &Quad : Layer.m_vQuads)
			{
				ColorRGBA aColors[4];
				for(int p = 0; p < 4; p++)
					aColors[p] = ColorRGBA(Quad.m_aColors[p].r / 255.0f, Quad.m_aColors[p].g / 255.0f, Quad.m_aColors[p].b / 255.0f, Quad.m_aColors[p].a / 255.0f);
				pGraphics->SetColor4(aColors[0], aColors[1], aColors[2], aColors[3]);
				const CPoint *pTex = Quad.m_aTexcoords;
				pGraphics->QuadsSetSubsetFree(pTex[0].x / 1024.0f, pTex[0].y / 1024.0f, pTex[1].x / 1024.0f, pTex[1].y / 1024.0f, pTex[2].x / 1024.0f, pTex[2].y / 1024.0f, pTex[3].x / 1024.0f, pTex[3].y / 1024.0f);
				const auto &&ScreenX = [&](int p) { return OffX + Quad.m_aPoints[p].x / 1024.0f * Scale; };
				const auto &&ScreenY = [&](int p) { return OffY + Quad.m_aPoints[p].y / 1024.0f * Scale; };
				const IGraphics::CFreeformItem Item(ScreenX(0), ScreenY(0), ScreenX(1), ScreenY(1), ScreenX(2), ScreenY(2), ScreenX(3), ScreenY(3));
				pGraphics->QuadsDrawFreeform(&Item, 1);
			}
			pGraphics->QuadsEnd();
			continue;
		}
		pGraphics->QuadsBegin();
		pGraphics->SetColor(Layer.m_Color.r / 255.0f, Layer.m_Color.g / 255.0f, Layer.m_Color.b / 255.0f, Layer.m_Color.a / 255.0f);
		const float Inset = 0.25f / 1024.0f;
		const float Size = 32.0f * Scale;
		for(int y = 0; y < Layer.m_Height; y++)
		{
			for(int x = 0; x < Layer.m_Width; x++)
			{
				const CTile &Tile = Layer.m_vTiles[(size_t)y * Layer.m_Width + x];
				if(Tile.m_Index == 0)
					continue;
				float U0 = (Tile.m_Index % 16) / 16.0f + Inset, V0 = (Tile.m_Index / 16) / 16.0f + Inset;
				float U1 = U0 + 1.0f / 16.0f - 2.0f * Inset, V1 = V0 + 1.0f / 16.0f - 2.0f * Inset;
				if(Tile.m_Flags & TILEFLAG_XFLIP)
					std::swap(U0, U1);
				if(Tile.m_Flags & TILEFLAG_YFLIP)
					std::swap(V0, V1);
				// corners top left, top right, bottom left, bottom right
				float aU[4] = {U0, U1, U0, U1}, aV[4] = {V0, V0, V1, V1};
				if(Tile.m_Flags & TILEFLAG_ROTATE)
				{
					// turned clockwise: the top left shows the bottom left of the tile
					const float aRu[4] = {aU[2], aU[0], aU[3], aU[1]}, aRv[4] = {aV[2], aV[0], aV[3], aV[1]};
					std::copy(aRu, aRu + 4, aU);
					std::copy(aRv, aRv + 4, aV);
				}
				pGraphics->QuadsSetSubsetFree(aU[0], aV[0], aU[1], aV[1], aU[2], aV[2], aU[3], aV[3]);
				const IGraphics::CQuadItem Item(OffX + x * Size, OffY + y * Size, Size, Size);
				pGraphics->QuadsDrawTL(&Item, 1);
			}
		}
		pGraphics->QuadsEnd();
	}
	pGraphics->TextureClear();
	m_pEditor->Ui()->ClipDisable();
}

void CDoodadTool::PlaceBackground()
{
	if(m_vBgGroups.empty())
	{
		str_copy(m_aStatus, "Select a group first");
		return;
	}
	CEditorMap *pMap = m_pEditor->Map();
	CDataFileReader Reader;
	if(!pMap->m_pGameGroup || !Reader.Open(m_pEditor->Storage(), m_vSources[m_BgSource].m_aPath, IStorage::TYPE_ALL))
	{
		str_format(m_aStatus, sizeof(m_aStatus), "Could not open %s", m_vSources[m_BgSource].m_aPath);
		return;
	}
	int GroupStart, NumGroups, LayerStart, NumLayers, ImageStart, NumImages;
	Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &NumGroups);
	Reader.GetType(MAPITEMTYPE_LAYER, &LayerStart, &NumLayers);
	Reader.GetType(MAPITEMTYPE_IMAGE, &ImageStart, &NumImages);

	// without an area the whole groups are copied
	const bool UseAreas = !m_vAreas.empty();
	int MinX = 0, MinY = 0, MaxX = 0, MaxY = 0;
	if(UseAreas)
	{
		MinX = m_vAreas[0].m_X0;
		MinY = m_vAreas[0].m_Y0;
		MaxX = m_vAreas[0].m_X1;
		MaxY = m_vAreas[0].m_Y1;
	}
	for(const SArea &Area : m_vAreas)
	{
		MinX = std::min(MinX, Area.m_X0);
		MinY = std::min(MinY, Area.m_Y0);
		MaxX = std::max(MaxX, Area.m_X1);
		MaxY = std::max(MaxY, Area.m_Y1);
	}

	const auto &&GroupName = [&](int g, char *pName, int NameSize) {
		const CMapItemGroup *pSource = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		char aBase[12] = "";
		if(pSource->m_Version >= 3)
			IntsToStr(pSource->m_aName, std::size(pSource->m_aName), aBase, std::size(aBase));
		str_format(pName, NameSize, "BG%d %s", g, aBase);
	};

	const std::shared_ptr<CLayerGroup> pSelected = pMap->SelectedGroup();
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	std::vector<int> vOldImages;
	pMap->m_vSelectedQuads.clear();

	// placing again replaces the copy of these groups
	for(const int g : m_vBgGroups)
	{
		if(g < 0 || g >= NumGroups)
			continue;
		char aName[12];
		GroupName(g, aName, sizeof(aName));
		for(int i = (int)pMap->m_vpGroups.size() - 1; i >= 0; i--)
			if(str_comp(pMap->m_vpGroups[i]->m_aName, aName) == 0)
				DeleteBackgroundGroup(pMap, i, vOldImages, vpActions);
	}

	// behind the doodads and the level
	int Insert = 0;
	while(Insert < (int)pMap->m_vpGroups.size() && pMap->m_vpGroups[Insert] != pMap->m_pGameGroup && !IsDoodadGroup(*pMap->m_vpGroups[Insert], m_vSources))
		Insert++;

	// the images and envelopes are read from the map of this window
	const int SavedSource = m_Source;
	m_Source = m_BgSource;

	const auto &&TargetImage = [&](int SourceImage) {
		if(SourceImage < 0 || SourceImage >= NumImages)
			return -1;
		SLayer Layer;
		Layer.m_SourceImage = SourceImage;
		const CMapItemImage_v2 *pImageItem = static_cast<const CMapItemImage_v2 *>(Reader.GetItem(ImageStart + SourceImage));
		const char *pName = Reader.GetDataString(pImageItem->m_ImageName);
		if(pName != nullptr)
			str_copy(Layer.m_aImage, pName);
		Reader.UnloadData(pImageItem->m_ImageName);
		const size_t ImagesBefore = pMap->m_vpImages.size();
		const int Image = FindOrAddImage(Layer);
		if(pMap->m_vpImages.size() > ImagesBefore)
			vpActions.push_back(std::make_shared<CEditorActionDoodadImage>(pMap, Image, true));
		return Image;
	};
	std::map<int, int> Envelopes;
	const auto &&TargetEnvelope = [&](int SourceEnvelope) {
		const auto It = Envelopes.find(SourceEnvelope);
		if(It != Envelopes.end())
			return It->second;
		return Envelopes[SourceEnvelope] = FindOrAddEnvelope(SourceEnvelope);
	};

	int NumCopied = 0;
	for(const int g : m_vBgGroups)
	{
		if(g < 0 || g >= NumGroups)
			continue;
		const CMapItemGroup *pSource = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		// only a group that moves with the level has its tiles at the place of the areas
		const bool OnLevel = UseAreas && pSource->m_ParallaxX == 100 && pSource->m_ParallaxY == 100;

		std::shared_ptr<CLayerGroup> pGroup = pMap->NewGroup();
		pMap->m_vpGroups.pop_back();
		GroupName(g, pGroup->m_aName, sizeof(pGroup->m_aName));
		pGroup->m_OffsetX = pSource->m_OffsetX;
		pGroup->m_OffsetY = pSource->m_OffsetY;
		pGroup->m_ParallaxX = pSource->m_ParallaxX;
		pGroup->m_ParallaxY = pSource->m_ParallaxY;
		pGroup->m_UseClipping = 1;
		pGroup->m_ClipX = MinX * 32;
		pGroup->m_ClipY = MinY * 32;
		pGroup->m_ClipW = (MaxX - MinX + 1) * 32;
		pGroup->m_ClipH = (MaxY - MinY + 1) * 32;
		if(!UseAreas)
		{
			pGroup->m_UseClipping = pSource->m_UseClipping;
			pGroup->m_ClipX = pSource->m_ClipX;
			pGroup->m_ClipY = pSource->m_ClipY;
			pGroup->m_ClipW = pSource->m_ClipW;
			pGroup->m_ClipH = pSource->m_ClipH;
		}

		for(int l = 0; l < pSource->m_NumLayers && pSource->m_StartLayer + l < NumLayers; l++)
		{
			const CMapItemLayer *pLayerItem = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pSource->m_StartLayer + l));
			if(pLayerItem->m_Type == LAYERTYPE_TILES)
			{
				const CMapItemLayerTilemap *pItem = reinterpret_cast<const CMapItemLayerTilemap *>(pLayerItem);
				if(pItem->m_Flags != 0)
					continue; // game, tele and the other rule layers are no background
				const std::vector<CTile> vTiles = ReadLayer(Reader, pItem);
				std::shared_ptr<CLayerTiles> pTiles = std::make_shared<CLayerTiles>(pMap, pItem->m_Width, pItem->m_Height);
				bool Any = false;
				for(int y = 0; y < pItem->m_Height; y++)
				{
					for(int x = 0; x < pItem->m_Width; x++)
					{
						const CTile &Tile = vTiles[(size_t)y * pItem->m_Width + x];
						if(Tile.m_Index == 0)
							continue;
						if(OnLevel && !std::any_of(m_vAreas.begin(), m_vAreas.end(), [&](const SArea &Area) { return x >= Area.m_X0 && x <= Area.m_X1 && y >= Area.m_Y0 && y <= Area.m_Y1; }))
							continue;
						pTiles->SetTileIgnoreHistory(x, y, Tile);
						Any = true;
					}
				}
				if(!Any)
					continue;
				pTiles->m_Color = pItem->m_Color;
				pTiles->m_ColorEnv = TargetEnvelope(pItem->m_ColorEnv);
				pTiles->m_ColorEnvOffset = pItem->m_ColorEnvOffset;
				pTiles->m_Image = TargetImage(pItem->m_Image);
				pTiles->m_Flags = pLayerItem->m_Flags;
				if(pItem->m_Version >= 3)
					IntsToStr(pItem->m_aName, std::size(pItem->m_aName), pTiles->m_aName, std::size(pTiles->m_aName));
				pGroup->AddLayer(pTiles);
			}
			else if(pLayerItem->m_Type == LAYERTYPE_QUADS)
			{
				const CMapItemLayerQuads *pItem = reinterpret_cast<const CMapItemLayerQuads *>(pLayerItem);
				std::shared_ptr<CLayerQuads> pQuads = std::make_shared<CLayerQuads>(pMap);
				const CQuad *pData = static_cast<const CQuad *>(Reader.GetData(pItem->m_Data));
				for(int q = 0; pData != nullptr && q < pItem->m_NumQuads; q++)
				{
					CQuad Quad = pData[q];
					if(OnLevel)
					{
						float X0 = Quad.m_aPoints[0].x, X1 = X0, Y0 = Quad.m_aPoints[0].y, Y1 = Y0;
						for(int p = 1; p < 4; p++)
						{
							X0 = std::min(X0, (float)Quad.m_aPoints[p].x);
							X1 = std::max(X1, (float)Quad.m_aPoints[p].x);
							Y0 = std::min(Y0, (float)Quad.m_aPoints[p].y);
							Y1 = std::max(Y1, (float)Quad.m_aPoints[p].y);
						}
						const float Tile = 32.0f * 1024.0f;
						if(!std::any_of(m_vAreas.begin(), m_vAreas.end(), [&](const SArea &Area) { return X1 >= Area.m_X0 * Tile && X0 < (Area.m_X1 + 1) * Tile && Y1 >= Area.m_Y0 * Tile && Y0 < (Area.m_Y1 + 1) * Tile; }))
							continue;
					}
					Quad.m_PosEnv = TargetEnvelope(Quad.m_PosEnv);
					Quad.m_ColorEnv = TargetEnvelope(Quad.m_ColorEnv);
					pQuads->m_vQuads.push_back(Quad);
				}
				if(pData != nullptr)
					Reader.UnloadData(pItem->m_Data);
				if(pQuads->m_vQuads.empty())
					continue;
				pQuads->m_Image = TargetImage(pItem->m_Image);
				pQuads->m_Flags = pLayerItem->m_Flags;
				if(pItem->m_Version >= 2)
					IntsToStr(pItem->m_aName, std::size(pItem->m_aName), pQuads->m_aName, std::size(pQuads->m_aName));
				pGroup->AddLayer(pQuads);
			}
		}

		if(pGroup->m_vpLayers.empty())
			continue;
		pMap->m_vpGroups.insert(pMap->m_vpGroups.begin() + Insert, pGroup);
		vpActions.push_back(std::make_shared<CEditorActionGroup>(pMap, Insert, false));
		Insert++;
		NumCopied++;
	}
	m_Source = SavedSource;

	RemoveUnusedImages(pMap, std::move(vOldImages), vpActions);
	RestoreSelectedGroup(pMap, pSelected);
	if(!vpActions.empty())
	{
		pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Place background", true));
		pMap->OnModify();
	}
	str_format(m_aStatus, sizeof(m_aStatus), "Copied %d groups", NumCopied);
}

void CDoodadTool::RemoveBackground()
{
	CEditorMap *pMap = m_pEditor->Map();
	const std::shared_ptr<CLayerGroup> pSelected = pMap->SelectedGroup();
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	std::vector<int> vImages;
	pMap->m_vSelectedQuads.clear();
	for(int i = (int)pMap->m_vpGroups.size() - 1; i >= 0; i--)
		if(IsBackgroundGroup(*pMap->m_vpGroups[i]))
			DeleteBackgroundGroup(pMap, i, vImages, vpActions);
	if(vpActions.empty())
	{
		str_copy(m_aStatus, "No background copies in this map");
		return;
	}
	RemoveUnusedImages(pMap, std::move(vImages), vpActions);
	RestoreSelectedGroup(pMap, pSelected);
	pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Remove background", true));
	pMap->OnModify();
	str_copy(m_aStatus, "Removed the background copies");
}

static int g_DoodadPickerList = -1;
static void OpenDoodadPicker(CEditor *pEditor, int List);

static CUi::EPopupMenuFunctionResult PopupDoodadPicker(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CDoodadTool &Tool = pEditor->m_DoodadTool;
	const bool Background = g_DoodadPickerList <= -3;
	const bool Maps = g_DoodadPickerList == -1 || g_DoodadPickerList == -3;
	const bool Groups = g_DoodadPickerList == -2 || g_DoodadPickerList == -4;
	const std::vector<CDoodadTool::SGroupChoice> &vChoices = Background ? Tool.m_vBgChoices : Tool.m_vGroupChoices;
	const std::vector<int> &vChosen = Background ? Tool.m_vBgGroups : Tool.m_vSources[Tool.m_Source].m_vGroups;

	CUIRect ButtonBar = View, Preview;
	const bool GroupPreview = Groups && Background;
	int ShowGroup = GroupPreview && !vChosen.empty() ? vChosen[0] : -1;
	if((!Maps && !Groups) || GroupPreview)
	{
		View.VSplitLeft(150.0f, &ButtonBar, &View);
		View.Margin(10.0f, &Preview);
	}

	const int Kind = g_DoodadPickerList;
	const int NumItems = Maps ? (int)Tool.m_vSources.size() : Groups ? (int)vChoices.size() + 1 : (int)Tool.m_avObjects[Kind].size() + 2;
	int Current = Maps ? (Background ? Tool.m_BgSource : Tool.m_Source) : 0;
	if(Groups)
	{
		Current = vChosen.empty() ? 0 : -1;
		for(size_t i = 0; i < vChoices.size() && vChosen.size() == 1; i++)
			if(vChoices[i].m_Group == vChosen[0])
				Current = (int)i + 1;
	}
	else if(!Maps)
		Current = Tool.m_aChoice[Kind] >= 0 || Tool.m_aChoice[Kind] == CDoodadTool::CHOICE_ALL || Tool.m_aChoice[Kind] == CDoodadTool::CHOICE_NONE ? Tool.m_aChoice[Kind] + 2 : -1; // none, all, then the objects
	int Show = Maps || Groups ? -1 : Tool.m_aChoice[Kind];

	static CListBox s_ListBox;
	s_ListBox.DoStart(12.0f, NumItems, 1, 4, Current, &ButtonBar, false);
	s_ListBox.DoAutoSpacing(2.0f);
	for(int i = 0; i < NumItems; i++)
	{
		static int s_NoneId, s_AllId;
		const void *pId;
		if(Maps)
			pId = &Tool.m_vSources[i];
		else if(Groups)
			pId = i == 0 ? (const void *)&s_NoneId : (const void *)&vChoices[i - 1];
		else
			pId = i == 0 ? (const void *)&s_NoneId : i == 1 ? (const void *)&s_AllId : (const void *)&Tool.m_avObjects[Kind][i - 2];
		CListboxItem Item = s_ListBox.DoNextItem(pId, i == Current, 3.0f);
		if(!Item.m_Visible)
			continue;
		if(!Maps && !Groups && pEditor->Ui()->MouseInside(&Item.m_Rect))
		{
			Show = i - 2;
			// right click switches the object off, or on again
			if(i >= 2 && pEditor->Ui()->MouseButtonClicked(1))
				Tool.ExcludeObject(Kind, i - 2);
		}
		// switched off objects are darker
		if(!Maps && !Groups && i >= 2)
		{
			const int Choice = Tool.m_aChoice[Kind];
			const bool On = Choice == CDoodadTool::CHOICE_ALL || Choice == i - 2 || (Choice == CDoodadTool::CHOICE_SEVERAL && std::find(Tool.m_avPicked[Kind].begin(), Tool.m_avPicked[Kind].end(), i - 2) != Tool.m_avPicked[Kind].end());
			if(!On)
				Item.m_Rect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.35f), IGraphics::CORNER_ALL, 3.0f);
		}
		if(GroupPreview && i >= 1 && pEditor->Ui()->MouseInside(&Item.m_Rect))
			ShowGroup = vChoices[i - 1].m_Group;
		if(!Maps && !Groups && i >= 2 && Tool.m_aChoice[Kind] == CDoodadTool::CHOICE_SEVERAL && std::find(Tool.m_avPicked[Kind].begin(), Tool.m_avPicked[Kind].end(), i - 2) != Tool.m_avPicked[Kind].end())
			Item.m_Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 3.0f);
		if(Groups && i >= 1 && vChosen.size() > 1 && std::find(vChosen.begin(), vChosen.end(), vChoices[i - 1].m_Group) != vChosen.end())
			Item.m_Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 3.0f);

		char aName[64];
		if(Maps)
			str_copy(aName, Tool.m_vSources[i].m_aName);
		else if(Groups)
			str_copy(aName, i == 0 ? (Background ? "None" : "Auto") : vChoices[i - 1].m_aName);
		else if(i == 0)
			str_copy(aName, "None");
		else if(i == 1)
			str_copy(aName, "All");
		else
			str_format(aName, sizeof(aName), "Object %d", i - 1);
		CUIRect Label;
		Item.m_Rect.VMargin(5.0f, &Label);
		SLabelProperties Props;
		Props.m_MaxWidth = Label.w;
		Props.m_EllipsisAtEnd = true;
		pEditor->Ui()->DoLabel(&Label, aName, EditorFontSizes::MENU, TEXTALIGN_ML, Props);
	}

	const int NewSelected = s_ListBox.DoEnd();
	if(Maps && Background && s_ListBox.WasItemSelected() && NewSelected >= 0 && NewSelected < NumItems)
	{
		// choosing the map goes on to its groups
		if(NewSelected != Current)
			Tool.SetBgSource(NewSelected);
		OpenDoodadPicker(pEditor, -4);
		return CUi::POPUP_CLOSE_CURRENT;
	}
	if(Groups && s_ListBox.WasItemSelected() && pEditor->Input()->ShiftIsPressed() && NewSelected >= 1 && NewSelected < NumItems)
	{
		if(Background)
			Tool.ToggleBgGroup(vChoices[NewSelected - 1].m_Group);
		else
			Tool.ToggleSourceGroup(vChoices[NewSelected - 1].m_Group);
	}
	else if(!Maps && !Groups && s_ListBox.WasItemSelected() && pEditor->Input()->ShiftIsPressed() && NewSelected >= 2 && NewSelected < NumItems)
	{
		Tool.ToggleObject(Kind, NewSelected - 2);
	}
	else if(NewSelected != Current && NewSelected >= 0 && NewSelected < NumItems)
	{
		if(Maps)
		{
			if(Background)
				Tool.SetBgSource(NewSelected);
			else
				Tool.SetSource(NewSelected);
		}
		else if(Groups)
		{
			const int Group = NewSelected == 0 ? -1 : vChoices[NewSelected - 1].m_Group;
			if(Background)
				Tool.SetBgGroup(Group);
			else
				Tool.SetSourceGroup(Group);
		}
		else
		{
			Tool.m_aChoice[Kind] = NewSelected - 2;
			Tool.Save();
		}
	}

	if(!Maps && !Groups && Show >= 0 && Show < (int)Tool.m_avObjects[Kind].size())
		Tool.RenderObject(Tool.m_avObjects[Kind][Show], Preview, 48.0f);
	if(GroupPreview && ShowGroup >= 0)
		Tool.RenderBgGroup(ShowGroup, Preview);

	return CUi::POPUP_KEEP_OPEN;
}

static void OpenDoodadPicker(CEditor *pEditor, int List)
{
	static SPopupMenuId s_PopupId, s_BgGroupsPopupId;
	g_DoodadPickerList = List;
	pEditor->Ui()->DoPopupMenu(List == -4 ? &s_BgGroupsPopupId : &s_PopupId, pEditor->Ui()->MouseX(), pEditor->Ui()->MouseY(), List < 0 && List != -4 ? 170.0f : 450.0f, List == -4 ? 300.0f : List < 0 ? std::min(300.0f, (List == -2 ? pEditor->m_DoodadTool.m_vGroupChoices.size() + 1 : List == -4 ? pEditor->m_DoodadTool.m_vBgChoices.size() + 1 : pEditor->m_DoodadTool.m_vSources.size()) * 14.0f + 20.0f) : 300.0f, pEditor, PopupDoodadPicker);
}

bool CEditor::CallbackAddDoodadMap(const char *pFilename, int StorageType, void *pUser)
{
	CEditor *pEditor = static_cast<CEditor *>(pUser);
	pEditor->m_DoodadTool.AddSource(pFilename);
	pEditor->OnDialogClose();
	return true;
}

bool CEditor::CallbackAddBackgroundMap(const char *pFilename, int StorageType, void *pUser)
{
	CEditor *pEditor = static_cast<CEditor *>(pUser);
	pEditor->m_DoodadTool.AddSource(pFilename);
	pEditor->m_DoodadTool.SetBgSource(pEditor->m_DoodadTool.m_Source);
	pEditor->OnDialogClose();
	return true;
}

void CEditor::OpenDoodads(float X, float Y)
{
	static SPopupMenuId s_PopupDoodadsId;
	if(Ui()->IsPopupOpen(&s_PopupDoodadsId))
		return;
	m_DoodadTool.m_SelectingArea = false;
	m_DoodadTool.m_aStatus[0] = '\0';
	m_DoodadTool.CountSlots();
	Ui()->DoPopupMenu(&s_PopupDoodadsId, X, Y, 500.0f, 316.0f, this, PopupDoodads);
}

void CEditor::OpenBackground(float X, float Y)
{
	static SPopupMenuId s_PopupBackgroundId;
	if(Ui()->IsPopupOpen(&s_PopupBackgroundId))
		return;
	m_DoodadTool.m_SelectingArea = false;
	m_DoodadTool.m_aStatus[0] = '\0';
	m_DoodadTool.ScanBgGroups();
	Ui()->DoPopupMenu(&s_PopupBackgroundId, X, Y, 400.0f, 80.0f, this, PopupBackground);
}

CUi::EPopupMenuFunctionResult CEditor::PopupBackground(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CDoodadTool &Tool = pEditor->m_DoodadTool;
	CUIRect Row, Button;

	// the map
	{
		static int s_MapButton, s_AddMapButton, s_DeleteMapButton;
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		Row.VSplitRight(60.0f, &Row, &Button);
		Row.VSplitRight(2.0f, &Row, nullptr);
		if(pEditor->DoButton_Ex(&s_AddMapButton, "Add map", 0, &Button, BUTTONFLAG_LEFT, "Choose a map from your maps folder and add it to this list.", IGraphics::CORNER_ALL))
		{
			pEditor->m_FileBrowser.ShowFileDialog(IStorage::TYPE_SAVE, CFileBrowser::EFileType::MAP, "Add map", "Add", "maps", "", CallbackAddBackgroundMap, pEditor, true);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(Tool.m_BgSource >= (int)std::size(s_aDoodadSources))
		{
			Row.VSplitRight(60.0f, &Row, &Button);
			Row.VSplitRight(2.0f, &Row, nullptr);
			if(pEditor->DoButton_Ex(&s_DeleteMapButton, "Delete map", 0, &Button, BUTTONFLAG_LEFT, "Remove this added map from the list. The map file is not deleted.", IGraphics::CORNER_ALL))
				Tool.RemoveSource(Tool.m_BgSource);
		}
		char aLabel[192];
		str_format(aLabel, sizeof(aLabel), "Map: %s", Tool.m_vSources[Tool.m_BgSource].m_aName);
		if(pEditor->DoButton_Ex(&s_MapButton, aLabel, 0, &Row, BUTTONFLAG_LEFT, "Choose the map the background is copied from.", IGraphics::CORNER_ALL))
			OpenDoodadPicker(pEditor, -3);
	}

	// the groups
	{
		static int s_GroupButton;
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		char aGroup[64] = "Groups: None";
		if(Tool.m_vBgGroups.size() > 1)
			str_format(aGroup, sizeof(aGroup), "%d groups", (int)Tool.m_vBgGroups.size());
		for(const CDoodadTool::SGroupChoice &Choice : Tool.m_vBgChoices)
			if(Tool.m_vBgGroups.size() == 1 && Choice.m_Group == Tool.m_vBgGroups[0])
				str_format(aGroup, sizeof(aGroup), "Group %s", Choice.m_aName);
		if(pEditor->DoButton_Ex(&s_GroupButton, aGroup, 0, &Row, BUTTONFLAG_LEFT, "Choose which groups are copied. Hold shift to select several.", IGraphics::CORNER_ALL))
			OpenDoodadPicker(pEditor, -4);
	}

	// status
	{
		View.HSplitTop(12.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		char aInfo[128];
		if(Tool.m_aStatus[0] != '\0')
			str_copy(aInfo, Tool.m_aStatus);
		else if(Tool.m_vAreas.empty())
			str_copy(aInfo, "No area selected: the whole groups are copied");
		else
			str_format(aInfo, sizeof(aInfo), "%d areas selected", (int)Tool.m_vAreas.size());
		pEditor->Ui()->DoLabel(&Row, aInfo, 9.0f, TEXTALIGN_ML);
	}

	// buttons
	{
		static int s_AreaButton, s_DeselectButton, s_RemoveButton, s_PlaceButton;
		View.HSplitTop(14.0f, &Row, &View);
		const float ButtonWidth = (Row.w - 6.0f) / 4.0f;
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !Tool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select on the map. Drag to select, hold shift and drag to deselect that part, right click an area to deselect it, right click elsewhere to finish.", IGraphics::CORNER_ALL))
		{
			Tool.m_SelectingArea = true;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect area", 0, &Button, BUTTONFLAG_LEFT, "Deselect all areas.", IGraphics::CORNER_ALL))
		{
			Tool.m_vAreas.clear();
			Tool.Save();
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_RemoveButton, "Remove BG", 0, &Button, BUTTONFLAG_LEFT, "Remove all background copies from this map.", IGraphics::CORNER_ALL))
			Tool.RemoveBackground();
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_PlaceButton, "Place", 0, &Row, BUTTONFLAG_LEFT, "Copy the selected groups into the selected areas, or the whole groups when no area is selected. Placing again replaces the copy of these groups.", IGraphics::CORNER_ALL))
			Tool.PlaceBackground();
	}

	return CUi::POPUP_KEEP_OPEN;
}

CUi::EPopupMenuFunctionResult CEditor::PopupDoodads(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CDoodadTool &Tool = pEditor->m_DoodadTool;
	if(!Tool.m_Scanned && Tool.m_aStatus[0] == '\0')
		Tool.Scan();

	// right click on an object the last placing put on the map: it is switched off and the doodads are placed again
	{
		CUIRect Outer;
		View.Margin(-5.0f, &Outer); // the popup's border and margin
		if(Active && Tool.m_RightClickExclude && pEditor->Ui()->MouseButtonClicked(1) && !pEditor->Ui()->MouseInside(&Outer) && !Tool.m_vPlacements.empty())
		{
			const vec2 Pos = pEditor->MapView()->MouseWorldNoParaPos();
			Tool.ExcludePlacedAt((int)std::floor(Pos.x / 32.0f), (int)std::floor(Pos.y / 32.0f));
		}
	}

	CUIRect Row, Button;

	// buttons at the bottom
	{
		static int s_AreaButton, s_AllButton, s_DeselectButton, s_RemoveButton, s_PlaceButton;
		View.HSplitBottom(14.0f, &View, &Row);
		const float ButtonWidth = (Row.w - 8.0f) / 5.0f;
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !Tool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select on the map. Drag to select, hold shift and drag to deselect that part, right click places doodads in all selected areas.", IGraphics::CORNER_ALL))
		{
			Tool.m_SelectingArea = true;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AllButton, "Select all", 0, &Button, BUTTONFLAG_LEFT, "Select the whole map as the area.", IGraphics::CORNER_ALL) && pEditor->Map()->m_pGameLayer)
		{
			Tool.m_vAreas.clear();
			Tool.m_vAreas.push_back({0, 0, pEditor->Map()->m_pGameLayer->m_Width - 1, pEditor->Map()->m_pGameLayer->m_Height - 1});
			Tool.Save();
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect area", 0, &Button, BUTTONFLAG_LEFT, "Deselect all areas.", IGraphics::CORNER_ALL))
		{
			Tool.m_vAreas.clear();
			Tool.Save();
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_RemoveButton, "Remove doodads", 0, &Button, BUTTONFLAG_LEFT, "Remove everything in the group doodads inside the selected areas.", IGraphics::CORNER_ALL))
			Tool.RemovePlaced();
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_PlaceButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Place objects randomly on their kind of surface in the selected areas. Placing again replaces the doodads in these areas.", IGraphics::CORNER_ALL))
			Tool.Place();
	}

	// status
	{
		View.HSplitBottom(2.0f, &View, nullptr);
		View.HSplitBottom(12.0f, &View, &Row);
		char aInfo[128];
		if(Tool.m_aStatus[0] != '\0')
			str_copy(aInfo, Tool.m_aStatus);
		else
			str_format(aInfo, sizeof(aInfo), "%d areas selected", (int)Tool.m_vAreas.size());
		// the red button: while it is on, a right click on a placed object switches it off and places again
		static int s_ExcludeButton = 0;
		Row.VSplitRight(90.0f, &Row, &Button);
		if(pEditor->DoButton_Ex(&s_ExcludeButton, "Right click removes", Tool.m_RightClickExclude ? EditorButtonChecked::DANGEROUS_ACTION : 0, &Button, BUTTONFLAG_LEFT, "Red while on: a right click on a placed object on the map switches that object off and the doodads are placed again without it. Off: a right click does nothing to the doodads.", IGraphics::CORNER_ALL, 8.0f))
			Tool.m_RightClickExclude = !Tool.m_RightClickExclude;
		pEditor->Ui()->DoLabel(&Row, aInfo, 9.0f, TEXTALIGN_ML);
	}

	// amount
	{
		CProperty aProps[] = {
			{"Objects", Tool.m_Amount, PROPTYPE_INT, 0, 100000},
			{nullptr},
		};
		CUIRect Props;
		View.HSplitBottom(2.0f, &View, nullptr);
		View.HSplitBottom(14.0f, &View, &Props);
		static int s_aIds[1] = {0};
		int NewVal = 0;
		if(pEditor->DoProperties(&Props, aProps, s_aIds, &NewVal) == 0)
		{
			Tool.m_Amount = std::clamp(NewVal, 0, 100000);
			Tool.Save();
		}
		View.HSplitBottom(2.0f, &View, nullptr);
	}

	// saved settings: Save adds a slot, left click on a slot loads it, right click deletes it
	{
		View.HSplitBottom(14.0f, &View, &Row);
		View.HSplitBottom(2.0f, &View, nullptr);
		CUIRect Label;
		Row.VSplitLeft(36.0f, &Label, &Row);
		pEditor->Ui()->DoLabel(&Label, "Saves:", 10.0f, TEXTALIGN_ML);
		static int s_SaveNewId;
		static int s_aSlotIds[12];
		Row.VSplitLeft(40.0f, &Button, &Row);
		Row.VSplitLeft(4.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_SaveNewId, "Save", 0, &Button, BUTTONFLAG_LEFT, "Save the map, the objects of each surface and the amount into a new slot.", IGraphics::CORNER_ALL))
		{
			if(Tool.m_NumSlots >= (int)std::size(s_aSlotIds))
				str_format(Tool.m_aStatus, sizeof(Tool.m_aStatus), "All %d slots are used, delete one with a right click.", (int)std::size(s_aSlotIds));
			else
			{
				Tool.SaveSlot(Tool.m_NumSlots + 1);
				Tool.CountSlots();
			}
		}
		for(int Slot = 0; Slot < Tool.m_NumSlots && Slot < (int)std::size(s_aSlotIds); Slot++)
		{
			Row.VSplitLeft(24.0f, &Button, &Row);
			Row.VSplitLeft(2.0f, nullptr, &Row);
			char aLabel[4];
			str_format(aLabel, sizeof(aLabel), "%d", Slot + 1);
			const int Clicked = pEditor->DoButton_Ex(&s_aSlotIds[Slot], aLabel, 0, &Button, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Left click loads these doodad settings, right click deletes this save.", IGraphics::CORNER_ALL);
			if(Clicked == 1)
				Tool.LoadSlot(Slot + 1);
			else if(Clicked == 2)
			{
				Tool.DeleteSlot(Slot + 1);
				break;
			}
		}
	}

	// the source map
	{
		static int s_MapButton, s_AddMapButton, s_DeleteMapButton, s_GroupButton;
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		Row.VSplitRight(60.0f, &Row, &Button);
		Row.VSplitRight(2.0f, &Row, nullptr);
		if(pEditor->DoButton_Ex(&s_AddMapButton, "Add map", 0, &Button, BUTTONFLAG_LEFT, "Choose a map from your maps folder. It is analyzed and added to this list under its own name.", IGraphics::CORNER_ALL))
		{
			pEditor->m_FileBrowser.ShowFileDialog(IStorage::TYPE_SAVE, CFileBrowser::EFileType::MAP, "Add map", "Add", "maps", "", CallbackAddDoodadMap, pEditor, true);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(Tool.m_Source >= (int)std::size(s_aDoodadSources))
		{
			Row.VSplitRight(60.0f, &Row, &Button);
			Row.VSplitRight(2.0f, &Row, nullptr);
			if(pEditor->DoButton_Ex(&s_DeleteMapButton, "Delete map", 0, &Button, BUTTONFLAG_LEFT, "Remove this added map from the list. The map file is not deleted.", IGraphics::CORNER_ALL))
				Tool.RemoveSource(Tool.m_Source);
		}
		if(Tool.m_Source >= (int)std::size(s_aDoodadSources))
		{
			char aGroup[64] = "Group: Auto";
			const std::vector<int> &vChosen = Tool.m_vSources[Tool.m_Source].m_vGroups;
			if(vChosen.size() > 1)
				str_format(aGroup, sizeof(aGroup), "%d groups", (int)vChosen.size());
			for(const CDoodadTool::SGroupChoice &Choice : Tool.m_vGroupChoices)
				if(vChosen.size() == 1 && Choice.m_Group == vChosen[0])
					str_format(aGroup, sizeof(aGroup), "Group %s", Choice.m_aName);
			Row.VSplitRight(110.0f, &Row, &Button);
			Row.VSplitRight(2.0f, &Row, nullptr);
			if(pEditor->DoButton_Ex(&s_GroupButton, aGroup, 0, &Button, BUTTONFLAG_LEFT, "Choose which groups of this map the objects are taken from. Hold shift to select several. Auto finds its doodad layers.", IGraphics::CORNER_ALL))
				OpenDoodadPicker(pEditor, -2);
		}
		char aLabel[192];
		str_format(aLabel, sizeof(aLabel), "Map: %s", Tool.m_vSources[Tool.m_Source].m_aName);
		if(pEditor->DoButton_Ex(&s_MapButton, aLabel, 0, &Row, BUTTONFLAG_LEFT, "Choose the map the objects are taken from.", IGraphics::CORNER_ALL))
			OpenDoodadPicker(pEditor, -1);
	}

	// one row per surface, click to choose what goes on it
	const float RowHeight = (View.h - 2.0f * CDoodadTool::NUM_KINDS) / CDoodadTool::NUM_KINDS;
	for(int k = 0; k < CDoodadTool::NUM_KINDS; k++)
	{
		CUIRect Line;
		View.HSplitTop(RowHeight, &Line, &View);
		View.HSplitTop(2.0f, nullptr, &View);

		const int Choice = Tool.m_aChoice[k];
		const int LineClicked = pEditor->Ui()->DoButtonLogic(&Tool.m_aChoice[k], 0, &Line, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT);
		if(LineClicked == 1)
		{
			OpenDoodadPicker(pEditor, k);
		}
		else if(LineClicked == 2)
		{
			Tool.m_aChoice[k] = CDoodadTool::CHOICE_NONE;
			Tool.Save();
		}
		const ColorRGBA Background = pEditor->Ui()->HotItem() == &Tool.m_aChoice[k] ? ColorRGBA(0.3f, 0.3f, 0.4f, 1.0f) : Choice != CDoodadTool::CHOICE_NONE ? ColorRGBA(0.2f, 0.7f, 0.3f, 0.8f) : ColorRGBA(0.1f, 0.12f, 0.2f, 1.0f);
		Line.Draw(Background, IGraphics::CORNER_ALL, 3.0f);

		CUIRect Label, Pictures;
		Line.VSplitLeft(130.0f, &Label, &Pictures);
		Label.VSplitLeft(4.0f, nullptr, &Label);
		char aLabel[64];
		if(Choice == CDoodadTool::CHOICE_NONE)
			str_format(aLabel, sizeof(aLabel), "%s: None", s_apKindNames[k]);
		else if(Choice == CDoodadTool::CHOICE_ALL)
			str_format(aLabel, sizeof(aLabel), "%s: All (%d)", s_apKindNames[k], (int)Tool.m_avObjects[k].size());
		else if(Choice == CDoodadTool::CHOICE_SEVERAL)
			str_format(aLabel, sizeof(aLabel), "%s: %d objects", s_apKindNames[k], (int)Tool.m_avPicked[k].size());
		else
			str_format(aLabel, sizeof(aLabel), "%s: Object %d", s_apKindNames[k], Choice + 1);
		pEditor->Ui()->DoLabel(&Label, aLabel, 9.0f, TEXTALIGN_ML);

		const float PictureSize = RowHeight - 4.0f;
		const int First = Choice >= 0 ? Choice : 0;
		const bool Several = Choice == CDoodadTool::CHOICE_SEVERAL;
		// only the first five are drawn, drawing all of them is slow
		const int NumPictures = Choice == CDoodadTool::CHOICE_NONE ? 0 : Choice >= 0 ? 1 : std::min({Several ? (int)Tool.m_avPicked[k].size() : (int)Tool.m_avObjects[k].size(), (int)(Pictures.w / PictureSize), 5});
		for(int i = 0; i < NumPictures; i++)
		{
			const int ObjectIndex = Several ? Tool.m_avPicked[k][i] : First + i;
			if(ObjectIndex >= (int)Tool.m_avObjects[k].size())
				break;
			CUIRect Picture;
			Picture.x = Pictures.x + i * PictureSize + 2.0f;
			Picture.y = Pictures.y + 2.0f;
			Picture.w = PictureSize - 2.0f;
			Picture.h = PictureSize;
			Tool.RenderObject(Tool.m_avObjects[k][ObjectIndex], Picture);
		}
	}

	return CUi::POPUP_KEEP_OPEN;
}

// design layers: tile layers drawn from the game layer with the automapper of a tileset
namespace
{
struct SDesignRole
{
	const char *m_pTitle;
	char m_aImage[128];
	int m_Config;
	bool m_Enabled;
	ColorRGBA m_Color;
	std::shared_ptr<CAutomapper> m_pRules; // only to show the rule names before the image is in the map
};
// the order is the order of the layers, the freeze is under the blocks
#define DESIGN_ROLE_DEFAULTS \
	{ \
		{"Freeze", "basic_freeze", 0, true, ColorRGBA(1.0f, 1.0f, 1.0f, 100.0f / 255.0f), nullptr}, /* A 100: the freeze is see through */ \
		{"Hook", "grass_main", 0, true, ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), nullptr}, \
		{"Hook_block", "generic_unhookable", 1, true, ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), nullptr}, \
		{"Unhook", "generic_unhookable", 0, true, ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f), nullptr}, \
	}
SDesignRole s_aDesignRoles[] = DESIGN_ROLE_DEFAULTS;
const SDesignRole s_aDesignRoleDefaults[] = DESIGN_ROLE_DEFAULTS; // the Default button sets these again
#undef DESIGN_ROLE_DEFAULTS
enum
{
	DESIGN_FREEZE = 0,
	DESIGN_HOOK,
	DESIGN_HOOK_BLOCK,
	DESIGN_UNHOOK,
};

// the hook blocks that are one block thick and the small lone ones are built of the blocks of generic_unhookable.
// A piece is drawn by several tiles and is only placed whole: the tiles of the silver set, the other sets are the same further on
struct SBlockPiece
{
	int m_W, m_H;
	std::vector<ivec3> m_vCells; // x, y and the tile
};
const std::vector<SBlockPiece> &BlockPieces()
{
	static const std::vector<SBlockPiece> s_vPieces = {
		{1, 1, {{0, 0, 1}}},
		{1, 1, {{0, 0, 2}}},
		{1, 1, {{0, 0, 16}}},
		{1, 1, {{0, 0, 17}}},
		{1, 1, {{0, 0, 18}}},
		{1, 1, {{0, 0, 32}}},
		{1, 1, {{0, 0, 33}}}, // with a small one
		{1, 1, {{0, 0, 34}}}, // four small ones
		{2, 2, {{0, 0, 3}, {1, 0, 4}, {0, 1, 19}, {1, 1, 20}}},
		{2, 2, {{0, 0, 5}, {1, 0, 6}, {0, 1, 21}, {1, 1, 22}}},
		{3, 2, {{0, 0, 48}, {1, 0, 49}, {0, 1, 64}, {1, 1, 65}, {2, 1, 66}}}, // 2x2 and one
		{4, 2, {{1, 0, 35}, {2, 0, 36}, {3, 0, 37}, {0, 1, 50}, {1, 1, 51}, {2, 1, 52}, {3, 1, 53}}}, // 3x2 and one
		{3, 2, {{0, 0, 67}, {1, 0, 68}, {2, 0, 69}, {0, 1, 83}, {1, 1, 84}, {2, 1, 85}}},
		{3, 3, {{0, 0, 80}, {1, 0, 81}, {2, 0, 82}, {0, 1, 96}, {1, 1, 97}, {2, 1, 98}, {0, 2, 112}, {1, 2, 113}, {2, 2, 114}}},
	};
	return s_vPieces;
}
const char *const s_apBlockSets[] = {"Silver", "Gold", "Bronze", "Mixed"};
const int s_aBlockSetOffsets[] = {0, 7, 128};
bool s_DesignBlocksRandom = false; // also pieces at random places along all hook surfaces

// a piece mirrored with Flip, the cell at OffX OffY
void PutPiece(CLayerTiles *pLayer, std::vector<char> &vDone, int W, const SBlockPiece &Piece, int Flip, int OffX, int OffY, int Set)
{
	const int Offset = s_aBlockSetOffsets[Set >= 0 && Set < 3 ? Set : rand() % 3];
	// a single block can also be turned
	if(Piece.m_vCells.size() == 1)
		Flip = rand() % 4 | (rand() % 2 ? TILEFLAG_ROTATE : 0);
	for(const ivec3 &Cell : Piece.m_vCells)
	{
		const int Cx = OffX + ((Piece.m_vCells.size() > 1 && (Flip & TILEFLAG_XFLIP)) ? Piece.m_W - 1 - Cell.x : Cell.x);
		const int Cy = OffY + ((Piece.m_vCells.size() > 1 && (Flip & TILEFLAG_YFLIP)) ? Piece.m_H - 1 - Cell.y : Cell.y);
		CTile Tile = {};
		Tile.m_Index = Cell.z + Offset;
		Tile.m_Flags = Flip;
		pLayer->m_pTiles[Cy * W + Cx] = Tile;
		vDone[Cy * W + Cx] = Piece.m_vCells.size() > 1 ? 2 : 1;
	}
}

// each group of thin hook blocks gets a big piece next to it, in the hook blocks it sticks out of
void AddBigNextToThin(CLayerTiles *pLayer, const CLayerTiles *pGame, const std::vector<char> &vRegion, std::vector<char> &vDone, int Set)
{
	const std::vector<SBlockPiece> &vPieces = BlockPieces();
	const int W = pGame->m_Width, H = pGame->m_Height;
	const auto &&Hook = [&](int x, int y) { return x >= 0 && x < W && y >= 0 && y < H && pGame->m_pTiles[y * W + x].m_Index == TILE_SOLID; };
	std::vector<int> vGroup((size_t)W * H, -1);
	int NumGroups = 0;
	for(int Start = 0; Start < W * H; Start++)
	{
		if(!vRegion[Start] || vGroup[Start] >= 0)
			continue;
		const int Id = NumGroups++;
		std::vector<int> vStack = {Start};
		vGroup[Start] = Id;
		int X0 = W, Y0 = H, X1 = -1, Y1 = -1;
		bool HasBig = false;
		while(!vStack.empty())
		{
			const int Cell = vStack.back();
			vStack.pop_back();
			const int x = Cell % W, y = Cell / W;
			X0 = std::min(X0, x);
			Y0 = std::min(Y0, y);
			X1 = std::max(X1, x);
			Y1 = std::max(Y1, y);
			HasBig = HasBig || vDone[Cell] == 2;
			const ivec2 aDirections[] = {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)};
			for(const ivec2 &Direction : aDirections)
			{
				const int Nx = x + Direction.x, Ny = y + Direction.y;
				if(Nx >= 0 && Nx < W && Ny >= 0 && Ny < H && vRegion[Ny * W + Nx] && vGroup[Ny * W + Nx] < 0)
				{
					vGroup[Ny * W + Nx] = Id;
					vStack.push_back(Ny * W + Nx);
				}
			}
		}
		if(HasBig)
			continue;
		// whole pieces on free hook blocks that touch the group, the 2x2 ones most often
		struct SFit
		{
			int m_Piece, m_Flip, m_OffX, m_OffY, m_Weight;
		};
		std::vector<SFit> vFits;
		int TotalWeight = 0;
		for(int p = 0; p < (int)vPieces.size(); p++)
		{
			const SBlockPiece &Piece = vPieces[p];
			if(Piece.m_vCells.size() == 1)
				continue;
			const int Weight = Piece.m_vCells.size() == 4 ? 6 : Piece.m_vCells.size() == 9 ? 2 : 1;
			for(int Flip = 0; Flip < 4; Flip++)
				for(int OffY = Y0 - Piece.m_H; OffY <= Y1 + 1; OffY++)
					for(int OffX = X0 - Piece.m_W; OffX <= X1 + 1; OffX++)
					{
						bool Touches = false, Fits = true;
						for(const ivec3 &Cell : Piece.m_vCells)
						{
							const int Cx = OffX + ((Flip & TILEFLAG_XFLIP) ? Piece.m_W - 1 - Cell.x : Cell.x);
							const int Cy = OffY + ((Flip & TILEFLAG_YFLIP) ? Piece.m_H - 1 - Cell.y : Cell.y);
							Fits = Fits && Hook(Cx, Cy) && !vDone[Cy * W + Cx];
							if(!Fits)
								break;
							const ivec2 aDirections[] = {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)};
							for(const ivec2 &Direction : aDirections)
							{
								const int Nx = Cx + Direction.x, Ny = Cy + Direction.y;
								Touches = Touches || (Nx >= 0 && Nx < W && Ny >= 0 && Ny < H && vGroup[Ny * W + Nx] == Id);
							}
						}
						if(Fits && Touches)
						{
							vFits.push_back({p, Flip, OffX, OffY, Weight});
							TotalWeight += Weight;
						}
					}
		}
		if(vFits.empty())
			continue;
		int Pick = rand() % TotalWeight;
		for(const SFit &Fit : vFits)
		{
			if(Pick < Fit.m_Weight)
			{
				PutPiece(pLayer, vDone, W, vPieces[Fit.m_Piece], Fit.m_Flip, Fit.m_OffX, Fit.m_OffY, Set);
				break;
			}
			Pick -= Fit.m_Weight;
		}
	}
}

// some whole pieces on the surface of the hook blocks, everywhere the game layer has hook blocks under all their cells
void ScatterPieces(CLayerTiles *pLayer, const CLayerTiles *pGame, std::vector<char> &vDone, int Set)
{
	const std::vector<SBlockPiece> &vPieces = BlockPieces();
	const int W = pGame->m_Width, H = pGame->m_Height;
	const auto &&Hook = [&](int x, int y) { return x >= 0 && x < W && y >= 0 && y < H && pGame->m_pTiles[y * W + x].m_Index == TILE_SOLID; };
	const auto &&Air = [&](int x, int y) { return x >= 0 && x < W && y >= 0 && y < H && pGame->m_pTiles[y * W + x].m_Index != TILE_SOLID && pGame->m_pTiles[y * W + x].m_Index != TILE_NOHOOK; };
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			if(!Hook(x, y) || vDone[y * W + x] || !(Air(x - 1, y) || Air(x + 1, y) || Air(x, y - 1) || Air(x, y + 1)) || rand() % 5 != 0)
				continue;
			struct SFit
			{
				int m_Piece, m_Flip, m_OffX, m_OffY;
			};
			std::vector<SFit> vFits;
			for(int p = 0; p < (int)vPieces.size(); p++)
			{
				const SBlockPiece &Piece = vPieces[p];
				if(Piece.m_vCells.size() == 1)
					continue;
				for(int Flip = 0; Flip < 4; Flip++)
					for(int OffY = y - Piece.m_H + 1; OffY <= y; OffY++)
						for(int OffX = x - Piece.m_W + 1; OffX <= x; OffX++)
						{
							bool Covers = false, Fits = true;
							for(const ivec3 &Cell : Piece.m_vCells)
							{
								const int Cx = OffX + ((Flip & TILEFLAG_XFLIP) ? Piece.m_W - 1 - Cell.x : Cell.x);
								const int Cy = OffY + ((Flip & TILEFLAG_YFLIP) ? Piece.m_H - 1 - Cell.y : Cell.y);
								Covers = Covers || (Cx == x && Cy == y);
								Fits = Fits && Hook(Cx, Cy) && !vDone[Cy * W + Cx];
							}
							if(Covers && Fits)
								vFits.push_back({p, Flip, OffX, OffY});
						}
			}
			if(vFits.empty())
				continue;
			const SFit &Fit = vFits[rand() % vFits.size()];
			PutPiece(pLayer, vDone, W, vPieces[Fit.m_Piece], Fit.m_Flip, Fit.m_OffX, Fit.m_OffY, Set);
		}
}

// fills the cells of vRegion with whole pieces, the bigger ones more often, mirrored at random
void FillWithPieces(CLayerTiles *pLayer, const std::vector<char> &vRegion, std::vector<char> &vDone, int W, int H, int Set)
{
	const std::vector<SBlockPiece> &vPieces = BlockPieces();
	for(int y = 0; y < H; y++)
	{
		for(int x = 0; x < W; x++)
		{
			if(!vRegion[y * W + x] || vDone[y * W + x])
				continue;
			// every piece mirrored four ways, its first cell on this cell
			struct SFit
			{
				int m_Piece, m_Flip, m_OffX, m_OffY;
			};
			std::vector<SFit> vFits;
			int TotalWeight = 0;
			for(int p = 0; p < (int)vPieces.size(); p++)
			{
				const SBlockPiece &Piece = vPieces[p];
				for(int Flip = 0; Flip < 4; Flip++)
				{
					if(Piece.m_vCells.size() == 1 && Flip != 0)
						continue;
					int FirstX = 1 << 30, FirstY = 1 << 30;
					for(const ivec3 &Cell : Piece.m_vCells)
					{
						const int Cx = (Flip & TILEFLAG_XFLIP) ? Piece.m_W - 1 - Cell.x : Cell.x;
						const int Cy = (Flip & TILEFLAG_YFLIP) ? Piece.m_H - 1 - Cell.y : Cell.y;
						if(Cy < FirstY || (Cy == FirstY && Cx < FirstX))
						{
							FirstX = Cx;
							FirstY = Cy;
						}
					}
					bool Fits = true;
					for(const ivec3 &Cell : Piece.m_vCells)
					{
						const int Cx = x - FirstX + ((Flip & TILEFLAG_XFLIP) ? Piece.m_W - 1 - Cell.x : Cell.x);
						const int Cy = y - FirstY + ((Flip & TILEFLAG_YFLIP) ? Piece.m_H - 1 - Cell.y : Cell.y);
						Fits = Fits && Cx >= 0 && Cx < W && Cy >= 0 && Cy < H && vRegion[Cy * W + Cx] && !vDone[Cy * W + Cx];
					}
					if(Fits)
					{
						vFits.push_back({p, Flip, x - FirstX, y - FirstY});
						TotalWeight += (int)(Piece.m_vCells.size() * Piece.m_vCells.size());
					}
				}
			}
			if(vFits.empty())
				continue; // a single block always fits
			int Pick = rand() % TotalWeight;
			SFit Fit = vFits.back();
			for(const SFit &Candidate : vFits)
			{
				const int Weight = (int)(vPieces[Candidate.m_Piece].m_vCells.size() * vPieces[Candidate.m_Piece].m_vCells.size());
				if(Pick < Weight)
				{
					Fit = Candidate;
					break;
				}
				Pick -= Weight;
			}
			PutPiece(pLayer, vDone, W, vPieces[Fit.m_Piece], Fit.m_Flip, Fit.m_OffX, Fit.m_OffY, Set);
		}
	}
}

// the hook blocks for the pieces: one block thick ones, that are in no 2x2 of hook blocks, and small lone groups
std::vector<char> HookBlockRegion(const CLayerTiles *pGame)
{
	const int W = pGame->m_Width, H = pGame->m_Height;
	const auto &&Hook = [&](int x, int y) { return x >= 0 && x < W && y >= 0 && y < H && pGame->m_pTiles[y * W + x].m_Index == TILE_SOLID; };
	std::vector<char> vRegion((size_t)W * H, 0);
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			if(!Hook(x, y))
				continue;
			bool InSquare = false;
			for(int dy = -1; dy <= 0 && !InSquare; dy++)
				for(int dx = -1; dx <= 0 && !InSquare; dx++)
					InSquare = Hook(x + dx, y + dy) && Hook(x + dx + 1, y + dy) && Hook(x + dx, y + dy + 1) && Hook(x + dx + 1, y + dy + 1);
			vRegion[y * W + x] = !InSquare;
		}
	std::vector<char> vSeen((size_t)W * H, 0);
	for(int Start = 0; Start < W * H; Start++)
	{
		if(vSeen[Start] || !Hook(Start % W, Start / W))
			continue;
		std::vector<int> vCells = {Start}, vStack = {Start};
		vSeen[Start] = 1;
		int X0 = W, Y0 = H, X1 = -1, Y1 = -1;
		while(!vStack.empty())
		{
			const int Cell = vStack.back();
			vStack.pop_back();
			const int x = Cell % W, y = Cell / W;
			X0 = std::min(X0, x);
			Y0 = std::min(Y0, y);
			X1 = std::max(X1, x);
			Y1 = std::max(Y1, y);
			const ivec2 aDirections[] = {ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1)};
			for(const ivec2 &Direction : aDirections)
			{
				const int Nx = x + Direction.x, Ny = y + Direction.y;
				if(Hook(Nx, Ny) && !vSeen[Ny * W + Nx])
				{
					vSeen[Ny * W + Nx] = 1;
					vCells.push_back(Ny * W + Nx);
					vStack.push_back(Ny * W + Nx);
				}
			}
		}
		if(vCells.size() <= 16 && X1 - X0 < 6 && Y1 - Y0 < 6)
			for(const int Cell : vCells)
				vRegion[Cell] = 1;
	}
	return vRegion;
}
ColorRGBA s_DesignBase(0.55f, 0.75f, 0.45f, 1.0f);
char s_aDesignStatus[128] = "";
std::vector<std::string> s_vDesignTilesets;
int s_DesignPickerRole = 0;
const char *const DESIGN_GROUP_NAME = "Design";

bool DesignTakes(int Role, int Index)
{
	if(Role == DESIGN_HOOK || Role == DESIGN_HOOK_BLOCK)
		return Index == TILE_SOLID;
	if(Role == DESIGN_UNHOOK)
		return Index == TILE_NOHOOK;
	return Index == TILE_FREEZE || Index == TILE_DFREEZE || Index == TILE_SOLID; // the freeze also goes under the hook blocks
}

// the base color and colors close to it, the unhook blocks get another color
void SetSimilarColors(ColorRGBA Base)
{
	const ColorHSLA Hsl = color_cast<ColorHSLA>(Base);
	s_aDesignRoles[DESIGN_HOOK].m_Color = ColorRGBA(Base.r, Base.g, Base.b, 1.0f);
	s_aDesignRoles[DESIGN_HOOK_BLOCK].m_Color = ColorRGBA(Base.r, Base.g, Base.b, 1.0f);
	ColorHSLA Freeze = Hsl;
	Freeze.h = std::fmod(Hsl.h + 0.05f, 1.0f);
	Freeze.l = std::clamp(Hsl.l * 0.8f + 0.15f, 0.0f, 1.0f);
	Freeze.a = s_aDesignRoles[DESIGN_FREEZE].m_Color.a; // the freeze keeps how see through it is
	s_aDesignRoles[DESIGN_FREEZE].m_Color = color_cast<ColorRGBA>(Freeze);
	ColorHSLA Unhook = Hsl;
	Unhook.h = std::fmod(Hsl.h + 0.5f, 1.0f);
	Unhook.s = Hsl.s * 0.6f;
	Unhook.l = std::clamp(Hsl.l * 0.9f + 0.05f, 0.0f, 1.0f);
	Unhook.a = 1.0f;
	s_aDesignRoles[DESIGN_UNHOOK].m_Color = color_cast<ColorRGBA>(Unhook);
}

int DesignListTileset(const char *pName, int IsDir, int DirType, void *pUser)
{
	char aName[128];
	if(IsDir || !str_endswith(pName, ".png"))
		return 0;
	str_truncate(aName, sizeof(aName), pName, str_length(pName) - 4);
	if(std::find(s_vDesignTilesets.begin(), s_vDesignTilesets.end(), aName) == s_vDesignTilesets.end())
		s_vDesignTilesets.emplace_back(aName);
	return 0;
}

void LoadDesignRules(CEditor *pEditor, SDesignRole &Role)
{
	if(&Role == &s_aDesignRoles[DESIGN_HOOK_BLOCK])
		return; // the pieces, no automapper
	Role.m_pRules = std::make_shared<CAutomapper>(pEditor->Map());
	Role.m_pRules->Load(Role.m_aImage);
	if(Role.m_Config >= Role.m_pRules->ConfigNamesNum())
		Role.m_Config = 0;
}

int FindOrAddMapres(CEditor *pEditor, const char *pName, std::vector<std::shared_ptr<IEditorAction>> &vpActions)
{
	CEditorMap *pMap = pEditor->Map();
	for(size_t i = 0; i < pMap->m_vpImages.size(); i++)
		if(str_comp(pMap->m_vpImages[i]->m_aName, pName) == 0)
			return (int)i;
	if(pMap->m_vpImages.size() >= MAX_MAPIMAGES)
		return -1;
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "mapres/%s.png", pName);
	CImageInfo Info;
	if(!pEditor->Graphics()->LoadPng(Info, aPath, IStorage::TYPE_ALL))
		return -1;
	std::shared_ptr<CEditorImage> pImage = std::make_shared<CEditorImage>(pMap);
	*pImage = std::move(Info);
	pImage->m_External = CEditor::IsVanillaImage(pName);
	ConvertToRgba(*pImage);
	DilateImage(*pImage);
	int TextureLoadFlag = pEditor->Graphics()->TextureLoadFlags();
	if(pImage->m_Width % 16 != 0 || pImage->m_Height % 16 != 0)
		TextureLoadFlag = 0;
	pImage->m_Texture = pEditor->Graphics()->LoadTextureRaw(*pImage, TextureLoadFlag, pName);
	str_copy(pImage->m_aName, pName);
	pImage->m_Automapper.Load(pImage->m_aName);
	pMap->m_vpImages.push_back(pImage);
	vpActions.push_back(std::make_shared<CEditorActionDoodadImage>(pMap, (int)pMap->m_vpImages.size() - 1, true));
	return (int)pMap->m_vpImages.size() - 1;
}

void GenerateDesign(CEditor *pEditor)
{
	CEditorMap *pMap = pEditor->Map();
	const std::shared_ptr<CLayerGame> pGame = pMap->m_pGameLayer;
	if(!pGame || !pMap->m_pGameGroup)
	{
		str_copy(s_aDesignStatus, "The map has no game layer.");
		return;
	}
	const int W = pGame->m_Width;
	const int H = pGame->m_Height;
	const std::shared_ptr<CLayerGroup> pSelected = pMap->SelectedGroup();
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	std::vector<int> vOldImages;
	pMap->m_vSelectedQuads.clear();

	// generating again replaces the design layers
	for(int i = (int)pMap->m_vpGroups.size() - 1; i >= 0; i--)
		if(str_comp(pMap->m_vpGroups[i]->m_aName, DESIGN_GROUP_NAME) == 0)
			DeleteBackgroundGroup(pMap, i, vOldImages, vpActions);

	// in front of the level, so the blocks cover what the doodads have in the walls
	std::shared_ptr<CLayerGroup> pGroup = pMap->NewGroup();
	pMap->m_vpGroups.pop_back();
	str_copy(pGroup->m_aName, DESIGN_GROUP_NAME);
	const int GroupIndex = GroupIndexOf(pMap, pMap->m_pGameGroup) + 1;
	pMap->m_vpGroups.insert(pMap->m_vpGroups.begin() + GroupIndex, pGroup);
	vpActions.push_back(std::make_shared<CEditorActionGroup>(pMap, GroupIndex, false));

	int NumLayers = 0;
	char aMissing[64] = "";
	const bool UseBlocks = s_aDesignRoles[DESIGN_HOOK_BLOCK].m_Enabled;
	const std::vector<char> vBlockRegion = UseBlocks ? HookBlockRegion(pGame.get()) : std::vector<char>((size_t)W * H, 0);
	for(int r = 0; r < (int)std::size(s_aDesignRoles); r++)
	{
		const SDesignRole &Role = s_aDesignRoles[r];
		if(!Role.m_Enabled)
			continue;
		// the pieces lie on the hook layer, it stays whole under them
		const auto &&Takes = [&](int i) {
			if(r == DESIGN_HOOK_BLOCK)
				return pGame->m_pTiles[i].m_Index == TILE_SOLID;
			return DesignTakes(r, pGame->m_pTiles[i].m_Index);
		};
		bool Any = false;
		for(int i = 0; i < W * H && !Any; i++)
			Any = Takes(i);
		if(!Any)
			continue;
		const int Image = FindOrAddMapres(pEditor, Role.m_aImage, vpActions);
		if(Image < 0)
		{
			str_copy(aMissing, Role.m_aImage);
			continue;
		}
		std::shared_ptr<CLayerTiles> pTiles = std::make_shared<CLayerTiles>(pMap, W, H);
		str_copy(pTiles->m_aName, Role.m_pTitle);
		pTiles->m_Image = Image;
		pTiles->m_Color = CColor(round_to_int(Role.m_Color.r * 255.0f), round_to_int(Role.m_Color.g * 255.0f), round_to_int(Role.m_Color.b * 255.0f), round_to_int(Role.m_Color.a * 255.0f));
		if(r == DESIGN_HOOK_BLOCK)
		{
			std::vector<char> vDone((size_t)W * H, 0);
			FillWithPieces(pTiles.get(), vBlockRegion, vDone, W, H, Role.m_Config);
			AddBigNextToThin(pTiles.get(), pGame.get(), vBlockRegion, vDone, Role.m_Config);
			if(s_DesignBlocksRandom)
				ScatterPieces(pTiles.get(), pGame.get(), vDone, Role.m_Config);
		}
		else
			for(int y = 0; y < H; y++)
				for(int x = 0; x < W; x++)
					if(Takes(y * W + x))
					{
						CTile Tile = {};
						Tile.m_Index = r == DESIGN_FREEZE ? 4 : 1; // the freeze rules clear every tile that is not a freeze tile
						pTiles->m_pTiles[y * W + x] = Tile;
					}
		// without rules the blocks stay block 1
		CAutomapper &Rules = pMap->m_vpImages[Image]->m_Automapper;
		if(r != DESIGN_HOOK_BLOCK && Rules.IsLoaded() && Role.m_Config >= 0 && Role.m_Config < Rules.ConfigNamesNum())
		{
			pTiles->m_AutomapperConfig = Role.m_Config;
			pTiles->m_Seed = 1 + rand() % 1000000;
			pTiles->m_AutoAutomapper = true; // drawing on the game layer later runs the rules again
			Rules.Proceed(pTiles.get(), pGame.get(), -1, Role.m_Config, pTiles->m_Seed);
		}
		pGroup->AddLayer(pTiles);
		vpActions.push_back(std::make_shared<CEditorActionAddLayer>(pMap, GroupIndex, (int)pGroup->m_vpLayers.size() - 1));
		NumLayers++;
	}

	RemoveUnusedImages(pMap, std::move(vOldImages), vpActions);
	RestoreSelectedGroup(pMap, pSelected);
	pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Generate design", true));
	pMap->OnModify();
	if(aMissing[0] != '\0')
		str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Made %d layers, %s.png was not found in mapres", NumLayers, aMissing);
	else
		str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Made %d layers in the group %s", NumLayers, DESIGN_GROUP_NAME);
}

CUi::EPopupMenuFunctionResult PopupDesignTileset(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	SDesignRole &Role = s_aDesignRoles[s_DesignPickerRole];
	int Current = -1;
	for(size_t i = 0; i < s_vDesignTilesets.size(); i++)
		if(s_vDesignTilesets[i] == Role.m_aImage)
			Current = (int)i;
	// the list on the left, the picture of the tileset under the mouse (else the chosen one) on the right
	CUIRect ListView, ImageView;
	View.VSplitLeft(200.0f, &ListView, &ImageView);
	ImageView.VSplitLeft(4.0f, nullptr, &ImageView);
	int Shown = Current;
	static CListBox s_ListBox;
	s_ListBox.DoStart(12.0f, s_vDesignTilesets.size(), 1, 4, Current, &ListView, false);
	s_ListBox.DoAutoSpacing(2.0f);
	for(size_t i = 0; i < s_vDesignTilesets.size(); i++)
	{
		const CListboxItem Item = s_ListBox.DoNextItem(&s_vDesignTilesets[i], (int)i == Current, 3.0f);
		if(!Item.m_Visible)
			continue;
		if(pEditor->Ui()->MouseHovered(&Item.m_Rect))
			Shown = (int)i;
		CUIRect Label;
		Item.m_Rect.VMargin(5.0f, &Label);
		pEditor->Ui()->DoLabel(&Label, s_vDesignTilesets[i].c_str(), EditorFontSizes::MENU, TEXTALIGN_ML);
	}
	const int NewSelected = s_ListBox.DoEnd();
	static std::string s_PreviewName;
	static IGraphics::CTextureHandle s_PreviewTexture;
	static int s_PreviewW = 0, s_PreviewH = 0;
	const std::string WantedName = Shown >= 0 && Shown < (int)s_vDesignTilesets.size() ? s_vDesignTilesets[Shown] : std::string();
	if(WantedName != s_PreviewName)
	{
		pEditor->Graphics()->UnloadTexture(&s_PreviewTexture);
		s_PreviewName = WantedName;
		s_PreviewW = s_PreviewH = 0;
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "mapres/%s.png", WantedName.c_str());
		CImageInfo Info;
		if(!WantedName.empty() && pEditor->Graphics()->LoadPng(Info, aPath, IStorage::TYPE_ALL))
		{
			s_PreviewW = (int)Info.m_Width;
			s_PreviewH = (int)Info.m_Height;
			s_PreviewTexture = pEditor->Graphics()->LoadTextureRawMove(Info, 0, aPath);
		}
	}
	if(s_PreviewW > 0 && s_PreviewH > 0 && s_PreviewTexture.IsValid())
	{
		const float Side = std::min(ImageView.w, ImageView.h);
		const float Max = (float)std::max(s_PreviewW, s_PreviewH);
		IGraphics::CQuadItem QuadItem(ImageView.x, ImageView.y, Side * s_PreviewW / Max, Side * s_PreviewH / Max);
		pEditor->Graphics()->TextureSet(s_PreviewTexture);
		pEditor->Graphics()->WrapClamp();
		pEditor->Graphics()->QuadsBegin();
		pEditor->Graphics()->QuadsDrawTL(&QuadItem, 1);
		pEditor->Graphics()->QuadsEnd();
		pEditor->Graphics()->WrapNormal();
	}
	if(NewSelected != Current && NewSelected >= 0 && NewSelected < (int)s_vDesignTilesets.size())
	{
		str_copy(Role.m_aImage, s_vDesignTilesets[NewSelected].c_str());
		Role.m_Config = 0;
		LoadDesignRules(pEditor, Role);
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}
}

// the images no layer uses, the blue ones in the list, are deleted in one step that ctrl+z undoes
int CEditor::RemoveUnusedMapImages()
{
	CEditorMap *pMap = Map();
	const int Before = (int)pMap->m_vpImages.size();
	std::vector<int> vImages;
	for(int i = 0; i < Before; i++)
		vImages.push_back(i);
	std::vector<std::shared_ptr<IEditorAction>> vpActions;
	RemoveUnusedImages(pMap, std::move(vImages), vpActions);
	if(vpActions.empty())
		return 0;
	pMap->m_SelectedImage = std::clamp(pMap->m_SelectedImage, 0, std::max(0, (int)pMap->m_vpImages.size() - 1));
	pMap->m_EditorHistory.RecordAction(std::make_shared<CEditorActionBulk>(pMap, vpActions, "Remove unused images", true));
	pMap->OnModify();
	return Before - (int)pMap->m_vpImages.size();
}

// the design settings in editor/design_slot_<slot>.txt: a line per layer (on, rule, color, tileset), then the blocks
// option and the base color
static void SaveDesignSlot(CEditor *pEditor, int Slot)
{
	char aPath[64];
	str_format(aPath, sizeof(aPath), "editor/design_slot_%d.txt", Slot);
	pEditor->Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = pEditor->Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Could not save slot %d.", Slot);
		return;
	}
	char aLine[256];
	for(const SDesignRole &Role : s_aDesignRoles)
	{
		str_format(aLine, sizeof(aLine), "%d %d %.4f %.4f %.4f %.4f %s\n", Role.m_Enabled ? 1 : 0, Role.m_Config, Role.m_Color.r, Role.m_Color.g, Role.m_Color.b, Role.m_Color.a, Role.m_aImage);
		io_write(File, aLine, str_length(aLine));
	}
	str_format(aLine, sizeof(aLine), "%d %.4f %.4f %.4f %.4f\n", s_DesignBlocksRandom ? 1 : 0, s_DesignBase.r, s_DesignBase.g, s_DesignBase.b, s_DesignBase.a);
	io_write(File, aLine, str_length(aLine));
	io_close(File);
	str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Saved the settings into slot %d.", Slot);
}

static void LoadDesignSlot(CEditor *pEditor, int Slot)
{
	char aPath[64];
	str_format(aPath, sizeof(aPath), "editor/design_slot_%d.txt", Slot);
	char *pText = pEditor->Storage()->ReadFileStr(aPath, IStorage::TYPE_SAVE);
	if(!pText)
	{
		str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Slot %d is empty, save into it first.", Slot);
		return;
	}
	const char *pLine = pText;
	for(SDesignRole &Role : s_aDesignRoles)
	{
		int Enabled, Config, Read = 0;
		float r, g, b, a;
		if(sscanf(pLine, "%d %d %f %f %f %f %n", &Enabled, &Config, &r, &g, &b, &a, &Read) == 6 && Read > 0)
		{
			Role.m_Enabled = Enabled != 0;
			Role.m_Config = std::max(Config, 0);
			Role.m_Color = ColorRGBA(r, g, b, a);
			const char *pImage = pLine + Read;
			const char *pEnd = pImage;
			while(*pEnd && *pEnd != '\n' && *pEnd != '\r')
				pEnd++;
			str_truncate(Role.m_aImage, sizeof(Role.m_aImage), pImage, pEnd - pImage);
			LoadDesignRules(pEditor, Role);
		}
		while(*pLine && *pLine != '\n')
			pLine++;
		if(*pLine)
			pLine++;
	}
	int Random;
	float r, g, b, a;
	if(sscanf(pLine, "%d %f %f %f %f", &Random, &r, &g, &b, &a) == 5)
	{
		s_DesignBlocksRandom = Random != 0;
		s_DesignBase = ColorRGBA(r, g, b, a);
	}
	free(pText);
	str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Loaded the settings of slot %d.", Slot);
}

// the saved design slots are the files design_slot_1.txt, design_slot_2.txt... without gaps
static int s_NumDesignSlots = 0;
constexpr int MAX_DESIGN_SLOTS = 12;

static void CountDesignSlots(CEditor *pEditor)
{
	s_NumDesignSlots = 0;
	char aPath[64];
	for(int Slot = 1; Slot <= MAX_DESIGN_SLOTS; Slot++)
	{
		str_format(aPath, sizeof(aPath), "editor/design_slot_%d.txt", Slot);
		if(!pEditor->Storage()->FileExists(aPath, IStorage::TYPE_SAVE))
			break;
		s_NumDesignSlots = Slot;
	}
}

static void DeleteDesignSlot(CEditor *pEditor, int Slot)
{
	char aPath[64], aNext[64];
	str_format(aPath, sizeof(aPath), "editor/design_slot_%d.txt", Slot);
	pEditor->Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE);
	for(int s = Slot + 1; s <= s_NumDesignSlots; s++)
	{
		str_format(aPath, sizeof(aPath), "editor/design_slot_%d.txt", s - 1);
		str_format(aNext, sizeof(aNext), "editor/design_slot_%d.txt", s);
		pEditor->Storage()->RenameFile(aNext, aPath, IStorage::TYPE_SAVE);
	}
	CountDesignSlots(pEditor);
	str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "Deleted the save %d.", Slot);
}

void CEditor::OpenDesign(float X, float Y)
{
	static SPopupMenuId s_PopupDesignId;
	if(Ui()->IsPopupOpen(&s_PopupDesignId))
		return;
	s_aDesignStatus[0] = '\0';
	CountDesignSlots(this);
	for(SDesignRole &Role : s_aDesignRoles)
		LoadDesignRules(this, Role);
	s_vDesignTilesets.clear();
	Storage()->ListDirectory(IStorage::TYPE_ALL, "mapres", DesignListTileset, nullptr);
	std::sort(s_vDesignTilesets.begin(), s_vDesignTilesets.end());
	Ui()->DoPopupMenu(&s_PopupDesignId, X, Y, 420.0f, 150.0f, this, PopupDesign);
}

CUi::EPopupMenuFunctionResult CEditor::PopupDesign(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUIRect Row, Button;

	// one row for each layer: on or off, the tileset, the rule and the color
	for(int r = 0; r < (int)std::size(s_aDesignRoles); r++)
	{
		SDesignRole &Role = s_aDesignRoles[r];
		static int s_aEnableIds[4], s_aTilesetIds[4], s_aRuleIds[4], s_aColorIds[4];
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		Row.VSplitLeft(60.0f, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_aEnableIds[r], Role.m_pTitle, Role.m_Enabled, &Button, BUTTONFLAG_LEFT, r == DESIGN_FREEZE ? "Make the freeze layer from the freeze and the hook blocks of the game layer." : r == DESIGN_HOOK ? "Make the layer of the hook blocks of the game layer." : r == DESIGN_HOOK_BLOCK ? "Whole blocks of generic_unhookable on the hook blocks: they build the one block thick and small lone ones and lie along the hook surfaces." : "Make the layer of the unhook blocks of the game layer.", IGraphics::CORNER_ALL))
			Role.m_Enabled = !Role.m_Enabled;
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitRight(30.0f, &Row, &Button);
		pEditor->DoColorPickerButton(&s_aColorIds[r], &Button, Role.m_Color, [r](ColorRGBA Color) { s_aDesignRoles[r].m_Color = Color; });
		Row.VSplitRight(2.0f, &Row, nullptr);
		Row.VSplitLeft(140.0f, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_aTilesetIds[r], Role.m_aImage, 0, &Button, BUTTONFLAG_LEFT, "Choose the tileset from your mapres folders.", IGraphics::CORNER_ALL))
		{
			static SPopupMenuId s_PopupTilesetId;
			s_DesignPickerRole = r;
			pEditor->Ui()->DoPopupMenu(&s_PopupTilesetId, pEditor->Ui()->MouseX(), pEditor->Ui()->MouseY(), 420.0f, 300.0f, pEditor, PopupDesignTileset);
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(r == DESIGN_HOOK_BLOCK)
		{
			static int s_RandomButton;
			Row.VSplitRight(60.0f, &Row, &Button);
			if(pEditor->DoButton_Ex(&s_RandomButton, "Random", s_DesignBlocksRandom, &Button, BUTTONFLAG_LEFT, "Off: the blocks only build the single and thin hook blocks with a big block next to them. On: also blocks at random places along all hook surfaces.", IGraphics::CORNER_ALL))
				s_DesignBlocksRandom = !s_DesignBlocksRandom;
			Row.VSplitRight(2.0f, &Row, nullptr);
		}
		const int NumRules = r == DESIGN_HOOK_BLOCK ? (int)std::size(s_apBlockSets) : Role.m_pRules ? Role.m_pRules->ConfigNamesNum() : 0;
		char aRule[160];
		if(r == DESIGN_HOOK_BLOCK)
			str_format(aRule, sizeof(aRule), "Blocks: %s", s_apBlockSets[Role.m_Config % NumRules]);
		else if(NumRules == 0)
			str_copy(aRule, "No rules: block 1");
		else
			str_format(aRule, sizeof(aRule), "Rule: %s", Role.m_pRules->GetConfigName(Role.m_Config));
		const int Clicked = pEditor->DoButton_Ex(&s_aRuleIds[r], aRule, 0, &Row, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "The automapper rule. Left click for the next one, right click for the one before.", IGraphics::CORNER_ALL);
		if(Clicked && NumRules > 0)
			Role.m_Config = (Role.m_Config + (Clicked == 2 ? NumRules - 1 : 1)) % NumRules;
	}

	// a base color makes close colors for everything, the unhook blocks get another color
	{
		static int s_BaseColorId;
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		CUIRect Label;
		Row.VSplitLeft(200.0f, &Label, &Row);
		pEditor->Ui()->DoLabel(&Label, "Similar colors from one color:", 10.0f, TEXTALIGN_ML);
		Row.VSplitLeft(30.0f, &Button, &Row);
		pEditor->DoColorPickerButton(&s_BaseColorId, &Button, s_DesignBase, [](ColorRGBA Color) {
			s_DesignBase = Color;
			SetSimilarColors(Color);
		});
		Row.VSplitLeft(4.0f, nullptr, &Row);
		static int s_WhiteButton;
		Row.VSplitLeft(60.0f, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_WhiteButton, "No color", 0, &Button, BUTTONFLAG_LEFT, "All layers white, the tilesets look as they are. The freeze stays as see through as it is.", IGraphics::CORNER_ALL))
			for(SDesignRole &Role : s_aDesignRoles)
				Role.m_Color = ColorRGBA(1.0f, 1.0f, 1.0f, &Role == &s_aDesignRoles[DESIGN_FREEZE] ? Role.m_Color.a : 1.0f);
		Row.VSplitLeft(4.0f, nullptr, &Row);
		static int s_DefaultButton;
		Row.VSplitLeft(60.0f, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DefaultButton, "Default", 0, &Button, BUTTONFLAG_LEFT, "Set all design settings back to the default ones: tilesets, rules, colors, what is on and the blocks option.", IGraphics::CORNER_ALL))
		{
			for(int r = 0; r < (int)std::size(s_aDesignRoles); r++)
			{
				SDesignRole &Role = s_aDesignRoles[r];
				const SDesignRole &Default = s_aDesignRoleDefaults[r];
				str_copy(Role.m_aImage, Default.m_aImage);
				Role.m_Config = Default.m_Config;
				Role.m_Enabled = Default.m_Enabled;
				Role.m_Color = Default.m_Color;
				LoadDesignRules(pEditor, Role);
			}
			s_DesignBlocksRandom = false;
			s_DesignBase = ColorRGBA(0.55f, 0.75f, 0.45f, 1.0f);
			str_copy(s_aDesignStatus, "The default design settings are set.");
		}
	}

	// three slots for the settings: the tilesets, rules, colors and what is on
	{
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		CUIRect Label;
		Row.VSplitLeft(36.0f, &Label, &Row);
		pEditor->Ui()->DoLabel(&Label, "Saves:", 10.0f, TEXTALIGN_ML);
		static int s_SaveNewId;
		static int s_aSlotIds[MAX_DESIGN_SLOTS];
		Row.VSplitLeft(40.0f, &Button, &Row);
		Row.VSplitLeft(4.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_SaveNewId, "Save", 0, &Button, BUTTONFLAG_LEFT, "Save the design settings into a new slot.", IGraphics::CORNER_ALL))
		{
			if(s_NumDesignSlots >= MAX_DESIGN_SLOTS)
				str_format(s_aDesignStatus, sizeof(s_aDesignStatus), "All %d slots are used, delete one with a right click.", MAX_DESIGN_SLOTS);
			else
			{
				SaveDesignSlot(pEditor, s_NumDesignSlots + 1);
				CountDesignSlots(pEditor);
			}
		}
		for(int Slot = 0; Slot < s_NumDesignSlots; Slot++)
		{
			Row.VSplitLeft(24.0f, &Button, &Row);
			Row.VSplitLeft(2.0f, nullptr, &Row);
			char aLabel[4];
			str_format(aLabel, sizeof(aLabel), "%d", Slot + 1);
			const int Clicked = pEditor->DoButton_Ex(&s_aSlotIds[Slot], aLabel, 0, &Button, BUTTONFLAG_LEFT | BUTTONFLAG_RIGHT, "Left click loads these design settings, right click deletes this save.", IGraphics::CORNER_ALL);
			if(Clicked == 1)
				LoadDesignSlot(pEditor, Slot + 1);
			else if(Clicked == 2)
			{
				DeleteDesignSlot(pEditor, Slot + 1);
				break;
			}
		}
	}

	// status
	{
		View.HSplitTop(12.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		pEditor->Ui()->DoLabel(&Row, s_aDesignStatus[0] != '\0' ? s_aDesignStatus : "The layers are made again in the group Design each time.", 9.0f, TEXTALIGN_ML);
	}

	{
		static int s_GenerateButton;
		View.HSplitTop(14.0f, &Row, &View);
		if(pEditor->DoButton_Ex(&s_GenerateButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Make the design layers from the game layer of the whole map.", IGraphics::CORNER_ALL))
			GenerateDesign(pEditor);
	}
	return CUi::POPUP_KEEP_OPEN;
}
