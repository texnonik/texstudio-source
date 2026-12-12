// Generates gores parts in the areas selected with the doodad area selection.
// One winding way from the start to the finish through all of them, closed all around, styled like the maps 002 and 0033:
// solid walls to hook with one freeze layer on them, floors without freeze split it into parts.
// Only game layer tiles are placed.

#include "editor.h"
#include "editor_actions.h"

#include "mapitems/layer_front.h"
#include "mapitems/layer_tele.h"

#include <base/io.h>
#include <base/math.h>
#include <base/str.h>

#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/mapitems.h>

#include <base/time.h>

#include <algorithm>
#include <array>
#include <string>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace
{
struct SGoresSettings
{
	int m_Parts = 5;
	int m_Difficulty = 5;
	int m_DiffCurve = 5;
	bool m_Unhook = true;
	bool m_Solo = false;
	bool m_SecondWay = false;
	int m_Blocks2 = 4;
	int m_Blocks3 = 3;
	int m_Shapes = 3;
	int m_Structures = 3;
	int m_FreezeVar = 3;
	int m_ThinWalls = 3;
	int m_HookLines = 3;
	int m_FloorMode = 0; // what the floors of freeze are: 0 freeze, 1 tele back to the start of the part, 2 checkpoint tele
	int m_Variety = 7; // how different the parts are from each other: 0 all one style, 10 each part its own
	int m_Creativity = 5; // more shapes, pillars and hook lines instead of plain blocks (5 = as set)
	int m_Quality = 2; // 1 + this many ways are made, the one closest to the settings is kept
};

SGoresSettings s_GoresSettings;
// the tele tiles of the last generation (type and number per cell), placed on the tele layer
std::vector<unsigned char> s_vGenTeleType, s_vGenTeleNum;
std::vector<vec2> s_vGoresWay; // the middle of the generated way (box tiles), for showing the route
char s_aGoresStatus[160] = "";
// the seed of the last generation; with "Keep" the next one uses it again (the same way with the same settings)
unsigned s_GoresSeed = 1;
bool s_GoresKeepSeed = false;
char s_aGoresRules[256] = ""; // what "Rules from a map" measured

// styles: whole sets of the gameplay numbers at once (parts and floors stay)
struct SGoresStyle
{
	const char *m_pName;
	const char *m_pTip;
	int m_Difficulty, m_DiffCurve, m_Unhook, m_Blocks2, m_Blocks3, m_Shapes, m_Structures, m_ThinWalls, m_FreezeVar, m_HookLines;
};
const SGoresStyle s_aGoresStyles[] = {
	{"Easy", "Wide air, few blocks, thin freeze, no unhook.", 3, 3, 0, 3, 2, 2, 2, 1, 2, 2},
	{"Normal", "Medium air and blocks, some unhook.", 5, 5, 1, 4, 3, 3, 3, 3, 3, 3},
	{"Hard", "Narrow air, many blocks and freeze lines, thick freeze.", 8, 6, 1, 6, 5, 5, 4, 6, 6, 6},
	{"Fast", "An open way with few things in it, to fly through.", 4, 2, 0, 1, 1, 1, 1, 1, 1, 1},
	{"Creative", "Many shapes, pillars and hook lines, the difficulty goes up and down a lot.", 6, 8, 1, 6, 6, 8, 7, 7, 7, 7},
	{"Tight", "Very little air, thin walls, few big things.", 9, 4, 1, 3, 2, 3, 2, 6, 4, 4},
};

void ApplyGoresStyle(const SGoresStyle &Style)
{
	SGoresSettings &S = s_GoresSettings;
	S.m_Difficulty = Style.m_Difficulty;
	S.m_DiffCurve = Style.m_DiffCurve;
	S.m_Unhook = Style.m_Unhook != 0;
	S.m_Blocks2 = Style.m_Blocks2;
	S.m_Blocks3 = Style.m_Blocks3;
	S.m_Shapes = Style.m_Shapes;
	S.m_Structures = Style.m_Structures;
	S.m_ThinWalls = Style.m_ThinWalls;
	S.m_FreezeVar = Style.m_FreezeVar;
	S.m_HookLines = Style.m_HookLines;
	str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "Style %s set, Generate makes the parts with it", Style.m_pName);
}

// measures a map's game layer and sets the gores numbers to match it: the air between the freeze (difficulty), how
// thick the freeze is (freeze variation), unhook, floating blocks by size, pillars and freeze lines (as many per way
// length as the map has). Parts, floors, solo and the 2nd way stay.
bool MeasureGoresRules(const std::vector<int> &vGame, int W, int H, SGoresSettings &S, char *pReport, int ReportSize)
{
	if(W <= 0 || H <= 0 || (int)vGame.size() < W * H)
		return false;
	const auto &&Solid = [&](int x, int y) { const int t = vGame[(size_t)y * W + x]; return t == TILE_SOLID || t == TILE_NOHOOK; };
	const auto &&Freeze = [&](int x, int y) { const int t = vGame[(size_t)y * W + x]; return t == TILE_FREEZE || t == TILE_DFREEZE; };
	const auto &&Air = [&](int x, int y) { return !Solid(x, y) && !Freeze(x, y); };
	const auto &&In = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H; };

	// the air across the way: for each air cell the shorter of its row and column run of air, between other tiles
	std::vector<int> vAir;
	int AirCells = 0;
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			if(!Air(x, y))
				continue;
			int l = x, r = x, u = y, d = y;
			while(l > 0 && Air(l - 1, y) && x - l < 40)
				l--;
			while(r < W - 1 && Air(r + 1, y) && r - x < 40)
				r++;
			while(u > 0 && Air(x, u - 1) && y - u < 40)
				u--;
			while(d < H - 1 && Air(x, d + 1) && d - y < 40)
				d++;
			const bool BoundH = l > 0 && r < W - 1 && r - l + 1 <= 30, BoundV = u > 0 && d < H - 1 && d - u + 1 <= 30;
			if(!BoundH && !BoundV)
				continue; // open space around the map
			AirCells++;
			vAir.push_back(std::min(BoundH ? r - l + 1 : 99, BoundV ? d - u + 1 : 99));
		}
	if(AirCells < 50)
	{
		str_copy(pReport, "Too little gameplay found (no game layer with air between blocks and freeze).", ReportSize);
		return false;
	}
	std::nth_element(vAir.begin(), vAir.begin() + vAir.size() / 2, vAir.end());
	const int MedAir = vAir[vAir.size() / 2];

	// freeze thickness: from each freeze cell on a wall, how far the freeze goes away from the wall
	std::vector<int> vThick;
	int FreezeCells = 0, SurfaceSolid = 0, SurfaceUnhook = 0;
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			if(Freeze(x, y))
			{
				FreezeCells++;
				const int aDx[4] = {1, -1, 0, 0}, aDy[4] = {0, 0, 1, -1};
				for(int k = 0; k < 4; k++)
					if(In(x - aDx[k], y - aDy[k]) && Solid(x - aDx[k], y - aDy[k]))
					{
						int n = 0;
						while(In(x + aDx[k] * n, y + aDy[k] * n) && Freeze(x + aDx[k] * n, y + aDy[k] * n) && n < 10)
							n++;
						vThick.push_back(n);
						break;
					}
			}
			else if(Solid(x, y))
			{
				bool Surface = false;
				for(int k = 0; k < 4 && !Surface; k++)
				{
					const int nx = x + (k == 0) - (k == 1), ny = y + (k == 2) - (k == 3);
					Surface = In(nx, ny) && !Solid(nx, ny);
				}
				if(Surface)
				{
					SurfaceSolid++;
					SurfaceUnhook += vGame[(size_t)y * W + x] == TILE_NOHOOK;
				}
			}
		}
	// the average: most freeze is 1 thick, the variation is how often it is thicker
	double Thick = 1.0;
	if(!vThick.empty())
	{
		Thick = 0.0;
		for(int t : vThick)
			Thick += t;
		Thick /= vThick.size();
	}

	// pieces: solid pieces not touching the map edge (floating blocks, shapes, pillars) and freeze pieces not on a wall
	int Blocks2 = 0, Blocks3 = 0, Shapes = 0, Pillars = 0, Lines = 0;
	std::vector<int> vSeen((size_t)W * H, 0);
	std::vector<ivec2> vStack;
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			const bool IsSolid = Solid(x, y), IsFreeze = Freeze(x, y);
			if(vSeen[(size_t)y * W + x] || (!IsSolid && !IsFreeze))
				continue;
			int Size = 0, X0 = x, X1 = x, Y0 = y, Y1 = y;
			bool Edge = false, OnWall = false;
			vStack.assign(1, ivec2(x, y));
			vSeen[(size_t)y * W + x] = 1;
			while(!vStack.empty() && Size < 5000)
			{
				const ivec2 c = vStack.back();
				vStack.pop_back();
				Size++;
				X0 = std::min(X0, c.x);
				X1 = std::max(X1, c.x);
				Y0 = std::min(Y0, c.y);
				Y1 = std::max(Y1, c.y);
				Edge |= c.x == 0 || c.y == 0 || c.x == W - 1 || c.y == H - 1;
				for(int k = 0; k < 4; k++)
				{
					const int nx = c.x + (k == 0) - (k == 1), ny = c.y + (k == 2) - (k == 3);
					if(!In(nx, ny))
						continue;
					if(IsFreeze && Solid(nx, ny))
						OnWall = true;
					const bool Same = IsSolid ? Solid(nx, ny) : Freeze(nx, ny);
					if(Same && !vSeen[(size_t)ny * W + nx])
					{
						vSeen[(size_t)ny * W + nx] = 1;
						vStack.push_back(ivec2(nx, ny));
					}
				}
			}
			if(Edge || Size >= 5000)
				continue;
			if(IsSolid)
			{
				if(Size <= 4)
					Blocks2++;
				else if(Size <= 9)
					Blocks3++;
				else if(Size <= 60)
					Shapes++;
				else if(Size <= 400)
					Pillars++;
			}
			else if(!OnWall && (X1 - X0 == 0 || Y1 - Y0 == 0) && Size >= 3)
				Lines++;
		}
	// the numbers are "how many on the whole way": as many per air as the map has, for a way like the generated ones
	const auto &&Amount = [&](int Count) { return std::clamp((int)std::lround(Count * 3000.0 / AirCells), 0, 30); };
	S.m_Difficulty = std::clamp(10 - MedAir, 1, 10);
	S.m_FreezeVar = std::clamp((int)std::lround((Thick - 1.0) * 4.0), 0, 10); // a generated variation 3 measures about 1.7
	const int UnhookShare = SurfaceSolid > 0 ? SurfaceUnhook * 100 / SurfaceSolid : 0;
	S.m_Unhook = UnhookShare >= 5;
	S.m_Blocks2 = Amount(Blocks2);
	S.m_Blocks3 = Amount(Blocks3);
	S.m_Shapes = Amount(Shapes);
	S.m_Structures = Amount(Pillars);
	S.m_ThinWalls = Amount(Lines);
	str_format(pReport, ReportSize, "Air %d -> difficulty %d, freeze %.1f thick -> variation %d, unhook %d%% -> %s, blocks 2x2 %d, 3x3 %d, shapes %d, pillars %d, freeze lines %d.",
		MedAir, S.m_Difficulty, Thick, S.m_FreezeVar, UnhookShare, S.m_Unhook ? "on" : "off", S.m_Blocks2, S.m_Blocks3, S.m_Shapes, S.m_Structures, S.m_ThinWalls);
	return true;
}

// the settings stay for the next start; presets are named sets of all the settings (like the race parts presets)
const char *const GORES_SETTINGS_FILE = "editor/gores_parts.cfg";
struct SGoresPreset
{
	std::string m_Name;
	SGoresSettings m_Settings;
};
std::vector<SGoresPreset> s_vGoresPresets;
bool s_GoresStartPreset = false; // the window starts with the first preset (else the settings used last)
bool s_GoresSettingsLoaded = false;

void GoresSettingsToLine(const SGoresSettings &S, char *pBuf, int Size)
{
	str_format(pBuf, Size, "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d", S.m_Parts, S.m_Difficulty, S.m_DiffCurve, (int)S.m_Unhook, (int)S.m_Solo, (int)S.m_SecondWay, S.m_Blocks2, S.m_Blocks3, S.m_Shapes, S.m_Structures, S.m_FreezeVar, S.m_ThinWalls, S.m_HookLines, S.m_FloorMode, S.m_Variety, S.m_Creativity, S.m_Quality);
}

