// Auto terrain planning, without editor types so it can be tested alone: for every cell of an area, which cell of
// the map next to it it copies.
#ifndef GAME_EDITOR_TEXSTUDIO_TERRAIN_PLAN_H
#define GAME_EDITOR_TEXSTUDIO_TERRAIN_PLAN_H

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <vector>

namespace TerrainPlan
{
struct SCell
{
	int x, y;
};
using SColumn = std::vector<int>; // one column of all tile layers, to compare columns

struct SSettings
{
	int m_Variation = 30; // percent chance per column to jump to another matching place
	int m_PartLength = 6; // columns copied together before the next jump
	int m_Wander = 0; // bends: rows the way may bend up or down, smoothly
	int m_Connect = 0; // with both sides: the last columns in which the one way moves to the right way (0: all)
	int m_Roughness = 100; // percent of the side's own up and down moves of the ceiling and floor (0: straight)
	int m_Slope = 0; // percent of the side's overall rise or fall that goes on into the area (0: it stays level)
};

inline float ColumnDiff(const SColumn &A, const SColumn &B)
{
	if(A.empty())
		return 0.0f;
	int Diff = 0;
	for(size_t i = 0; i < A.size(); i++)
		Diff += A[i] != B[i];
	return (float)Diff / A.size();
}

// Stitches Count new columns out of the looked at columns vStream (vStream.back() is the one touching the area).
// Each new column is the one after the previous; at the end of the looked at columns, and with Variation % chance
// anywhere, it jumps to a column whose own two previous columns look like the last two, so the seam can't be seen.
// A random jump is only made where such a column exists. Returns indexes into vStream.
inline std::vector<int> StitchColumns(const std::vector<SColumn> &vStream, int Count, int Variation, int PartLength, std::mt19937 &Rng)
{
	const int W = vStream.size();
	std::vector<int> vOut(Count, W - 1);
	std::uniform_int_distribution<int> Percent(0, 99);
	const float Tolerance = 0.01f + 0.08f * Variation / 100.0f;
	const float MaxSeam = 0.03f + 0.1f * Variation / 100.0f; // worse seams are not made on purpose
	int p = W - 1, Prev = W - 2, Cooldown = 0;
	for(int k = 0; k < Count; k++)
	{
		const bool CanContinue = p + 1 < W;
		const bool RandomJump = W >= 3 && Cooldown == 0 && Percent(Rng) < Variation;
		const auto Continue = [&]() {
			Prev = p;
			p++;
			Cooldown = std::max(0, Cooldown - 1);
			vOut[k] = p;
		};
		if(CanContinue && !RandomJump)
		{
			Continue();
			continue;
		}
		// where to go on: columns whose two previous columns are most like our last two. Never the column just used or
		// the few before it, else the same column repeats over and over
		int MinBack = std::min(W - 1, std::max(4, 2 * PartLength));
		float Best = 3.0f;
		std::vector<float> vDiff(W, 3.0f);
		for(int Pass = 0; Pass < 2; Pass++)
		{
			Best = 3.0f;
			std::fill(vDiff.begin(), vDiff.end(), 3.0f);
			for(int j = 1; j < W; j++)
			{
				if(j == p + 1 || (j <= p && j > p - MinBack))
					continue;
				float D = ColumnDiff(vStream[j - 1], vStream[p]);
				if(j >= 2 && Prev >= 0)
					D = (2.0f * D + ColumnDiff(vStream[j - 2], vStream[Prev])) / 3.0f;
				vDiff[j] = D;
				Best = std::min(Best, D);
			}
			// at the end of the looked at columns nothing far back fits (a short block in open air): the near columns
			// that fit are used again, so the terrain goes on instead of turning into the far, unlike columns
			if(CanContinue || Best <= MaxSeam || MinBack == 0)
				break;
			MinBack = 0;
		}
		if(CanContinue && Best > MaxSeam)
		{
			Continue();
			continue;
		}
		std::vector<int> vCandidates;
		for(int j = 1; j < W; j++)
			if(vDiff[j] < 3.0f && vDiff[j] <= Best + (RandomJump ? Tolerance : 0.001f))
				vCandidates.push_back(j);
		Prev = p;
		if(vCandidates.empty())
			p = CanContinue ? p + 1 : W - 1;
		else if(RandomJump)
			p = vCandidates[std::uniform_int_distribution<int>(0, (int)vCandidates.size() - 1)(Rng)];
		else
			p = vCandidates.front(); // the farthest: all the looked at columns are used again, not a short loop
		Cooldown = std::max(1, PartLength);
		vOut[k] = p;
	}
	return vOut;
}

// up and down moves of the copied columns: a walk that starts at 0 on the side the columns come from. It steps only
// every PartLength columns, so the parts stay whole.
inline std::vector<int> WanderOffsets(int Count, int Wander, int PartLength, std::mt19937 &Rng)
{
	std::vector<int> vOff(Count, 0);
	std::uniform_int_distribution<int> Percent(0, 99);
	PartLength = std::max(1, PartLength);
	int Off = 0;
	for(int k = 0; k < Count && Wander > 0; k++)
	{
		if(k > 0 && k % PartLength == 0 && Percent(Rng) < 40)
		{
			int Step = Percent(Rng) < 50 ? -1 : 1;
			if(std::abs(Off + Step) > Wander)
				Step = -Step;
			Off += Step;
		}
		vOff[k] = Off;
	}
	return vOff;
}

struct SPlan
{
	int m_X0 = 0, m_Y0 = 0;
	std::vector<int> m_vSrc; // the copied column of each area column
	std::vector<int> m_vOff; // its move down in rows
	std::vector<std::vector<SCell>> m_vBand; // cells copied one by one (the way mode), else empty
	bool IsBand(int i) const { return !m_vBand[i].empty(); }
	SCell Src(int i, int y) const { return IsBand(i) ? m_vBand[i][y - m_Y0] : SCell{m_vSrc[i], y - m_vOff[i]}; }
};

constexpr int EMPTY_X = -1000000; // a source cell far outside every layer: an empty tile

// The way (open run) of map column X moved down by Off: an open run of at least 3 rows. Runs with walls above and
// below (not the open air around the map) win, then runs with something in them (freeze, design tiles) rather than a
// bare gap between two ways, then the run most inside rows Y0..Y1 (or most touching RefTop..RefBottom when given).
inline bool FindWay(int X, int Off, int Y0, int Y1, const std::function<int(int, int)> &Key, const std::function<bool(int, int)> &Solid, int &Top, int &Bottom, int RefTop = 0, int RefBottom = -1)
{
	const int Margin = 24;
	const bool HasRef = RefBottom >= RefTop;
	int BestRank = -1, BestInside = -1;
	int Start = 0;
	bool InRun = false, Marked = false;
	for(int y = Y0 - Margin; y <= Y1 + Margin + 1; y++)
	{
		const bool Open = y <= Y1 + Margin && !Solid(X, y - Off);
		if(Open && !InRun)
		{
			Start = y;
			InRun = true;
			Marked = false;
		}
		if(Open)
			Marked |= Key(X, y - Off) != 0;
		if(Open || !InRun)
			continue;
		const int RunTop = Start, RunBottom = y - 1;
		InRun = false;
		if(RunBottom - RunTop + 1 < 3)
			continue; // a gap of 1 or 2 rows is not a way to fly through
		const int Inside = HasRef ? std::min(RunBottom, RefBottom) - std::max(RunTop, RefTop) + 1 :
					    std::min(RunBottom, Y1) - std::max(RunTop, Y0) + 1;
		if(Inside <= 0)
			continue;
		const bool Enclosed = RunTop > Y0 - Margin && RunBottom < Y1 + Margin;
		const int Rank = (Enclosed ? 2 : 0) + (Marked ? 1 : 0);
		if(Rank > BestRank || (Rank == BestRank && Inside > BestInside))
		{
			BestRank = Rank;
			BestInside = Inside;
			Top = RunTop;
			Bottom = RunBottom;
		}
	}
	return BestRank >= 0;
}

// one column of a side's way: its open rows and the outer ends of the walls above and below them
struct SProfile
{
	int m_X, m_Top, m_Bottom, m_WallTop, m_WallBottom;
	int m_LineTop = 0, m_LineBottom = 0; // rows of something (freeze) right on the ceiling and on the floor
};

// The way of the side columns vNearToFar, followed column by column as long as it goes on (each column's way touches
// the one before and doesn't jump), so only the same way is learned from, not another way above or below it.
// Returned far to near, like the stitched streams.
inline std::vector<SProfile> TrackWay(const std::vector<int> &vNearToFar, int Y0, int Y1, const std::function<int(int, int)> &Key, const std::function<bool(int, int)> &Solid)
{
	std::vector<SProfile> vWay;
	const int MaxWall = 24;
	for(const int x : vNearToFar)
	{
		int T = 0, B = -1;
		const bool Found = vWay.empty() ? FindWay(x, 0, Y0, Y1, Key, Solid, T, B) : FindWay(x, 0, Y0, Y1, Key, Solid, T, B, vWay.back().m_Top, vWay.back().m_Bottom);
		if(!Found || !(T > Y0 - 24 && B < Y1 + 24))
			break;
		// a ceiling or floor that jumps away from the one before is a thing inside the way (a ring, a platform): the
		// way goes on past it (at most 3 rows of it) when its edge there lines up better
		if(!vWay.empty())
		{
			const auto PastThing = [&](int Edge, int Dir, int Want) {
				int y = Edge + Dir, n = 0;
				while(n < 4 && Solid(x, y))
				{
					y += Dir;
					n++;
				}
				if(n == 0 || n >= 4)
					return Edge;
				while(!Solid(x, y) && std::abs(y - Want) <= 24)
					y += Dir;
				const int NewEdge = y - Dir;
				return std::abs(NewEdge - Want) < std::abs(Edge - Want) ? NewEdge : Edge;
			};
			if(std::abs(B - vWay.back().m_Bottom) > 3)
				B = PastThing(B, 1, vWay.back().m_Bottom);
			if(std::abs(T - vWay.back().m_Top) > 3)
				T = PastThing(T, -1, vWay.back().m_Top);
		}
		if(!vWay.empty() && std::abs((T + B) - (vWay.back().m_Top + vWay.back().m_Bottom)) > 16)
			break;
		SProfile P{x, T, B, T, B};
		while(P.m_WallTop - 1 >= T - MaxWall && Solid(x, P.m_WallTop - 1))
			P.m_WallTop--;
		while(P.m_WallBottom + 1 <= B + MaxWall && Solid(x, P.m_WallBottom + 1))
			P.m_WallBottom++;
		const int Half = (B - T + 1) / 2;
		while(P.m_LineTop < Half && Key(x, T + P.m_LineTop) != 0)
			P.m_LineTop++;
		while(P.m_LineBottom < Half && Key(x, B - P.m_LineBottom) != 0)
			P.m_LineBottom++;
		vWay.push_back(P);
	}
	std::reverse(vWay.begin(), vWay.end());
	return vWay;
}

// The way mode: a new ceiling and floor are made from the side's own way (its up and down moves, stitched in a new
// order where the walls look alike) and every cell is copied from its wall's side of a side column: the cells above the
// middle of the way from the ceiling, the ones below from the floor. Freeze and design stay on their walls, walls keep
// their thickness and nothing appears in the air. Returns false when a side has no way to learn from.
inline bool PlanWay(SPlan &Plan, int X0, int X1, int Y0, int Y1, const std::vector<int> &vLeftCols, const std::vector<int> &vRightCols, bool UseLeft, bool UseRight,
	const SSettings &Settings, std::mt19937 &Rng, const std::function<int(int, int)> &Key, const std::function<bool(int, int)> &Solid)
{
	const int W = X1 - X0 + 1;
	const int PartLength = std::max(1, Settings.m_PartLength);
	const std::vector<int> vLeftNear(vLeftCols.rbegin(), vLeftCols.rend()), vRightNear(vRightCols.rbegin(), vRightCols.rend());
	const std::vector<SProfile> vLeft = UseLeft ? TrackWay(vLeftNear, Y0, Y1, Key, Solid) : std::vector<SProfile>{};
	const std::vector<SProfile> vRight = UseRight ? TrackWay(vRightNear, Y0, Y1, Key, Solid) : std::vector<SProfile>{};
	const int MinCols = 4;
	if(UseLeft && (int)vLeft.size() < MinCols)
		return false;
	if(UseRight && (int)vRight.size() < MinCols)
		return false;
	const bool FromLeft = UseLeft;
	const std::vector<SProfile> &vMain = FromLeft ? vLeft : vRight;

	// how wide the way is and how thick its walls are on the side(s)
	int MinW = 1000, ThickTop = 1000, ThickBottom = 1000;
	for(const auto *pSide : {&vLeft, &vRight})
		for(const SProfile &P : *pSide)
		{
			MinW = std::min(MinW, P.m_Bottom - P.m_Top + 1);
			ThickTop = std::min(ThickTop, std::min(P.m_Top - P.m_WallTop, 6));
			ThickBottom = std::min(ThickBottom, std::min(P.m_WallBottom - P.m_Bottom, 6));
		}
	int Lo = Y0 + ThickTop, Hi = Y1 - ThickBottom;
	if(Hi - Lo + 1 < MinW)
	{
		Lo = Y0;
		Hi = Y1;
	}

	// the stitched columns compare the walls: the rows around the ceiling and around the floor, and (weighted, a
	// row more or less counts a little) the width and the wall thicknesses, so a jump keeps the walls whole
	const int R = 6, Weight = 8;
	const auto Stream = [&](const std::vector<SProfile> &vWay) {
		std::vector<SColumn> vStream;
		for(const SProfile &P : vWay)
		{
			SColumn C;
			for(int d = -R; d <= R; d++)
				C.push_back(Key(P.m_X, P.m_Top + d));
			for(int d = -R; d <= R; d++)
				C.push_back(Key(P.m_X, P.m_Bottom + d));
			const int aSizes[3] = {P.m_Bottom - P.m_Top, P.m_Top - P.m_WallTop, P.m_WallBottom - P.m_Bottom};
			// sizes that differ by n rows differ in n of these entries
			for(const int Size : aSizes)
				for(int w = 0; w < Weight; w++)
					C.push_back((Size + w) / Weight);
			vStream.push_back(C);
		}
		return vStream;
	};

	// the walk: in the order it is made (from the side it comes from), the source column and the new ceiling and
	// floor. Both lines only move as the side's lines move from one column to the next, so they never jump (no holes
	// in the walls), and the way keeps the side's widths
	int MaxW = 0;
	for(const SProfile &P : vMain)
		MaxW = std::max(MaxW, P.m_Bottom - P.m_Top + 1);
	std::vector<int> vPick = StitchColumns(Stream(vMain), W, Settings.m_Variation, PartLength, Rng);
	std::vector<float> vC(W), vF(W);
	{
		float C = vMain.back().m_Top, F = vMain.back().m_Bottom;
		int Prev = (int)vMain.size() - 1;
		const float Rough = Settings.m_Roughness / 100.0f;
		// the side's overall rise or fall per column, taken out of every move (as much as Slope % says)
		const float Cols = std::max(1.0f, (float)vMain.size() - 1.0f), Level = 1.0f - Settings.m_Slope / 100.0f;
		const float TrendC = (vMain.back().m_Top - vMain.front().m_Top) / Cols * Level;
		const float TrendF = (vMain.back().m_Bottom - vMain.front().m_Bottom) / Cols * Level;
		for(int k = 0; k < W; k++)
		{
			const int s = vPick[k];
			float dC = 0.0f, dF = 0.0f;
			if(s == Prev + 1)
			{
				dC = (vMain[s].m_Top - vMain[Prev].m_Top - TrendC) * Rough;
				dF = (vMain[s].m_Bottom - vMain[Prev].m_Bottom - TrendF) * Rough;
			}
			// the way stays in the area: a move that would leave it goes the other way
			if(C + dC < Lo || C + dC > Hi - MinW + 1)
				dC = -dC;
			if(F + dF > Hi || F + dF < Lo + MinW - 1)
				dF = -dF;
			// and keeps a width the side has: a move that makes it too narrow or wide goes the other way
			const float NewW = (F + dF) - (C + dC) + 1;
			if(NewW < MinW || NewW > MaxW)
				dF = -dF;
			C = std::clamp(C + dC, (float)Lo, (float)(Hi - MinW + 1));
			F = std::clamp(F + dF, C + MinW - 1, std::min((float)Hi, C + MaxW - 1));
			vC[k] = C;
			vF[k] = F;
			Prev = s;
		}
	}
	// bends: smooth up and down waves of the whole way, 0 where it starts
	if(Settings.m_Wander > 0)
	{
		const int Step = std::max(8, 3 * PartLength);
		std::uniform_int_distribution<int> Bend(-Settings.m_Wander, Settings.m_Wander);
		std::vector<float> vPoints = {0.0f};
		while((int)(vPoints.size() - 1) * Step < W)
			vPoints.push_back((float)Bend(Rng));
		for(int k = 0; k < W; k++)
		{
			const int n = k / Step;
			const float t = (k % Step) / (float)Step, s = (1.0f - std::cos(t * 3.14159265f)) / 2.0f;
			const float Move = vPoints[n] + (vPoints[n + 1] - vPoints[n]) * s;
			const float Room = std::max(0.0f, std::min(Move > 0 ? Hi - vF[k] : vC[k] - Lo, std::abs(Move)));
			vC[k] += Move > 0 ? Room : -Room;
			vF[k] += Move > 0 ? Room : -Room;
		}
	}
	// area column of each walk step, and its source column
	std::vector<int> vCol(W);
	std::vector<const SProfile *> vpSrc(W);
	std::vector<int> vTop(W), vBottom(W);
	for(int k = 0; k < W; k++)
	{
		const int i = FromLeft ? k : W - 1 - k;
		vpSrc[i] = &vMain[vPick[k]];
		vTop[i] = (int)std::lround(vC[k]);
		vBottom[i] = (int)std::lround(vF[k]);
	}

	// both sides: the one way moves to the right way in the last Join length columns (never steeper than about 45
	// degrees), and the last columns are the right side's own columns, so it goes on into it without a seam
	if(UseLeft && UseRight)
	{
		const SProfile &Edge = vRight.back();
		const int EC = Edge.m_Top - vTop[W - 1], EF = Edge.m_Bottom - vBottom[W - 1];
		int J = Settings.m_Connect > 0 ? std::min(Settings.m_Connect, W) : W;
		J = std::min(W, std::max(J, std::max(std::abs(EC), std::abs(EF)) + 1));
		for(int i = W - J; i < W; i++)
		{
			const float t = (i - (W - J) + 1) / (float)J;
			vTop[i] += (int)std::lround(EC * t);
			vBottom[i] += (int)std::lround(EF * t);
			vBottom[i] = std::max(vBottom[i], vTop[i] + 2);
		}
		const int Tail = std::min(8, W / 4);
		if(Tail > 0)
		{
			const std::vector<int> vPickR = StitchColumns(Stream(vRight), Tail, Settings.m_Variation, PartLength, Rng);
			for(int k = 0; k < Tail; k++)
				vpSrc[W - 1 - k] = &vRight[vPickR[k]];
		}
	}

	// the cells
	const int Pad = 2; // rows past the wall's outer end still copied (design next to the wall)
	for(int i = 0; i < W; i++)
	{
		const SProfile &S = *vpSrc[i];
		const int C = vTop[i], F = vBottom[i], Mid = (C + F) / 2, SMid = (S.m_Top + S.m_Bottom) / 2;
		Plan.m_vSrc[i] = S.m_X;
		Plan.m_vOff[i] = C - S.m_Top;
		std::vector<SCell> &vCells = Plan.m_vBand[i];
		vCells.resize(Y1 - Y0 + 1);
		for(int y = Y0; y <= Y1; y++)
		{
			// the ceiling with what lies on it, the floor with what lies on it, and the middle of the way (things
			// inside it stay whole). What the source doesn't have there (a wider way) is air
			int Sy;
			bool Empty;
			const int d = y - C, e = F - y;
			if(d < S.m_LineTop && (y <= Mid || d < 0))
			{
				Sy = S.m_Top + d;
				Empty = Sy < S.m_WallTop - Pad;
			}
			else if(e < S.m_LineBottom)
			{
				Sy = S.m_Bottom - e;
				Empty = Sy > S.m_WallBottom + Pad;
			}
			else
			{
				Sy = SMid + (y - Mid);
				Empty = Sy < S.m_Top + S.m_LineTop || Sy > S.m_Bottom - S.m_LineBottom;
			}
			vCells[y - Y0] = Empty ? SCell{EMPTY_X, y} : SCell{S.m_X, Sy};
		}
	}
	return true;
}

// Floating blocks on both sides (no way to follow): a band of blocks from the left block to the right block. Its top goes
// from the left block's top to the right block's top and its bottom likewise, in steps every Part length columns; the
// rest of the area is air. Its cells are copied from the middle of the blocks, the top rows from their top, the bottom
// rows from their bottom. Returns false when a side has no block next to the area.
inline bool PlanBlockBridge(SPlan &Plan, int X0, int X1, int Y0, int Y1, const SSettings &Settings, const std::function<bool(int, int)> &Solid)
{
	const int Margin = 24;
	// the block in column X that is most inside the area rows, with air above and below it
	const auto Block = [&](int X, int Dir, int &Top, int &Bottom, int &Mid) {
		int Best = 0;
		for(int y = Y0 - Margin; y <= Y1 + Margin; y++)
		{
			if(!Solid(X, y) || Solid(X, y - 1))
				continue;
			int e = y;
			while(e + 1 <= Y1 + Margin && Solid(X, e + 1))
				e++;
			const int Inside = std::min(e, Y1) - std::max(y, Y0) + 1;
			if(y > Y0 - Margin && e < Y1 + Margin && Inside > Best)
			{
				Best = Inside;
				Top = y;
				Bottom = e;
			}
			y = e;
		}
		if(Best <= 0)
			return false;
		// the middle column of the block, away from its edge
		const int Row = (Top + Bottom) / 2;
		int n = 0;
		while(n < 48 && Solid(X + Dir * (n + 1), Row))
			n++;
		Mid = X + Dir * (n / 2);
		return true;
	};
	int TopL, BottomL, MidL, TopR, BottomR, MidR;
	if(!Block(X0 - 1, -1, TopL, BottomL, MidL) || !Block(X1 + 1, 1, TopR, BottomR, MidR))
		return false;
	const int W = X1 - X0 + 1, Part = std::max(1, Settings.m_PartLength);
	for(int i = 0; i < W; i++)
	{
		// the first step is level with the left block, the last with the right block
		const int Groups = (W + Part - 1) / Part;
		const float t = Groups > 1 ? (i / Part) / (float)(Groups - 1) : 0.5f;
		const int Top = (int)std::lround(TopL + (TopR - TopL) * t), Bottom = std::max(Top, (int)std::lround(BottomL + (BottomR - BottomL) * t));
		const bool Left = i < W / 2;
		const int Sx = Left ? MidL : MidR, STop = Left ? TopL : TopR, SBottom = Left ? BottomL : BottomR;
		Plan.m_vSrc[i] = Sx;
		Plan.m_vOff[i] = Top - STop;
		std::vector<SCell> &vCells = Plan.m_vBand[i];
		vCells.resize(Y1 - Y0 + 1);
		for(int y = Y0; y <= Y1; y++)
		{
			if(y < Top || y > Bottom)
				vCells[y - Y0] = SCell{EMPTY_X, y};
			else if(y - Top <= (Bottom - Top) / 2)
				vCells[y - Y0] = SCell{Sx, std::min(SBottom, STop + (y - Top))};
			else
				vCells[y - Y0] = SCell{Sx, std::max(STop, SBottom - (Bottom - y))};
		}
	}
	return true;
}

// Key(x, y) gives what a map cell holds in all tile layers (to compare cells), Solid(x, y) whether it is a wall
inline SPlan PlanArea(int X0, int X1, int Y0, int Y1, const std::vector<int> &vLeftCols, const std::vector<int> &vRightCols, bool UseLeft, bool UseRight,
	const SSettings &Settings, std::mt19937 &Rng, const std::function<int(int, int)> &Key, const std::function<bool(int, int)> &Solid)
{
	const int W = X1 - X0 + 1, H = Y1 - Y0 + 1;
	const int PartLength = std::max(1, Settings.m_PartLength);
	SPlan Plan;
	Plan.m_X0 = X0;
	Plan.m_Y0 = Y0;
	Plan.m_vSrc.assign(W, 0);
	Plan.m_vOff.assign(W, 0);
	Plan.m_vBand.assign(W, {});
	// a way (corridor) on the side: made along the way. Else (open terrain) the columns themselves are stitched
	if(PlanWay(Plan, X0, X1, Y0, Y1, vLeftCols, vRightCols, UseLeft, UseRight, Settings, Rng, Key, Solid))
		return Plan;
	if(UseLeft && UseRight && PlanBlockBridge(Plan, X0, X1, Y0, Y1, Settings, Solid))
		return Plan;
	const auto Column = [&](int x) {
		SColumn C;
		C.reserve(H);
		for(int y = Y0; y <= Y1; y++)
			C.push_back(Key(x, y));
		return C;
	};
	const auto Stream = [&](const std::vector<int> &vCols) {
		std::vector<SColumn> vStream;
		for(const int x : vCols)
			vStream.push_back(Column(x));
		return vStream;
	};
	// one way: the left side goes on through the whole area (with both sides too, then it is joined to the right way)
	if(!UseLeft)
	{
		const std::vector<int> vPick = StitchColumns(Stream(vRightCols), W, Settings.m_Variation, PartLength, Rng);
		const std::vector<int> vOff = WanderOffsets(W, Settings.m_Wander, PartLength, Rng);
		for(int k = 0; k < W; k++)
		{
			Plan.m_vSrc[W - 1 - k] = vRightCols[vPick[k]];
			Plan.m_vOff[W - 1 - k] = vOff[k];
		}
		return Plan;
	}
	{
		const std::vector<int> vPick = StitchColumns(Stream(vLeftCols), W, Settings.m_Variation, PartLength, Rng);
		const std::vector<int> vOff = WanderOffsets(W, Settings.m_Wander, PartLength, Rng);
		for(int i = 0; i < W; i++)
		{
			Plan.m_vSrc[i] = vLeftCols[vPick[i]];
			Plan.m_vOff[i] = vOff[i];
		}
	}
	if(!UseRight || W < 3)
		return Plan;

	// both sides: the one way steps up or down to the height of the right way, then hands over to the right side's own
	// columns at the column where they fit best, so it goes on into the right side without a seam
	struct SEdge
	{
		int m_X, m_Off;
		SCell At(int y) const { return SCell{m_X, y - m_Off}; }
	};
	const auto Way = [&](const SEdge &Edge, int &Top, int &Bottom, int RefTop = 0, int RefBottom = -1) {
		return FindWay(Edge.m_X, Edge.m_Off, Y0, Y1, Key, Solid, Top, Bottom, RefTop, RefBottom);
	};
	int TopA = 0, BottomA = -1, TopB = 0, BottomB = -1;
	// only a way with walls above and below, that a tee can fly through in the area (3 rows of it inside), counts: the
	// open air around floating blocks or a gap above them is no way to move to
	const auto Enclosed = [&](int Top, int Bottom) { return Top > Y0 - 24 && Bottom < Y1 + 24 && std::min(Bottom, Y1) - std::max(Top, Y0) + 1 >= 3; };
	const bool WayA = Way(SEdge{X0 - 1, 0}, TopA, BottomA) && Enclosed(TopA, BottomA);
	const bool WayB = Way(SEdge{X1 + 1, 0}, TopB, BottomB) && Enclosed(TopB, BottomB);

	// the right side's own columns for the last columns of the area (a short tail)
	const int TailMax = std::clamp(W / 3, 1, 12);
	const std::vector<int> vPickR = StitchColumns(Stream(vRightCols), TailMax, Settings.m_Variation, PartLength, Rng);
	const auto RightSrc = [&](int i) { return vRightCols[vPickR[W - 1 - i]]; }; // for i >= W - TailMax
	// the middle of the way in the one way's column i
	const auto LeftCenter = [&](int i) {
		int T, B;
		const SEdge E{Plan.m_vSrc[i], Plan.m_vOff[i]};
		if(WayA && Way(E, T, B, TopA - Settings.m_Wander - 2, BottomA + Settings.m_Wander + 2))
			return (T + B) / 2;
		if(!WayA && Way(E, T, B))
			return (T + B) / 2;
		return WayA ? (TopA + BottomA) / 2 : (Y0 + Y1) / 2;
	};
	// how unlike column Xa moved down by OffA is to column Xb
	const auto ShiftDiff = [&](int Xa, int OffA, int Xb) {
		int D = 0;
		for(int y = Y0; y <= Y1; y++)
			D += Key(Xa, y - OffA) != Key(Xb, y);
		return (float)D / H;
	};
	// where the right side's columns take over (S) and how far the one way moves until then (Off): the right
	// column's own left neighbour must look like the one way's last column
	int S = W - 1, Off = 0;
	float BestScore = 1e9f;
	for(int s = W - TailMax; s < W; s++)
	{
		if(s < 1)
			continue;
		const int Neighbor = RightSrc(s) - 1;
		const float NeighborPenalty = Neighbor >= X0 && Neighbor <= X1 ? 1.0f : 0.0f; // that neighbour is being replaced
		// only a way moves to a way: open terrain (no way on the left) is not pulled to a way of the right side
		const int Base = WayA && WayB ? (TopB + BottomB) / 2 - LeftCenter(s - 1) : 0;
		for(int d = -2; d <= 2; d++)
		{
			const int o = std::clamp(Base + d, -s, s); // never steeper than about 45 degrees
			const float Score = ShiftDiff(Plan.m_vSrc[s - 1], Plan.m_vOff[s - 1] + o, Neighbor) + NeighborPenalty + 0.03f * std::abs(o - Base) + 0.005f * (W - s);
			if(Score < BestScore)
			{
				BestScore = Score;
				S = s;
				Off = o;
			}
		}
	}
	for(int i = S; i < W; i++)
	{
		Plan.m_vSrc[i] = RightSrc(i);
		Plan.m_vOff[i] = 0;
	}
	if(Off == 0)
		return Plan;
	// the one way moves by Off in whole steps, in the last Join length columns before S, at seams where it can
	const int Rows = std::abs(Off), Sign = Off > 0 ? 1 : -1;
	int R0 = Settings.m_Connect > 0 ? std::max(0, S - Settings.m_Connect) : 0;
	R0 = std::min(R0, std::max(0, S - Rows));
	const int L = S - R0;
	const int Steps = std::clamp(L / PartLength, 1, Rows);
	std::vector<int> vMove(W, 0);
	int LastPos = -1;
	for(int n = 0; n < Steps; n++)
	{
		int Pos = R0 + (int)((long long)(n + 1) * L / (Steps + 1));
		for(const int d : {0, -1, 1})
		{
			const int c = Pos + d;
			if(c > R0 && c < S && c > LastPos && Plan.m_vSrc[c] != Plan.m_vSrc[c - 1] + 1)
			{
				Pos = c;
				break;
			}
		}
		if(Pos <= LastPos)
			Pos = std::min(LastPos + 1, S - 1);
		LastPos = Pos;
		const int StepRows = Rows * (n + 1) / Steps - Rows * n / Steps;
		for(int c = Pos; c < S; c++)
			vMove[c] += Sign * StepRows;
	}
	for(int c = R0; c < S; c++)
		Plan.m_vOff[c] += vMove[c];
	return Plan;
}

// A tee flies into the area from the open cells right outside the side it comes from: can it get through to the other
// side (the open cells right outside it when ToOutside, else the area's last column)? It can't pass Blocked cells (hook,
// unhook, hookthrough) and can't squeeze between two blocks that only touch at a corner. Area cells are read through the
// plan. With nothing open to come from or go to there is nothing to pass: true. pPath gets the way it flew.
inline bool TeeCanPass(const SPlan &Plan, int X1, int Y1, bool FromLeft, bool ToOutside, const std::function<bool(int, int)> &Blocked, std::vector<SCell> *pPath = nullptr)
{
	const int X0 = Plan.m_X0, Y0 = Plan.m_Y0, W = X1 - X0 + 1, H = Y1 - Y0 + 1, Cols = W + 2;
	// column c of the grid is map column X0 - 1 + c: the two outside columns and the area between them
	std::vector<char> vOpen(Cols * H);
	for(int c = 0; c < Cols; c++)
		for(int y = Y0; y <= Y1; y++)
		{
			const int i = c - 1;
			const SCell Cell = i >= 0 && i < W ? Plan.Src(i, y) : SCell{X0 - 1 + c, y};
			vOpen[(y - Y0) * Cols + c] = !Blocked(Cell.x, Cell.y);
		}
	const int StartCol = FromLeft ? 0 : Cols - 1;
	const int GoalCol = ToOutside ? (FromLeft ? Cols - 1 : 0) : (FromLeft ? Cols - 2 : 1);
	bool AnyStart = false, AnyGoal = false;
	for(int r = 0; r < H; r++)
	{
		AnyStart |= vOpen[r * Cols + StartCol] != 0;
		AnyGoal |= vOpen[r * Cols + GoalCol] != 0;
	}
	if(!AnyStart || !AnyGoal)
		return true;
	std::vector<int> vFrom(Cols * H, -2), vQueue;
	for(int r = 0; r < H; r++)
		if(vOpen[r * Cols + StartCol])
		{
			vFrom[r * Cols + StartCol] = -1;
			vQueue.push_back(r * Cols + StartCol);
		}
	static const int s_aDc[4] = {1, -1, 0, 0}, s_aDr[4] = {0, 0, 1, -1};
	for(size_t q = 0; q < vQueue.size(); q++)
	{
		const int Cur = vQueue[q], c = Cur % Cols, r = Cur / Cols;
		if(c == GoalCol)
		{
			if(pPath)
				for(int p = Cur; p >= 0; p = vFrom[p])
					pPath->push_back(SCell{X0 - 1 + p % Cols, Y0 + p / Cols});
			return true;
		}
		for(int d = 0; d < 4; d++)
		{
			const int Nc = c + s_aDc[d], Nr = r + s_aDr[d];
			if(Nc < 0 || Nr < 0 || Nc >= Cols || Nr >= H || !vOpen[Nr * Cols + Nc] || vFrom[Nr * Cols + Nc] != -2)
				continue;
			vFrom[Nr * Cols + Nc] = Cur;
			vQueue.push_back(Nr * Cols + Nc);
		}
	}
	return false;
}
}

#endif
