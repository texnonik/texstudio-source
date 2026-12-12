// TexStudio race parts: the toolbar tool that puts generated rocket race parts (texstudio_race_plan.cpp) into the
// selected areas of the game layer.

#include "editor.h"
#include "editor_actions.h"
#include "mapitems/layer_front.h"
#include "texstudio_race_plan.h"

#include <base/fs.h>
#include <base/io.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/shared/datafile.h>
#include <engine/storage.h>

#include <game/client/lineinput.h>
#include <game/client/ui_scrollregion.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

static char s_aRaceStatus[1024] = "Select areas, then Generate.";
static char s_aRaceRules[2][1024] = {"", ""}; // what the last "rules from a map" found, per kind
static int s_RaceSeed = 1;
static bool s_RaceKeepSeed = false; // the test cvar or the "Keep seed" button: the shown seed is used again
static bool s_RaceSeedLocked = false; // "Keep seed" in the window
// two kinds share this tool: 0 race parts (the rocket button), 1 gores (the Gores gen button); each has its own options,
// presets and files (editor/race_*.txt, editor/gores_*.txt)
static int s_RaceKind = 0;
static SRaceOptions s_aRaceOpt[2]; // the window's options (saved in editor/race_options.txt / gores_options.txt)
static SRaceOptions &RaceOpt() { return s_aRaceOpt[s_RaceKind]; }
static const char *RaceFile(const char *pWhat, char *pBuf, int Size)
{
	str_format(pBuf, Size, "editor/%s_%s.txt", s_RaceKind ? "gores" : "race", pWhat);
	return pBuf;
}
// the built-in settings of each kind: gores has lower tunnels and narrow shafts, freeze on the walls, no grenades
static SRaceOptions DefaultRaceOptions(int Kind)
{
	SRaceOptions o;
	if(Kind == 1)
	{
		o.m_Gores = 1;
		o.m_MinHeight = 5;
		o.m_MaxHeight = 9;
		o.m_MinShaft = 5;
		o.m_MaxShaft = 8;
		o.m_StepMin = 10;
		o.m_StepMax = 25;
		o.m_MinRoomW = 18;
		o.m_MaxRoomW = 36;
		o.m_MinRoomH = 12;
		o.m_MaxRoomH = 24;
		o.m_Rooms = 15;
		o.m_Platforms = 30;
		o.m_Death = 0;
		o.m_Unhook = 30;
		o.m_HookUse = 10;
		o.m_GrenadeUse = 0;
		o.m_DoubleUse = 0;
		o.m_GrenadeAt = -1;
		o.m_Freeze = 80;
		o.m_FreezeMin = 1;
		o.m_FreezeMax = 2;
	}
	return o;
}

// a new random seed (kept small, so it can be typed into the seed field)
static int NewRaceSeed() { return (int)(std::random_device{}() % 999999u) + 1; }

// the options as "name value" lines, with their ranges
struct SRaceOptField
{
	const char *m_pName;
	int *m_pValue;
	int m_Min, m_Max;
};
static int s_RaceDiag; // the bool option as an int while the list is used
static std::vector<SRaceOptField> RaceOptFields(SRaceOptions &o)
{
	s_RaceDiag = o.m_Diagonals;
	return {{"style", &o.m_Style, 0, 1}, {"height_min", &o.m_MinHeight, 4, 40}, {"height_max", &o.m_MaxHeight, 4, 40}, {"shaft_min", &o.m_MinShaft, 4, 40},
		{"shaft_max", &o.m_MaxShaft, 4, 40}, {"step_min", &o.m_StepMin, 3, 200}, {"step_max", &o.m_StepMax, 3, 200}, {"room_w_min", &o.m_MinRoomW, 8, 200},
		{"room_w_max", &o.m_MaxRoomW, 8, 200}, {"room_h_min", &o.m_MinRoomH, 8, 200}, {"room_h_max", &o.m_MaxRoomH, 8, 200}, {"rooms", &o.m_Rooms, 0, 100},
		{"platforms", &o.m_Platforms, 0, 100}, {"death", &o.m_Death, 0, 100}, {"unhook", &o.m_Unhook, 0, 100}, {"remove_old", &o.m_RemoveOld, 0, 1},
		{"clear_box", &o.m_ClearBox, 0, 1}, {"wall", &o.m_Wall, 1, 20}, {"seconds", &o.m_Seconds, 2, 600}, {"diagonals", &s_RaceDiag, 0, 1},
		{"hook_use", &o.m_HookUse, 0, 10}, {"grenade_use", &o.m_GrenadeUse, 0, 10}, {"double_use", &o.m_DoubleUse, 0, 10},
		{"difficulty", &o.m_Difficulty, 1, 5}, {"precision", &o.m_Precision, 0, 10}, {"creativity", &o.m_Creativity, 0, 10},
		{"variety", &o.m_Variety, 0, 10}, {"speed", &o.m_Speed, 0, 10}, {"quality", &o.m_Quality, 0, 10}, {"grenade_at", &o.m_GrenadeAt, -1, 9},
		{"start_run", &o.m_StartRun, 1, 60}, {"only_parts", &o.m_OnlyParts, 0, 1}, {"open_ends", &o.m_OpenEnds, 0, 1}, {"alt_harder", &o.m_AltHarder, 0, 10},
		{"start_preset", &o.m_StartPreset, 0, 1}, {"gores", &o.m_Gores, 0, 1}, {"freeze", &o.m_Freeze, 0, 100}, {"freeze_min", &o.m_FreezeMin, 1, 6},
		{"freeze_max", &o.m_FreezeMax, 1, 6}};
}
static std::string RaceOptText(SRaceOptions o)
{
	std::string Text;
	char aLine[64];
	for(const SRaceOptField &f : RaceOptFields(o))
	{
		str_format(aLine, sizeof(aLine), "%s %d\n", f.m_pName, *f.m_pValue);
		Text += aLine;
	}
	return Text;
}
// reads "name value" lines into o (unknown names are skipped; the old on/off moves become 0 when off)
static void RaceOptParse(SRaceOptions &o, const char *pText)
{
	std::vector<SRaceOptField> v = RaceOptFields(o);
	for(const char *pLine = pText; *pLine;)
	{
		char aName[32];
		int Value;
		if(sscanf(pLine, "%31s %d", aName, &Value) == 2)
		{
			for(SRaceOptField &f : v)
				if(!str_comp(f.m_pName, aName))
					*f.m_pValue = std::clamp(Value, f.m_Min, f.m_Max);
			// older versions had on/off moves
			if(Value == 0 && !str_comp(aName, "hook"))
				o.m_HookUse = 0;
			if(Value == 0 && !str_comp(aName, "grenade"))
				o.m_GrenadeUse = 0;
			if(Value == 0 && !str_comp(aName, "double_grenade"))
				o.m_DoubleUse = 0;
		}
		const char *pEnd = str_find(pLine, "\n");
		if(!pEnd)
			break;
		pLine = pEnd + 1;
	}
	o.m_Diagonals = s_RaceDiag != 0;
}

