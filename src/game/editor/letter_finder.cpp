#include "letter_finder.h"

#include <base/color.h>
#include <base/str.h>

#include <engine/image.h>
#include <engine/storage.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

static constexpr int NUM_TILES = 256;
static constexpr int MASK_SIZE = 16;
static constexpr const char *const FONT_FILE = "fonts/DejaVuSans.ttf";
static constexpr const char *const UPPERCASE = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static constexpr const char *const LOWERCASE = "abcdefghijklmnopqrstuvwxyz";
static constexpr const char *const PUNCTUATION = "!?\"'.,:;-_+=/";
static constexpr float RUN_THRESHOLD = 0.40f;
static constexpr float SINGLE_THRESHOLD = 0.65f;
static constexpr float PUNCTUATION_THRESHOLD = 0.40f;
static constexpr int MIN_LETTERS = 10;

namespace
{
struct SShape
{
	bool m_Valid = false;
	bool m_Solid = false;
	std::array<bool, MASK_SIZE * MASK_SIZE> m_aMask = {};
	float m_Aspect = 1.0f;
	float m_CenterY = 0.5f;
	float m_Height = 1.0f;
	int m_Parts = 0;
};

struct SGlyph
{
	char m_Char;
	SShape m_aShapes[2]; // regular and bold
};

struct SMatch
{
	float m_Score;
	int m_Tile;
	int m_Glyph;
};
}

// Separate pieces of the character, like the two dots of a colon
static int CountParts(const std::array<bool, MASK_SIZE * MASK_SIZE> &aMask)
{
	std::array<bool, MASK_SIZE * MASK_SIZE> aSeen = {};
	std::vector<int> vStack;
	int Parts = 0;
	for(int Start = 0; Start < MASK_SIZE * MASK_SIZE; Start++)
	{
		if(!aMask[Start] || aSeen[Start])
			continue;
		int Size = 0;
		aSeen[Start] = true;
		vStack.push_back(Start);
		while(!vStack.empty())
		{
			const int Cell = vStack.back();
			vStack.pop_back();
			Size++;
			for(int y = std::max(0, Cell / MASK_SIZE - 1); y <= std::min(MASK_SIZE - 1, Cell / MASK_SIZE + 1); y++)
			{
				for(int x = std::max(0, Cell % MASK_SIZE - 1); x <= std::min(MASK_SIZE - 1, Cell % MASK_SIZE + 1); x++)
				{
					const int Next = x + y * MASK_SIZE;
					if(aMask[Next] && !aSeen[Next])
					{
						aSeen[Next] = true;
						vStack.push_back(Next);
					}
				}
			}
		}
		if(Size >= 3)
			Parts++;
	}
	return Parts;
}

// Scales the used part of the picture to the mask, so that the size of the character doesn't matter
static SShape MakeShape(const std::vector<uint8_t> &vPixels, int Width, int Height, float CenterY, float RelativeHeight)
{
	SShape Shape;
	int MinX = Width, MinY = Height, MaxX = -1, MaxY = -1;
	for(int y = 0; y < Height; y++)
	{
		for(int x = 0; x < Width; x++)
		{
			if(vPixels[x + y * Width])
			{
				MinX = std::min(MinX, x);
				MaxX = std::max(MaxX, x);
				MinY = std::min(MinY, y);
				MaxY = std::max(MaxY, y);
			}
		}
	}
	if(MaxX < 0)
		return Shape;

	const int BoxWidth = MaxX - MinX + 1, BoxHeight = MaxY - MinY + 1;
	for(int y = 0; y < MASK_SIZE; y++)
	{
		for(int x = 0; x < MASK_SIZE; x++)
		{
			const int x0 = MinX + x * BoxWidth / MASK_SIZE, x1 = std::max(x0 + 1, MinX + (x + 1) * BoxWidth / MASK_SIZE);
			const int y0 = MinY + y * BoxHeight / MASK_SIZE, y1 = std::max(y0 + 1, MinY + (y + 1) * BoxHeight / MASK_SIZE);
			int Filled = 0;
			for(int PixelY = y0; PixelY < y1; PixelY++)
			{
				for(int PixelX = x0; PixelX < x1; PixelX++)
					Filled += vPixels[PixelX + PixelY * Width] ? 1 : 0;
			}
			Shape.m_aMask[x + y * MASK_SIZE] = Filled * 2 >= (x1 - x0) * (y1 - y0);
		}
	}
	Shape.m_Valid = true;
	Shape.m_Aspect = (float)BoxWidth / BoxHeight;
	Shape.m_CenterY = CenterY >= 0.0f ? CenterY : (MinY + BoxHeight / 2.0f) / Height;
	Shape.m_Height = RelativeHeight >= 0.0f ? RelativeHeight : (float)BoxHeight / Height;
	Shape.m_Parts = CountParts(Shape.m_aMask);
	return Shape;
}

