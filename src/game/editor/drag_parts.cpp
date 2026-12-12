// Drag parts, made the way the hand-made parts of dragpart.map play (time checkpoints 1 to 10 there):
// - the tee that drags runs on top of the ceiling, the frozen tee is in the freeze pool under it;
// - the hook reaches the pool only where two ceiling pieces touch at a corner (every step up or down), through open
//   freeze windows and through evil teles beside a corner (the hook goes through, the tee is sent back);
// - no ceiling piece is longer than the hook point distance, so there is always a corner to hook through;
// - the pool ends in an evil tele row (back to the start of the part); the way out is a hole 1 to 3 wide in the floor
//   where the evil row stops, next to the end pole. It drops the tee into the air above the next part, where it
//   becomes the dragger;
// - the dragger jumps into the freeze shaft behind the end pole and falls into the start pocket of the next part, so
//   it is the frozen tee there (the tele out of that part is in the pocket);
// - the last part ends in a channel up past a tall pole, the tee is pulled out onto the outer wall;
// - other pieces: thin lines with a stub on their end, raised freeze boxes with an evil tele on their edge, stoppers
//   hanging into the pool, platforms in the air, hookable walls and floor, a short tele for the dragger;
// - time checkpoints: one where a part starts, one where its tee lands at the end.
// Parts stack downward, every one turned the other way. Tele numbers are taken in order 1, 2, 3 ..., numbers already
// used in the map are skipped, time checkpoints go on from the highest one in the map.

#include "editor.h"
#include "editor_actions.h"

#include "mapitems/layer_front.h"
#include "mapitems/layer_tele.h"

#include <base/str.h>

#include <engine/shared/config.h>

#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <random>
#include <vector>