// saved presets: editor/race_presets.txt, "preset NAME" lines, each followed by the option lines
struct SRacePreset
{
	std::string m_Name;
	std::string m_Text;
};
static std::vector<SRacePreset> s_avRacePresets[2];
static std::vector<SRacePreset> &RacePresets() { return s_avRacePresets[s_RaceKind]; }
static void LoadRacePresets(IStorage *pStorage)
{
	RacePresets().clear();
	char aFile[64];
	char *pText = pStorage->ReadFileStr(RaceFile("presets", aFile, sizeof(aFile)), IStorage::TYPE_SAVE);
	if(!pText)
		return;
	for(const char *pLine = pText; *pLine;)
	{
		const char *pEnd = str_find(pLine, "\n");
		const std::string Line = pEnd ? std::string(pLine, pEnd - pLine) : std::string(pLine);
		if(str_startswith(Line.c_str(), "preset "))
			RacePresets().push_back({Line.substr(7), ""});
		else if(!RacePresets().empty() && !Line.empty())
			RacePresets().back().m_Text += Line + "\n";
		if(!pEnd)
			break;
		pLine = pEnd + 1;
	}
	free(pText);
}
static void SaveRacePresets(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	char aFile[64];
	IOHANDLE File = pStorage->OpenFile(RaceFile("presets", aFile, sizeof(aFile)), IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	std::string Text;
	for(const SRacePreset &p : RacePresets())
		Text += "preset " + p.m_Name + "\n" + p.m_Text;
	io_write(File, Text.c_str(), Text.size());
	io_close(File);
}
// a preset's options (the "open with the first preset" switch is not part of presets)
static void ApplyRacePreset(const SRacePreset &p)
{
	const int StartPreset = RaceOpt().m_StartPreset;
	RaceOpt() = DefaultRaceOptions(s_RaceKind);
	RaceOptParse(RaceOpt(), p.m_Text.c_str());
	RaceOpt().m_StartPreset = StartPreset;
}

static bool s_aRaceOptLoaded[2] = {false, false};
static void LoadRaceOptions(IStorage *pStorage)
{
	if(s_aRaceOptLoaded[s_RaceKind])
		return;
	s_aRaceOptLoaded[s_RaceKind] = true;
	RaceOpt() = DefaultRaceOptions(s_RaceKind);
	LoadRacePresets(pStorage);
	char aFile[64];
	char *pText = pStorage->ReadFileStr(RaceFile("options", aFile, sizeof(aFile)), IStorage::TYPE_SAVE);
	if(!pText)
		return;
	RaceOptParse(RaceOpt(), pText);
	free(pText);
	// the user's choice: start with their first preset (the built-in defaults stay on "Default settings")
	if(RaceOpt().m_StartPreset && !RacePresets().empty())
		ApplyRacePreset(RacePresets()[0]);
}
static void SaveRaceOptions(IStorage *pStorage)
{
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	char aFile[64];
	IOHANDLE File = pStorage->OpenFile(RaceFile("options", aFile, sizeof(aFile)), IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	const std::string Text = RaceOptText(RaceOpt());
	io_write(File, Text.c_str(), Text.size());
	io_close(File);
}

// built-in styles: they set the gameplay options (the shape options stay)
struct SRaceStyle
{
	const char *m_pName;
	const char *m_pTip;
	int m_Difficulty, m_Precision, m_Creativity, m_Variety, m_Speed, m_Quality, m_Rooms, m_Platforms, m_Death, m_Unhook;
};
// gores styles: no death, unhook and freeze closeness instead
static const SRaceStyle s_aGoresStyles[] = {
	{"Easy", "Big spaces, freeze far from the way, few unhook parts.", 2, 2, 3, 5, 4, 3, 20, 30, 0, 15},
	{"Normal", "Medium gores: freeze close in places, some unhook (the default gameplay settings).", 3, 5, 5, 5, 5, 2, 15, 30, 0, 30},
	{"Hard", "Freeze right next to the way, more unhook, harder moves.", 5, 9, 5, 6, 6, 4, 10, 30, 0, 50},
	{"Fast", "Keeps the speed: long swings, few stops.", 3, 6, 3, 4, 10, 4, 10, 15, 0, 20},
	{"Creative", "Unusual moves, turns back, many rooms and platforms.", 3, 5, 9, 8, 4, 4, 40, 60, 0, 30},
	{"Tight", "Narrow and precise: freeze very close everywhere.", 4, 10, 4, 6, 5, 4, 5, 20, 0, 40},
};
static const SRaceStyle s_aRaceStyles[] = {
	{"Structured", "Careful, predictable gameplay: medium difficulty, few surprises, few rooms.", 3, 4, 2, 5, 5, 4, 20, 30, 20, 30},
	{"Creative", "Unusual moves and shapes: falls, shots under, turning back, many rooms and platforms.", 3, 5, 9, 8, 4, 4, 60, 70, 30, 40},
	{"Challenging", "Hard moves and hazards close to the way.", 5, 9, 5, 6, 6, 5, 35, 50, 60, 60},
	{"Speedrun", "Keeps the speed: fast moves preferred, few stops, few hazards.", 3, 5, 3, 4, 10, 6, 10, 20, 10, 20},
	{"Balanced", "A mix of everything (the default gameplay settings).", 3, 5, 5, 5, 5, 2, 35, 50, 30, 40},
	{"Experimental", "Unusual but possible moves, many rooms and platforms, every move kind.", 4, 6, 10, 10, 3, 3, 80, 90, 30, 40},
};

// one selected piece of the map: its box and its own cells (other pieces inside the box are not part of it)
struct SRaceJob
{
	CDoodadTool::SArea m_Box;
	std::vector<bool> m_vShape;
	std::vector<bool> m_vStart, m_vEnd; // the first and the last area drawn in this piece (empty: just one area)
	bool m_Carve = true; // uneven walls inside the selection (a drawn way's corridor is uneven already)
	std::vector<bool> m_vWall; // a drawn way's cells that must be wall (box sized)
	std::vector<bool> m_vOpen; // a drawn way's end caps (box sized)
	std::vector<int> m_vFixed; // a second way: the map's game tiles in the box (as they will be after old second ways are removed)
	std::vector<bool> m_vProtect; // a second way: cells other courses touch
	int m_EnterGrenade = -1;
	bool m_Alt = false;
	std::vector<ivec2> m_vAltPoints; // a second way's drawn points (to know it was made)
	std::vector<ivec2> m_vWayPoints; // a drawn main way: tried again with other shapes when the course can't get through
	int m_GW = 0, m_GH = 0;
	int m_Shapes = 1; // shapes tried
	std::vector<int> m_vRemove; // a second way: the old second ways it replaces (indices in the course records)
	int m_Seed;
	SRaceOptions m_Opt;
	SRacePlanResult m_Result;
	bool m_Ok = false;
};

// generating runs in a thread (a big shape takes seconds); the result is written into the map on the main thread
static struct SRaceRun
{
	std::thread m_Thread;
	std::atomic<bool> m_Done{false};
	bool m_Running = false;
	std::atomic<int> m_Progress{0}; // how far the course being made got, percent of the way
	std::atomic<int> m_JobNow{0}; // the course being made (from 0)
	int64_t m_StartTime = 0;
	int64_t m_JobStart = 0; // when the course being made was started (for the time left)
	int m_LastJob = -1;
	int64_t m_ShowUntil = 0; // the result stays on the screen until then
	const void *m_pMap = nullptr;
	std::vector<SRaceJob> m_vJobs;
	int m_TooSmall = 0;
	int m_Kind = 0; // the kind this run was started with (0 race, 1 gores), for writing/labels when it finishes
	bool m_Log = false; // print the status to the console when done (test cvar)
	bool m_ChainAlts = false; // after the main way is written, the second ways are made on it
	~SRaceRun()
	{
		if(m_Thread.joinable())
			m_Thread.join(); // quitting while generating: wait for it (a running thread would crash the exit)
	}
} s_Race;

// what was made last with a drawn way: the main way's points, and the second ways made on that course
static std::vector<ivec2> s_vRaceMainPoints;
static std::vector<std::vector<ivec2>> s_vRaceAltsDone;

// the courses generated in a map (so a new one can remove the old ones near it, and second ways know the first):
// editor/race_courses/<map>.txt. "course x0 y0 x1 y1 [alt]" lines, each followed by "y x count index old" runs of
// the game tiles it wrote (and what was there before), "t x y" the tee's cells in order, "h x y" hooked and shot
// cells, "grenade start" / "grenade N" (picked up at t cell N)
struct SRaceCourse
{
	int m_X0, m_Y0, m_X1, m_Y1;
	bool m_Alt = false;
	std::vector<std::array<int, 5>> m_vRuns; // y, x, count, index, old index
	std::vector<ivec2> m_vTee, m_vHit;
	int m_Grenade = -1; // -2 from the start, -1 none, else the t cell where it is picked up
};
static bool RaceCoursesFile(const char *pMapPath, char *pBuf, int Size)
{
	if(!pMapPath[0])
		return false;
	char aName[IO_MAX_PATH_LENGTH];
	str_copy(aName, fs_filename(pMapPath));
	if(str_endswith(aName, ".map"))
		aName[str_length(aName) - 4] = '\0';
	for(char *p = aName; *p; p++)
		if(*p == '/' || *p == '\\' || *p == ':')
			*p = '_';
	str_format(pBuf, Size, "editor/race_courses/%s.txt", aName);
	return true;
}
static std::vector<SRaceCourse> LoadRaceCourses(IStorage *pStorage, const char *pMapPath)
{
	std::vector<SRaceCourse> v;
	char aPath[IO_MAX_PATH_LENGTH];
	if(!RaceCoursesFile(pMapPath, aPath, sizeof(aPath)))
		return v;
	char *pText = pStorage->ReadFileStr(aPath, IStorage::TYPE_SAVE);
	if(!pText)
		return v;
	for(const char *pLine = pText; *pLine;)
	{
		int a, b, c, d, e;
		char aWord[16];
		if(sscanf(pLine, "course %d %d %d %d", &a, &b, &c, &d) == 4)
		{
			v.push_back({a, b, c, d});
			const char *pEnd = str_find(pLine, "\n");
			v.back().m_Alt = str_find(pEnd ? std::string(pLine, pEnd - pLine).c_str() : pLine, "alt") != nullptr;
		}
		else if(!v.empty() && sscanf(pLine, "t %d %d", &a, &b) == 2)
			v.back().m_vTee.emplace_back(a, b);
		else if(!v.empty() && sscanf(pLine, "h %d %d", &a, &b) == 2)
			v.back().m_vHit.emplace_back(a, b);
		else if(!v.empty() && sscanf(pLine, "grenade %15s", aWord) == 1)
			v.back().m_Grenade = !str_comp(aWord, "start") ? -2 : atoi(aWord);
		else if(!v.empty())
		{
			const int n = sscanf(pLine, "%d %d %d %d %d", &a, &b, &c, &d, &e);
			if(n >= 4)
				v.back().m_vRuns.push_back({a, b, c, d, n == 5 ? e : 0});
		}
		const char *pEnd = str_find(pLine, "\n");
		if(!pEnd)
			break;
		pLine = pEnd + 1;
	}
	free(pText);
	return v;
}
static void SaveRaceCourses(IStorage *pStorage, const char *pMapPath, const std::vector<SRaceCourse> &v)
{
	char aPath[IO_MAX_PATH_LENGTH];
	if(!RaceCoursesFile(pMapPath, aPath, sizeof(aPath)))
		return;
	pStorage->CreateFolder("editor", IStorage::TYPE_SAVE);
	pStorage->CreateFolder("editor/race_courses", IStorage::TYPE_SAVE);
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	std::string Text;
	char aLine[96];
	for(const SRaceCourse &c : v)
	{
		str_format(aLine, sizeof(aLine), "course %d %d %d %d%s\n", c.m_X0, c.m_Y0, c.m_X1, c.m_Y1, c.m_Alt ? " alt" : "");
		Text += aLine;
		for(const auto &r : c.m_vRuns)
		{
			str_format(aLine, sizeof(aLine), "%d %d %d %d %d\n", r[0], r[1], r[2], r[3], r[4]);
			Text += aLine;
		}
		for(const ivec2 &p : c.m_vTee)
		{
			str_format(aLine, sizeof(aLine), "t %d %d\n", p.x, p.y);
			Text += aLine;
		}
		for(const ivec2 &p : c.m_vHit)
		{
			str_format(aLine, sizeof(aLine), "h %d %d\n", p.x, p.y);
			Text += aLine;
		}
		if(c.m_Grenade == -2)
			Text += "grenade start\n";
		else if(c.m_Grenade >= 0)
		{
			str_format(aLine, sizeof(aLine), "grenade %d\n", c.m_Grenade);
			Text += aLine;
		}
	}
	io_write(File, Text.c_str(), Text.size());
	io_close(File);
}
// the tile an old course left at a cell it wrote: what was there before it, when nobody changed the cell since
// (old records without the before tile: air)
template<typename FGet, typename FSet>
static void RemoveRaceCourse(const SRaceCourse &Old, int GW, int GH, FGet &&Get, FSet &&Set)
{
	for(const auto &r : Old.m_vRuns)
		for(int x = r[1]; x < r[1] + r[2]; x++)
			if(x >= 0 && r[0] >= 0 && x < GW && r[0] < GH && Get(x, r[0]) == r[3])
				Set(x, r[0], r[4]);
}

// the second ways drawn (shift + drag) that weren't made on the current course yet
static std::vector<const CDoodadTool::SPath *> PendingAlts(const std::vector<CDoodadTool::SPath> &vPaths)
{
	std::vector<const CDoodadTool::SPath *> v;
	for(const CDoodadTool::SPath &Path : vPaths)
		if(Path.m_Second && Path.m_vPoints.size() >= 2 && std::find(s_vRaceAltsDone.begin(), s_vRaceAltsDone.end(), Path.m_vPoints) == s_vRaceAltsDone.end())
			v.push_back(&Path);
	return v;
}

// a part of the drawn way as a job (the shape clipped to the game layer of GW x GH)
static bool RaceWayJob(const std::vector<ivec2> &vPoints, int Seed, const SRaceOptions &Opt, int GW, int GH, SRaceJob &Job)
{
	int X0, Y0, W, H;
	std::vector<bool> vShape, vStart, vEnd, vWall, vOpen;
	RaceWayShape(vPoints, Seed, X0, Y0, W, H, vShape, vStart, vEnd, Opt, &vWall, &vOpen);
	const int Cx0 = std::max(X0, 0), Cy0 = std::max(Y0, 0), Cx1 = std::min(X0 + W - 1, GW - 1), Cy1 = std::min(Y0 + H - 1, GH - 1);
	if(Cx1 - Cx0 < 8 || Cy1 - Cy0 < 8)
		return false;
	Job.m_Box = CDoodadTool::SArea{Cx0, Cy0, Cx1, Cy1};
	const int Cw = Cx1 - Cx0 + 1, Ch = Cy1 - Cy0 + 1;
	for(std::vector<bool> *pV : {&Job.m_vShape, &Job.m_vStart, &Job.m_vEnd, &Job.m_vWall, &Job.m_vOpen})
		pV->assign((size_t)Cw * Ch, false);
	for(int y = Cy0; y <= Cy1; y++)
		for(int x = Cx0; x <= Cx1; x++)
		{
			const size_t From = (size_t)(y - Y0) * W + x - X0, To = (size_t)(y - Cy0) * Cw + x - Cx0;
			Job.m_vShape[To] = vShape[From];
			Job.m_vStart[To] = vStart[From];
			Job.m_vEnd[To] = vEnd[From];
			Job.m_vWall[To] = vWall[From];
			Job.m_vOpen[To] = vOpen[From];
		}
	Job.m_Carve = false;
	Job.m_Seed = Seed;
	Job.m_GW = GW;
	Job.m_GH = GH;
	return true;
}

void CEditor::GenerateRaceParts()
{
	if(m_SpeedKind)
	{
		GenerateSpeedParts();
		return;
	}
	if(s_Race.m_Running)
		return;
	LoadRaceOptions(Storage());
	RaceOpt().m_Gores = s_RaceKind;
	s_Race.m_Kind = s_RaceKind;
	if(!s_RaceKeepSeed && !s_RaceSeedLocked)
		s_RaceSeed = NewRaceSeed(); // a new course every time (right click, Generate)
	s_RaceKeepSeed = false;
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame || !Map()->m_pGameGroup)
	{
		str_copy(s_aRaceStatus, "The map has no game layer.");
		return;
	}
	const std::vector<CDoodadTool::SArea> &vAreas = m_DoodadTool.m_vAreas;
	const int GW = pGame->m_Width, GH = pGame->m_Height;
	s_Race.m_vJobs.clear();
	s_Race.m_TooSmall = 0;
	s_Race.m_ChainAlts = false;
	// a drawn way: one course along it, in a corridor of changing width around it; second ways (shift + drag) join
	// it as harder ways from one spot to a later one
	const std::vector<CDoodadTool::SPath> &vPaths = m_DoodadTool.m_vPaths;
	const CDoodadTool::SPath *pMain = !vPaths.empty() && !vPaths[0].m_Second && vPaths[0].m_vPoints.size() >= 2 ? &vPaths[0] : nullptr;
	const bool AnyWay = pMain || !PendingAlts(vPaths).empty() || std::any_of(vPaths.begin(), vPaths.end(), [](const CDoodadTool::SPath &p) { return p.m_Second && p.m_vPoints.size() >= 2; });
	const auto &&WayJob = [&](const std::vector<ivec2> &vPoints, int Seed, const SRaceOptions &Opt, SRaceJob &Job) { return RaceWayJob(vPoints, Seed, Opt, GW, GH, Job); };
	if(m_DoodadTool.m_RacePath && AnyWay && (m_DoodadTool.m_DrawingPath || vAreas.empty()))
	{
		const std::vector<const CDoodadTool::SPath *> vPending = PendingAlts(vPaths);
		const bool MainSame = pMain && pMain->m_vPoints == s_vRaceMainPoints;
		if(pMain && (!MainSame || vPending.empty()))
		{
			// the main way (new, changed, or again): its second ways are made on it afterwards
			SRaceJob Job;
			if(!WayJob(pMain->m_vPoints, s_RaceSeed, RaceOpt(), Job))
			{
				str_copy(s_aRaceStatus, "The way is outside the map.");
				return;
			}
			Job.m_vWayPoints = pMain->m_vPoints;
			s_vRaceMainPoints = pMain->m_vPoints;
			s_vRaceAltsDone.clear();
			s_Race.m_ChainAlts = std::any_of(vPaths.begin(), vPaths.end(), [](const CDoodadTool::SPath &p) { return p.m_Second && p.m_vPoints.size() >= 2; });
			s_Race.m_vJobs.push_back(std::move(Job));
		}
		else
		{
			// second ways: they keep the map's free cells (the course they join) and only cut through walls
			std::vector<const CDoodadTool::SPath *> vAlts = vPending;
			if(vAlts.empty())
				for(const CDoodadTool::SPath &p : vPaths)
					if(p.m_Second && p.m_vPoints.size() >= 2)
						vAlts.push_back(&p);
			const std::vector<SRaceCourse> vCourses = LoadRaceCourses(Storage(), Map()->m_aFilename);
			int Index = 0;
			for(const CDoodadTool::SPath *pAlt : vAlts)
			{
				SRaceJob Job;
				Job.m_Alt = true;
				SRaceOptions Opt = RaceOpt();
				Opt.m_Alt = true;
				if(!WayJob(pAlt->m_vPoints, s_RaceSeed + 7777 * ++Index, Opt, Job))
					continue;
				Job.m_vAltPoints = pAlt->m_vPoints;
				const CDoodadTool::SArea &B = Job.m_Box;
				const int W = B.m_X1 - B.m_X0 + 1, H = B.m_Y1 - B.m_Y0 + 1;
				const auto &&InShape = [&](int x, int y) { return x >= B.m_X0 && y >= B.m_Y0 && x <= B.m_X1 && y <= B.m_Y1 && Job.m_vShape[(size_t)(y - B.m_Y0) * W + x - B.m_X0]; };
				// old second ways in this shape are replaced: the map as it will be without them
				std::vector<int> vTiles((size_t)GW * GH);
				for(int i = 0; i < GW * GH; i++)
					vTiles[i] = pGame->m_pTiles[i].m_Index;
				for(size_t c = 0; c < vCourses.size(); c++)
				{
					if(!vCourses[c].m_Alt || !RaceOpt().m_RemoveOld)
						continue;
					bool Inside = false;
					for(const auto &r : vCourses[c].m_vRuns)
						for(int x = r[1]; x < r[1] + r[2] && !Inside; x++)
							Inside = InShape(x, r[0]);
					if(!Inside)
						continue;
					Job.m_vRemove.push_back((int)c);
					RemoveRaceCourse(vCourses[c], GW, GH, [&](int x, int y) { return vTiles[(size_t)y * GW + x]; }, [&](int x, int y, int NewIndex) { vTiles[(size_t)y * GW + x] = NewIndex; });
				}
				Job.m_vFixed.assign((size_t)W * H, 0);
				Job.m_vProtect.assign((size_t)W * H, false);
				for(int y = 0; y < H; y++)
					for(int x = 0; x < W; x++)
						Job.m_vFixed[(size_t)y * W + x] = vTiles[(size_t)(y + B.m_Y0) * GW + x + B.m_X0];
				// the cells the other courses touch (the tee's cells and one around, hooked and shot cells) stay as they are
				const ivec2 First = pAlt->m_vPoints.front();
				int BestDist = 9, BestCourse = -1, BestTee = -1;
				for(size_t c = 0; c < vCourses.size(); c++)
				{
					if(std::find(Job.m_vRemove.begin(), Job.m_vRemove.end(), (int)c) != Job.m_vRemove.end())
						continue;
					for(size_t t = 0; t < vCourses[c].m_vTee.size(); t++)
					{
						const ivec2 p = vCourses[c].m_vTee[t];
						for(int dy = -1; dy <= 1; dy++)
							for(int dx = -1; dx <= 1; dx++)
								if(p.x + dx >= B.m_X0 && p.y + dy >= B.m_Y0 && p.x + dx <= B.m_X1 && p.y + dy <= B.m_Y1)
									Job.m_vProtect[(size_t)(p.y + dy - B.m_Y0) * W + p.x + dx - B.m_X0] = true;
						const int d = std::max(std::abs(p.x - First.x), std::abs(p.y - First.y));
						if(d < BestDist)
						{
							BestDist = d;
							BestCourse = (int)c;
							BestTee = (int)t;
						}
					}
					for(const ivec2 &p : vCourses[c].m_vHit)
						if(p.x >= B.m_X0 && p.y >= B.m_Y0 && p.x <= B.m_X1 && p.y <= B.m_Y1)
							Job.m_vProtect[(size_t)(p.y - B.m_Y0) * W + p.x - B.m_X0] = true;
				}
				// only the free cells of the other courses are kept (the air the tee plays in, connected to their tee
				// cells); other air in the shape (empty map around the courses) is normal room for the second way (-2)
				{
					std::vector<bool> vPlay((size_t)W * H, false);
					std::vector<int> vStack;
					const auto &&Wall = [&](int v) { return v == TILE_SOLID || v == TILE_NOHOOK; };
					for(size_t c = 0; c < vCourses.size(); c++)
					{
						if(std::find(Job.m_vRemove.begin(), Job.m_vRemove.end(), (int)c) != Job.m_vRemove.end())
							continue;
						for(const ivec2 &p : vCourses[c].m_vTee)
						{
							const int x = p.x - B.m_X0, y = p.y - B.m_Y0;
							if(x < 0 || y < 0 || x >= W || y >= H || vPlay[(size_t)y * W + x] || Wall(Job.m_vFixed[(size_t)y * W + x]))
								continue;
							vPlay[(size_t)y * W + x] = true;
							vStack.push_back(y * W + x);
						}
					}
					while(!vStack.empty())
					{
						const int c = vStack.back();
						vStack.pop_back();
						const int cx = c % W, cy = c / W;
						const int aN[4][2] = {{cx + 1, cy}, {cx - 1, cy}, {cx, cy + 1}, {cx, cy - 1}};
						for(const auto &n : aN)
						{
							if(n[0] < 0 || n[1] < 0 || n[0] >= W || n[1] >= H)
								continue;
							const size_t i = (size_t)n[1] * W + n[0];
							if(vPlay[i] || Wall(Job.m_vFixed[i]))
								continue;
							vPlay[i] = true;
							vStack.push_back((int)i);
						}
					}
					for(size_t i = 0; i < vPlay.size(); i++)
						if(!vPlay[i] && Job.m_vFixed[i] == TILE_AIR)
							Job.m_vFixed[i] = -2;
				}
				// does the tee have a grenade where the second way starts (on the course it starts from)?
				if(BestCourse >= 0)
				{
					const int g = vCourses[BestCourse].m_Grenade;
					Job.m_EnterGrenade = g == -2 || (g >= 0 && BestTee >= g) ? 1 : 0;
				}
				Job.m_Opt = Opt;
				s_Race.m_vJobs.push_back(std::move(Job));
			}
			if(s_Race.m_vJobs.empty())
			{
				str_copy(s_aRaceStatus, "The second way is outside the map.");
				return;
			}
		}
	}
	else if(vAreas.empty())
	{
		str_copy(s_aRaceStatus, "Draw a way or select an area first.");
		return;
	}
	else
	{
		// the selected areas as one mask; touching pieces are one area, each gets its own course
		std::vector<bool> vMask((size_t)GW * GH, false);
		for(const CDoodadTool::SArea &Area : vAreas)
			for(int y = std::max(std::min(Area.m_Y0, Area.m_Y1), 0); y <= std::min(std::max(Area.m_Y0, Area.m_Y1), GH - 1); y++)
				for(int x = std::max(std::min(Area.m_X0, Area.m_X1), 0); x <= std::min(std::max(Area.m_X0, Area.m_X1), GW - 1); x++)
					vMask[(size_t)y * GW + x] = true;
		std::vector<bool> vSeen((size_t)GW * GH, false);
		std::vector<int> vStack, vCells;
		std::vector<int> vPiece((size_t)GW * GH, -1); // the job of each selected cell
		for(int i = 0; i < GW * GH; i++)
		{
			if(!vMask[i] || vSeen[i])
				continue;
			CDoodadTool::SArea Box{i % GW, i / GW, i % GW, i / GW};
			vSeen[i] = true;
			vStack.push_back(i);
			vCells.clear();
			while(!vStack.empty())
			{
				const int c = vStack.back();
				vStack.pop_back();
				vCells.push_back(c);
				const int cx = c % GW, cy = c / GW;
				Box.m_X0 = std::min(Box.m_X0, cx);
				Box.m_X1 = std::max(Box.m_X1, cx);
				Box.m_Y0 = std::min(Box.m_Y0, cy);
				Box.m_Y1 = std::max(Box.m_Y1, cy);
				const int aN[4] = {c - 1, c + 1, c - GW, c + GW};
				for(int k = 0; k < 4; k++)
				{
					const int n = aN[k];
					if(n < 0 || n >= GW * GH || (k < 2 && n / GW != cy) || !vMask[n] || vSeen[n])
						continue;
					vSeen[n] = true;
					vStack.push_back(n);
				}
			}
			const int W = Box.m_X1 - Box.m_X0 + 1, H = Box.m_Y1 - Box.m_Y0 + 1;
			if(W < 8 || H < 8)
			{
				s_Race.m_TooSmall++;
				continue;
			}
			SRaceJob Job;
			Job.m_Box = Box;
			Job.m_vShape.assign((size_t)W * H, false);
			for(const int c : vCells)
				Job.m_vShape[(size_t)(c / GW - Box.m_Y0) * W + c % GW - Box.m_X0] = true;
			for(const int c : vCells)
				vPiece[c] = (int)s_Race.m_vJobs.size();
			Job.m_Seed = s_RaceSeed + (int)s_Race.m_vJobs.size() * 7777;
			s_Race.m_vJobs.push_back(std::move(Job));
		}
		// the course starts in the first area drawn and ends in the last one (areas keep the order they were drawn in),
		// so adding an area makes the finish go there
		std::vector<int> vFirst(s_Race.m_vJobs.size(), -1), vLast(s_Race.m_vJobs.size(), -1);
		const auto &&PieceOf = [&](const CDoodadTool::SArea &Area) {
			for(int y = std::max(std::min(Area.m_Y0, Area.m_Y1), 0); y <= std::min(std::max(Area.m_Y0, Area.m_Y1), GH - 1); y++)
				for(int x = std::max(std::min(Area.m_X0, Area.m_X1), 0); x <= std::min(std::max(Area.m_X0, Area.m_X1), GW - 1); x++)
					if(vPiece[(size_t)y * GW + x] >= 0)
						return vPiece[(size_t)y * GW + x];
			return -1;
		};
		for(int a = 0; a < (int)vAreas.size(); a++)
		{
			const int Piece = PieceOf(vAreas[a]);
			if(Piece < 0)
				continue;
			if(vFirst[Piece] < 0)
				vFirst[Piece] = a;
			vLast[Piece] = a;
		}
		for(size_t j = 0; j < s_Race.m_vJobs.size(); j++)
		{
			if(vFirst[j] < 0 || vFirst[j] == vLast[j])
				continue;
			SRaceJob &Job = s_Race.m_vJobs[j];
			const int W = Job.m_Box.m_X1 - Job.m_Box.m_X0 + 1, H = Job.m_Box.m_Y1 - Job.m_Box.m_Y0 + 1;
			const auto &&Cells = [&](const CDoodadTool::SArea &Area, std::vector<bool> &v) {
				v.assign((size_t)W * H, false);
				for(int y = std::max(std::min(Area.m_Y0, Area.m_Y1), Job.m_Box.m_Y0); y <= std::min(std::max(Area.m_Y0, Area.m_Y1), Job.m_Box.m_Y1); y++)
					for(int x = std::max(std::min(Area.m_X0, Area.m_X1), Job.m_Box.m_X0); x <= std::min(std::max(Area.m_X0, Area.m_X1), Job.m_Box.m_X1); x++)
						if(vPiece[(size_t)y * GW + x] == (int)j)
							v[(size_t)(y - Job.m_Box.m_Y0) * W + x - Job.m_Box.m_X0] = true;
			};
			Cells(vAreas[vFirst[j]], Job.m_vStart);
			Cells(vAreas[vLast[j]], Job.m_vEnd);
		}
	}
	for(SRaceJob &Job : s_Race.m_vJobs)
	{
		if(!Job.m_Alt)
			Job.m_Opt = RaceOpt();
		Job.m_Opt.m_vWall = Job.m_vWall;
		Job.m_Opt.m_vOpen = Job.m_vOpen;
		Job.m_Opt.m_vFixed = Job.m_vFixed;
		Job.m_Opt.m_vProtect = Job.m_vProtect;
		Job.m_Opt.m_EnterGrenade = Job.m_EnterGrenade;
	}
	s_Race.m_pMap = Map();
	s_Race.m_Done = false;
	s_Race.m_Running = true;
	s_Race.m_Progress = 0;
	s_Race.m_JobNow = 0;
	s_Race.m_LastJob = -1;
	s_Race.m_StartTime = time_get();
	s_Race.m_JobStart = s_Race.m_StartTime;
	str_format(s_aRaceStatus, sizeof(s_aRaceStatus), "Generating %d course(s)...", (int)s_Race.m_vJobs.size());
	s_Race.m_Thread = std::thread([]() {
		for(size_t i = 0; i < s_Race.m_vJobs.size(); i++)
		{
			SRaceJob &Job = s_Race.m_vJobs[i];
			s_Race.m_Progress = 0;
			s_Race.m_JobNow = (int)i;
			const int W = Job.m_Box.m_X1 - Job.m_Box.m_X0 + 1, H = Job.m_Box.m_Y1 - Job.m_Box.m_Y0 + 1;
			Job.m_Ok = PlanRacePart(W, H, Job.m_vShape, (uint32_t)Job.m_Seed, Job.m_Result, Job.m_vStart, Job.m_vEnd, Job.m_Carve, &s_Race.m_Progress, Job.m_Opt);
			// a drawn way that the course can't get through: the tunnel is made again with another shape (other heights,
			// rooms, platforms), up to 4 shapes; a course that still stops early is not written
			const int64_t Until = time_get() + (int64_t)std::clamp(Job.m_Opt.m_Seconds, 2, 600) * 2 * time_freq();
			for(int Shape = 1; !Job.m_vWayPoints.empty() && Shape < 4 && time_get() < Until && (!Job.m_Ok || Job.m_Result.m_Reached + 6 < Job.m_Result.m_WayLength); Shape++)
			{
				SRaceJob Next;
				SRaceOptions Opt = Job.m_Opt;
				if(!RaceWayJob(Job.m_vWayPoints, Job.m_Seed + 1000 * Shape, Opt, Job.m_GW, Job.m_GH, Next))
					break;
				Opt.m_vWall = Next.m_vWall;
				Opt.m_vOpen = Next.m_vOpen;
				Opt.m_Platforms = Opt.m_Platforms * (3 - std::min(Shape, 2)) / 3; // fewer things in the way
				const int Nw = Next.m_Box.m_X1 - Next.m_Box.m_X0 + 1, Nh = Next.m_Box.m_Y1 - Next.m_Box.m_Y0 + 1;
				s_Race.m_Progress = 0;
				SRacePlanResult Result;
				const bool Ok = PlanRacePart(Nw, Nh, Next.m_vShape, (uint32_t)Next.m_Seed, Result, Next.m_vStart, Next.m_vEnd, false, &s_Race.m_Progress, Opt);
				const int Shapes = Job.m_Shapes + 1;
				if(Ok && (!Job.m_Ok || Result.m_Reached * Job.m_Result.m_WayLength > Job.m_Result.m_Reached * Result.m_WayLength))
				{
					std::vector<ivec2> vPoints = std::move(Job.m_vWayPoints);
					Next.m_Opt = Opt;
					Next.m_Result = std::move(Result);
					Next.m_Ok = true;
					Job = std::move(Next);
					Job.m_vWayPoints = std::move(vPoints);
				}
				Job.m_Shapes = Shapes;
			}
		}
		s_Race.m_Done = true;
	});
}

// while generating: a box at the top of the screen with the time, how far the course got and about how long it still
// takes (generating can take up to the time limit per course, and the window is usually closed); then the result
void CEditor::RenderRaceProgress()
{
	const bool ShowResult = !s_Race.m_Running && time_get() < s_Race.m_ShowUntil;
	if(!s_Race.m_Running && !ShowResult)
		return;
	char aBuf[1024];
	const int64_t Now = time_get();
	if(s_Race.m_Running && s_Race.m_JobNow.load() != s_Race.m_LastJob)
	{
		s_Race.m_LastJob = s_Race.m_JobNow.load();
		s_Race.m_JobStart = Now;
	}
	const int Seconds = (int)((Now - s_Race.m_StartTime) / time_freq());
	const float JobSeconds = (Now - s_Race.m_JobStart) / (float)time_freq();
	const int Jobs = (int)s_Race.m_vJobs.size(), Job = std::clamp(s_Race.m_JobNow.load(), 0, std::max(Jobs - 1, 0));
	const int Limit = Jobs > 0 ? std::clamp(s_Race.m_vJobs[Job].m_Opt.m_Seconds, 2, 600) : 30;
	const int Percent = std::clamp(s_Race.m_Progress.load(), 0, 100);
	// the time left: from how fast the course got this far, at most the time limit (and the courses after it)
	char aLeft[96];
	const int After = std::max(Jobs - Job - 1, 0);
	if(Percent >= 100)
		str_format(aLeft, sizeof(aLeft), "comparing courses (quality), at most %d s", (int)std::max(0.0f, Limit - JobSeconds) + After * Limit);
	else if(Percent > 0 && JobSeconds > 0.3f)
		str_format(aLeft, sizeof(aLeft), "about %d s left (at most %d s)", (int)std::ceil(std::min(JobSeconds * (100 - Percent) / Percent, Limit - JobSeconds)) + After * Limit / 3, (int)std::max(0.0f, Limit - JobSeconds) + After * Limit);
	else
		str_format(aLeft, sizeof(aLeft), "at most %d s", (int)std::max(0.0f, Limit - JobSeconds) + After * Limit);
	if(Jobs > 1)
		str_format(aBuf, sizeof(aBuf), "Generating race course %d of %d... %d s, %d%% of the way, %s", Job + 1, Jobs, Seconds, Percent, aLeft);
	else
		str_format(aBuf, sizeof(aBuf), "Generating race course... %d s, %d%% of the way, %s", Seconds, Percent, aLeft);
	const CUIRect *pScreen = Ui()->Screen();
	if(ShowResult)
		str_copy(aBuf, s_aRaceStatus);
	const float W = ShowResult ? std::min(pScreen->w - 20.0f, 640.0f) : std::min(pScreen->w - 20.0f, 470.0f), H = ShowResult ? 34.0f : 22.0f;
	CUIRect Box = {pScreen->x + (pScreen->w - W) / 2.0f, pScreen->y + 130.0f, W, H}; // under the toolbar
	Box.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.75f), IGraphics::CORNER_ALL, 5.0f);
	if(!ShowResult)
	{
		// the bar: this course's way, with the courses before it
		CUIRect Bar = Box;
		Bar.h = 3.0f;
		Bar.y = Box.y + Box.h - 3.0f;
		Bar.w = Box.w * std::clamp((Job + Percent / 100.0f) / std::max(Jobs, 1), 0.0f, 1.0f);
		Bar.Draw(ColorRGBA(1.0f, 0.45f, 0.3f, 1.0f), IGraphics::CORNER_B, 2.0f);
		// the time line: how much of the time limit is used
		CUIRect Time = Box;
		Time.h = 2.0f;
		Time.w = Box.w * std::clamp(JobSeconds / Limit, 0.0f, 1.0f);
		Time.Draw(ColorRGBA(0.5f, 0.7f, 1.0f, 0.8f), IGraphics::CORNER_T, 2.0f);
	}
	SLabelProperties Props;
	Props.m_MaxWidth = Box.w - 10.0f;
	Props.m_EllipsisAtEnd = !ShowResult;
	CUIRect Text = Box;
	Text.VMargin(5.0f, &Text);
	Ui()->DoLabel(&Text, aBuf, 9.0f, ShowResult ? TEXTALIGN_ML : TEXTALIGN_MC, Props);
}