static const std::vector<SGlyph> &Glyphs(IStorage *pStorage)
{
	static std::vector<SGlyph> s_vGlyphs;
	if(!s_vGlyphs.empty())
		return s_vGlyphs;

	void *pFont = nullptr;
	unsigned FontSize = 0;
	if(!pStorage->ReadFile(FONT_FILE, IStorage::TYPE_ALL, &pFont, &FontSize))
		return s_vGlyphs;

	FT_Library Library;
	FT_Face Face;
	if(FT_Init_FreeType(&Library) == 0)
	{
		if(FT_New_Memory_Face(Library, (const FT_Byte *)pFont, FontSize, 0, &Face) == 0)
		{
			constexpr int GLYPH_SIZE = 64;
			FT_Set_Pixel_Sizes(Face, 0, GLYPH_SIZE);
			const float Ascender = Face->size->metrics.ascender / 64.0f;
			const float LineHeight = (Face->size->metrics.ascender - Face->size->metrics.descender) / 64.0f;

			char aChars[128];
			str_format(aChars, sizeof(aChars), "%s%s0123456789%s", UPPERCASE, LOWERCASE, PUNCTUATION);
			for(const char *pChar = aChars; *pChar; pChar++)
			{
				SGlyph Glyph;
				Glyph.m_Char = *pChar;
				for(int Bold = 0; Bold < 2; Bold++)
				{
					if(FT_Load_Char(Face, (unsigned char)*pChar, FT_LOAD_NO_BITMAP) != 0)
						continue;
					if(Bold)
						FT_Outline_Embolden(&Face->glyph->outline, 6 * 64);
					if(FT_Render_Glyph(Face->glyph, FT_RENDER_MODE_NORMAL) != 0)
						continue;
					const FT_Bitmap &Bitmap = Face->glyph->bitmap;
					std::vector<uint8_t> vPixels((size_t)Bitmap.width * Bitmap.rows);
					for(unsigned y = 0; y < Bitmap.rows; y++)
					{
						for(unsigned x = 0; x < Bitmap.width; x++)
							vPixels[x + y * Bitmap.width] = Bitmap.buffer[y * Bitmap.pitch + x] >= 128;
					}
					const float CenterY = (Ascender - Face->glyph->bitmap_top + Bitmap.rows / 2.0f) / LineHeight;
					Glyph.m_aShapes[Bold] = MakeShape(vPixels, Bitmap.width, Bitmap.rows, CenterY, Bitmap.rows / LineHeight);
				}
				s_vGlyphs.push_back(Glyph);
			}
			FT_Done_Face(Face);
		}
		FT_Done_FreeType(Library);
	}
	free(pFont);
	return s_vGlyphs;
}

static SShape TileShape(const CImageInfo &Image, int Tile)
{
	const int TileWidth = Image.m_Width / 16, TileHeight = Image.m_Height / 16;
	const int StartX = (Tile % 16) * TileWidth, StartY = (Tile / 16) * TileHeight;

	// the letter is what isn't transparent, or what differs from the background if nothing is transparent
	bool Transparent = false;
	for(int y = 0; y < TileHeight && !Transparent; y++)
	{
		for(int x = 0; x < TileWidth && !Transparent; x++)
			Transparent = Image.PixelColor(StartX + x, StartY + y).a < 0.5f;
	}
	const ColorRGBA Background = Image.PixelColor(StartX, StartY);
	std::vector<uint8_t> vPixels((size_t)TileWidth * TileHeight);
	int Filled = 0, MinX = TileWidth, MinY = TileHeight, MaxX = -1, MaxY = -1;
	for(int y = 0; y < TileHeight; y++)
	{
		for(int x = 0; x < TileWidth; x++)
		{
			const ColorRGBA Color = Image.PixelColor(StartX + x, StartY + y);
			const bool Letter = Transparent ? Color.a >= 0.5f : std::abs(Color.r - Background.r) + std::abs(Color.g - Background.g) + std::abs(Color.b - Background.b) > 0.3f;
			vPixels[x + y * TileWidth] = Letter;
			if(Letter)
			{
				Filled++;
				MinX = std::min(MinX, x);
				MaxX = std::max(MaxX, x);
				MinY = std::min(MinY, y);
				MaxY = std::max(MaxY, y);
			}
		}
	}
	const int Total = TileWidth * TileHeight;
	if(Filled * 200 < Total)
		return SShape();
	// terrain fills its tile from edge to edge, characters have a margin
	if(MinX == 0 && MinY == 0 && MaxX == TileWidth - 1 && MaxY == TileHeight - 1)
		return SShape();
	SShape Shape = MakeShape(vPixels, TileWidth, TileHeight, -1.0f, -1.0f);
	// a filled box can be terrain, but also the letter I or a dot
	Shape.m_Solid = Filled * 100 > (MaxX - MinX + 1) * (MaxY - MinY + 1) * 85;
	return Shape;
}