namespace
{
struct SDragSettings
{
	int m_Parts = 0; // 0: as many as fit
	int m_Length = 0; // 0: as wide as the area
	int m_PoolDepth = 8;
	int m_Air = 10; // room above the ceiling for the tee that drags
	int m_Levels = 2; // how many 3 row steps the ceiling can go down
	int m_StepDown = 60; // percent of the steps that go down (the others go up)
	int m_HookGap = 12; // the longest ceiling piece without a hook point
	int m_Windows = 2;
	int m_Lines = 3;
	int m_Stubs = 40; // percent of the lines with a stub on their end
	int m_Boxes = 1;
	int m_EdgeEvils = 1;
	int m_Stoppers = 1;
	int m_Platforms = 1; // small bars in the air above the ceiling for the dragger
	int m_HookWalls = 25; // percent of the parts with hookable walls and floor
	int m_ExitWidth = 0; // 0: 1 to 3
	int m_ShortTele = 30; // percent of the parts with an evil tele for the dragger on a corner
	bool m_TimeCps = true;
	bool m_Unfreeze = true;
	bool m_Replace = true;
	unsigned m_Seed = 1;
};
SDragSettings s_DragSettings;
char s_aDragStatus[192] = "";

constexpr int WALL = 3; // the X~X walls
constexpr int START_W = 7;
constexpr int SHAFT_W = 6;
constexpr int MIN_PART_W = 40;

struct SDragCell
{
	char m_Game = '.'; // . air, # hook, X unhook, ~ freeze, u unfreeze, c time checkpoint
	unsigned char m_Cp = 0;
	unsigned char m_TeleType = 0;
	unsigned char m_TeleNumber = 0;
	bool m_Used = false; // written by the part, the other cells stay as they are
};

int PartTop(const SDragSettings &S) { return std::max(S.m_Air, 6); }
int PartHeight(const SDragSettings &S)
{
	return PartTop(S) + 3 * std::clamp(S.m_Levels, 0, 4) + 3 + std::max(S.m_PoolDepth, 5) + 3;
}

// one part, built from left to right, mirrored when it goes left
struct SDragPart
{
	int m_W = 0, m_H = 0;
	std::vector<SDragCell> m_vCells;
	SDragCell &At(int x, int y) { return m_vCells[(size_t)y * m_W + x]; }
	bool Inside(int x, int y) const { return x >= 0 && y >= 0 && x < m_W && y < m_H; }
	void Set(int x, int y, char Game)
	{
		if(!Inside(x, y))
			return;
		At(x, y).m_Game = Game;
		At(x, y).m_Used = true;
	}
	void SetTele(int x, int y, int Type, int Number)
	{
		if(!Inside(x, y) || Number <= 0)
			return;
		At(x, y).m_TeleType = Type;
		At(x, y).m_TeleNumber = Number;
		At(x, y).m_Used = true;
	}
	void SetCp(int x, int y, int Tile)
	{
		if(!Inside(x, y) || Tile <= 0)
			return;
		Set(x, y, 'c');
		At(x, y).m_Cp = Tile;
	}
	// a 3 wide wall: rows XXX and X~X one after the other (# instead of X: a hook wall)
	void VWall(int x, int y0, int y1, char Solid = 'X')
	{
		for(int y = y0; y <= y1; y++)
			for(int k = 0; k < 3; k++)
				Set(x + k, y, (y % 2 == 1 && k == 1) ? '~' : Solid);
	}
	// a 3 high bar: X on top and bottom, X~X~X in the middle, X at both ends
	void HBar(int x0, int x1, int y, char Solid = 'X')
	{
		for(int x = x0; x <= x1; x++)
		{
			Set(x, y, Solid);
			Set(x, y + 1, (x == x0 || x == x1 || (x - x0) % 2 == 0) ? Solid : '~');
			Set(x, y + 2, Solid);
		}
	}
};

struct SPiece
{
	int m_X0, m_X1, m_Top, m_Bot;
};

// Builds one part. Number: its tele (pool evil row and tele out), Short: the evil tele for the dragger, CpStart: the
// time checkpoint at its start, CpLand: the one of the part above, where its tee lands, CpEnd: the one at the end of
// the last part (0: none)
SDragPart BuildPart(const SDragSettings &S, std::mt19937 &Rng, int W, bool First, bool Last, int Number, int Short, int CpStart, int CpLand, int CpEnd)
{
	const auto &&Rand = [&](int Lo, int Hi) { return std::uniform_int_distribution<int>(Lo, std::max(Lo, Hi))(Rng); };
	SDragPart P;
	const int Top = PartTop(S); // the row of the start bar and of the highest ceiling pieces
	const int Hi = Top + 3 * std::clamp(S.m_Levels, 0, 4); // the lowest top row of a ceiling piece
	const int BandBottom = Hi + 2;
	const int PoolBottom = BandBottom + std::max(S.m_PoolDepth, 5); // the evil tele row
	const int FloorY = PoolBottom + 1;
	const int Gap = std::clamp(S.m_HookGap, 6, 30);
	P.m_W = W;
	P.m_H = PartHeight(S);
	P.m_vCells.assign((size_t)P.m_W * P.m_H, SDragCell());
	const int PoleX = W - 12; // the end pole, 3 wide (6 in the last part)
	const int ShaftX = PoleX + WALL;
	const int ExitW = S.m_ExitWidth > 0 ? std::clamp(S.m_ExitWidth, 1, 3) : Rand(1, 3);
	const int HoleX0 = PoleX - ExitW;
	const int CeilX1 = PoleX - 1;
	const int PoolX1 = Last ? W - WALL - 1 : CeilX1;

	// everything inside the part starts as air, so it replaces what was there
	for(int y = 0; y < P.m_H; y++)
		for(int x = 0; x < W; x++)
			P.Set(x, y, '.');

	// outer walls and floor, like in dragpart.map the ones of some parts are hookable
	const char Outer = Rand(0, 99) < S.m_HookWalls ? '#' : 'X';
	P.VWall(0, First ? Top : 0, FloorY + 2, Outer);
	P.VWall(W - WALL, Last ? Top : 0, FloorY + 2, Outer);
	P.HBar(0, W - 1, FloorY, Outer);

	std::vector<int> vSurface(W, BandBottom + 1); // the first freeze row of every pool column
	std::vector<SPiece> vBars; // for the stoppers
	std::vector<std::array<int, 2>> vCorners; // the air cells beside the corners the hook goes through
	SPiece Cur;
	int X;
	bool FreeTop = false; // after a window the next piece can be at any height
	bool ForceDown = false; // the next piece must step down from Cur
	std::array<int, 2> ShortOut;
	if(First)
	{
		// the start bar, the tele out on it, a freeze window right after it where the dragged tee goes in
		P.HBar(WALL, WALL + START_W - 1, Top);
		for(int x = WALL; x < WALL + START_W; x++)
			vSurface[x] = Top + 3;
		P.SetTele(WALL + 2, Top - 2, TILE_TELEOUT, Number);
		P.SetTele(WALL + 4, Top - 2, TILE_TELEOUT, Number);
		P.SetCp(WALL + 3, Top - 2, CpStart);
		if(S.m_Unfreeze)
			for(int x = WALL + 1; x <= WALL + 5; x++)
				P.Set(x, Top - 1, 'u');
		ShortOut = {WALL + 1, Top - 2};
		X = WALL + START_W;
		const int Window = Rand(3, 5);
		for(int x = X; x < X + Window; x++)
			vSurface[x] = Top + 1;
		X += Window;
		Cur = {WALL, WALL + START_W - 1, Top, Top + 2};
		FreeTop = true;
	}
	else
	{
		// the pocket under the shaft of the part above: freeze from the top, the tele out in it, a short bar to land
		// on; the pole beside it is the end pole of the part above
		for(int x = WALL; x < WALL + SHAFT_W; x++)
			vSurface[x] = 0;
		P.HBar(WALL, WALL + 3, Top);
		P.SetTele(WALL + 1, Top - 1, TILE_TELEOUT, Number);
		P.SetTele(WALL + 2, Top - 1, TILE_TELEOUT, Number);
		P.SetCp(WALL + 3, Top - 1, CpStart);
		P.VWall(WALL + SHAFT_W, 0, Top - 1);
		for(int x = WALL + SHAFT_W; x < WALL + SHAFT_W + 3; x++)
			vSurface[x] = Top;
		X = WALL + SHAFT_W + 3;
		// the tee of the part above falls out of its hole onto the first piece here
		for(int x = X; x < X + 3; x++)
			P.SetCp(x, Top - 1, CpLand);
		ShortOut = {X + 1, Top - 2};
		Cur = {WALL + SHAFT_W, WALL + SHAFT_W + 2, 0, Top - 1};
		ForceDown = true;
	}

	enum
	{
		KIND_BAR = 0,
		KIND_LINE,
		KIND_BOX,
	};
	while(X <= CeilX1)
	{
		const int Remaining = CeilX1 - X + 1;
		const bool Free = !FreeTop && !ForceDown && Remaining > 16;
		// the joint: a corner, a window or an evil tele beside a corner
		bool Evil = false;
		if(Free)
		{
			const int Pick = Rand(0, 5 + std::max(S.m_Windows, 0) + std::max(S.m_EdgeEvils, 0));
			if(Pick >= 6 && Pick < 6 + S.m_Windows)
			{
				const int Window = Rand(3, 5);
				for(int x = X; x < X + Window; x++)
					vSurface[x] = std::min(Cur.m_Top + 1, BandBottom);
				X += Window;
				FreeTop = true;
				continue;
			}
			Evil = Pick >= 6 + S.m_Windows && Number > 0 && Cur.m_Bot + 2 <= Hi;
		}
		// the piece
		int Kind = KIND_BAR;
		if(Free)
		{
			const int BoxWeight = !Evil && Cur.m_Top - 6 >= 1 ? std::max(S.m_Boxes, 0) : 0;
			const int Pick = Rand(0, 5 + std::max(S.m_Lines, 0) + BoxWeight);
			if(Pick >= 6)
				Kind = Pick < 6 + S.m_Lines ? KIND_LINE : KIND_BOX;
		}
		int Width = Kind == KIND_BOX ? Rand(7, std::min(11, Gap)) : Kind == KIND_LINE ? Rand(6, Gap) : Rand(5, Gap);
		if(Remaining - Width < 6)
		{
			Kind = KIND_BAR; // the last piece reaches the end pole
			Width = Remaining;
		}
		const int X1 = X + Width - 1;

		if(Kind == KIND_BOX)
		{
			// a raised freeze box: its cap high in the air, the freeze in it is part of the pool; corners on both sides
			const int CapY = Cur.m_Top - Rand(4, 6);
			const int Bt = Rand(std::max(Top, CapY + 4), Hi); // the top of the piece after it
			P.HBar(X, X1, CapY);
			for(int y = CapY + 3; y < Cur.m_Top; y++)
				P.Set(X, y, 'X');
			for(int y = CapY + 3; y < Bt; y++)
				P.Set(X1, y, 'X');
			vSurface[X] = Cur.m_Top;
			for(int x = X + 1; x < X1; x++)
				vSurface[x] = CapY + 3;
			vSurface[X1] = Bt;
			vCorners.push_back({X - 1, Cur.m_Top - 1});
			vCorners.push_back({X1 + 1, Bt - 1});
			if(Number > 0 && Rand(0, 1))
				for(int y = std::max(Bt - 3, CapY + 3); y < Bt; y++)
					P.SetTele(X1 + 1, y, TILE_TELEINEVIL, Number); // only the edge of the box can be hooked
			Cur = {X1, X1, CapY, Bt - 1};
			ForceDown = true;
			FreeTop = false;
			X = X1 + 1;
			continue;
		}

		const int H = Kind == KIND_LINE ? 1 : 3;
		int NewTop;
		if(FreeTop)
			NewTop = Rand(Top, BandBottom - H + 1);
		else if(Evil)
		{
			// an evil tele beside the corner, below it a wall down to the lower piece
			NewTop = std::min(Cur.m_Bot + 1 + Rand(1, 3), BandBottom - H + 1);
			for(int y = std::max(Cur.m_Top, Cur.m_Bot - 2); y <= Cur.m_Bot; y++)
				P.SetTele(X, y, TILE_TELEINEVIL, Number);
			for(int y = Cur.m_Bot + 1; y < NewTop; y++)
				P.Set(X, y, 'X');
			vCorners.push_back({X, Cur.m_Bot});
		}
		else
		{
			// a step: the pieces touch only at their corners
			const int Down = Cur.m_Bot + 1, Up = Cur.m_Top - H;
			const bool CanDown = Down + H - 1 <= BandBottom, CanUp = !ForceDown && Up >= Top;
			if(CanDown && (!CanUp || Rand(0, 99) < S.m_StepDown))
			{
				NewTop = Down;
				vCorners.push_back({X, Cur.m_Bot});
			}
			else if(CanUp)
			{
				NewTop = Up;
				vCorners.push_back({X - 1, Cur.m_Top - 1});
			}
			else
				NewTop = std::clamp(Cur.m_Top, Top, BandBottom - H + 1);
		}

		if(Kind == KIND_LINE)
		{
			for(int x = X; x <= X1; x++)
			{
				P.Set(x, NewTop, 'X');
				vSurface[x] = NewTop + 1;
			}
			Cur = {X, X1, NewTop, NewTop};
			if(NewTop - 2 >= 1 && Rand(0, 99) < S.m_Stubs)
			{
				P.HBar(X1 - 2, X1, NewTop - 2); // a stub rising from its end
				Cur = {X1 - 2, X1, NewTop - 2, NewTop};
			}
		}
		else
		{
			P.HBar(X, X1, NewTop);
			for(int x = X; x <= X1; x++)
				vSurface[x] = NewTop + 3;
			Cur = {X, X1, NewTop, NewTop + 2};
			vBars.push_back(Cur);
		}
		FreeTop = false;
		ForceDown = false;
		X = X1 + 1;
	}
	const int PoleTop = FreeTop ? Top : Cur.m_Top;

	// the end
	if(!Last)
	{
		// the end pole down through the floor, the shaft behind it, the hole beside it where the evil row stops
		P.VWall(PoleX, PoleTop, FloorY + 2);
		for(int y = PoleTop; y <= FloorY + 2; y++)
			for(int x = ShaftX; x < ShaftX + SHAFT_W; x++)
				P.Set(x, y, '~');
		for(int x = HoleX0; x < PoleX; x++)
		{
			P.Set(x, FloorY, '~');
			P.Set(x, FloorY + 1, '~');
			P.Set(x, FloorY + 2, '.');
		}
	}
	else
	{
		// a tall pole, the channel up beside it, the tee is pulled out onto the outer wall
		const int ChannelTop = std::max(1, PoleTop - Rand(3, std::max(3, Top - 2)));
		P.VWall(PoleX, ChannelTop, BandBottom);
		P.VWall(PoleX + 3, ChannelTop, BandBottom);
		for(int x = PoleX; x <= PoolX1; x++)
			vSurface[x] = BandBottom + 1;
		for(int x = W - WALL; x < W; x++)
			P.SetCp(x, Top - 1, CpEnd);
	}

	// platforms in the air above the ceiling, the dragger stands and hooks from them (7 wide bars like in dragpart.map)
	for(int p = 0; p < S.m_Platforms && Top - 6 >= 2; p++)
	{
		const int Px = Rand(WALL + SHAFT_W + 3, CeilX1 - START_W);
		const int Py = Rand(2, Top - 6);
		bool Clear = true;
		for(int y = Py - 2; y <= Py + 5 && Clear; y++)
			for(int x = Px - 2; x <= Px + START_W + 1 && Clear; x++)
				Clear = P.Inside(x, y) && P.At(x, y).m_Game == '.' && P.At(x, y).m_TeleType == 0;
		if(Clear)
			P.HBar(Px, Px + START_W - 1, Py);
	}

	// the pool: freeze below the ceiling down to the evil tele row, which stops at the hole
	for(int x = WALL; x <= PoolX1; x++)
		for(int y = vSurface[x]; y <= PoolBottom; y++)
		{
			const char Game = P.At(x, y).m_Game;
			if(Game == 'X' || Game == '#' || Game == 'c')
				continue;
			P.Set(x, y, '~');
			if(y == PoolBottom && (Last || x < HoleX0))
				P.SetTele(x, y, TILE_TELEINEVIL, Number);
		}

	// stoppers: walls hanging from a bar into the pool, the tee is dragged below them
	for(int s = 0; s < S.m_Stoppers && !vBars.empty(); s++)
	{
		const SPiece &Bar = vBars[Rand(0, (int)vBars.size() - 1)];
		if(Bar.m_X1 - Bar.m_X0 < 6 || Bar.m_X1 >= HoleX0 - 2)
			continue;
		const int Sx = Rand(Bar.m_X0 + 2, Bar.m_X1 - 4);
		const int Sy0 = Bar.m_Bot + 1;
		const int Sy1 = std::min(PoolBottom - 4, Sy0 + Rand(2, std::max(2, PoolBottom - Sy0 - 4)));
		if(Sy1 >= Sy0)
			P.VWall(Sx, Sy0, Sy1);
	}

	// a short tele like tele 6 in dragpart.map: an evil tele on a corner the dragger must not fall into, back to where
	// the dragger starts
	if(Short > 0 && !vCorners.empty())
	{
		std::vector<std::array<int, 2>> vLate;
		for(const auto &Corner : vCorners)
			if(Corner[0] > W / 2 && Corner[0] < HoleX0 && P.Inside(Corner[0], Corner[1]) && P.At(Corner[0], Corner[1]).m_TeleType == 0)
				vLate.push_back(Corner);
		if(!vLate.empty())
		{
			const std::array<int, 2> &Corner = vLate[Rand(0, (int)vLate.size() - 1)];
			for(int y = Corner[1] - 1; y <= Corner[1]; y++)
				if(P.Inside(Corner[0], y) && P.At(Corner[0], y).m_Game == '.')
					P.SetTele(Corner[0], y, TILE_TELEINEVIL, Short);
			P.SetTele(ShortOut[0], ShortOut[1], TILE_TELEOUT, Short);
		}
	}
	return P;
}



struct SLastDrag
{
	const void *m_pMap = nullptr;
	std::vector<std::array<int, 4>> m_vRects;
};
SLastDrag s_LastDrag;
}