// called every editor update: writes finished courses into the map
void CEditor::UpdateRaceParts()
{
	if(!s_Race.m_Running || !s_Race.m_Done)
		return;
	s_Race.m_Thread.join();
	s_Race.m_Running = false;
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(s_Race.m_pMap != Map() || !pGame || !Map()->m_pGameGroup)
	{
		str_copy(s_aRaceStatus, "The map changed while generating, nothing was made.");
		return;
	}
	const int GW = pGame->m_Width, GH = pGame->m_Height;
	std::shared_ptr<CLayerFront> pFront = Map()->m_pFrontLayer;
	const int Kind = s_Race.m_Kind; // 0 race, 1 gores (as started, not as the window stands now)
	const auto &&GetTile = [&](int x, int y) { return (int)pGame->GetTile(x, y).m_Index; };
	const auto &&SetTile = [&](int x, int y, int Index) { pGame->SetTile(x, y, CTile{(unsigned char)Index}); };
	// first the old: courses generated before near the new ones (their tiles nobody changed since get back what was
	// there before), or the whole box
	std::vector<SRaceCourse> vCourses = LoadRaceCourses(Storage(), Map()->m_aFilename);
	int Removed = 0;
	std::vector<bool> vGone(vCourses.size(), false);
	for(const SRaceJob &Job : s_Race.m_vJobs)
	{
		if(!Job.m_Ok || ((!Job.m_vWayPoints.empty() || Job.m_Alt) && Job.m_Result.m_Reached + 6 < Job.m_Result.m_WayLength))
			continue; // nothing is written for it: the old stays
		const CDoodadTool::SArea &B = Job.m_Box;
		if(Job.m_Alt)
		{
			// a second way replaces only the old second ways in its shape (found when it was started)
			for(const int c : Job.m_vRemove)
				if(c < (int)vCourses.size() && !vGone[c])
				{
					RemoveRaceCourse(vCourses[c], GW, GH, GetTile, SetTile);
					vGone[c] = true;
					Removed++;
				}
			continue;
		}
		if(Job.m_Opt.m_RemoveOld)
			for(size_t c = 0; c < vCourses.size(); c++)
			{
				const SRaceCourse &Old = vCourses[c];
				if(vGone[c] || Old.m_X1 < B.m_X0 - 8 || Old.m_X0 > B.m_X1 + 8 || Old.m_Y1 < B.m_Y0 - 8 || Old.m_Y0 > B.m_Y1 + 8)
					continue;
				RemoveRaceCourse(Old, GW, GH, GetTile, SetTile);
				vGone[c] = true;
				Removed++;
			}
		if(Job.m_Opt.m_ClearBox)
			for(int y = std::max(B.m_Y0, 0); y <= std::min(B.m_Y1, GH - 1); y++)
				for(int x = std::max(B.m_X0, 0); x <= std::min(B.m_X1, GW - 1); x++)
				{
					if(pGame->GetTile(x, y).m_Index != TILE_AIR)
						pGame->SetTile(x, y, CTile{TILE_AIR});
					if(pFront && x < pFront->m_Width && y < pFront->m_Height && pFront->GetTile(x, y).m_Index != TILE_AIR)
						pFront->CLayerTiles::SetTile(x, y, CTile{TILE_AIR}); // NOLINT(bugprone-parent-virtual-call)
				}
	}
	{
		std::vector<SRaceCourse> vKeep;
		for(size_t c = 0; c < vCourses.size(); c++)
			if(!vGone[c])
				vKeep.push_back(std::move(vCourses[c]));
		vCourses = std::move(vKeep);
	}
	bool HasSpawn = false;
	for(int i = 0; i < GW * GH && !HasSpawn; i++)
	{
		const int Index = pGame->m_pTiles[i].m_Index;
		HasSpawn = Index >= ENTITY_OFFSET + ENTITY_SPAWN && Index <= ENTITY_OFFSET + ENTITY_SPAWN_BLUE;
	}
	const int GameGroupIndex = std::find(Map()->m_vpGroups.begin(), Map()->m_vpGroups.end(), Map()->m_pGameGroup) - Map()->m_vpGroups.begin();
	int Made = 0, TooSmall = s_Race.m_TooSmall, Failed = 0, Partial = 0, Alts = 0;
	float TopSpeed = 0.0f;
	char aInfo[448] = "";
	// the routes of this generation (drawn on the map, ed_show_gen_route)
	ClearGenRoutes();
	str_copy(m_aGenRouteMap, Map()->m_aFilename);
	for(const SRaceJob &Job : s_Race.m_vJobs)
	{
		const SRacePlanResult &Result = Job.m_Result;
		if(Job.m_Ok && !Result.m_vPath.empty())
		{
			SGenRoute Route;
			const vec2 Offset(Job.m_Box.m_X0 * 32.0f, Job.m_Box.m_Y0 * 32.0f);
			// each tick's move: hook blue, grenades red, jumps yellow, the rest (run, fall, land) white
			std::vector<ColorRGBA> vTickColor(Result.m_vPath.size(), ColorRGBA(1.0f, 1.0f, 1.0f, 0.9f));
			for(const SRaceMove &Move : Result.m_vMoves)
			{
				ColorRGBA Color(1.0f, 1.0f, 1.0f, 0.9f);
				if(Move.m_Name.find("hook") != std::string::npos || Move.m_Name.find("swing") != std::string::npos)
					Color = ColorRGBA(0.3f, 0.7f, 1.0f, 0.95f);
				else if(Move.m_Name.find("grenade") != std::string::npos || Move.m_Name.find("shoot") != std::string::npos || Move.m_Name.find("boost") != std::string::npos)
					Color = ColorRGBA(1.0f, 0.3f, 0.2f, 0.95f);
				else if(Move.m_Name.find("jump") != std::string::npos)
					Color = ColorRGBA(1.0f, 0.9f, 0.2f, 0.95f);
				for(int t = std::max(0, Move.m_FirstTick); t <= Move.m_LastTick && t < (int)vTickColor.size(); t++)
					vTickColor[t] = Color;
				if(Move.m_FirstTick >= 0 && Move.m_FirstTick < (int)Result.m_vPath.size())
					Route.m_vMoveStarts.push_back(Offset + Result.m_vPath[Move.m_FirstTick].m_Pos);
			}
			for(size_t t = 0; t < Result.m_vPath.size(); t++)
			{
				const SRaceTick &T = Result.m_vPath[t];
				Route.m_vPoints.push_back(Offset + T.m_Pos);
				Route.m_vColors.push_back(vTickColor[t]);
				if(T.m_HookState == HOOK_GRABBED && t % 3 == 0)
					Route.m_vHooks.push_back({Offset + T.m_Pos, Offset + T.m_HookPos});
				for(const vec2 &e : T.m_vExplosions)
					Route.m_vExplosions.push_back(Offset + e);
			}
			m_vGenRoutes.push_back(std::move(Route));
		}
		const bool Short = Job.m_Ok && Result.m_Reached + 6 < Result.m_WayLength;
		if(Job.m_Ok && Short && (!Job.m_vWayPoints.empty() || Job.m_Alt))
		{
			// a drawn way must go through from the start to the end: nothing is written (no walled-off rest, no finish in
			// the middle)
			const SRaceTick &End = Result.m_vPath.empty() ? SRaceTick{} : Result.m_vPath.back();
			str_format(aInfo, sizeof(aInfo), " The course got stuck near %d %d (%d of %d tiles, %d shape(s) tried): nothing written. Press Generate again, or draw that part wider / with fewer sharp turns.", Job.m_Box.m_X0 + (int)(End.m_Pos.x / 32.0f), Job.m_Box.m_Y0 + (int)(End.m_Pos.y / 32.0f), Result.m_Reached, Result.m_WayLength, Job.m_Shapes);
			Failed++;
			continue;
		}
		if(!Job.m_Ok)
		{
			if(Result.m_Log.find("the area") != std::string::npos)
				TooSmall++;
			else
				Failed++;
			continue;
		}
		const int W = Job.m_Box.m_X1 - Job.m_Box.m_X0 + 1, H = Job.m_Box.m_Y1 - Job.m_Box.m_Y0 + 1;
		SRaceCourse Course{Job.m_Box.m_X0, Job.m_Box.m_Y0, Job.m_Box.m_X1, Job.m_Box.m_Y1, Job.m_Alt};
		// starting with a grenade: a spawn on the start spot and the grenade one block further the way the tee goes
		int GrenadeX = -1;
		if(Result.m_Lines && Result.m_StartGrenade)
		{
			int Dir = 0;
			for(const SRaceTick &T : Result.m_vPath)
				if((int)(T.m_Pos.x / 32.0f) != Result.m_SpawnX)
				{
					Dir = (int)(T.m_Pos.x / 32.0f) > Result.m_SpawnX ? 1 : -1;
					break;
				}
			const int Gx = Result.m_SpawnX + (Dir ? Dir : 1);
			if(Gx >= 0 && Gx < W && Result.m_SpawnY >= 0 && Result.m_SpawnY < H && Result.m_vTiles[(size_t)Result.m_SpawnY * W + Gx] == TILE_AIR)
				GrenadeX = Gx;
		}
		for(int y = 0; y < H; y++)
			for(int x = 0; x < W; x++)
			{
				const int Mx = Job.m_Box.m_X0 + x, My = Job.m_Box.m_Y0 + y;
				if(!Job.m_vShape[(size_t)y * W + x] || Mx >= GW || My >= GH)
					continue; // only this piece of the selection
				int Index = Result.m_vTiles[(size_t)y * W + x];
				if(Index < 0)
					continue; // kept as the map has it (a second way's free cells, open ends)
				// weapons: the grenade pickup at the spawn (a whole course starting with a grenade) or where the plan takes
				// it; a spawn next to the start when the map has none (not for only parts)
				if(GrenadeX >= 0 && y == Result.m_SpawnY && (x == Result.m_SpawnX || x == GrenadeX))
					Index = ENTITY_OFFSET + (x == GrenadeX ? ENTITY_WEAPON_GRENADE : ENTITY_SPAWN);
				else if(Result.m_Lines && Result.m_StartGrenade && x == Result.m_SpawnX && y == Result.m_SpawnY)
					Index = ENTITY_OFFSET + ENTITY_WEAPON_GRENADE;
				if(x == Result.m_PickupX && y == Result.m_PickupY)
					Index = ENTITY_OFFSET + ENTITY_WEAPON_GRENADE;
				if(Result.m_Lines && !HasSpawn && GrenadeX < 0 && x == Result.m_SpawnX - 1 && y == Result.m_SpawnY && Index == TILE_AIR)
					Index = ENTITY_OFFSET + ENTITY_SPAWN;
				const int Old = pGame->GetTile(Mx, My).m_Index;
				if(Old != Index)
				{
					pGame->SetTile(Mx, My, CTile{(unsigned char)Index});
					// remembered as runs of the same tile (and the same tile before) along a row
					auto &v = Course.m_vRuns;
					if(!v.empty() && v.back()[0] == My && v.back()[1] + v.back()[2] == Mx && v.back()[3] == Index && v.back()[4] == Old)
						v.back()[2]++;
					else
						v.push_back({My, Mx, 1, Index, Old});
				}
				if(pFront && Mx < pFront->m_Width && My < pFront->m_Height && pFront->GetTile(Mx, My).m_Index != TILE_AIR)
					pFront->CLayerTiles::SetTile(Mx, My, CTile{TILE_AIR}); // NOLINT(bugprone-parent-virtual-call)
			}
		if(Result.m_Lines)
			HasSpawn = true;
		// the tee's way (cells in order), hooked and shot cells, the grenade: second ways start from it
		for(size_t i = 0; i < Result.m_vPath.size(); i++)
		{
			const SRaceTick &T = Result.m_vPath[i];
			const ivec2 c(Job.m_Box.m_X0 + (int)(T.m_Pos.x / 32.0f), Job.m_Box.m_Y0 + (int)(T.m_Pos.y / 32.0f));
			if(Course.m_vTee.empty() || Course.m_vTee.back() != c)
				Course.m_vTee.push_back(c);
			if(Result.m_PickupTick > 0 && (int)i == Result.m_PickupTick)
				Course.m_Grenade = (int)Course.m_vTee.size() - 1;
			std::vector<vec2> vHits = T.m_vExplosions;
			if(T.m_HookState == HOOK_GRABBED)
				vHits.push_back(T.m_HookPos);
			for(const vec2 &h : vHits)
			{
				const ivec2 hc(Job.m_Box.m_X0 + (int)std::floor(h.x / 32.0f), Job.m_Box.m_Y0 + (int)std::floor(h.y / 32.0f));
				if(std::find(Course.m_vHit.begin(), Course.m_vHit.end(), hc) == Course.m_vHit.end())
					Course.m_vHit.push_back(hc);
			}
		}
		if(Result.m_StartGrenade)
			Course.m_Grenade = -2;
		vCourses.push_back(std::move(Course));
		if(Job.m_Alt)
		{
			s_vRaceAltsDone.push_back(Job.m_vAltPoints);
			Alts++;
		}
		for(const SRaceTick &T : Result.m_vPath)
			TopSpeed = std::max(TopSpeed, length(T.m_Vel) * (float)SERVER_TICK_SPEED / 32.0f);
		if(Result.m_Reached + 6 < Result.m_WayLength)
			Partial++;
		// what was made (the first course): entrance, exit, weapon, difficulty, quality
		if(Made == 0)
		{
			const int Bx = Job.m_Box.m_X0, By = Job.m_Box.m_Y0;
			char aGrenade[64];
			if(Result.m_StartGrenade)
				str_copy(aGrenade, Result.m_Lines ? "grenade at the spawn" : "enters with grenade");
			else if(Result.m_PickupX >= 0)
				str_format(aGrenade, sizeof(aGrenade), "grenade pickup at %d %d", Bx + Result.m_PickupX, By + Result.m_PickupY);
			else
				str_copy(aGrenade, "no grenade");
			char aEnds[96];
			if(Result.m_Lines)
				str_format(aEnds, sizeof(aEnds), "Start line %d %d, finish %d %d", Bx + Result.m_StartLineX, By + Result.m_StartLineY, Bx + Result.m_FinishX, By + Result.m_FinishY);
			else
				str_format(aEnds, sizeof(aEnds), "Enters %d %d, exits %d %d%s", Bx + Result.m_SpawnX, By + Result.m_SpawnY, Bx + Result.m_EndX, By + Result.m_EndY, Result.m_OpenStart || Result.m_OpenEnd ? " (ends open)" : "");
			str_format(aInfo, sizeof(aInfo), " %s%s, %s, difficulty %d, quality %d/100 (best of %d), checked: the recorded play replays the same.", Job.m_Alt ? "2nd way: " : "", aEnds, aGrenade, Result.m_Difficulty, Result.m_Quality, std::max(Result.m_Courses, 1));
		}
		Made++;
	}
	if(Made > 0)
		SaveRaceCourses(Storage(), Map()->m_aFilename, vCourses);
	if(Made > 0 || Removed > 0)
	{
		Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(Map(), GameGroupIndex), Kind == 1 ? "Gores gen" : "Race parts");
		Map()->OnModify();
	}
	char aExtra[448] = "";
	if(Removed > 0)
		str_format(aExtra, sizeof(aExtra), " %d old course(s) removed.", Removed);
	if(Partial > 0)
		str_format(aExtra + str_length(aExtra), sizeof(aExtra) - str_length(aExtra), " %d end(s) before the far end of the shape.", Partial);
	if(TooSmall > 0)
		str_format(aExtra + str_length(aExtra), sizeof(aExtra) - str_length(aExtra), " %d area(s) too small or too short (the way inside must be 20 tiles at least).", TooSmall);
	if(Failed > 0)
		str_format(aExtra + str_length(aExtra), sizeof(aExtra) - str_length(aExtra), " %d course(s) found no way (%s), try again.", Failed, s_Race.m_vJobs.back().m_Result.m_Log.substr(0, 60).c_str());
	str_format(s_aRaceStatus, sizeof(s_aRaceStatus), "%d course(s) made%s (seed %d, top speed %.0f tiles/s).%s%s", Made, Alts > 0 ? " as second ways" : "", s_RaceSeed, TopSpeed, aInfo, aExtra);
	s_Race.m_ShowUntil = time_get() + 8 * time_freq();
	if(s_Race.m_Log)
		dbg_msg("race_parts", "%s", s_aRaceStatus);
	// the main way is in the map: now its second ways
	if(s_Race.m_ChainAlts && Made > 0)
	{
		s_Race.m_ChainAlts = false;
		const bool Log = s_Race.m_Log;
		s_RaceKeepSeed = true;
		GenerateRaceParts();
		s_Race.m_Log = Log;
		return;
	}
	s_Race.m_Log = false;
}