bool GoresSettingsFromLine(const char *pLine, SGoresSettings &S)
{
	int a[17];
	const int Num = sscanf(pLine, "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &a[10], &a[11], &a[12], &a[13], &a[14], &a[15], &a[16]);
	if(Num < 12)
		return false;
	const SGoresSettings Defaults;
	S.m_Variety = Num >= 15 ? std::clamp(a[14], 0, 10) : Defaults.m_Variety;
	S.m_Creativity = Num >= 16 ? std::clamp(a[15], 0, 10) : Defaults.m_Creativity;
	S.m_Quality = Num >= 17 ? std::clamp(a[16], 0, 10) : Defaults.m_Quality;
	S.m_FloorMode = Num >= 14 ? std::clamp(a[13], 0, 2) : 0;
	S.m_HookLines = Num >= 13 ? a[12] : SGoresSettings().m_HookLines; // older files have no hook lines
	S.m_Parts = a[0];
	S.m_Difficulty = a[1];
	S.m_DiffCurve = a[2];
	S.m_Unhook = a[3] != 0;
	S.m_Solo = a[4] != 0;
	S.m_SecondWay = a[5] != 0;
	S.m_Blocks2 = a[6];
	S.m_Blocks3 = a[7];
	S.m_Shapes = a[8];
	S.m_Structures = a[9];
	S.m_FreezeVar = a[10];
	S.m_ThinWalls = a[11];
	return true;
}

void LoadGoresSettings(IStorage *pStorage)
{
	s_GoresSettingsLoaded = true;
	char *pFile = pStorage->ReadFileStr(GORES_SETTINGS_FILE, IStorage::TYPE_SAVE);
	if(pFile == nullptr)
		return;
	char *pLine = pFile;
	while(pLine && *pLine)
	{
		char *pEnd = (char *)str_find(pLine, "\n");
		if(pEnd)
			*pEnd = '\0';
		int Slot = -1;
		if(str_startswith(pLine, "current "))
			GoresSettingsFromLine(pLine + 8, s_GoresSettings);
		else if(str_startswith(pLine, "start_preset "))
			s_GoresStartPreset = str_toint(pLine + 13) != 0;
		else if(str_startswith(pLine, "preset "))
		{
			// "preset <values> :<name>"
			SGoresPreset Preset;
			const char *pName = str_find(pLine, " :");
			Preset.m_Name = pName ? pName + 2 : "Preset";
			if(GoresSettingsFromLine(pLine + 7, Preset.m_Settings))
				s_vGoresPresets.push_back(Preset);
		}
		else if(sscanf(pLine, "slot %d", &Slot) == 1 && Slot >= 1)
		{
			// the numbered saves of before become presets
			const char *pValues = str_find(pLine + 5, " ");
			SGoresPreset Preset;
			char aName[32];
			str_format(aName, sizeof(aName), "Save %d", Slot);
			Preset.m_Name = aName;
			if(pValues && GoresSettingsFromLine(pValues + 1, Preset.m_Settings))
				s_vGoresPresets.push_back(Preset);
		}
		pLine = pEnd ? pEnd + 1 : nullptr;
	}
	free(pFile);
	if(s_GoresStartPreset && !s_vGoresPresets.empty())
		s_GoresSettings = s_vGoresPresets[0].m_Settings;
}

void SaveGoresSettings(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	IOHANDLE File = pStorage->OpenFile(GORES_SETTINGS_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	char aValues[160], aLine[256];
	GoresSettingsToLine(s_GoresSettings, aValues, sizeof(aValues));
	str_format(aLine, sizeof(aLine), "current %s\nstart_preset %d\n", aValues, s_GoresStartPreset ? 1 : 0);
	io_write(File, aLine, str_length(aLine));
	for(const SGoresPreset &Preset : s_vGoresPresets)
	{
		GoresSettingsToLine(Preset.m_Settings, aValues, sizeof(aValues));
		str_format(aLine, sizeof(aLine), "preset %s :%s\n", aValues, Preset.m_Name.c_str());
		io_write(File, aLine, str_length(aLine));
	}
	io_close(File);
}

bool SameGoresSettings(const SGoresSettings &A, const SGoresSettings &B)
{
	char aA[160], aB[160];
	GoresSettingsToLine(A, aA, sizeof(aA));
	GoresSettingsToLine(B, aB, sizeof(aB));
	return str_comp(aA, aB) == 0;
}
}

// Fills vTiles (W*H game tiles) with one winding way through all the selected areas, from the start to the finish
// at the two ends of the selection that are furthest apart. Its walls are solid to hook with one freeze layer on them
// and air between, less air when harder. Floors without freeze to stand on split it into parts, between them the way
// is a hook part with freeze-wrapped blocks, shapes and pillars in it, as many as set. The difficulty curve makes it
// harder and easier by turns, the freeze variation adds thicker freeze and freeze lumps where the way is wide.
// Optionally every part gets a second way, shorter but narrower and with walls mostly not to hook.
// vMask marks the selected cells, vWrite gets the cells to place: the selected ones. With drawn ways in vvDrawn,
// the way follows the first one and the others are second ways, vMask is then a band around them.
static bool GenerateGoresParts(const SGoresSettings &Settings, int W, int H, const std::vector<bool> &vMask, std::mt19937 &Rng, std::vector<unsigned char> &vTiles, std::vector<bool> &vWrite, int &Parts, char *pError, int ErrorSize, const std::vector<std::vector<int>> &vvDrawn = {})
{
	const auto &&Rand = [&](int Lo, int Hi) {
		return std::uniform_int_distribution<int>(Lo, std::max(Lo, Hi))(Rng);
	};
	const auto &&RandF = [&](float Lo, float Hi) {
		return std::uniform_real_distribution<float>(Lo, std::max(Lo, Hi))(Rng);
	};
	const int Difficulty = std::clamp(Settings.m_Difficulty, 1, 10);
	// the way winds the same on every difficulty, the difficulty curve makes it harder and easier along the way
	const int Curves = 5;
	const float Amp = std::clamp(Settings.m_DiffCurve, 0, 10) * 0.4f;
	if(W < 8 || H < 6)
	{
		str_copy(pError, "The area needs at least 8x6 blocks.", ErrorSize);
		return false;
	}

	// air between the freeze layers: 9 on the easiest, 1 on the hardest, like the maps 002 and 0033
	const int Air = std::max(1, 10 - Difficulty);
	const int TubeW = Air + 2;
	const float TubeR = TubeW * 0.5f;
	// how far the way swings to the sides, the grid leaves room for it and a wall between the ways
	const float Dev = 1.0f + Curves * 0.4f;
	const int AirMax = std::clamp((int)std::ceil(10 - Difficulty + Amp), 1, 9);
	const int Cs = std::max(AirMax + 6 + 2 * (int)std::ceil(Dev), 12);

	// how far every cell is from the edge of the selection
	std::vector<int> vEdge((size_t)W * H, -1);
	{
		std::vector<int> vQueue;
		for(int Cell = 0; Cell < W * H; Cell++)
			if(!vMask[Cell])
			{
				vEdge[Cell] = 0;
				vQueue.push_back(Cell);
			}
		for(int Cell = 0; Cell < W * H; Cell++)
		{
			const int x = Cell % W, y = Cell / W;
			if(vEdge[Cell] < 0 && (x == 0 || y == 0 || x == W - 1 || y == H - 1))
			{
				vEdge[Cell] = 1;
				vQueue.push_back(Cell);
			}
		}
		for(size_t q = 0; q < vQueue.size(); q++)
		{
			const int x = vQueue[q] % W, y = vQueue[q] / W;
			for(int Dy = -1; Dy <= 1; Dy++)
				for(int Dx = -1; Dx <= 1; Dx++)
				{
					const int Nx = x + Dx, Ny = y + Dy;
					if(Nx >= 0 && Ny >= 0 && Nx < W && Ny < H && vEdge[Ny * W + Nx] < 0)
					{
						vEdge[Ny * W + Nx] = vEdge[vQueue[q]] + 1;
						vQueue.push_back(Ny * W + Nx);
					}
				}
		}
	}

	// a grid of squares, a square is used when the middle of it is selected, wide enough for the way;
	// placed so the most of them fit
	std::vector<int> vSum((size_t)(W + 1) * (H + 1), 0);
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
			vSum[(y + 1) * (W + 1) + x + 1] = vSum[y * (W + 1) + x + 1] + vSum[(y + 1) * (W + 1) + x] - vSum[y * (W + 1) + x] + (vMask[y * W + x] ? 1 : 0);
	const auto &&RectSelected = [&](int X0, int Y0, int X1, int Y1) {
		if(X0 < 0 || Y0 < 0 || X1 >= W || Y1 >= H)
			return false;
		return vSum[(Y1 + 1) * (W + 1) + X1 + 1] - vSum[Y0 * (W + 1) + X1 + 1] - vSum[(Y1 + 1) * (W + 1) + X0] + vSum[Y0 * (W + 1) + X0] == (X1 - X0 + 1) * (Y1 - Y0 + 1);
	};
	const int CoreH = (int)std::ceil(TubeR) + 1;
	const auto &&Core = [&](float Cx, float Cy, int &X0, int &Y0, int &X1, int &Y1) {
		X0 = (int)std::floor(Cx) - CoreH;
		Y0 = (int)std::floor(Cy) - CoreH;
		X1 = (int)std::ceil(Cx) + CoreH;
		Y1 = (int)std::ceil(Cy) + CoreH;
	};
	// a drawn way: the way follows it instead of a way through the grid of the selection,
	// the other drawn lines are second ways from the floor where they start to the floor where they end
	const bool PathMode = !vvDrawn.empty() && vvDrawn[0].size() >= 2;
	struct SLink
	{
		int m_A, m_B;
		float m_Radius = 1.5f;
		std::vector<int> m_vPath;
	};
	std::vector<SLink> vLinks;
	std::vector<int> vPath, vPathLink;
	std::vector<float> vCX, vCY, vDrawX, vDrawY, vDrawS;
	float DrawSp = 1.0f;
	bool Separated = false;
	int Ox = 0, Oy = 0, Cols = 1, Rows = 0, Best = -1;
	if(!PathMode)
	{
		std::vector<bool> vValid;
		for(int Try = 0; Try < 16; Try++)
		{
			const int TryOx = Try == 0 ? 0 : -Rand(0, Cs - 1), TryOy = Try == 0 ? 0 : -Rand(0, Cs - 1);
			const int TryCols = (W - TryOx + Cs - 1) / Cs, TryRows = (H - TryOy + Cs - 1) / Cs;
			std::vector<bool> vTry((size_t)TryCols * TryRows, false);
			int Count = 0;
			for(int r = 0; r < TryRows; r++)
				for(int c = 0; c < TryCols; c++)
				{
					int X0, Y0, X1, Y1;
					Core(TryOx + c * Cs + (Cs - 1) * 0.5f, TryOy + r * Cs + (Cs - 1) * 0.5f, X0, Y0, X1, Y1);
					if(RectSelected(X0, Y0, X1, Y1))
					{
						vTry[r * TryCols + c] = true;
						Count++;
					}
				}
			if(Count > Best)
			{
				Best = Count;
				Ox = TryOx;
				Oy = TryOy;
				Cols = TryCols;
				Rows = TryRows;
				vValid = vTry;
			}
		}
		if(Best <= 0)
		{
			str_copy(pError, "The selected areas are too thin, select wider areas or make it easier.", ErrorSize);
			return false;
		}
		const int N = Cols * Rows;
		const auto &&CenterX = [&](int Square) { return Ox + (Square % Cols) * Cs + (Cs - 1) * 0.5f; };
		const auto &&CenterY = [&](int Square) { return Oy + (Square / Cols) * Cs + (Cs - 1) * 0.5f; };
		std::vector<int> vSquare((size_t)W * H, -1);
		for(int Square = 0; Square < N; Square++)
		{
			if(!vValid[Square])
				continue;
			int X0, Y0, X1, Y1;
			Core(CenterX(Square), CenterY(Square), X0, Y0, X1, Y1);
			for(int y = Y0; y <= Y1; y++)
				for(int x = X0; x <= X1; x++)
					vSquare[y * W + x] = Square;
		}
		// the way between two squares next to each other fits when the strip between their middles is selected
		const auto &&Joins = [&](int A, int B) {
			int X0, Y0, X1, Y1, X2, Y2, X3, Y3;
			Core(CenterX(A), CenterY(A), X0, Y0, X1, Y1);
			Core(CenterX(B), CenterY(B), X2, Y2, X3, Y3);
			return RectSelected(std::min(X0, X2), std::min(Y0, Y2), std::max(X1, X3), std::max(Y1, Y3));
		};
		// squares next to each other are joined, squares apart through the selection between them
		struct SNb
		{
			int m_Square, m_Link;
		};
		std::vector<std::vector<SNb>> vAdj(N);
		for(int Square = 0; Square < N; Square++)
		{
			if(!vValid[Square])
				continue;
			const int c = Square % Cols, r = Square / Cols;
			if(c + 1 < Cols && vValid[Square + 1] && Joins(Square, Square + 1))
			{
				vAdj[Square].push_back({Square + 1, -1});
				vAdj[Square + 1].push_back({Square, -1});
			}
			if(r + 1 < Rows && vValid[Square + Cols] && Joins(Square, Square + Cols))
			{
				vAdj[Square].push_back({Square + Cols, -1});
				vAdj[Square + Cols].push_back({Square, -1});
			}
		}
		std::vector<int> vComp(N, -1);
		int Main = -1;
		const int LinkNeed = (int)std::ceil(TubeR) + 2;
		while(true)
		{
			std::fill(vComp.begin(), vComp.end(), -1);
			int NumComp = 0, MainSize = 0;
			for(int Square = 0; Square < N; Square++)
			{
				if(!vValid[Square] || vComp[Square] >= 0)
					continue;
				std::vector<int> vQueue{Square};
				vComp[Square] = NumComp;
				for(size_t q = 0; q < vQueue.size(); q++)
					for(const SNb &Nb : vAdj[vQueue[q]])
						if(vComp[Nb.m_Square] < 0)
						{
							vComp[Nb.m_Square] = NumComp;
							vQueue.push_back(Nb.m_Square);
						}
				if((int)vQueue.size() > MainSize)
				{
					MainSize = (int)vQueue.size();
					Main = NumComp;
				}
				NumComp++;
			}
			if(NumComp <= 1)
				break;
			// from the biggest piece through the selection to the nearest square of another piece,
			// through a thin neck too: then the way there is narrower, it always keeps at least one air between the freeze
			SLink Link;
			int Found = -1, FoundFrom = -1;
			std::vector<int> vPrev;
			for(int Need = LinkNeed; Need >= 3 && Found < 0; Need--)
			{
				vPrev.assign((size_t)W * H, -2);
				std::vector<int> vQueue;
				for(int Cell = 0; Cell < W * H; Cell++)
					if(vSquare[Cell] >= 0 && vComp[vSquare[Cell]] == Main)
					{
						vPrev[Cell] = -1;
						vQueue.push_back(Cell);
					}
				for(size_t q = 0; q < vQueue.size() && Found < 0; q++)
				{
					const int Cell = vQueue[q], x = Cell % W, y = Cell / W;
					const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
					for(const int Nb : aNb)
					{
						if(Nb < 0 || vPrev[Nb] != -2)
							continue;
						if(vSquare[Nb] >= 0)
						{
							if(vComp[vSquare[Nb]] != Main && vSquare[Cell] < 0)
							{
								Found = Nb;
								FoundFrom = Cell;
								break;
							}
							continue;
						}
						if(vEdge[Nb] < Need)
							continue;
						vPrev[Nb] = Cell;
						vQueue.push_back(Nb);
					}
				}
				Link.m_Radius = std::max(1.5f, std::min(TubeR, Need - 1.5f));
			}
			if(Found < 0)
				break;
			int Cell = FoundFrom;
			while(vSquare[Cell] < 0)
			{
				Link.m_vPath.push_back(Cell);
				Cell = vPrev[Cell];
			}
			std::reverse(Link.m_vPath.begin(), Link.m_vPath.end());
			Link.m_A = vSquare[Cell];
			Link.m_B = vSquare[Found];
			vAdj[Link.m_A].push_back({Link.m_B, (int)vLinks.size()});
			vAdj[Link.m_B].push_back({Link.m_A, (int)vLinks.size()});
			vLinks.push_back(Link);
		}
		for(int Square = 0; Square < N; Square++)
			if(vValid[Square] && vComp[Square] != Main)
				Separated = true;

		// the start and the finish are the two ends of the selection furthest apart
		// measured along the selection, so a longer selection at the end moves the finish there
		const auto &&Furthest = [&](int From) {
			std::vector<int> vDist(N, -1);
			std::vector<std::pair<int, int>> vHeap{{0, From}};
			int Far = From;
			while(!vHeap.empty())
			{
				std::pop_heap(vHeap.begin(), vHeap.end(), std::greater<>());
				const auto [Dist, Square] = vHeap.back();
				vHeap.pop_back();
				if(vDist[Square] >= 0)
					continue;
				vDist[Square] = Dist;
				if(Dist > vDist[Far])
					Far = Square;
				for(const SNb &Nb : vAdj[Square])
					if(vDist[Nb.m_Square] < 0)
					{
						vHeap.push_back({Dist + Cs + (Nb.m_Link >= 0 ? (int)vLinks[Nb.m_Link].m_vPath.size() : 0), Nb.m_Square});
						std::push_heap(vHeap.begin(), vHeap.end(), std::greater<>());
					}
			}
			return Far;
		};
		int Any = 0;
		while(!vValid[Any] || vComp[Any] != Main)
			Any++;
		const int EndA = Furthest(Any), EndB = Furthest(EndA);
		if(EndA == EndB)
		{
			str_copy(pError, "The selected area is too small, select more or make it easier.", ErrorSize);
			return false;
		}
		const bool AFirst = CenterX(EndA) + CenterY(EndA) <= CenterX(EndB) + CenterY(EndB);
		const int Start = AFirst ? EndA : EndB, Finish = AFirst ? EndB : EndA;

		// the way through all the squares: it keeps the finish reachable and leaves no squares behind when it can,
		// it goes straight for a while and then turns, left and right by turns, more often with more curves
		std::vector<bool> vVisited(N, false);
		vPath.assign(1, Start);
		std::vector<int> vSeen(N, 0), vQueue;
		vVisited[Start] = true;
		int Stamp = 0, DirX = 0, DirY = 0, Run = 0, Turn = Rand(0, 1) ? 1 : -1;
		const int MaxRun = std::max(1, 5 - Curves / 3);
		int RunLen = Rand(1, MaxRun);
		const auto &&Reach = [&](int From, bool &ReachFinish) {
			Stamp++;
			vQueue.assign(1, From);
			vSeen[From] = Stamp;
			ReachFinish = false;
			for(size_t q = 0; q < vQueue.size(); q++)
			{
				ReachFinish |= vQueue[q] == Finish;
				for(const SNb &Nb : vAdj[vQueue[q]])
					if(!vVisited[Nb.m_Square] && vSeen[Nb.m_Square] != Stamp)
					{
						vSeen[Nb.m_Square] = Stamp;
						vQueue.push_back(Nb.m_Square);
					}
			}
			return (int)vQueue.size();
		};
		while(vPath.back() != Finish)
		{
			const int Cur = vPath.back();
			int MaxReach = -1;
			std::vector<int> vReach(vAdj[Cur].size(), -1);
			for(size_t i = 0; i < vAdj[Cur].size(); i++)
			{
				const int Nb = vAdj[Cur][i].m_Square;
				if(vVisited[Nb] || Nb == Finish)
					continue;
				// the squares still joined to the finish after this one, the others would be left behind
				vVisited[Nb] = true;
				bool ReachFinish = false;
				const int Joined = Reach(Finish, ReachFinish);
				vVisited[Nb] = false;
				// the finish has to be reachable from the next square
				bool Ok = false;
				for(const SNb &Next : vAdj[Nb])
					Ok |= vSeen[Next.m_Square] == Stamp;
				if(!Ok)
					continue;
				vReach[i] = Joined;
				MaxReach = std::max(MaxReach, vReach[i]);
			}
			int Pick = -1, PickScore = 0, PickDx = 0, PickDy = 0;
			for(size_t i = 0; i < vAdj[Cur].size(); i++)
			{
				const int Nb = vAdj[Cur][i].m_Square;
				if(vReach[i] < 0)
					continue;
				const float Fx = CenterX(Nb) - CenterX(Cur), Fy = CenterY(Nb) - CenterY(Cur);
				const int Dx = std::abs(Fx) >= std::abs(Fy) ? (Fx > 0 ? 1 : -1) : 0, Dy = Dx == 0 ? (Fy > 0 ? 1 : -1) : 0;
				int Free = 0;
				for(const SNb &Next : vAdj[Nb])
					Free += !vVisited[Next.m_Square];
				int Score = -1000 * (MaxReach - vReach[i]) - 2 * Free + Rand(0, 2);
				const bool Straight = Dx == DirX && Dy == DirY;
				const int Side = DirX * Dy - DirY * Dx;
				if(Run < RunLen)
					Score += Straight ? 10 : 0;
				else if(Side == Turn)
					Score += 10;
				else if(Side != 0)
					Score += 5;
				if(Pick < 0 || Score > PickScore)
				{
					Pick = (int)i;
					PickScore = Score;
					PickDx = Dx;
					PickDy = Dy;
				}
			}
			if(Pick < 0)
			{
				// only the finish is left next to it
				for(size_t i = 0; i < vAdj[Cur].size() && Pick < 0; i++)
					if(vAdj[Cur][i].m_Square == Finish)
						Pick = (int)i;
				if(Pick < 0)
					break;
			}
			if(PickDx == DirX && PickDy == DirY)
				Run++;
			else
			{
				const int Side = DirX * PickDy - DirY * PickDx;
				Turn = Side != 0 ? -Side : Turn;
				Run = 0;
				RunLen = Rand(1, MaxRun);
			}
			DirX = PickDx;
			DirY = PickDy;
			vPath.push_back(vAdj[Cur][Pick].m_Square);
			vPathLink.push_back(vAdj[Cur][Pick].m_Link);
			vVisited[vPath.back()] = true;
		}
		for(const int Square : vPath)
		{
			vCX.push_back(CenterX(Square));
			vCY.push_back(CenterY(Square));
		}
	}
	else
	{
		// the drawn cells a little smoothed, the points of the way along them as far apart as the squares
		// smoothed twice so the corners of the drawing become curves, then a slight random wobble to the sides
		const std::vector<int> &vMain = vvDrawn[0];
		const int K = (int)vMain.size();
		std::vector<float> vRawX(K), vRawY(K);
		for(int k = 0; k < K; k++)
		{
			vRawX[k] = (float)(vMain[k] % W);
			vRawY[k] = (float)(vMain[k] / W);
		}
		for(int Pass = 0; Pass < 2; Pass++)
		{
			std::vector<float> vSmX(K), vSmY(K);
			for(int k = 0; k < K; k++)
			{
				const int Win = std::min({5, k, K - 1 - k});
				float Sx = 0.0f, Sy = 0.0f;
				for(int j = k - Win; j <= k + Win; j++)
				{
					Sx += vRawX[j];
					Sy += vRawY[j];
				}
				vSmX[k] = Sx / (2 * Win + 1);
				vSmY[k] = Sy / (2 * Win + 1);
			}
			vRawX.swap(vSmX);
			vRawY.swap(vSmY);
		}
		const float WobbleA = RandF(0.6f, 1.4f), WobbleB = RandF(0.3f, 0.8f), Wave1 = RandF(14.0f, 26.0f), Wave2 = RandF(6.0f, 11.0f), Ph1 = RandF(0.0f, 6.28f), Ph2 = RandF(0.0f, 6.28f);
		float Along = 0.0f;
		for(int k = 0; k < K; k++)
		{
			const int k0 = std::max(0, k - 2), k1 = std::min(K - 1, k + 2);
			float Tx = vRawX[k1] - vRawX[k0], Ty = vRawY[k1] - vRawY[k0];
			const float Len = std::hypot(Tx, Ty);
			if(k > 0)
				Along += std::hypot(vRawX[k] - vRawX[k - 1], vRawY[k] - vRawY[k - 1]);
			float Side = 0.0f;
			if(Len > 0.01f)
			{
				Tx /= Len;
				Ty /= Len;
				// no wobble at the start and the finish
				const float Fade = std::clamp(std::min(k, K - 1 - k) / 8.0f, 0.0f, 1.0f);
				Side = Fade * (WobbleA * std::sin(Along * 6.28f / Wave1 + Ph1) + WobbleB * std::sin(Along * 6.28f / Wave2 + Ph2));
			}
			vDrawX.push_back(vRawX[k] - Ty * Side);
			vDrawY.push_back(vRawY[k] + Tx * Side);
			vDrawS.push_back(k == 0 ? 0.0f : vDrawS.back() + std::hypot(vDrawX[k] - vDrawX[k - 1], vDrawY[k] - vDrawY[k - 1]));
		}
		if(vDrawS.back() < 2.0f * Cs)
		{
			str_format(pError, ErrorSize, "Draw a longer way, at least %d blocks on this difficulty.", 2 * Cs);
			return false;
		}
		const int Pts = std::max(2, (int)std::lround(vDrawS.back() / Cs) + 1);
		DrawSp = std::max(vDrawS.back(), 1.0f) / (Pts - 1);
		size_t k = 0;
		for(int i = 0; i < Pts; i++)
		{
			while(k + 1 < vDrawS.size() && vDrawS[k] < i * DrawSp)
				k++;
			vCX.push_back(vDrawX[k]);
			vCY.push_back(vDrawY[k]);
			vPath.push_back(i);
			if(i > 0)
				vPathLink.push_back(-1);
		}
	}
	const int L = (int)vPath.size();
	if(L < 2)
	{
		str_copy(pError, "The selected area is too small, select more or make it easier.", ErrorSize);
		return false;
	}

	// the floors to stand on: at the start and between the parts
	Parts = std::clamp(Settings.m_Parts, 1, L - 1);
	std::vector<int> vRooms, vRoomAt(L, -1);
	for(int p = 0; p < Parts; p++)
		vRooms.push_back((int)std::lround((double)p * (L - 1) / Parts));
	vRooms.push_back(L - 1);
	// with the second way the next floor goes where the way comes back next to the last one, so the second way
	// can cut through the wall between them while the way goes around
	if(Settings.m_SecondWay && !PathMode)
	{
		const int Len = std::max(3, (L - 1) / Parts), MinLen = std::max(3, Len / 2);
		for(int p = 1; p < Parts; p++)
		{
			const int Prev = vRooms[p - 1];
			const int Lo = Prev + MinLen, Hi = std::min(Prev + Len * 2, L - 1 - (Parts - p) * MinLen);
			int BestB = -1, BestScore = 0;
			for(int b = Lo; b <= Hi; b++)
			{
				const int Dx = std::abs(vPath[b] % Cols - vPath[Prev] % Cols), Dy = std::abs(vPath[b] / Cols - vPath[Prev] / Cols);
				if(Dx > 1 || Dy > 1)
					continue;
				const int Score = 100 - std::abs(b - Prev - Len) * 4 + Rand(0, 20);
				if(BestB < 0 || Score > BestScore)
				{
					BestB = b;
					BestScore = Score;
				}
			}
			if(BestB < 0)
				continue;
			vRooms[p] = BestB;
			for(int q = p + 1; q < Parts; q++)
				vRooms[q] = BestB + (int)std::lround((double)(q - p) * (L - 1 - BestB) / (Parts - p));
		}
	}
	// on a drawn way the drawn second ways start and end on floors, the other floors fill the longest stretches
	std::vector<std::pair<int, int>> vDrawnPairs;
	if(PathMode)
	{
		const auto &&Nearest = [&](int Cell) {
			size_t BestK = 0;
			float BestD = -1.0f;
			for(size_t k = 0; k < vDrawX.size(); k++)
			{
				const float D = std::hypot(vDrawX[k] - Cell % W, vDrawY[k] - Cell / W);
				if(BestD < 0.0f || D < BestD)
				{
					BestD = D;
					BestK = k;
				}
			}
			return std::clamp((int)std::lround(vDrawS[BestK] / DrawSp), 0, L - 1);
		};
		std::vector<int> vForced{0, L - 1};
		for(size_t d = 1; d < vvDrawn.size(); d++)
		{
			int a = vvDrawn[d].size() >= 2 ? Nearest(vvDrawn[d].front()) : 0, b = vvDrawn[d].size() >= 2 ? Nearest(vvDrawn[d].back()) : 0;
			if(a > b)
				std::swap(a, b);
			if(b - a < 2)
			{
				vDrawnPairs.emplace_back(-1, -1);
				continue;
			}
			vForced.push_back(a);
			vForced.push_back(b);
			vDrawnPairs.emplace_back(a, b);
		}
		std::sort(vForced.begin(), vForced.end());
		vForced.erase(std::unique(vForced.begin(), vForced.end()), vForced.end());
		while((int)vForced.size() < std::max(Settings.m_Parts, 1) + 1)
		{
			size_t Gap = 0;
			for(size_t g = 1; g + 1 < vForced.size() + 1; g++)
				if(vForced[g] - vForced[g - 1] > vForced[Gap + 1] - vForced[Gap])
					Gap = g - 1;
			if(vForced[Gap + 1] - vForced[Gap] < 2)
				break;
			vForced.insert(vForced.begin() + Gap + 1, (vForced[Gap] + vForced[Gap + 1]) / 2);
		}
		vRooms = vForced;
		Parts = (int)vRooms.size() - 1;
	}
	for(int r = 0; r < (int)vRooms.size(); r++)
		vRoomAt[vRooms[r]] = r;

	// every part its own style so they are not alike: how much the way swings, harder or easier,
	// which hook blocks it has most of and how much freeze variation
	std::vector<int> vPartOf(L, Parts - 1), vPartSwings(Parts), vPartPref(Parts);
	std::vector<float> vPartSwing(Parts), vPartFreeze(Parts), vPartBias(Parts);
	for(int p = 0; p < Parts; p++)
	{
		for(int i = vRooms[p]; i < vRooms[p + 1]; i++)
			vPartOf[i] = p;
		const float aSwing[3] = {0.3f, 0.7f, 1.0f}, aFreeze[3] = {0.3f, 1.0f, 1.8f};
		// Variety: 0 = every part the middle style (one look for the whole way), 10 = each part fully its own
		const float Var = std::clamp(Settings.m_Variety, 0, 10) / 10.0f;
		vPartSwing[p] = 0.7f + (aSwing[Rand(0, 2)] - 0.7f) * Var;
		vPartSwings[p] = Var < 0.3f ? 1 : Rand(1, 2);
		vPartFreeze[p] = 1.0f + (aFreeze[Rand(0, 2)] - 1.0f) * Var;
		vPartBias[p] = RandF(-0.5f, 0.5f) * Var;
		vPartPref[p] = Rand(0, 5);
		if(Var < 0.3f && p > 0)
			vPartPref[p] = vPartPref[0]; // the same hook blocks everywhere
		else if(p > 0 && vPartPref[p] == vPartPref[p - 1])
			vPartPref[p] = (vPartPref[p] + Rand(1, 5)) % 6;
	}
	const auto &&Px = [&](int i) { return vCX[i]; };
	const auto &&Py = [&](int i) { return vCY[i]; };

	// the difficulty curve: harder and easier stretches by turns, the harder ones narrower with more freeze and more hooks
	std::vector<float> vOff(L, 0.0f);
	if(Amp > 0.0f)
	{
		int SignD = Rand(0, 1) ? 1 : -1;
		for(int i = 0; i < L;)
		{
			const int Len = Rand(2, 4);
			const float Mag = RandF(0.5f, 1.0f) * Amp;
			for(int k = 0; k < Len && i < L; k++)
				vOff[i++] = SignD * Mag * std::sin(3.14159f * (k + 0.5f) / Len);
			SignD = -SignD;
		}
		for(int i = 0; i < L; i++)
			vOff[i] = std::clamp(vOff[i] + vPartBias[vPartOf[i]] * Amp, -Amp, Amp);
	}
	const auto &&LocalR = [&](int Seg, float X, float Y) {
		float Off = vOff[Seg];
		if(Seg + 1 < L)
		{
			const float Dx = Px(Seg + 1) - Px(Seg), Dy = Py(Seg + 1) - Py(Seg);
			const float t = std::clamp(((X - Px(Seg)) * Dx + (Y - Py(Seg)) * Dy) / std::max(1.0f, Dx * Dx + Dy * Dy), 0.0f, 1.0f);
			Off += (vOff[Seg + 1] - Off) * t;
		}
		return (std::clamp(10.0f - Difficulty - Off, 1.0f, 9.0f) + 2.0f) * 0.5f;
	};

	struct SSample
	{
		float m_X, m_Y;
		int m_Seg;
		float m_R;
	};
	std::vector<SSample> vSamples;
	if(PathMode)
	{
		for(size_t k = 0; k < vDrawX.size(); k++)
		{
			const int Seg = std::clamp((int)(vDrawS[k] / DrawSp), 0, L - 2);
			vSamples.push_back({vDrawX[k], vDrawY[k], Seg, LocalR(Seg, vDrawX[k], vDrawY[k])});
		}
	}
	else
	{
		// the curve through the squares, swinging left and right between them
		struct SPoint
		{
			float m_X, m_Y;
			int m_Seg;
			bool m_Mid, m_Long;
		};
		std::vector<SPoint> vPoints;
		int Sign = Rand(0, 1) ? 1 : -1;
		for(int i = 0; i < L; i++)
		{
			vPoints.push_back({Px(i), Py(i), i, false, false});
			if(i == L - 1)
				break;
			const int Link = vPathLink[i];
			if(Link < 0)
			{
				const int Swings = vPartSwings[vPartOf[i]];
				const float Dx = (Px(i + 1) - Px(i)) / Cs, Dy = (Py(i + 1) - Py(i)) / Cs;
				for(int k = 0; k < Swings; k++)
				{
					const float t = (k + 1.0f) / (Swings + 1.0f);
					Sign = Rand(0, 3) == 0 ? Sign : -Sign;
					const float Off = Sign * Dev * vPartSwing[vPartOf[i]] * RandF(0.4f, 1.0f);
					vPoints.push_back({Px(i) + (Px(i + 1) - Px(i)) * t - Dy * Off, Py(i) + (Py(i + 1) - Py(i)) * t + Dx * Off, i, true, false});
				}
			}
			else
			{
				const std::vector<int> &vWay = vLinks[Link].m_vPath;
				const bool Forward = vLinks[Link].m_A == vPath[i];
				for(int k = 0; k < (int)vWay.size(); k += 3)
				{
					const int Cell = vWay[Forward ? k : vWay.size() - 1 - k];
					vPoints.push_back({(float)(Cell % W), (float)(Cell / W), i, true, true});
				}
			}
		}
		for(int j = 0; j + 1 < (int)vPoints.size(); j++)
		{
			const SPoint &P0 = vPoints[std::max(j - 1, 0)], &P1 = vPoints[j], &P2 = vPoints[j + 1], &P3 = vPoints[std::min(j + 2, (int)vPoints.size() - 1)];
			const int Seg = P1.m_Mid ? P1.m_Seg : P2.m_Seg;
			const bool Long = P1.m_Long || P2.m_Long;
			const int Steps = std::max(1, (int)std::ceil(std::hypot(P2.m_X - P1.m_X, P2.m_Y - P1.m_Y) / 0.3f));
			for(int s = 0; s < Steps; s++)
			{
				const float t = (float)s / Steps, t2 = t * t, t3 = t2 * t;
				float X = 0.5f * (2 * P1.m_X + (P2.m_X - P0.m_X) * t + (2 * P0.m_X - 5 * P1.m_X + 4 * P2.m_X - P3.m_X) * t2 + (3 * P1.m_X - P0.m_X - 3 * P2.m_X + P3.m_X) * t3);
				float Y = 0.5f * (2 * P1.m_Y + (P2.m_Y - P0.m_Y) * t + (2 * P0.m_Y - 5 * P1.m_Y + 4 * P2.m_Y - P3.m_Y) * t2 + (3 * P1.m_Y - P0.m_Y - 3 * P2.m_Y + P3.m_Y) * t3);
				if(!Long && Seg + 1 < L)
				{
					// never further to the side than the grid leaves room for
					X = std::clamp(X, std::min(Px(Seg), Px(Seg + 1)) - Dev, std::max(Px(Seg), Px(Seg + 1)) + Dev);
					Y = std::clamp(Y, std::min(Py(Seg), Py(Seg + 1)) - Dev, std::max(Py(Seg), Py(Seg + 1)) + Dev);
					// and less where the selection is thin: back toward the straight line between the squares
					const float Bx = Px(Seg) == Px(Seg + 1) ? Px(Seg) : X, By = Py(Seg) == Py(Seg + 1) ? Py(Seg) : Y;
					for(int Pull = 0; Pull < 16; Pull++)
					{
						const int Rx = std::clamp((int)std::lround(X), 0, W - 1), Ry = std::clamp((int)std::lround(Y), 0, H - 1);
						if(vEdge[Ry * W + Rx] >= CoreH + 1)
							break;
						X += (Bx - X) * 0.25f;
						Y += (By - Y) * 0.25f;
					}
				}
				vSamples.push_back({X, Y, Seg, Long ? vLinks[vPathLink[Seg]].m_Radius : LocalR(Seg, X, Y)});
			}
		}
		vSamples.push_back({vPoints.back().m_X, vPoints.back().m_Y, L - 1, TubeR});
	}
	// the way's middle line, shown on the map after generating (ed_show_gen_route)
	s_vGoresWay.clear();
	for(const SSample &Sample : vSamples)
		s_vGoresWay.push_back(vec2(Sample.m_X, Sample.m_Y));
	// on a slant the freeze of both walls meets in a narrow way, so a slanted stretch is a bit wider: always at least
	// one air between the freeze, two side by side on a diagonal so the tee gets through the steps
	for(size_t i = 0; i < vSamples.size(); i++)
	{
		const SSample &A = vSamples[i > 1 ? i - 2 : 0], &B = vSamples[std::min(i + 2, vSamples.size() - 1)];
		const float Tx = B.m_X - A.m_X, Ty = B.m_Y - A.m_Y, Len2 = Tx * Tx + Ty * Ty;
		if(Len2 > 0.0001f)
			vSamples[i].m_R = std::max(vSamples[i].m_R, 1.6f + 1.2f * std::abs(Tx * Ty) / Len2);
	}

	// carve the way, nothing next to the edge of the selection so the walls stay closed
	vTiles.assign((size_t)W * H, TILE_SOLID);
	std::vector<int> vOwner((size_t)W * H, -1), vRoomOf((size_t)W * H, -1);
	// a solid block always stays between the way and its other stretches, so freeze never joins them; also where the way
	// loops back over itself within one segment (how far along the way each cell was carved tells the stretches apart)
	std::vector<float> vArc((size_t)W * H, -1.0f);
	float CurArc = -1.0f, CurGap = 0.0f;
	const auto &&Foreign = [&](int x, int y, int Owner) {
		if(Owner < 0)
			return false;
		for(int Dy = -1; Dy <= 1; Dy++)
			for(int Dx = -1; Dx <= 1; Dx++)
			{
				const int Nx = x + Dx, Ny = y + Dy;
				if(Nx < 0 || Ny < 0 || Nx >= W || Ny >= H)
					continue;
				const int Nb = Ny * W + Nx;
				if(vOwner[Nb] >= 0 && std::abs(vOwner[Nb] - Owner) >= 2)
					return true;
				if(CurArc >= 0.0f && vArc[Nb] >= 0.0f && std::abs(vArc[Nb] - CurArc) > CurGap)
					return true;
			}
		return false;
	};
	const auto &&Disc = [&](float X, float Y, float R, int Owner) {
		for(int y = (int)std::floor(Y - R); y <= (int)std::ceil(Y + R); y++)
			for(int x = (int)std::floor(X - R); x <= (int)std::ceil(X + R); x++)
			{
				if(x < 0 || y < 0 || x >= W || y >= H || vEdge[y * W + x] < 2 || (x - X) * (x - X) + (y - Y) * (y - Y) > R * R + 0.01f || Foreign(x, y, Owner))
					continue;
				vTiles[y * W + x] = TILE_AIR;
				if(vOwner[y * W + x] < 0)
					vOwner[y * W + x] = Owner;
				if(CurArc >= 0.0f && vArc[y * W + x] < 0.0f)
					vArc[y * W + x] = CurArc;
			}
	};
	{
		float Arc = 0.0f;
		for(size_t k = 0; k < vSamples.size(); k++)
		{
			if(k > 0)
				Arc += std::hypot(vSamples[k].m_X - vSamples[k - 1].m_X, vSamples[k].m_Y - vSamples[k - 1].m_Y);
			// cells of the same stretch are at most about half a turn around the disc apart along the way
			CurArc = Arc;
			CurGap = 7.0f * vSamples[k].m_R + 4.0f;
			Disc(vSamples[k].m_X, vSamples[k].m_Y, vSamples[k].m_R, vSamples[k].m_Seg);
		}
		CurArc = -1.0f;
	}

	// hook parts: blocks and shapes wrapped in freeze with air all around them, as many as asked for on the whole way
	// and more of them in the harder stretches, and structures like in 007: pillars from a wall that the way goes around
	struct SBlock
	{
		std::vector<int> m_vCells;
		// 0: solid, 1: solid that can not be hooked, 2: only freeze
		int m_Kind = 0;
	};
	std::vector<SBlock> vBlocks;
	{
		struct SSpot
		{
			float m_X, m_Y;
			int m_Seg, m_DirX, m_DirY;
			float m_Weight;
		};
		const auto &&Sgn = [](float v) { return v > 0.5f ? 1 : v < -0.5f ? -1 : 0; };
		std::vector<SSpot> vSpots;
		for(int i = 1; i + 1 < L; i++)
		{
			if(vPathLink[i - 1] >= 0 || vPathLink[i] >= 0 || vRoomAt[i] >= 0)
				continue;
			const float Dx = Px(i + 1) - Px(i - 1), Dy = Py(i + 1) - Py(i - 1);
			const bool Straight = std::abs(Dx) < 0.5f || std::abs(Dy) < 0.5f;
			vSpots.push_back({Px(i), Py(i), i, Straight ? Sgn(Dx) : 0, Straight ? Sgn(Dy) : 0, vOff[i] + RandF(0.0f, 2.0f)});
			if(vRoomAt[i + 1] < 0)
				vSpots.push_back({(Px(i) + Px(i + 1)) * 0.5f, (Py(i) + Py(i + 1)) * 0.5f, i, Sgn(Px(i + 1) - Px(i)), Sgn(Py(i + 1) - Py(i)), (vOff[i] + vOff[i + 1]) * 0.5f + RandF(0.0f, 2.0f)});
		}
		std::stable_sort(vSpots.begin(), vSpots.end(), [](const SSpot &a, const SSpot &b) { return a.m_Weight > b.m_Weight; });
		std::vector<int> vItems;
		vItems.insert(vItems.end(), std::clamp(Settings.m_Blocks2, 0, 100), 0);
		vItems.insert(vItems.end(), std::clamp(Settings.m_Blocks3, 0, 100), 1);
		vItems.insert(vItems.end(), std::clamp(Settings.m_Shapes, 0, 100), 2);
		vItems.insert(vItems.end(), std::clamp(Settings.m_Structures, 0, 100), 3);
		vItems.insert(vItems.end(), std::clamp(Settings.m_ThinWalls, 0, 100), 4);
		vItems.insert(vItems.end(), std::clamp(Settings.m_HookLines, 0, 100), 5);
		std::shuffle(vItems.begin(), vItems.end(), Rng);
		std::vector<bool> vUsed(vSpots.size(), false);
		struct STaken
		{
			float m_X, m_Y, m_R;
		};
		std::vector<STaken> vTaken;
		const float RoomHalf = (Cs - 3) * 0.5f + 1.0f;
		// a free rectangle in the way, not next to the edge, another stretch or a room
		const auto &&Free = [&](int X0, int Y0, int X1, int Y1, int Seg) {
			for(int y = Y0; y <= Y1; y++)
				for(int x = X0; x <= X1; x++)
				{
					if(x < 0 || y < 0 || x >= W || y >= H || vEdge[y * W + x] < 2 || Foreign(x, y, Seg))
						return false;
					for(const int Room : vRooms)
						if(std::abs(x - Px(Room)) <= RoomHalf && std::abs(y - Py(Room)) <= RoomHalf)
							return false;
				}
			return true;
		};
		// the space around a block with round corners, not a square hole
		const auto &&Carve = [&](int X0, int Y0, int X1, int Y1, int Seg) {
			const int Rc = std::max(2, std::min(X1 - X0, Y1 - Y0) / 3);
			for(int y = Y0; y <= Y1; y++)
				for(int x = X0; x <= X1; x++)
				{
					const int Cdx = std::max({X0 + Rc - x, x - (X1 - Rc), 0}), Cdy = std::max({Y0 + Rc - y, y - (Y1 - Rc), 0});
					if(Cdx * Cdx + Cdy * Cdy > Rc * Rc)
						continue;
					// the extra room of easy parts stays in the selection and away from the other stretches
					if(x < 0 || y < 0 || x >= W || y >= H || vEdge[y * W + x] < 1 || Foreign(x, y, Seg))
						continue;
					vTiles[y * W + x] = TILE_AIR;
					if(vOwner[y * W + x] < 0)
						vOwner[y * W + x] = Seg;
				}
		};
		for(const int Type : vItems)
		{
			// the parts that like this kind of block first
			std::vector<size_t> vOrder(vSpots.size());
			for(size_t s = 0; s < vSpots.size(); s++)
				vOrder[s] = s;
			const auto &&Key = [&](size_t s) { return vSpots[s].m_Weight + (vPartPref[vPartOf[vSpots[s].m_Seg]] == Type ? 3.0f : 0.0f); };
			std::stable_sort(vOrder.begin(), vOrder.end(), [&](size_t a, size_t b) { return Key(a) > Key(b); });
			for(const size_t s : vOrder)
			{
				const SSpot &Spot = vSpots[s];
				if(vUsed[s] || (Type >= 3 && Spot.m_DirX == 0 && Spot.m_DirY == 0))
					continue;
				const float LocalAir = std::clamp(10.0f - Difficulty - vOff[Spot.m_Seg], 1.0f, 9.0f);
				const int M = 2 + std::clamp((int)(LocalAir * 0.5f), 1, 3);
				// easy (difficulty 1-3): more room to move around the block, carved out of the walls if needed
				const int Extra = LocalAir >= 7.0f ? (int)(LocalAir - 6.0f) : 0;
				const int Cx = (int)std::lround(Spot.m_X), Cy = (int)std::lround(Spot.m_Y);
				SBlock Block;
				int X0, Y0, X1, Y1;
				if(Type < 3)
				{
					// 0: 2x2, 1: 3x3, 2: a bar, an L, a T or a plus
					int Bw = 2, Bh = 2, Kind = 0;
					if(Type == 1)
						Bw = Bh = 3;
					else if(Type == 2)
					{
						Kind = Rand(1, 5);
						Bw = Kind == 1 ? Rand(4, 5) : Kind == 2 ? 2 : 3;
						Bh = Kind == 1 ? 2 : Kind == 2 ? Rand(4, 5) : 3;
					}
					const int Bx = Cx - Bw / 2, By = Cy - Bh / 2;
					X0 = Bx - M, Y0 = By - M, X1 = Bx + Bw - 1 + M, Y1 = By + Bh - 1 + M;
					if(!Free(X0, Y0, X1, Y1, Spot.m_Seg))
						continue;
					const bool FlipX = Rand(0, 1), FlipY = Rand(0, 1);
					for(int y = 0; y < Bh; y++)
						for(int x = 0; x < Bw; x++)
						{
							const int u = FlipX ? Bw - 1 - x : x, v = FlipY ? Bh - 1 - y : y;
							const bool In = Kind <= 2 || (Kind == 3 && (u == 0 || v == 2)) || (Kind == 4 && (v == 0 || u == 1)) || (Kind == 5 && (u == 1 || v == 1));
							if(In)
								Block.m_vCells.push_back((By + y) * W + Bx + x);
						}
				}
				else
				{
					// along the way and across it, the pillar comes from one side wall and leaves room at its end;
					// 4: a thin wall like in Unique and planetse, one or two wide and longer, sometimes it can not be
					// hooked, or only a line of freeze hanging from the wall
					// 5: a hook line like in Sanada2 and Whitedom, one or two wide with a bar across its end (a T that
					// stops the tee), or two lines side by side with freeze between them
					const bool AlongX = Spot.m_DirX != 0;
					const int Cu = AlongX ? Cx : Cy, Cv = AlongX ? Cy : Cx;
					if(Type == 4)
						Block.m_Kind = Rand(0, 9) < 4 ? 2 : (Settings.m_Unhook && Rand(0, 2) == 0 ? 1 : 0);
					const bool Stopper = Type == 5, Double = Stopper && Rand(0, 2) == 0;
					const int Pw = Type == 4 ? (Block.m_Kind != 2 && Rand(0, 3) == 0 ? 2 : 1) : Stopper ? (Double ? 3 : (Rand(0, 3) == 0 ? 2 : 1)) : Rand(2, 3), Side = Rand(0, 1) ? 1 : -1;
					bool Found = false;
					int Pl = 0, U0 = 0, U1 = 0, V0 = 0, V1 = 0;
					for(Pl = Type >= 4 ? Rand(5, 8) : Rand(4, 6); Pl >= 3 && !Found; Pl--)
					{
						U0 = Cu - Pw / 2 - M;
						U1 = U0 + Pw - 1 + 2 * M;
						V0 = Cv - (Pl + M) / 2;
						V1 = V0 + Pl + M - 1;
						X0 = AlongX ? U0 : V0, X1 = AlongX ? U1 : V1, Y0 = AlongX ? V0 : U0, Y1 = AlongX ? V1 : U1;
						Found = Free(X0, Y0, X1, Y1, Spot.m_Seg);
					}
					if(!Found)
						continue;
					Pl++;
					if(Stopper && !Double)
					{
						// the bar across the end of the line
						const int Tip = Side > 0 ? V1 - (Pl - 1) : V0 + (Pl - 1);
						const int Ext = Rand(1, std::max(1, std::min(2, M - 2)));
						for(int u = U0 + M - Ext; u < U0 + M + Pw + Ext; u++)
							if(u < U0 + M || u >= U0 + M + Pw)
								Block.m_vCells.push_back(AlongX ? Tip * W + u : u * W + Tip);
					}
					for(int u = U0 + M; u < U0 + M + Pw; u++)
					{
						if(Double && u == U0 + M + 1)
							continue; // freeze between the two lines
						// in the rectangle from the wall side, then on to the wall where the way is wider
						const auto &&Add = [&](int v) {
							const int x = AlongX ? u : v, y = AlongX ? v : u;
							Block.m_vCells.push_back(y * W + x);
						};
						for(int k = 0; k < Pl; k++)
							Add(Side > 0 ? V1 - k : V0 + k);
						for(int k = 1; k <= 6; k++)
						{
							const int v = Side > 0 ? V1 + k : V0 - k;
							const int x = AlongX ? u : v, y = AlongX ? v : u;
							if(x < 0 || y < 0 || x >= W || y >= H || vTiles[y * W + x] != TILE_AIR || std::abs(vOwner[y * W + x] - Spot.m_Seg) > 1 || vRoomOf[y * W + x] >= 0)
								break;
							Add(v);
						}
					}
				}
				X0 -= Extra;
				Y0 -= Extra;
				X1 += Extra;
				Y1 += Extra;
				const float R = 0.5f * std::hypot((float)(X1 - X0 + 1), (float)(Y1 - Y0 + 1));
				bool Close = false;
				for(const STaken &Taken : vTaken)
					Close |= std::hypot(Taken.m_X - Spot.m_X, Taken.m_Y - Spot.m_Y) < Taken.m_R + R - 2.0f;
				if(Close)
					continue;
				Carve(X0, Y0, X1, Y1, Spot.m_Seg);
				vTaken.push_back({Spot.m_X, Spot.m_Y, R});
				vBlocks.push_back(Block);
				vUsed[s] = true;
				break;
			}
		}
	}
	// the floors to rest on: a flat spot in the way 5 to 9 wide like in 002 and 0033, not a room,
	// with the way going on around it; smaller where the selection is thin
	std::vector<int> vBoxX0(L), vBoxY0(L), vBoxX1(L), vBoxY1(L);
	for(const int Room : vRooms)
	{
		const int Cx = (int)std::lround(Px(Room)), Cy = (int)std::lround(Py(Room));
		const int Room2 = std::max(1, vEdge[Cy * W + Cx] - 2);
		const float LocalAir = std::clamp(10.0f - Difficulty - vOff[Room], 1.0f, 9.0f);
		const int HalfW = std::min(Rand(3, 5), Room2);
		const int Up = std::min(std::clamp((int)LocalAir / 2 + Rand(2, 3), 3, 6), Room2);
		const int Down = std::min(Rand(1, 2), Room2);
		vBoxX0[Room] = Cx - HalfW;
		vBoxX1[Room] = Cx + HalfW;
		vBoxY0[Room] = Cy - Up;
		vBoxY1[Room] = Cy + Down;
		const int Rr = std::min({Rand(1, 3), (vBoxX1[Room] - vBoxX0[Room]) / 4, (vBoxY1[Room] - vBoxY0[Room]) / 3});
		for(int y = vBoxY0[Room]; y <= vBoxY1[Room]; y++)
			for(int x = vBoxX0[Room]; x <= vBoxX1[Room]; x++)
			{
				// round above, the floor stays flat
				const int Cdx = std::max({vBoxX0[Room] + Rr - x, x - (vBoxX1[Room] - Rr), 0}), Cdy = std::max(vBoxY0[Room] + Rr - y, 0);
				if(Cdx * Cdx + Cdy * Cdy > Rr * Rr)
					continue;
				if(x >= 0 && y >= 0 && x < W && y < H && vEdge[y * W + x] >= 2 && !Foreign(x, y, Room))
				{
					vTiles[y * W + x] = TILE_AIR;
					vRoomOf[y * W + x] = Room;
					if(vOwner[y * W + x] < 0)
						vOwner[y * W + x] = Room;
				}
			}
		// solid under the floor, unless the way goes on downward from here
		const bool Downward = (Room > 0 && Py(Room - 1) > Py(Room) + 0.5f) || (Room + 1 < L && Py(Room + 1) > Py(Room) + 0.5f);
		if(!Downward)
			for(int y = vBoxY1[Room] + 1; y <= vBoxY1[Room] + 3 && y < H; y++)
				for(int x = std::max(vBoxX0[Room], 0); x <= std::min(vBoxX1[Room], W - 1); x++)
					if(vRoomOf[y * W + x] < 0 && vOwner[y * W + x] >= 0 && std::abs(vOwner[y * W + x] - Room) <= 1)
					{
						vTiles[y * W + x] = TILE_SOLID;
						vOwner[y * W + x] = -1;
					}
	}

	// the second way, when wanted: in every part from its floor straight to the floor of the next part,
	// much shorter than the way but much narrower and with walls that can not be hooked;
	// it is a way of its own, it touches the way only in the two rooms
	std::vector<bool> vHardZone((size_t)W * H, false), vHasSecond(Parts, false);
	if(Settings.m_SecondWay && !PathMode)
	{
		const float R2 = (std::max(1, (Air + 1) / 2) + 2) * 0.5f;
		const int Need2 = (int)std::ceil(R2) + 2;
		for(int p = 0; p < Parts; p++)
		{
			const int A = vRooms[p], B = vRooms[p + 1];
			if(B - A < 3)
				continue;
			// the floors and the way right next to them, where the second way may leave and join
			const auto &&Near = [&](int Cell, int Room) {
				return std::abs(vOwner[Cell] - Room) <= 1 && std::abs(Cell % W - Px(Room)) <= Cs * 0.5f && std::abs(Cell / W - Py(Room)) <= Cs * 0.5f;
			};
			const auto &&Own = [&](int Cell) {
				return vRoomOf[Cell] == A || vRoomOf[Cell] == B || Near(Cell, A) || Near(Cell, B);
			};
			std::vector<int> vNear((size_t)W * H, -1), vFrontier;
			for(int Cell = 0; Cell < W * H; Cell++)
				if(vTiles[Cell] != TILE_SOLID && !Own(Cell))
				{
					vNear[Cell] = 0;
					vFrontier.push_back(Cell);
				}
			for(size_t q = 0; q < vFrontier.size(); q++)
			{
				const int Cell = vFrontier[q], x = Cell % W, y = Cell / W;
				if(vNear[Cell] >= Need2)
					continue;
				for(int Dy = -1; Dy <= 1; Dy++)
					for(int Dx = -1; Dx <= 1; Dx++)
					{
						const int Nx = x + Dx, Ny = y + Dy;
						if(Nx >= 0 && Ny >= 0 && Nx < W && Ny < H && vNear[Ny * W + Nx] < 0)
						{
							vNear[Ny * W + Nx] = vNear[Cell] + 1;
							vFrontier.push_back(Ny * W + Nx);
						}
					}
			}
			std::vector<int> vPrev((size_t)W * H, -2), vWayQueue;
			for(int Cell = 0; Cell < W * H; Cell++)
				if(vRoomOf[Cell] == A)
				{
					vPrev[Cell] = -1;
					vWayQueue.push_back(Cell);
				}
			int End = -1;
			for(size_t q = 0; q < vWayQueue.size() && End < 0; q++)
			{
				const int Cell = vWayQueue[q], x = Cell % W, y = Cell / W;
				const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
				for(const int Nb : aNb)
				{
					if(Nb < 0 || vPrev[Nb] != -2)
						continue;
					const bool InRoom = vRoomOf[Nb] == A || vRoomOf[Nb] == B;
					if(!InRoom && (vEdge[Nb] < Need2 || (vNear[Nb] >= 0 && vNear[Nb] < Need2)))
						continue;
					vPrev[Nb] = Cell;
					if(vRoomOf[Nb] == B)
					{
						End = Nb;
						break;
					}
					vWayQueue.push_back(Nb);
				}
			}
			if(End < 0)
				continue;
			std::vector<int> vWay;
			for(int Cell = End; Cell >= 0; Cell = vPrev[Cell])
				if(vRoomOf[Cell] < 0)
					vWay.push_back(Cell);
			int New = 0;
			for(const int Cell : vWay)
				New += vTiles[Cell] == TILE_SOLID;
			if((float)vWay.size() > 0.85f * (B - A) * Cs || New < 2)
				continue;
			vHasSecond[p] = true;
			for(size_t k = 0; k < vWay.size(); k++)
			{
				const int Cell = vWay[k], C0 = vWay[k >= 2 ? k - 2 : 0], C1 = vWay[std::min(k + 2, vWay.size() - 1)];
				const float Tx = (float)(C1 % W - C0 % W), Ty = (float)(C1 / W - C0 / W), Len2 = Tx * Tx + Ty * Ty;
				const float Rk = Len2 > 0.0001f ? std::max(R2, 1.6f + 1.2f * std::abs(Tx * Ty) / Len2) : R2;
				Disc((float)(Cell % W), (float)(Cell / W), Rk, -2);
				for(int Dy = -(int)Rk - 2; Dy <= (int)Rk + 2; Dy++)
					for(int Dx = -(int)Rk - 2; Dx <= (int)Rk + 2; Dx++)
					{
						const int Nx = Cell % W + Dx, Ny = Cell / W + Dy;
						if(Nx >= 0 && Ny >= 0 && Nx < W && Ny < H && vRoomOf[Ny * W + Nx] < 0)
							vHardZone[Ny * W + Nx] = true;
					}
			}
		}
	}

	// the drawn second ways, narrow and with walls mostly not to hook, joined to the floors at their ends
	std::vector<std::pair<int, int>> vSecondRooms;
	if(PathMode)
	{
		const float R2 = (std::max(1, (Air + 1) / 2) + 2) * 0.5f;
		for(size_t d = 0; d < vDrawnPairs.size(); d++)
		{
			const int a = vDrawnPairs[d].first, b = vDrawnPairs[d].second;
			if(a < 0)
				continue;
			std::vector<float> vWx, vWy;
			const auto &&LineTo = [&](float X, float Y) {
				const float Fx = vWx.empty() ? X : vWx.back(), Fy = vWy.empty() ? Y : vWy.back();
				const int Steps = std::max(1, (int)std::ceil(std::hypot(X - Fx, Y - Fy) * 2.0f));
				for(int t = 1; t <= Steps; t++)
				{
					vWx.push_back(Fx + (X - Fx) * t / Steps);
					vWy.push_back(Fy + (Y - Fy) * t / Steps);
				}
			};
			const std::vector<int> &vWay = vvDrawn[d + 1];
			const bool Forward = std::hypot(Px(a) - vWay.front() % W, Py(a) - vWay.front() / W) <= std::hypot(Px(a) - vWay.back() % W, Py(a) - vWay.back() / W);
			vWx.push_back(Px(a));
			vWy.push_back(Py(a));
			for(size_t k = 0; k < vWay.size(); k++)
			{
				const int Cell = vWay[Forward ? k : vWay.size() - 1 - k];
				LineTo((float)(Cell % W), (float)(Cell / W));
			}
			LineTo(Px(b), Py(b));
			for(size_t k = 0; k < vWx.size(); k++)
			{
				const size_t k0 = k >= 4 ? k - 4 : 0, k1 = std::min(k + 4, vWx.size() - 1);
				const float Tx = vWx[k1] - vWx[k0], Ty = vWy[k1] - vWy[k0], Len2 = Tx * Tx + Ty * Ty;
				const float Rk = Len2 > 0.0001f ? std::max(R2, 1.6f + 1.2f * std::abs(Tx * Ty) / Len2) : R2;
				Disc(vWx[k], vWy[k], Rk, -2);
				const int Cx = (int)std::lround(vWx[k]), Cy = (int)std::lround(vWy[k]);
				for(int Dy = -(int)Rk - 2; Dy <= (int)Rk + 2; Dy++)
					for(int Dx = -(int)Rk - 2; Dx <= (int)Rk + 2; Dx++)
					{
						const int Nx = Cx + Dx, Ny = Cy + Dy;
						if(Nx >= 0 && Ny >= 0 && Nx < W && Ny < H && vRoomOf[Ny * W + Nx] < 0)
							vHardZone[Ny * W + Nx] = true;
					}
			}
			vSecondRooms.emplace_back(a, b);
		}
	}

	std::vector<bool> vBlock((size_t)W * H, false);
	std::vector<bool> vStrand((size_t)W * H, false), vNoHookWall((size_t)W * H, false);
	// the air a tee needs between a block and the walls, more when easy; the freeze on both sides comes on top
	const int MinGap = Difficulty <= 3 ? 4 : 3;
	// with tele floors nothing in the way where a part begins and the tee comes out, no blocks and no lumps of freeze
	const auto &&NearPartStart = [&](int Cell) {
		if(Settings.m_FloorMode <= 0 || vOwner[Cell] < 0)
			return false;
		for(int p = 0; p < Parts; p++)
			if(vOwner[Cell] >= vRooms[p] && vOwner[Cell] <= vRooms[p] + 2)
				return true;
		return false;
	};
	for(const SBlock &Block : vBlocks)
	{
		// never in a second way
		if(std::any_of(Block.m_vCells.begin(), Block.m_vCells.end(), [&](int Cell) { return (bool)vHardZone[Cell] || NearPartStart(Cell); }))
			continue;
		// no tiny gap between the block and another wall (a pillar ending just above the floor): leave the block out
		if(Block.m_Kind != 2)
		{
			std::vector<int> vOwn = Block.m_vCells;
			std::sort(vOwn.begin(), vOwn.end());
			bool TooClose = false;
			for(const int Cell : Block.m_vCells)
			{
				for(int d = 0; d < 8 && !TooClose; d++)
				{
					static const int s_aDx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, s_aDy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
					for(int k = 1; k <= MinGap + 2; k++)
					{
						const int x = Cell % W + s_aDx[d] * k, y = Cell / W + s_aDy[d] * k;
						if(x < 0 || y < 0 || x >= W || y >= H)
							break;
						const int Nb = y * W + x;
						if(std::binary_search(vOwn.begin(), vOwn.end(), Nb))
							break;
						if(vTiles[Nb] == TILE_SOLID)
						{
							TooClose = k > 1;
							break;
						}
					}
				}
				if(TooClose)
					break;
			}
			if(TooClose)
				continue;
		}
		for(const int Cell : Block.m_vCells)
		{
			if(Block.m_Kind == 2)
			{
				vStrand[Cell] = true;
				continue;
			}
			vTiles[Cell] = TILE_SOLID;
			vBlock[Cell] = true;
			vNoHookWall[Cell] = Block.m_Kind == 1;
		}
	}

	// the floors without freeze, on the bottom of the start room and the rooms between the parts
	std::vector<bool> vSafe((size_t)W * H, false);
	for(int p = 0; p < Parts; p++)
	{
		const int Room = vRooms[p];
		const int y = vBoxY1[Room];
		if(y + 1 >= H)
			continue;
		for(int x = std::max(vBoxX0[Room] + 1, 0); x <= std::min(vBoxX1[Room] - 1, W - 1); x++)
			if(vTiles[y * W + x] == TILE_AIR && vTiles[(y + 1) * W + x] == TILE_SOLID)
				vSafe[y * W + x] = true;
	}

	// one freeze layer on everything the tee can touch, only the floors stay free
	const std::vector<unsigned char> vCarved = vTiles;
	const auto &&SolidAt = [&](int x, int y) {
		return x < 0 || y < 0 || x >= W || y >= H || vCarved[y * W + x] == TILE_SOLID;
	};
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			if(vCarved[y * W + x] != TILE_AIR || vSafe[y * W + x])
				continue;
			bool Touches = false;
			for(int Dy = -1; Dy <= 1 && !Touches; Dy++)
				for(int Dx = -1; Dx <= 1 && !Touches; Dx++)
					Touches = SolidAt(x + Dx, y + Dy);
			if(Touches)
				vTiles[y * W + x] = TILE_FREEZE;
		}

	// a few short bare spots on the walls and ceilings to hook without freeze, fewer when harder,
	// and with unhook some walls that can not be hooked
	const unsigned Salt = Rng();
	const auto &&Hash = [&](int x, int y, unsigned Extra) {
		unsigned h = (unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ Salt ^ Extra;
		h ^= h >> 13;
		h *= 0x5bd1e995u;
		h ^= h >> 15;
		return (int)(h % 100u);
	};
	// freeze variation like in 007: a second freeze layer on the walls and lumps of freeze in the air where the way is
	// wide, more in the harder stretches; it never closes the way, at least three air stay next to it
	if(Settings.m_FreezeVar > 0)
	{
		const int Var = std::clamp(Settings.m_FreezeVar, 0, 10);
		std::vector<int> vDist((size_t)W * H, -1), vQ;
		for(int Cell = 0; Cell < W * H; Cell++)
			if(vTiles[Cell] != TILE_AIR)
			{
				vDist[Cell] = 0;
				vQ.push_back(Cell);
			}
		for(size_t q = 0; q < vQ.size(); q++)
		{
			const int Cell = vQ[q], x = Cell % W, y = Cell / W;
			const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
			for(const int Nb : aNb)
				if(Nb >= 0 && vDist[Nb] < 0)
				{
					vDist[Nb] = vDist[Cell] + 1;
					vQ.push_back(Nb);
				}
		}
		const auto &&Chance = [&](int Cell) {
			const int Seg = vOwner[Cell];
			const float Off = Seg >= 0 && Seg < L ? vOff[Seg] : 0.0f;
			const float Mul = Seg >= 0 && Seg < L ? vPartFreeze[vPartOf[Seg]] : 1.0f;
			return std::clamp((int)(Var * 5 * Mul + Off * 8), 0, 80);
		};
		const auto &&Plain = [&](int Cell) {
			return vTiles[Cell] == TILE_AIR && vRoomOf[Cell] < 0 && !vSafe[Cell];
		};
		std::vector<int> vThick;
		for(int y = 2; y < H - 2; y++)
			for(int x = 2; x < W - 2; x++)
			{
				const int Cell = y * W + x;
				if(vDist[Cell] != 1 || !Plain(Cell))
					continue;
				bool Wide = false;
				for(int Dy = -2; Dy <= 2 && !Wide; Dy++)
					for(int Dx = -2; Dx <= 2 && !Wide; Dx++)
						Wide = vDist[Cell + Dy * W + Dx] >= 3;
				// the passage across stays wide enough even when the other side gets thicker too
				const int MinAir = Difficulty <= 3 ? 4 : 3;
				const auto &&Run = [&](int Dx, int Dy) {
					int n = 0;
					for(int k = 1; k <= MinAir + 3; k++)
					{
						const int Nx = x + Dx * k, Ny = y + Dy * k;
						if(Nx < 0 || Ny < 0 || Nx >= W || Ny >= H || vTiles[Ny * W + Nx] != TILE_AIR)
							break;
						n++;
					}
					return n;
				};
				bool Narrow = false;
				static const int s_aDx[4] = {1, -1, 0, 0}, s_aDy[4] = {0, 0, 1, -1};
				for(int d = 0; d < 4 && !Narrow; d++)
				{
					const int Bx = x + s_aDx[d], By = y + s_aDy[d];
					if(Bx >= 0 && By >= 0 && Bx < W && By < H && vTiles[By * W + Bx] != TILE_AIR)
						Narrow = Run(-s_aDx[d], -s_aDy[d]) < MinAir + 2;
				}
				if(Wide && !Narrow && Hash(x / 4, y / 4, 5u) < Chance(Cell))
					vThick.push_back(Cell);
			}
		for(const int Cell : vThick)
			vTiles[Cell] = TILE_FREEZE;
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				const int Cell = y * W + x;
				if(!Plain(Cell) || vDist[Cell] < 5 || Hash(x, y, 6u) >= Chance(Cell) / 6 + 1 || NearPartStart(Cell))
					continue;
				const int S = vDist[Cell] >= 6 && Rand(0, 1) ? 3 : 2;
				bool Fits = x + S < W && y + S < H;
				for(int Dy = 0; Dy < S && Fits; Dy++)
					for(int Dx = 0; Dx < S && Fits; Dx++)
						Fits = Plain(Cell + Dy * W + Dx) && vDist[Cell + Dy * W + Dx] >= 4;
				if(!Fits)
					continue;
				for(int Dy = 0; Dy < S; Dy++)
					for(int Dx = 0; Dx < S; Dx++)
						vTiles[Cell + Dy * W + Dx] = TILE_FREEZE;
				for(int Ny = std::max(y - S - 4, 0); Ny <= std::min(y + 2 * S + 4, H - 1); Ny++)
					for(int Nx = std::max(x - S - 4, 0); Nx <= std::min(x + 2 * S + 4, W - 1); Nx++)
						vDist[Ny * W + Nx] = 0;
			}
	}
	// the last stretch before every floor keeps its walls to hook, with or without unhook
	std::vector<bool> vNearEnd((size_t)W * H, false);
	for(size_t r = 1; r < vRooms.size(); r++)
	{
		const int Room = vRooms[r], E = Cs * 3 / 4;
		for(int y = std::max(vBoxY0[Room] - E, 0); y <= std::min(vBoxY1[Room] + E, H - 1); y++)
			for(int x = std::max(vBoxX0[Room] - E, 0); x <= std::min(vBoxX1[Room] + E, W - 1); x++)
				vNearEnd[y * W + x] = true;
	}
	const int BarePercent = std::max(2, 10 - Difficulty);
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
			if(vTiles[y * W + x] == TILE_FREEZE && !SolidAt(x, y + 1) && Hash(x / 2, y / 2, 1u) < BarePercent)
				vTiles[y * W + x] = TILE_AIR;
	// the lines of freeze hanging into the way
	for(int Cell = 0; Cell < W * H; Cell++)
		if(vStrand[Cell] && vTiles[Cell] == TILE_AIR)
			vTiles[Cell] = TILE_FREEZE;
	for(int y = 0; y < H; y++)
		for(int x = 0; x < W; x++)
		{
			const int i = y * W + x;
			if(vTiles[i] != TILE_SOLID || vBlock[i])
				continue;
			bool Open = false;
			for(int Dy = -1; Dy <= 1 && !Open; Dy++)
				for(int Dx = -1; Dx <= 1 && !Open; Dx++)
					Open = !SolidAt(x + Dx, y + Dy);
			if(!Open || (y > 0 && vSafe[i - W]))
				continue;
			if(vNearEnd[i])
				continue;
			if(vHardZone[i] && Settings.m_Unhook && Hash(x / 2, y / 2, 3u) < 65)
				vTiles[i] = TILE_NOHOOK;
			else if(Settings.m_Unhook && Hash(x / 3, y / 3, 2u) < Difficulty * 2)
				vTiles[i] = TILE_NOHOOK;
		}
	for(int Cell = 0; Cell < W * H; Cell++)
		if(vNoHookWall[Cell] && vTiles[Cell] == TILE_SOLID)
			vTiles[Cell] = TILE_NOHOOK;

	// at least one air between the freeze everywhere: where the way has none, as on a diagonal of a narrow way,
	// the fewest freeze blocks on the way from floor to floor become air
	std::vector<bool> vKept((size_t)W * H, false);
	const auto &&KeepAir = [&](int A, int B, bool Second) {
		const auto &&Allowed = [&](int Cell) {
			if(vRoomOf[Cell] == A || vRoomOf[Cell] == B || (!Second && vRoomOf[Cell] >= 0))
				return true;
			if(vRoomOf[Cell] >= 0 || vTiles[Cell] == TILE_NOHOOK)
				return false;
			if(vTiles[Cell] == TILE_SOLID)
				return vEdge[Cell] >= 2 && !vHardZone[Cell];
			// a second way may cross the way, so it may go over it too, but not dig through solid where it does not need to
			return Second ? (vOwner[Cell] == -2 || vOwner[Cell] >= 0) : vOwner[Cell] >= A && vOwner[Cell] <= B;
		};
		struct SStep
		{
			int m_Cost, m_Cell, m_From;
			bool operator>(const SStep &Other) const { return m_Cost > Other.m_Cost; }
		};
		std::vector<int> vPrev((size_t)W * H, -2);
		std::vector<SStep> vHeap;
		// from the middle of the one room to the middle of the other, so a room cut in two is crossed too
		const auto &&Middle = [&](int Room) {
			const int Cell = (int)std::lround(Py(Room)) * W + (int)std::lround(Px(Room));
			return vRoomOf[Cell] == Room ? Cell : -1;
		};
		const int MidA = Middle(A), MidB = Middle(B);
		for(int Cell = 0; Cell < W * H; Cell++)
			if(MidA >= 0 ? Cell == MidA : (vRoomOf[Cell] == A && vTiles[Cell] != TILE_SOLID && vTiles[Cell] != TILE_NOHOOK))
				vHeap.push_back({vTiles[Cell] == TILE_SOLID ? 50 : vTiles[Cell] == TILE_FREEZE ? 1 : 0, Cell, -1});
		std::make_heap(vHeap.begin(), vHeap.end(), std::greater<>());
		int End = -1;
		while(!vHeap.empty() && End < 0)
		{
			std::pop_heap(vHeap.begin(), vHeap.end(), std::greater<>());
			const SStep Step = vHeap.back();
			vHeap.pop_back();
			if(vPrev[Step.m_Cell] != -2)
				continue;
			vPrev[Step.m_Cell] = Step.m_From;
			if(MidB >= 0 ? Step.m_Cell == MidB : vRoomOf[Step.m_Cell] == B)
			{
				End = Step.m_Cell;
				break;
			}
			const int x = Step.m_Cell % W, y = Step.m_Cell / W;
			const int aNb[4] = {x > 0 ? Step.m_Cell - 1 : -1, x < W - 1 ? Step.m_Cell + 1 : -1, y > 0 ? Step.m_Cell - W : -1, y < H - 1 ? Step.m_Cell + W : -1};
			for(const int Nb : aNb)
			{
				if(Nb < 0 || vPrev[Nb] != -2 || !Allowed(Nb))
					continue;
				vHeap.push_back({Step.m_Cost + (vTiles[Nb] == TILE_FREEZE ? 1 : vTiles[Nb] == TILE_SOLID ? 50 : 0) + (Second && vOwner[Nb] >= 0 && vRoomOf[Nb] < 0 ? 2 : 0), Nb, Step.m_Cell});
				std::push_heap(vHeap.begin(), vHeap.end(), std::greater<>());
			}
		}
		std::vector<int> vWay;
		for(int Cell = End; Cell >= 0; Cell = vPrev[Cell])
			vWay.push_back(Cell);
		// where the repaired way turns, the corner opens too, so a step is two air wide and not a staircase of one
		std::vector<int> vOpen = vWay;
		for(size_t k = 1; k + 1 < vWay.size(); k++)
		{
			const int Ax = vWay[k - 1] % W, Ay = vWay[k - 1] / W, Bx = vWay[k + 1] % W, By = vWay[k + 1] / W;
			if(Ax == Bx || Ay == By)
				continue;
			const int Corner = vWay[k - 1] + vWay[k + 1] - vWay[k];
			if(Corner >= 0 && Corner < W * H && Allowed(Corner))
				vOpen.push_back(Corner);
		}
		for(const int Cell : vWay)
			if(vTiles[Cell] == TILE_FREEZE || vTiles[Cell] == TILE_SOLID)
				vKept[Cell] = true;
		for(const int Cell : vOpen)
			if(vTiles[Cell] == TILE_FREEZE || vTiles[Cell] == TILE_SOLID)
				vTiles[Cell] = TILE_AIR;
	};
	KeepAir(vRooms.front(), L - 1, false);
	for(int p = 0; p < Parts; p++)
		if(vHasSecond[p])
			KeepAir(vRooms[p], vRooms[p + 1], true);
	for(const auto &Pair : vSecondRooms)
		KeepAir(Pair.first, Pair.second, true);

	// nothing shut in: pockets that the way does not reach, as under a pillar, become solid
	{
		std::vector<bool> vReached((size_t)W * H, false);
		std::vector<int> vQ;
		for(int Cell = 0; Cell < W * H; Cell++)
			if(vRoomOf[Cell] == vRooms.front() && vTiles[Cell] != TILE_SOLID && vTiles[Cell] != TILE_NOHOOK)
			{
				vReached[Cell] = true;
				vQ.push_back(Cell);
			}
		for(size_t q = 0; q < vQ.size(); q++)
		{
			const int Cell = vQ[q], x = Cell % W, y = Cell / W;
			const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
			for(const int Nb : aNb)
				if(Nb >= 0 && !vReached[Nb] && vTiles[Nb] != TILE_SOLID && vTiles[Nb] != TILE_NOHOOK)
				{
					vReached[Nb] = true;
					vQ.push_back(Nb);
				}
		}
		if(!vQ.empty())
			for(int Cell = 0; Cell < W * H; Cell++)
				if(!vReached[Cell] && vTiles[Cell] != TILE_SOLID && vTiles[Cell] != TILE_NOHOOK)
					vTiles[Cell] = TILE_SOLID;
	}
	// two blocks joined by only one block, as a pillar standing with its corner on a step, or touching only on a corner,
	// get a second block in the join so they are joined by two
	{
		const auto &&Block = [&](int x, int y) {
			return x >= 0 && y >= 0 && x < W && y < H && (vTiles[y * W + x] == TILE_SOLID || vTiles[y * W + x] == TILE_NOHOOK);
		};
		const auto &&MayFill = [&](int x, int y) {
			if(x < 0 || y < 0 || x >= W || y >= H)
				return false;
			const int Cell = y * W + x;
			return (vTiles[Cell] == TILE_AIR || vTiles[Cell] == TILE_FREEZE) && !vKept[Cell] && !vSafe[Cell] && vRoomOf[Cell] < 0 && (y == 0 || !vSafe[Cell - W]);
		};
		const auto &&Fill = [&](int Ax, int Ay, int Bx, int By) {
			// one of the two, the other stays as it is
			const bool A = MayFill(Ax, Ay), B = MayFill(Bx, By);
			if(!A && !B)
				return false;
			const bool UseA = A && (!B || Rand(0, 1) == 0);
			vTiles[(UseA ? Ay : By) * W + (UseA ? Ax : Bx)] = TILE_SOLID;
			return true;
		};
		for(int Pass = 0; Pass < 4; Pass++)
		{
			bool Changed = false;
			for(int y = 0; y + 1 < H; y++)
				for(int x = 0; x + 1 < W; x++)
				{
					// the 2x2 window x..x+1, y..y+1
					const bool TL = Block(x, y), TR = Block(x + 1, y), BL = Block(x, y + 1), BR = Block(x + 1, y + 1);
					// touching only on a corner
					if(TL && BR && !TR && !BL)
						Changed |= Fill(x + 1, y, x, y + 1);
					else if(TR && BL && !TL && !BR)
						Changed |= Fill(x, y, x + 1, y + 1);
				}
			// a Z: two blocks side by side over each other, joined by the one in the middle column or row
			for(int y = 0; y + 1 < H; y++)
				for(int x = 1; x + 1 < W; x++)
					if(Block(x, y) && Block(x, y + 1))
					{
						if(Block(x + 1, y) && Block(x - 1, y + 1) && !Block(x - 1, y) && !Block(x + 1, y + 1))
							Changed |= Fill(x - 1, y, x + 1, y + 1);
						else if(Block(x - 1, y) && Block(x + 1, y + 1) && !Block(x + 1, y) && !Block(x - 1, y + 1))
							Changed |= Fill(x + 1, y, x - 1, y + 1);
					}
			for(int y = 1; y + 1 < H; y++)
				for(int x = 0; x + 1 < W; x++)
					if(Block(x, y) && Block(x + 1, y))
					{
						if(Block(x, y + 1) && Block(x + 1, y - 1) && !Block(x, y - 1) && !Block(x + 1, y + 1))
							Changed |= Fill(x, y - 1, x + 1, y + 1);
						else if(Block(x, y - 1) && Block(x + 1, y + 1) && !Block(x, y + 1) && !Block(x + 1, y - 1))
							Changed |= Fill(x, y + 1, x + 1, y - 1);
					}
			if(!Changed)
				break;
		}
	}
	// no air touches a block, also not on a corner: what the repairs opened, the bare spots and the filled pockets
	// get their freeze back, only the floors and the air the way needs to get through stay free
	{
		const std::vector<unsigned char> vDone = vTiles;
		const auto &&BlockAt = [&](int x, int y) {
			return x < 0 || y < 0 || x >= W || y >= H || vDone[y * W + x] == TILE_SOLID || vDone[y * W + x] == TILE_NOHOOK;
		};
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				const int Cell = y * W + x;
				if(vDone[Cell] != TILE_AIR || vSafe[Cell] || vKept[Cell])
					continue;
				bool Touches = false;
				for(int Dy = -1; Dy <= 1 && !Touches; Dy++)
					for(int Dx = -1; Dx <= 1 && !Touches; Dx++)
						Touches = BlockAt(x + Dx, y + Dy);
				if(Touches)
					vTiles[Cell] = TILE_FREEZE;
			}
	}
	// no freeze in the start room before the start line and in the last room after the finish line
	for(const int Room : {vRooms.front(), L - 1})
		for(int y = std::max(vBoxY0[Room], 0); y <= std::min(vBoxY1[Room], H - 1); y++)
			for(int x = std::max(vBoxX0[Room], 0); x <= std::min(vBoxX1[Room], W - 1); x++)
				if(vTiles[y * W + x] == TILE_FREEZE)
					vTiles[y * W + x] = TILE_AIR;
	// the start line where the way leaves the start room, the finish line where it comes into the last room
	s_vGenTeleType.assign((size_t)W * H, 0);
	s_vGenTeleNum.assign((size_t)W * H, 0);
	const auto &&Line = [&](int Room, int Toward, int Shift, unsigned char Index, bool Tele = false, int Num = 0) {
		const float Fx = Px(Toward) - Px(Room), Fy = Py(Toward) - Py(Room);
		const int Dx = std::abs(Fx) >= std::abs(Fy) ? (Fx > 0 ? 1 : -1) : 0, Dy = Dx == 0 ? (Fy > 0 ? 1 : -1) : 0;
		const int Across0 = Dx != 0 ? vBoxY0[Room] : vBoxX0[Room], Across1 = Dx != 0 ? vBoxY1[Room] : vBoxX1[Room];
		// step inward until the line crosses air, so it is never left on a freeze edge only
		for(int In = 0; In < 64; In++)
		{
			const int Edge = Dx > 0 ? vBoxX1[Room] + Shift - In : Dx < 0 ? vBoxX0[Room] - Shift + In : Dy > 0 ? vBoxY1[Room] + Shift - In : vBoxY0[Room] - Shift + In;
			// only a line that touches the air inside the room, not a bare spot cut off in the edge
			bool Inside = false;
			for(int k = Across0; k <= Across1 && !Inside; k++)
			{
				const int x = Dx != 0 ? Edge : k, y = Dx != 0 ? k : Edge;
				const int Ix = x - Dx, Iy = y - Dy;
				const int OutX = x + Dx, OutY = y + Dy;
				Inside = x >= 0 && y >= 0 && x < W && y < H && Ix >= 0 && Iy >= 0 && Ix < W && Iy < H && OutX >= 0 && OutY >= 0 && OutX < W && OutY < H && vTiles[y * W + x] == TILE_AIR && vTiles[Iy * W + Ix] == TILE_AIR && vTiles[OutY * W + OutX] != TILE_SOLID && vTiles[OutY * W + OutX] != TILE_NOHOOK;
			}
			if(!Inside)
				continue;
			for(int k = Across0; k <= Across1; k++)
			{
				const int x = Dx != 0 ? Edge : k, y = Dx != 0 ? k : Edge;
				const int OutX = x + Dx, OutY = y + Dy;
				const bool Wall = OutX < 0 || OutY < 0 || OutX >= W || OutY >= H || vTiles[OutY * W + OutX] == TILE_SOLID || vTiles[OutY * W + OutX] == TILE_NOHOOK;
				if(Tele)
				{
					// a checkpoint line also over the freeze at its ends, so it can not be passed by
					if(x >= 0 && y >= 0 && x < W && y < H && (vTiles[y * W + x] == TILE_AIR || vTiles[y * W + x] == TILE_FREEZE) && !Wall)
					{
						s_vGenTeleType[y * W + x] = Index;
						s_vGenTeleNum[y * W + x] = Num;
					}
				}
				else if(x >= 0 && y >= 0 && x < W && y < H && vTiles[y * W + x] == TILE_AIR && !Wall)
					vTiles[y * W + x] = Index;
			}
			break;
		}
	};
	Line(vRooms.front(), vRooms.front() + 1, 0, TILE_START);
	Line(L - 1, L - 2, 0, TILE_FINISH);
	if(Settings.m_Solo)
	{
		Line(vRooms.front(), vRooms.front() + 1, 1, TILE_SOLO_ENABLE);
		Line(L - 1, L - 2, 1, TILE_SOLO_DISABLE);
	}

	// the edge of the selection stays a closed wall of blocks: no freeze or air there that leads out of the map
	{
		const std::vector<unsigned char> vDone = vTiles;
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				const int Cell = y * W + x;
				if(!vMask[Cell] || vDone[Cell] == TILE_SOLID || vDone[Cell] == TILE_NOHOOK)
					continue;
				bool Edge = false;
				for(int Dy = -1; Dy <= 1 && !Edge; Dy++)
					for(int Dx = -1; Dx <= 1 && !Edge; Dx++)
						Edge = x + Dx < 0 || y + Dy < 0 || x + Dx >= W || y + Dy >= H || !vMask[(y + Dy) * W + x + Dx];
				if(!Edge)
					continue;
				vTiles[Cell] = TILE_SOLID;
				s_vGenTeleType[Cell] = 0;
				s_vGenTeleNum[Cell] = 0;
			}
	}
	// nothing out of the way: freeze and air that can not be reached from the start room (a pocket opened by the repairs)
	// become solid too
	{
		std::vector<bool> vReach((size_t)W * H, false);
		std::vector<int> vQ;
		const auto &&Open = [&](int Cell) { return vTiles[Cell] != TILE_SOLID && vTiles[Cell] != TILE_NOHOOK; };
		for(int Cell = 0; Cell < W * H; Cell++)
			if(vRoomOf[Cell] == vRooms.front() && Open(Cell))
			{
				vReach[Cell] = true;
				vQ.push_back(Cell);
			}
		for(size_t q = 0; q < vQ.size(); q++)
		{
			const int Cell = vQ[q], x = Cell % W, y = Cell / W;
			const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
			for(const int Nb : aNb)
				if(Nb >= 0 && !vReach[Nb] && Open(Nb))
				{
					vReach[Nb] = true;
					vQ.push_back(Nb);
				}
		}
		if(!vQ.empty())
			for(int Cell = 0; Cell < W * H; Cell++)
				if(vMask[Cell] && !vReach[Cell] && Open(Cell))
				{
					vTiles[Cell] = TILE_SOLID;
					s_vGenTeleType[Cell] = 0;
					s_vGenTeleNum[Cell] = 0;
				}
	}

	// the floors of freeze as teles, numbered by part like in goress: Tele sends a tee that falls in part N back to tele out N
	// on the floor where the part begins; CP puts checkpoint N across where part N+1 begins with its checkpoint tele out there,
	// and the floors are checkpoint teles back to the last checkpoint (to the spawn in the first part). The floors to rest on
	// stay without freeze and teles.
	if(Settings.m_FloorMode > 0)
	{
		const bool Cp = Settings.m_FloorMode == 2;
		const auto &&IsBlock = [&](int x, int y) {
			return x >= 0 && y >= 0 && x < W && y < H && (vTiles[y * W + x] == TILE_SOLID || vTiles[y * W + x] == TILE_NOHOOK);
		};
		const auto &&Air = [&](int x, int y) {
			return x >= 0 && y >= 0 && x < W && y < H && vTiles[y * W + x] == TILE_AIR;
		};
		// where the tee comes out in a part: on a floor to rest on (no freeze) in the room where the part begins; when the
		// room has none, a short platform of blocks is made on its floor of freeze
		// the way nearest to each cell, found without going through blocks (a wall between two stretches of the way),
		// once for the whole area: every cell a tee can get to has one
		std::vector<int> vNearOwner((size_t)W * H, -1), vOwnerQ;
		for(int Cell = 0; Cell < W * H; Cell++)
			if(vOwner[Cell] >= 0 && vOwner[Cell] < L)
			{
				vNearOwner[Cell] = vOwner[Cell];
				vOwnerQ.push_back(Cell);
			}
		for(size_t q = 0; q < vOwnerQ.size(); q++)
		{
			const int Cell = vOwnerQ[q], Cx = Cell % W, Cy = Cell / W;
			static const int s_aDx[4] = {1, -1, 0, 0}, s_aDy[4] = {0, 0, 1, -1};
			for(int d = 0; d < 4; d++)
			{
				const int Nx = Cx + s_aDx[d], Ny = Cy + s_aDy[d];
				if(Nx < 0 || Ny < 0 || Nx >= W || Ny >= H || IsBlock(Nx, Ny) || vNearOwner[Ny * W + Nx] >= 0)
					continue;
				vNearOwner[Ny * W + Nx] = vNearOwner[Cell];
				vOwnerQ.push_back(Ny * W + Nx);
			}
		}
		const auto &&OwnerAt = [&](int x, int y) {
			return vNearOwner[y * W + x];
		};
		const auto &&OutSpots = [&](int Part) {
			const int Room = vRooms[Part];
			std::vector<int> vBest;
			for(int y = std::max(vBoxY0[Room], 0); y <= std::min(vBoxY1[Room], H - 2); y++)
			{
				// the longest run without a gap, so the two outs are really two tiles apart
				std::vector<int> vRow;
				for(int x = std::max(vBoxX0[Room], 0); x <= std::min(vBoxX1[Room], W - 1) + 1; x++)
				{
					if(x <= std::min(vBoxX1[Room], W - 1) && vSafe[y * W + x] && vTiles[y * W + x] == TILE_AIR && IsBlock(x, y + 1))
					{
						vRow.push_back(y * W + x);
						continue;
					}
					if(vRow.size() >= vBest.size())
						vBest = vRow;
					vRow.clear();
				}
			}
			if(vBest.size() >= 3)
				return vBest;
			// the floor of freeze nearest to where the part begins along the way, 5 wide and flat with room over it
			int BestX = -1, BestY = -1, BestOwner = L;
			for(int Fy = 2; Fy + 1 < H; Fy++)
				for(int X0 = 0; X0 + 5 <= W; X0++)
				{
					bool Ok = true;
					for(int x = X0; x < X0 + 5 && Ok; x++)
						Ok = Air(x, Fy - 1) && Air(x, Fy - 2) && vTiles[Fy * W + x] == TILE_FREEZE && (IsBlock(x, Fy + 1) || (Fy + 2 < H && vTiles[(Fy + 1) * W + x] == TILE_FREEZE && IsBlock(x, Fy + 2)));
					if(!Ok)
						continue;
					const int Owner = OwnerAt(X0 + 2, Fy - 1);
					if(Owner < Room || Owner >= BestOwner || vPartOf[Owner] != Part)
						continue;
					BestOwner = Owner;
					BestX = X0;
					BestY = Fy;
				}
			if(BestX >= 0)
			{
				std::vector<int> vRow;
				for(int x = BestX; x < BestX + 5; x++)
				{
					vTiles[BestY * W + x] = TILE_SOLID;
					vRow.push_back((BestY - 1) * W + x);
				}
				return vRow;
			}
			return vBest;
		};
		std::vector<std::vector<int>> vvOut((size_t)Parts);
		for(int p = Cp ? 1 : 0; p < Parts; p++)
			vvOut[p] = OutSpots(p);
		// a part begins at its tele out: the floors before it along the way still send back to the part before
		std::vector<int> vOutOwner((size_t)Parts, -1);
		for(int p = 1; p < Parts; p++)
		{
			vOutOwner[p] = vRooms[p];
			if(!vvOut[p].empty())
			{
				const int Cell = vvOut[p][vvOut[p].size() / 2];
				const int Owner = OwnerAt(Cell % W, Cell / W);
				if(Owner >= 0)
					vOutOwner[p] = Owner;
			}
		}
		const auto &&PartAt = [&](int x, int y) {
			const int Owner = OwnerAt(x, y);
			if(Owner < 0)
				return -1;
			int Part = 0;
			for(int p = 1; p < Parts; p++)
				if(Owner >= vOutOwner[p])
					Part = p;
			return Part;
		};
		// air a tee could stand on without freeze, as left by the repairs on a step: a tele too, but not on the floors to
		// rest on, at the tele outs and in the start and last room, which stay without freeze
		std::vector<bool> vKeepFree((size_t)W * H, false);
		for(int p = 0; p < Parts; p++)
			for(const int Cell : vvOut[p])
			{
				vKeepFree[Cell] = true;
				if(Cell >= W)
					vKeepFree[Cell - W] = true;
			}
		for(const int Room : {vRooms.front(), L - 1})
			for(int y = std::max(vBoxY0[Room] - 1, 0); y <= std::min(vBoxY1[Room] + 1, H - 1); y++)
				for(int x = std::max(vBoxX0[Room] - 1, 0); x <= std::min(vBoxX1[Room] + 1, W - 1); x++)
					vKeepFree[y * W + x] = true;
		std::vector<int> vFloorTele;
		for(int y = 1; y + 1 < H; y++)
			for(int x = 0; x < W; x++)
			{
				const int Cell = y * W + x;
				if(vTiles[Cell] == TILE_AIR && !vSafe[Cell] && !vKeepFree[Cell] &&
					(IsBlock(x, y + 1) || (!IsBlock(x - 1, y) && IsBlock(x - 1, y + 1)) || (!IsBlock(x + 1, y) && IsBlock(x + 1, y + 1))))
				{
					s_vGenTeleType[Cell] = Cp ? TILE_TELECHECKINEVIL : TILE_TELEINEVIL;
					s_vGenTeleNum[Cell] = Cp ? 255 : std::max(PartAt(x, y), 0) + 1;
					continue;
				}
				if(vTiles[Cell] != TILE_FREEZE)
					continue;
				// on a floor: the freeze stack it is in (at most 3 high, so the freeze on the walls stays) has air over it
				// and a block under it, also on the steps of a slope
				int Top = y, Bottom = y;
				while(Top > 0 && vTiles[(Top - 1) * W + x] == TILE_FREEZE)
					Top--;
				while(Bottom + 1 < H && vTiles[(Bottom + 1) * W + x] == TILE_FREEZE)
					Bottom++;
				// and every freeze a tee can rest on: a block right under it, or a block corner under it at a side that
				// is open (a tee standing on the edge of a block has its middle over the freeze next to it); not the
				// outer freeze on the side of a block or a lump of freeze in the air, a tee falls through those
				const bool Floor = Bottom - Top < 3 && Air(x, Top - 1) && IsBlock(x, Bottom + 1);
				const bool Rest = IsBlock(x, y + 1) || (!IsBlock(x - 1, y) && IsBlock(x - 1, y + 1)) || (!IsBlock(x + 1, y) && IsBlock(x + 1, y + 1));
				if(!Floor && !Rest)
					continue;
				const int Part = std::max(PartAt(x, y), 0);
				vFloorTele.push_back(Cell);
				s_vGenTeleType[Cell] = Cp ? TILE_TELECHECKINEVIL : TILE_TELEINEVIL;
				s_vGenTeleNum[Cell] = Cp ? 255 : Part + 1;
			}
		// no freeze left between floor teles: freeze with a tele over it and a tele or a block under it
		for(bool Changed = true; Changed;)
		{
			Changed = false;
			for(int y = 1; y + 1 < H; y++)
				for(int x = 0; x < W; x++)
				{
					const int Cell = y * W + x;
					if(vTiles[Cell] != TILE_FREEZE || s_vGenTeleType[Cell] != 0 || s_vGenTeleType[Cell - W] == 0)
						continue;
					// the whole run of freeze down to the next tele or block, as on the step of a slope; a longer run
					// is the freeze of a wall, a tee slides down it into the tele below
					int Bottom = y;
					while(Bottom + 1 < H && vTiles[(Bottom + 1) * W + x] == TILE_FREEZE && s_vGenTeleType[(Bottom + 1) * W + x] == 0)
						Bottom++;
					if(Bottom - y >= 4 || Bottom + 1 >= H || (!IsBlock(x, Bottom + 1) && s_vGenTeleType[(Bottom + 1) * W + x] == 0))
						continue;
					for(int Fy = y; Fy <= Bottom; Fy++)
					{
						vFloorTele.push_back(Fy * W + x);
						s_vGenTeleType[Fy * W + x] = s_vGenTeleType[Cell - W];
						s_vGenTeleNum[Fy * W + x] = s_vGenTeleNum[Cell - W];
					}
					Changed = true;
				}
		}
		// no freeze under the floor teles
		for(const int Cell : vFloorTele)
			vTiles[Cell] = TILE_AIR;
		// two tele outs over the floor where a part begins, on unfreeze so the tee can move again
		const auto &&PutOut = [&](int Part, unsigned char Type, int Num) {
			std::vector<int> vSpots;
			for(const int Cell : vvOut[Part])
				if(vTiles[Cell] == TILE_AIR && s_vGenTeleType[Cell] == 0)
					vSpots.push_back(Cell);
			if(vSpots.size() < 3)
				str_format(pError, ErrorSize, "Part %d got no floor for its tele out, generate again.", Part + 1);
			const size_t Mid = vSpots.size() >= 3 ? (vSpots.size() - 3) / 2 : 0;
			for(size_t k : {Mid, Mid + 2})
			{
				if(k >= vSpots.size())
					continue;
				// one tile over the floor like in goress, with unfreeze under it too
				int Out = vSpots[k];
				vTiles[Out] = TILE_UNFREEZE;
				if(Out >= W && vTiles[Out - W] == TILE_AIR && s_vGenTeleType[Out - W] == 0)
					Out -= W;
				s_vGenTeleType[Out] = Type;
				s_vGenTeleNum[Out] = Num;
				vTiles[Out] = TILE_UNFREEZE;
			}
		};
		// the checkpoint line at the end of the out floor where the way comes in, from the floor up to the wall over it
		const auto &&CpLine = [&](int Part) {
			const std::vector<int> &vRow = vvOut[Part];
			if(vRow.empty())
				return false;
			const int Y = vRow.front() / W, X0 = vRow.front() % W, X1 = vRow.back() % W;
			const int OwnL = X0 > 0 ? OwnerAt(X0 - 1, Y) : -1, OwnR = X1 + 1 < W ? OwnerAt(X1 + 1, Y) : -1;
			const int X = OwnL >= 0 && (OwnR < 0 || OwnL <= OwnR) ? X0 : X1;
			for(int y = Y; y >= 0 && !IsBlock(X, y); y--)
			{
				s_vGenTeleType[y * W + X] = TILE_TELECHECK;
				s_vGenTeleNum[y * W + X] = Part;
			}
			return true;
		};
		if(Cp)
			for(int p = 1; p < Parts; p++)
			{
				// the line first, the outs then go on the floor beside it
				if(!CpLine(p))
					Line(vRooms[p], vRooms[p] - 1, 0, TILE_TELECHECK, true, p);
				PutOut(p, TILE_TELECHECKOUT, p);
			}
		else
			for(int p = 0; p < Parts; p++)
				PutOut(p, TILE_TELEOUT, p + 1);
	}

	vWrite.assign((size_t)W * H, false);
	for(int i = 0; i < W * H; i++)
		vWrite[i] = vMask[i];
	if(Separated)
		str_copy(pError, "Some selected areas are too thin to join, they stay solid.", ErrorSize);
	return true;
}

