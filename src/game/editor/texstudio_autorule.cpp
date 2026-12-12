// TexStudio: "Autorule" toolbar button. It opens a menu: "New template" makes a group "Autorule" with a template layer:
// the grass_main tiles that grass_main's first 4 automapper configs (Default, Grass, Dirt, Cave) use, each on its own
// place in the image (the user's layout), and an empty layer for your tileset. You draw your tiles on the same places in
// that layer (the template can be moved too), then the next press makes those 4 configs for your tileset: every
// grass_main tile in their rules becomes the tile you drew on its place (editor/automap/<your tileset>.rules, configs
// "Autorule Default" ... or "... 2", 3 for the next set; the configs already there, also DDNet's own, stay) and deletes
// the template layer and the grass_main image (when nothing else uses it). A rule that needs a tile you didn't draw is
// left out. Each config keeps a "# autorule map" line (grass tile -> your tile), so the menu can place a saved set on
// the template again ("Edit": layer "AR edit N", the next press replaces set N) or delete it.

#include "editor.h"

#include "mapitems/image.h"
#include "mapitems/layer_tiles.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/gfx/image_manipulation.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{
constexpr const char *AUTORULE_GROUP = "Autorule";
constexpr const char *AUTORULE_TEMPLATE = "AR template";
constexpr const char *AUTORULE_DRAW = "AR draw"; // older template layer, still read
constexpr const char *AUTORULE_YOURS = "AR yours"; // layer names are 11 characters at most
constexpr const char *AUTORULE_IMAGE = "grass_main";
constexpr const char *AUTORULE_CONFIG = "Autorule";
constexpr int AUTORULE_CONFIGS = 4; // grass_main's first 4 configs: Default, Grass, Dirt, Cave

// the user's layout: these grass_main tiles, each at its place in the image (tile i at column i % 16, row i / 16),
// one tile of room around them; the layers are bigger, so there is free room right of and under them to put tiles
// first and move them to their places
const int s_aTemplateTiles[] = {1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21, 22, 24, 25, 26, 27, 28, 29,
	32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 43, 44, 45, 48, 49, 50, 51, 52, 53, 54, 64, 65, 66, 67, 68, 69, 70, 80, 81, 82,
	83, 84, 85, 86};
constexpr int TEMPLATE_W = 48, TEMPLATE_H = 32;

// deletes the image when no layer uses it any more (the layers' image numbers follow)
void RemoveImageIfUnused(CEditorMap *pMap, const std::shared_ptr<CEditorImage> &pImg)
{
	const auto It = std::find(pMap->m_vpImages.begin(), pMap->m_vpImages.end(), pImg);
	if(It == pMap->m_vpImages.end() || pMap->IsImageUsed((int)(It - pMap->m_vpImages.begin())))
		return;
	const int Deleted = (int)(It - pMap->m_vpImages.begin());
	pMap->m_vpImages.erase(It);
	pMap->ModifyImageIndex([Deleted](int *pIndex) {
		if(*pIndex == Deleted)
			*pIndex = -1;
		else if(*pIndex > Deleted)
			(*pIndex)--;
	});
}

struct SFound
{
	int m_Group = -1;
	std::shared_ptr<CLayerTiles> m_pTemplate, m_pDraw, m_pYours;
	int m_YoursIndex = -1;
};

SFound FindAutorule(CEditorMap *pMap)
{
	SFound Found;
	for(int g = 0; g < (int)pMap->m_vpGroups.size(); g++)
	{
		const auto &pGroup = pMap->m_vpGroups[g];
		if(str_comp(pGroup->m_aName, AUTORULE_GROUP) != 0)
			continue;
		for(int l = 0; l < (int)pGroup->m_vpLayers.size(); l++)
		{
			if(pGroup->m_vpLayers[l]->m_Type != LAYERTYPE_TILES || pGroup->m_vpLayers[l]->IsEntitiesLayer())
				continue;
			auto pTiles = std::static_pointer_cast<CLayerTiles>(pGroup->m_vpLayers[l]);
			if(!str_comp(pTiles->m_aName, AUTORULE_TEMPLATE))
				Found.m_pTemplate = pTiles;
			else if(!str_comp(pTiles->m_aName, AUTORULE_DRAW))
				Found.m_pDraw = pTiles;
			else if(!Found.m_pYours || !str_comp(pTiles->m_aName, AUTORULE_YOURS))
			{
				Found.m_pYours = pTiles;
				Found.m_YoursIndex = l;
			}
		}
		if(Found.m_pTemplate || Found.m_pDraw)
		{
			Found.m_Group = g;
			return Found;
		}
		Found = SFound();
	}
	return Found;
}