void CEditor::RunRaceParts(const char *pArgs)
{
	// "x0 y0 x1 y1 [x0 y0 x1 y1 ...] [seed]": one or more rectangles (touching ones are one area);
	// "way x y x y ... [seed]" (odd count: the last is the seed): a drawn way;
	// "way2 x y x y ...": a second way on the drawn way (made on the course made last);
	// "set NAME VALUE": an option (as in race_options.txt, not saved); "window": the window
	if(!str_comp(pArgs, "window"))
	{
		OpenRaceParts(200.0f, 40.0f); // test: the window with the settings
		return;
	}
	if(!str_comp(pArgs, "rulesfile"))
	{
		m_FileBrowser.ShowFileDialog(IStorage::TYPE_ALL, CFileBrowser::EFileType::MAP, "Rules from a map", "Use", "maps", "", CallbackRaceRulesMap, this); // test: the map file dialog
		return;
	}
	if(str_startswith(pArgs, "kind "))
	{
		SetRaceKind(str_toint(pArgs + 5));
		dbg_msg("race_parts", "kind %d", s_RaceKind);
		return;
	}
	if(!str_comp(pArgs, "rules this"))
	{
		RaceRulesFromThisMap();
		dbg_msg("race_parts", "%s", s_aRaceRules[s_RaceKind]);
		return;
	}
	if(str_startswith(pArgs, "rules "))
	{
		RaceRulesFromFile(pArgs + 6, IStorage::TYPE_ALL_OR_ABSOLUTE);
		dbg_msg("race_parts", "%s", s_aRaceRules[s_RaceKind]);
		return;
	}
	if(str_startswith(pArgs, "set "))
	{
		LoadRaceOptions(Storage());
		RaceOptParse(RaceOpt(), pArgs + 4);
		dbg_msg("race_parts", "set %s", pArgs + 4);
		return;
	}
	const bool Way2 = str_startswith(pArgs, "way2");
	const bool Way = !Way2 && str_startswith(pArgs, "way");
	if(Way || Way2)
		pArgs += Way2 ? 4 : 3;
	std::vector<int> vNum;
	for(const char *p = pArgs; *p;)
	{
		char *pEnd;
		const long v = strtol(p, &pEnd, 10);
		if(pEnd == p)
		{
			p++;
			continue;
		}
		vNum.push_back((int)v);
		p = pEnd;
	}
	if((Way || Way2) && vNum.size() >= 4)
	{
		s_RaceSeed = vNum.size() % 2 == 1 ? vNum.back() : 1;
		CDoodadTool::SPath Path;
		Path.m_Second = Way2;
		for(size_t i = 0; i + 1 < vNum.size(); i += 2)
			Path.m_vPoints.emplace_back(vNum[i], vNum[i + 1]);
		if(Way2)
			m_DoodadTool.m_vPaths.push_back(Path);
		else
			m_DoodadTool.m_vPaths = {Path};
		m_DoodadTool.m_RacePath = true;
		m_DoodadTool.m_DrawingPath = true;
		s_RaceKeepSeed = true;
		GenerateRaceParts();
		s_Race.m_Log = true;
		return;
	}
	if(vNum.size() < 4)
	{
		dbg_msg("race_parts", "usage: ed_race_parts_run \"x0 y0 x1 y1 [more rectangles] [seed]\"");
		return;
	}
	s_RaceSeed = vNum.size() % 4 == 1 ? vNum.back() : 1;
	m_DoodadTool.m_vAreas.clear();
	for(size_t i = 0; i + 3 < vNum.size(); i += 4)
		m_DoodadTool.m_vAreas.push_back(CDoodadTool::SArea{vNum[i], vNum[i + 1], vNum[i + 2], vNum[i + 3]});
	s_RaceKeepSeed = true;
	GenerateRaceParts();
	s_Race.m_Log = true;
}