static float CompareShapes(const SShape &Left, const SShape &Right)
{
	if(!Left.m_Valid || !Right.m_Valid)
		return 0.0f;
	int Both = 0, Any = 0;
	for(int i = 0; i < MASK_SIZE * MASK_SIZE; i++)
	{
		Both += Left.m_aMask[i] && Right.m_aMask[i] ? 1 : 0;
		Any += Left.m_aMask[i] || Right.m_aMask[i] ? 1 : 0;
	}
	if(Any == 0)
		return 0.0f;
	return (float)Both / Any / (1.0f + std::abs(std::log(Left.m_Aspect / Right.m_Aspect)));
}

int FindLetterTiles(IStorage *pStorage, const CImageInfo &Image, CLetterTiles &aTiles, bool *pOrdered)
{
	aTiles.fill(-1);
	if(pOrdered != nullptr)
		*pOrdered = false;
	const std::vector<SGlyph> &vGlyphs = Glyphs(pStorage);
	if(vGlyphs.empty() || Image.m_pData == nullptr || Image.m_Width < 16 || Image.m_Height < 16)
		return 0;

	std::array<SShape, NUM_TILES> aShapes;
	for(int Tile = 1; Tile < NUM_TILES; Tile++)
		aShapes[Tile] = TileShape(Image, Tile);

	int aGlyphOfChar[128];
	std::fill(std::begin(aGlyphOfChar), std::end(aGlyphOfChar), -1);
	for(size_t Glyph = 0; Glyph < vGlyphs.size(); Glyph++)
		aGlyphOfChar[(int)vGlyphs[Glyph].m_Char] = Glyph;

	std::vector<float> vScores(NUM_TILES * vGlyphs.size(), 0.0f);
	for(int Tile = 1; Tile < NUM_TILES; Tile++)
	{
		for(size_t Glyph = 0; Glyph < vGlyphs.size(); Glyph++)
			vScores[Tile * vGlyphs.size() + Glyph] = std::max(CompareShapes(aShapes[Tile], vGlyphs[Glyph].m_aShapes[0]), CompareShapes(aShapes[Tile], vGlyphs[Glyph].m_aShapes[1]));
	}
	const auto &&Score = [&](int Tile, char Char) {
		return vScores[Tile * vGlyphs.size() + aGlyphOfChar[(int)Char]];
	};

	// tilesets usually have the characters in order, this also separates similar characters like O and 0
	struct SRun
	{
		const char *m_pChars;
		int m_Start;
		float m_Score;
	};
	std::vector<SRun> vRuns;
	for(const char *pChars : {UPPERCASE, LOWERCASE, "0123456789", "1234567890"})
	{
		const int Length = str_length(pChars);
		SRun Best = {pChars, -1, 0.0f};
		for(int Start = 1; Start + Length <= NUM_TILES; Start++)
		{
			float Sum = 0.0f;
			for(int i = 0; i < Length; i++)
				Sum += aShapes[Start + i].m_Solid ? 0.0f : Score(Start + i, pChars[i]);
			if(Sum / Length > Best.m_Score)
			{
				Best.m_Start = Start;
				Best.m_Score = Sum / Length;
			}
		}
		if(Best.m_Start >= 0 && Best.m_Score >= RUN_THRESHOLD)
			vRuns.push_back(Best);
	}
	std::sort(vRuns.begin(), vRuns.end(), [](const SRun &Left, const SRun &Right) { return Left.m_Score > Right.m_Score; });

	std::array<bool, NUM_TILES> aUsed = {};
	const auto &&Assign = [&](char Char, int Tile) {
		aTiles[(int)Char] = Tile;
		aUsed[Tile] = true;
	};
	bool RunUppercase = false, RunLowercase = false, RunDigits = false;
	for(const SRun &Run : vRuns)
	{
		const int Length = str_length(Run.m_pChars);
		const bool Digits = Run.m_pChars[0] == '0' || Run.m_pChars[0] == '1';
		if(Digits && RunDigits)
			continue;
		bool Free = true;
		for(int i = 0; i < Length; i++)
			Free = Free && !aUsed[Run.m_Start + i];
		if(!Free)
			continue;
		for(int i = 0; i < Length; i++)
		{
			if(aShapes[Run.m_Start + i].m_Valid)
				Assign(Run.m_pChars[i], Run.m_Start + i);
		}
		RunDigits = RunDigits || Digits;
		RunUppercase = RunUppercase || Run.m_pChars == UPPERCASE;
		RunLowercase = RunLowercase || Run.m_pChars == LOWERCASE;
	}

	// a font in the order of the ASCII table has every character on its own number
	if(RunUppercase && aTiles['A'] == 'A')
	{
		for(int Char = '!'; Char < 127; Char++)
		{
			if(aTiles[Char] < 0 && !aUsed[Char] && aShapes[Char].m_Valid)
				Assign(Char, Char);
		}
	}

	// without an order every tile needs to look like the character on its own
	std::vector<SMatch> vMatches;
	const bool AnyLetterRun = RunUppercase || RunLowercase;
	if(pOrdered != nullptr)
		*pOrdered = AnyLetterRun;
	for(size_t Glyph = 0; Glyph < vGlyphs.size(); Glyph++)
	{
		const char Char = vGlyphs[Glyph].m_Char;
		const bool Letter = (Char >= 'A' && Char <= 'Z') || (Char >= 'a' && Char <= 'z');
		const bool Digit = Char >= '0' && Char <= '9';
		if((Letter && AnyLetterRun) || (Digit && RunDigits) || aTiles[(int)Char] >= 0)
			continue;
		for(int Tile = 1; Tile < NUM_TILES; Tile++)
		{
			if(aUsed[Tile] || !aShapes[Tile].m_Valid || (aShapes[Tile].m_Solid && (Letter || Digit)))
				continue;
			float Value = vScores[Tile * vGlyphs.size() + Glyph];
			if(!Letter && !Digit)
			{
				// punctuation looks alike, its height and position tell it apart
				const SShape &Shape = aShapes[Tile];
				const SShape &Reference = vGlyphs[Glyph].m_aShapes[0];
				if(Shape.m_Parts != Reference.m_Parts)
					continue;
				Value *= std::max(0.0f, 1.0f - 2.0f * std::abs(Shape.m_CenterY - Reference.m_CenterY));
				Value *= std::min(Shape.m_Height, Reference.m_Height) / std::max(Shape.m_Height, Reference.m_Height);
			}
			if(Value >= (Letter || Digit ? SINGLE_THRESHOLD : PUNCTUATION_THRESHOLD))
				vMatches.push_back({Value, Tile, (int)Glyph});
		}
	}
	std::sort(vMatches.begin(), vMatches.end(), [](const SMatch &Left, const SMatch &Right) { return Left.m_Score > Right.m_Score; });

	// tiles that aren't letters can look like one, a tileset with no letters must not count as font
	int NumAlphanumeric = 0;
	for(const SMatch &Match : vMatches)
	{
		const char Char = vGlyphs[Match.m_Glyph].m_Char;
		if(aTiles[(int)Char] < 0 && !aUsed[Match.m_Tile])
			Assign(Char, Match.m_Tile);
	}
	for(int Char = 0; Char < 128; Char++)
	{
		if(aTiles[Char] >= 0 && ((Char >= 'A' && Char <= 'Z') || (Char >= 'a' && Char <= 'z') || (Char >= '0' && Char <= '9')))
			NumAlphanumeric++;
	}
	if(NumAlphanumeric < MIN_LETTERS)
	{
		aTiles.fill(-1);
		return 0;
	}
	return std::count_if(aTiles.begin(), aTiles.end(), [](int Tile) { return Tile >= 0; });
}