struct STile
{
	int m_Index, m_Flags;
};

std::string FlagWords(int Flags)
{
	std::string Words;
	if(Flags & TILEFLAG_XFLIP)
		Words += " XFLIP";
	if(Flags & TILEFLAG_YFLIP)
		Words += " YFLIP";
	if(Flags & TILEFLAG_ROTATE)
		Words += " ROTATE";
	return Words;
}

// one config of grass_main's rules with its tiles swapped for yours; a rule that needs a tile you didn't draw is left
// out (and a "not this tile" check for one is dropped). Counts the rules kept.
std::string ConvertConfig(const std::string &Text, const std::map<int, STile> &Tiles, int *pKept, int *pDropped)
{
	std::istringstream In(Text);
	std::string Line, Out, Rule;
	bool InRule = false, RuleOk = false;
	const auto EndRule = [&]() {
		if(InRule)
		{
			if(RuleOk)
			{
				Out += Rule;
				(*pKept)++;
			}
			else
				(*pDropped)++;
		}
		InRule = false;
		Rule.clear();
	};
	const auto Mapped = [&](int Index, STile *pTile) {
		if(Index <= 0)
		{
			*pTile = {Index, 0};
			return true;
		}
		const auto It = Tiles.find(Index);
		if(It == Tiles.end())
			return false;
		*pTile = It->second;
		return true;
	};
	while(std::getline(In, Line))
	{
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		std::istringstream Words(Line);
		std::vector<std::string> vWords;
		for(std::string Word; Words >> Word;)
			vWords.push_back(Word);
		const std::string First = vWords.empty() ? "" : vWords[0];
		if(First == "Index" && vWords.size() >= 2)
		{
			EndRule();
			InRule = true;
			STile Tile = {0, 0};
			RuleOk = Mapped(std::stoi(vWords[1]), &Tile);
			std::string Flags;
			for(size_t i = 2; i < vWords.size(); i++)
				Flags += " " + vWords[i];
			Rule = "Index " + std::to_string(Tile.m_Index) + (Tile.m_Flags ? FlagWords(Tile.m_Flags) : Flags) + "\n";
		}
		else if(InRule && First == "Pos" && vWords.size() >= 5 && (vWords[3] == "INDEX" || vWords[3] == "NOTINDEX"))
		{
			// "Pos x y INDEX a [flags] OR b [flags] ...": each tile becomes yours (any flags)
			std::string List;
			for(size_t i = 4; i < vWords.size(); i++)
			{
				if(vWords[i] == "OR" || (vWords[i][0] != '-' && (vWords[i][0] < '0' || vWords[i][0] > '9')))
					continue;
				STile Tile = {0, 0};
				if(Mapped(std::stoi(vWords[i]), &Tile))
					List += (List.empty() ? "" : " OR ") + std::to_string(Tile.m_Index);
			}
			if(!List.empty())
				Rule += "Pos " + vWords[1] + " " + vWords[2] + " " + vWords[3] + " " + List + "\n";
			else if(vWords[3] == "INDEX")
				RuleOk = false; // needs a tile that isn't there: the rule can never fit
		}
		else if(InRule && (First == "Pos" || First == "Random" || First == "Modulo" || First == "NoDefaultRule"))
			Rule += Line + "\n";
		else
		{
			EndRule();
			Out += Line + "\n";
		}
	}
	EndRule();
	return Out;
}

std::string ReadText(IStorage *pStorage, const char *pPath)
{
	std::string Text;
	// TYPE_ALL: the user's file, else DDNet's own rules for this tileset
	if(IOHANDLE File = pStorage->OpenFile(pPath, IOFLAG_READ, IStorage::TYPE_ALL))
	{
		char *pText = io_read_all_str(File);
		io_close(File);
		if(pText)
		{
			Text = pText;
			free(pText);
		}
	}
	return Text;
}

