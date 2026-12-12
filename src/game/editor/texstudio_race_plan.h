#ifndef GAME_EDITOR_TEXSTUDIO_RACE_PLAN_H
#define GAME_EDITOR_TEXSTUDIO_RACE_PLAN_H

// TexStudio race generator: builds a rocket race part in a box of tiles, move by move (run, jump, grenade boost,
// shoot under, double grenade, hook swing, landing). Every move is simulated with the game's own physics (the
// client prediction world: CCharacter, CProjectile, explosions), only the blocks the move needs are placed, and the
// whole part is replayed with the recorded inputs at the end, so a generated part is always possible.
// Editor independent (tiles in, tiles out), so it can be tested without the editor.

#include <base/vmath.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct SRaceTick
{
	vec2 m_Pos; // tee position (pixels, box coordinates)
	vec2 m_Vel; // units per tick
	int m_HookState;
	vec2 m_HookPos;
	bool m_Fire; // a grenade was shot this tick
	bool m_Grounded;
	std::vector<vec2> m_vGrenades; // grenades in flight
	std::vector<vec2> m_vExplosions; // grenades that exploded this tick
};

struct SRaceMove
{
	std::string m_Name;
	int m_FirstTick;
	int m_LastTick;
	int m_Kind = -1; // the move kind (for the variety option)
};

struct SRacePlanResult
{
	bool m_Ok = false;
	int m_Width = 0, m_Height = 0;
	int m_SpawnX = 0, m_SpawnY = 0; // the tile the tee starts in (the plan's spawn)
	int m_Reached = 0, m_WayLength = 0; // how far along the shape the course goes (tiles), of the whole way
	std::vector<int> m_vTiles; // game layer indices in the box (0 = air, -1 = leave the map's tile as it is)
	std::vector<SRaceTick> m_vPath;
	std::vector<SRaceMove> m_vMoves;
	std::string m_Log;
	int m_PickupX = -1, m_PickupY = -1; // the grenade pickup (box tiles), -1 = none
	int m_PickupTick = -1; // the tick the tee takes it (-1 none; 0 = has it from the start)
	bool m_StartGrenade = false; // the tee has a grenade from the start (pickup at the spawn, or entering with one)
	bool m_Lines = true; // start and finish lines were placed
	int m_StartLineX = -1, m_StartLineY = -1, m_FinishX = -1, m_FinishY = -1; // a cell of each line (box tiles)
	int m_EndX = -1, m_EndY = -1; // where the course ends (box tiles)
	int m_Quality = 0; // 0-100: how far it goes, how fast, how many kinds of moves
	int m_Difficulty = 0; // the difficulty it was made with (1-5)
	bool m_OpenStart = false, m_OpenEnd = false; // only parts: the ends of the way were left open
	int m_Courses = 0; // full courses compared (quality option)
};