void CEditor::GoresRulesFromThisMap()
{
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame)
	{
		str_copy(s_aGoresRules, "The map has no game layer.");
		return;
	}
	std::vector<int> vGame((size_t)pGame->m_Width * pGame->m_Height);
	for(size_t i = 0; i < vGame.size(); i++)
		vGame[i] = pGame->m_pTiles[i].m_Index;
	if(!s_GoresSettingsLoaded)
		LoadGoresSettings(Storage());
	if(MeasureGoresRules(vGame, pGame->m_Width, pGame->m_Height, s_GoresSettings, s_aGoresRules, sizeof(s_aGoresRules)))
		SaveGoresSettings(Storage());
}

void CEditor::GoresRulesFromFile(const char *pPath, int StorageType)
{
	std::vector<int> vGame;
	int W = 0, H = 0;
	if(!ReadMapGameLayer(pPath, StorageType, vGame, W, H) || vGame.empty())
	{
		str_format(s_aGoresRules, sizeof(s_aGoresRules), "Could not read the game layer of %s.", fs_filename(pPath));
		return;
	}
	if(!s_GoresSettingsLoaded)
		LoadGoresSettings(Storage());
	char aReport[224];
	if(MeasureGoresRules(vGame, W, H, s_GoresSettings, aReport, sizeof(aReport)))
		SaveGoresSettings(Storage());
	str_format(s_aGoresRules, sizeof(s_aGoresRules), "%s: %s", fs_filename(pPath), aReport);
}