CUi::EPopupMenuFunctionResult CEditor::PopupRaceParts(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUi *pUi = pEditor->Ui();
	CUIRect Row, Button;

	View.HSplitTop(12.0f, &Row, &View);
	pUi->DoLabel(&Row, s_RaceKind ? "Gores gen BETA" : "Race parts BETA", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);
	// the buttons and the status stay at the bottom, the settings scroll above them
	CUIRect Bottom;
	View.HSplitBottom(16.0f + 2.0f + 16.0f + 4.0f + 44.0f, &View, &Bottom);

	LoadRaceOptions(pEditor->Storage());
	SRaceOptions &Opt = RaceOpt();
	Opt.m_Gores = s_RaceKind;
	const bool Gores = s_RaceKind == 1;
	const std::string Before = RaceOptText(Opt);
	SLabelProperties Props;
	Props.m_MaxWidth = View.w - 14.0f;

	// own scrolling (the value buttons use left-drag themselves): drag the bar on the right, or drag with the left
	// button on an empty spot (labels, gaps), or the mouse wheel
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
		Thumb.y = Rail.y + (MaxScroll > 0.0f ? (Rail.h - Bar) * s_ScrollY / MaxScroll : 0.0f);
		const bool Down = pUi->MouseButton(0);
		if(Down && !s_DragBar && !s_DragContent && pUi->MouseButtonClicked(0))
		{
			if(pUi->MouseInside(&Rail))
			{
				s_DragBar = true;
				if(!pUi->MouseInside(&Thumb)) // a click on the rail jumps there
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
	Props.m_MaxWidth = View.w - 4.0f;

	static int s_aIds[64];
	static int s_aButtons[64];
	int NextId = 0, NextButton = 0;
	// the next row of the scrolled list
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
	// one row: two values (min / max, or two settings)
	const auto &&Pair = [&](const char *pLabelA, int &A, int MinA, int MaxA, const char *pTipA, const char *pLabelB, int &B, int MinB, int MaxB, const char *pTipB) {
		NextRow(16.0f);
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		Value(&Left, pLabelA, A, MinA, MaxA, pTipA);
		Value(&Row, pLabelB, B, MinB, MaxB, pTipB);
	};
	const auto &&Toggle = [&](CUIRect *pRect, const char *pOn, const char *pOff, int &v, const char *pTip) {
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], v ? pOn : pOff, v != 0, pRect, BUTTONFLAG_LEFT, pTip, IGraphics::CORNER_ALL))
			v = !v;
	};

	// ---- presets ----
	Title("Presets");
	static CLineInputBuffered<32> s_PresetName;
	static int s_DeleteArmed = -1;
	static int64_t s_DeleteTime = 0;
	static std::array<int, 4> s_aPresetIds[32];
	for(int p = 0; p < (int)RacePresets().size() && p < 32; p++)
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
		str_format(aName, sizeof(aName), "%d. %s", p + 1, RacePresets()[p].m_Name.c_str());
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][0], aName, RaceOptText(Opt) == RaceOptText([&]() { SRaceOptions o = DefaultRaceOptions(s_RaceKind); RaceOptParse(o, RacePresets()[p].m_Text.c_str()); o.m_StartPreset = Opt.m_StartPreset; return o; }()), &Load, BUTTONFLAG_LEFT, "Load this preset (all settings).", IGraphics::CORNER_ALL))
			ApplyRacePreset(RacePresets()[p]);
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][1], "1st", p == 0, &Up, BUTTONFLAG_LEFT, "Make this the first preset (the one the window can start with).", IGraphics::CORNER_ALL) && p > 0)
		{
			std::rotate(RacePresets().begin(), RacePresets().begin() + p, RacePresets().begin() + p + 1);
			SaveRacePresets(pEditor->Storage());
		}
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][2], "Save", false, &Over, BUTTONFLAG_LEFT, "Save the current settings into this preset.", IGraphics::CORNER_ALL))
		{
			SRaceOptions o = Opt;
			o.m_StartPreset = 0;
			RacePresets()[p].m_Text = RaceOptText(o);
			SaveRacePresets(pEditor->Storage());
		}
		const bool Armed = s_DeleteArmed == p && time_get() - s_DeleteTime < 3 * time_freq();
		if(pEditor->DoButton_Ex(&s_aPresetIds[p][3], Armed ? "Sure?" : "X", Armed, &Del, BUTTONFLAG_LEFT, "Delete this preset (click twice).", IGraphics::CORNER_ALL))
		{
			if(Armed)
			{
				RacePresets().erase(RacePresets().begin() + p);
				SaveRacePresets(pEditor->Storage());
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
			SRaceOptions o = Opt;
			o.m_StartPreset = 0;
			char aName[40];
			if(s_PresetName.IsEmpty())
				str_format(aName, sizeof(aName), "Preset %d", (int)RacePresets().size() + 1);
			else
				str_copy(aName, s_PresetName.GetString());
			RacePresets().push_back({aName, RaceOptText(o)});
			SaveRacePresets(pEditor->Storage());
			s_PresetName.Clear();
		}
	}
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Default settings", false, &Left, BUTTONFLAG_LEFT, "All settings back to the built-in defaults.", IGraphics::CORNER_ALL))
		{
			const int StartPreset = Opt.m_StartPreset;
			Opt = DefaultRaceOptions(s_RaceKind);
			Opt.m_StartPreset = StartPreset;
		}
		Toggle(&Row, "Open with 1st preset: on", "Open with 1st preset: off", Opt.m_StartPreset, "On: when the editor starts, the race settings are your first saved preset. Off: the settings you used last. (Default settings are always the built-in ones.)");
	}

	// ---- styles ----
	Title("Style (sets the gameplay settings)");
	for(int r = 0; r < 2; r++)
	{
		NextRow(16.0f);
		const float Bw = (Row.w - 4.0f) / 3.0f;
		for(int k = 0; k < 3; k++)
		{
			CUIRect B;
			Row.VSplitLeft(Bw, &B, &Row);
			Row.VSplitLeft(2.0f, nullptr, &Row);
			const SRaceStyle &S = (Gores ? s_aGoresStyles : s_aRaceStyles)[r * 3 + k];
			const bool On = Opt.m_Difficulty == S.m_Difficulty && Opt.m_Precision == S.m_Precision && Opt.m_Creativity == S.m_Creativity && Opt.m_Variety == S.m_Variety && Opt.m_Speed == S.m_Speed && Opt.m_Rooms == S.m_Rooms;
			if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], S.m_pName, On, &B, BUTTONFLAG_LEFT, S.m_pTip, IGraphics::CORNER_ALL))
			{
				Opt.m_Difficulty = S.m_Difficulty;
				Opt.m_Precision = S.m_Precision;
				Opt.m_Creativity = S.m_Creativity;
				Opt.m_Variety = S.m_Variety;
				Opt.m_Speed = S.m_Speed;
				Opt.m_Quality = S.m_Quality;
				Opt.m_Rooms = S.m_Rooms;
				Opt.m_Platforms = S.m_Platforms;
				Opt.m_Death = S.m_Death;
				Opt.m_Unhook = S.m_Unhook;
			}
		}
	}

	// ---- the route of the last generation on the map ----
	NextRow(16.0f, 6.0f);
	Toggle(&Row, "Show route on the map: on", "Show route on the map: off", g_Config.m_EdShowGenRoute, "After generating, the map shows the way the tee took: white run, yellow jump, blue hook (thin lines to the hook), red grenade, orange explosions, white dots where moves start, green start, red end.");

	// ---- the course: start, weapons, parts ----
	Title("Course");
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		Toggle(&Left, "Only parts: on", "Only parts: off", Opt.m_OnlyParts, "On: only the gameplay, no spawn, start line, finish line or start area (to join it to parts before and after). Off: a whole course with spawn, start area, start and finish line.");
		Toggle(&Row, "Open ends: on", "Open ends: off", Opt.m_OpenEnds, "Only parts with a drawn way: the tunnel's two ends are left open (the map's tiles there are kept), so the part joins what is before and after it. They stay closed when the course would play differently with them open.");
	}
	if(!Gores)
	{
		NextRow(16.0f);
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		Value(&Left, "Grenade at", Opt.m_GrenadeAt, -1, 9, "Where the tee gets the grenade: -1 = no grenade at all (no grenade parts), 0 = at the spawn (start with grenade; only parts: enters with it), 1-9 = a pickup at 1/10 - 9/10 of the way (no grenade moves before it, simple grenade jumps right after it).");
		char aMeaning[64];
		if(Opt.m_GrenadeAt < 0)
			str_copy(aMeaning, "no grenade");
		else if(Opt.m_GrenadeAt == 0)
			str_copy(aMeaning, Opt.m_OnlyParts ? "enters with grenade" : "grenade at the spawn");
		else
			str_format(aMeaning, sizeof(aMeaning), "pickup at %d/10 of the way", Opt.m_GrenadeAt);
		pUi->DoLabel(&Row, aMeaning, 9.0f, TEXTALIGN_MC);
	}
	Pair("Start area", Opt.m_StartRun, 1, 60, "Tiles from the spawn to the start line (the area before the start: with a grenade at the spawn you can take speed there).", "2nd way harder", Opt.m_AltHarder, 0, 10, "A second way (shift + drag a way from one spot of the course to a later one) is harder: +1 difficulty per 4, +1 precision per 2 (0 = as hard as the first way).");
	Text("Second ways: hold shift and draw from a spot of the course to a later one, then right click. They only cut through walls, the first way stays as it is (Redo 2nd ways makes them again).", 30.0f);
	// ---- gameplay ----
	Title("Gameplay (0 = off, 10 = most)");
	Pair("Difficulty", Opt.m_Difficulty, 1, 5, "1 very easy (runs, jumps, big spaces, few hazards) .. 5 expert (air grenades, double grenades, hazards close).", "Precision", Opt.m_Precision, 0, 10, "How close death and unhook come to the way (0 far, 10 right next to it).");
	Pair("Creativity", Opt.m_Creativity, 0, 10, "Unusual moves (falls, shots under, turning back to get around) and more random choices.", "Variety", Opt.m_Variety, 0, 10, "Anti-repetition: the same move kind again soon gets less likely.");
	Pair("Speed", Opt.m_Speed, 0, 10, "How much faster moves are preferred (speedrun flow; 0 = only getting on counts).", "Quality", Opt.m_Quality, 0, 10, "Make this many more whole courses and keep the best (how far, how fast, how many kinds of moves). Each one takes time.");
	if(Gores)
		Pair("Hook", Opt.m_HookUse, 0, 10, "How much hook swings are used (0 = only runs, jumps and falls).", "Time s", Opt.m_Seconds, 2, 600, "Time limit per course: when nothing reaches the end in this time, the farthest course is kept.");
	else
	{
		Pair("Hook", Opt.m_HookUse, 0, 10, "How much hook swings are used (0 = never).", "Grenade", Opt.m_GrenadeUse, 0, 10, "How much grenade jumps are used (0 = never, also with a grenade: no grenade parts).");
		Pair("Double gren.", Opt.m_DoubleUse, 0, 10, "How much double grenades are used (two grenades exploding together).", "Time s", Opt.m_Seconds, 2, 600, "Time limit per course: when nothing reaches the end in this time, the farthest course is kept.");
	}
	NextRow(16.0f);
	{
		CUIRect B1, B2, B3;
		const float Cw = (Row.w - 4.0f) / 3.0f;
		Row.VSplitLeft(Cw, &B1, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(Cw, &B2, &Row);
		Row.VSplitLeft(2.0f, nullptr, &B3);
		Value(&B1, "Platf. %", Opt.m_Platforms, 0, 100, "Thick floating platforms in rooms and big areas: how many of the places they fit get one (0 = none).");
		if(Gores)
			Value(&B2, "Freeze %", Opt.m_Freeze, 0, 100, "How much of the walls get a freeze lining (hooks go through it to the wall behind; the course never touches it, checked by the replay). 0 = none.");
		else
			Value(&B2, "Death", Opt.m_Death, 0, 100, "Death strips on floors near the course: 0 = off, more = more (never where the course touches them, never at the start or end).");
		Value(&B3, "Unhook", Opt.m_Unhook, 0, 100, "Unhook pieces on the walls near the course: 0 = off, more = more (never where the course hooks).");
	}
	if(Gores)
	{
		Pair("Freeze min", Opt.m_FreezeMin, 1, 6, "Freeze thickness: thinnest (tiles).", "max", Opt.m_FreezeMax, 1, 6, "Freeze thickness: thickest (tiles). The precision setting decides how close it comes to the way.");
		Opt.m_FreezeMax = std::max(Opt.m_FreezeMax, Opt.m_FreezeMin);
	}

	// ---- rules from a map ----
	Title("Rules from a map");
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "This map", false, &Left, BUTTONFLAG_LEFT, "Measure the open map's game layer (tunnel heights, shaft widths, floor steps, slopes, rooms, platforms, freeze, unhook, death) and set the shape and hazard settings to match it. Gameplay settings stay.", IGraphics::CORNER_ALL))
			pEditor->RaceRulesFromThisMap();
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Map file...", false, &Row, BUTTONFLAG_LEFT, "Choose a map file and set the shape and hazard settings to match its game layer, so new parts feel like that map (they are still new, nothing is copied).", IGraphics::CORNER_ALL))
		{
			pEditor->m_FileBrowser.ShowFileDialog(IStorage::TYPE_ALL, CFileBrowser::EFileType::MAP, "Rules from a map", "Use", "maps", "", CallbackRaceRulesMap, pEditor);
			return CUi::POPUP_CLOSE_CURRENT;
		}
	}
	Text(s_aRaceRules[s_RaceKind][0] ? s_aRaceRules[s_RaceKind] : "No map measured yet.", 60.0f);

	// ---- shape ----
	Title("Shape");
	NextRow(16.0f);
	{
		CUIRect Label;
		Row.VSplitLeft(40.0f, &Label, &Row);
		pUi->DoLabel(&Label, "Style:", 10.0f, TEXTALIGN_ML);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Tunnel", Opt.m_Style == 0, &Button, BUTTONFLAG_LEFT, "Like a hand-made rocket map: a clean tunnel with straight floors, 45 degree slopes, shafts and rooms with thick platforms. The course uses only the tunnel's floors, ceilings and walls (no thin lines), unhook and death spots near it.", IGraphics::CORNER_L))
			Opt.m_Style = 0;
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Built", Opt.m_Style == 1, &Row, BUTTONFLAG_LEFT, "The older style: the moves place the blocks they need inside the shape (floors to run on, landing floors, pads to shoot, hook blocks).", IGraphics::CORNER_R))
			Opt.m_Style = 1;
	}
	Pair("Height min", Opt.m_MinHeight, 4, 40, "Tunnel height of level pieces: smallest.", "max", Opt.m_MaxHeight, 4, 40, "Tunnel height of level pieces: biggest.");
	Opt.m_MaxHeight = std::max(Opt.m_MaxHeight, Opt.m_MinHeight);
	Pair("Shaft min", Opt.m_MinShaft, 4, 40, "Width of upright pieces (shafts): smallest.", "max", Opt.m_MaxShaft, 4, 40, "Width of upright pieces (shafts): biggest.");
	Opt.m_MaxShaft = std::max(Opt.m_MaxShaft, Opt.m_MinShaft);
	Pair("Step every", Opt.m_StepMin, 3, 200, "The tunnel height changes (a step in floor and ceiling) every this many tiles at least.", "to", Opt.m_StepMax, 3, 200, "... and at most.");
	Opt.m_StepMax = std::max(Opt.m_StepMax, Opt.m_StepMin);
	Pair("Room W min", Opt.m_MinRoomW, 8, 200, "Room width: smallest.", "max", Opt.m_MaxRoomW, 8, 200, "Room width: biggest.");
	Opt.m_MaxRoomW = std::max(Opt.m_MaxRoomW, Opt.m_MinRoomW);
	Pair("Room H min", Opt.m_MinRoomH, 8, 200, "Room height: smallest.", "max", Opt.m_MaxRoomH, 8, 200, "Room height: biggest.");
	Opt.m_MaxRoomH = std::max(Opt.m_MaxRoomH, Opt.m_MinRoomH);
	Pair("Rooms %", Opt.m_Rooms, 0, 100, "How many corners of the way become rooms.", "Wall", Opt.m_Wall, 1, 20, "Wall thickness: tiles of hook around the tunnel (1 = only the outline). Cells that nobody can get to are always filled.");
	NextRow(16.0f);
	{
		int Diag = Opt.m_Diagonals;
		Toggle(&Row, "45 degree slopes: on", "45 degree slopes: off", Diag, "Slanted pieces of the way become 45 degree slopes (on) or level / upright pieces (off).");
		Opt.m_Diagonals = Diag != 0;
	}

	// ---- generating ----
	Title("Generating");
	NextRow(16.0f);
	{
		CUIRect Left;
		Row.VSplitMid(&Left, &Row, 2.0f);
		Toggle(&Left, "Remove old: on", "Remove old: off", Opt.m_RemoveOld, "Generating removes the courses generated before near the new one (their tiles nobody changed get back what was there before). A second way only replaces older second ways in its place.");
		Toggle(&Row, "Clear box: on", "Clear box: off", Opt.m_ClearBox, "Generating first clears EVERYTHING in the new course's box (game and front layer), also hand-made tiles. Ctrl+Z brings it back.");
	}
	NextRow(16.0f);
	{
		CUIRect Left, Mid;
		const float Cw = (Row.w - 4.0f) / 3.0f;
		Row.VSplitLeft(Cw, &Left, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(Cw, &Mid, &Row);
		Row.VSplitLeft(2.0f, nullptr, &Row);
		s_RaceSeed = pEditor->UiDoValueSelector(&s_aIds[NextId++], &Left, "Seed", s_RaceSeed, 1, 999999, 1, 1.0f, "The seed of the course: the same seed, way and settings make the same course again (unless the time limit is reached). Right click to type one.", false, false, IGraphics::CORNER_ALL).m_Value;
		int Locked = s_RaceSeedLocked;
		Toggle(&Mid, "Keep seed: on", "Keep seed: off", Locked, "On: generating uses the seed shown (the same course again, or the same seed with other settings). Off: a new seed each time.");
		s_RaceSeedLocked = Locked != 0;
		if(pEditor->DoButton_Ex(&s_aButtons[NextButton++], "Next seed", false, &Row, BUTTONFLAG_LEFT, "Seed + 1 and keep it: another version of the course.", IGraphics::CORNER_ALL))
		{
			s_RaceSeed = s_RaceSeed % 999999 + 1;
			s_RaceSeedLocked = true;
		}
	}
	Text("Ctrl+Z undoes a generated course, Ctrl+Y brings it back.", 12.0f);
	s_ContentH = View.y - ContentTop + 4.0f;
	pUi->ClipDisable();
	if(RaceOptText(Opt) != Before)
		SaveRaceOptions(pEditor->Storage());

	// ---- bottom: status and buttons ----
	Bottom.HSplitTop(4.0f, nullptr, &Bottom);
	Bottom.HSplitTop(44.0f, &Row, &Bottom);
	SLabelProperties StatusProps;
	StatusProps.m_MaxWidth = Row.w;
	pUi->DoLabel(&Row, s_aRaceStatus, 8.0f, TEXTALIGN_TL, StatusProps);
	static int s_GenerateButton, s_AreaButton, s_WayButton, s_RedoAltsButton;
	Bottom.HSplitTop(16.0f, &Row, &Bottom);
	{
		const float ButtonW = (Row.w - 4.0f) / 3.0f;
		Row.VSplitLeft(ButtonW, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_WayButton, "Draw way", pEditor->m_DoodadTool.m_DrawingPath && pEditor->m_DoodadTool.m_RacePath, &Button, BUTTONFLAG_LEFT, "Close this window and draw the way on the map (like gores parts): the course follows it in a corridor of changing width. Shift + drag draws a second, harder way. Right click on the map makes it.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = false;
			pEditor->m_DoodadTool.m_DrawingPath = true;
			pEditor->m_DoodadTool.m_RacePath = true;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonW, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !pEditor->m_DoodadTool.m_vAreas.empty() && !pEditor->m_DoodadTool.m_DrawingPath, &Button, BUTTONFLAG_LEFT, "Close this window and select areas on the map: their shape is the course (the first area drawn is the start, the last one the finish). Drag selects, shift+drag deselects, right click makes it.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = true;
			pEditor->m_DoodadTool.m_DrawingPath = false;
			pEditor->m_DoodadTool.m_RacePath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_RedoAltsButton, "Redo 2nd ways", false, &Row, BUTTONFLAG_LEFT, "Make the second ways (shift + drag) again on the course that is there, without changing the first way.", IGraphics::CORNER_ALL) && !s_Race.m_Running)
		{
			s_vRaceAltsDone.clear();
			const bool Any = std::any_of(pEditor->m_DoodadTool.m_vPaths.begin(), pEditor->m_DoodadTool.m_vPaths.end(), [](const CDoodadTool::SPath &p) { return p.m_Second && p.m_vPoints.size() >= 2; });
			if(Any)
			{
				// made on the course that is there: the main way counts as made
				if(!pEditor->m_DoodadTool.m_vPaths.empty() && !pEditor->m_DoodadTool.m_vPaths[0].m_Second)
					s_vRaceMainPoints = pEditor->m_DoodadTool.m_vPaths[0].m_vPoints;
				pEditor->m_DoodadTool.m_RacePath = true;
				pEditor->GenerateRaceParts();
			}
			else
				str_copy(s_aRaceStatus, "No second way drawn: hold shift and draw one from a spot of the course to a later one.");
		}
	}
	Bottom.HSplitTop(2.0f, nullptr, &Bottom);
	Bottom.HSplitTop(16.0f, &Row, &Bottom);
	if(pEditor->DoButton_Ex(&s_GenerateButton, s_Race.m_Running ? "Generating..." : "Generate", s_Race.m_Running, &Row, BUTTONFLAG_LEFT, "Make a new race part along the drawn way or in each selected area (a new one every press, it replaces the old one; new second ways are added to the course). Ctrl+Z undoes it.", IGraphics::CORNER_ALL))
	{
		if(!s_Race.m_Running)
			pEditor->GenerateRaceParts();
	}
	return CUi::POPUP_KEEP_OPEN;
}