void CEditor::GenerateDragParts()
{
	std::shared_ptr<CLayerGame> pGame = Map()->m_pGameLayer;
	if(!pGame || !Map()->m_pGameGroup)
	{
		str_copy(s_aDragStatus, "The map has no game layer.");
		return;
	}
	const SDragSettings &S = s_DragSettings;
	const int GW = pGame->m_Width, GH = pGame->m_Height;
	std::mt19937 Rng(S.m_Seed);
	const auto &&Rand = [&](int Lo, int Hi) { return std::uniform_int_distribution<int>(Lo, std::max(Lo, Hi))(Rng); };

	const std::vector<CDoodadTool::SArea> &vAreas = m_DoodadTool.m_vAreas;
	const std::vector<CDoodadTool::SPath> &vPaths = m_DoodadTool.m_vPaths;
	const bool PathMode = !vPaths.empty() && !vPaths[0].m_Second && vPaths[0].m_vPoints.size() >= 2;
	if(!PathMode && vAreas.empty())
	{
		str_copy(s_aDragStatus, "Select an area or draw a way first.");
		return;
	}
	// the selected areas as one mask: pieces that touch are one area, small holes (a click while selecting deselects a
	// tile) are filled
	std::vector<bool> vMask((size_t)GW * GH, false);
	for(const CDoodadTool::SArea &Area : vAreas)
		for(int y = std::max(std::min(Area.m_Y0, Area.m_Y1), 0); y <= std::min(std::max(Area.m_Y0, Area.m_Y1), GH - 1); y++)
			for(int x = std::max(std::min(Area.m_X0, Area.m_X1), 0); x <= std::min(std::max(Area.m_X0, Area.m_X1), GW - 1); x++)
				vMask[(size_t)y * GW + x] = true;
	if(!vAreas.empty())
	{
		constexpr int HOLE = 3;
		std::vector<bool> vFilled = vMask;
		const auto &&Sel = [&](int x, int y) { return x >= 0 && y >= 0 && x < GW && y < GH && vMask[(size_t)y * GW + x]; };
		for(int y = 0; y < GH; y++)
			for(int x = 0; x < GW; x++)
			{
				if(vMask[(size_t)y * GW + x])
					continue;
				bool L = false, R = false, U = false, D = false;
				for(int k = 1; k <= HOLE; k++)
				{
					L = L || Sel(x - k, y);
					R = R || Sel(x + k, y);
					U = U || Sel(x, y - k);
					D = D || Sel(x, y + k);
				}
				if((L && R) || (U && D))
					vFilled[(size_t)y * GW + x] = true;
			}
		vMask = vFilled;
	}
	const auto &&InArea = [&](int x, int y) {
		if(x < 0 || y < 0 || x >= GW || y >= GH)
			return false;
		return vAreas.empty() || vMask[(size_t)y * GW + x];
	};
	// the bounding boxes of the pieces of the mask that touch
	std::vector<CDoodadTool::SArea> vRegions;
	if(!vAreas.empty())
	{
		std::vector<bool> vSeen((size_t)GW * GH, false);
		std::vector<int> vStack;
		for(int i = 0; i < GW * GH; i++)
		{
			if(!vMask[i] || vSeen[i])
				continue;
			CDoodadTool::SArea Box{i % GW, i / GW, i % GW, i / GW};
			vSeen[i] = true;
			vStack.push_back(i);
			while(!vStack.empty())
			{
				const int c = vStack.back();
				vStack.pop_back();
				const int cx = c % GW, cy = c / GW;
				Box.m_X0 = std::min(Box.m_X0, cx);
				Box.m_X1 = std::max(Box.m_X1, cx);
				Box.m_Y0 = std::min(Box.m_Y0, cy);
				Box.m_Y1 = std::max(Box.m_Y1, cy);
				const int aN[4] = {cx > 0 ? c - 1 : -1, cx < GW - 1 ? c + 1 : -1, cy > 0 ? c - GW : -1, cy < GH - 1 ? c + GW : -1};
				for(const int n : aN)
					if(n >= 0 && vMask[n] && !vSeen[n])
					{
						vSeen[n] = true;
						vStack.push_back(n);
					}
			}
			vRegions.push_back(Box);
		}
	}

	const int MaxParts = S.m_Parts > 0 ? S.m_Parts : 100;
	const int Height = PartHeight(S);
	const int GameGroupIndex = std::find(Map()->m_vpGroups.begin(), Map()->m_vpGroups.end(), Map()->m_pGameGroup) - Map()->m_vpGroups.begin();
	// cells the last generation made (and Replace would clear): their tele numbers / checkpoints are free again
	const auto &&InLast = [&](int x, int y) {
		if(!S.m_Replace || s_LastDrag.m_pMap != Map() || !InArea(x, y))
			return false;
		for(const auto &Rect : s_LastDrag.m_vRects)
			if(x >= Rect[0] && x <= Rect[2] && y >= Rect[1] && y <= Rect[3])
				return true;
		return false;
	};

	// the chains: parts one below the other, each shaft falls onto the next start
	struct SSlot
	{
		int m_X, m_Y, m_W;
		bool m_Mirror, m_First, m_Last;
	};
	std::vector<SSlot> vSlots;
	if(PathMode)
	{
		const std::vector<ivec2> &vPts = vPaths[0].m_vPoints;
		// the direction of the way at a height and how far it goes that way
		const auto &&WayAt = [&](int Y, int &Dir, int &Length, int &FromX) {
			size_t Best = 0;
			for(size_t k = 0; k < vPts.size(); k++)
				if(std::abs(vPts[k].y - Y) < std::abs(vPts[Best].y - Y))
					Best = k;
			size_t End = Best;
			while(End + 1 < vPts.size() && std::abs(vPts[End + 1].y - vPts[Best].y) <= 6)
				End++;
			Dir = vPts[End].x >= vPts[Best].x ? 1 : -1;
			Length = std::abs(vPts[End].x - vPts[Best].x) + 2 * WALL + START_W;
			FromX = vPts[Best].x;
		};
		int Dir, Length, FromX;
		WayAt(vPts[0].y, Dir, Length, FromX);
		int Y = vPts[0].y - PartTop(S), ShaftX = 0;
		const int LastY = std::max_element(vPts.begin(), vPts.end(), [](const ivec2 &a, const ivec2 &b) { return a.y < b.y; })->y;
		for(int p = 0; p < MaxParts; p++)
		{
			const bool First = p == 0;
			if(!First)
				WayAt(Y + PartTop(S), Dir, Length, FromX);
			const int W = std::clamp(S.m_Length > 0 ? S.m_Length : Length, MIN_PART_W, 400);
			int X0;
			if(First)
				X0 = Dir > 0 ? FromX - WALL : FromX - W + 1 + WALL;
			else
				X0 = Dir > 0 ? ShaftX - WALL : ShaftX + SHAFT_W + WALL - W; // the start right under the shaft
			vSlots.push_back({X0, Y, W, Dir < 0, First, false});
			ShaftX = Dir > 0 ? X0 + W - WALL - SHAFT_W : X0 + WALL;
			Y += Height;
			if(Y > LastY || Y + Height > GH)
				break;
		}
		if(!vSlots.empty())
			vSlots.back().m_Last = true;
	}
	else
	{
		for(const CDoodadTool::SArea &Area : vRegions)
		{
			if((int)vSlots.size() >= MaxParts)
				break;
			const int X0 = Area.m_X0, X1 = Area.m_X1, Y0 = Area.m_Y0, Y1 = Area.m_Y1;
			const int W = S.m_Length > 0 ? std::min(S.m_Length, X1 - X0 + 1) : X1 - X0 + 1;
			if(W < MIN_PART_W)
				continue;
			int Y = Y0;
			bool Mirror = false;
			const size_t ChainStart = vSlots.size();
			while((int)vSlots.size() < MaxParts && Y + Height - 1 <= Y1)
			{
				vSlots.push_back({X0, Y, W, Mirror, vSlots.size() == ChainStart, false});
				Y += Height;
				Mirror = !Mirror;
			}
			if(vSlots.size() > ChainStart)
				vSlots.back().m_Last = true;
		}
	}
	if(vSlots.empty())
	{
		str_format(s_aDragStatus, sizeof(s_aDragStatus), "No room: an area must be at least %d wide and %d high.", MIN_PART_W, Height);
		return;
	}

	// the tele numbers in order: 1, 2, 3 ..., the ones used elsewhere in the map are skipped
	std::vector<bool> vUsed(256, false);
	if(Map()->m_pTeleLayer)
		for(int y = 0; y < Map()->m_pTeleLayer->m_Height; y++)
			for(int x = 0; x < Map()->m_pTeleLayer->m_Width; x++)
			{
				const auto &Tile = Map()->m_pTeleLayer->m_pTeleTile[y * Map()->m_pTeleLayer->m_Width + x];
				if(Tile.m_Type != 0 && Tile.m_Number > 0 && !InLast(x, y))
					vUsed[Tile.m_Number] = true;
			}
	int NextNumber = 1, FirstNumber = 0, LastNumber = 0;
	const auto &&TakeNumber = [&]() {
		while(NextNumber <= 255 && vUsed[NextNumber])
			NextNumber++;
		if(NextNumber > 255)
			return 0;
		vUsed[NextNumber] = true;
		if(FirstNumber == 0)
			FirstNumber = NextNumber;
		LastNumber = NextNumber;
		return NextNumber++;
	};
	// the time checkpoints go on from the highest one in the map
	int CpBase = TILE_TIME_CHECKPOINT_FIRST;
	for(int y = 0; y < GH; y++)
		for(int x = 0; x < GW; x++)
		{
			const int Index = pGame->m_pTiles[y * GW + x].m_Index;
			if(Index >= TILE_TIME_CHECKPOINT_FIRST && Index <= TILE_TIME_CHECKPOINT_LAST && !InLast(x, y))
				CpBase = std::max(CpBase, Index + 1);
		}
	const auto &&Cp = [&](int Index) { return S.m_TimeCps && CpBase + Index <= TILE_TIME_CHECKPOINT_LAST ? CpBase + Index : 0; };

	// tele numbers in the order of the parts
	std::vector<int> vNumbers(vSlots.size(), 0), vShort(vSlots.size(), 0);
	for(size_t p = 0; p < vSlots.size(); p++)
	{
		vNumbers[p] = TakeNumber();
		if(vNumbers[p] > 0 && Rand(0, 99) < S.m_ShortTele)
			vShort[p] = TakeNumber();
	}

	// build every part before writing anything
	std::vector<SDragPart> vParts;
	int CpCount = 0;
	for(size_t p = 0; p < vSlots.size(); p++)
	{
		const SSlot &Slot = vSlots[p];
		const int CpStart = Cp(2 * (int)p), CpLand = Slot.m_First ? 0 : Cp(2 * (int)p - 1), CpEnd = Slot.m_Last ? Cp(2 * (int)p + 1) : 0;
		if(CpStart > 0)
			CpCount = 2 * (int)p + 2;
		vParts.push_back(BuildPart(S, Rng, Slot.m_W, Slot.m_First, Slot.m_Last, vNumbers[p], vShort[p], CpStart, CpLand, CpEnd));
	}

	// the tele layer, made when the map has none
	if(!Map()->m_pTeleLayer)
	{
		std::shared_ptr<CLayerTele> pNewTele = std::make_shared<CLayerTele>(Map(), GW, GH);
		Map()->MakeTeleLayer(pNewTele);
		Map()->m_pGameGroup->AddLayer(pNewTele);
		Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorActionAddLayer>(Map(), GameGroupIndex, (int)Map()->m_pGameGroup->m_vpLayers.size() - 1));
	}
	std::shared_ptr<CLayerTele> pTele = Map()->m_pTeleLayer;
	std::shared_ptr<CLayerFront> pFront = Map()->m_pFrontLayer;

	const auto &&SetTele = [&](int x, int y, int Type, int Number) {
		if(x < 0 || y < 0 || x >= pTele->m_Width || y >= pTele->m_Height)
			return;
		const int i = y * pTele->m_Width + x;
		if(pTele->m_pTeleTile[i].m_Type != Type || pTele->m_pTeleTile[i].m_Number != Number)
			pTele->SetTeleTile(x, y, Type, Number);
	};
	const auto &&ClearCell = [&](int x, int y) {
		pGame->SetTile(x, y, CTile{TILE_AIR});
		if(pFront && x < pFront->m_Width && y < pFront->m_Height && pFront->GetTile(x, y).m_Index != TILE_AIR)
			pFront->CLayerTiles::SetTile(x, y, CTile{TILE_AIR}); // NOLINT(bugprone-parent-virtual-call)
		SetTele(x, y, 0, 0);
	};

	// what the last generation made goes first, so its tele numbers and time checkpoints are free again
	if(S.m_Replace && s_LastDrag.m_pMap == Map())
	{
		for(const auto &Rect : s_LastDrag.m_vRects)
			for(int y = std::max(Rect[1], 0); y <= std::min(Rect[3], GH - 1); y++)
				for(int x = std::max(Rect[0], 0); x <= std::min(Rect[2], GW - 1); x++)
					if(InArea(x, y))
						ClearCell(x, y);
	}
	s_LastDrag.m_pMap = Map();
	s_LastDrag.m_vRects.clear();


	int Made = 0;
	for(size_t p = 0; p < vSlots.size(); p++)
	{
		const SSlot &Slot = vSlots[p];
		const SDragPart &Part = vParts[p];
		for(int y = 0; y < Part.m_H; y++)
			for(int x = 0; x < Part.m_W; x++)
			{
				const SDragCell &Cell = Part.m_vCells[(size_t)y * Part.m_W + x];
				if(!Cell.m_Used)
					continue;
				const int Mx = Slot.m_X + (Slot.m_Mirror ? Part.m_W - 1 - x : x), My = Slot.m_Y + y;
				if(Mx < 0 || My < 0 || Mx >= GW || My >= GH || !InArea(Mx, My))
					continue; // bounds-checked, never out of the selected areas
				ClearCell(Mx, My);
				int Game = TILE_AIR;
				switch(Cell.m_Game)
				{
				case '#': Game = TILE_SOLID; break;
				case 'X': Game = TILE_NOHOOK; break;
				case '~': Game = TILE_FREEZE; break;
				case 'u': Game = TILE_UNFREEZE; break;
				case 'c': Game = Cell.m_Cp; break;
				default: break;
				}
				if(Game != TILE_AIR)
					pGame->SetTile(Mx, My, CTile{(unsigned char)Game});
				if(Cell.m_TeleType != 0)
					SetTele(Mx, My, Cell.m_TeleType, Cell.m_TeleNumber);
			}
		s_LastDrag.m_vRects.push_back({Slot.m_X, Slot.m_Y, Slot.m_X + Part.m_W - 1, Slot.m_Y + Part.m_H - 1});
		Made++;
	}

	Map()->m_EditorHistory.RecordAction(std::make_shared<CEditorBrushDrawAction>(Map(), GameGroupIndex), "Drag parts");
	Map()->OnModify();
	char aCps[64] = "";
	if(CpCount > 0)
		str_format(aCps, sizeof(aCps), ", time checkpoints %d to %d", CpBase - TILE_TIME_CHECKPOINT_FIRST + 1, CpBase - TILE_TIME_CHECKPOINT_FIRST + CpCount);
	if(FirstNumber > 0)
		str_format(s_aDragStatus, sizeof(s_aDragStatus), "%d drag parts made, teles %d to %d%s.", Made, FirstNumber, LastNumber, aCps);
	else
		str_format(s_aDragStatus, sizeof(s_aDragStatus), "%d drag parts made%s.", Made, aCps);
}