bool CEditor::CallbackGoresRulesMap(const char *pFilename, int StorageType, void *pUser)
{
	CEditor *pEditor = static_cast<CEditor *>(pUser);
	pEditor->GoresRulesFromFile(pFilename, StorageType);
	pEditor->OnDialogClose();
	pEditor->OpenGoresParts(200.0f, 40.0f); // back to the window, with what was found
	return true;
}

// test: "rules this", "rules PATH", "style NAME", "seed N" (kept), "gen x0 y0 x1 y1" (that area, then Generate)
void CEditor::RunGoresParts(const char *pArgs)
{
	if(!s_GoresSettingsLoaded)
		LoadGoresSettings(Storage());
	if(!str_comp(pArgs, "rules this"))
		GoresRulesFromThisMap();
	else if(str_startswith(pArgs, "rules "))
		GoresRulesFromFile(pArgs + 6, IStorage::TYPE_ALL_OR_ABSOLUTE);
	else if(str_startswith(pArgs, "style "))
	{
		for(const SGoresStyle &Style : s_aGoresStyles)
			if(!str_comp_nocase(Style.m_pName, pArgs + 6))
				ApplyGoresStyle(Style);
	}
	else if(str_startswith(pArgs, "seed "))
	{
		s_GoresSeed = (unsigned)str_toint(pArgs + 5);
		s_GoresKeepSeed = true;
	}
	else if(str_startswith(pArgs, "gen "))
	{
		CDoodadTool::SArea Area;
		if(sscanf(pArgs + 4, "%d %d %d %d", &Area.m_X0, &Area.m_Y0, &Area.m_X1, &Area.m_Y1) == 4)
		{
			m_DoodadTool.m_vPaths.clear();
			m_DoodadTool.m_vAreas.assign(1, Area);
			GenerateGoresParts();
		}
	}
	else if(!str_comp(pArgs, "window"))
		OpenGoresParts(200.0f, 40.0f);
	dbg_msg("gores_parts", "%s | %s | difficulty %d variation %d unhook %d blocks %d %d shapes %d pillars %d lines %d", s_aGoresStatus, s_aGoresRules, s_GoresSettings.m_Difficulty, s_GoresSettings.m_FreezeVar, (int)s_GoresSettings.m_Unhook, s_GoresSettings.m_Blocks2, s_GoresSettings.m_Blocks3, s_GoresSettings.m_Shapes, s_GoresSettings.m_Structures, s_GoresSettings.m_ThinWalls);
}