// the race tool works as race parts (0) or as the gores generator (1): the toolbar button that opened it decides
void CEditor::SetRaceKind(int Kind)
{
	m_SpeedKind = Kind == 2; // 2: the Speed parts button uses this tool's way drawing and right click
	if(Kind != 2)
		s_RaceKind = std::clamp(Kind, 0, 1);
}

// rules from a map: the measured values become the shape and hazard settings (gameplay settings stay)
static void ApplyRaceRules(IStorage *pStorage, const std::vector<int> &vGame, int W, int H, const char *pName)
{
	LoadRaceOptions(pStorage);
	SRaceOptions Opt = RaceOpt();
	Opt.m_Gores = s_RaceKind;
	std::string Report;
	if(!MeasureMapRules(vGame, W, H, Opt, &Report))
	{
		str_format(s_aRaceRules[s_RaceKind], sizeof(s_aRaceRules[s_RaceKind]), "%s: too little to measure (it needs walls and tunnels in the game layer).", pName);
		return;
	}
	RaceOpt() = Opt;
	SaveRaceOptions(pStorage);
	str_format(s_aRaceRules[s_RaceKind], sizeof(s_aRaceRules[s_RaceKind]), "From %s: %s.", pName, Report.c_str());
	str_format(s_aRaceStatus, sizeof(s_aRaceStatus), "Settings set from %s.", pName);
}