void CEditor::RunDragParts(const char *pArgs)
{
	int X0, Y0, X1, Y1, Seed = 1;
	if(sscanf(pArgs, "%d %d %d %d %d", &X0, &Y0, &X1, &Y1, &Seed) < 4)
	{
		dbg_msg("drag_parts", "usage: ed_drag_parts_run \"x0 y0 x1 y1 [seed]\"");
		return;
	}
	m_DoodadTool.m_vAreas = {CDoodadTool::SArea{X0, Y0, X1, Y1}};
	m_DoodadTool.m_vPaths.clear();
	s_DragSettings.m_Seed = (unsigned)Seed;
	GenerateDragParts();
	dbg_msg("drag_parts", "%s", s_aDragStatus);
}

CUi::EPopupMenuFunctionResult CEditor::PopupDragParts(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	SDragSettings &Settings = s_DragSettings;
	CUIRect Row, Button;

	View.HSplitTop(12.0f, &Row, &View);
	pEditor->Ui()->DoLabel(&Row, "Drag parts BETA 0.1", 12.0f, TEXTALIGN_MC);
	View.HSplitTop(4.0f, nullptr, &View);

	// the bottom: random and generate, area and way
	{
		static int s_RandomButton, s_GenerateButton;
		View.HSplitBottom(16.0f, &View, &Row);
		Row.VSplitMid(&Button, &Row, 2.0f);
		if(pEditor->DoButton_Ex(&s_RandomButton, "Random", 0, &Button, BUTTONFLAG_LEFT, "Generate new parts with random options (you see them above). It replaces the parts made before.", IGraphics::CORNER_ALL))
		{
			Settings.m_Seed = std::random_device{}();
			std::mt19937 Rng(Settings.m_Seed);
			const auto &&Rand = [&](int Lo, int Hi) { return std::uniform_int_distribution<int>(Lo, Hi)(Rng); };
			Settings.m_PoolDepth = Rand(6, 12);
			Settings.m_Air = Rand(8, 14);
			Settings.m_Levels = Rand(1, 3);
			Settings.m_StepDown = Rand(40, 70);
			Settings.m_HookGap = Rand(8, 14);
			Settings.m_Windows = Rand(0, 3);
			Settings.m_Lines = Rand(0, 4);
			Settings.m_Stubs = Rand(0, 70);
			Settings.m_Boxes = Rand(0, 2);
			Settings.m_EdgeEvils = Rand(0, 2);
			Settings.m_Stoppers = Rand(0, 3);
			Settings.m_Platforms = Rand(0, 2);
			Settings.m_HookWalls = Rand(0, 60);
			Settings.m_ExitWidth = Rand(0, 3);
			Settings.m_ShortTele = Rand(0, 60);
			pEditor->GenerateDragParts();
		}
		if(pEditor->DoButton_Ex(&s_GenerateButton, "Generate", 0, &Row, BUTTONFLAG_LEFT, "Make the drag parts in the selected areas (never out of them), one below the other, or along the drawn way. Ctrl+Z undoes it.", IGraphics::CORNER_ALL))
			pEditor->GenerateDragParts();
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	{
		static int s_AreaButton, s_DeselectButton, s_DrawButton, s_ClearPathButton;
		View.HSplitBottom(14.0f, &View, &Row);
		const float ButtonWidth = (Row.w - 6.0f) / 4.0f;
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_AreaButton, "Select area", !pEditor->m_DoodadTool.m_vAreas.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and select areas on the map: parts are made in all of them and never out of them. Drag to select, hold shift and drag to deselect that part, right click makes the parts in all selected areas.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_SelectingArea = true;
			pEditor->m_DoodadTool.m_DrawingPath = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DeselectButton, "Deselect", 0, &Button, BUTTONFLAG_LEFT, "Deselect all areas.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_vAreas.clear();
			pEditor->m_DoodadTool.Save();
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		Row.VSplitLeft(ButtonWidth, &Button, &Row);
		if(pEditor->DoButton_Ex(&s_DrawButton, "Path way", !pEditor->m_DoodadTool.m_vPaths.empty(), &Button, BUTTONFLAG_LEFT, "Close this window and draw the way from the start downward: every part goes left or right as the way does at its height. With selected areas nothing is made out of them. Right click a way to remove it, right click elsewhere to finish.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_DrawingPath = true;
			pEditor->m_DoodadTool.m_SelectingArea = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		Row.VSplitLeft(2.0f, nullptr, &Row);
		if(pEditor->DoButton_Ex(&s_ClearPathButton, "Clear way", 0, &Row, BUTTONFLAG_LEFT, "Remove the drawn ways, the selected areas are filled again.", IGraphics::CORNER_ALL))
		{
			pEditor->m_DoodadTool.m_vPaths.clear();
			pEditor->m_DoodadTool.Save();
		}
		View.HSplitBottom(4.0f, &View, nullptr);
	}
	View.HSplitBottom(12.0f, &View, &Row);
	pEditor->Ui()->DoLabel(&Row, s_aDragStatus[0] != '\0' ? s_aDragStatus : "Select areas or draw a way, then generate.", 9.0f, TEXTALIGN_ML);
	View.HSplitBottom(4.0f, &View, nullptr);

	struct SOption
	{
		const char *m_pName;
		int *m_pInt;
		bool *m_pBool;
		int m_Min, m_Max;
	};
	const SOption aOptions[] = {
		{"Parts (0 = fill the areas)", &Settings.m_Parts, nullptr, 0, 100},
		{"Part length (0 = area width)", &Settings.m_Length, nullptr, 0, 400},
		{"Freeze pool depth", &Settings.m_PoolDepth, nullptr, 5, 40},
		{"Air above for the dragger", &Settings.m_Air, nullptr, 6, 40},
		{"Ceiling steps (levels)", &Settings.m_Levels, nullptr, 0, 4},
		{"Steps going down %", &Settings.m_StepDown, nullptr, 0, 100},
		{"Hook point at least every", &Settings.m_HookGap, nullptr, 6, 30},
		{"Freeze windows", &Settings.m_Windows, nullptr, 0, 10},
		{"Thin lines", &Settings.m_Lines, nullptr, 0, 10},
		{"Stub on a line %", &Settings.m_Stubs, nullptr, 0, 100},
		{"Raised freeze boxes", &Settings.m_Boxes, nullptr, 0, 10},
		{"Evil teles on corners", &Settings.m_EdgeEvils, nullptr, 0, 10},
		{"Stoppers in the pool", &Settings.m_Stoppers, nullptr, 0, 10},
		{"Platforms in the air", &Settings.m_Platforms, nullptr, 0, 10},
		{"Hook walls and floor %", &Settings.m_HookWalls, nullptr, 0, 100},
		{"Exit hole width (0 = random)", &Settings.m_ExitWidth, nullptr, 0, 3},
		{"Short tele for the dragger %", &Settings.m_ShortTele, nullptr, 0, 100},
		{"Time checkpoints", nullptr, &Settings.m_TimeCps, 0, 1},
		{"Unfreeze at the start", nullptr, &Settings.m_Unfreeze, 0, 1},
		{"Replace the last ones", nullptr, &Settings.m_Replace, 0, 1},
	};
	std::vector<CProperty> vProps;
	for(const SOption &Option : aOptions)
		vProps.push_back({Option.m_pName, Option.m_pInt ? *Option.m_pInt : (*Option.m_pBool ? 1 : 0), Option.m_pInt ? PROPTYPE_INT : PROPTYPE_BOOL, Option.m_Min, Option.m_Max});
	vProps.push_back({nullptr});
	static int s_aIds[std::size(aOptions)] = {};
	int NewVal = 0;
	const int Prop = pEditor->DoProperties(&View, vProps.data(), s_aIds, &NewVal);
	if(Prop >= 0 && Prop < (int)std::size(aOptions))
	{
		if(aOptions[Prop].m_pInt)
			*aOptions[Prop].m_pInt = NewVal;
		else
			*aOptions[Prop].m_pBool = NewVal != 0;
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CEditor::OpenDragParts(float X, float Y)
{
	static SPopupMenuId s_PopupDragPartsId;
	if(Ui()->IsPopupOpen(&s_PopupDragPartsId))
		return;
	Ui()->DoPopupMenu(&s_PopupDragPartsId, X, Y, 300.0f, 402.0f, this, PopupDragParts);
}