void CEditor::OpenGoresParts(float X, float Y)
{
	static SPopupMenuId s_PopupGoresPartsId;
	if(Ui()->IsPopupOpen(&s_PopupGoresPartsId))
		return;
	m_DoodadTool.m_SelectingArea = false;
	m_DoodadTool.m_PathGenerated = true; // opening the window keeps the drawn ways
	m_DoodadTool.m_DrawingPath = false;
	s_aGoresStatus[0] = '\0';
	if(!s_GoresSettingsLoaded)
		LoadGoresSettings(Storage());
	Ui()->DoPopupMenu(&s_PopupGoresPartsId, X, Y, 330.0f, 402.0f, this, PopupGoresParts);
}

void CEditor::GenerateGoresParts()
{
	m_DoodadTool.m_PathGenerated = true;
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame || !Map()->m_pGameGroup)
	{
		str_copy(s_aGoresStatus, "The map has no game layer.");
		return;
	}
	// a drawn way: the generated way follows it, in a band around the drawn ways instead of the selected areas
	const std::vector<CDoodadTool::SPath> &vPaths = m_DoodadTool.m_vPaths;
	const bool PathMode = !vPaths.empty() && !vPaths[0].m_Second && vPaths[0].m_vPoints.size() >= 2;
	const int Band = 12, Margin = Band + 6;
	if(!PathMode && m_DoodadTool.m_vAreas.empty())
	{
		str_copy(s_aGoresStatus, "Select an area or draw a way first.");
		return;
	}

	// all selected areas are one shape with one structure in it
	int X0 = pGame->m_Width, Y0 = pGame->m_Height, X1 = -1, Y1 = -1;
	if(PathMode)
		for(const CDoodadTool::SPath &Path : vPaths)
			for(const ivec2 &Point : Path.m_vPoints)
			{
				// the drawn second ways only with the 2nd way on
				if(Path.m_Second && !s_GoresSettings.m_SecondWay)
					break;
				X0 = std::min(X0, std::max(Point.x - Margin, 0));
				Y0 = std::min(Y0, std::max(Point.y - Margin, 0));
				X1 = std::max(X1, std::min(Point.x + Margin, pGame->m_Width - 1));
				Y1 = std::max(Y1, std::min(Point.y + Margin, pGame->m_Height - 1));
			}
	for(const CDoodadTool::SArea &Area : m_DoodadTool.m_vAreas)
	{
		if(PathMode)
			break;
		X0 = std::min(X0, std::max(Area.m_X0, 0));
		Y0 = std::min(Y0, std::max(Area.m_Y0, 0));
		X1 = std::max(X1, std::min(Area.m_X1, pGame->m_Width - 1));
		Y1 = std::max(Y1, std::min(Area.m_Y1, pGame->m_Height - 1));
	}
	const int W = X1 - X0 + 1, H = Y1 - Y0 + 1;
	if(W <= 0 || H <= 0)
	{
		str_copy(s_aGoresStatus, "The selected areas are outside of the map.");
		return;
	}
	std::vector<bool> vMask((size_t)W * H, false);
	std::vector<std::vector<int>> vvDrawn;
	if(PathMode)
	{
		for(const CDoodadTool::SPath &Path : vPaths)
		{
			if(Path.m_Second && !s_GoresSettings.m_SecondWay)
				continue;
			std::vector<int> vCells;
			for(const ivec2 &Point : Path.m_vPoints)
			{
				if(Point.x < X0 || Point.y < Y0 || Point.x > X1 || Point.y > Y1)
					continue;
				vCells.push_back((Point.y - Y0) * W + (Point.x - X0));
				for(int y = std::max(Point.y - Band, Y0); y <= std::min(Point.y + Band, Y1); y++)
					for(int x = std::max(Point.x - Band, X0); x <= std::min(Point.x + Band, X1); x++)
						if((x - Point.x) * (x - Point.x) + (y - Point.y) * (y - Point.y) <= Band * Band)
							vMask[(y - Y0) * W + (x - X0)] = true;
			}
			vvDrawn.push_back(vCells);
		}
		// no open gap between two stretches of the band that would be a way of its own: gaps up to about ten wide and
		// the holes closed in by the band become part of it, so they are filled
		const int Close = 5;
		const auto &&Bfs = [&](const std::vector<bool> &vFrom, std::vector<int> &vDist) {
			vDist.assign((size_t)W * H, -1);
			std::vector<int> vQ;
			for(int Cell = 0; Cell < W * H; Cell++)
				if(vFrom[Cell])
				{
					vDist[Cell] = 0;
					vQ.push_back(Cell);
				}
			for(size_t q = 0; q < vQ.size(); q++)
			{
				const int Cell = vQ[q], x = Cell % W, y = Cell / W;
				if(vDist[Cell] >= Close)
					continue;
				for(int Dy = -1; Dy <= 1; Dy++)
					for(int Dx = -1; Dx <= 1; Dx++)
					{
						const int Nx = x + Dx, Ny = y + Dy;
						if(Nx >= 0 && Ny >= 0 && Nx < W && Ny < H && vDist[Ny * W + Nx] < 0)
						{
							vDist[Ny * W + Nx] = vDist[Cell] + 1;
							vQ.push_back(Ny * W + Nx);
						}
					}
			}
		};
		std::vector<int> vGrow, vShrink;
		Bfs(vMask, vGrow);
		std::vector<bool> vOut((size_t)W * H);
		for(int Cell = 0; Cell < W * H; Cell++)
			vOut[Cell] = vGrow[Cell] < 0;
		Bfs(vOut, vShrink);
		for(int Cell = 0; Cell < W * H; Cell++)
			if(vShrink[Cell] < 0 && vGrow[Cell] >= 0 && Cell % W > 0 && Cell % W < W - 1 && Cell / W > 0 && Cell / W < H - 1)
				vMask[Cell] = true;
		std::vector<int> vComp((size_t)W * H, -1);
		for(int Start = 0; Start < W * H; Start++)
		{
			if(vMask[Start] || vComp[Start] >= 0)
				continue;
			std::vector<int> vQ = {Start};
			vComp[Start] = Start;
			bool Border = false;
			for(size_t q = 0; q < vQ.size(); q++)
			{
				const int Cell = vQ[q], x = Cell % W, y = Cell / W;
				Border |= x == 0 || y == 0 || x == W - 1 || y == H - 1;
				const int aNb[4] = {x > 0 ? Cell - 1 : -1, x < W - 1 ? Cell + 1 : -1, y > 0 ? Cell - W : -1, y < H - 1 ? Cell + W : -1};
				for(const int Nb : aNb)
					if(Nb >= 0 && !vMask[Nb] && vComp[Nb] < 0)
					{
						vComp[Nb] = Start;
						vQ.push_back(Nb);
					}
			}
			if(!Border)
				for(const int Cell : vQ)
					vMask[Cell] = true;
		}
	}
	else
		for(const CDoodadTool::SArea &Area : m_DoodadTool.m_vAreas)
			for(int y = std::max(Area.m_Y0, Y0); y <= std::min(Area.m_Y1, Y1); y++)
				for(int x = std::max(Area.m_X0, X0); x <= std::min(Area.m_X1, X1); x++)
					vMask[(y - Y0) * W + (x - X0)] = true;

	if(!s_GoresKeepSeed)
		s_GoresSeed = std::random_device{}() % 1000000 + 1;
	// Creativity: more shapes, pillars and hook lines and fewer plain blocks (5 = the numbers as they are set)
	SGoresSettings Used = s_GoresSettings;
	{
		const float More = 0.5f + std::clamp(Used.m_Creativity, 0, 10) / 10.0f, Less = 1.5f - std::clamp(Used.m_Creativity, 0, 10) / 10.0f;
		const auto &&Scale = [](int v, float f) { return std::clamp((int)std::lround(v * f), 0, 100); };
		Used.m_Shapes = Scale(Used.m_Shapes, More);
		Used.m_Structures = Scale(Used.m_Structures, More);
		Used.m_HookLines = Scale(Used.m_HookLines, More);
		Used.m_Blocks2 = Scale(Used.m_Blocks2, Less);
		Used.m_Blocks3 = Scale(Used.m_Blocks3, Less);
	}
	// Quality: 1 + N ways from the seed, the one whose measured numbers (as "Rules from a map" measures) are closest to
	// the settings is kept
	std::vector<unsigned char> vTiles;
	std::vector<bool> vWrite;
	std::vector<unsigned char> vBestTeleType, vBestTeleNum;
	std::vector<vec2> vBestWay;
	int Parts = 0, Tries = 0, BestScore = 0;
	char aError[128] = "";
	const int Attempts = 1 + std::clamp(s_GoresSettings.m_Quality, 0, 10);
	for(int Attempt = 0; Attempt < Attempts; Attempt++)
	{
		std::mt19937 Rng(s_GoresSeed + Attempt * 7919u);
		std::vector<unsigned char> vTryTiles;
		std::vector<bool> vTryWrite;
		int TryParts = 0;
		char aTryError[128] = "";
		if(!::GenerateGoresParts(Used, W, H, vMask, Rng, vTryTiles, vTryWrite, TryParts, aTryError, sizeof(aTryError), vvDrawn))
		{
			if(Tries == 0)
				str_copy(aError, aTryError);
			continue;
		}
		int Score = TryParts * 1000;
		if(Attempts > 1)
		{
			std::vector<int> vMeasure((size_t)W * H);
			for(size_t i = 0; i < vMeasure.size(); i++)
				vMeasure[i] = vTryWrite[i] ? (int)vTryTiles[i] : (int)TILE_SOLID;
			SGoresSettings Measured = s_GoresSettings;
			char aReport[256];
			if(MeasureGoresRules(vMeasure, W, H, Measured, aReport, sizeof(aReport)))
				Score -= 3 * std::abs(Measured.m_Difficulty - s_GoresSettings.m_Difficulty) + std::abs(Measured.m_Blocks2 - Used.m_Blocks2) + std::abs(Measured.m_Blocks3 - Used.m_Blocks3) +
					 std::abs(Measured.m_Shapes - Used.m_Shapes) + std::abs(Measured.m_Structures - Used.m_Structures) + std::abs(Measured.m_ThinWalls - Used.m_ThinWalls);
		}
		if(Tries == 0 || Score > BestScore)
		{
			BestScore = Score;
			vTiles = std::move(vTryTiles);
			vWrite = std::move(vTryWrite);
			Parts = TryParts;
			str_copy(aError, aTryError);
			vBestTeleType = s_vGenTeleType;
			vBestTeleNum = s_vGenTeleNum;
			vBestWay = s_vGoresWay;
		}
		Tries++;
	}
	if(Tries == 0)
	{
		str_copy(s_aGoresStatus, aError);
		return;
	}
	s_vGenTeleType = vBestTeleType;
	s_vGenTeleNum = vBestTeleNum;
	// the route: the way the generator laid through the area
	ClearGenRoutes();
	str_copy(m_aGenRouteMap, Map()->m_aFilename);
	{
		SGenRoute Route;
		for(const vec2 &p : vBestWay)
		{
			Route.m_vPoints.push_back(vec2((X0 + p.x) * 32.0f + 16.0f, (Y0 + p.y) * 32.0f + 16.0f));
			Route.m_vColors.push_back(ColorRGBA(0.3f, 1.0f, 0.5f, 0.9f));
		}
		if(!Route.m_vPoints.empty())
			m_vGenRoutes.push_back(std::move(Route));
	}
	for(int y = 0; y < H; y++)
	{
		for(int x = 0; x < W; x++)
		{
			if(!vWrite[y * W + x])
				continue;
			pGame->SetTile(X0 + x, Y0 + y, CTile{vTiles[y * W + x]});
			// old front tiles in the area would mix with the new parts
			if(Map()->m_pFrontLayer && x + X0 < Map()->m_pFrontLayer->m_Width && y + Y0 < Map()->m_pFrontLayer->m_Height && Map()->m_pFrontLayer->GetTile(X0 + x, Y0 + y).m_Index != TILE_AIR)
				Map()->m_pFrontLayer->CLayerTiles::SetTile(X0 + x, Y0 + y, CTile{TILE_AIR}); // NOLINT(bugprone-parent-virtual-call)
		}
	}

	const int GameGroupIndex = std::find(Map()->m_vpGroups.begin(), Map()->m_vpGroups.end(), Map()->m_pGameGroup) - Map()->m_vpGroups.begin();
	// the teles of the floors: a tele layer is made when there is none, old teles in the area would mix with the new parts
	const bool AnyTele = std::any_of(s_vGenTeleType.begin(), s_vGenTeleType.end(), [](unsigned char Type) { return Type != 0; });
	if(AnyTele && !Map()->m_pTeleLayer)
	{
		std::shared_ptr<CLayerTele> pNewTele = std::make_shared<CLayerTele>(Map(), pGame->m_Width, pGame->m_Height);
		Map()->MakeTeleLayer(pNewTele);
		Map()->m_pGameGroup->AddLayer(pNewTele);
		Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), GameGroupIndex, (int)Map()->m_pGameGroup->m_vpLayers.size() - 1));
	}
	if(std::shared_ptr<CLayerTele> pTele = Map()->m_pTeleLayer)
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				if(!vWrite[y * W + x] || X0 + x >= pTele->m_Width || Y0 + y >= pTele->m_Height)
					continue;
				const int Type = s_vGenTeleType.empty() ? 0 : s_vGenTeleType[y * W + x];
				const int Index = (Y0 + y) * pTele->m_Width + X0 + x;
				if(Type != 0 || pTele->m_pTeleTile[Index].m_Type != 0)
					pTele->SetTeleTile(X0 + x, Y0 + y, Type, s_vGenTeleNum[y * W + x]);
			}
	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(Map(), GameGroupIndex), "Gores parts");
	Map()->OnModify();
	if(aError[0] != '\0')
		str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "Made %d parts. %s", Parts, aError);
	else if(Parts < s_GoresSettings.m_Parts)
		str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "The area is small, made %d parts (seed %u).", Parts, s_GoresSeed);
	else
		str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "Made %d parts (seed %u, best of %d). Generate again for another way.", Parts, s_GoresSeed, Tries);
}