void CEditor::RaceRulesFromThisMap()
{
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame)
	{
		str_copy(s_aRaceRules[s_RaceKind], "The map has no game layer.");
		return;
	}
	std::vector<int> vGame((size_t)pGame->m_Width * pGame->m_Height);
	for(size_t i = 0; i < vGame.size(); i++)
		vGame[i] = pGame->m_pTiles[i].m_Index;
	ApplyRaceRules(Storage(), vGame, pGame->m_Width, pGame->m_Height, Map()->m_aFilename[0] ? fs_filename(Map()->m_aFilename) : "this map");
}

// a map file's game layer (only the tiles' indices), read without opening the map
// the game layer of a map file (tile numbers, W*H), without opening the map
bool CEditor::ReadMapGameLayer(const char *pPath, int StorageType, std::vector<int> &vGame, int &W, int &H)
{
	CDataFileReader Reader;
	if(!Reader.Open(Storage(), pPath, StorageType))
		return false;
	int GroupStart, NumGroups, LayerStart, NumLayers;
	Reader.GetType(MAPITEMTYPE_GROUP, &GroupStart, &NumGroups);
	Reader.GetType(MAPITEMTYPE_LAYER, &LayerStart, &NumLayers);
	for(int g = 0; g < NumGroups; g++)
	{
		const CMapItemGroup *pGroup = static_cast<const CMapItemGroup *>(Reader.GetItem(GroupStart + g));
		for(int l = 0; l < pGroup->m_NumLayers; l++)
		{
			if(pGroup->m_StartLayer + l >= NumLayers)
				break;
			const CMapItemLayer *pLayer = static_cast<const CMapItemLayer *>(Reader.GetItem(LayerStart + pGroup->m_StartLayer + l));
			if(!pLayer || pLayer->m_Type != LAYERTYPE_TILES)
				continue;
			const CMapItemLayerTilemap *pTilemap = reinterpret_cast<const CMapItemLayerTilemap *>(pLayer);
			if(!(pTilemap->m_Flags & TILESLAYERFLAG_GAME))
				continue;
			W = pTilemap->m_Width;
			H = pTilemap->m_Height;
			vGame.assign((size_t)W * H, 0);
			const CTile *pData = static_cast<const CTile *>(Reader.GetData(pTilemap->m_Data));
			if(pData)
			{
				const int NumStored = Reader.GetDataSize(pTilemap->m_Data) / sizeof(CTile);
				const bool UsesSkip = pTilemap->m_Version >= 4;
				int64_t Pos = 0;
				for(int i = 0; i < NumStored && Pos < (int64_t)vGame.size(); i++)
				{
					const int Repeat = UsesSkip ? pData[i].m_Skip + 1 : 1;
					for(int r = 0; r < Repeat && Pos + r < (int64_t)vGame.size(); r++)
						vGame[Pos + r] = pData[i].m_Index;
					Pos += Repeat;
				}
				Reader.UnloadData(pTilemap->m_Data);
			}
			return true;
		}
	}
	vGame.clear();
	return true;
}