struct SConfig
{
	std::string m_Name, m_Text; // m_Text: the lines after [name]
};

// a rules file cut into configs; the lines before the first config go to *pHead
std::vector<SConfig> SplitConfigs(const std::string &Text, std::string *pHead)
{
	std::vector<SConfig> vConfigs;
	std::istringstream In(Text);
	for(std::string Line; std::getline(In, Line);)
	{
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		if(Line.size() > 2 && Line[0] == '[' && Line.back() == ']')
			vConfigs.push_back({Line.substr(1, Line.size() - 2), ""});
		else if(!vConfigs.empty())
			vConfigs.back().m_Text += Line + "\n";
		else if(pHead)
			*pHead += Line + "\n";
	}
	return vConfigs;
}

std::string JoinConfigs(std::string Head, const std::vector<SConfig> &vConfigs)
{
	while(!Head.empty() && (Head.back() == '\n' || Head.back() == ' '))
		Head.pop_back();
	std::string Text = Head;
	for(const SConfig &Config : vConfigs)
	{
		std::string Body = Config.m_Text;
		while(!Body.empty() && (Body.back() == '\n' || Body.back() == ' '))
			Body.pop_back();
		Text += (Text.empty() ? "" : "\n\n") + std::string("[") + Config.m_Name + "]\n" + Body;
	}
	return Text + "\n";
}

// the set a config belongs to: "Autorule Default" = 1, "Autorule Default 3" = 3, not made by Autorule = 0
int SetNumber(const std::string &Name)
{
	const std::string Prefix = std::string(AUTORULE_CONFIG) + " ";
	if(Name.compare(0, Prefix.size(), Prefix) != 0)
		return 0;
	const size_t Space = Name.find(' ', Prefix.size());
	if(Space == std::string::npos)
		return 1;
	const int Number = str_toint(Name.c_str() + Space + 1);
	return Number >= 2 ? Number : 0;
}

std::string ConfigName(const std::string &GrassName, int Set)
{
	return std::string(AUTORULE_CONFIG) + " " + GrassName + (Set > 1 ? " " + std::to_string(Set) : "");
}

// "# autorule map grass:yours:flags ...": which tile of yours each grass_main tile became, to place them again
constexpr const char *MAP_COMMENT = "# autorule map";

std::string MapComment(const std::map<int, STile> &Tiles)
{
	std::string Line = MAP_COMMENT;
	for(const auto &[Grass, Tile] : Tiles)
		Line += " " + std::to_string(Grass) + ":" + std::to_string(Tile.m_Index) + ":" + std::to_string(Tile.m_Flags);
	return Line;
}

bool ReadMapComment(const std::string &Text, std::map<int, STile> *pTiles)
{
	const size_t Start = Text.find(MAP_COMMENT);
	if(Start == std::string::npos)
		return false;
	const size_t End = Text.find('\n', Start);
	std::istringstream Words(Text.substr(Start + str_length(MAP_COMMENT), End == std::string::npos ? std::string::npos : End - Start - str_length(MAP_COMMENT)));
	for(std::string Word; Words >> Word;)
	{
		int Grass = 0, Index = 0, Flags = 0;
		if(sscanf(Word.c_str(), "%d:%d:%d", &Grass, &Index, &Flags) == 3 && Grass > 0 && Index > 0)
			(*pTiles)[Grass] = {Index, Flags};
	}
	return !pTiles->empty();
}

// one saved Autorule set of a tileset
struct SSet
{
	std::string m_Tileset;
	int m_Number = 0;
	int m_Configs = 0;
	bool m_HasMap = false; // older sets have no map comment and can't be placed again
};