CUi::EPopupMenuFunctionResult CEditor::PopupGoresParts(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUi *pUi = pEditor->Ui();
	SGoresSettings &Settings = s_GoresSettings;
	const SGoresSettings Before = Settings;
	CUIRect Row, Button;

	View.HSplitTop(14.0f, &Row, &View);
	{
		// Random: new numbers for everything from the 2x2 blocks to the hook lines
		static int s_RandomButton = 0;
		CUIRect RandomButton;
		Row.VSplitRight(50.0f, nullptr, &RandomButton);
		if(pEditor->DoButton_Ex(&s_RandomButton, "Random", 0, &RandomButton, BUTTONFLAG_LEFT, "Random numbers for the 2x2 and 3x3 blocks, shapes, structures, thin walls, freeze variation, hook lines, variety and creativity. Generate makes the parts with them.", IGraphics::CORNER_ALL))
		{
			std::mt19937 Rng(std::random_device{}());
			const auto &&Rand = [&](int Lo, int Hi) { return std::uniform_int_distribution<int>(Lo, Hi)(Rng); };
			Settings.m_Blocks2 = Rand(0, 10);
			Settings.m_Blocks3 = Rand(0, 10);
			Settings.m_Shapes = Rand(0, 10);
			Settings.m_Structures = Rand(0, 10);
			Settings.m_ThinWalls = Rand(0, 10);
			Settings.m_FreezeVar = Rand(0, 10);
			Settings.m_HookLines = Rand(0, 10);
			Settings.m_Variety = Rand(0, 10);
			Settings.m_Creativity = Rand(0, 10);
			str_copy(s_aGoresStatus, "Random numbers set, Generate makes the parts with them");
		}
	}
	pUi->DoLabel(&Row, "Gores parts BETA 0.4", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	// ---- fixed at the bottom: the way / area buttons, Generate and the status ----
	{
		static int s_AreaButton, s_DeselectButton, s_GenerateButton;
		View.HSplitBottom(14.0f, &View, &Row);
		const float ButtonWidth = (Row.w - 4.0f) / 3.0f;
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !pEditor->m_DoodadTool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select on the map, the same areas as the doodads use. Drag to select, hold shift and drag to deselect that part, right click an area to deselect it, right click elsewhere to finish.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = true;
			pEditor->m_DoodadTool.m_DrawingPath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect area", 0, &Button, BUTTONFLAG_LEFT, "Deselect all areas.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_vAreas.clear();
			pEditor->m_DoodadTool.Save();
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_GenerateButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Replace the game tiles in each selected area with one winding way from the start to the finish through the whole area, with floors to rest on between the parts. Ctrl+Z undoes it.", IGraphics::CORNER_ALL))
			pEditor->GenerateGoresParts();
		View.HSplitBottom(4.0f, &View, nullptr);

		static int s_DrawButton, s_ClearPathButton;
		View.HSplitBottom(14.0f, &View, &Row);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_DrawButton, "Draw way", !pEditor->m_DoodadTool.m_vPaths.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and draw the way on the map from the start to the finish, the generated way follows it with the freeze, hooks and floors around it. Hold shift to draw a second, harder way from one spot of the way to a later one. Right click a way to remove it, right click elsewhere to finish.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_DrawingPath = true;
			pEditor->m_DoodadTool.m_SelectingArea = false;
			pEditor->m_DoodadTool.m_RacePath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Ex(&s_ClearPathButton, "Clear ways", 0, &Row, BUTTONFLAG_LEFT, "Remove the drawn ways, the selected areas are used again. Ctrl+Z brings them back.", IGraphics::CORNER_ALL))
		{
			if(!pEditor->m_DoodadTool.m_vPaths.empty())
				pEditor->m_DoodadTool.PushPathUndo();
			pEditor->m_DoodadTool.m_vPaths.clear();
			pEditor->m_DoodadTool.Save();
		}
		View.HSplitBottom(4.0f, &View, nullptr);

		View.HSplitBottom(22.0f, &View, &Row);
		char aInfo[256];
		if(s_aGoresStatus[0] != '\0')
			str_copy(aInfo, s_aGoresStatus);
		else if(!pEditor->m_DoodadTool.m_vPaths.empty() && !pEditor->m_DoodadTool.m_vPaths[0].m_Second)
			str_format(aInfo, sizeof(aInfo), "A way drawn, %d second ways%s, the areas are not used", (int)pEditor->m_DoodadTool.m_vPaths.size() - 1, Settings.m_SecondWay ? "" : " (2nd way off)");
		else
			str_format(aInfo, sizeof(aInfo), "%d areas selected", (int)pEditor->m_DoodadTool.m_vAreas.size());
		pUi->DoLabel(&Row, aInfo, 9.0f, TEXTALIGN_TL, {.m_MaxWidth = Row.w});
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	{
		// drawing a second way turns the 2nd way on
		static int s_LastSeconds = 0;
		int Seconds = 0;
		for(const CDoodadTool::SPath &Path : pEditor->m_DoodadTool.m_vPaths)
			Seconds += Path.m_Second;
		if(Seconds > s_LastSeconds)
			Settings.m_SecondWay = true;
		s_LastSeconds = Seconds;
	}

	// ---- the settings scroll (like the race parts window): drag the bar, drag an empty spot, or the mouse wheel ----
	static float s_ScrollY = 0.0f, s_ContentH = 0.0f;
	static bool s_DragBar = false, s_DragContent = false;
	static float s_DragStartMouse = 0.0f, s_DragStartScroll = 0.0f;
	CUIRect Clip = View, Rail;
	Clip.VSplitRight(10.0f, &Clip, &Rail);
	Rail.VSplitLeft(2.0f, nullptr, &Rail);
	const float MaxScroll = std::max(0.0f, s_ContentH - Clip.h);
	{
		if(pUi->MouseInside(&View))
		{
			if(pEditor->Input()->KeyPress(KEY_MOUSE_WHEEL_UP))
				s_ScrollY -= 40.0f;
			if(pEditor->Input()->KeyPress(KEY_MOUSE_WHEEL_DOWN))
				s_ScrollY += 40.0f;
		}
		const float Bar = MaxScroll > 0.0f ? std::max(20.0f, Rail.h * Clip.h / s_ContentH) : Rail.h;
		CUIRect Thumb = Rail;
		Thumb.h = Bar;
		const bool Down = pUi->MouseButton(0);
		if(Down && !s_DragBar && !s_DragContent && pUi->MouseButtonClicked(0))
		{
			Thumb.y = Rail.y + (MaxScroll > 0.0f ? (Rail.h - Bar) * s_ScrollY / MaxScroll : 0.0f);
			if(pUi->MouseInside(&Rail))
			{
				s_DragBar = true;
				if(!pUi->MouseInside(&Thumb))
					s_ScrollY = MaxScroll * std::clamp((pUi->MouseY() - Rail.y - Bar / 2.0f) / std::max(1.0f, Rail.h - Bar), 0.0f, 1.0f);
			}
			else if(pUi->MouseInside(&Clip) && pUi->HotItem() == nullptr)
				s_DragContent = true;
			s_DragStartMouse = pUi->MouseY();
			s_DragStartScroll = s_ScrollY;
		}
		if(!Down)
			s_DragBar = s_DragContent = false;
		if(s_DragBar && MaxScroll > 0.0f)
			s_ScrollY = s_DragStartScroll + (pUi->MouseY() - s_DragStartMouse) * MaxScroll / std::max(1.0f, Rail.h - Bar);
		if(s_DragContent)
			s_ScrollY = s_DragStartScroll - (pUi->MouseY() - s_DragStartMouse);
		s_ScrollY = std::clamp(s_ScrollY, 0.0f, MaxScroll);
		Thumb.y = Rail.y + (MaxScroll > 0.0f ? (Rail.h - Bar) * s_ScrollY / MaxScroll : 0.0f);
		Rail.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.25f), IGraphics::CORNER_ALL, 4.0f);
		if(MaxScroll > 0.0f)
			Thumb.Draw(s_DragBar ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.6f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.35f), IGraphics::CORNER_ALL, 4.0f);
	}
	pUi->ClipEnable(&Clip);
	View = Clip;
	View.y -= s_ScrollY;
	View.h = 100000.0f;
	const float ContentTop = View.y;
	SLabelProperties Props;
	Props.m_MaxWidth = View.w - 4.0f;

	static int s_aIds[64];
	static int s_aButtons[64];
	int NextId = 0, NextButton = 0;
	const auto &&NextRow = [&](float h, float Gap = 2.0f) {
		View.HSplitTop(Gap, nullptr, &View);
		View.HSplitTop(h, &Row, &View);
		return Row;
	};
	const auto &&Title = [&](const char *pText) {
		NextRow(13.0f, 6.0f);
		pUi->DoLabel(&Row, pText, 10.0f, TEXTALIGN_ML);
	};
	const auto &&Text = [&](const char *pText, float h) {
		NextRow(h);
		pUi->DoLabel(&Row, pText, 8.0f, TEXTALIGN_TL, Props);
	};
	const auto &&Value = [&](CUIRect *pRect, const char *pLabel, int &v, int Min, int Max, const char *pTip) {
		v = pEditor->UiDoValueSelector(&s_aIds[NextId++], pRect, pLabel, v, Min, Max, 1, 1.0f, pTip, false, false, IGraphics::CORNER_ALL).m_Value;
	};
	const auto &&Pair = [&](const char *pLabelA, int &A, int MinA, int MaxA, const char *pTipA, const char *pLabelB, int &B, int MinB, int MaxB, const char *pTipB) {
		NextRow(16.0f);
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		Value(&Left, pLabelA, A, MinA, MaxA, pTipA);
		Value(&Row, pLabelB, B, MinB, MaxB, pTipB);
	};
	const auto &&Toggle = [&](CUIRect *pRect, const char *pOn, const char *pOff, bool &v, const char *pTip) {
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], v ? pOn : pOff, v, pRect, BUTTONFLAG_LEFT, pTip, IGraphics::CORNER_ALL))
			v = !v;
	};

	// ---- presets ----
	Title("Presets");
	static CLineInputBuffered<32> s_PresetName;
	static int s_DeleteArmed = -1;
	static int64_t s_DeleteTime = 0;
	static std::array<int, 4> s_aPresetIds[32];
	for(int p = 0; p < (int)s_vGoresPresets.size() && p < 32; p++)
	{
		NextRow(16.0f);
		CUIRect Load, Up, Over, Del;
		Row.VSplitRight(30.0f, &Row, &Del);
		Row.VSplitRight(2.0f, &Row, nullptr);
		Row.VSplitRight(40.0f, &Row, &Over);
		Row.VSplitRight(2.0f, &Row, nullptr);
		Row.VSplitRight(30.0f, &Load, &Up);
		Load.VSplitRight(2.0f, &Load, nullptr);
		char aName[64];
		str_format(aName, sizeof(aName), "%d. %s", p + 1, s_vGoresPresets[p].m_Name.c_str());
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][0], aName, SameGoresSettings(Settings, s_vGoresPresets[p].m_Settings), &Load, BUTTONFLAG_LEFT, "Load this preset (all settings).", IGraphics::CORNER_ALL))
		{
			Settings = s_vGoresPresets[p].m_Settings;
			str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "Loaded %s", s_vGoresPresets[p].m_Name.c_str());
		}
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][1], "1st", p == 0, &Up, BUTTONFLAG_LEFT, "Make this the first preset (the one the window can start with).", IGraphics::CORNER_ALL) && p > 0)
		{
			std::rotate(s_vGoresPresets.begin(), s_vGoresPresets.begin() + p, s_vGoresPresets.begin() + p + 1);
			SaveGoresSettings(pEditor->Storage());
		}
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][2], "Save", false, &Over, BUTTONFLAG_LEFT, "Save the current settings into this preset.", IGraphics::CORNER_ALL))
		{
			s_vGoresPresets[p].m_Settings = Settings;
			SaveGoresSettings(pEditor->Storage());
			str_format(s_aGoresStatus, sizeof(s_aGoresStatus), "Saved into %s", s_vGoresPresets[p].m_Name.c_str());
		}
		const bool Armed = s_DeleteArmed == p && time_get() - s_DeleteTime < 3 * time_freq();
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][3], Armed ? "Sure?" : "X", Armed, &Del, BUTTONFLAG_LEFT, "Delete this preset (click twice).", IGraphics::CORNER_ALL))
		{
			if(Armed)
			{
				s_vGoresPresets.erase(s_vGoresPresets.begin() + p);
				SaveGoresSettings(pEditor->Storage());
				s_DeleteArmed = -1;
				break;
			}
			s_DeleteArmed = p;
			s_DeleteTime = time_get();
		}
	}
	NextRow(16.0f);
	{
		CUIRect Box;
		Row.VSplitRight(70.0f, &Box, &Button);
		Box.VSplitRight(2.0f, &Box, nullptr);
		pEditor->DoEditBox(&s_PresetName, &Box, 10.0f, IGraphics::CORNER_ALL, "The new preset's name.");
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Save new", false, &Button, BUTTONFLAG_LEFT, "Save the current settings as a new preset (with the name on the left).", IGraphics::CORNER_ALL))
		{
			char aName[40];
			if(s_PresetName.IsEmpty())
				str_format(aName, sizeof(aName), "Preset %d", (int)s_vGoresPresets.size() + 1);
			else
				str_copy(aName, s_PresetName.GetString());
			s_vGoresPresets.push_back({aName, Settings});
			SaveGoresSettings(pEditor->Storage());
			s_PresetName.Clear();
		}
	}
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Default settings", false, &Left, BUTTONFLAG_LEFT, "All settings back to the built-in defaults.", IGraphics::CORNER_ALL))
			Settings = SGoresSettings();
		const bool OldStart = s_GoresStartPreset;
		Toggle(&Row, "Open with 1st preset: on", "Open with 1st preset: off", s_GoresStartPreset, "On: when the editor starts, the gores settings are your first saved preset. Off: the settings you used last. (Default settings are always the built-in ones.)");
		if(OldStart != s_GoresStartPreset)
			SaveGoresSettings(pEditor->Storage());
	}

	// ---- styles ----
	Title("Style (sets the gameplay numbers)");
	for(int r = 0; r < 2; r++)
	{
		NextRow(16.0f);
		const float Bw = (Row.w - 4.0f) / 3.0f;
		for(int k = 0; k < 3; k++)
		{
			CUIRect B;
			Row.VSplitLeft(Bw, &B, &Row);
			Row.VSplitLeft(2.0f, nullptr, &Row);
			const SGoresStyle &Style = s_aGoresStyles[r * 3 + k];
			const bool On = Settings.m_Difficulty == Style.m_Difficulty && Settings.m_DiffCurve == Style.m_DiffCurve && Settings.m_Blocks2 == Style.m_Blocks2 && Settings.m_Shapes == Style.m_Shapes && Settings.m_FreezeVar == Style.m_FreezeVar;
			if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], Style.m_pName, On, &B, BUTTONFLAG_LEFT, Style.m_pTip, IGraphics::CORNER_ALL))
				ApplyGoresStyle(Style);
		}
	}

	// ---- gameplay ----
	Title("Gameplay (0-10)");
	Pair("Difficulty", Settings.m_Difficulty, 1, 10, "How hard: the air between the freeze (9 on 1, 1 on 10), the hook blocks and the unhook.", "Curve", Settings.m_DiffCurve, 0, 10, "How much harder and easier stretches take turns along the way.");
	Pair("Variety", Settings.m_Variety, 0, 10, "How different the parts are from each other: 0 = the whole way in one style, 10 = each part its own (how much it swings, its freeze, its favourite hook blocks).", "Creativity", Settings.m_Creativity, 0, 10, "More shapes, pillars and hook lines instead of plain 2x2 / 3x3 blocks (5 = the numbers as set below).");
	Pair("Quality", Settings.m_Quality, 0, 10, "1 + this many ways are made from the seed and the one closest to the settings (measured like Rules from a map) is kept. Higher is slower.", "Parts", Settings.m_Parts, 1, 50, "How many parts (floors to rest on split the way).");
	NextRow(16.0f);
	{
		CUIRect A, B;
		Row.VSplitLeft((Row.w - 4.0f) / 3.0f, &A, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitMid(&B, &Row, 2.0f);
		Toggle(&A, "Unhook: on", "Unhook: off", Settings.m_Unhook, "Some walls can not be hooked (more when harder).");
		Toggle(&B, "Solo: on", "Solo: off", Settings.m_Solo, "The parts are solo parts.");
		Toggle(&Row, "2nd way: on", "2nd way: off", Settings.m_SecondWay, "Every part gets a second way, shorter but narrower and with walls mostly not to hook (drawn second ways with shift).");
	}

	// ---- blocks ----
	Title("Blocks and freeze (how many on the whole way)");
	Pair("2x2 blocks", Settings.m_Blocks2, 0, 100, "Small hook blocks wrapped in freeze.", "3x3 blocks", Settings.m_Blocks3, 0, 100, "Bigger hook blocks wrapped in freeze.");
	Pair("Shapes", Settings.m_Shapes, 0, 100, "Bars, L, T and + shapes.", "Pillars", Settings.m_Structures, 0, 100, "Structures from a wall that the way goes around.");
	Pair("Thin walls", Settings.m_ThinWalls, 0, 100, "Thin walls and freeze lines hanging into the way.", "Hook lines", Settings.m_HookLines, 0, 100, "T stoppers and pairs of hook lines.");
	Pair("Freeze var.", Settings.m_FreezeVar, 0, 10, "Freeze variation: a second freeze layer and lumps of freeze where the way is wide.", "Floors", Settings.m_FloorMode, 0, 2, "What the floors of freeze are: 0 freeze, 1 tele back to the start of the part, 2 checkpoint tele.");

	// ---- rules from a map ----
	Title("Rules from a map");
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "This map", 0, &Left, BUTTONFLAG_LEFT, "Measure the open map's game layer (air between the freeze, freeze thickness, unhook, floating blocks, shapes, pillars, freeze lines) and set the numbers to match it. Parts, floors, solo and the 2nd way stay.", IGraphics::CORNER_ALL))
			pEditor->GoresRulesFromThisMap();
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Map file...", 0, &Row, BUTTONFLAG_LEFT, "Choose a map file and set the numbers to match its game layer, so new parts feel like that map (they are still new, nothing is copied).", IGraphics::CORNER_ALL))
		{
			pUi->ClipDisable();
			pEditor->m_FileBrowser.ShowFileDialog(IStorage::TYPE_ALL, CFileBrowser::EFileType::MAP, "Gores rules from a map", "Use", "maps", "", CallbackGoresRulesMap, pEditor);
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	Text(s_aGoresRules[0] ? s_aGoresRules : "No map measured yet.", 30.0f);

	// ---- the route of the last generation on the map ----
	NextRow(16.0f, 6.0f);
	if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], g_Config.m_EdShowGenRoute ? "Show route on the map: on" : "Show route on the map: off", g_Config.m_EdShowGenRoute, &Row, BUTTONFLAG_LEFT, "After generating, the map shows the way the generator laid through the area (green line, start green, end red).", IGraphics::CORNER_ALL))
		g_Config.m_EdShowGenRoute ^= 1;

	// ---- seed ----
	Title("Seed");
	NextRow(16.0f);
	{
		CUIRect Label, Keep;
		Row.VSplitLeft((Row.w - 4.0f) / 3.0f, &Label, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitMid(&Keep, &Row, 2.0f);
		char aSeed[64];
		str_format(aSeed, sizeof(aSeed), "Seed: %u", s_GoresSeed);
		pUi->DoLabel(&Label, aSeed, 10.0f, TEXTALIGN_ML);
		Toggle(&Keep, "Keep seed: on", "Keep seed: off", s_GoresKeepSeed, "On: Generate uses this seed again, so the same settings make the same way. Off: a new seed every time.");
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Next seed", 0, &Row, BUTTONFLAG_LEFT, "Take the next seed (and keep it).", IGraphics::CORNER_ALL))
		{
			s_GoresSeed++;
			s_GoresKeepSeed = true;
		}
	}

	s_ContentH = View.y - ContentTop + 4.0f;
	pUi->ClipDisable();
	if(!SameGoresSettings(Before, Settings))
		SaveGoresSettings(pEditor->Storage());
	return CUi::POPUP_KEEP_OPEN;
}