void CEditor::RaceRulesFromFile(const char *pPath, int StorageType)
{
	std::vector<int> vGame;
	int W = 0, H = 0;
	if(!ReadMapGameLayer(pPath, StorageType, vGame, W, H))
	{
		str_format(s_aRaceRules[s_RaceKind], sizeof(s_aRaceRules[s_RaceKind]), "Could not open %s.", pPath);
		return;
	}
	if(vGame.empty())
	{
		str_format(s_aRaceRules[s_RaceKind], sizeof(s_aRaceRules[s_RaceKind]), "%s has no game layer.", fs_filename(pPath));
		return;
	}
	ApplyRaceRules(Storage(), vGame, W, H, fs_filename(pPath));
}

bool CEditor::CallbackRaceRulesMap(const char *pFilename, int StorageType, void *pUser)
{
	CEditor *pEditor = static_cast<CEditor *>(pUser);
	pEditor->RaceRulesFromFile(pFilename, StorageType);
	pEditor->OnDialogClose();
	pEditor->OpenRaceParts(200.0f, 40.0f); // back to the window, with what was found
	return true;
}

void CEditor::OpenRaceParts(float X, float Y)
{
	if(m_SpeedKind)
	{
		OpenSpeedParts(X, Y);
		return;
	}
	static SPopupMenuId s_PopupRacePartsId;
	if(Ui()->IsPopupOpen(&s_PopupRacePartsId))
		return;
	const float H = std::min(560.0f, Ui()->Screen()->h - 20.0f);
	Ui()->DoPopupMenu(&s_PopupRacePartsId, X, std::min(Y, Ui()->Screen()->h - H - 10.0f), 340.0f, H, this, PopupRaceParts);
}

// the route the last generation took (race: the tee's real way, colored by move, hooks and explosions; gores: the
// middle of the way it laid), thick enough to see when zoomed out
void CEditor::RenderGenRoutes(CLayerGroup *pGroup)
{
	if(!g_Config.m_EdShowGenRoute || m_vGenRoutes.empty() || str_comp(m_aGenRouteMap, Map()->m_aFilename) != 0)
		return;
	pGroup->MapScreen();
	const float WorldPerPixel = Graphics()->GetScreen().Width() / std::max(1, Graphics()->ScreenWidth());
	const float Half = std::max(3.0f, 1.5f * WorldPerPixel);
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	const auto &&Segment = [&](vec2 a, vec2 b, float h) {
		vec2 d = b - a;
		const float Len = length(d);
		if(Len < 0.01f)
			return;
		const vec2 n = vec2(-d.y, d.x) / Len * h;
		IGraphics::CFreeformItem Item(a.x + n.x, a.y + n.y, a.x - n.x, a.y - n.y, b.x + n.x, b.y + n.y, b.x - n.x, b.y - n.y);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	};
	for(const SGenRoute &Route : m_vGenRoutes)
	{
		// hooks: thin blue lines from the tee to where it hooks
		Graphics()->SetColor(0.3f, 0.7f, 1.0f, 0.35f);
		for(const auto &Hook : Route.m_vHooks)
			Segment(Hook.first, Hook.second, Half * 0.4f);
		for(size_t i = 1; i < Route.m_vPoints.size(); i++)
		{
			const ColorRGBA &c = Route.m_vColors[i];
			Graphics()->SetColor(c.r, c.g, c.b, c.a);
			Segment(Route.m_vPoints[i - 1], Route.m_vPoints[i], Half);
		}
		// explosions orange, move starts white dots, start green, end red
		const auto &&Dot = [&](vec2 p, float r) {
			IGraphics::CQuadItem Quad(p.x - r, p.y - r, 2 * r, 2 * r);
			Graphics()->QuadsDrawTL(&Quad, 1);
		};
		Graphics()->SetColor(1.0f, 0.6f, 0.1f, 0.7f);
		for(const vec2 &e : Route.m_vExplosions)
			Dot(e, Half * 2.5f);
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.9f);
		for(const vec2 &m : Route.m_vMoveStarts)
			Dot(m, Half * 1.6f);
		if(!Route.m_vPoints.empty())
		{
			Graphics()->SetColor(0.2f, 1.0f, 0.3f, 1.0f);
			Dot(Route.m_vPoints.front(), Half * 3.0f);
			Graphics()->SetColor(1.0f, 0.2f, 0.2f, 1.0f);
			Dot(Route.m_vPoints.back(), Half * 3.0f);
		}
	}
	Graphics()->QuadsEnd();
	Ui()->MapScreen();
}