std::vector<SSet> ListSets(IStorage *pStorage, const CEditorMap *pMap)
{
	std::vector<SSet> vSets;
	for(const auto &pImg : pMap->m_vpImages)
	{
		if(!str_comp(pImg->m_aName, AUTORULE_IMAGE))
			continue;
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "editor/automap/%s.rules", pImg->m_aName);
		const std::vector<SConfig> vConfigs = SplitConfigs(ReadText(pStorage, aPath), nullptr);
		std::map<int, SSet> Sets;
		for(const SConfig &Config : vConfigs)
		{
			const int Number = SetNumber(Config.m_Name);
			if(!Number)
				continue;
			SSet &Set = Sets[Number];
			Set.m_Tileset = pImg->m_aName;
			Set.m_Number = Number;
			Set.m_Configs++;
			std::map<int, STile> Tiles;
			Set.m_HasMap |= ReadMapComment(Config.m_Text, &Tiles);
		}
		for(const auto &[Number, Set] : Sets)
			vSets.push_back(Set);
	}
	return vSets;
}

std::vector<SSet> s_vPopupSets; // filled when the popup opens
SPopupMenuId s_AutorulePopup;
} // namespace

void CEditor::AutoruleButton(const char *pAction)
{
	CEditorMap *pMap = Map();
	static CUi::SMessagePopupContext s_Message;
	s_Message.DefaultColor(TextRender());
	const auto ShowMessage = [&]() {
		dbg_msg("autorule", "%s", s_Message.m_aMessage);
		Ui()->ShowPopupMessage(Ui()->MouseX(), Ui()->MouseY(), &s_Message);
	};
	SFound Found = FindAutorule(pMap);

	// "edit N TILESET" / "delete N TILESET": a saved set
	int SetNum = 0;
	const char *pTileset = nullptr;
	const bool Edit = str_startswith(pAction, "edit "), Delete = str_startswith(pAction, "delete ");
	if(Edit || Delete)
	{
		const char *p = pAction + (Edit ? 5 : 7);
		SetNum = str_toint(p);
		while(*p && *p != ' ')
			p++;
		pTileset = *p ? p + 1 : "";
	}
	int TilesetImage = -1;
	if(pTileset)
		for(int i = 0; i < (int)pMap->m_vpImages.size(); i++)
			if(!str_comp(pMap->m_vpImages[i]->m_aName, pTileset))
				TilesetImage = i;
	if((Edit || Delete) && (TilesetImage < 0 || SetNum < 1))
	{
		str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: no tileset \"%s\" in this map.", pTileset ? pTileset : "");
		ShowMessage();
		return;
	}

	if(Delete)
	{
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "editor/automap/%s.rules", pTileset);
		std::string Head;
		std::vector<SConfig> vConfigs = SplitConfigs(ReadText(Storage(), aPath), &Head);
		std::vector<int> vRemoved; // config numbers, for the layers that use them
		std::vector<SConfig> vKept;
		for(int i = 0; i < (int)vConfigs.size(); i++)
		{
			if(SetNumber(vConfigs[i].m_Name) == SetNum)
				vRemoved.push_back(i);
			else
				vKept.push_back(vConfigs[i]);
		}
		if(vRemoved.empty())
		{
			str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: %s has no Autorule set %d.", pTileset, SetNum);
			ShowMessage();
			return;
		}
		const std::string Text = JoinConfigs(Head, vKept);
		IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
		if(!File)
		{
			str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: could not write %s.", aPath);
			ShowMessage();
			return;
		}
		io_write(File, Text.c_str(), Text.size());
		io_close(File);
		const auto &pImg = pMap->m_vpImages[TilesetImage];
		pImg->m_Automapper.Unload();
		pImg->m_Automapper.Load(pImg->m_aName);
		// layers of this tileset keep pointing at the same configs (a removed one = none)
		for(const auto &pGroup : pMap->m_vpGroups)
			for(const auto &pLayer : pGroup->m_vpLayers)
			{
				if(pLayer->m_Type != LAYERTYPE_TILES)
					continue;
				auto pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
				if(pTiles->m_Image != TilesetImage || pTiles->m_AutomapperConfig < 0)
					continue;
				const int Config = pTiles->m_AutomapperConfig;
				if(std::find(vRemoved.begin(), vRemoved.end(), Config) != vRemoved.end())
					pTiles->m_AutomapperConfig = -1;
				else
					pTiles->m_AutomapperConfig -= (int)std::count_if(vRemoved.begin(), vRemoved.end(), [Config](int r) { return r < Config; });
			}
		pMap->OnModify();
		str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: set %d of %s deleted (%d configs).", SetNum, pTileset, (int)vRemoved.size());
		ShowMessage();
		return;
	}

	if(!Found.m_pTemplate && !Found.m_pDraw && !str_comp(pAction, "press"))
	{
		// no template yet: the menu (new template, or edit / delete a saved set)
		s_vPopupSets = ListSets(Storage(), pMap);
		const float Height = 62.0f + (s_vPopupSets.empty() ? 14.0f : 16.0f * std::min((int)s_vPopupSets.size(), 12));
		Ui()->DoPopupMenu(&s_AutorulePopup, Ui()->MouseX(), Ui()->MouseY(), 300.0f, Height, this, PopupAutorule);
		return;
	}

	if((Found.m_pTemplate || Found.m_pDraw) && str_comp(pAction, "press"))
	{
		str_copy(s_Message.m_aMessage, "Autorule: the map has an Autorule group already. Press Autorule to make its rules, or delete the group first.");
		ShowMessage();
		return;
	}
	if(!Found.m_pTemplate && !Found.m_pDraw)
	{
		// "new" or "edit": the template and the layer for your tiles
		std::map<int, STile> EditTiles;
		if(Edit)
		{
			char aPath[IO_MAX_PATH_LENGTH];
			str_format(aPath, sizeof(aPath), "editor/automap/%s.rules", pTileset);
			for(const SConfig &Config : SplitConfigs(ReadText(Storage(), aPath), nullptr))
				if(SetNumber(Config.m_Name) == SetNum && ReadMapComment(Config.m_Text, &EditTiles))
					break;
			if(EditTiles.empty())
			{
				str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: set %d of %s was made before TexStudio saved where its tiles go, so it can't be placed again. Make it new (and delete the old one).", SetNum, pTileset);
				ShowMessage();
				return;
			}
		}
		int Image = -1;
		for(int i = 0; i < (int)pMap->m_vpImages.size(); i++)
			if(!str_comp(pMap->m_vpImages[i]->m_aName, AUTORULE_IMAGE))
				Image = i;
		if(Image < 0)
		{
			if(pMap->m_vpImages.size() >= MAX_MAPIMAGES)
			{
				str_copy(s_Message.m_aMessage, "Autorule: the map has the most images it can have, grass_main can't be added.");
				ShowMessage();
				return;
			}
			CImageInfo ImgInfo;
			if(!Graphics()->LoadPng(ImgInfo, "mapres/grass_main.png", IStorage::TYPE_ALL))
			{
				str_copy(s_Message.m_aMessage, "Autorule: mapres/grass_main.png could not be loaded.");
				ShowMessage();
				return;
			}
			const std::shared_ptr<CEditorImage> pTilesetImg = TilesetImage >= 0 ? pMap->m_vpImages[TilesetImage] : nullptr;
			auto pImg = std::make_shared<CEditorImage>(pMap);
			*pImg = std::move(ImgInfo);
			pImg->m_External = true;
			ConvertToRgba(*pImg);
			DilateImage(*pImg);
			pImg->m_Texture = Graphics()->LoadTextureRaw(*pImg, Graphics()->TextureLoadFlags(), "grass_main");
			str_copy(pImg->m_aName, AUTORULE_IMAGE);
			pImg->m_Automapper.Load(pImg->m_aName);
			pMap->m_vpImages.push_back(pImg);
			pMap->SortImages(); // image numbers can change
			Image = (int)(std::find(pMap->m_vpImages.begin(), pMap->m_vpImages.end(), pImg) - pMap->m_vpImages.begin());
			if(pTilesetImg)
				TilesetImage = (int)(std::find(pMap->m_vpImages.begin(), pMap->m_vpImages.end(), pTilesetImg) - pMap->m_vpImages.begin());
		}
		auto pGroup = pMap->NewGroup();
		str_copy(pGroup->m_aName, AUTORULE_GROUP);
		auto pTemplate = std::make_shared<CLayerTiles>(pMap, TEMPLATE_W, TEMPLATE_H);
		str_copy(pTemplate->m_aName, AUTORULE_TEMPLATE);
		pTemplate->m_Image = Image;
		auto pYours = std::make_shared<CLayerTiles>(pMap, TEMPLATE_W, TEMPLATE_H);
		for(int Tile : s_aTemplateTiles)
		{
			const int Place = (Tile / 16 + 1) * TEMPLATE_W + Tile % 16 + 1;
			pTemplate->m_pTiles[Place].m_Index = Tile;
			const auto It = EditTiles.find(Tile);
			if(It != EditTiles.end())
			{
				pYours->m_pTiles[Place].m_Index = It->second.m_Index;
				pYours->m_pTiles[Place].m_Flags = It->second.m_Flags;
			}
		}
		const int Places = (int)std::size(s_aTemplateTiles);
		pGroup->AddLayer(pTemplate);
		// "AR edit N": the second press replaces set N instead of adding a new one
		if(Edit)
		{
			str_format(pYours->m_aName, sizeof(pYours->m_aName), "AR edit %d", SetNum);
			pYours->m_Image = TilesetImage;
		}
		else
			str_copy(pYours->m_aName, AUTORULE_YOURS);
		pGroup->AddLayer(pYours);
		pMap->m_SelectedGroup = (int)pMap->m_vpGroups.size() - 1;
		pMap->SelectLayer(1, pMap->m_SelectedGroup);
		pMap->m_EditorHistory.Clear();
		pMap->OnModify();
		if(Edit)
			str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: set %d of %s placed in group \"Autorule\" (layer \"%s\"), its tiles on their grass_main places. Move, change or erase tiles, then press Autorule again: set %d is made again from them (its configs are replaced).", SetNum, pTileset, pYours->m_aName, SetNum);
		else
			str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: group \"Autorule\" made (top left of the map). Pick your tileset for layer \"AR yours\" (its image) and draw your tiles on the %d grass_main places of \"AR template\" (laid out like the grass_main image). Then press Autorule again: grass_main's Default, Grass, Dirt and Cave rules are made for your tiles. A rule that needs a place you left empty is left out.", Places);
		ShowMessage();
		return;
	}

	// second press: the rules
	if(!Found.m_pYours || Found.m_pYours->m_Image < 0 || Found.m_pYours->m_Image >= (int)pMap->m_vpImages.size())
	{
		str_copy(s_Message.m_aMessage, "Autorule: pick your tileset (image) for layer \"AR yours\" in the Autorule group and draw your tiles there first.");
		ShowMessage();
		return;
	}
	// copies, not references: the image list changes below
	const std::shared_ptr<CLayerTiles> pTemplate = Found.m_pTemplate, pDraw = Found.m_pDraw, pYours = Found.m_pYours;
	const std::shared_ptr<CEditorImage> pYourImage = pMap->m_vpImages[pYours->m_Image];
	if(!str_comp(pYourImage->m_aName, AUTORULE_IMAGE))
	{
		str_copy(s_Message.m_aMessage, "Autorule: layer \"AR yours\" uses grass_main; pick your own tileset for it.");
		ShowMessage();
		return;
	}
	const int EditSet = str_startswith(pYours->m_aName, "AR edit ") ? std::max(str_toint(pYours->m_aName + 8), 0) : 0;
	// your tile for each grass_main tile: the tile you drew on its place in the template (the first place counts)
	std::map<int, STile> Tiles;
	for(const auto &pLayer : {pTemplate, pDraw})
	{
		if(!pLayer)
			continue;
		for(int y = 0; y < pLayer->m_Height; y++)
			for(int x = 0; x < pLayer->m_Width; x++)
			{
				const int Grass = pLayer->m_pTiles[y * pLayer->m_Width + x].m_Index;
				if(Grass == 0 || Tiles.count(Grass) || x >= pYours->m_Width || y >= pYours->m_Height)
					continue;
				const CTile &Yours = pYours->m_pTiles[y * pYours->m_Width + x];
				if(Yours.m_Index != 0)
					Tiles[Grass] = {Yours.m_Index, Yours.m_Flags & (TILEFLAG_XFLIP | TILEFLAG_YFLIP | TILEFLAG_ROTATE)};
			}
	}
	if(Tiles.empty())
	{
		str_copy(s_Message.m_aMessage, "Autorule: no tiles of yours on the template places yet.");
		ShowMessage();
		return;
	}
	// grass_main's rules, cut into configs
	std::vector<SConfig> vGrassConfigs = SplitConfigs(ReadText(Storage(), "editor/automap/grass_main.rules"), nullptr);
	if(vGrassConfigs.empty())
	{
		str_copy(s_Message.m_aMessage, "Autorule: editor/automap/grass_main.rules could not be read.");
		ShowMessage();
		return;
	}
	if((int)vGrassConfigs.size() > AUTORULE_CONFIGS)
		vGrassConfigs.resize(AUTORULE_CONFIGS);

	// into editor/automap/<tileset>.rules: the configs in it stay; a new set gets the first free number ([Autorule
	// Default], then [Autorule Default 2] ...), an edited set replaces its configs where they are
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "editor/automap/%s.rules", pYourImage->m_aName);
	std::string Head;
	std::vector<SConfig> vConfigs = SplitConfigs(ReadText(Storage(), aPath), &Head);
	int Set = EditSet;
	if(!Set)
	{
		Set = 1;
		while(std::any_of(vConfigs.begin(), vConfigs.end(), [Set](const SConfig &Config) { return SetNumber(Config.m_Name) == Set; }))
			Set++;
	}
	const std::string Comment = MapComment(Tiles);
	std::string Names;
	int Kept = 0, Dropped = 0;
	for(const SConfig &Grass : vGrassConfigs)
	{
		const std::string Name = ConfigName(Grass.m_Name, Set);
		const std::string Body = "# made by TexStudio Autorule from grass_main's [" + Grass.m_Name + "]\n" + Comment + "\n" + ConvertConfig(Grass.m_Text, Tiles, &Kept, &Dropped);
		const auto It = std::find_if(vConfigs.begin(), vConfigs.end(), [&Name](const SConfig &Config) { return Config.m_Name == Name; });
		if(It != vConfigs.end())
			It->m_Text = Body;
		else
			vConfigs.push_back({Name, Body});
		Names += (Names.empty() ? "\"" : ", \"") + Name + "\"";
	}
	const std::string Text = JoinConfigs(Head, vConfigs);
	Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	Storage()->CreateFolder("editor/automap", IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: could not write %s.", aPath);
		ShowMessage();
		return;
	}
	io_write(File, Text.c_str(), Text.size());
	io_close(File);
	pYourImage->m_Automapper.Unload();
	pYourImage->m_Automapper.Load(pYourImage->m_aName);

	// the template layers and grass_main go (grass_main stays when another layer uses it)
	std::vector<std::shared_ptr<CEditorImage>> vpGrass;
	auto &vpLayers = pMap->m_vpGroups[Found.m_Group]->m_vpLayers;
	for(const auto &pLayer : {pTemplate, pDraw})
	{
		if(!pLayer)
			continue;
		if(pLayer->m_Image >= 0 && pLayer->m_Image < (int)pMap->m_vpImages.size() && !str_comp(pMap->m_vpImages[pLayer->m_Image]->m_aName, AUTORULE_IMAGE))
			vpGrass.push_back(pMap->m_vpImages[pLayer->m_Image]);
		const auto It = std::find(vpLayers.begin(), vpLayers.end(), pLayer);
		if(It != vpLayers.end())
			vpLayers.erase(It);
	}
	pMap->SelectGameLayer();
	for(const auto &pGrass : vpGrass)
		RemoveImageIfUnused(pMap, pGrass);
	pMap->m_EditorHistory.Clear();
	pMap->OnModify();

	char aSaved[IO_MAX_PATH_LENGTH];
	Storage()->GetCompletePath(IStorage::TYPE_SAVE, aPath, aSaved, sizeof(aSaved));
	str_format(s_Message.m_aMessage, sizeof(s_Message.m_aMessage), "Autorule: configs %s for %s %s in %s (%d rules, %d tiles of yours).%s The template layer and grass_main are deleted.",
		Names.c_str(), pYourImage->m_aName, EditSet ? "replaced" : "saved", aSaved, Kept, (int)Tiles.size(),
		Dropped ? (" " + std::to_string(Dropped) + " rules left out: they need places you left empty.").c_str() : "");
	ShowMessage();
}