// How the course is made (the race parts window). Values 0-10: 0 = off, 10 = most.
struct SRaceOptions
{
	// 0 tunnel (like a hand-made rocket map): the shape is a clean tunnel with straight floors, 45 degree slopes, shafts
	// and rooms with thick platforms; the course only uses the shape's floors, ceilings and walls (grenades at the
	// floor, ceiling and walls, hooks), no thin lines are added (only thick help blocks where nothing else gets on).
	// 1 built: the moves place the blocks they need (floors to run on, landing floors, pads to shoot, hook blocks).
	int m_Style = 0;
	int m_MinHeight = 7, m_MaxHeight = 12; // tunnel height on level pieces of a drawn way (tiles); shafts are about MinHeight wide
	bool m_Diagonals = true; // a drawn way may have 45 degree pieces (else only level and upright ones)
	int m_Rooms = 35; // percent of a drawn way's corners that become a big room
	int m_Platforms = 50; // thick floating platforms in open spaces (rooms, big areas), percent of the places they fit
	int m_Death = 30, m_Unhook = 40; // death strips on floors / unhook pieces on walls near the course (never where the course touches them), 0 = none, 100 = many
	int m_MinShaft = 7, m_MaxShaft = 9; // width of a drawn way's upright pieces (tiles)
	int m_MinRoomW = 26, m_MaxRoomW = 50, m_MinRoomH = 16, m_MaxRoomH = 32; // room sizes (tiles)
	int m_StepMin = 20, m_StepMax = 40; // the tunnel height changes every StepMin-StepMax tiles
	int m_Wall = 1; // wall thickness around a drawn way (tiles of hook outside the tunnel)
	int m_HookUse = 5, m_GrenadeUse = 5, m_DoubleUse = 5; // how much the course uses hook swings / grenade jumps / double grenades (0 = never)
	int m_Seconds = 30; // time limit per course
	int m_RemoveOld = 1; // editor: generating removes earlier generated courses near the new one
	int m_ClearBox = 0; // editor: generating clears the whole box of the new course first (also hand-made tiles)
	// gameplay
	int m_Difficulty = 3; // 1 very easy .. 5 expert: easy moves (run, jump, fall) or hard ones (air grenades, double grenades), hazards
	int m_Precision = 5; // how close death and unhook come to the course (0 far, 10 right next to it)
	int m_Creativity = 5; // unusual moves (falls, shots under, turning back to get around), more random choices
	int m_Variety = 5; // anti-repetition: the same move kind again soon gets less likely
	int m_Speed = 5; // how much faster moves are preferred (speedrun flow)
	int m_Quality = 2; // full courses compared, the best kept (0 = the first one; each costs time)
	// weapons: -1 no grenade at all, 0 at the spawn (start with grenade), 1-9 a pickup at N/10 of the way
	int m_GrenadeAt = 0;
	int m_StartRun = 3; // tiles from the spawn to the start line (the start area)
	int m_OnlyParts = 0; // no spawn, start line, finish line or pickup at the start: only the gameplay (to join to other parts)
	int m_OpenEnds = 1; // only parts with a drawn way: the tunnel's ends stay open (the map's tiles there are kept)
	int m_AltHarder = 5; // a second drawn way is harder than the first: +difficulty, +precision (0 = same)
	int m_StartPreset = 0; // editor: the window starts with the first saved preset (else the last used settings)
	// gores (the Gores gen button): no grenades, freeze lines the walls near the way (hooks go through it to the wall
	// behind), the course never touches it; checked with the replay like everything else
	int m_Gores = 0;
	int m_Freeze = 80; // how much of the walls get a freeze lining (0 = none, 100 = all)
	int m_FreezeMin = 1, m_FreezeMax = 2; // freeze thickness (tiles)
	// filled by the editor / RaceWayShape (box sized), not saved; empty = none
	std::vector<bool> m_vWall; // cells that must be wall (between parts of the way far apart along it, pockets, the wall band)
	std::vector<bool> m_vOpen; // the way's end caps: left as the map has them when only parts + open ends
	std::vector<int> m_vFixed; // the map's game tiles in the box (a second way: what is there is kept; -2 = air that is no course's, free to use)
	std::vector<bool> m_vProtect; // cells another course touches: never changed
	bool m_Alt = false; // a second way: joins an existing course, never changes the map's free cells
	int m_EnterGrenade = -1; // -1: from GrenadeAt; 0 / 1: the tee enters without / with a grenade
};

// Width/Height: the box in tiles; vMask: the selected cells of the box (empty = all). The outline of the selection
// becomes the wall (hook blocks), the way goes from one end of the selection to the other. Seed picks the part.
// m_vTiles covers the box; cells outside the mask stay 0 and must not be written; selected cells the course doesn't
// use (walls moved in, the rest after an early end) are solid.
// vStart / vEnd (optional, box sized): where the course must start and end (the first and the last area the user
// selected); the start is the spot of vStart farthest from vEnd, the finish the spot of vEnd farthest from vStart.
// Without them the course goes between the two farthest ends of the shape. Carve: the walls go in from the
// selection's edges by random amounts (uneven walls); off for shapes that are uneven already (a drawn way).
// A course that can't reach the end in the time (30 s) stops where it got, the rest of the shape is cut off by a wall.
// pProgress (optional): set to how far the farthest course got, in percent of the way (read by the editor thread).
bool PlanRacePart(int Width, int Height, const std::vector<bool> &vMask, uint32_t Seed, SRacePlanResult &Result,
	const std::vector<bool> &vStart = {}, const std::vector<bool> &vEnd = {}, bool Carve = true, std::atomic<int> *pProgress = nullptr,
	const SRaceOptions &Options = {});

// A drawn way (tile points, start first) as a corridor around it: straight pieces (level, upright, and 45 degrees with
// Diagonals), the tunnel height changes in steps along the way, some corners become rooms. Out: the box (X0, Y0, W, H
// in tiles), the corridor cells, and the start / end pieces (around the first / last point). pWall (box sized): cells
// of the mask that must be wall: between parts of the way that are far apart along it (no shortcuts where the way
// comes back near itself or a room touches another part), closed pockets, and the wall band (Options.m_Wall).
// pOpen (box sized): the wall cells behind the first point and beyond the last one (the way's end caps).
void RaceWayShape(const std::vector<ivec2> &vPoints, uint32_t Seed, int &X0, int &Y0, int &W, int &H,
	std::vector<bool> &vMask, std::vector<bool> &vStart, std::vector<bool> &vEnd, const SRaceOptions &Options = {},
	std::vector<bool> *pWall = nullptr, std::vector<bool> *pOpen = nullptr);

// Rules from a map: the map's game layer (W x H indices) is measured (tunnel heights, shaft widths, how often the floor
// steps, slopes, rooms, platforms, freeze amount and thickness, unhook and death on the walls, grenade pickups) and
// the options get those values (only the shape and hazard ones; gameplay settings stay). pReport: what was found,
// one line per value. False when the map has too little to measure.
bool MeasureMapRules(const std::vector<int> &vGame, int W, int H, SRaceOptions &Opt, std::string *pReport);

#endif