CUi::EPopupMenuFunctionResult CEditor::PopupAutorule(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	static CUi::SConfirmPopupContext s_Confirm;
	static std::string s_Delete; // the set waiting for Yes
	CUIRect Row;
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Autorule", 10.0f, TEXTALIGN_ML);
	View.HSplitTop(4.0f, nullptr, &View);
	View.HSplitTop(14.0f, &Row, &View);
	static int s_NewButton = 0;
	if(pEditor->DoButton_Editor(&s_NewButton, "New template", 0, &Row, BUTTONFLAG_LEFT, "Group \"Autorule\" with the grass_main template and an empty layer for your tiles."))
	{
		str_copy(g_Config.m_EdAutoruleRun, "new");
		return CUi::POPUP_CLOSE_CURRENT;
	}
	View.HSplitTop(6.0f, nullptr, &View);
	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, s_vPopupSets.empty() ? "No saved Autorule sets for the tilesets of this map." : "Saved sets (tilesets of this map):", 9.0f, TEXTALIGN_ML);
	View.HSplitTop(2.0f, nullptr, &View);
	static std::vector<int> s_vEditButtons, s_vDeleteButtons;
	s_vEditButtons.resize(s_vPopupSets.size());
	s_vDeleteButtons.resize(s_vPopupSets.size());
	for(int i = 0; i < (int)s_vPopupSets.size() && i < 12; i++)
	{
		const SSet &Set = s_vPopupSets[i];
		CUIRect Label, EditButton, DeleteButton;
		View.HSplitTop(14.0f, &Row, &View);
		View.HSplitTop(2.0f, nullptr, &View);
		Row.VSplitRight(50.0f, &Row, &DeleteButton);
		Row.VSplitRight(4.0f, &Row, nullptr);
		Row.VSplitRight(50.0f, &Label, &EditButton);
		char aLabel[160];
		str_format(aLabel, sizeof(aLabel), "%s  set %d (%d configs)", Set.m_Tileset.c_str(), Set.m_Number, Set.m_Configs);
		pEditor->Ui()->DoLabel(&Label, aLabel, 9.0f, TEXTALIGN_ML);
		char aAction[160];
		if(pEditor->DoButton_Editor(&s_vEditButtons[i], "Edit", Set.m_HasMap ? 0 : -1, &EditButton, BUTTONFLAG_LEFT, Set.m_HasMap ? "Place this set's tiles on the template again, to change them; the second press replaces the set." : "Made before TexStudio saved where its tiles go: can't be placed again.") && Set.m_HasMap)
		{
			str_format(aAction, sizeof(aAction), "edit %d %s", Set.m_Number, Set.m_Tileset.c_str());
			str_copy(g_Config.m_EdAutoruleRun, aAction);
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Editor(&s_vDeleteButtons[i], "Delete", 0, &DeleteButton, BUTTONFLAG_LEFT, "Delete this set's configs from the tileset's rules file."))
		{
			str_format(aAction, sizeof(aAction), "delete %d %s", Set.m_Number, Set.m_Tileset.c_str());
			s_Delete = aAction;
			s_Confirm.Reset();
			s_Confirm.YesNoButtons();
			str_format(s_Confirm.m_aMessage, sizeof(s_Confirm.m_aMessage), "Delete Autorule set %d of %s (%d configs)? Layers that use them get no config.", Set.m_Number, Set.m_Tileset.c_str(), Set.m_Configs);
			pEditor->Ui()->ShowPopupConfirm(DeleteButton.x + DeleteButton.w, DeleteButton.y, &s_Confirm);
		}
	}
	if(s_Confirm.m_Result == CUi::SConfirmPopupContext::CONFIRMED)
		str_copy(g_Config.m_EdAutoruleRun, s_Delete.c_str());
	if(s_Confirm.m_Result != CUi::SConfirmPopupContext::UNSET)
	{
		s_Confirm.Reset();
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}
